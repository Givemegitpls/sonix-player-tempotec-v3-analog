#include "pulldown.h"

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/coverflow.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/icons_select.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/lang.h"
#include <stdio.h>

#define PULL_START_PX SC(12) // downward travel before the pull takes the press
#define PULL_MAX_PX SC(140)	 // the area follows the finger at half its travel, up to this
#define PULL_BACK_MS 220 // the area going back up when the finger lifts
#define PULL_DISC_SIZE SC(56)

typedef struct {
	lv_obj_t *area;
	lv_obj_t *indicator; // above the area: a disc with an arrow, and a line
	lv_obj_t *disc;
	lv_obj_t *icon;
	lv_obj_t *label;
	const char *hint;
	const char *release;
	void (*action)(void);
	bool (*can_start)(void *user, const lv_point_t *at);
	void *user;
	int commit_px; // finger travel past which letting go asks for the action
	int top_gap;   // between the top of the area and the indicator
	int armed;	   // what the indicator shows now: 1 release, 0 hint, -1 not drawn yet
	bool going_back;

	// The press being watched, from PRESSED to the lift.
	bool tracking;
	bool following;
	bool elastic; // the area bounced past its top before the press: given back at the lift
	lv_point_t start;
} pull_t;

static pull_t pulls[PULLDOWN_MAX];
static int pull_count;
static bool enabled = true;

// True from the moment a pull takes the press until one tick after it ends:
// the press started on a tile or a row, which gets its CLICKED when the finger
// lifts all the same.
static bool engaged;

bool pulldown_active(void) { return engaged; }

void pulldown_set_enabled(bool on) { enabled = on; }

// Runs from lv_async_call, after the CLICKED this flag exists to swallow.
static void engaged_clear_cb(void *unused) {
	(void)unused;
	engaged = false;
}

static void show_armed(pull_t *pull, bool armed) {
	if (pull->armed == (int)armed) {
		return;
	}
	pull->armed = armed;
	lv_image_set_src(pull->icon, armed ? &icon_refresh : &icon_chevron_down);
	if (armed) {
		lv_obj_remove_style(pull->disc, &theme_style_card, 0);
		lv_obj_add_style(pull->disc, &theme_style_accent_bg, 0);
		lv_obj_set_style_image_recolor(pull->icon, lv_color_white(), 0);
	} else {
		lv_obj_remove_style(pull->disc, &theme_style_accent_bg, 0);
		lv_obj_add_style(pull->disc, &theme_style_card, 0);
		lv_obj_remove_local_style_prop(pull->icon, LV_STYLE_IMAGE_RECOLOR, 0);
	}
	lv_label_set_text(pull->label, tr(armed ? pull->release : pull->hint));
}

// How far the area stands below its place; the indicator fades in over the
// first half of the way.
static void set_offset(pull_t *pull, int32_t offset) {
	lv_obj_set_style_translate_y(pull->area, offset, 0);
	int32_t half = PULL_MAX_PX / 2;
	lv_obj_set_style_opa(pull->indicator, offset >= half ? LV_OPA_COVER : (lv_opa_t)(offset * LV_OPA_COVER / half), 0);
}

static void back_exec(void *var, int32_t offset) { set_offset(var, offset); }

static void back_done(lv_anim_t *a) {
	pull_t *pull = lv_anim_get_user_data(a);
	pull->going_back = false;
	lv_obj_set_hidden(pull->indicator, true);
}

// The press is not a pull after all: the area bounces past its top again.
static void stop_tracking(pull_t *pull) {
	pull->tracking = false;
	if (pull->elastic) {
		pull->elastic = false;
		lv_obj_set_scroll_elastic(pull->area, true);
	}
}

