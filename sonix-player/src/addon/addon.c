#define _GNU_SOURCE // dl_iterate_phdr, and strerror_r's GNU half
#include "addon.h"

#include "addon_notify.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <link.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "src/gui/shell/main_menu.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/icons_select.h"
#include "src/gui/shell/switcher.h"
#include "src/system/core/json.h"
#include "src/system/streaming/service.h"
#include "src/system/core/lang.h"
#include "src/system/image/stb_image_decl.h"

#include "lvgl/lvgl.h"

// The tile's picture is the size the compiled-in ones are: the same 111 units
// through SC() that assets/icons/the menu tiles are drawn at. The loader scales
// whatever PNG it is given down to it, so an addon can ship a 512x512 icon and
// pay for it once, at scan time.
#define ADDON_ICON_BOX SC(111)

// A manifest is a dozen lines. Past this it is not one, and reading it would
// only be a way to eat the heap.
#define ADDON_MANIFEST_MAX 8192

// The picture an addon gets when it ships none, or ships one that will not
// decode: the menu's own "more" tile, which is a box of squares and reads as
// "something else lives here". An addon that cares ships icon.png.
static const lv_image_dsc_t *fallback_icon(void) { return &icon_menu_more; }

// A file on the card, as the loader last saw it. Used to answer one question:
// is the library we have open still the library that is on the card? An addon
// updated over adb, over the network or by a card swap is a different file --
// different inode, size or mtime -- and the open copy is then stale code that
// has to go before the new one can be opened.
typedef struct {
	bool valid;
	dev_t dev;
	ino_t ino;
	off_t size;
	time_t mtime;
} file_id_t;

static bool file_id_read(const char *path, file_id_t *out) {
	struct stat st;
	if (stat(path, &st) != 0) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	out->valid = true;
	out->dev = st.st_dev;
	out->ino = st.st_ino;
	out->size = st.st_size;
	out->mtime = st.st_mtime;
	return true;
}

static bool file_id_equal(const file_id_t *a, const file_id_t *b) {
	if (!a->valid || !b->valid) {
		return false;
	}
	// FAT stores mtime to the second and copies in place can keep the size, but
	// a replaced file is a new inode in every path the player has: adb push and
	// a card reader both write a new cluster chain.
	return a->dev == b->dev && a->ino == b->ino && a->size == b->size && a->mtime == b->mtime;
}

typedef struct {
	bool present;
	char id[ADDON_ID_MAX];
	char dir[ADDON_PATH_MAX];
	char title[ADDON_TITLE_MAX];
	char version[16];
	addon_section_t section;
	int order; // the manifest's `order`, 0 when it does not ask for a place
	int api;   // the manifest's `api`: 1 (old addons) or SONIX_ADDON_API

	// What the two files looked like when this slot was read and, if it is open,
	// when the library was dlopen()ed.
	file_id_t manifest_id;
	file_id_t so_id;

	// The service declaration (addon_service.h): the paths it owns on the card,
	// kept here because the player asks about them before this library is ever
	// opened.
	bool is_service;
	const char *owns_paths[SERVICE_PREFIX_MAX];
	int owns_count;
	char owns_path[SERVICE_PREFIX_MAX * 96];
	char cache_path[128];

	// Where the tile's picture comes from. `icon_name` is the file in the
	// addon's folder; the PNG is decoded into `art` the first time a tile is
	// drawn and evicted again when the icon cache is full (addon_icon_draw),
	// so a card full of addons costs a few pictures, not one each. `icon` is
	// what the caller hands to lv_image_set_src(): the fallback until `art`
	// has data, `art` after. `icon_obj` is the image that last asked for it,
	// so an evicted picture can be taken off that object.
	char icon_name[128];
	cover_image_t art; // decoded in the display format at ADDON_ICON_BOX
	const lv_image_dsc_t *icon;
	lv_obj_t *icon_obj;
	bool icon_failed; // decoded once and could not be: not worth a read per draw
	bool icon_pending; // an lv_async_call is queued to decode and set the src

	// The tile's callback. It lives in the slot, not in a table the scan
	// rebuilds, because a grid keeps the pointer for as long as it exists.
	grid_action_t action;

	// The library, once the tile has been tapped.
	bool loaded;
	void *handle;
	const sonix_addon_t *lib;
	sonix_addon_t lib_copy; // the descriptor as the .so handed it over
	const sonix_addon_stop_t *stop_lib; // likewise, and the way out
	bool (*stop)(void);
	lv_obj_t *screen; // what init() returned
	// Every screen this addon put on a display, init()'s included: an addon that
	// opens its own sub-pages registers them (sonix_addon_own_screen), because a
	// page nobody remembers is a page whose widget callbacks outlive the library.
	lv_obj_t *screens[ADDON_SCREENS_MAX];
	int screen_count;
	// stop() said a thread is still in the library: the mapping stays and the
	// tile will not be opened again this run.
	bool unload_refused;

	// The manifest's `unload`: "leave" asks to be stopped and unmapped as soon
	// as none of this addon's screens is on the display (docs/ADDON-UNLOAD.md).
	// `leave_refused` is the same answer as `unload_refused` for that path: one
	// slow worker, one refusal, and the library stays where it is until the
	// card leaves.
	bool unload_on_leave;
	bool leave_refused;
} addon_slot_t;

// The registry: as many addons as the card carries and memory allows. Slots are
// allocated one by one and never moved, because the grids keep pointers into
// them (the tile callback, the icon); the pointer array is what grows.
static addon_slot_t **slots;
static int slot_count;
static int slot_cap;
static addon_info_t *info; // what addon_get() hands out

// Decoded addon icons, oldest first, and their total. The picture is small but
// not free (about 21 KB at this panel's SC(111) box), and a card can carry
// dozens of addons, so only a budget's worth is kept and the oldest goes first.
// See addon_icon_draw().
#define ADDON_ICON_CACHE_BYTES (256 * 1024)
static addon_slot_t **decoded;
static int decoded_count;
static int decoded_cap;
static size_t decoded_bytes;

static sonix_addon_host_t host;

// What the folder was scanned with, so that a card arriving later can be read
// without asking the shell for the config again.
static gui_config_t scanned_cfg;
static char scanned_root[ADDON_PATH_MAX];
static void (*refresh_hook)(void);

void addon_set_refresh_hook(void (*hook)(void)) { refresh_hook = hook; }

// ---------------------------------------------------------------------------
// Small file helpers
// ---------------------------------------------------------------------------

static bool read_small_file(const char *path, char *out, size_t size, long *out_len) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		return false;
	}
	size_t n = fread(out, 1, size - 1, f);
	bool bad = ferror(f) != 0;
	fclose(f);
	if (bad) {
		return false;
	}
	out[n] = '\0';
	if (out_len) {
		*out_len = (long)n;
	}
	return true;
}

