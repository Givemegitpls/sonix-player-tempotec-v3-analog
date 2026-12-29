#include "sortorder.h"

#include <string.h>
#include <strings.h>

// Decodes one UTF-8 character. Advances *pos past it. Invalid bytes are
// returned as themselves so a mis-encoded tag still sorts somewhere sensible
// instead of stopping the comparison.
uint32_t sortorder_utf8_next(const char *text, int length, int *pos) {
	if (*pos >= length) {
		return 0;
	}

	unsigned char first = (unsigned char)text[*pos];
	int extra;
	uint32_t code;

	if (first < 0x80) {
		(*pos)++;
		return first;
	} else if ((first & 0xE0) == 0xC0) {
		extra = 1;
		code = first & 0x1F;
	} else if ((first & 0xF0) == 0xE0) {
		extra = 2;
		code = first & 0x0F;
	} else if ((first & 0xF8) == 0xF0) {
		extra = 3;
		code = first & 0x07;
	} else {
		(*pos)++;
		return first;
	}

	if (*pos + extra >= length) {
		(*pos)++;
		return first;
	}

	for (int i = 1; i <= extra; i++) {
		unsigned char continuation = (unsigned char)text[*pos + i];
		if ((continuation & 0xC0) != 0x80) {
			(*pos)++;
			return first; // truncated sequence
		}
		code = (code << 6) | (continuation & 0x3F);
	}

	*pos += extra + 1;
	return code;
}

