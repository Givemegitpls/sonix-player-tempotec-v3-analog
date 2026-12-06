/*
 * This file is largely LLM-written, be warned
 */

#include "power.h"

// LVGL 9.2 made lv_timer_t opaque. There is a lv_timer_set_period() but no
// getter, and both places here have to read the period before changing it.
#include "lvgl/src/misc/lv_timer_private.h"

#include "src/system/audio/waveform.h"
#include "src/system/device/ota.h"
#include "src/system/device/system.h"

#include <dirent.h>
#include <sys/reboot.h>
#include <sys/stat.h>

#include "src/system/audio/alsa-controls.h"
#include "src/system/audio/audio.h"
#include "src/system/audio/headset.h"
#include "src/system/library/audiobookdb.h"
#include "src/system/device/clock.h"
#include "src/system/playback/device_state.h"
#include "src/system/remote/dlna.h"
#include "src/system/remote/sonixlink.h"
#include "src/system/streaming/service.h"
#include "src/system/streaming/podcastcache.h"
#include "src/system/streaming/podcastdl.h"
#include "src/system/device/adb.h"
#include "src/system/library/library.h"
#include "src/system/remote/airplay.h"
#include "src/system/streaming/radio.h"
#include "src/system/net/wifi.h"
#include "src/system/net/wifitransfer.h"

#include "src/system/listenbrainz/listenbrainz.h"
#include "src/system/bluetooth/bluetooth.h"
#include "src/system/bluetooth/btreceiver.h"
#include "src/system/core/config.h"
#include "src/system/core/frameprof.h"
#include "src/system/core/logging.h"
#include "src/system/device/usb.h"
#include "src/system/audio/usbdac.h"
#include "src/system/audio/metronome.h"
#include "src/system/device/led.h"
#include "src/system/device/sysinfo.h"
#include "src/system/device/axpcharge.h"
#include "src/gui/shell/gui.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// How often the power state machine polls. Kept short so a power-button press
// feels responsive; the work done per tick is trivial.
#define POWER_TICK_MS 250
// The same tick with the panel dark (power_slow_in_standby). The power button
// does not wait for it (power_notify_power_button readies the timer), so it
// only paces the idle counters, the radio park, the suspend and the charge
// limit, which count in seconds.
#define POWER_TICK_STANDBY_MS 1000

// How long ago a marker was stamped, from the tick the caller is working with.
//
// A mark can be a fraction ahead of `now`: the tick reads lv_tick_get() once at
// the top and carries that value through, while power_screen_off() -- called
// from inside the very same tick -- stamps its markers with a fresh
// lv_tick_get(). A plain unsigned `now - mark` would then read as forty-nine
// days rather than as minus one, so the difference is taken signed and clamped
// at zero.
static uint32_t since(uint32_t mark, uint32_t now) {
	int32_t elapsed = (int32_t)(now - mark);
	return elapsed > 0 ? (uint32_t)elapsed : 0;
}

// The dimmest level offered on the slider. Zero would be accepted by the
// backlight driver and put the PWM out, but it would leave a black screen on a
// fully powered panel: turning the screen off is the blank node's job.
#define BRIGHTNESS_MIN 1
#define BRIGHTNESS_MAX_DEFAULT 100

// The two blank levels written to the framebuffer node, spelled out here
// rather than pulled in from linux/fb.h so the host build compiles unchanged.
#define FB_BLANK_UNBLANK 0
#define FB_BLANK_POWERDOWN 4

// Never treat a backlight level below this as a valid "on" level. Guards against
// adopting a leftover dim value -- e.g. a previous run that exited with the
// screen off left the panel at BRIGHTNESS_MIN -- which would make "screen on"
// come back essentially black (backlight technically on, but too dim to see).
#define BRIGHTNESS_ON_FLOOR 20

// How long a screen-off keeps the panel powered, backlight off, so that a wake
// inside it needs no unblank (see panel_blank_now). The user chose 60, provided the
// panel costs under 15 mA (being measured).
#define WAKE_FAST_DEFAULT_S 60

// Bluetooth. A firmware whose /etc/init.d/S80_bt_init has not been replaced
// still powers the chip up at every boot -- rfkill on, patchram, bluetoothd,
// bluealsa -- whether anything uses it or not. Putting it back down is
// bluetooth.c's job and not a script's: the firmware's bt_suspend ends with
// `killall dbus-daemon` and would take the bus with it.

// Smooth dim: step size and per-step delay when ramping the backlight down.
// ~17 steps * 12ms ~= 200ms for a full 100->1 fade.
#define FADE_STEP 6
#define FADE_STEP_DELAY_US 12000

// --- Module state (owned by the LVGL/main thread unless noted) ---
static power_config_t g_cfg;
static lv_display_t *g_disp;
static lv_timer_t *g_refr_timer; // display refresh timer, paused while screen is off
static long g_max_brightness = -1;
static lv_timer_t *g_power_timer;
static bool g_screen_on = true;
static uint32_t g_screen_off_at; // lv_tick when the panel last went dark

// The standby countdown: the idle wait before a suspend attempt. It restarts at
// every activity -- something playing, a key, the cable going in or out --
// rather than counting from the screen blank. Pause therefore counts as idle
// (the count advances and the device suspends), while a playing track or a
// cable just unplugged clear it. The short gap between one track and the next
// (gapless load) is far too brief to reach the timeout.
static uint32_t g_mem_active_ms;   // last activity tick, for standby purposes
static bool g_usb_present_last;    // cable state on the previous tick, to spot a change
static bool g_usb_present_known;   // false until the cable has been read at least once


static long g_hw_brightness = -1;	   // last brightness value actually written to sysfs
static uint32_t g_ignore_button_until; // tick until which power presses are absorbed
static uint32_t g_last_active_boot_ms;	// last activity, on a clock that counts suspended time
static bool g_bt_powered_down;			// the boot-time stack has already been put down

// Cross-thread fields: written by input threads, read by the state machine.
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_power_button_pending = false;
static uint32_t g_last_button_activity_ms; // last physical-button/explicit activity

// --- Small sysfs helpers ---
static long read_long_from_file(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) {
		return -1;
	}
	long value = -1;
	if (fscanf(f, "%ld", &value) != 1) {
		value = -1;
	}
	fclose(f);
	return value;
}

static void write_long_to_file(const char *path, long value) {
	FILE *f = fopen(path, "w");
	if (!f) {
		perror("power: open sysfs for write");
		return;
	}
	fprintf(f, "%ld", value); // no trailing newline, matching Rockbox's sysfs writer
	fclose(f);
}

static long brightness_max(void) { return g_max_brightness > 0 ? g_max_brightness : BRIGHTNESS_MAX_DEFAULT; }

// Write a backlight level to sysfs, clamped to [BRIGHTNESS_MIN, max]. No-op on
// the host build (no brightness path), but still tracks the value.
static void backlight_write(long value) {
	long max = brightness_max();
	if (value > max) {
		value = max;
	}
	if (value < BRIGHTNESS_MIN) {
		value = BRIGHTNESS_MIN;
	}
	g_hw_brightness = value;
	if (g_cfg.brightness_path) {
		write_long_to_file(g_cfg.brightness_path, value);
	}
}

// Smoothly ramp the backlight from its current level to target, mirroring the
// stock/Rockbox dim-to-off feel. Blocking, but only for ~200ms during a screen
// transition (the UI isn't visible mid-transition anyway).
static void fade_to(long target) {
	if (g_hw_brightness < 0) {
		backlight_write(target);
		return;
	}
	int dir = (target > g_hw_brightness) ? 1 : -1;
	while (g_hw_brightness != target) {
		long next = g_hw_brightness + dir * FADE_STEP;
		if ((dir > 0 && next > target) || (dir < 0 && next < target)) {
			next = target;
		}
		backlight_write(next);
		if (g_hw_brightness != target) {
			usleep(FADE_STEP_DELAY_US);
		}
	}
}

// Turn the panel on and off through the framebuffer blank node.
//
// Off is FB_BLANK_POWERDOWN and not FB_BLANK_NORMAL, because the two drivers
// behind the node read the value differently. The display driver only tests
// for non-zero, so either value stops the controller, drops its clock and
// calls the panel's power-off -- reset low, VCC and VCCIO opened at the PMIC.
// The touch driver compares against POWERDOWN exactly, and does nothing at
// all for the other blank levels: with NORMAL the controller kept scanning
// and holding its rail up for a screen nobody could see.
//
// What it does on the way down is its own decision, taken from the gesture
// flag set just before the blank: doze when double-tap wake is on, a full
// power-off when it is not. The backlight follows either way -- its driver
// takes the blank as a reason to put the PWM at zero.
// True while the model powers the panel down on screen-off, whichever way it
// does it: the framebuffer blank node (blank_path) or the vendor SET_SLEEP
// ioctl. The two paths share everything around the call -- the repaint and pan
// on the way back, the touch controller, the standby countdown.
static bool panel_blanking(void) { return g_cfg.blank_path != NULL || g_cfg.panel_sleep_ioctl != 0; }

static void screen_power(bool on) {
	// The vendor path first: a board whose stock firmware powers the panel down
	// with the SET_SLEEP ioctl. The kernel does the whole power cycle there
	// (jzfb_suspend/jzfb_resume: the DMA wait, LCDC_CTRL.ENA, the LCD clocks,
	// the AXP2101 rails, the reset line, the touch controller), so this is one
	// call and none of it is FBIOBLANK -- see docs/PANEL-POWER.md.
	if (g_cfg.panel_sleep_ioctl) {
		// The framebuffer main.c already holds: opening it again would re-run
		// the driver's panel init, which is not something to do around a
		// sleep/unblank pair.
		if (g_cfg.fb_fd < 0) {
			// Not once per call: this runs on every screen cycle. The panel
			// cannot be powered down at all without the descriptor, so the
			// screen-off is a backlight-off over a live, scanning panel -- the
			// case that has to be visible in the log rather than guessed at.
			static bool warned;
			if (!warned) {
				fprintf(stderr, "power: no framebuffer descriptor: the panel cannot be powered %s\n",
						on ? "on" : "down");
				warned = true;
			}
			return;
		}
		int value = on ? 0 : 1;
		if (ioctl(g_cfg.fb_fd, (unsigned long)g_cfg.panel_sleep_ioctl, &value) != 0) {
			fprintf(stderr, "power: SET_SLEEP(%d): %s\n", value, strerror(errno));
		}
		return;
	}

	if (!g_cfg.blank_path) {
		return;
	}
	write_long_to_file(g_cfg.blank_path, on ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN);
}

// Enable/disable every LVGL input device (i.e. the touchscreen). Physical
// buttons live in their own threads and are unaffected, so volume/power keys
// keep working while the screen is off -- only stray touches are ignored.
//
// On the way back, a finger already on the panel is not a tap on the page.
// A double-tap wake fires on the second tap's touch-down, and that tap is
// usually still down when the panel comes back 60 ms later: LVGL would see it
// as a fresh press and click whatever lies under it on release. The position
// it reports is not to be trusted either: one the controller sent in doze, or
// the last touch before the blank, which is often the switch that was just
// turned on (the Wi-Fi transfer page's own, for one), which the wake would
// then turn straight off. lv_indev_wait_release() drops that press up to its
// release; with no finger down it clears on the first read and the next tap
// goes through as usual.
static void set_indevs_enabled(bool enable) {
	lv_indev_t *indev = lv_indev_get_next(NULL);
	while (indev) {
		lv_indev_enable(indev, enable);
		if (enable && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
			lv_indev_wait_release(indev);
		}
		indev = lv_indev_get_next(indev);
	}
}

// CLOCK_BOOTTIME, which -- unlike lv_tick_get()'s CLOCK_MONOTONIC -- keeps
// counting while the SoC is suspended. Everything measured in wall-clock
// terms (the automatic shutdown) has to use this one, or a device that spends
// the night suspended would come back thinking no time had passed.
static uint32_t boottime_ms(void) {
	struct timespec ts;
#ifdef CLOCK_BOOTTIME
	if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
		return (uint32_t)(ts.tv_sec * 1000) + (uint32_t)(ts.tv_nsec / 1000000);
	}