static bool file_exists(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// ---------------------------------------------------------------------------
// The manifest
//
//   {
//     "api": 2,
//     "title": "Example",
//     "titles": {"Russian": "Пример"},
//     "section": "streaming",          // streaming, music, wireless or more
//     "order": 2,                      // optional: the tile's place on the page
//     "icon": "icon.png",              // optional; icon.png is tried anyway
//     "unload": "leave",               // optional: unmap when its page is left
//     "version": "0.1"                 // optional, shown in the log
//   }
//
// `id` is the directory name and is not read: two names for one addon would
// only be a way to disagree with each other.
//
// `order` is what lets an addon take the place a compiled-in tile used to have,
// so that moving a page out of the binary does not move the tile: it is the
// 1-based position in its section's grid, and gridpage_set_entries() puts it
// there (see gridpage.h). Without it the tile goes after the built-in ones.
// ---------------------------------------------------------------------------

static bool parse_section(const char *name, addon_section_t *out) {
	if (strcmp(name, "streaming") == 0) {
		*out = ADDON_SECTION_STREAMING;
		return true;
	}
	if (strcmp(name, "more") == 0) {
		*out = ADDON_SECTION_MORE;
		return true;
	}
	if (strcmp(name, "music") == 0) {
		*out = ADDON_SECTION_MUSIC;
		return true;
	}
	if (strcmp(name, "wireless") == 0) {
		*out = ADDON_SECTION_WIRELESS;
		return true;
	}
	return false;
}

// The name the manifest used, for the log: the other way round from
// parse_section(), and the one place that has to know every value.
static const char *section_name(addon_section_t section) {
	switch (section) {
	case ADDON_SECTION_MUSIC:
		return "music";
	case ADDON_SECTION_WIRELESS:
		return "wireless";
	case ADDON_SECTION_MORE:
		return "more";
	case ADDON_SECTION_STREAMING:
		break;
	}
	return "streaming";
}

static bool manifest_read(const char *path, addon_slot_t *slot) {
	char text[ADDON_MANIFEST_MAX];
	if (!read_small_file(path, text, sizeof(text), NULL)) {
		fprintf(stderr, "addon: %s is unreadable\n", path);
		return false;
	}

	json_doc_t doc;
	if (!json_parse(text, &doc)) {
		fprintf(stderr, "addon: %s is not valid JSON\n", path);
		return false;
	}

	int root = json_root(&doc);
	bool ok = false;
	long api = json_obj_long(&doc, root, "api", -1);

	char raw_title[ADDON_TITLE_MAX] = "";
	char raw_section[24] = "";
	if (!json_obj_str(&doc, root, "title", raw_title, sizeof(raw_title)) || !raw_title[0]) {
		fprintf(stderr, "addon: %s has no title\n", path);
		goto out;
	}
	if (!json_obj_str(&doc, root, "section", raw_section, sizeof(raw_section)) ||
		!parse_section(raw_section, &slot->section)) {
		fprintf(stderr, "addon: %s asks for section '%s', which does not exist\n", path, raw_section);
		goto out;
	}

	// The addon's own translations first: the interface's language files are
	// part of the rootfs and cannot know about an app that arrived on a card.
	int titles = json_get(&doc, root, "titles");
	char translated[ADDON_TITLE_MAX] = "";
	if (titles >= 0 && json_obj_str(&doc, titles, lang_current(), translated, sizeof(translated)) &&
		translated[0]) {
		snprintf(slot->title, sizeof(slot->title), "%s", translated);
	} else {
		snprintf(slot->title, sizeof(slot->title), "%s", raw_title);
	}

	json_obj_str(&doc, root, "version", slot->version, sizeof(slot->version));

	// The place on the page, when the addon asks for one. A number the grid
	// cannot use is not worth an error: the tile simply goes after the others.
	long order = json_obj_long(&doc, root, "order", 0);
	slot->order = (order > 0 && order < 100) ? (int)order : 0;

	// The service half: where it keeps its files, and whether it is one at all.
	// Kept as pointers into the parsed document until manifest_read() is done --
	// service_register_paths() is called from slot_read() with the strings.
	slot->is_service = json_obj_bool(&doc, root, "service", false);
	int owns = json_get(&doc, root, "owns_paths");
	slot->owns_count = 0;
	for (int i = 0; owns >= 0 && i < SERVICE_PREFIX_MAX; i++) {
		int element = json_at(&doc, owns, i);
		char prefix[96] = "";
		if (element < 0 || !json_str(&doc, element, prefix, sizeof(prefix)) || !prefix[0]) {
			break;
		}
		snprintf(slot->owns_path + i * sizeof(prefix), sizeof(prefix), "%s", prefix);
		slot->owns_paths[slot->owns_count++] = slot->owns_path + i * sizeof(prefix);
	}
	json_obj_str(&doc, root, "cache_path", slot->cache_path, sizeof(slot->cache_path));

	// Whether the library goes when the user leaves its page. Opt-in, and only
	// for the exact value "leave": an absent key, a value from a newer firmware
	// and a typo all mean "stay loaded", which is the behaviour that shipped and
	// the one an old addon expects.
	char unload[16] = "";
	slot->unload_on_leave =
		json_obj_str(&doc, root, "unload", unload, sizeof(unload)) && strcmp(unload, "leave") == 0;

	// Old addons speak API 1: their structures are the same as API 2's (only
	// the number changed), so the loader accepts both, calling the entry points
	// with the number the manifest names, and warns the user when an API 1 addon
	// is opened. Anything else is still a refused library, reported on tap.
	slot->api = (int)api;
	if (api != SONIX_ADDON_API && api != 1) {
		// Not a reason to hide the tile: the sentence the user gets when they
		// tap it says what is wrong, and it says it about a tile they can see.
		fprintf(stderr, "addon: %s/%s speaks API %ld, this player speaks %d or 1\n", slot->id, path, api,
				SONIX_ADDON_API);
	}
	ok = true;

out:
	json_free(&doc);
	return ok;
}

// ---------------------------------------------------------------------------
// The tile's picture
//
// Decoded here rather than through the player's cover loader, and in ARGB8888
// rather than RGB565, because of one thing: alpha. The cover path asks
// stb_image for three channels (a cover is a photograph, the fourth is noise)
// and a logo drawn on transparency comes out of that with black in the
// transparent pixels -- a black square behind a white glyph, which is exactly
// what the Subsonic tile looked like. Four channels and an image descriptor
// LVGL blends is the whole fix.
//
// The scaling is an area average with the colour weighted by alpha: averaging
// colour and alpha separately makes a transparent edge pixel drag the colour
// towards black, which is a dark fringe around every glyph at tile size.
// ---------------------------------------------------------------------------

// A tile draws the picture at ADDON_ICON_BOX (74px here), so a source much
// larger than this is somebody re-using a 4K wallpaper: it would cost the
// transient RGBA four bytes a pixel (a megabyte at this cap) on a device whose
// free memory is about that. Refused with a log, and the fallback is drawn.
#define ADDON_ICON_MAX_SOURCE_PIXELS (512 * 512)

typedef struct {
	uint8_t r, g, b, a;
} rgba_t;

static bool icon_pack(const uint8_t *rgba, int sw, int sh, int box, lv_image_dsc_t *dsc) {
	if (sw < 1 || sh < 1 || box < 1) {
		return false;
	}

	double scale = (double)box / (double)(sw > sh ? sw : sh);
	if (scale > 1.0) {
		scale = 1.0; // never upscale: a 16x16 icon stays 16x16 and sharp
	}
	int dw = (int)((double)sw * scale + 0.5);
	int dh = (int)((double)sh * scale + 0.5);
	if (dw < 1) {
		dw = 1;
	}
	if (dh < 1) {
		dh = 1;
	}

	uint8_t *out = calloc((size_t)dw * (size_t)dh, 4);
	if (!out) {
		return false;
	}

	for (int y = 0; y < dh; y++) {
		int y0 = (int)((double)y * sh / dh);
		int y1 = (int)((double)(y + 1) * sh / dh);
		if (y1 <= y0) {
			y1 = y0 + 1;
		}
		for (int x = 0; x < dw; x++) {
			int x0 = (int)((double)x * sw / dw);
			int x1 = (int)((double)(x + 1) * sw / dw);
			if (x1 <= x0) {
				x1 = x0 + 1;
			}

			// Premultiplied sums, so a fully transparent pixel contributes
			// nothing to the colour it is averaged with.
			double r = 0, g = 0, b = 0, a = 0;
			int n = 0;
			for (int sy = y0; sy < y1 && sy < sh; sy++) {
				for (int sx = x0; sx < x1 && sx < sw; sx++) {
					const uint8_t *px = rgba + ((size_t)sy * sw + sx) * 4;
					double pa = px[3] / 255.0;
					r += px[0] * pa;
					g += px[1] * pa;
					b += px[2] * pa;
					a += pa;
					n++;
				}
			}
			if (n == 0) {
				continue;
			}
			double wa = a / n;
			uint8_t alpha = (uint8_t)(wa * 255.0 + 0.5);
			uint8_t *dst = out + ((size_t)y * dw + x) * 4;
			// LVGL's ARGB8888 is B, G, R, A in memory (lv_color32_t).
			dst[3] = alpha;
			if (a > 0.0) {
				dst[0] = (uint8_t)(b / a + 0.5);
				dst[1] = (uint8_t)(g / a + 0.5);
				dst[2] = (uint8_t)(r / a + 0.5);
			}
		}
	}

	memset(dsc, 0, sizeof(*dsc));
	dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
	dsc->header.cf = LV_COLOR_FORMAT_ARGB8888;
	dsc->header.w = (uint32_t)dw;
	dsc->header.h = (uint32_t)dh;
	dsc->header.stride = (uint32_t)dw * 4;
	dsc->data_size = (uint32_t)dw * dh * 4;
	dsc->data = out;
	return true;
}

// Remembers the picture's name; the decode waits for a tile to be drawn
// (addon_icon_draw), so a scan of a card with dozens of addons reads manifests
// and nothing else.
static void icon_remember(addon_slot_t *slot, const char *name) {
	slot->icon = fallback_icon();
	snprintf(slot->icon_name, sizeof(slot->icon_name), "%s", name && name[0] ? name : "icon.png");
}

// Decodes the remembered picture into ARGB8888 at the size a tile draws it.
static bool icon_decode(addon_slot_t *slot) {
	if (slot->art.pixels) {
		return true;
	}
	if (slot->icon_failed) {
		return false;
	}

	char path[ADDON_PATH_MAX];
	snprintf(path, sizeof(path), "%s/%s", slot->dir, slot->icon_name);

	FILE *f = fopen(path, "rb");
	if (!f) {
		return false;
	}
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return false;
	}
	long len = ftell(f);
	// An icon that is a megabyte is somebody's mistake, not a tile.
	if (len <= 0 || len > (long)(4 * 1024 * 1024) || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return false;
	}
	uint8_t *data = malloc((size_t)len);
	if (!data) {
		fclose(f);
		return false;
	}
	bool ok = fread(data, 1, (size_t)len, f) == (size_t)len;
	fclose(f);

	// Refuse an oversized source before stb_image allocates four bytes a pixel
	// for it: the dimensions are in the header, and the decode is the expensive
	// part.
	int probe_w = 0, probe_h = 0, probe_c = 0;
	if (ok && stbi_info_from_memory(data, (int)len, &probe_w, &probe_h, &probe_c) &&
		(long long)probe_w * probe_h > ADDON_ICON_MAX_SOURCE_PIXELS) {
		fprintf(stderr, "addon: %s/%s is %dx%d, too large for a tile\n", slot->id, slot->icon_name, probe_w, probe_h);
		free(data);
		return false;
	}

	int w = 0, h = 0, channels = 0;
	uint8_t *rgba = NULL;
	if (ok) {
		rgba = stbi_load_from_memory(data, (int)len, &w, &h, &channels, 4);
	}
	free(data);

	if (!rgba) {
		fprintf(stderr, "addon: %s/%s is not a picture this player decodes\n", slot->id, slot->icon_name);
		return false;
	}
	if ((long long)w * h > ADDON_ICON_MAX_SOURCE_PIXELS) {
		fprintf(stderr, "addon: %s/%s is %dx%d, too large for a tile\n", slot->id, slot->icon_name, w, h);
		stbi_image_free(rgba);
		return false;
	}

	if (!icon_pack(rgba, w, h, ADDON_ICON_BOX, &slot->art.dsc)) {
		fprintf(stderr, "addon: %s/%s could not be scaled\n", slot->id, slot->icon_name);
	}
	stbi_image_free(rgba);

	// The descriptor's data is the picture; cover_image_t names it too, so the
	// eviction path has one pointer to free.
	slot->art.pixels = (uint8_t *)slot->art.dsc.data;
	if (slot->art.pixels) {
		slot->icon = &slot->art.dsc;
		return true;
	}
	slot->icon_failed = true;
	return false;
}

