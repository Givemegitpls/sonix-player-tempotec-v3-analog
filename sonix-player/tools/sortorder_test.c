// sortorder_test -- the shared text order, as an executable.
//
// The rule lives in src/system/core/sortorder.c, which depends on nothing but
// libc, so both a developer's machine and the CI can build this file with the
// host compiler and run it -- no SDL, no LVGL, no MIPS toolchain:
//
//   cc -O2 -o /tmp/sortorder_test tools/sortorder_test.c src/system/core/sortorder.c
//   /tmp/sortorder_test
//
// What is checked: Cyrillic upper and lower case land together (not in two
// blocks), Ё files under Е, accented Latin folds to its base letter, the full
// Cyrillic U+0400-U+052F range folds, the script groups keep their order, the
// leading article skip is a flag callers choose, and the filename order keeps
// the hyphen rule the V1 has (2-21 before 20; names are expected to use 1-01).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/system/core/sortorder.h"

static int failures;
static bool sort_skip_articles;
static bool sort_case_tiebreak;

static int compare_file(const void *a, const void *b) {
	const char *const *pa = a;
	const char *const *pb = b;
	return sortorder_compare(*pa, (int)strlen(*pa), *pb, (int)strlen(*pb), sort_skip_articles, sort_case_tiebreak);
}

static void expect_order(const char *what, const char *const *input, const char *const *want, size_t count,
						 bool skip_articles, bool case_tiebreak) {
	const char *got[16];
	if (count > sizeof(got) / sizeof(got[0])) {
		printf("FAIL  %s: too many cases\n", what);
		failures++;
		return;
	}
	memcpy(got, input, count * sizeof(got[0]));
	sort_skip_articles = skip_articles;
	sort_case_tiebreak = case_tiebreak;
	qsort(got, count, sizeof(got[0]), compare_file);

	bool ok = true;
	for (size_t i = 0; i < count; i++) {
		if (strcmp(got[i], want[i]) != 0) {
			ok = false;
		}
	}
	if (ok) {
		printf("ok    %s\n", what);
		return;
	}
	printf("FAIL  %s\n", what);
	for (size_t i = 0; i < count; i++) {
		printf("        %zu: got %-28s want %s\n", i, got[i], want[i]);
	}
	failures++;
}

int main(void) {
	// Case folding: "Альбом" and "альбом" are one word in the order; the raw
	// code points only break the tie, keeping upper case first.
	const char *const cyr_in[] = {"артист", "Альбом", "альбом", "Артист"};
	const char *const cyr_want[] = {"Альбом", "альбом", "Артист", "артист"};
	expect_order("Cyrillic case folds into one block", cyr_in, cyr_want, 4, false, true);

	// Ё files under Е, not before А and not after Я; tie-break keeps Ё before е.
	const char *const yo_in[] = {"яблоко", "ёжик", "Ёлка", "елка", "еда"};
	const char *const yo_want[] = {"еда", "ёжик", "Ёлка", "елка", "яблоко"};
	expect_order("Ё files under Е", yo_in, yo_want, 5, false, true);

	// Accented Latin folds to the letter underneath, and the raw tie-break
	// keeps the plain spelling before the accented one.
	const char *const acc_in[] = {"Björk", "Bjorx", "Bjork"};
	const char *const acc_want[] = {"Bjork", "Björk", "Bjorx"};
	expect_order("accents fold to their base letter", acc_in, acc_want, 3, false, true);

	// Script groups: symbol, digit, Latin, Cyrillic, kana, CJK, hangul.
	const char *const grp_in[] = {"한국어", "中文", "Яблоко", "!Cover", "Apple", "01 Intro", "Альбом", "こんにちは"};
	const char *const grp_want[] = {"!Cover", "01 Intro", "Apple", "Альбом", "Яблоко", "こんにちは", "中文", "한국어"};
	expect_order("script groups keep their order", grp_in, grp_want, 8, false, true);

	// Ukrainian and the rest of U+0400-U+052F: Ґ/ґ fold with Г/г; ё/Ё already
	// covered. A case-sensitive comparator would keep Ґ apart from ґ.
	const char *const ext_in[] = {"ґанок", "Ганок", "Ґанок"};
	const char *const ext_want[] = {"Ганок", "Ґанок", "ґанок"};
	expect_order("extended Cyrillic case folds", ext_in, ext_want, 3, false, true);

	// The filename convention is 1-01 ... 1-20, 2-21 ...; with that, 2-21 still
	// sorts before 20 as on the V1 -- punctuation is not moved around.
	const char *const num_in[] = {"20 We Got the Power.flac", "19 Hallelujah Money.flac", "2-21 Interlude.flac"};
	const char *const num_want[] = {"19 Hallelujah Money.flac", "2-21 Interlude.flac", "20 We Got the Power.flac"};
	expect_order("plain code point order keeps 2-21 before 20", num_in, num_want, 3, false, true);

	// The article skip belongs to the library's lists; a file browser turns it
	// off so "The Beatles" stays under T.
	const char *const art_in[] = {"The Beatles", "Cats"};
	const char *const art_skip_want[] = {"The Beatles", "Cats"};
	const char *const art_no_skip_want[] = {"Cats", "The Beatles"};
	expect_order("skip_articles=true files The Beatles under B", art_in, art_skip_want, 2, true, true);
	expect_order("skip_articles=false leaves The Beatles under T", art_in, art_no_skip_want, 2, false, true);

	// The stored key has to keep the library's order: group byte then folded
	// code points, equal for case-only variants.
	char ka[256], kb[256], kc[256];
	sortorder_key("Альбом", (int)strlen("Альбом"), ka, sizeof(ka), false);
	sortorder_key("альбом", (int)strlen("альбом"), kb, sizeof(kb), false);
	sortorder_key("Apple", (int)strlen("Apple"), kc, sizeof(kc), false);
	if (strcmp(ka, kb) == 0 && strcmp(kc, ka) < 0) {
		printf("ok    sort key matches the library collation\n");
	} else {
		printf("FAIL  sort key matches the library collation\n");
		failures++;
	}

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("all sortorder tests passed\n");
	return 0;
}
