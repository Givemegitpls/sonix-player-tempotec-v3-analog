#ifndef BUNDLE_H
#define BUNDLE_H

#include <stdbool.h>
#include <stddef.h>

// The component half of an update: everything in a package that is not the
// player binary itself.
//
// A package of kind "player" carries one file and the launcher swaps it; that
// path is playerupdate.c and stays as it is. A package of kind "components"
// carries the binary *and* a set of our files -- languages, fonts, icons, the
// Bluetooth userland, our libraries -- in one tar on the card:
//
//   <card>/sonix/update.tar        the archive, kept until the update commits
//   <card>/sonix/player.new        the binary, extracted by the player at staging
//   <card>/sonix/player.sha256     its digest, for the launcher's --verify
//   <card>/sonix/bundle.sha256     the archive's digest, for the re-check below
//   <card>/sonix/pending           "there is something to install"
//
// The launcher does its part first (it knows one file and nothing else), and the
// new player applies the rest before it builds its interface: at that point
// nothing of ours is mapped, which is the only moment the files can be replaced
// safely. Coming up afterwards commits the update; a player that never gets that
// far leaves a trial marker behind and the next start undoes the set.
//
// The manifest's two lists are what make "no leftovers" true without a registry
// in the binary:
//
//   files   what should exist after the update -- path, mode, size, sha256
//   known   every path this port has ever shipped (sonix-packer/tools/update-paths.list)
//
// and the applier deletes `known - files` that it finds on the device. A device
// updated from any older version ends up with exactly the current set.
//
// Paths are relative to the rootfs: "usr/resource/sonix/fonts/default.otf".

typedef enum {
	BUNDLE_NOTHING = 0, // nothing staged, or a player-only package
	BUNDLE_APPLIED,     // the set is in place; the interface will commit it
	BUNDLE_FAILED,      // refused, and nothing was changed
} bundle_state_t;

// True when a path may be written or removed at all: relative, inside the tree,
// and never one of the files that make up the way back (see bundle_path_allowed
// in bundle.c for the list and the reason for each).
bool bundle_path_allowed(const char *path);

// Applies whatever is staged. Meant to be called once, early in start-up, before
// the fonts and the language files are read -- so that a set that breaks the
// player is undone before it can.
bundle_state_t bundle_apply_staged(char *why, size_t why_n);

// Called by the trial machinery on every start, before bundle_apply_staged().
//
// * no trial marker: nothing to do, returns false
// * a marker with a count below the limit: increments it and returns false --
//   this start is the second chance the new set gets
// * a marker at the limit: the set never let the interface come up twice, so it
//   is rolled back from the card's backup and true is returned ("rollback done")
bool bundle_trial_expired(void);

// The player cannot come up with the set it applied: undo it now.
//
// The counter below is the shield for a player that *dies*; this is the one for a
// player that decides not to (park(), when a font or the framebuffer is the
// reason). Parking would leave the device with no interface and no way for the
// counter to move -- so the set is rolled back here, and the caller exits, which
// is what makes the launcher start the player again.
//
// True when a set was rolled back (or there was nothing to roll back to and the
// marker was still there, which is the same thing from the caller's side).
bool bundle_abort_trial(void);

// The interface is up: drop the trial marker, the archive and the backups. This
// is the commit, exactly as the player's own message to the launcher is.
void bundle_commit(void);

#endif /* BUNDLE_H */