// Drops one decoded picture: the data goes, the slot goes back to the fallback,
// and the tile that asked for it (if it still exists) is told to draw the
// fallback rather than freed memory.
static void icon_forget(addon_slot_t *slot) {
	if (!slot->art.pixels) {
		return;
	}
	free(slot->art.pixels);
	memset(&slot->art, 0, sizeof(slot->art));
	slot->icon = fallback_icon();
	if (slot->icon_obj) {
		lv_image_set_src(slot->icon_obj, fallback_icon());
	}
}

static void icon_cache_drop_oldest(void) {
	if (decoded_count < 1) {
		return;
	}
	addon_slot_t *slot = decoded[0];
	for (int i = 0; i + 1 < decoded_count; i++) {
		decoded[i] = decoded[i + 1];
	}
	decoded_count--;
	decoded_bytes -= slot->art.dsc.data_size;
	icon_forget(slot);
}

// Makes `slot` the newest decoded picture and drops the oldest until the
// budget holds. Called on every draw, so an icon that is on screen stays.
static void icon_cache_touch(addon_slot_t *slot) {
	if (!slot->art.pixels) {
		return;
	}
	for (int i = 0; i < decoded_count; i++) {
		if (decoded[i] == slot) {
			for (int j = i; j + 1 < decoded_count; j++) {
				decoded[j] = decoded[j + 1];
			}
			decoded_count--;
			decoded_bytes -= slot->art.dsc.data_size;
			break;
		}
	}
	if (decoded_count == decoded_cap) {
		int cap = decoded_cap ? decoded_cap * 2 : 16;
		addon_slot_t **grown = realloc(decoded, (size_t)cap * sizeof(*grown));
		if (!grown) {
			return; // not tracked, but the picture is valid: it stays
		}
		decoded = grown;
		decoded_cap = cap;
	}
	decoded[decoded_count++] = slot;
	decoded_bytes += slot->art.dsc.data_size;
	while (decoded_bytes > ADDON_ICON_CACHE_BYTES && decoded_count > 1) {
		icon_cache_drop_oldest();
	}
	if (getenv("SONIX_ADDON_DEBUG")) {
		fprintf(stderr, "addon: icon %s %ux%u, cache %zu bytes in %d\n", slot->id, slot->art.dsc.header.w,
				slot->art.dsc.header.h, decoded_bytes, decoded_count);
	}
}

