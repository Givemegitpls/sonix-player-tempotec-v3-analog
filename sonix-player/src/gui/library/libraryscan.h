#ifndef LIBRARYSCAN_H
#define LIBRARYSCAN_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// The page that indexes the card: a big note, a count that climbs while the
// scan runs, and an OK button once it is done.
extern lv_obj_t *libraryscan_screen;

void libraryscan_init(gui_config_t *cfg);

// Opening the page starts a scan. Called by the switcher when the page is
// loaded, so nothing else has to remember to kick it off.
void libraryscan_begin(void);

// Asks which of the card's top-level folders to scan, saves the choice
// (library_scan_folders_set) and opens the page, which starts the scan.
void libraryscan_choose_folders(void);

// Asks "Check for new music?" and, on yes, brings the library up to date the
// way Detect changes does (library_check_now), whether that setting is on or
// not, ending with a toast that says what changed. With no card, or a check
// already running, it says so instead; with nothing indexed yet it offers the
// scan.
void libraryscan_check_now(void);

#endif /* LIBRARYSCAN_H */
