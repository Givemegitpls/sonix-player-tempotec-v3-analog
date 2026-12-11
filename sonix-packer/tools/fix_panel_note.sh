#!/bin/sh
#
# fix_panel_note.sh <language-directory>
#
# Rewrites the one interface string that names a panel size: the screensaver's
# note. The assets come from the Blaze, whose glass is 480x720 (the R3 Pro II's
# too, and the R1's own tree says 480x800), while this board draws at 320x480 --
# board.h -- and the player judges the card's Screensaver folder by exactly that,
# screensaverpics_usable() against cfg->screen_width/height. A note promising
# 480x720 therefore sends the user to pictures the player silently refuses, and
# the note is the only thing they have to go on.
#
# Called on the language directory of whatever is about to ship the assets, so
# there is one copy of the rule for both routes: the firmware image
# (install_tree.sh) and the over-the-air payload (make_payload.sh). The assets
# themselves are not edited -- they are packed into the Blaze's own image as
# well, where 480x720 is the truth.
#
# Norsk.ini spells the size with spaces around the x, hence the loose match. A
# directory with no .ini in it is an error rather than a no-op: silence there
# would be a payload whose text was never checked.
set -eu

DIR=${1:-}
[ -n "$DIR" ] || { echo "usage: $0 <language-directory>" >&2; exit 2; }
[ -d "$DIR" ] || { echo "fix_panel_note: $DIR is not a directory" >&2; exit 1; }

found=0
for file in "$DIR"/*.ini; do
	[ -f "$file" ] || continue
	found=$((found + 1))
	# Rewritten through a temporary, the same way install_tree.sh does it: sed -i
	# is spelled differently from one sed to the next, and a rewrite that drops
	# the file's mode is a file the packer's chmod pass then has to guess at.
	mode=$(stat -c%a "$file")
	sed -E "s/480[[:space:]]*x[[:space:]]*720/320x480/g" "$file" > "$file.panel_note.tmp"
	chmod "$mode" "$file.panel_note.tmp"
	mv "$file.panel_note.tmp" "$file"
	grep -q "320x480" "$file" ||
		{ echo "fix_panel_note: $file does not carry this panel's size" >&2; exit 1; }
done

[ "$found" -gt 0 ] || { echo "fix_panel_note: no .ini files in $DIR" >&2; exit 1; }
echo "fix_panel_note: $found language files now name this panel's 320x480"
