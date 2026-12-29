#ifndef SORTORDER_H
#define SORTORDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The shared text order of the player: what the library lists, the Browse
// listing, the folder queue and the SonixLink browse list all sort by.
//
// A string is placed first by the script group of its first character, then by
// its code points with case (and accented Latin) folded, and -- where the
// caller asks for it -- by the original code points when the folded forms are
// equal. The order is built on UTF-8, not on the byte-wise C-locale strcasecmp:
// Cyrillic upper and lower case must land together, not in two blocks with
// everything upper-case first.

// Groups, in the order they sort. A string is placed by its first character,
// so "…" comes before "9 Crimes" comes before "Zappa" comes before a title in
// kana, which comes before one in Chinese.
typedef enum {
	SORT_GROUP_EMPTY = 0,
	SORT_GROUP_SYMBOL,
	SORT_GROUP_DIGIT,
	SORT_GROUP_LATIN,
	SORT_GROUP_GREEK,
	SORT_GROUP_CYRILLIC,
	SORT_GROUP_KANA,	// Japanese hiragana/katakana
	SORT_GROUP_CJK,		// Chinese (and Japanese kanji, which share the block)
	SORT_GROUP_HANGUL,	// Korean
	SORT_GROUP_OTHER,
} sort_group_t;

// Decodes one UTF-8 character, advancing *pos past it. Invalid bytes are
// returned as themselves so a mis-encoded name still sorts somewhere sensible.
uint32_t sortorder_utf8_next(const char *text, int length, int *pos);

// Encodes one code point into `out` (four bytes). Returns the bytes written.
int sortorder_utf8_encode(uint32_t code, char *out);

// The group a character is filed under.
sort_group_t sortorder_group_of(uint32_t code);

// Case and accent folding, far enough for the alphabets that have a case at
// all: ASCII, accented Latin, Greek, and Cyrillic U+0400-U+052F (with
// Ё/ё filed under Е).
uint32_t sortorder_fold_case(uint32_t code);

// Skips a leading English or Italian article when `enabled`: "The Beatles"
// files under B. Returns how many bytes were skipped.
int sortorder_skip_article(const char *text, int length, bool enabled);

// Compares two strings in the order above.
//
// `skip_articles` enables the leading-article skip (the library's lists use it;
// a file browser does not -- the folder "The Beatles" belongs under T there).
// `case_tiebreak` breaks a folded-form tie by the original code points, so
// "Альбом" and "альбом" get a stable order instead of being equal to qsort.
// The library's SQL collation leaves it off: its keys are stored in the
// database and compare equal for case-only differences already.
int sortorder_compare(const char *a, int len_a, const char *b, int len_b, bool skip_articles, bool case_tiebreak);

// Writes a byte string whose plain byte order is the same as
// sortorder_compare(..., skip_articles, false). Never empty, holds no zero
// byte after the terminator -- it stores as SQLite TEXT.
void sortorder_key(const char *text, int length, char *out, size_t out_size, bool skip_articles);

#endif // SORTORDER_H