static void drag_cb(lv_event_t *e) {
	pull_t *pull = lv_event_get_user_data(e);
	lv_indev_t *indev = lv_indev_active();
	if (!indev) {
		return;
	}
	lv_event_code_t code = lv_event_get_code(e);

	if (code == LV_EVENT_PRESSED) {
		lv_indev_get_point(indev, &pull->start);
		pull->following = false;
		pull->tracking = enabled && !pull->going_back && !player_sheet_is_open() && lv_obj_get_scroll_y(pull->area) <= 0 && (!pull->can_start || pull->can_start(pull->user, &pull->start));
		// A list bounces past its top when pulled there, and that bounce would
		// take the press as a scroll; at its top, the pull has it instead.
		pull->elastic = pull->tracking && lv_obj_is_scroll_elastic(pull->area);
		if (pull->elastic) {
			lv_obj_set_scroll_elastic(pull->area, false);
		}
		return;
	}
	if (!pull->tracking) {
		return;
	}

	lv_point_t point;
	lv_indev_get_point(indev, &point);
	int dy = point.y - pull->start.y;
	int dx = point.x - pull->start.x;
	int adx = dx < 0 ? -dx : dx;

	if (code == LV_EVENT_PRESSING) {
		if (!pull->following) {
			// Upwards is a scroll of the page, sideways the swipe back or the
			// player: theirs from here on.
			if (dy < 0 || adx >= PULL_START_PX || player_sheet_drag_active() || switcher_back_drag_active() || coverflow_drag_active()) {
				stop_tracking(pull);
				return;
			}
			if (dy < PULL_START_PX || dy <= 2 * adx) {
				return;
			}
			pull->following = true;
			engaged = true;
			pull->armed = -1;
			show_armed(pull, false);
			// Level with the top of the area, wherever the page has put it.
			lv_obj_align(pull->indicator, LV_ALIGN_TOP_MID, 0, lv_obj_get_y(pull->area) + pull->top_gap);
			lv_obj_set_hidden(pull->indicator, false);
			lv_obj_move_foreground(pull->indicator);
		}
		int offset = dy / 2;
		set_offset(pull, offset > PULL_MAX_PX ? PULL_MAX_PX : offset);
		show_armed(pull, dy >= pull->commit_px);
		return;
	}

	// LV_EVENT_RELEASED or LV_EVENT_PRESS_LOST
	stop_tracking(pull);
	if (!pull->following) {
		return;
	}
	pull->following = false;
	pull->going_back = true;

	int offset = dy / 2;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, pull);
	lv_anim_set_user_data(&a, pull);
	lv_anim_set_exec_cb(&a, back_exec);
	lv_anim_set_values(&a, offset > PULL_MAX_PX ? PULL_MAX_PX : offset, 0);
	lv_anim_set_duration(&a, PULL_BACK_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, back_done);
	lv_anim_start(&a);

	lv_async_call(engaged_clear_cb, NULL);

	// Right away, while the area goes back up: waiting for it to settle made
	// the question come up a moment after the finger had let go.
	if (code == LV_EVENT_RELEASED && dy >= pull->commit_px) {
		pull->action();
	}
}

void pulldown_attach(lv_obj_t *area, gui_config_t *cfg, const char *hint, const char *release, void (*action)(void), bool (*can_start)(void *user, const lv_point_t *at), void *user) {
	if (pull_count >= PULLDOWN_MAX) {
		fprintf(stderr, "pulldown: number of pulldowns exceeds PULLDOWN_MAX, skipping...\n");
		return;
	}

	if (!area || !action) {
		return;
	}
	pull_t *pull = &pulls[pull_count++];
	pull->area = area;
	pull->hint = hint;
	pull->release = release;
	pull->action = action;
	pull->can_start = can_start;
	pull->user = user;
	pull->commit_px = (int)cfg->screen_height / 4;
	pull->top_gap = (int)cfg->padding;

	// At its top the area cannot scroll further down, and without the chain
	// LVGL does not hand the pull to the screen behind it either, so the
	// finger moves the area alone.
	lv_obj_set_scroll_chain_ver(area, false);

	pull->indicator = lv_obj_create(lv_obj_get_parent(area));
	lv_obj_remove_style_all(pull->indicator);
	lv_obj_set_size(pull->indicator, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(pull->indicator, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(pull->indicator, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(pull->indicator, SC(8), 0);
	lv_obj_set_clickable(pull->indicator, false);
	lv_obj_set_scrollable(pull->indicator, false);
	lv_obj_set_hidden(pull->indicator, true);

	pull->disc = lv_obj_create(pull->indicator);
	lv_obj_remove_style_all(pull->disc);
	lv_obj_add_style(pull->disc, &theme_style_card, 0);
	lv_obj_set_size(pull->disc, PULL_DISC_SIZE, PULL_DISC_SIZE);
	lv_obj_set_style_radius(pull->disc, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(pull->disc, 0, 0);
	lv_obj_set_style_shadow_width(pull->disc, 0, 0);
	lv_obj_set_clickable(pull->disc, false);
	lv_obj_set_scrollable(pull->disc, false);

	pull->icon = lv_image_create(pull->disc);
	lv_image_set_src(pull->icon, &icon_chevron_down);
	lv_obj_add_style(pull->icon, &theme_style_icon, 0);
	lv_obj_center(pull->icon);

	pull->label = lv_label_create(pull->indicator);
	lv_obj_add_style(pull->label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(pull->label, &font_ui_22, 0);
	lv_label_set_text(pull->label, tr(hint));

	lv_obj_add_event_cb(area, drag_cb, LV_EVENT_PRESSED, pull);
	lv_obj_add_event_cb(area, drag_cb, LV_EVENT_PRESSING, pull);
	lv_obj_add_event_cb(area, drag_cb, LV_EVENT_RELEASED, pull);
	lv_obj_add_event_cb(area, drag_cb, LV_EVENT_PRESS_LOST, pull);
}
