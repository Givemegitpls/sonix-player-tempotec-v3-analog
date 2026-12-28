#ifndef PULLDOWN_H
#define PULLDOWN_H

#include <stdbool.h>

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// A pull down on a page's scrolling area, with it scrolled to its top, that
// asks for `action` when the finger lets go after a quarter of the screen's
// height. The area follows the finger at half its travel, and a disc and a
// line above it say what letting go will do: `hint` while the finger is short
// of that, `release` past it (translation tags).
//
// The presses that start on the area's children must bubble up to it, as they
// already do for the swipe back and the player sheet. `can_start`, when given,
// is asked at each press whether this one may become a pull: the page's own
// gestures (a selection, a drag, a strip along an edge) come first.
// PULLDOWN_MAX areas can have one.
#define PULLDOWN_MAX 4
void pulldown_attach(lv_obj_t *area, gui_config_t *cfg, const char *hint, const char *release, void (*action)(void), bool (*can_start)(void *user, const lv_point_t *at), void *user);

// True while a pull is followed, and for one tick afterwards. It starts on a
// tile or a row, and that still gets its CLICKED when the finger lifts, so the
// tap handlers ask, as they do for the other drags.
bool pulldown_active(void);

// Turns every pull on or off; off, a press on the area is only a press.
void pulldown_set_enabled(bool on);

#endif /* PULLDOWN_H */