// The tile carrying this picture is gone; forget it, so a cache eviction does
// not set a src on a deleted object.
static void addon_icon_gone(void *user) {
	addon_slot_t *slot = user;
	if (slot) {
		slot->icon_obj = NULL;
		slot->icon_pending = false;
	}
}

// Is this slot still in the registry? An async call can outlive the scan that
// dropped it (a card left while a tile was waiting to be drawn), and the
// pointer comparison is safe where dereferencing it would not be.
static bool slot_registered(const addon_slot_t *slot) {
	for (int i = 0; i < slot_count; i++) {
		if (slots[i] == slot) {
			return true;
		}
	}
	return false;
}

// Decodes and sets the picture outside LVGL's render pass. Setting a src
// invalidates the object, and LVGL refuses that while rendering (the assert in
// lv_refr.c); the draw hook therefore only asks for this to run.
static void addon_icon_apply(void *user) {
	addon_slot_t *slot = user;
	if (!slot_registered(slot)) {
		return;
	}
	slot->icon_pending = false;
	if (!slot->icon_obj) {
		return;
	}
	if (!icon_decode(slot)) {
		lv_image_set_src(slot->icon_obj, fallback_icon());
		return;
	}
	icon_cache_touch(slot); // may evict older pictures, all outside the render
	if (slot->icon_obj) {
		lv_image_set_src(slot->icon_obj, &slot->art.dsc);
	}
}

// The tile's picture, decoded on the first draw (gridpage's icon_draw hook).
// Called during LVGL's draw of that image: no src is changed here, only the
// decode is queued, one call per slot.
static void addon_icon_draw(lv_obj_t *image, void *user) {
	addon_slot_t *slot = user;
	if (!slot || !image) {
		return;
	}
	slot->icon_obj = image;
	const lv_image_dsc_t *want = slot->art.pixels ? &slot->art.dsc : fallback_icon();
	if (lv_image_get_src(image) == want && (slot->art.pixels || slot->icon_failed || slot->icon_pending)) {
		// Nothing to do: already decoded and drawn, or already asked for, or
		// known bad (the fallback is what is showing).
		return;
	}
	if (slot->icon_pending) {
		return;
	}
	slot->icon_pending = true;
	if (lv_async_call(addon_icon_apply, slot) != LV_RESULT_OK) {
		// The card has already drawn the fallback; the next draw asks again.
		slot->icon_pending = false;
	}
}

// ---------------------------------------------------------------------------
// Stopping one: the way a library leaves the process
//
// Everything here runs on the GUI thread and in one order, and the order is the
// contract in addon.h:
//
//   1. off the display -- LVGL never draws a widget while the code that owns it
//      is being unmapped;
//   2. every record of the screen cleared (back-stack, guards, the sheet's
//      memory of the page underneath) -- these are raw pointers into what comes
//      next;
//   3. the addon's stop(): its threads joined, its timers deleted, its player
//      hooks withdrawn, its files closed;
//   4. the screens deleted -- after stop(), because stop() is allowed to look at
//      its own widgets;
//   5. dlclose(): the mapping of a file on the card goes away, which is the
//      point of the exercise -- a mapped .so keeps the filesystem alive after
//      the card leaves, and every read of that dead mount blocks.
//
// Two callers, two failure policies. The card leaving (addon_unload) cannot keep
// anything: a mapping pins the filesystem, so a refused stop() still costs the
// screens and the tile, and the mapping leaks. A page the user simply walked
// away from (addon_unload_on_leave) can: a stop() that says "not yet" changes
// nothing at all and the library stays usable.
//
// ---------------------------------------------------------------------------

// Where the library that owns `fn` sits in memory, from the loader's own
// segment list. Needed for one thing only: dropping the calls its workers posted
// into the GUI queue a moment before they were stopped. Those callbacks are code
// in the library, and dlclose() takes the code away.
typedef struct {
	void *base;
	uintptr_t lo, hi;
	bool found;
} lib_range_t;

static int lib_range_cb(struct dl_phdr_info *info, size_t size, void *user) {
	(void)size;
	lib_range_t *range = user;
	if ((void *)info->dlpi_addr != range->base) {
		return 0;
	}
	for (int i = 0; i < info->dlpi_phnum; i++) {
		if (info->dlpi_phdr[i].p_type != PT_LOAD) {
			continue;
		}
		uintptr_t start = (uintptr_t)info->dlpi_addr + (uintptr_t)info->dlpi_phdr[i].p_vaddr;
		uintptr_t end = start + (uintptr_t)info->dlpi_phdr[i].p_memsz;
		if (!range->found || start < range->lo) {
			range->lo = start;
		}
		if (!range->found || end > range->hi) {
			range->hi = end;
		}
		range->found = true;
	}
	return 1; // the first mapping with that base is the one we want
}

static void drop_pending_calls(const sonix_addon_stop_t *stop) {
	Dl_info info;
	if (!stop || !dladdr((void *)(uintptr_t)stop->stop, &info) || !info.dli_fbase) {
		return;
	}
	lib_range_t range = {.base = info.dli_fbase};
	dl_iterate_phdr(lib_range_cb, &range);
	if (range.found) {
		gui_post_drop_range((const void *)range.lo, (const void *)range.hi);
	}
}