#endif
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000) + (uint32_t)(ts.tv_nsec / 1000000);
}

// current idle time in ms considering both touch (LVGL) and physical buttons
static uint32_t input_idle_ms(uint32_t now) {
	uint32_t touch_idle = lv_display_get_inactive_time(g_disp);

	pthread_mutex_lock(&g_lock);
	uint32_t btn_idle = now - g_last_button_activity_ms;
	pthread_mutex_unlock(&g_lock);

	return touch_idle < btn_idle ? touch_idle : btn_idle;
}

static bool g_screen_on_hold;
static bool g_screen_view_hold; // see power_hold_screen_for_view

// ---------------------------------------------------------------------------
// charge limit
//
// Holding the battery below full, and doing it in a way that cannot leave the
// player unable to charge. The node is not on every firmware build, so when it
// is missing the setting is remembered but cannot be enforced, and the settings
// page says so rather than pretending.
// ---------------------------------------------------------------------------

// How charging is stopped on this board: the AXP2101's constant charge current
// (REG62h, bits 4..0), written through the power-supply property the vendor
// driver maps it to.
//
// The same PMIC has a second switch, charge_control_limit_max, whose value 100
// clears MODULE_EN_CHARGE (REG18h bit 1) -- and, in the same write, drops the
// input current limit to 100 mA (REG16h). That second half starves the system
// as well as the battery, so a player held off that way can neither charge nor
// run reliably from the cable. Writing 0 to the charge *current* instead
// touches only what goes into the cell, and the input path stays where the
// firmware set it (500 mA), so the player keeps running from the cable while
// the battery is held.
//
// Verified on the device (2026-10-24) through the driver's raw register node,
// /sys/class/axp/axp_reg: 700 mA reads back REG[0x62]=0x0d, a write of 0 gives
// REG[0x62]=0x00, restoring gives 0x0d again, and REG[0x16] does not move.
//
// For anyone reading the battery's current from sysfs: axp_battery's
// current_now is the constant BAT_CURRENT_NOW from the driver (200000), not a
// measurement, which is why it does not move with the load.
#define CHARGE_CURRENT_NODE "/sys/class/power_supply/usb/constant_charge_current_max"
// What to restore when the limit lets go: the firmware's own value when it can
// be read, this when it cannot (the property's ceiling, 1000 mA, is above what
// the stock firmware charges at).
#define CHARGE_CURRENT_DEFAULT_MA 780

static const char *g_charge_node;	 // the writable node, NULL if there is none
static long g_charge_current = CHARGE_CURRENT_DEFAULT_MA; // mA to resume with
static int g_charge_limit = 100;	 // 100 = charge to full
static bool g_charging_suspended;

// Set while something has deliberately forbidden charging regardless of the
// battery level -- DAC mode with the charger switched off. Kept separate from
// g_charging_suspended, which is the automatic limit doing its job: the tick
// must not undo a choice the user made.
static bool g_charging_blocked;


static void find_charge_node(void) {
	static bool searched;
	if (searched) {
		return;
	}
	searched = true;

	if (access(CHARGE_CURRENT_NODE, W_OK) != 0) {
		printf("power: %s is not writable; the charge limit cannot be enforced\n", CHARGE_CURRENT_NODE);
		return;
	}

	// The value to come back to. Read before the first write, and never 0: a
	// node already at 0 means something else has charging held, and resuming
	// into 0 would leave it held for ever.
	long current = read_long_from_file(CHARGE_CURRENT_NODE);
	if (current > 0) {
		g_charge_current = current;
	}

	g_charge_node = CHARGE_CURRENT_NODE;
	printf("power: charge limit will use %s (%ld mA to resume)\n", g_charge_node, g_charge_current);
}

bool power_charge_limit_supported(void) {
	find_charge_node();
	return g_charge_node != NULL;
}

int power_get_charge_limit(void) { return g_charge_limit; }

bool power_charging_held(void) { return g_charging_suspended || axpcharge_holding(); }

static void charger_run(bool run);

void power_charging_release(void) {
	find_charge_node();
	if (!g_charge_node) {
		return;
	}
	charger_run(true);
	g_charging_suspended = false;
}

void power_set_charge_limit(int percent) {
	if (percent < 80) {
		percent = 80;
	}
	if (percent > 100) {
		percent = 100;
	}
	g_charge_limit = percent;
}

static void charger_run(bool run) {
	if (g_charge_node) {
		write_long_to_file(g_charge_node, run ? g_charge_current : 0);
	}
}

// Called from the tick, and from anything that changes one of the inputs.
//
// One place decides, and it decides from scratch every time rather than from
// what the last decision was: the charger is written only when the answer has
// changed, so this can be called as often as anything likes.
static void apply_charge_limit(void) {
	find_charge_node();
	if (!g_charge_node) {
		return;
	}

	bool allow;
	if (!usb_vbus_present()) {
		// No cable, nothing to hold off -- and this is the case that must not
		// be got wrong. The bit survives the charger being unplugged, so a
		// player that left it off would meet the next cable with a charger that
		// does nothing, until the next reboot reset it.
		allow = true;
	} else if (g_charging_blocked) {
		// DAC mode with charging switched off. Outranks the percentage limit
		// and outlasts it: the tick must not undo a choice the user made.
		allow = false;
	} else if (g_charge_limit >= 100) {
		allow = true;
	} else {
		const char *level = read_battery_percent();
		if (!level || level[0] < '0' || level[0] > '9') {
			return; // no reading to judge by; leave the charger as it is
		}
		int percent = atoi(level);
		// Three percent of hysteresis, so it does not chatter at the boundary.
		allow = g_charging_suspended ? percent <= g_charge_limit - 3 : percent < g_charge_limit;
	}

	// Written once at startup whatever the answer, so the player's idea of the
	// charger and the charger agree from the first tick rather than from the
	// first change.
	static bool ever_written;
	if (ever_written && !allow == g_charging_suspended) {
		return; // already where it should be
	}
	ever_written = true;

	charger_run(allow);
	g_charging_suspended = !allow;
	printf("power: charging %s\n", allow ? "on" : "held off at the limit");
}

// Forbids or allows charging outright, on top of whatever the percentage limit
// is doing. DAC mode is the one caller: the choice is the user's and the
// percentage limit must not undo it.
void power_set_charging_allowed(bool allowed) {
	find_charge_node();
	g_charging_blocked = !allowed;

	if (!g_charge_node) {
		printf("power: charging cannot be controlled on this firmware\n");
		return;
	}

	printf("power: charging %s\n", allowed ? "allowed again" : "forbidden");
	apply_charge_limit(); // one place decides, including this

}

// ---------------------------------------------------------------------------
// automatic shutdown
// ---------------------------------------------------------------------------

static bool g_auto_off_enabled;
static uint32_t g_auto_off_ms;

// ---------------------------------------------------------------------------
// Why a naive suspend-to-RAM does not work here
//
// Of the whole audio chain, the only module without suspend/resume callbacks is
// soc_aic, the I2S controller -- a block inside the SoC, so precisely the one
// that loses its registers when the SoC powers down. Nothing reprograms it on
// resume, and the first snd_pcm_open opens a device whose driver believes it is
// configured and whose hardware is not, which takes the device down. Reloading
// the module is no way out either: `rmmod soc_aic` followed by `insmod` crashes
// the device even cold, with no suspend involved, and soc_aic.ko exposes no
// power parameters.
//
// So most of the saving comes from cutting wake-ups -- screen off, Wi-Fi
// parked, Bluetooth down, timers paused -- and the
// suspend sequence further down tears the audio context all the way down before
// writing `mem`.
// ---------------------------------------------------------------------------

void power_set_auto_off(bool enabled, uint32_t minutes) {
	g_auto_off_enabled = enabled;
	g_auto_off_ms = minutes * 60u * 1000u;
}


static bool g_double_tap_wake; // rearmed at every blank; see power_set_double_tap_wake

// ---------------------------------------------------------------------------
// The headphone remote across a suspend
//
// The inline-remote module (see headset.h) reports a volume-up press as the
// device comes back from `mem`, while the audio route is re-initialised, and
// never the release that goes with it. Taken at its word that is a key held
// down: the volume climbs a step every 70 ms, all the way to the top, until the
// headphones are pulled out. So the remote's keys are not listened to from just
// before the write that suspends until a moment after the wake.
//
// Before and not only after: whatever the module reports while resuming is
// queued in the kernel and can be read by the input thread before this one has
// returned from the write.
// ---------------------------------------------------------------------------

#define HEADSET_SETTLE_MS 1500

static int g_headset_sleeping;			// set across the `mem` write
static uint32_t g_headset_settled_at;	// CLOCK_MONOTONIC, ms; 0 before any wake

static uint32_t monotonic_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000) + (uint32_t)(ts.tv_nsec / 1000000);
}

bool power_headset_keys_settling(void) {
	if (__atomic_load_n(&g_headset_sleeping, __ATOMIC_ACQUIRE)) {
		return true;
	}
	uint32_t settled_at = __atomic_load_n(&g_headset_settled_at, __ATOMIC_ACQUIRE);
	return settled_at != 0 && (int32_t)(settled_at - monotonic_ms()) > 0;
}

static void headset_keys_sleep(void) { __atomic_store_n(&g_headset_sleeping, 1, __ATOMIC_RELEASE); }

