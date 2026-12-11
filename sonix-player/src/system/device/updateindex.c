#include "updateindex.h"

#include <stdio.h>
#include <string.h>

#include "src/system/core/json.h"
#include "src/system/core/sha256.h"
#include "src/system/core/version.h"

// "the index at .../index.json" + "sonix-bundle-v3_analog.tar" -> ".../sonix-bundle-v3_analog.tar":
// a release keeps its assets beside its index, so a name is enough for the
// common case, and an explicit `url` overrides it for anything else.
static void derive_package_url(const char *index_url, const char *package, char *out, size_t size) {
	const char *slash = strrchr(index_url, '/');
	if (!slash) {
		snprintf(out, size, "%s", package);
		return;
	}
	size_t prefix = (size_t)(slash - index_url) + 1;
	if (prefix >= size) {
		prefix = size - 1;
	}
	memcpy(out, index_url, prefix);
	out[prefix] = 0;
	snprintf(out + prefix, size - prefix, "%s", package);
}

bool updateindex_parse(const char *body, const char *index_url, playerupdate_remote_t *out, char *why, size_t why_n) {
	memset(out, 0, sizeof(*out));
	why[0] = 0;

	json_doc_t doc;
	if (!json_parse(body, &doc)) {
		snprintf(why, why_n, "the index is not valid JSON");
		return false;
	}

	bool ok = false;
	int devices = json_get(&doc, json_root(&doc), "devices");
	int count = devices >= 0 ? json_len(&doc, devices) : 0;
	for (int i = 0; i < count && !ok; i++) {
		int d = json_at(&doc, devices, i);
		char board[32] = "";
		if (d < 0 || !json_obj_str(&doc, d, "board", board, sizeof(board)) ||
			strcmp(board, player_board_id()) != 0) {
			continue;
		}
		long size = json_obj_long(&doc, d, "size", 0);
		char version[64] = "", package[96] = "", sha[SHA256_HEX_LEN] = "", explicit_url[320] = "";
		if (!json_obj_str(&doc, d, "version", version, sizeof(version)) ||
			!json_obj_str(&doc, d, "package", package, sizeof(package)) ||
			!json_obj_str(&doc, d, "sha256", sha, sizeof(sha))) {
			snprintf(why, why_n, "the index's entry for %s is incomplete", player_board_id());
			break;
		}
		snprintf(out->version, sizeof(out->version), "%s", version);
		snprintf(out->package, sizeof(out->package), "%s", package);
		snprintf(out->sha256, sizeof(out->sha256), "%s", sha);
		out->size = size;
		if (!json_obj_str(&doc, d, "notes", out->notes, sizeof(out->notes))) {
			out->notes[0] = 0;
		}
		if (json_obj_str(&doc, d, "url", explicit_url, sizeof(explicit_url)) && explicit_url[0]) {
			snprintf(out->url, sizeof(out->url), "%s", explicit_url);
		} else {
			derive_package_url(index_url, package, out->url, sizeof(out->url));
		}

		ok = true;
	}
	json_free(&doc);

	if (!ok && why[0] == 0) {
		snprintf(why, why_n, "no package in the index for %s", player_board_id());
	}
	return ok;
}