// Forgets every addon: the slots and whichever pictures are still decoded.
// Called when the card leaves and before a new scan; a library still mapped is
// the caller's problem (addon_unload() first), as it always was.
static void registry_clear(void) {
	for (int i = 0; i < slot_count; i++) {
		addon_slot_t *slot = slots[i];
		if (!slot) {
			continue;
		}
		if (slot->art.pixels) {
			free((void *)slot->art.pixels);
		}
		free(slot);
	}
	free(slots);
	slots = NULL;
	slot_count = 0;
	slot_cap = 0;
	free(info);
	info = NULL;
	free(decoded);
	decoded = NULL;
	decoded_count = 0;
	decoded_cap = 0;
	decoded_bytes = 0;
}

// 1 and 2 of the contract: away from the addon, and out of everything that still
// remembers its screens. The first screen is init()'s and is always known; the
// rest are whatever the addon registered as it opened them. Records are pointers,
// not objects: forgotten whether or not the screen still exists.
static void slot_forget_screens(addon_slot_t *slot) {
	for (int i = 0; i < slot->screen_count; i++) {
		lv_obj_t *s = slot->screens[i];
		if (!s) {
			continue;
		}
		if (gui_obj_alive(s) && lv_screen_active() == s) {
			switch_screen_no_history(main_menu_screen);
		}
		switcher_forget_screen(s);
		player_forget_screen(s);
	}
}

// 4 and 5: the screens, whatever their workers posted before they were stopped,
// and the mapping. `safe` false is stop() admitting a thread is still inside the
// library: the screens still go -- their callbacks are code of that library --
// and the handle is dropped without a dlclose(), which leaks the mapping on
// purpose. The tile goes with it.
static bool slot_release(addon_slot_t *slot, bool safe) {
	// The screens, registered ones included. Deleted whether or not the addon
	// already did (gui_obj_alive() answers that); LVGL drops the widget tree with
	// them, and their event callbacks are in the library.
	for (int i = 0; i < slot->screen_count; i++) {
		lv_obj_t *s = slot->screens[i];
		if (s && gui_obj_alive(s)) {
			lv_obj_delete(s);
		}
		slot->screens[i] = NULL;
	}
	slot->screen_count = 0;
	slot->screen = NULL;

	// Anything the library's workers posted before they were stopped: those
	// callbacks are code in the library and the next step unmaps it. Done after
	// stop() is the only correct place -- a join may post.
	drop_pending_calls(slot->stop_lib);

	bool closed = true;
	if (safe) {
		if (slot->handle) {
			if (dlclose(slot->handle) != 0) {
				const char *why = dlerror();
				fprintf(stderr, "addon: %s stays loaded: %s\n", slot->id, why ? why : "dlclose failed");
				closed = false;
			}
		}
	} else {
		slot->unload_refused = true;
	}

	slot->loaded = false;
	slot->handle = NULL;
	slot->lib = NULL;
	slot->stop = NULL;
	slot->stop_lib = NULL;
	memset(&slot->lib_copy, 0, sizeof(slot->lib_copy));

	fprintf(stderr, "addon: %s stopped%s\n", slot->id, closed ? "" : " (library still mapped)");
	return safe && closed;
}

bool addon_unload(int index) {
	if (index < 0 || index >= slot_count) {
		return false;
	}
	addon_slot_t *slot = slots[index];
	if (!slot->loaded) {
		return true; // never opened: nothing is mapped, nothing runs
	}

	slot_forget_screens(slot);

	// 3. Its own teardown. Mandatory since the card made unloading a thing:
	// lib_open() refuses a library with no stop hook precisely so that this
	// cannot be skipped by accident.
	bool safe = true;
	if (slot->stop) {
		safe = slot->stop();
		if (!safe) {
			// A worker is still inside the library -- a socket the player cannot
			// interrupt is the usual reason. Unmapping now would make its next
			// instruction a jump into nothing, so the mapping stays. What is lost
			// is the card's unmount (a mapped .so pins the filesystem) and this
			// addon for the rest of the run; what is not lost is the interface.
			fprintf(stderr, "addon: %s says it is not safe to unload; keeping the library mapped\n", slot->id);
		}
	} else {
		fprintf(stderr, "addon: %s has no stop hook; its threads may still be running\n", slot->id);
	}

	// Whatever the service table still points at in this library. Unregistered
	// here rather than trusted to the addon's stop(): a stale table entry is a
	// dereference of unmapped memory on the next star, and the cost of asking
	// twice is nothing (the call by id is a no-op when absent).
	service_unregister(slot->id);

	return slot_release(slot, safe);
}

// The same, for a page the user walked away from. The order is the card's; the
// failure policy is not. A stop() that says "not yet" leaves the slot exactly as
// it was -- screens, widgets, mapping, tile -- and says so once; unmapping a
// library whose worker is still running is a crash, and a tile that stops working
// because the user changed pages is worse than the memory.
static bool addon_unload_on_leave(int index) {
	addon_slot_t *slot = slots[index];
	if (!slot->loaded) {
		return true;
	}

	bool safe = slot->stop ? slot->stop() : true;
	if (!safe) {
		slot->leave_refused = true;
		fprintf(stderr, "addon: %s cannot unload on leave; keeping it loaded\n", slot->id);
		return false;
	}

	slot_forget_screens(slot);
	service_unregister(slot->id);
	return slot_release(slot, true);
}

// ---------------------------------------------------------------------------
// Leaving a page: the opt-in half
//
// The hook the shell calls after every page change (load_screen(), switcher.c).
// An app addon whose manifest says "unload": "leave" is stopped and unmapped as
// soon as none of its screens is on the display; a service is never touched, and
// neither is anything else without the key.
//
// Deferred by one LVGL cycle instead of run inline, for two reasons: the hook is
// reached from a tile's event callback, and the widgets being deleted belong to a
// page that may still have an event in flight; and dlclose() must never run with
// the library's own code on the stack. lv_async_call runs on the GUI thread after
// the current event and timer cycle, which is exactly the boundary wanted.
// ---------------------------------------------------------------------------

static bool offstage_pending;

static void offstage_scan(void) {
	offstage_pending = false;

	lv_obj_t *active = lv_screen_active();
	for (int i = 0; i < slot_count; i++) {
		addon_slot_t *slot = slots[i];
		if (!slot->loaded || slot->is_service || !slot->unload_on_leave || slot->leave_refused) {
			continue;
		}
		// The active object, not "the page we came from": a sub-page an addon
		// opened for itself is still the addon being on display, and the player
		// sheet over it does not change the active screen at all.
		bool on_display = false;
		for (int s = 0; s < slot->screen_count; s++) {
			if (slot->screens[s] && slot->screens[s] == active) {
				on_display = true;
				break;
			}
		}
		if (!on_display) {
			addon_unload_on_leave(i);
		}
	}
}

static void offstage_async(void *user) {
	(void)user;
	offstage_scan();
}