// The window is set before the flag comes down, so there is no moment between
// the two in which a key from the wake would be taken.
static void headset_keys_wake(void) {
	uint32_t at = monotonic_ms() + HEADSET_SETTLE_MS;
	__atomic_store_n(&g_headset_settled_at, at ? at : 1, __ATOMIC_RELEASE);
	__atomic_store_n(&g_headset_sleeping, 0, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------------------
// Parking the radio
//
// The stock player switches Wi-Fi off before every suspend (0x47f730 ->
// system_if_wifi_turn_off, and it waits up to a second for the confirmation)
// and switches it back on afterwards if the setting says so. An associated
// CYW43438 is 20-40 mA of the standby budget, and the SDIO rail it hangs off
// is deliberately kept alive across a suspend (msc0_keep_power_in_suspend=y),
// so nothing else is going to save it.
//
// Not on every screen-off, though: the screen goes dark after thirty seconds
// and a pocket-check a minute later would find the radio re-associating for no
// reason. Only after the screen has been dark this long with nothing playing.
//
// Sixty seconds, the same wait the suspend uses, and the same wait for both
// radios: a minute after the screen goes dark, anything nobody is using goes
// off -- Bluetooth first, then Wi-Fi, then the SoC itself if the Standby toggle
// allows it. The radios do not wait for that toggle, and with them off the
// suspend becomes possible in the first place.
#define RADIO_PARK_AFTER_MS_DEFAULT (60 * 1000)
static uint32_t g_radio_park_after_ms = RADIO_PARK_AFTER_MS_DEFAULT;

// No settings switch for this: parking is always on, and the two in_use() tests
// below are the only places that decide when not to switch off.
static bool g_wifi_parked; // this module switched it off, so it switches it back on
static bool g_bt_parked;

// Whether what is playing right now comes off the network. The download flags
// tested by wifi_in_use() do not cover it: they are raised while a fetch is
// wanted and dropped as soon as the bytes are in, so an album whose next track
// is already cached looks exactly like an idle device -- and parking the radio
// there means the track after that never arrives. What decides is who owns the
// file being played.
//
// radio_is_playing(), not radio_is_active(): a station merely loaded and
// stopped uses nothing, and counting it as in-use would leave the radio on and
// the automatic shutdown disabled for the rest of the day after one listen.
static bool streaming_playback_active(void) {
	if (radio_is_playing()) {
		return true;
	}
	if (audio_get_status() == AUDIO_STATUS_STOPPED) {
		return false;
	}

	char path[512];
	audio_get_current_file(path, sizeof(path));
	if (!path[0]) {
		return false;
	}
	return service_owns(path) || podcastcache_owns(path);
}

// Whether the network is the point rather than an idle drain: an AirPlay
// receiver waiting to be found, a DLNA server, a browser halfway through an
// upload, a station streaming, a Qobuz/Tidal/podcast fetch or a Last.fm request
// in flight.
//
// The *_network_wanted() halves matter as much as the downloading ones: between
// the end of one track and the first bytes of the next there is an HTTPS request
// during which nothing plays and nothing downloads, and parking the radio in
// that gap stops the next track from ever arriving.
static bool wifi_in_use(void) {
	// A scan or a connect in flight counts as use: parking the radio out from
	// under wpa_supplicant mid-association leaves the driver to sort out a
	// teardown it did not expect.
	return wifi_busy() || wifi_scan_running() || streaming_playback_active() || airplay_get_enabled() ||
		   dlna_get_enabled() || sonixlink_get_enabled() ||
		   wifitransfer_get_enabled() || service_any_downloading() || service_any_network_wanted() ||
		   podcastcache_downloading_id() > 0 || podcastcache_network_wanted() || podcastdl_busy() ||
		   listenbrainz_network_wanted() || ota_busy();
}

// Pushes the next suspend attempt out by the anti-hammer delay. A radio that has
// just been told to go off is still going off: writing `mem` while the SDIO
// chip's teardown is in flight leaves every suspend failing with the main thread
// stuck in D on wait_on_page_bit. The park and the suspend both fall due sixty
// seconds after the screen goes dark, so without this they would land on the
// same tick.
static void mem_defer_after_radio_change(void);

// Takes Wi-Fi down and records that this module did it, so the same module puts
// it back. Shared by the idle timer below and the suspend path.
static void park_wifi_now(void) {
	if (g_wifi_parked || !wifi_get_enabled()) {
		return;
	}
	g_wifi_parked = true;
	printf("power: Wi-Fi off\n");
	wifi_set_enabled_transient(false);
	mem_defer_after_radio_change();
}

// Bluetooth's own "the point rather than an idle drain": a sink being written
// to, a link that is up at all, a scan or a pairing in flight. A radio with
// nothing on the other end of it is worth exactly as much off as on.
//
// SonixLink switched on counts, as it does for the Wi-Fi radio: a phone can
// reach it over Bluetooth, and a parked radio is one the phone cannot find.
static bool bluetooth_in_use(void) {
	return bluetooth_audio_active() || bluetooth_connected_device(NULL) || bluetooth_scan_running() ||
		   bluetooth_busy() || sonixlink_get_enabled();
}

// Whether the player has anything on. This is what holds the shutdown timer at
// zero, so it is a list of things the player is DOING, which is not the same
// list as "the radio has to stay up".
//
// A pair of headphones merely connected is not on it: a silent link is exactly
// the state the shutdown timer exists for. Nor is an AirPlay or DLNA server
// switched on but idle -- those hold the Wi-Fi radio (see wifi_in_use) without
// holding the device awake, and counting them here would let one forgotten
// toggle disable the automatic shutdown for good.
//
// A key pressed with the screen dark counts. Skipping tracks in a pocket is the
// user doing something, and switching off under their fingers is not what a
// shutdown timer is for.
// The period the tick actually has now (slowed in standby). "Just pressed" is
// measured in ticks, so a slower tick still sees a key pressed between two.
static uint32_t power_tick_ms(void) { return g_power_timer && g_power_timer->period ? g_power_timer->period : POWER_TICK_MS; }

static bool player_is_busy(bool playing, uint32_t input_idle) {
	return playing ||							   // a track or a station
		   input_idle < power_tick_ms() * 4 ||	   // a key just pressed
		   usbdac_is_active() ||				   // a computer feeding the DAC
		   usb_storage_active() ||				   // the card exported over USB
		   audio_external_active() ||			   // a game or the metronome, holding the DAC
		   library_scan_running() ||			   // a scan, which is also writing to the card
		   audiobookdb_scan_running() || wifitransfer_running() || dlna_running() || airplay_running() ||
		   sonixlink_is_connected() || // a phone driving the player, not a switch left on
		   service_any_downloading() || podcastcache_downloading_id() > 0 ||
		   ota_busy(); // a firmware update being fetched
}

static void park_bluetooth_now(void) {
	if (g_bt_parked || !bluetooth_get_enabled()) {
		return;
	}
	g_bt_parked = true;
	printf("power: Bluetooth off\n");
	bluetooth_set_enabled_transient(false);
	mem_defer_after_radio_change();
}

// Everything that holds the Wi-Fi radio up.
//
// The Bluetooth half of it is not a mistake: the two radios sit on one chip.
// Taking Wi-Fi down mid-teardown is the hazard described over park_wifi_now(),
// and `ifconfig wlan0 down` -- which is the whole of the firmware's
// wifi_off.sh -- takes bcmdhd through dhd_stop() on the shared part.
//
// It asks about the LINK and not about sound going over it. With the screen
// already dark and the album finishing, "playing" goes false the instant the
// last track ends, and the very next pass -- 250 ms later -- would otherwise
// park the Wi-Fi radio out from under a live pair of headphones. The cost is
// the Wi-Fi radio staying associated while headphones are connected and quiet;
// the alternative is dropping the link the user is wearing.
static bool wifi_wanted(void) {
	return wifi_in_use() || bluetooth_busy() || bluetooth_audio_active() || bluetooth_connected_device(NULL);
}

// A minute after a radio stops being wanted, it goes off. Not "unless something
// is playing", not "unless the Standby toggle is on" -- a radio with nothing on
// the other end of it is worth exactly as much off as on, and music coming out
// of the jack is no reason to keep the Wi-Fi associated.
//
// The minute runs from the later of two moments: the screen going dark, and the
// radio falling idle. Running it from the screen alone would make the wait
// vanish whenever the two do not coincide -- pausing an internet station an hour
// into a dark screen would take the Wi-Fi down on the next pass. The wait exists
// so that a pause somebody is about to undo does not cost a reassociation.
static uint32_t g_wifi_idle_since;
static uint32_t g_bt_idle_since;

static void park_radios_if_idle(uint32_t now) {
	// Held at now for as long as there is a reason to keep them, so `since`
	// below is "how long has nobody wanted this".
	if (g_screen_on || bluetooth_in_use()) {
		g_bt_idle_since = now;
	}
	if (g_screen_on || wifi_wanted()) {
		g_wifi_idle_since = now;
	}
	if (g_screen_on) {
		return;
	}

	// One radio per pass. Switching a radio off is a job posted to its worker,
	// and the flag this file reads flips before that job has run -- so parking
	// both in the same tick means writing to the SDIO chip while its neighbour's
	// teardown is still in flight, which wedges the suspend path. The next pass
	// is 250 ms away; the second radio can wait for it.
	if (!g_bt_parked && bluetooth_get_enabled() && since(g_bt_idle_since, now) >= g_radio_park_after_ms) {
		fprintf(stderr, "power: parking Bluetooth after %u ms unused\n", since(g_bt_idle_since, now));
		park_bluetooth_now();
		return;
	}

	if (g_wifi_parked || !wifi_get_enabled() || since(g_wifi_idle_since, now) < g_radio_park_after_ms) {
		return;
	}

	fprintf(stderr, "power: parking Wi-Fi after %u ms unused\n", since(g_wifi_idle_since, now));
	park_wifi_now();
}

static void unpark_radios(void) {
	if (g_wifi_parked) {
		g_wifi_parked = false;
		printf("power: Wi-Fi back on\n");
		wifi_set_enabled_transient(true);
	}
	if (g_bt_parked) {
		g_bt_parked = false;
		printf("power: Bluetooth back on\n");
		bluetooth_set_enabled_transient(true);
	}
}

// ---------------------------------------------------------------------------
// Suspend to RAM
//
// The stock firmware's standby writes `mem` 60 seconds after the screen goes
// dark, but only at the end of a precise sequence -- a real player stop, a wait
// for the stopped state, Wi-Fi and Bluetooth already dealt with, and only then
// the write. On resume it reuses nothing: the audio stream restarts from
// scratch (the CS43198's dai_shutdown/dai_prepare redo all the work).
//
// The same sequence is followed here, in the narrowest case:
//
//   * only with nothing playing (stopped or paused): no live music, no radio.
//     Pause is fine -- its PCM is already closed after 5 s and resuming reopens
//     everything from scratch. The only thing that crosses the suspend is RAM,
//     which is preserved.
//   * no live ALSA object: audio_suspend_freeze() also closes the PCM the
//     gapless path holds and waits for the audio thread to let go of everything.
//   * Wi-Fi parked first (an associated chip is 20-40 mA and the network would
//     die in the suspend anyway); with Bluetooth on it does not suspend at all,
//     because its resident daemons have no clean suspend path.
//   * not while a cable is in at all. What it is carrying is reason enough on
//     its own -- the card exported to a host, a computer feeding the DAC, an
//     ADB session -- and a cable that is only charging is reason too: the
//     charge limit is enforced by this file's tick, and the tick does not run
//     while the SoC is suspended.
//   * sync() first: the removable microSD loses power in the suspend
//     (keep_power_in_suspend=0 in the driver's script), so anything bound for it
//     must already have got there.
//
// The wake is the write() returning: the power key and PC28 are wake sources
// registered by the stock drivers. On return the clock and the idle markers are
// realigned, and the output path is forced to re-init so the resumed hardware
// is reprogrammed before the first PCM is opened.
//
// Switched off with [power] standby_mem = 0; the wait is set by
// [power] standby_mem_seconds (60 by default, like the stock firmware).
// ---------------------------------------------------------------------------

static bool g_mem_enabled;
// Raised by a suspend that failed or that came straight back. It stops the
// countdown for THIS dark-screen spell only, and power_screen_on() clears it, so
// standby is never left silently disabled for the rest of the session.
static bool g_mem_blocked_this_dark;
static uint32_t g_mem_after_ms;
static int g_mem_instant_wakes;		// consecutive 0-1 s wakes: something wakes it at once
static int g_mem_instant_wakes_max; // past this many, standby blocks itself
static uint32_t g_mem_last_attempt_ms; // to avoid hammering while a condition blocks
static char g_mem_skip_logged[96];	   // the last skip reason already written to the log

// Standby, toggled at runtime from the power settings. Still tied to
// /sys/power/state being available: on the simulator that path is NULL, so
// standby stays off regardless. Switching it on here also clears a block left by
// a failed suspend, since it has been asked for explicitly.
// The shortest wait before standby that is accepted, in seconds.
#define STANDBY_MEM_MIN_SECONDS 15

void power_set_standby_after(uint32_t seconds) {
	if (seconds < STANDBY_MEM_MIN_SECONDS) {
		seconds = STANDBY_MEM_MIN_SECONDS; // any lower risks the device sleeping under the fingers
	}
	g_mem_after_ms = seconds * 1000u;
}

void power_set_standby_enabled(bool enabled) {
	g_mem_enabled = enabled && g_cfg.power_state_path != NULL;
	g_mem_blocked_this_dark = false;
	g_mem_instant_wakes = 0;
}

// What the kernel says about the last suspend: counters and, above all, the
// device or the step that made the attempt fail. It lives in debugfs, which may
// not be mounted on this firmware, so both known paths are tried.
static void log_suspend_stats(void) {
	static const char *paths[] = {"/sys/kernel/debug/suspend_stats", "/d/suspend_stats"};
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		FILE *f = fopen(paths[i], "r");
		if (!f) {
			continue;
		}
		char line[128];
		printf("power: mem: %s:\n", paths[i]);
		while (fgets(line, sizeof(line), f)) {
			printf("power: mem:   %s", line);
		}
		fclose(f);
		return;
	}
	printf("power: mem: suspend_stats not readable (debugfs not mounted?)\n");
}

static void mem_defer_after_radio_change(void) { g_mem_last_attempt_ms = lv_tick_get(); }

// One log line per skipped suspend, but only one per reason: on a 250 ms tick
// the same reason would otherwise be logged four times a second for hours.
static void mem_skip(const char *why) {
	if (strncmp(g_mem_skip_logged, why, sizeof(g_mem_skip_logged) - 1) != 0) {
		snprintf(g_mem_skip_logged, sizeof(g_mem_skip_logged), "%s", why);
		printf("power: mem deferred: %s\n", why);
	}
	// Stamping the attempt means the next try is 30 s away, not immediate.
	g_mem_last_attempt_ms = lv_tick_get();
}

// ---------------------------------------------------------------------------
// The RTC wake alarm that carries the automatic shutdown across a suspend.
//
// The process does not run while suspended: a shutdown deadline falling during
// the sleep would go unseen, and the wake (always by the user) restarts the idle
// markers, so with standby on the shutdown would never fire at all. The hardware
// is there, though: the Ingenic RTC is a registered wake source
// (system-power-controller, RTCLDO powered across the suspend).
//
// So before writing `mem`, if the automatic shutdown is on,
// /sys/class/rtc/rtc0/wakealarm is programmed for the moment it would fire. If
// the RTC is what wakes the device (no user: the deadline arrived), it really
// shuts down. If the user wakes it first, turning the screen on disarms the
// alarm, and the next suspend re-arms it with the new deadline.
// ---------------------------------------------------------------------------
#define RTC_WAKEALARM_PATH "/sys/class/rtc/rtc0/wakealarm"

static bool g_rtc_alarm_armed;
// Whether the automatic shutdown has a deadline in this sleep, and whether the
// alarm programmed is the battery's.
static bool g_rtc_auto_off_armed;
static bool g_rtc_battery_armed;
// The same deadline on CLOCK_BOOTTIME. The wall clock is not usable for this:
// it does not count the sleep, and clock_resync() -- the one thing that would
// fix it -- refuses to do anything until the date has been set by hand or by
// ntpdate, so on a device that has seen neither the deadline check never comes
// true. CLOCK_BOOTTIME counts suspended time and needs nobody's permission.
static uint32_t g_rtc_alarm_boot_at;
static uint32_t g_rtc_battery_boot_at;

static bool rtc_wakealarm_write(const char *val) {
#ifdef HOST_BUILD
	(void)val;
	return false; // never touch the development machine's RTC
#else
	FILE *f = fopen(RTC_WAKEALARM_PATH, "w");
	if (!f) {
		return false;
	}
	fputs(val, f);
	return fclose(f) == 0;
#endif
}

static void rtc_alarm_disarm(void) {
	if (!g_rtc_alarm_armed) {
		return;
	}
	g_rtc_alarm_armed = false;
	g_rtc_auto_off_armed = false;
	g_rtc_battery_armed = false;
	rtc_wakealarm_write("0");
	printf("power: RTC wake alarm disarmed\n");
}

// Seconds of sleep before the battery is looked at; 0 on the charger or with
// no level to read.
//
// The RTC alarm looks in on the battery as well as on the shutdown timer: a
// cell that runs out during the sleep leaves the device restarting itself into
// an empty battery, so on battery power the sleep is broken now and then, more
// often the lower the level -- awake for a short while with the screen dark,
// lowbattery.c reads the level and switches the player off at 1 %, and
// otherwise the device goes back to sleep. Whichever of the two moments comes
// first is the one programmed.
#define BATTERY_CHECK_LOW_S (20 * 60)	   // at 5 % or under
#define BATTERY_CHECK_MID_S (60 * 60)	   // at 15 % or under
// Above 15 % a level moves by about one percent every ten to twenty minutes of
// standby; a check every four hours meant six full wake cycles a night, each
// one a panel power cycle and forty seconds of a lit SoC, to learn nothing.
#define BATTERY_CHECK_HIGH_S (12 * 60 * 60)
// Awake for this long after such a wake, enough for lowbattery.c's readings,
// before the device goes back to sleep.
#define BATTERY_CHECK_AWAKE_MS 40000

static long battery_check_after_s(void) {
	const char *text = read_battery_percent();
	if (usb_vbus_present() || !text || text[0] < '0' || text[0] > '9') {
		return 0;
	}
	int level = atoi(text);
	return level <= 5 ? BATTERY_CHECK_LOW_S : level <= 15 ? BATTERY_CHECK_MID_S : BATTERY_CHECK_HIGH_S;
}

static void rtc_alarm_arm(void) {
	g_rtc_alarm_armed = false;
	g_rtc_auto_off_armed = false;
	g_rtc_battery_armed = false;

	// Cleared on every path, not only when a new one is written: an alarm left
	// over from an earlier suspend outlives the setting that armed it, and fires
	// later to wake a device that has no reason to wake -- with the software
	// flag down, so nothing acts on it and it simply burns battery in the dark.
	long auto_off_s = 0;
	if (g_auto_off_enabled && g_auto_off_ms > 0) {
		uint32_t idle_wall = boottime_ms() - g_last_active_boot_ms;
		// Already expired: the normal awake tick handles it.
		if (idle_wall < g_auto_off_ms) {
			auto_off_s = (long)((g_auto_off_ms - idle_wall) / 1000u) + 5; // margin
		}
	}
	long battery_s = battery_check_after_s();

	// Cleared first (the kernel rejects a new alarm over a pending one), then
	// the absolute time in epoch seconds, which is how the RTC keeps it.
	if (!rtc_wakealarm_write("0") || (auto_off_s == 0 && battery_s == 0)) {
		return;
	}
	bool battery_first = battery_s > 0 && (auto_off_s == 0 || battery_s < auto_off_s);
	long remaining_s = battery_first ? battery_s : auto_off_s;
	char buf[32];
	time_t at = time(NULL) + remaining_s;
	snprintf(buf, sizeof(buf), "%lld", (long long)at);
	if (!rtc_wakealarm_write(buf)) {
		return;
	}
	g_rtc_alarm_armed = true;
	g_rtc_auto_off_armed = auto_off_s > 0;
	g_rtc_battery_armed = battery_first;
	g_rtc_alarm_boot_at = boottime_ms() + (uint32_t)auto_off_s * 1000u;
	g_rtc_battery_boot_at = boottime_ms() + (uint32_t)battery_s * 1000u;
	printf("power: mem: RTC wake in %ld s %s\n", remaining_s,
		   battery_first ? "to look at the battery" : "for the automatic shutdown");
}

void power_quiet_audio_for_shutdown(void) {
	// The DAC down first, through its own volume ramp: stopping the track and
	// closing the device with the music still at full level is a cut, and on
	// the Blaze that cut was the click left once the amplifier went down
	// quietly. audio_quiet_output_for_power_off() finds it already muted.
	alsa_suspend_mute();
	if (!audio_suspend_freeze(3000)) {
		fprintf(stderr, "power: the audio did not stop before the power-off\n");
	}
	audio_quiet_output_for_power_off();
}

void power_shutdown(void) {
	// Where the music had got to, before anything else stops. The player's own
	// poll writes this only every ten seconds while playing and on a change of
	// state, so without this flush a power-off loses up to ten seconds -- and a
	// position seeked to while paused, which changes no state at all, would
	// never be written.
	device_state_remember_flush();

	// The time goes into the RTC before anything else, exactly as the stock
	// player does on its way out: whatever the clock has learned since it was
	// last set is otherwise lost the moment the power goes.
	clock_shutdown();

	// The radio database is on the card: close it so its journal is tidied
	// away before the power goes, rather than left for the next boot to find.
	radio_store_close();

	// Streamed and downloaded tracks are transient and must not survive a
	// power cycle: without this the hidden folders carry a gigabyte of files
	// the user never put there and will not listen to again.
	service_clear_on_exit_all();
	podcastcache_clear_on_exit();
	dlna_clear_on_exit();

	// After the position is written: the freeze leaves the track paused.
	power_quiet_audio_for_shutdown();

	// Dark the panel first: `poweroff` goes through init's shutdown hooks,
	// which it must -- the raw syscall with USB attached leaves the PMIC to
	// boot the device straight back up -- and those take a few seconds. With
	// the screen already off the wait is invisible.
	power_screen_off();

	// The charger back on before the power goes. On this board the charge
	// current lives in the PMIC and survives a shutdown, so a device put away
	// at its limit would meet the next cable with charging still held. (The
	// vendor driver has its own release at removal for the same reason; this is
	// the one that runs on a clean power-off.)
	power_charging_release();

	// Last, after everything above that writes to the card: a library check
	// running in the background is stopped, the databases closed and the card
	// unmounted.
	//
	// The player's own log goes first, and logging_flush() rather than sync():
	// the lines printed so far are held in this process (logging.c's queue) and
	// sync(2) cannot reach them. Without this the last second before the power
	// goes -- the part that says why -- is lost, and that is the part the log
	// is read for.
	logging_flush();
	storage_release_for_shutdown();
	sync();

	int rc = system("poweroff");
	(void)rc;
	sleep(8);

	// Last resort if init never got there.
	reboot(RB_POWER_OFF);
}

// The automatic shutdown, from the normal awake tick and from the RTC alarm
// path just after a resume: the same way down as the power menu's.
static void power_auto_off_now(const char *why) {
	printf("power: automatic shutdown: %s\n", why);
	fflush(stdout);
	power_shutdown();
}

static void suspend_to_ram(void) {
	const char *path = g_cfg.power_state_path;

	printf("power: mem: starting the sequence (screen off for %u s)\n",
		   (unsigned)((lv_tick_get() - g_screen_off_at) / 1000));

	// 1. The freeze: a real stop, waited on until the track context is gone --
	//    play_file() returned, decoder and FILE* closed, gapless empty, PCM
	//    closed. Quiescing the ALSA objects is not enough: a paused track keeps
	//    the context alive, the card loses power in the suspend, and the first
	//    play after the wake (an unpause of that context) reboots the device. If
	//    there was a pause, the freeze arms a fresh restart: the next play
	//    rebuilds everything from scratch at the right position.
	if (!audio_suspend_freeze(3000)) {
		mem_skip("the audio context did not stop");
		return;
	}

	// 1-bis. The socket in use muted by the driver, so the amplifier losing
	//        its power is not heard in the headphones.
	audio_park_output_before_suspend();

	// 1-ter. The cable remote's module off, so its bias on the microphone ring
	//        is gone before mem cuts the power under it.
	headset_suspend_prepare();

	// 2. The time written where it survives: the RTC domain stays powered in
	//    suspend (RTCLDO at 1.8 V), but the copy in config is the insurance.
	clock_remember();

	// 3. The radio is already down: suspend_if_idle() switches it off a tick
	//    earlier on purpose -- never write `mem` with the SDIO teardown halfway.

	// 4. The card loses power in suspend, so nothing may be left in flight
	//    towards it. The player's own log goes first: its lines sit in a queue in
	//    this process (logging.c) that sync(2) cannot reach, and without the
	//    flush the last line -- the one saying this suspend happened -- is
	//    written after the resume, with a timestamp from before the sleep.
	logging_flush();
	sync();

	// 4-ter. The RTC alarm: if the automatic shutdown deadline falls during the
	//        sleep, it is what wakes the device to actually shut down.
	rtc_alarm_arm();

	// 5. The write that stops the SoC. Blocks until the wake: everything after
	//    it already runs on the other side.
	uint32_t before_wall = boottime_ms();
	printf("power: mem: writing '%s'\n", path);
	logging_flush(); // and the report of what is about to happen reaches the card
	headset_keys_sleep();
	FILE *f = fopen(path, "w");
	if (!f) {
		printf("power: mem: %s will not open (%s) -- prototype off for this session\n", path, strerror(errno));
		g_mem_enabled = false;
		rtc_alarm_disarm(); // armed a moment ago for a sleep that never began
		headset_suspend_finish();
		headset_keys_wake();
		// The route was parked and the DAC muted for a sleep that never began.
		audio_start_output_reinit_after_resume();
		return;
	}
	fputs("mem", f);
	int rc = fclose(f);
	int write_errno = errno;
	// Back on before the settle window starts: whatever the module reports as
	// it comes up falls inside the window and is ignored.
	headset_suspend_finish();
	headset_keys_wake();
	uint32_t slept_s = (boottime_ms() - before_wall) / 1000;

	// --- awake from here on ---
	// The line is flushed at once: if the wake ends badly, the log must at least
	// record that the suspend itself succeeded.
	printf("power: mem: awake after %u s (fclose=%d)\n", slept_s, rc);
	fflush(stdout);

	// The kernel's own resume has just powered the panel back on. SET_SLEEP(1)
	// left is_lcd_en == 0 and the driver's "suspended" latch set, so
	// jzfb_resume_pm takes the "was not enabled" branch and runs lcd_power_on +
	// set_par + enable (docs/PANEL-POWER.md, jzfb_resume). The player, though,
	// comes back to a screen that is still meant to be dark -- it was dark when
	// the suspend was entered -- and nothing else would take those rails down
	// again: the next SET_SLEEP(1) only happens on a screen-off transition, and
	// the screen never turned on. So a device woken by the RTC, or by a cable
	// being plugged in, would sit out the whole awake window with the 3.0 V and
	// 1.8 V rails up, the LCD clocks running and the panel scanning, at
	// backlight nought.
	if (rc == 0 && !g_screen_on && g_cfg.panel_sleep_ioctl) {
		if (g_cfg.brightness_path) {
			write_long_to_file(g_cfg.brightness_path, 0);
		}
		g_hw_brightness = 0;
		screen_power(false);
		display_panel_disarmed();
	}

	// There is no "one suspend per dark-screen spell" rule: the countdown simply
	// starts again, like any other countdown, and the instant-wake counter below
	// is what guards against a device that wakes itself in a loop.

	// Before the first play opens a PCM: force the output route to re-init. The
	// suspend powers the HBC3000 down and its kernel resume is a no-op, but the
	// software route survives, so auto_set_output() would see "X == X" and skip
	// hbc3000_enable(). A real X->Y->X on the mixer forces the chip's power-on
	// again, without which the first play after a standby reboots the device.
	//
	// And this is the whole of what a resume owes the audio path. Volume, gain,
	// digital filter, DRE and NOS are not rewritten because they are not lost:
	// the AXP2101 holds every rail at its working voltage through "mem"
	// (suspend_volage == work_voltage on all four DCDCs) and the codec driver's
	// PM callbacks are empty, so the CS43198 keeps its registers. See the note
	// on alsa_controls_reapply() in alsa-controls.c.
	//
	// After a refused suspend too: the route was parked and the DAC muted all
	// the same, and left that way the next play goes to the parked socket in
	// silence.
	audio_start_output_reinit_after_resume();
	if (rc == 0) {

		// And the same courtesy to the radio. The daemons came through the
		// suspend -- they are processes, nothing suspended them -- but the
		// chip under them did not, so without this the stack looks up and hears
		// nothing, and the headphones never come back. A radio that was parked
		// before the suspend is left to unpark_radios(), which rebuilds it
		// anyway.
		if (!g_bt_parked) {
			bluetooth_notify_resume();
		}
	}

	// The verdict. Never insist: a failed suspend followed by a retry a minute
	// later costs thirty seconds of freeze every round, which from outside looks
	// like a device that will no longer switch on. A failing suspend blocks
	// itself and leaves the device usable -- the diagnosis in the log is worth
	// more than an identical second attempt.
	if (rc != 0) {
		printf("power: mem: the suspend FAILED (%s) -- no further attempts while the screen stays off\n",
			   strerror(write_errno));
		log_suspend_stats();
		g_mem_blocked_this_dark = true;
		rtc_alarm_disarm(); // no stray alarm left over from a sleep that never began
		fflush(stdout);
	} else if (slept_s < 2) {
		// Succeeded but lasted no time: something woke it immediately. Once can
		// be chance; several in a row is a wake source that has to be found
		// rather than fought.
		g_mem_instant_wakes++;
		printf("power: mem: instant wake (%d of %d tolerated)\n", g_mem_instant_wakes,
			   g_mem_instant_wakes_max);
		if (g_mem_instant_wakes >= g_mem_instant_wakes_max) {
			printf("power: mem: too many instant wakes -- no further attempts while the screen stays off\n");
			log_suspend_stats();
			g_mem_blocked_this_dark = true;
		}
		fflush(stdout);
	} else {
		g_mem_instant_wakes = 0;
	}

	// The system clock did not count the sleep; the RTC did.
	clock_resync();

	// If the RTC alarm is what woke the device there is no user: the automatic
	// shutdown deadline arrived, so it shuts down here, before the idle markers
	// restart. A user wake before the deadline leaves the alarm armed, and
	// turning the screen on disarms it a moment later.
	//
	// The deadline is read off CLOCK_BOOTTIME rather than the wall clock (see
	// g_rtc_alarm_boot_at), and a queued power press counts as a user: the
	// disarm below only runs on the next tick, so without that test a press
	// within a couple of seconds of the deadline would switch the device off in
	// the user's hand.
	pthread_mutex_lock(&g_lock);
	bool user_woke_it = g_power_button_pending;
	pthread_mutex_unlock(&g_lock);

	bool rtc_woke_it = rc == 0 && g_rtc_alarm_armed && !user_woke_it;
	// Nor does the automatic shutdown fire on a device that has been plugged in
	// since the alarm was armed: the timer in the tick holds a cable at zero,
	// and this path has to agree with it (see the tick, step 3).
	if (rtc_woke_it && g_rtc_auto_off_armed && !usb_vbus_present() &&
		(int32_t)(boottime_ms() - g_rtc_alarm_boot_at) >= 0) {
		power_auto_off_now("RTC wake after mem: the idle time has run out");
	}
	// The battery's own wake: a few seconds of slack, as the RTC counts whole
	// seconds and the wake takes a moment.
	bool battery_wake = rtc_woke_it && g_rtc_battery_armed && (int32_t)(boottime_ms() - g_rtc_battery_boot_at) >= -5000;
	if (battery_wake) {
		printf("power: mem: RTC wake to look at the battery\n");
	}

	// No recovery of the old stream: there is nothing left to recover -- the
	// freeze closed everything before the suspend, and the next play is a fresh
	// start already armed.

	// A full idle wait again before the next sleep, and nothing else. The
	// automatic shutdown's own marker is deliberately left alone: the wake that
	// matters here is the RTC's, which is no sign of life, and restamping it
	// would push the shutdown out by a whole period on every suspend. That
	// shutdown counts on CLOCK_BOOTTIME, which counted the sleep; a real user
	// wake stamps the marker through power_screen_on().
	g_mem_active_ms = lv_tick_get();
	g_screen_off_at = lv_tick_get();
	g_mem_last_attempt_ms = lv_tick_get();
	g_mem_skip_logged[0] = '\0';
	// After a look at the battery, back to sleep sooner: only the readings were
	// waited for.
	if (battery_wake && g_mem_after_ms > BATTERY_CHECK_AWAKE_MS) {
		g_mem_active_ms -= g_mem_after_ms - BATTERY_CHECK_AWAKE_MS;
	}
}

static void panel_blank_now(void); // the fast-wake window, below

// Every condition in one place, each of them logged, so the log explains why
// the device is not sleeping.
static void suspend_if_idle(uint32_t now, bool playing) {
	if (!g_mem_enabled || g_mem_blocked_this_dark || !g_cfg.power_state_path || g_screen_on) {
		return;
	}
	if (since(g_mem_active_ms, now) < g_mem_after_ms) {
		return; // not yet the full idle wait (see g_mem_active_ms)
	}
	panel_blank_now(); // never into a suspend with the panel powered
	if (since(g_mem_last_attempt_ms, now) < 30 * 1000) {
		return; // the last attempt gave up: do not hammer
	}
	if (playing) {
		mem_skip("music is playing");
		return;
	}
	// A scan is reading and writing the card for minutes at a time. Suspending
	// under it leaves the walk unfinished and the card with writes in flight,
	// and the jzmmc driver on this board does not come back cleanly from that
	// (see the card notes in .opencode/NOTES.md). Asked before the cable, so the
	// log names the scan rather than the charger a test session leaves plugged.
	// The standby wait itself restarts when the scan ends -- see the tick.
	if (library_scan_running() || audiobookdb_scan_running()) {
		mem_skip("a scan is writing to the card");
		return;
	}
	// Pause counts as a stopped state: the PCM is already released after five
	// seconds ("DAC powered down" in the log) and resuming always reopens the
	// device from scratch, route included, which is the path every unpause
	// exercises. What must not cross the suspend is a live ALSA object, not a
	// remembered position: that sits in RAM, and RAM is preserved.
	if (wifi_in_use()) {
		mem_skip("something is using the network");
		return;
	}
	// Busy first, so the log tells the truth: bluetooth_in_use() counts a job in
	// flight as use, and right after the park that job is this file's own.
	if (bluetooth_busy()) {
		mem_skip("Bluetooth is still shutting down");
		return;
	}
	if (bluetooth_in_use()) {
		mem_skip("something is using Bluetooth");
		return;
	}
	if (bluetooth_get_enabled()) {
		// Enabled but idle: the park takes it down now and the suspend goes on
		// the next round, the same way Wi-Fi is handled below.
		park_bluetooth_now();
		mem_skip("Bluetooth just switched off: mem starts on the next round");
		return;
	}
	// The cable is a reason on its own: a player on the charger stays awake
	// until it comes out.
	//
	// The charge limit is what the tick at the bottom of this file enforces, and
	// nothing runs while the SoC is suspended -- a player asleep on the charger
	// charges straight past the limit, and the release point three percent below
	// it is never seen either. Reaching the limit does not lift this: the level
	// falls again on its own, and only something still awake notices.
	if (usb_vbus_present()) {
		mem_skip("the charger is plugged in");
		return;
	}
	// And what the cable is carrying: the card exported over USB, or a computer
	// feeding the DAC, both of which the suspend would cut. Below the cable
	// itself, and kept because a host can hold the port without VBUS.
	if (usb_storage_active() || usbdac_is_active()) {
		mem_skip("the USB cable is transferring something");
		return;
	}
	// And ADB, which is the same cable carrying something. adbd survives the
	// suspend as a process, but the gadget goes down with the SoC and the host
	// loses the device: a shell left open on a desk dies at the sixty-second
	// mark, and from the outside that is "ADB switches itself off when the
	// screen goes dark". Unreachable while the cable itself is the reason above,
	// and kept for the case of a host holding the port without VBUS.
	//
	// adb_is_running() walks /proc, so it is asked only once the cable has
	// already answered yes.
	if (usb_vbus_present() && adb_is_running()) {
		mem_skip("ADB is on with the cable plugged in");
		return;
	}
	if (wifi_get_enabled()) {
		// Wi-Fi goes off now, but the suspend waits for a later tick: the SDIO
		// chip's teardown is asynchronous, and writing `mem` right after the
		// radio goes down leaves every suspend failing with the main thread
		// stuck in D on wait_on_page_bit. Thirty seconds between the two gives
		// the driver time to settle.
		park_wifi_now();
		mem_skip("Wi-Fi just switched off: mem starts on the next round");
		return;
	}

	suspend_to_ram();
}

// ---------------------------------------------------------------------------
// What still runs with the panel dark
//
// Pausing the refresh timer and the animation timer at the blank is not enough
// on its own. These keep firing otherwise, and each firing wakes the CPU:
//
//   - LVGL's input-read timer, every 30 ms. lv_indev_enable(false) makes the
//     callback return immediately, but the timer still fires, and every firing
//     is a full pass of lv_timer_handler() and a return trip through the main
//     loop. Thirty-three wake-ups a second to decide there is nothing to read.
//   - the status bar's clock, radio and battery timers, painting a bar nobody
//     can see;
//   - the player page's progress timer, moving a slider nobody can see;
//   - the screensaver's own clock, redrawing a screensaver that is already in
//     the framebuffer and is not being scanned out.
//
// None of them has any effect while the panel is off, because nothing is
// presented. So they are all paused at the blank and started again at the
// wake, where each is also made ready so it runs once immediately rather than
// showing a stale value for a whole period.
//
// A page registers its timer here once and then forgets about it; power.c
// never looks at what the timer does.
// ---------------------------------------------------------------------------
#define STANDBY_TIMERS_MAX 24
static lv_timer_t *g_standby_timers[STANDBY_TIMERS_MAX];
// 0 = paused outright while the panel is dark. Anything else = kept running,
// at that period instead of its own. A timer that only paints can be stopped;
// one that also carries state the device needs in standby -- the battery poll
// drives the status LED, and the LED has to go out on its own after twenty
// seconds and turn red on a charger -- must merely be slowed down.
static uint32_t g_standby_timer_slow_ms[STANDBY_TIMERS_MAX];
static uint32_t g_standby_timer_normal_ms[STANDBY_TIMERS_MAX];
// Whether each one was actually running when the panel went dark. A registered
// timer is not necessarily live -- the screensaver's clock only runs while the
// screensaver is up -- and resuming one that was deliberately stopped would
// quietly start it painting a hidden page for ever.
static bool g_standby_timer_was_running[STANDBY_TIMERS_MAX];
static int g_standby_timer_count;

static void standby_register(lv_timer_t *timer, uint32_t slow_ms) {
	if (!timer) {
		return;
	}
	for (int i = 0; i < g_standby_timer_count; i++) {
		if (g_standby_timers[i] == timer) {
			g_standby_timer_slow_ms[i] = slow_ms; // last word wins
			return;
		}
	}
	if (g_standby_timer_count >= STANDBY_TIMERS_MAX) {
		fprintf(stderr, "power: no room to register another standby timer\n");
		return;
	}
	g_standby_timers[g_standby_timer_count] = timer;
	g_standby_timer_slow_ms[g_standby_timer_count] = slow_ms;
	g_standby_timer_count++;
}

void power_pause_in_standby(lv_timer_t *timer) { standby_register(timer, 0); }

// The timer is gone (an addon's library is being unloaded): forget it. A slot
// left behind points at freed LVGL memory, and the next dark panel would pause
// or slow whatever happens to live there now.
void power_forget_timer(lv_timer_t *timer) {
	if (!timer) {
		return;
	}
	for (int i = 0; i < g_standby_timer_count; i++) {
		if (g_standby_timers[i] != timer) {
			continue;
		}
		for (int j = i; j + 1 < g_standby_timer_count; j++) {
			g_standby_timers[j] = g_standby_timers[j + 1];
			g_standby_timer_slow_ms[j] = g_standby_timer_slow_ms[j + 1];
			g_standby_timer_normal_ms[j] = g_standby_timer_normal_ms[j + 1];
		}
		g_standby_timer_count--;
		g_standby_timers[g_standby_timer_count] = NULL;
		g_standby_timer_slow_ms[g_standby_timer_count] = 0;
		g_standby_timer_normal_ms[g_standby_timer_count] = 0;
		return;
	}
}

void power_slow_in_standby(lv_timer_t *timer, uint32_t standby_period_ms) {
	standby_register(timer, standby_period_ms ? standby_period_ms : 1);
}

// LVGL's input-read timers, one per input device.
static void indev_timers_set_paused(bool paused) {
	lv_indev_t *indev = lv_indev_get_next(NULL);
	while (indev) {
		lv_timer_t *t = lv_indev_get_read_timer(indev);
		if (t) {
			if (paused) {
				lv_timer_pause(t);
			} else {
				lv_timer_resume(t);
			}
		}
		indev = lv_indev_get_next(indev);
	}
}

static void standby_timers_set_paused(bool paused) {
	for (int i = 0; i < g_standby_timer_count; i++) {
		lv_timer_t *t = g_standby_timers[i];
		if (!t) {
			continue;
		}

		if (g_standby_timer_slow_ms[i] != 0) {
			// Slowed, not stopped.
			if (paused) {
				g_standby_timer_normal_ms[i] = t->period; // opaque type, reached via lv_timer_private.h
				lv_timer_set_period(t, g_standby_timer_slow_ms[i]);
			} else if (g_standby_timer_normal_ms[i]) {
				lv_timer_set_period(t, g_standby_timer_normal_ms[i]);
				lv_timer_ready(t); // catch up at once on the way back
			}
			continue;
		}

		if (paused) {
			g_standby_timer_was_running[i] = !lv_timer_get_paused(t);
			if (g_standby_timer_was_running[i]) {
				lv_timer_pause(t);
			}
		} else if (g_standby_timer_was_running[i]) {
			lv_timer_resume(t);
			lv_timer_ready(t); // do not show a stale clock for a whole period
		}
	}
}

// Called on the UI thread around a screen transition, and returning true if it
// took over the frame. The GUI hangs the screensaver off it; nothing here knows
// what it does.
static bool (*g_wake_hook)(void);

void power_set_wake_hook(bool (*cb)(void)) { g_wake_hook = cb; }

// [power] wake_fast_seconds = N (default WAKE_FAST_DEFAULT_S, 0 = off): a screen-off that leaves the
// panel powered, backlight at nought, for N seconds before really blanking it.
// A wake inside the window needs no unblank at all -- none of the panel's
// ~215 ms power-on sequence, no touch resume -- only the repaint and the
// backlight. The blank still happens at the end of the window, and always
// before a suspend to RAM. Not with double-tap wake: that one needs the blank
// to put the touch controller in doze.
static bool g_panel_lit_dark;
static uint32_t g_panel_lit_until;

static void panel_blank_now(void) {
	if (!g_panel_lit_dark) {
		return;
	}
	g_panel_lit_dark = false;
	if (!panel_blanking()) {
		return; // a model that never blanks has no panel to take down
	}
	screen_power(false);
	display_panel_disarmed(); // the blank took the panel's DMA down with it
	// The level the panel's driver brings the backlight back at on the next
	// unblank: the dim one a blank always left before the fast window, not
	// the nought written for it, which the driver does not keep.
	backlight_write(BRIGHTNESS_MIN);
	fprintf(stderr, "power: panel blanked after the fast-wake window\n");
}

void power_screen_off(void) {
	waveform_set_screen_on(false); // told, but not a reason to stop -- see waveform.h
	if (!g_screen_on) {
		return;
	}
	g_screen_on = false;
	g_screen_off_at = lv_tick_get();
	// The screen going dark opens a new idle window: the standby countdown
	// starts here, unless activity keeps pushing it back.
	g_mem_active_ms = g_screen_off_at;

	// The touch controller's gesture switch, for the models that have one (the
	// V3 Analog does not: the node is absent and this call is a no-op there).
	// On a model that blanks, the driver reads the flag when the blank reaches
	// it and chooses doze or a full power-off from it; off has to be written
	// too, not merely left as the settings page last put it. On a model with no
	// blank to read it the gesture is entirely the controller's own -- the
	// kernel's doze does it on the SET_SLEEP path, and the player only decides
	// whether a KEY_POWER from the touch node counts (docs/PANEL-POWER.md,
	// "Double tap to wake").
	power_set_double_tap_wake(g_double_tap_wake);

	set_indevs_enabled(false); // no touch events into LVGL while the panel is down
	fade_to(BRIGHTNESS_MIN);   // smooth dim down
	// The backlight goes first, whichever way the panel goes: the fast window
	// keeps the panel powered for a while and only the backlight is off, the
	// vendor SET_SLEEP path takes the panel down immediately after this, and a
	// model with no panel power control at all leaves it scanning its last
	// frame with the backlight alone off.
	if (g_cfg.brightness_path) {
		write_long_to_file(g_cfg.brightness_path, 0); // below BRIGHTNESS_MIN: the backlight off
	}
	g_hw_brightness = 0;
	// The vendor sleep path has no fast window: the stock firmware takes the
	// panel down at once, and holding the rails up to save a wake would be a
	// different behaviour from the one measured on the device.
	// Whatever the wake should open on is drawn *before* the panel is taken
	// down: the copy into the framebuffer page is the point of it, and drawing
	// it after the sleep would mean a full-screen copy, two pans the driver
	// refuses and a transfer poll against gated clocks -- all for a frame that
	// stays in RAM either way.
	if (g_wake_hook && g_wake_hook()) {
		lv_obj_invalidate(lv_layer_top());
		lv_obj_t *scr = lv_screen_active();
		if (scr) {
			lv_obj_invalidate(scr);
		}
		lv_refr_now(g_disp);
	}

	long fast_s = (!panel_blanking() || g_double_tap_wake || g_cfg.panel_sleep_ioctl)
					  ? 0
					  : config_get_int("power", "wake_fast_seconds", WAKE_FAST_DEFAULT_S);
	if (fast_s > 0) {
		g_panel_lit_dark = true;
		g_panel_lit_until = lv_tick_get() + (uint32_t)fast_s * 1000u;
	} else if (panel_blanking()) {
		// The flip thread may be inside FBIOPAN_DISPLAY this instant, and the
		// driver takes no lock around its own power-down: let the pan finish
		// first, then take the panel down.
		display_flip_wait();
		screen_power(false);
		display_panel_disarmed(); // the blank took the panel's DMA down with it
	}

	// Stop rendering entirely while the panel is dark (physical buttons live
	// on their own threads, so they are still handled by the state machine).
	if (g_refr_timer) {
		lv_timer_pause(g_refr_timer);
	}

	// And stop reading input through LVGL. The touch controller is powered down
	// with the panel and the double-tap wake arrives on the button threads, so
	// this timer has nothing left to do.
	indev_timers_set_paused(true);

	// Everything that only paints: the status bar, the progress slider, the
	// screensaver's clock.
	standby_timers_set_paused(true);

	// And stop the animations with it. LVGL's animation timer runs every ~33 ms
	// for as long as any animation is alive, and the scrolling titles in the
	// player and the control centre are set to repeat for ever -- thirty
	// wake-ups a second computing positions for text nobody can see. They pick
	// up again on the way back.
	lv_timer_t *anim_timer = lv_anim_get_timer();
	if (anim_timer) {
		lv_timer_pause(anim_timer);
	}

	led_set_standby(true); // the LED standby option keys off this

	// The screen going dark is the natural moment to write the time down: a
	// battery pulled out while the device sits in standby then costs a few
	// seconds of clock, not however long was left on the slow timer.
	clock_remember();

	fprintf(stderr, "power: screen off\n");
}

// Microseconds, for the wake log (the clock is a system call on the Blaze, a
// handful per wake).
static uint64_t wake_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static uint64_t wake_t_enter; // when power_screen_on() was entered

#define PROF_WAKE_UNBLANK "wake_unblank"
#define PROF_WAKE_SETTLE "wake_settle"
#define PROF_WAKE_DRAW "wake_draw"
#define PROF_WAKE_FADE "wake_fade"

// LVGL starts the refresh timer again from its own handler of this event, sent
// whenever anything is invalidated -- the elapsed time in the player, a title
// that changes -- so the pause put on it at the blank lasted only until the
// first of those, and from there every change was drawn into a framebuffer
// nobody could see. Added after LVGL's handler, this puts the pause back at
// once. Nothing is lost: the areas stay marked, and power_screen_on() redraws
// the whole screen anyway; lv_refr_now() does not depend on the timer.
static void refr_request_cb(lv_event_t *e) {
	(void)e;
	if (!g_screen_on && g_refr_timer) {
		lv_timer_pause(g_refr_timer);
	}
}

// Animations started or left running in the dark are parked (animpark.c watches
// the screens); this puts them back at once when something invalidated the
// screen while it is dark. On this panel that matters more than on the others:
// a pass that draws is a pass that copies to the glass.
void power_keep_animations_paused(void) {
	if (g_screen_on) {
		return;
	}
	lv_timer_t *anim_timer = lv_anim_get_timer();
	if (anim_timer && !lv_timer_get_paused(anim_timer)) {
		lv_timer_pause(anim_timer);
	}
}

void power_screen_on(void) {
	waveform_set_screen_on(true);
	if (g_screen_on) {
		return;
	}
	g_screen_on = true;
	wake_t_enter = wake_us();

	// And disarms the automatic-shutdown RTC alarm: there is a user. The
	// shutdown timer goes back to zero here and stays there until the screen is
	// dark again -- that is what makes it a shutdown timer rather than a
	// stopwatch that happens to notice the screen.
	rtc_alarm_disarm();
	g_last_active_boot_ms = boottime_ms();

	// A new dark spell gets a clean slate: whatever went wrong with the last
	// suspend, the countdown starts again the next time the screen goes off.
	g_mem_blocked_this_dark = false;
	g_mem_instant_wakes = 0;

	// Whatever the screen coming back is for, the radios are probably part of
	// it. Asked for first, because associating and rebuilding a Bluetooth
	// stack take seconds, and they may as well be the seconds the panel spends
	// waking up.
	unpark_radios();

	// The level the screen comes back at is the one the user chose, however dim.
	// No too-dim floor is applied here: that guess belongs at init, where the
	// stored level is adopted from the panel (see power_init). Applied here it
	// would overwrite a deliberate setting on every screen-off/on, while a
	// reboot -- which reads the setting and never passes through here -- would
	// honour it.

	// The clock first: the screen is about to show it, and a screen-off spell
	// may well have included a suspend the system clock did not count.
	clock_resync();

	// Before anything is drawn: whatever wants to own the first frame of the
	// wake (the screensaver) is raised here, while the panel is still blank.
	// Called after the wake repaint, it would show the page underneath for a
	// split second before appearing.
	if (g_wake_hook) {
		(void)g_wake_hook();
	}

	// Where the wake goes, step by step, written once per wake (frameprof marks
	// as well, for the pass the power button's timer lands in). Measured on the
	// Blaze: the blank write is ~250 ms (the ST77903's own power-on sleeps are
	// ~215 ms, and the touch controller's reset follows the write); the
	// repaint itself is ~15 ms.
	char wake_log[256];
	int wake_log_n = 0;
	uint64_t wake_mark = wake_t_enter;
#define WAKE_STEP(label)                                                                                  \
	do {                                                                                                  \
		uint64_t now_ = wake_us();                                                                        \
		wake_log_n += snprintf(wake_log + wake_log_n, sizeof(wake_log) - (size_t)wake_log_n, " %s %llu", label, \
							   (unsigned long long)(now_ - wake_mark));                                   \
		wake_mark = now_;                                                                                 \
	} while (0)
	WAKE_STEP("before"); // radios, clock, the wake hook

	// Woken inside the fast window: the panel never went down (see
	// panel_blank_now), so there is no unblank, settle or touch resume to do.
	bool lit = g_panel_lit_dark;
	g_panel_lit_dark = false;

	frameprof_begin(PROF_WAKE_UNBLANK);
	if (!lit && panel_blanking()) {
		screen_power(true); // panel, backlight and touch controller back up
		// The unblank lights the backlight before there is a picture: dark
		// until the repaint below is up, or the panel shows black first.
		if (g_cfg.brightness_path) {
			write_long_to_file(g_cfg.brightness_path, 0);
		}
	}
	frameprof_end(PROF_WAKE_UNBLANK);
	WAKE_STEP("unblank");

	// The write returns when the panel's power-on and the backlight class's
	// restore are done, so no wait is needed by default. [power]
	// wake_settle_ms puts one back, should a panel ever show it was wanted.
	//
	// The vendor sleep path is the exception: the stock player waits 100 ms
	// after SET_SLEEP(0) before the backlight, the rails and the panel's own
	// reset having just come up (docs/PANEL-POWER.md). Same here unless the
	// config says otherwise.
	long settle_ms = config_get_int("power", "wake_settle_ms", g_cfg.panel_sleep_ioctl ? 100 : 0);
	long settle_us = settle_ms > 0 ? settle_ms * 1000 : 0;
	if (!lit && panel_blanking() && settle_us > 0) {
		frameprof_begin(PROF_WAKE_SETTLE);
		usleep((useconds_t)settle_us);
		frameprof_end(PROF_WAKE_SETTLE);
	}
	WAKE_STEP("settle");
	set_indevs_enabled(true);
	indev_timers_set_paused(false);
	WAKE_STEP("indevs");

	// The painting timers come back before the repaint below, and each runs
	// once straight away, so the first frame after the wake already has the
	// right time, the right battery and the right playback position on it.
	standby_timers_set_paused(false);

	// resume ongoing refresh (if it was paused) ...
	if (g_refr_timer) {
		lv_timer_resume(g_refr_timer);
	}
	lv_timer_t *anim_timer = lv_anim_get_timer();
	if (anim_timer) {
		lv_timer_resume(anim_timer);
	}
	// Animations started or left running in the dark have been standing still
	// (see power_keep_animations_paused). One pass brings each to where its
	// clock says it is, and runs the completion of the ones already over, so
	// the wake frame below shows a closed sheet closed rather than half way.
	lv_anim_refr_now();
	WAKE_STEP("timers");

	// ... and force an immediate, full repaint of the framebuffer. The blank
	// cleared the panel to black, so the whole UI must be redrawn; this is not
	// gated on g_refr_timer, and lv_refr_now() draws even if the timer is paused.
	//
	// The sysfs blank/unblank cycle tears down the panel's scan-out, and the
	// controller does not re-present the framebuffer just because fresh pixels
	// were copied into it -- the pan of the repaint's flush is the kick. How
	// depends on which display path is active, so main.c owns the rest: it
	// checks that the blank left the video mode (the page-flipping display's
	// double-height virtual resolution) alone, and puts it back if not.
	if (!lit && panel_blanking()) {
		if (g_cfg.panel_sleep_ioctl) {
			// The kernel's SET_SLEEP(0) has already run lcd_power_on, the
			// panel's own 343-entry table and DMA_EN: the mode is intact and
			// nothing is disarmed. A pan is the whole of what is missing, and
			// an FBIOBLANK/FBIOPUT_VSCREENINFO pair here would only re-run the
			// panel init (~45 ms) on a panel that has just had one.
			display_wake_repan();
		} else {
			display_wake_begin(g_disp);
		}
	}
	WAKE_STEP("fb_begin");
	frameprof_begin(PROF_WAKE_DRAW);
	lv_obj_t *scr = lv_screen_active();
	if (scr) {
		lv_obj_invalidate(scr);
	}
	lv_obj_invalidate(lv_layer_top());
	lv_refr_now(g_disp);
	frameprof_end(PROF_WAKE_DRAW);
	if (!lit && panel_blanking()) {
		display_wake_end(g_disp);
	}
	WAKE_STEP("draw");

	// The backlight class has put the pre-blank level back during the unblank
	// (see de-wake.md), and the tracked value says MIN, so one write of the
	// configured level after the picture is all the ramp there is to do; it
	// used to be four writes with 8 ms sleeps between, 27 ms of blocking.
	frameprof_begin(PROF_WAKE_FADE);
	backlight_write(g_cfg.brightness);
	frameprof_end(PROF_WAKE_FADE);
	WAKE_STEP("backlight");
	lv_display_trigger_activity(g_disp);

	fprintf(stderr, "power: wake %s (us):%s, total %llu\n", lit ? "lit panel" : "serial", wake_log,
			(unsigned long long)(wake_us() - wake_t_enter));
#undef WAKE_STEP

	led_set_standby(false);

	fprintf(stderr, "power: screen on (brightness=%ld)\n", g_cfg.brightness);
}

void power_toggle_screen(void) {
	if (g_screen_on) {
		power_screen_off();
	} else {
		power_screen_on();
	}
}

bool power_screen_is_on(void) { return g_screen_on; }

// Powers the Bluetooth chip down. Called once at startup, on a player whose
// Bluetooth switch is off: the init scripts leave the whole stack running even
// though nothing here talks to it.
void power_bluetooth_off(void) {
	if (g_bt_powered_down) {
		return;
	}
	g_bt_powered_down = true;
	fprintf(stderr, "power: switching off the Bluetooth the init script left running\n");
	bluetooth_power_down_stack();
}

static void power_timer_cb(lv_timer_t *timer) {
	(void)timer;
	uint32_t now = lv_tick_get();

	// 1. consume a queued power-button short-press
	bool btn;
	pthread_mutex_lock(&g_lock);
	btn = g_power_button_pending;
	g_power_button_pending = false;
	pthread_mutex_unlock(&g_lock);

	if (btn) {
		if ((int32_t)(now - g_ignore_button_until) >= 0) {
			power_toggle_screen();
		}
		power_notify_activity(); // a power press always counts as activity
		lv_display_trigger_activity(g_disp);
		now = lv_tick_get();
	}

	if (g_panel_lit_dark && !g_screen_on && (int32_t)(now - g_panel_lit_until) >= 0) {
		panel_blank_now();
	}

	// 2. music playing keeps resetting the suspend clock (but not the screen
	//    clock -- the screen still dims while a track plays untouched)
	// A live stream goes out through audio_external_*, which audio.c's own
	// status knows nothing about -- so without the second half of this the
	// automatic shutdown would count a playing radio as an idle device and
	// switch it off mid-broadcast.
	//
	// The Bluetooth receiver is the third of those: the music is on a phone and
	// comes in over A2DP, so neither of the first two answers says anything
	// about it. Streaming rather than merely active, because the mode left on
	// with the phone paused is exactly the idle state the timer exists for.
	// The metronome counts as music: a player clicking in a pocket with the
	// screen dark must not go to sleep under it.
	bool playing = (audio_get_status() == AUDIO_STATUS_PLAYING) || radio_is_playing() || btreceiver_is_streaming() ||
				   metronome_running();

	// 3. idle computations
	uint32_t input_idle = input_idle_ms(now);

	// Any activity pushes the standby countdown back: something playing, a key
	// pressed recently, or the cable changing state. Pause is not activity (the
	// count advances and the device eventually suspends), and the short gap
	// between two tracks is far too brief to reach the timeout, so a suspend
	// cannot fall in the middle of a track change.
	bool usb_now = usb_vbus_present();
	bool usb_changed = g_usb_present_known && usb_now != g_usb_present_last;
	// A scan counts as activity for the standby countdown even though the
	// screen may be dark and nothing is playing: the wait has to start from the
	// end of the scan, not run alongside it. suspend_if_idle() refuses a suspend
	// while one runs; this keeps the count from being already expired the moment
	// it ends.
	if (playing || input_idle < power_tick_ms() * 2 || usb_changed || library_scan_running() ||
		audiobookdb_scan_running()) {
		g_mem_active_ms = now;
	}
	g_usb_present_last = usb_now;
	g_usb_present_known = true;

	// The automatic shutdown is a shutdown timer, and behaves like one: it is
	// held at zero for as long as the screen is on or the player is doing
	// something, and it counts only from the moment the screen goes dark with
	// nothing left to do. Turning the screen on puts it back to zero, wherever
	// it had got to.
	//
	// It counts on CLOCK_BOOTTIME, which keeps running while the SoC is
	// suspended, so a device that spends the wait asleep still switches off at
	// the right moment.
	//
	// The cable holds it at zero too. A player left on the charger is not an
	// idle player that forgot to switch off: it is one that was deliberately
	// put down to charge, and switching off under the cable means the display
	// cannot be read without unplugging it and pressing power. The suspend
	// already refuses the cable for its own reasons (see suspend_if_idle());
	// this is the same rule for the shutdown timer, and it starts counting
	// again from the moment the cable comes out.
	bool on_charger = usb_now;
	if (g_screen_on || player_is_busy(playing, input_idle) || on_charger) {
		g_last_active_boot_ms = boottime_ms();
	}
	uint32_t off_idle_wall = boottime_ms() - g_last_active_boot_ms;

	// 4. auto screen-off after the configured input-idle timeout
	if (g_screen_on && g_cfg.screen_off_enabled && !g_screen_on_hold && !g_screen_view_hold &&
		input_idle >= g_cfg.screen_off_timeout_ms) {
		// Say why. A screen that goes dark on its own is indistinguishable
		// from a crash unless the log records that it was the idle timer.
		printf("power: screen off after %u ms without input (timeout %u ms)\n", input_idle,
			   g_cfg.screen_off_timeout_ms);
		power_screen_off();
	}

	// 4a-bis. the shutdown timer, once it has run out.
	//
	//     Before the suspend, not after it: on a tick where both are ready,
	//     suspending first would leave rtc_alarm_arm() with a
	//     deadline already past, so it would arm nothing, that sleep would carry
	//     no alarm and the shutdown would slip by a whole period.
	//     `on_charger` is repeated here only as a guard: the marker above is
	//     already restamped on every tick the cable is in, so this second test
	//     never sees an expired timer on its own. It keeps a cable plugged in
	//     exactly at the deadline from racing the restamp.
	if (g_auto_off_enabled && g_auto_off_ms > 0 && !on_charger && off_idle_wall >= g_auto_off_ms) {
		char why[64];
		snprintf(why, sizeof(why), "%u minutes idle", g_auto_off_ms / 60000u);
		power_auto_off_now(why);
	}

	// 4a-bis-2. the radios, a minute after the screen goes dark
	park_radios_if_idle(now);

	// 4a-bis-3. the real sleep, a minute after the screen goes dark. Stopped and
	//           off the network, the SoC halts the way the stock binary makes it
	//           halt.
	suspend_if_idle(now, playing);

	// 4b. the charger, if it is being held below full: the MP2731 by the
	//     percentage, or the PMIC by its own two switches on the R1
	apply_charge_limit();
	axpcharge_tick();

}

void power_notify_activity(void) {
	pthread_mutex_lock(&g_lock);
	g_last_button_activity_ms = lv_tick_get();
	pthread_mutex_unlock(&g_lock);
}

// On the UI thread: the press is taken now rather than at the timer's next
// tick, up to POWER_TICK_MS away.
static void power_button_now(void *unused) {
	(void)unused;
	if (g_power_timer) {
		lv_timer_ready(g_power_timer);
	}
}

void power_notify_power_button(void) {
	pthread_mutex_lock(&g_lock);
	g_power_button_pending = true;
	pthread_mutex_unlock(&g_lock);
	gui_post(power_button_now, NULL);
}

// --- Runtime configuration ---
void power_set_brightness(long value) {
	long max = brightness_max();
	if (value > max) {
		value = max;
	}
	if (value < BRIGHTNESS_MIN) {
		value = BRIGHTNESS_MIN;
	}
	g_cfg.brightness = value;
	if (g_screen_on) {
		backlight_write(value); // instant (no fade) for a live settings adjustment
	}
}

long power_get_brightness(void) { return g_cfg.brightness; }
long power_get_max_brightness(void) { return brightness_max(); }

void power_hold_screen_on(bool hold) {
	g_screen_on_hold = hold;
	if (!hold) {
		// The hold was released after minutes of untouched screen (a library
		// scan, the power menu): without resetting the idle clocks here the
		// screen-off timer would fire on the very next tick, blanking the
		// panel the moment the long job announces it has finished.
		power_notify_activity();
		if (g_disp) {
			lv_display_trigger_activity(g_disp);
		}
	}
}

void power_hold_screen_for_view(bool hold) {
	if (hold == g_screen_view_hold) {
		return;
	}
	g_screen_view_hold = hold;
	if (!hold) {
		// As above: the idle timer starts over from the moment the view went,
		// not from the last touch before it came up.
		power_notify_activity();
		if (g_disp) {
			lv_display_trigger_activity(g_disp);
		}
	}
}

// Double-tap-to-wake: the touch controller's gesture mode, the same sysfs
// switch the stock player writes (echo on/off > .../gesture_sw, decompile
// FUN_00481fc0). With it on, blanking the panel leaves the controller
// listening for a double tap, which it reports as a power-key press -- the
// button threads then wake the screen exactly as the real power key would.
#define GESTURE_WAKE_NODE "/sys/devices/i2c-1/1-0014/gesture_sw"

bool power_double_tap_wake_enabled(void) { return g_double_tap_wake; }

bool power_double_tap_wake_supported(void) {
	static int answer = -1;
	if (answer < 0) {
		const sysinfo_model_t *model = sysinfo_model();
		// The model says whether the controller can wake the screen at all; the
		// node says whether it takes an order. Both answers are needed: the V3
		// Analog's GT9xx wakes on the gesture from inside its driver and reports
		// it as a power key, with nothing here to write.
		answer = (model && model->tap_wake) || access(GESTURE_WAKE_NODE, F_OK) == 0;
	}
	return answer != 0;
}

void power_set_double_tap_wake(bool enabled) {
	if (!power_double_tap_wake_supported()) {
		g_double_tap_wake = false;
		return;
	}
	g_double_tap_wake = enabled;
	// A board whose switch this is not (the V3 Analog: no gesture node, the
	// driver reports the gesture itself) has nothing to write here. The flag
	// above is the whole of the option there: system.c asks it before letting
	// that key wake a dark screen.
	if (access(GESTURE_WAKE_NODE, F_OK) != 0) {
		return;
	}
	FILE *f = fopen(GESTURE_WAKE_NODE, "w");
	if (!f) {
		printf("power: gesture node %s not writable\n", GESTURE_WAKE_NODE);
		return; // host build, or an unexpected firmware: nothing to switch
	}
	fputs(enabled ? "on" : "off", f);
	fclose(f);
	printf("power: double-tap wake %s\n", enabled ? "on" : "off");
}

void power_set_screen_off_enabled(bool enabled) { g_cfg.screen_off_enabled = enabled; }
void power_set_screen_off_timeout(uint32_t ms) { g_cfg.screen_off_timeout_ms = ms; }

void power_init(const power_config_t *cfg, lv_display_t *disp) {
	g_cfg = *cfg;
	g_disp = disp;
	g_refr_timer = disp ? lv_display_get_refr_timer(disp) : NULL;
	g_screen_on = true;
	if (disp) {
		lv_display_add_event_cb(disp, refr_request_cb, LV_EVENT_REFR_REQUEST, NULL);
	}

	// discover the panel's maximum backlight level
	g_max_brightness = g_cfg.max_brightness_path ? read_long_from_file(g_cfg.max_brightness_path) : -1;

	// if no explicit on-brightness was configured, adopt whatever the panel is
	// currently set to (falling back to max). Never adopt a too-dim value: a
	// prior run may have exited with the screen off, leaving the panel at MIN --
	// adopting that would make the screen appear black once turned "on".
	if (g_cfg.brightness < BRIGHTNESS_MIN) {
		long cur = g_cfg.brightness_path ? read_long_from_file(g_cfg.brightness_path) : -1;
		g_cfg.brightness = cur >= BRIGHTNESS_ON_FLOOR ? cur : brightness_max();
	}
	// Only a model whose screen-off is a framebuffer blank needs a repair at
	// start-up: the previous run may have left the panel blanked, and a blank
	// disarms the DMA that only a fresh FBIOPUT_VSCREENINFO re-arms. The vendor
	// SET_SLEEP model needs none of it -- a reboot re-runs the kernel's own
	// panel init (jzfb_open), so the panel is armed before this code runs. It
	// must not be "repaired" here either: that path is an FBIOBLANK, which this
	// panel is documented never to take (docs/DISPLAY.md, docs/PANEL-POWER.md).
	if (panel_blanking() && !g_cfg.panel_sleep_ioctl) {
		screen_power(true); // make sure the panel is unblanked (in case a prior run left it off)
		// An unblank does not arm the panel's DMA (only a fresh
		// FBIOPUT_VSCREENINFO does), so a run that starts on a panel a previous
		// run blanked would otherwise come up with a live interface and a dead
		// glass. display_wake_begin is the one place that arms it and pans.
		display_wake_begin(disp);
	}
	backlight_write(g_cfg.brightness);


	uint32_t now = lv_tick_get();
	g_last_button_activity_ms = now;
	g_ignore_button_until = now;

	g_last_active_boot_ms = boottime_ms(); // the wall-clock idle marker starts now

	// Suspend to RAM: ON by default, 60 seconds after the screen goes dark,
	// exactly as the stock standby does it (its own sequence: a real, awaited
	// stop of the audio pipeline, Wi-Fi parked, sync(), then `mem`).
	//
	// The stock player puts this panel to sleep with the vendor SET_SLEEP ioctl,
	// not with FBIOBLANK (docs/PANEL-POWER.md), and the port follows it there
	// (panel_sleep_ioctl in board.h, the screen-off path). The deep sleep is the
	// other way of sleeping the panel:
	// the SoC suspends, the panel is powered down, and coming back means a full
	// re-initialisation. That path used to be where this panel's wake-up
	// troubles lived, so the default was off while the cause was unknown; it is
	// now off the critical path -- the port no longer disarms the panel with
	// FBIOBLANK, so nothing has to be re-armed on wake -- and the cycle was
	// verified on the device (suspend, resume, panel back armed and scanning,
	// touch alive).
	//
	// Kept switchable rather than fixed: on resume the kernel runs lcd_power_on
	// and the panel's own table, the only power cycle left that can free a panel
	// that has stopped showing anything without a reboot. [power] standby_mem = 0
	// turns the deep sleep off; standby_mem_seconds sets the wait.
	g_mem_enabled = g_cfg.power_state_path && config_get_bool("power", "standby_mem", POWER_STANDBY_MEM_DEFAULT);
	long mem_secs = config_get_int("power", "standby_mem_seconds", POWER_STANDBY_MEM_SECONDS_DEFAULT);
	g_mem_instant_wakes_max = (int)config_get_int("power", "standby_mem_max_instant", 2);
	if (g_mem_instant_wakes_max < 1) {
		g_mem_instant_wakes_max = 1;
	}
	if (mem_secs <= 0) {
		// 0 is "no standby", and it used to be the opposite: power_set_standby_after()
		// clamps anything below its floor to the floor, so a hand edit meaning
		// "never" produced the shortest wait the setting allows -- the device
		// slept sooner than with the default. Say so and turn the feature off.
		printf("power: standby_mem_seconds = 0: standby to RAM is off\n");
		g_mem_enabled = false;
		mem_secs = POWER_STANDBY_MEM_SECONDS_DEFAULT; // the log line below still reads a sane number
	} else {
		power_set_standby_after((uint32_t)mem_secs);
	}

	// The radios go down on their own clock, not the Standby toggle's: they are
	// worth switching off whether or not the SoC is going to sleep.
	long park_secs = config_get_int("power", "radio_park_seconds", RADIO_PARK_AFTER_MS_DEFAULT / 1000);
	if (park_secs < 15) {
		park_secs = 15; // any lower and a pocket checked twice re-associates for nothing
	}
	g_radio_park_after_ms = (uint32_t)park_secs * 1000u;

	g_power_timer = lv_timer_create(power_timer_cb, POWER_TICK_MS, NULL);
	power_slow_in_standby(g_power_timer, POWER_TICK_STANDBY_MS);

	printf("power: initialized (max_brightness=%ld, on=%ld, screen_off=%s/%ums, mem=%s/%lus, panel_blank=%s)\n",
		   g_max_brightness, g_cfg.brightness, g_cfg.screen_off_enabled ? "on" : "off", g_cfg.screen_off_timeout_ms,
		   g_mem_enabled ? "on" : "off", (unsigned long)mem_secs, g_cfg.blank_path ? "yes" : "no");
}

bool power_radios_parked(void) { return g_wifi_parked || g_bt_parked; }