// The other direction: one code point into `out`, which needs four bytes.
// Returns how many were written.
//
// Encoded by hand rather than through a library: what has to hold is that
// these bytes compare the way the code points do, and that is a property of
// this encoder, not of somebody else's. The sort key leans on it (see
// sortorder_key), and sortorder_utf8_next never returns more than four bytes'
// worth, so the last branch is the top of the range and nothing is lost.
int sortorder_utf8_encode(uint32_t code, char *out) {
	if (code < 0x80) {
		out[0] = (char)code;
		return 1;
	}
	if (code < 0x800) {
		out[0] = (char)(0xC0 | (code >> 6));
		out[1] = (char)(0x80 | (code & 0x3F));
		return 2;
	}
	if (code < 0x10000) {
		out[0] = (char)(0xE0 | (code >> 12));
		out[1] = (char)(0x80 | ((code >> 6) & 0x3F));
		out[2] = (char)(0x80 | (code & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | ((code >> 18) & 0x07));
	out[1] = (char)(0x80 | ((code >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((code >> 6) & 0x3F));
	out[3] = (char)(0x80 | (code & 0x3F));
	return 4;
}

sort_group_t sortorder_group_of(uint32_t code) {
	if (code == 0) {
		return SORT_GROUP_EMPTY;
	}
	if (code >= '0' && code <= '9') {
		return SORT_GROUP_DIGIT;
	}
	if ((code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z')) {
		return SORT_GROUP_LATIN;
	}
	if (code < 0x80) {
		return SORT_GROUP_SYMBOL; // the rest of ASCII: punctuation and space
	}
	if (code >= 0xC0 && code <= 0x24F) {
		return SORT_GROUP_LATIN; // accented Latin, Latin Extended-A/B
	}
	if (code >= 0x370 && code <= 0x3FF) {
		return SORT_GROUP_GREEK;
	}
	if (code >= 0x400 && code <= 0x4FF) {
		return SORT_GROUP_CYRILLIC;
	}
	if ((code >= 0x3040 && code <= 0x30FF) || (code >= 0x31F0 && code <= 0x31FF) ||
		(code >= 0xFF66 && code <= 0xFF9D)) {
		return SORT_GROUP_KANA;
	}
	if ((code >= 0x3400 && code <= 0x4DBF) || (code >= 0x4E00 && code <= 0x9FFF) ||
		(code >= 0xF900 && code <= 0xFAFF)) {
		return SORT_GROUP_CJK;
	}
	if ((code >= 0x1100 && code <= 0x11FF) || (code >= 0xAC00 && code <= 0xD7AF)) {
		return SORT_GROUP_HANGUL;
	}
	if (code >= 0x2000 && code <= 0x2BFF) {
		return SORT_GROUP_SYMBOL; // punctuation, arrows, symbols
	}
	return SORT_GROUP_OTHER;
}

// Accented Latin folded to the letter underneath, so "Evolution" and
// "Evolution" with an acute land next to each other instead of the accented
// one being exiled past Z. Covers Latin-1 Supplement and Latin Extended-A,
// which is every accent a European tag realistically carries.
static uint32_t fold_latin_accent(uint32_t code) {
	static const char LATIN1[] = "aaaaaaaceeeeiiii" // C0-CF
								 "dnooooo\0ouuuuyps"  // D0-DF
								 "aaaaaaaceeeeiiii" // E0-EF
								 "dnooooo\0ouuuuypy"; // F0-FF

	if (code >= 0xC0 && code <= 0xFF) {
		char folded = LATIN1[code - 0xC0];
		return folded ? (uint32_t)folded : code; // D7/F7 are the maths signs
	}

	// Latin Extended-A, one entry per code point from 0x100 to 0x17F. Written
	// out run by run rather than counted by hand: the table this replaces was
	// one letter short at U+0134 and every entry after it was shifted, which
	// put S-caron among the Ts and L-stroke among the Ns -- in the sort and,
	// once there was one, on the A-Z strip.
	if (code >= 0x100 && code <= 0x17F) {
		static const char EXT_A[] = "aaaaaa"		// 100-105 A with macron, breve, ogonek
									"cccccccc"		// 106-10D
									"dddd"			// 10E-111
									"eeeeeeeeee"	// 112-11B
									"gggggggg"		// 11C-123
									"hhhh"			// 124-127
									"iiiiiiiiiiii"	// 128-133, the IJ ligature included
									"jj"			// 134-135
									"kkk"			// 136-138
									"llllllllll"	// 139-142, L with stroke included
									"nnnnnnnnn"		// 143-14B
									"oooooooo"		// 14C-153, the OE ligature included
									"rrrrrr"		// 154-159
									"ssssssss"		// 15A-161
									"tttttt"		// 162-167
									"uuuuuuuuuuuu"	// 168-173
									"ww"			// 174-175
									"yyy"			// 176-178
									"zzzzzz"		// 179-17E
									"s";			// 17F the long s
		size_t index = code - 0x100;
		if (index < sizeof(EXT_A) - 1) {
			return (uint32_t)EXT_A[index];
		}
	}

	return code;
}

// Cyrillic upper-case -> lower-case for the whole U+0400-U+052F block, from
// Unicode's lower-case mappings. Sorted, binary-searched. Ё/ё are the one
// exception and are handled before the table: they file under Е.
static uint32_t fold_cyrillic(uint32_t code) {
	static const struct {
		uint16_t from;
		uint16_t to;
	} PAIRS[] = {
		{0x0400, 0x0450}, {0x0402, 0x0452}, {0x0403, 0x0453}, {0x0404, 0x0454}, {0x0405, 0x0455},
		{0x0406, 0x0456}, {0x0407, 0x0457}, {0x0408, 0x0458}, {0x0409, 0x0459}, {0x040A, 0x045A},
		{0x040B, 0x045B}, {0x040C, 0x045C}, {0x040D, 0x045D}, {0x040E, 0x045E}, {0x040F, 0x045F},
		{0x0410, 0x0430}, {0x0411, 0x0431}, {0x0412, 0x0432}, {0x0413, 0x0433}, {0x0414, 0x0434},
		{0x0415, 0x0435}, {0x0416, 0x0436}, {0x0417, 0x0437}, {0x0418, 0x0438}, {0x0419, 0x0439},
		{0x041A, 0x043A}, {0x041B, 0x043B}, {0x041C, 0x043C}, {0x041D, 0x043D}, {0x041E, 0x043E},
		{0x041F, 0x043F}, {0x0420, 0x0440}, {0x0421, 0x0441}, {0x0422, 0x0442}, {0x0423, 0x0443},
		{0x0424, 0x0444}, {0x0425, 0x0445}, {0x0426, 0x0446}, {0x0427, 0x0447}, {0x0428, 0x0448},
		{0x0429, 0x0449}, {0x042A, 0x044A}, {0x042B, 0x044B}, {0x042C, 0x044C}, {0x042D, 0x044D},
		{0x042E, 0x044E}, {0x042F, 0x044F}, {0x0460, 0x0461}, {0x0462, 0x0463}, {0x0464, 0x0465},
		{0x0466, 0x0467}, {0x0468, 0x0469}, {0x046A, 0x046B}, {0x046C, 0x046D}, {0x046E, 0x046F},
		{0x0470, 0x0471}, {0x0472, 0x0473}, {0x0474, 0x0475}, {0x0476, 0x0477}, {0x0478, 0x0479},
		{0x047A, 0x047B}, {0x047C, 0x047D}, {0x047E, 0x047F}, {0x0480, 0x0481}, {0x048A, 0x048B},
		{0x048C, 0x048D}, {0x048E, 0x048F}, {0x0490, 0x0491}, {0x0492, 0x0493}, {0x0494, 0x0495},
		{0x0496, 0x0497}, {0x0498, 0x0499}, {0x049A, 0x049B}, {0x049C, 0x049D}, {0x049E, 0x049F},
		{0x04A0, 0x04A1}, {0x04A2, 0x04A3}, {0x04A4, 0x04A5}, {0x04A6, 0x04A7}, {0x04A8, 0x04A9},
		{0x04AA, 0x04AB}, {0x04AC, 0x04AD}, {0x04AE, 0x04AF}, {0x04B0, 0x04B1}, {0x04B2, 0x04B3},
		{0x04B4, 0x04B5}, {0x04B6, 0x04B7}, {0x04B8, 0x04B9}, {0x04BA, 0x04BB}, {0x04BC, 0x04BD},
		{0x04BE, 0x04BF}, {0x04C0, 0x04CF}, {0x04C1, 0x04C2}, {0x04C3, 0x04C4}, {0x04C5, 0x04C6},
		{0x04C7, 0x04C8}, {0x04C9, 0x04CA}, {0x04CB, 0x04CC}, {0x04CD, 0x04CE}, {0x04D0, 0x04D1},
		{0x04D2, 0x04D3}, {0x04D4, 0x04D5}, {0x04D6, 0x04D7}, {0x04D8, 0x04D9}, {0x04DA, 0x04DB},
		{0x04DC, 0x04DD}, {0x04DE, 0x04DF}, {0x04E0, 0x04E1}, {0x04E2, 0x04E3}, {0x04E4, 0x04E5},
		{0x04E6, 0x04E7}, {0x04E8, 0x04E9}, {0x04EA, 0x04EB}, {0x04EC, 0x04ED}, {0x04EE, 0x04EF},
		{0x04F0, 0x04F1}, {0x04F2, 0x04F3}, {0x04F4, 0x04F5}, {0x04F6, 0x04F7}, {0x04F8, 0x04F9},
		{0x04FA, 0x04FB}, {0x04FC, 0x04FD}, {0x04FE, 0x04FF}, {0x0500, 0x0501}, {0x0502, 0x0503},
		{0x0504, 0x0505}, {0x0506, 0x0507}, {0x0508, 0x0509}, {0x050A, 0x050B}, {0x050C, 0x050D},
		{0x050E, 0x050F}, {0x0510, 0x0511}, {0x0512, 0x0513}, {0x0514, 0x0515}, {0x0516, 0x0517},
		{0x0518, 0x0519}, {0x051A, 0x051B}, {0x051C, 0x051D}, {0x051E, 0x051F}, {0x0520, 0x0521},
		{0x0522, 0x0523}, {0x0524, 0x0525}, {0x0526, 0x0527}, {0x0528, 0x0529}, {0x052A, 0x052B},
		{0x052C, 0x052D}, {0x052E, 0x052F},
	};

	size_t lo = 0, hi = sizeof(PAIRS) / sizeof(PAIRS[0]);
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (PAIRS[mid].from < code) {
			lo = mid + 1;
		} else if (PAIRS[mid].from > code) {
			hi = mid;
		} else {
			return PAIRS[mid].to;
		}
	}
	return code;
}

// Case folding, far enough for the alphabets that have a case at all.
uint32_t sortorder_fold_case(uint32_t code) {
	if (code >= 'A' && code <= 'Z') {
		return code + 32;
	}
	if (code >= 0xC0 && code <= 0x17F) {
		return fold_latin_accent(code);
	}
	if (code >= 0x391 && code <= 0x3A9) {
		return code + 32; // Greek
	}
	if (code >= 0x400 && code <= 0x52F) {
		if (code == 0x401 || code == 0x451) {
			return 0x435; // Ё files under Е, the way an accent files under its letter
		}
		return fold_cyrillic(code);
	}
	return code;
}

// Skips a leading article so "The Beatles" files under B. Only English and
// Italian, which is what a tag on this device is most likely to be in.
int sortorder_skip_article(const char *text, int length, bool enabled) {
	if (!enabled) {
		return 0;
	}
	static const char *const ARTICLES[] = {"the ", "a ",  "an ", "il ",  "lo ", "la ", "i ",
										   "gli ", "le ", "l'",  "un ", "uno ", "una "};

	for (size_t i = 0; i < sizeof(ARTICLES) / sizeof(ARTICLES[0]); i++) {
		int article_length = (int)strlen(ARTICLES[i]);
		if (length > article_length && strncasecmp(text, ARTICLES[i], (size_t)article_length) == 0) {
			return article_length;
		}
	}
	return 0;
}

// The original code points, compared as they are: the tie-break after the
// folded comparison, and (with case_tiebreak off) the whole of the library's
// order, which returns early on a folded difference before reaching here.
static int compare_raw(const char *text_a, int len_a, const char *text_b, int len_b) {
	int pos_a = 0, pos_b = 0;
	for (;;) {
		uint32_t code_a = sortorder_utf8_next(text_a, len_a, &pos_a);
		uint32_t code_b = sortorder_utf8_next(text_b, len_b, &pos_b);
		if (code_a != code_b) {
			return code_a < code_b ? -1 : 1;
		}
		if (code_a == 0) {
			return 0;
		}
	}
}

int sortorder_compare(const char *a, int len_a, const char *b, int len_b, bool skip_articles, bool case_tiebreak) {
	const char *text_a = a ? a : "";
	const char *text_b = b ? b : "";
	if (!a) {
		len_a = 0;
	}
	if (!b) {
		len_b = 0;
	}

	int pos_a = sortorder_skip_article(text_a, len_a, skip_articles);
	int pos_b = sortorder_skip_article(text_b, len_b, skip_articles);

	int peek_a = pos_a, peek_b = pos_b;
	uint32_t first_a = sortorder_utf8_next(text_a, len_a, &peek_a);
	uint32_t first_b = sortorder_utf8_next(text_b, len_b, &peek_b);

	sort_group_t group_a = sortorder_group_of(first_a);
	sort_group_t group_b = sortorder_group_of(first_b);

	if (group_a != group_b) {
		return group_a < group_b ? -1 : 1;
	}

	for (;;) {
		uint32_t code_a = sortorder_utf8_next(text_a, len_a, &pos_a);
		uint32_t code_b = sortorder_utf8_next(text_b, len_b, &pos_b);

		if (code_a == 0 || code_b == 0) {
			if (code_a == code_b) {
				return case_tiebreak ? compare_raw(text_a, len_a, text_b, len_b) : 0;
			}
			return code_a == 0 ? -1 : 1;
		}

		code_a = sortorder_fold_case(code_a);
		code_b = sortorder_fold_case(code_b);

		if (code_a != code_b) {
			return code_a < code_b ? -1 : 1;
		}
	}
}

// The collation's order, written down as bytes.
//
// sortorder_compare() above compares two things, in order: the script group of
// the first character, then the folded code points one at a time. Both go into
// a string whose plain byte order is that same order -- the group as one
// printable digit, then the folded code points re-encoded as UTF-8, whose byte
// order is code point order, which is exactly what the collation compares.
// Where one string runs out first, memcmp over the shorter length and then the
// lengths is the same answer the collation gives, and that is what SQLite's
// BINARY collation does.
//
// So "ORDER BY sortkey" answers what "ORDER BY name COLLATE listorder" answers,
// and an ordinary index can serve it. That is the whole point: the collation is
// registered at runtime, so no index can be built on it, and a list ordered by
// it has to sort the entire table into a temporary b-tree before drawing a row.
//
// The key holds no zero byte and is never empty, so it stores as TEXT.
void sortorder_key(const char *text, int length, char *out, size_t out_size, bool skip_articles) {
	if (!out || out_size < 2) {
		return;
	}
	if (!text) {
		text = "";
		length = 0;
	}

	int pos = sortorder_skip_article(text, length, skip_articles);

	// The group of the first character, unfolded -- the collation looks at it
	// before it folds anything. The enum's numbering is the order the groups
	// sort in, and there are ten of them, so one digit says it and compares the
	// right way round.
	int peek = pos;
	uint32_t first = sortorder_utf8_next(text, length, &peek);
	size_t at = 0;
	out[at++] = (char)('0' + (int)sortorder_group_of(first));

	for (;;) {
		uint32_t code = sortorder_utf8_next(text, length, &pos);
		if (code == 0) {
			break;
		}
		code = sortorder_fold_case(code);

		char encoded[4];
		int bytes = sortorder_utf8_encode(code, encoded);

		if (at + (size_t)bytes >= out_size) {
			// Two names sharing five hundred bytes of prefix get the same key
			// and land next to each other in an order nothing else decides.
			break;
		}
		memcpy(out + at, encoded, (size_t)bytes);
		at += (size_t)bytes;
	}

	out[at] = '\0';
}