void addon_unload_offstage(void) {
	// One queued scan is enough: it re-reads the active screen when it runs, so a
	// page change in between is covered by it or by the next call.
	if (offstage_pending) {
		return;
	}
	offstage_pending = true;
	if (lv_async_call(offstage_async, NULL) != LV_RESULT_OK) {
		// Out of async slots: nothing is lost, the next page change asks again.
		offstage_pending = false;
		fprintf(stderr, "addon: no room to defer the leave scan\n");
	}
}

// Is the file this slot was opened from still the one on the card? False when
// the card is gone, which is the same answer: nothing there is ours any more.
static bool slot_files_current(const addon_slot_t *slot) {
	char path[ADDON_PATH_MAX];
	snprintf(path, sizeof(path), "%s/addon.so", slot->dir);
	file_id_t now;
	if (!file_id_read(path, &now) || !file_id_equal(&now, &slot->so_id)) {
		return false;
	}
	snprintf(path, sizeof(path), "%s/addon.json", slot->dir);
	if (!file_id_read(path, &now) || !file_id_equal(&now, &slot->manifest_id)) {
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// The scan
// ---------------------------------------------------------------------------

// A slot for a folder that is about to be read. Slots are allocated one at a
// time and never move, because a grid keeps pointers into them; NULL means
// memory is out, which is the registry's only ceiling.
static addon_slot_t *slot_new(void) {
	if (slot_count == slot_cap) {
		int cap = slot_cap ? slot_cap * 2 : 16;
		addon_slot_t **grown = realloc(slots, (size_t)cap * sizeof(*grown));
		if (!grown) {
			return NULL;
		}
		slots = grown;
		slot_cap = cap;
	}
	addon_slot_t *slot = calloc(1, sizeof(*slot));
	if (!slot) {
		return NULL;
	}
	slots[slot_count] = slot;
	return slot;
}

static void slot_read(const char *sd_root, const char *entry_name) {
	addon_slot_t *slot = slot_new();
	if (!slot) {
		fprintf(stderr, "addon: out of memory for the registry; the rest of the folder is not read\n");
		return;
	}

	if (strlen(entry_name) >= sizeof(slot->id)) {
		fprintf(stderr, "addon: '%s' is a longer name than an addon can have\n", entry_name);
		goto drop;
	}
	snprintf(slot->id, sizeof(slot->id), "%s", entry_name);
	snprintf(slot->dir, sizeof(slot->dir), "%s/Addons/%s", sd_root, entry_name);

	char path[ADDON_PATH_MAX];
	snprintf(path, sizeof(path), "%s/addon.json", slot->dir);
	if (!manifest_read(path, slot)) {
		goto drop;
	}
	file_id_read(path, &slot->manifest_id);

	// A manifest with no library behind it is a half-copied folder. The tile
	// would open a sentence about a missing file; better to have no tile.
	snprintf(path, sizeof(path), "%s/addon.so", slot->dir);
	if (!file_exists(path)) {
		fprintf(stderr, "addon: %s has no addon.so\n", slot->id);
		goto drop;
	}
	// Remembered now, so that a tap later can tell whether the file it is about
	// to dlopen() is still this one.
	file_id_read(path, &slot->so_id);

	// A service's paths are the player's business before this library is ever
	// opened: USB export, the sleep timer and the factory reset ask during boot.
	// A cache_path alone counts too: an app addon with a cache to wipe must not
	// have to claim owns_paths (which would mark its files as service tracks).
	if (slot->is_service || slot->owns_count > 0 || slot->cache_path[0]) {
		service_register_paths(slot->id, slot->owns_paths, slot->owns_count,
							   slot->cache_path[0] ? slot->cache_path : NULL);
	}

	// The manifest may name its picture; icon.png is what it is called when it
	// does not say. The picture itself is not opened here -- icon_remember()
	// keeps the name, and a tile decodes it when it is first drawn.
	char icon_name[128] = "icon.png";
	char manifest[ADDON_MANIFEST_MAX];
	snprintf(path, sizeof(path), "%s/addon.json", slot->dir);
	if (read_small_file(path, manifest, sizeof(manifest), NULL)) {
		json_doc_t doc;
		if (json_parse(manifest, &doc)) {
			char named[128] = "";
			if (json_obj_str(&doc, json_root(&doc), "icon", named, sizeof(named)) && named[0]) {
				snprintf(icon_name, sizeof(icon_name), "%s", named);
			}
			json_free(&doc);
		}
	}
	icon_remember(slot, icon_name);

	slot->present = true;
	fprintf(stderr, "addon: %s%s '%s' (%s)\n", slot->id, slot->version[0] ? " " : "", slot->title,
			section_name(slot->section));
	slot_count++;
	return;

drop:
	slots[slot_count] = NULL;
	free(slot);
}

// A second scan does not carry libraries over: a scan happens because the card
// changed (insert, or a card that came back), and a library mapped from the
// previous mount is exactly what must not survive it. The tiles keep their
// place; the code is opened again on the next tap.
static int entry_name_cmp(const void *a, const void *b) {
	return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

void addon_scan(const gui_config_t *cfg) {
	if (!cfg || !cfg->sd_root_path || !cfg->sd_root_path[0]) {
		return; // no card, no place to look: what the registry holds stays
	}

	char dir[ADDON_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s/Addons", cfg->sd_root_path);

	// Read the folder BEFORE the registry is touched. A folder that cannot be
	// read -- card out, not mounted yet, no Addons/ at all -- is not a scan that
	// found nothing, it is a scan that could not look, and replacing a good
	// registry with an empty one is how the tiles disappeared for good after a
	// card was pulled and put back.
	DIR *d = opendir(dir);
	if (!d) {
		fprintf(stderr, "addon: cannot read %s: %s\n", dir, strerror(errno));
		return;
	}

	// Whichever pictures are still decoded belong to the previous registry; the
	// pointers the pages hold are about to be dropped anyway.
	registry_clear();

	// Kept for addon_card_changed(): the panel does not change while the player
	// runs, and the mount point may (a card under another firmware name).
	// memcpy and not assignment: the fields of gui_config_t are const, so the
	// structure cannot be assigned to, only copied into.
	if (cfg != &scanned_cfg) {
		memcpy(&scanned_cfg, cfg, sizeof(scanned_cfg));
	}
	// The root is copied into our own buffer and the structure pointed at it:
	// the caller's cfg may be a copy on a stack that is gone by the time an
	// addon reads host->cfg or host->sd_root. Never through snprintf() when the
	// two are already the same buffer -- that is a copy onto itself, it is
	// undefined, and glibc answers it with an empty string, which then turns
	// every addon path into "/Addons/...".
	if (cfg->sd_root_path != scanned_root) {
		snprintf(scanned_root, sizeof(scanned_root), "%s", cfg->sd_root_path);
	}
	scanned_cfg.sd_root_path = scanned_root;

	host.id = NULL;
	host.dir = NULL;
	host.sd_root = scanned_root;
	host.cfg = &scanned_cfg;

	// The names first, sorted, so which addons are read and in what order does
	// not depend on the filesystem's own ordering. There is no ceiling here:
	// slots cost a little memory each and the allocation is the only limit.
	char **names = NULL;
	int name_count = 0;
	int name_cap = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.') {
			continue;
		}
		char sub[ADDON_PATH_MAX];
		snprintf(sub, sizeof(sub), "%s/%s", dir, e->d_name);
		struct stat st;
		if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode)) {
			continue;
		}
		if (name_count == name_cap) {
			int cap = name_cap ? name_cap * 2 : 16;
			char **grown = realloc(names, (size_t)cap * sizeof(*grown));
			if (!grown) {
				break;
			}
			names = grown;
			name_cap = cap;
		}
		char *copy = strdup(e->d_name);
		if (!copy) {
			break;
		}
		names[name_count++] = copy;
	}
	closedir(d);

	if (name_count > 1) {
		qsort(names, (size_t)name_count, sizeof(*names), entry_name_cmp);
	}
	for (int i = 0; i < name_count; i++) {
		slot_read(scanned_root, names[i]);
		free(names[i]);
	}
	free(names);

	if (slot_count > 0) {
		info = calloc((size_t)slot_count, sizeof(*info));
		if (!info) {
			fprintf(stderr, "addon: out of memory for %d info entries\n", slot_count);
			return;
		}
	}
	for (int i = 0; i < slot_count; i++) {
		info[i].id = slots[i]->id;
		info[i].title = slots[i]->title;
		info[i].section = slots[i]->section;
		info[i].icon = slots[i]->icon;
		info[i].order = slots[i]->order;
		info[i].is_service = slots[i]->is_service;
		info[i].owns_count = slots[i]->owns_count;
		info[i].owns_paths = slots[i]->owns_paths;
		info[i].cache_path = slots[i]->cache_path[0] ? slots[i]->cache_path : NULL;
	}
}

