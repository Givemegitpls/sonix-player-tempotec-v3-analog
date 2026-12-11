// The index, without a network.
//
// `updateindex_parse()` is what the player runs on the document it fetched; this
// runs the same function over the shapes a release has had and will have, so a
// change to the parsing is a table entry and not a device. Built and run by CI
// beside the version rule's own table.
//
//   cc -O2 -Isonix-player -DSONIX_BUILD_VERSION='"1.3.3/0.7.0"'
//      -DSONIX_BOARD_ID='"v3_analog"' -o updateindex_test
//      sonix-player/tools/updateindex_test.c sonix-player/src/system/device/updateindex.c
//      sonix-player/src/system/core/json.c sonix-player/src/system/core/version.c

#include <stdio.h>
#include <string.h>

#include "src/system/device/updateindex.h"

typedef struct {
	const char *name;
	const char *json;
	bool ok;
	const char *expect_url; // substring of url, NULL to skip
} case_t;

static const char *INDEX = "https://example.invalid/releases/download/0.7.0/index.json";

static int failures;

static void expect(bool got, bool want, const char *name, const char *what) {
	if (got == want) {
		return;
	}
	printf("FAIL %-34s %s: got %d, want %d\n", name, what, (int)got, (int)want);
	failures++;
}

static void expect_str(const char *got, const char *want, const char *name) {
	if (strstr(got, want) != NULL) {
		return;
	}
	printf("FAIL %-34s url: got '%s', wanted '%s' inside\n", name, got, want);
	failures++;
}

int main(void) {
	static const case_t cases[] = {
		{
			.name = "player only",
			.json = "{\"format\":1,\"devices\":[{\"board\":\"v3_analog\",\"version\":\"1.3.3/0.7.0\","
					"\"requires_image\":\"\",\"notes\":\"\",\"package\":\"sonix-player-update-v3_analog.tar\","
					"\"size\":7168000,\"sha256\":\"aa\"}]}",
			.ok = true,
			.expect_url = "https://example.invalid/releases/download/0.7.0/sonix-player-update-v3_analog.tar",
		},
		{
			// A release from the days of two artifacts may still say this. The field
			// is not read any more; a player must not choke on it.
			.name = "an unknown field is ignored",
			.json = "{\"format\":1,\"devices\":[{\"board\":\"v3_analog\",\"version\":\"1.3.3/0.7.1\","
					"\"package\":\"sonix-player-update-v3_analog.tar\",\"size\":7168000,\"sha256\":\"aa\","
					"\"components\":{\"package\":\"x.tar\",\"size\":1,\"sha256\":\"bb\"}}]}",
			.ok = true,
			.expect_url = "https://example.invalid/releases/download/0.7.0/sonix-player-update-v3_analog.tar",
		},
		{
			.name = "another board",
			.json = "{\"format\":1,\"devices\":[{\"board\":\"r1\",\"version\":\"1.3.3/0.7.0\","
					"\"package\":\"p.tar\",\"size\":1,\"sha256\":\"aa\"}]}",
			.ok = false,
		},
		{
			.name = "entry without a digest",
			.json = "{\"format\":1,\"devices\":[{\"board\":\"v3_analog\",\"version\":\"1.3.3/0.7.0\","
					"\"package\":\"p.tar\",\"size\":1}]}",
			.ok = false,
		},
		{
			.name = "not JSON",
			.json = "<html>404</html>",
			.ok = false,
		},
		{
			.name = "no devices",
			.json = "{\"format\":1}",
			.ok = false,
		},
	};


	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		const case_t *c = &cases[i];
		playerupdate_remote_t out;
		char why[192] = "";
		bool ok = updateindex_parse(c->json, INDEX, &out, why, sizeof(why));
		expect(ok, c->ok, c->name, "ok");
		if (!ok) {
			if (why[0] == 0) {
				printf("FAIL %-34s refused without a reason\n", c->name);
				failures++;
			}
			continue;
		}
		if (c->expect_url) {
			expect_str(out.url, c->expect_url, c->name);
		}
	}

	if (failures > 0) {
		printf("updateindex_test: %d failure(s)\n", failures);
		return 1;
	}
	printf("updateindex_test: ok\n");
	return 0;
}