// The card came or went. Called from the storage layer, on its own thread: the
// folder is read and the pages are rebuilt on the UI thread, because both touch
// LVGL.
static void card_changed_on_ui(void *user) {
	(void)user;
	// Nothing mapped from the previous mount survives an insert. Even when the
	// files look identical the mapping points at the mount that has gone, and a
	// second dlopen() of the same path would put two copies of one addon in the
	// process -- two sets of statics, two workers, one set of files. The tiles
	// are rebuilt below and the code is opened again on the next tap.
	for (int i = 0; i < slot_count; i++) {
		addon_unload(i);
	}
	// scanned_cfg already holds the root, in scanned_root: handing addon_scan()
	// a stack copy of it would only re-introduce the pointer that has to outlive
	// the call.
	addon_scan(&scanned_cfg);
	if (refresh_hook) {
		refresh_hook();
	}
}

void addon_card_changed(const char *root) {
	if (root && root[0]) {
		snprintf(scanned_root, sizeof(scanned_root), "%s", root);
	}
	gui_post(card_changed_on_ui, NULL);
}

// Synchronous on purpose. The storage layer calls this on its way to unmounting
// the card, and the unmount has to happen after the last mapping of a file on
// that card is gone: otherwise umount(2) fails with EBUSY, the fallback is
// MNT_DETACH, and the dead filesystem stays alive inside the process, blocking
// every read that still lands on it.
//
// The wait is bounded: a GUI thread stuck in an operation of its own must not
// take the storage thread -- and with it the whole card path -- down with it.
#define ADDON_UNLOAD_WAIT_MS 4000

static void card_gone_on_ui_checked(void *user) {
	bool *ok = user;
	*ok = true;
	for (int i = 0; i < slot_count; i++) {
		if (!addon_unload(i)) {
			*ok = false; // a library stayed mapped: the unmount will fall back
		}
	}
	registry_clear();
	if (refresh_hook) {
		refresh_hook();
	}
}

bool addon_card_gone(void) {
	bool ok = false;
	if (!gui_call(card_gone_on_ui_checked, &ok, ADDON_UNLOAD_WAIT_MS)) {
		fprintf(stderr, "addon: the card is leaving before the addons could be unloaded\n");
		return false;
	}
	return ok;
}

int addon_count(void) { return slot_count; }

const addon_info_t *addon_get(int index) {
	if (!info || index < 0 || index >= slot_count) {
		return NULL;
	}
	return &info[index];
}

void sonix_addon_own_screen(const char *id, lv_obj_t *screen) {
	if (!id || !id[0] || !screen) {
		return;
	}
	for (int i = 0; i < slot_count; i++) {
		if (strcmp(slots[i]->id, id) != 0) {
			continue;
		}
		for (int s = 0; s < slots[i]->screen_count; s++) {
			if (slots[i]->screens[s] == screen) {
				return; // registered twice: the list is a set
			}
		}
		if (slots[i]->screen_count >= ADDON_SCREENS_MAX) {
			fprintf(stderr, "addon: %s owns more than %d screens; '%p' will not be unloaded\n", id,
					ADDON_SCREENS_MAX, (void *)screen);
			return;
		}
		slots[i]->screens[slots[i]->screen_count++] = screen;
		return;
	}
	fprintf(stderr, "addon: '%s' registered a screen but is not in the registry\n", id);
}

// ---------------------------------------------------------------------------
// Opening one
// ---------------------------------------------------------------------------

static void open_failed(const addon_slot_t *slot, const char *why) {
	// One key for all of it: what an addon writer gets wrong is a wrong API
	// number, a missing symbol, an init() that gives up, and the sentence
	// names the addon and the reason either way.
	char message[320];
	lv_snprintf(message, sizeof(message), tr("addon_start_failed"), slot->title,
				why && why[0] ? why : "no reason");
	gui_notify_popup(message);
}

static bool lib_open(addon_slot_t *slot) {
	if (slot->api != 1 && slot->api != SONIX_ADDON_API) {
		fprintf(stderr, "addon: %s asks for API %d, this player speaks %d or 1\n", slot->id, slot->api,
				SONIX_ADDON_API);
		open_failed(slot, "API mismatch");
		return false;
	}
	uint32_t api = (uint32_t)slot->api;

	char path[ADDON_PATH_MAX];
	snprintf(path, sizeof(path), "%s/addon.so", slot->dir);

	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!handle) {
		const char *why = dlerror();
		fprintf(stderr, "addon: dlopen %s: %s\n", path, why ? why : "no reason given");
		// dlerror() prefixes its sentence with the path of the library -- once,
		// and sometimes twice -- and the user is looking at the addon's name
		// already: what is useful starts after the last "addon.so: ".
		const char *detail = why;
		if (why) {
			const char *at = strstr(why, "addon.so: ");
			if (at) {
				detail = at + strlen("addon.so: ");
			}
		}
		open_failed(slot, detail);
		return false;
	}

	dlerror();
	sonix_addon_entry_fn entry = (sonix_addon_entry_fn)(void (*)(void))dlsym(handle, "sonix_addon_entry");
	const char *why = dlerror();
	if (!entry || why) {
		fprintf(stderr, "addon: %s has no sonix_addon_entry\n", path);
		dlclose(handle);
		open_failed(slot, "sonix_addon_entry");
		return false;
	}

	const sonix_addon_t *lib = entry(api);
	if (!lib) {
		fprintf(stderr, "addon: %s refused API %u\n", path, api);
		dlclose(handle);
		open_failed(slot, "API mismatch");
		return false;
	}
	if (lib->api != api || !lib->init) {
		fprintf(stderr, "addon: %s returned a descriptor for API %u with no init\n", path, lib->api);
		dlclose(handle);
		open_failed(slot, "API mismatch");
		return false;
	}

	// The way out, and the reason a library is allowed in at all: without a stop
	// hook it could never be unloaded, so it would pin the card and outlive every
	// removal. Refused at the door rather than discovered at the worst moment.
	dlerror();
	sonix_addon_stop_entry_fn stop_entry = (sonix_addon_stop_entry_fn)(void (*)(void))dlsym(handle, SONIX_ADDON_STOP_ENTRY);
	if (!stop_entry || dlerror()) {
		fprintf(stderr, "addon: %s has no %s\n", path, SONIX_ADDON_STOP_ENTRY);
		dlclose(handle);
		open_failed(slot, "not hot-pluggable: no stop hook");
		return false;
	}
	const sonix_addon_stop_t *stop = stop_entry(api);
	if (!stop || stop->api != api || !stop->stop) {
		fprintf(stderr, "addon: %s offered no usable stop hook\n", path);
		dlclose(handle);
		open_failed(slot, "stop hook: API mismatch");
		return false;
	}

	// The service half, if there is one. A second symbol rather than a field in
	// sonix_addon_t, so that an app addon built before services existed keeps
	// loading: its absence is the answer "an app".
	dlerror();
	sonix_addon_service_entry_fn service_entry =
		(sonix_addon_service_entry_fn)(void (*)(void))dlsym(handle, SONIX_ADDON_SERVICE_ENTRY);
	if (!dlerror() && service_entry) {
		const sonix_addon_service_t *service = service_entry(api);
		if (service && service->id) {
			service_register(service);
		} else if (slot->is_service) {
			fprintf(stderr, "addon: %s says it is a service but exports no table\n", slot->id);
		}
	}

	// Copied: the descriptor lives in the library, and the shell reads it on
	// every tile tap; a copy keeps that read in our own memory.
	slot->lib_copy = *lib;
	slot->lib = &slot->lib_copy;
	slot->stop_lib = stop;
	slot->stop = stop->stop;
	slot->handle = handle;

	host.id = slot->id;
	host.dir = slot->dir;

	lv_obj_t *screen = slot->lib_copy.init(&host);
	if (!screen) {
		fprintf(stderr, "addon: %s init() gave no screen\n", slot->id);
		slot->lib = NULL;
		slot->handle = NULL;
		slot->stop = NULL;
		slot->stop_lib = NULL;
		dlclose(handle);
		open_failed(slot, "init failed");
		return false;
	}
	slot->screen = screen;
	// The shell knows this one by return value; the rest, if any, arrive through
	// sonix_addon_own_screen() as the addon opens them. Appended to whatever the
	// addon registered while init() ran -- overwriting the list here would throw
	// away the sub-screens a well-behaved addon had just registered.
	sonix_addon_own_screen(slot->id, screen);

	// What is open is what was on the card at this moment: re-read the identity
	// after the dlopen(), so that the next tap compares against the file that was
	// actually mapped rather than one the scan saw a copy ago.
	file_id_read(path, &slot->so_id);
	snprintf(path, sizeof(path), "%s/addon.json", slot->dir);
	file_id_read(path, &slot->manifest_id);

	slot->loaded = true;
	fprintf(stderr, "addon: %s opened\n", slot->id);
	return true;
}

bool addon_open(int index) {
	if (index < 0 || index >= slot_count) {
		return false;
	}
	addon_slot_t *slot = slots[index];

	if (slot->unload_refused) {
		// Its stop() said a thread was still inside the library, so the mapping
		// was kept and this addon spends the rest of the run unavailable. Opening
		// it again would build a second copy of everything on top of the first.
		fprintf(stderr, "addon: %s was left loaded and is not opened again\n", slot->id);
		return false;
	}

	// Hot-plug: the tile is the point where the question "is this still the
	// library on the card?" gets answered. An addon copied over adb, downloaded
	// over the network or carried in on a card runs the new code here, with no
	// restart of the player -- which is what an addon folder is for.
	if (slot->loaded && !slot_files_current(slot)) {
		fprintf(stderr, "addon: %s changed on the card, reloading\n", slot->id);
		if (!addon_unload(index)) {
			// stop() said a thread is still inside the library. Unloading was
			// refused and the mapping kept: opening a fresh copy on top of it
			// would be two of everything, which is the case unload_refused
			// exists to prevent -- so check it here, not only on entry.
			fprintf(stderr, "addon: %s could not be reloaded; the old library stays\n", slot->id);
			return false;
		}
	}

	if (!slot->loaded && !lib_open(slot)) {
		return false;
	}
	if (!slot->screen || !gui_obj_alive(slot->screen)) {
		// The addon's screen was deleted while it was open -- by a bug in the
		// addon, since only the addon knows about it. Say so instead of
		// switching to a dangling pointer.
		fprintf(stderr, "addon: %s screen is gone\n", slot->id);
		open_failed(slot, "screen missing");
		return false;
	}
	switch_screen(slot->screen);
	if (slot->api == 1) {
		char message[320];
		lv_snprintf(message, sizeof(message), tr("addon_api_old_warning"), slot->title);
		gui_notify_popup(message);
	}
	return true;
}

// ---------------------------------------------------------------------------
// The tiles
// ---------------------------------------------------------------------------

static void addon_tile_cb(void *user) {
	addon_open((int)(intptr_t)user);
}

int addon_fill_entries(addon_section_t section, void *entries, int max) {
	grid_entry_t *out = entries;
	int n = 0;
	for (int i = 0; i < slot_count && n < max; i++) {
		addon_slot_t *slot = slots[i];
		if (slot->section != section) {
			continue;
		}
		slot->action.fn = addon_tile_cb;
		slot->action.arg = (void *)(intptr_t)i;
		grid_entry_t entry = {
			.label = slot->title,
			.icon = slot->icon, // the fallback, until a tile draws it
			.target = NULL,
			.action = NULL,
			.action_user = &slot->action,
			.order = slot->order,
			.icon_draw = addon_icon_draw,
			.icon_user = slot,
			.icon_gone = addon_icon_gone,
		};
		out[n++] = entry;
	}
	return n;
}
