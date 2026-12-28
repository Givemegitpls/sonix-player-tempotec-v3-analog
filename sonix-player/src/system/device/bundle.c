#include "bundle.h"

#include <dirent.h>
#include <stdarg.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/core/json.h"
#include "src/system/core/sha256.h"
#include "src/system/core/version.h"
#include "src/system/device/system.h"

// The archive is a plain tar for the same reason the package is: inflating needs
// memory the player does not have. Order inside it: manifest.json, sonix_player,
// then every file of `files` in the same order the manifest lists them, which is
// what lets the applier walk one stream instead of seeking.
#define TAR_BLOCK 512
#define MANIFEST_MAX 262144 // 56 paths today; a language file set of a thousand fits
#define PATH_LEN 192        // a rootfs path of ours, not PATH_MAX: a fixed array of these is small
#define MAX_FILES 1024
// The bundle's members live under one prefix in the package, so a listing of the
// archive reads as package (manifest, binary, bundle.json) and payload (res/...).
#define BUNDLE_PREFIX "res/"
#define TRIAL_LIMIT 2

// The two files the launcher owns and the boot path are refused here as well as
// being absent from update-paths.list: a bundle that names one of them is a
// bundle built by something that did not read the rule, and the moment to say so
// is before a byte is written.
static const char *const FORBIDDEN[] = {
	"usr/bin/sonix_player",
	"usr/bin/sonix_launch",
	"usr/bin/sonix_player.sh",
	"usr/resource/sonix/components/system-info.json",
};

typedef struct {
	char path[PATH_LEN];
	long mode;
	long size;
	char sha[SHA256_HEX_LEN];
} bundle_file_t;

typedef struct {
	bundle_file_t *files;
	int file_count;
	char **known;
	int known_count;
	char version[64];
	char assets_version[32];
} bundle_t;

typedef struct {
	char name[256];
	long size;
	long data;
	long next;
} tar_entry_t;


// The apply runs before the player's own log is attached to the card, and
// stdout/stderr at that point go into the stamping stream and are dropped. So it
// keeps its own line of record, beside the launcher's: the only way to answer
// "why did the update not apply" on a device that came up anyway.
static void say(const char *fmt, ...) {
	FILE *f = fopen("/data/bundle.log", "a");
	if (!f) {
		return;
	}
	va_list args;
	va_start(args, fmt);
	vfprintf(f, fmt, args);
	va_end(args);
	fputc('\n', f);
	fflush(f);
	fsync(fileno(f));
	fclose(f);
}

// ---------------------------------------------------------------------------
// paths
// ---------------------------------------------------------------------------

bool bundle_path_allowed(const char *path) {
	if (!path || !path[0] || path[0] == '/') {
		return false;
	}
	if (strlen(path) >= PATH_LEN) {
		return false;
	}
	if (strstr(path, "..") != NULL) {
		return false;
	}
	for (size_t i = 0; i < sizeof(FORBIDDEN) / sizeof(FORBIDDEN[0]); i++) {
		if (strcmp(path, FORBIDDEN[i]) == 0) {
			return false;
		}
	}
	if (strncmp(path, "etc/init.d/", 11) == 0) {
		return false;
	}
	return true;
}

// Where the card is, early enough to matter.
//
// storage_sd_root() answers only once the storage service has mounted the card,
// and that is well after this runs: the apply has to happen before the fonts and
// the language files are read, and those are loaded before the service starts.
// The card itself is mounted by init before the player is exec'd -- the launcher
// reads player.new off it -- so the question is only which of the mount-point
// names it ended up on. The answer is our own directory: sonix/ exists on the
// card and nowhere else.
static const char *card_base(void) {
	const char *root = storage_sd_root();
	if (root && root[0]) {
		return root;
	}
	size_t count = 0;
	const char *const *names = storage_sd_root_aliases(&count);
	for (size_t i = 0; i < count; i++) {
		char probe[256];
		struct stat st;
		if ((size_t)snprintf(probe, sizeof(probe), "%s/sonix", names[i]) >= sizeof(probe)) {
			continue;
		}
		if (stat(probe, &st) == 0 && S_ISDIR(st.st_mode)) {
			return names[i];
		}
	}
	return NULL;
}

// "<card>/sonix/<rel>", or "" when the result does not fit.
static void sonix_path(char *out, size_t size, const char *rel) {
	const char *root = card_base();
	if (!root || !root[0] || (size_t)snprintf(out, size, "%s/sonix/%s", root, rel) >= size) {
		out[0] = '\0';
	}
}

// ---------------------------------------------------------------------------
// small file helpers
// ---------------------------------------------------------------------------

static bool mkdir_p(const char *path) {
	char work[512];
	if ((size_t)snprintf(work, sizeof(work), "%s", path) >= sizeof(work)) {
		return false;
	}
	for (char *p = work + 1; *p; p++) {
		if (*p != '/') {
			continue;
		}
		*p = 0;
		if (mkdir(work, 0755) != 0 && errno != EEXIST) {
			return false;
		}
		*p = '/';
	}
	return mkdir(work, 0755) == 0 || errno == EEXIST;
}

static bool mkdir_parent(const char *path) {
	char work[512];
	if ((size_t)snprintf(work, sizeof(work), "%s", path) >= sizeof(work)) {
		return false;
	}
	char *slash = strrchr(work, '/');
	if (!slash) {
		return true;
	}
	*slash = 0;
	return work[0] ? mkdir_p(work) : true;
}

static bool read_file(const char *path, char **out, long *len) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		return false;
	}
	long size = 0;
	if (fseek(f, 0, SEEK_END) == 0) {
		size = ftell(f);
	}
	if (size < 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return false;
	}
	char *buf = malloc((size_t)size + 1);
	if (!buf) {
		fclose(f);
		return false;
	}
	size_t got = fread(buf, 1, (size_t)size, f);
	fclose(f);
	if ((long)got != size) {
		free(buf);
		return false;
	}
	buf[size] = 0;
	*out = buf;
	*len = size;
	return true;
}

static bool write_text(const char *path, const char *text) {
	if (!mkdir_parent(path)) {
		return false;
	}
	FILE *f = fopen(path, "wb");
	if (!f) {
		return false;
	}
	size_t len = strlen(text);
	bool ok = fwrite(text, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
	fclose(f);
	return ok;
}

// Copy with an fsync, because the card and the rootfs are two devices: what is
// in the page cache when the power goes is a backup that does not exist.
static bool copy_file(const char *from, const char *to, long mode) {
	if (!mkdir_parent(to)) {
		return false;
	}
	FILE *in = fopen(from, "rb");
	if (!in) {
		return false;
	}
	FILE *out = fopen(to, "wb");
	if (!out) {
		fclose(in);
		return false;
	}
	static char buf[32768];
	bool ok = true;
	for (;;) {
		size_t got = fread(buf, 1, sizeof(buf), in);
		if (got == 0) {
			break;
		}
		if (fwrite(buf, 1, got, out) != got) {
			ok = false;
			break;
		}
	}
	if (ok && (fflush(out) != 0 || fsync(fileno(out)) != 0)) {
		ok = false;
	}
	fclose(out);
	fclose(in);
	if (!ok) {
		unlink(to);
		return false;
	}
	return chmod(to, (mode_t)(mode ? mode : 0644)) == 0;
}

static bool file_exists(const char *path) {
	struct stat st;
	return stat(path, &st) == 0;
}

static bool remove_tree(const char *path) {
	DIR *d = opendir(path);
	if (d) {
		struct dirent *e;
		while ((e = readdir(d)) != NULL) {
			if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
				continue;
			}
			char child[512];
			if ((size_t)snprintf(child, sizeof(child), "%s/%s", path, e->d_name) >= sizeof(child)) {
				continue;
			}
			remove_tree(child);
		}
		closedir(d);
	}
	if (unlink(path) == 0) {
		return true;
	}
	return rmdir(path) == 0;
}

// ---------------------------------------------------------------------------
// tar
// ---------------------------------------------------------------------------

static unsigned long long tar_octal(const char *field, size_t len) {
	unsigned long long v = 0;
	for (size_t i = 0; i < len && field[i]; i++) {
		if (field[i] == ' ') {
			continue;
		}
		if (field[i] < '0' || field[i] > '7') {
			break;
		}
		v = v * 8 + (unsigned)(field[i] - '0');
	}
	return v;
}

static bool tar_next(FILE *f, long offset, tar_entry_t *e) {
	unsigned char header[TAR_BLOCK];
	if (fseek(f, offset, SEEK_SET) != 0 || fread(header, 1, TAR_BLOCK, f) != TAR_BLOCK) {
		return false;
	}
	for (int i = 0; i < TAR_BLOCK; i++) {
		if (header[i]) {
			goto real;
		}
	}
	return false; // the end: a zero block
real:
	if (memcmp(header + 257, "ustar", 5) != 0) {
		return false;
	}
	snprintf(e->name, sizeof(e->name), "%.100s", (const char *)header);
	e->size = (long)tar_octal((const char *)header + 124, 12);
	e->data = offset + TAR_BLOCK;
	e->next = e->data + ((e->size + TAR_BLOCK - 1) / TAR_BLOCK) * TAR_BLOCK;
	return true;
}

// Hashes a member without copying it, so a 27 MB asset tree costs no memory.
static bool member_sha256(FILE *f, const tar_entry_t *e, char out[SHA256_HEX_LEN]) {
	if (e->size < 0 || fseek(f, e->data, SEEK_SET) != 0) {
		return false;
	}
	sha256_ctx sha;
	sha256_init(&sha);
	static char buf[32768];
	long left = e->size;
	while (left > 0) {
		size_t want = (size_t)(left > (long)sizeof(buf) ? (long)sizeof(buf) : left);
		if (fread(buf, 1, want, f) != want) {
			return false;
		}
		sha256_update(&sha, buf, want);
		left -= (long)want;
	}
	sha256_final_hex(&sha, out);
	return true;
}

// ---------------------------------------------------------------------------
// the manifest
// ---------------------------------------------------------------------------

static bool known_index(const bundle_t *b, const char *path) {
	for (int i = 0; i < b->known_count; i++) {
		if (strcmp(b->known[i], path) == 0) {
			return true;
		}
	}
	return false;
}

static bool file_listed(const bundle_t *b, const char *path) {
	for (int i = 0; i < b->file_count; i++) {
		if (strcmp(b->files[i].path, path) == 0) {
			return true;
		}
	}
	return false;
}

static void bundle_free(bundle_t *b) {
	for (int i = 0; i < b->known_count; i++) {
		free(b->known[i]);
	}
	free(b->known);
	free(b->files);
	memset(b, 0, sizeof(*b));
}

static bool manifest_parse(char *text, bundle_t *b, char *why, size_t why_n) {
	json_doc_t doc;
	if (!json_parse(text, &doc)) {
		snprintf(why, why_n, "the manifest is not valid JSON");
		return false;
	}
	bool ok = false;
	do {
		int root = json_root(&doc);
		char kind[24] = "", board[32] = "";
		long format = json_obj_long(&doc, root, "format", 0);
		if (!json_obj_str(&doc, root, "kind", kind, sizeof(kind)) || strcmp(kind, "components") != 0) {
			snprintf(why, why_n, "not a components bundle (kind '%s')", kind);
			break;
		}
		if (format != 2) {
			snprintf(why, why_n, "bundle format %ld, this player reads 2", format);
			break;
		}
		if (!json_obj_str(&doc, root, "board", board, sizeof(board)) || strcmp(board, player_board_id()) != 0) {
			snprintf(why, why_n, "bundle for '%s', this device is '%s'", board, player_board_id());
			break;
		}
		json_obj_str(&doc, root, "version", b->version, sizeof(b->version));
		json_obj_str(&doc, root, "assets_version", b->assets_version, sizeof(b->assets_version));

		int files = json_get(&doc, root, "files");
		int known = json_get(&doc, root, "known");
		if (files < 0 || known < 0) {
			snprintf(why, why_n, "the manifest lists no files or no known paths");
			break;
		}
		int file_count = json_len(&doc, files);
		int known_count = json_len(&doc, known);
		if (file_count <= 0 || file_count > MAX_FILES) {
			snprintf(why, why_n, "the manifest lists %d files", file_count);
			break;
		}
		b->files = calloc((size_t)file_count, sizeof(*b->files));
		b->known = calloc((size_t)known_count, sizeof(*b->known));
		if (!b->files || !b->known) {
			snprintf(why, why_n, "out of memory for the manifest");
			break;
		}
		ok = true;
		for (int i = 0; i < file_count && ok; i++) {
			int entry = json_at(&doc, files, i);
			bundle_file_t *f = &b->files[i];
			if (!json_obj_str(&doc, entry, "path", f->path, sizeof(f->path)) || !bundle_path_allowed(f->path)) {
				snprintf(why, why_n, "file %d names a path this player will not write", i);
				ok = false;
				break;
			}
			f->size = json_obj_long(&doc, entry, "size", -1);
			f->mode = json_obj_long(&doc, entry, "mode", 0644);
			json_obj_str(&doc, entry, "sha256", f->sha, sizeof(f->sha));
			if (f->size < 0 || f->sha[0] == 0) {
				snprintf(why, why_n, "%s has no size or no digest", f->path);
				ok = false;
			}
		}
		if (!ok) {
			break;
		}
		b->file_count = file_count;
		for (int i = 0; i < known_count && ok; i++) {
			int entry = json_at(&doc, known, i);
			char path[PATH_LEN];
			if (!json_str(&doc, entry, path, sizeof(path)) || !bundle_path_allowed(path)) {
				snprintf(why, why_n, "known path %d is one this player will not delete", i);
				ok = false;
				break;
			}
			b->known[i] = strdup(path);
			if (!b->known[i]) {
				snprintf(why, why_n, "out of memory for the known list");
				ok = false;
			}
		}
		b->known_count = known_count;

		// files must be a subset of known, or the bundle was built without the
		// list and something in it would be deleted the moment it was written.
		for (int i = 0; i < b->file_count && ok; i++) {
			if (!known_index(b, b->files[i].path)) {
				snprintf(why, why_n, "%s is in files but not in known", b->files[i].path);
				ok = false;
			}
		}
	} while (0);
	json_free(&doc);
	return ok;
}

// ---------------------------------------------------------------------------
// staging, backup and the plan
// ---------------------------------------------------------------------------

// One line per action, so the rollback does not have to reason about what
// happened. The mode travels in the line because the card is vfat: every copy on
// it comes back as 0644 (fmask), so a rollback that asked the backup file would
// turn an executable into a readable one.
//
//   restore 0755 usr/bin/bluealsa   the backup holds a copy; put it back like this
//   remove usr/bin/foo              it was not there before, so it must not stay
static bool plan_append(const char *action, long mode, const char *path) {
	char file[512];
	sonix_path(file, sizeof(file), "backup/.plan");
	if (!file[0]) {
		return false;
	}
	FILE *f = fopen(file, "ab");
	if (!f) {
		return false;
	}
	bool ok = mode > 0 ? fprintf(f, "%s %04lo %s\n", action, mode, path) > 0
					   : fprintf(f, "%s %s\n", action, path) > 0;
	ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
	fclose(f);
	return ok;
}

static bool stage_member(FILE *f, const tar_entry_t *e, const char *dest, const char *want_sha) {
	if (!mkdir_parent(dest)) {
		return false;
	}
	FILE *out = fopen(dest, "wb");
	if (!out) {
		return false;
	}
	if (fseek(f, e->data, SEEK_SET) != 0) {
		fclose(out);
		return false;
	}
	sha256_ctx sha;
	sha256_init(&sha);
	static char buf[32768];
	long left = e->size;
	bool ok = true;
	while (left > 0) {
		size_t want = (size_t)(left > (long)sizeof(buf) ? (long)sizeof(buf) : left);
		if (fread(buf, 1, want, f) != want || fwrite(buf, 1, want, out) != want) {
			ok = false;
			break;
		}
		sha256_update(&sha, buf, want);
		left -= (long)want;
	}
	if (ok && (fflush(out) != 0 || fsync(fileno(out)) != 0)) {
		ok = false;
	}
	fclose(out);
	char hex[SHA256_HEX_LEN];
	sha256_final_hex(&sha, hex);
	if (!ok || strcasecmp(hex, want_sha) != 0) {
		unlink(dest);
		return false;
	}
	return true;
}

// The archive's own digest, stored by the player when it staged the package:
// without it a card that went bad between staging and apply would install
// whatever is there now.
static bool archive_digest_ok(const char *tar_path) {
	char sidecar[512];
	sonix_path(sidecar, sizeof(sidecar), "bundle.sha256");
	if (!sidecar[0]) {
		return false;
	}
	char *want = NULL;
	long len = 0;
	if (!read_file(sidecar, &want, &len)) {
		return false;
	}
	for (long i = 0; i < len; i++) {
		if (want[i] == ' ' || want[i] == '\t' || want[i] == '\n' || want[i] == '\r') {
			want[i] = 0;
			break;
		}
	}
	FILE *f = fopen(tar_path, "rb");
	if (!f) {
		free(want);
		return false;
	}
	sha256_ctx sha;
	sha256_init(&sha);
	static char buf[32768];
	size_t got;
	while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
		sha256_update(&sha, buf, got);
	}
	fclose(f);
	char hex[SHA256_HEX_LEN];
	sha256_final_hex(&sha, hex);
	bool ok = strcasecmp(hex, want) == 0;
	free(want);
	return ok;
}

// "{\n  \"assets_version\": \"…\"" -> the value replaced, everything else kept:
// the image's own port_version must survive a component update.
static bool identity_write(const char *assets_version) {
	const char *info = "/usr/resource/sonix/components/system-info.json";
	char *text = NULL;
	long len = 0;
	if (!assets_version[0] || !read_file(info, &text, &len)) {
		return true; // nothing to say, or no file: not worth a failed update
	}
	char out[2048];
	const char *key = "\"assets_version\"";
	const char *at = strstr(text, key);
	if (!at) {
		// An image built before the field existed. Add it rather than skip: the
		// whole point of recording it is that an old image stops being old.
		char *brace = strrchr(text, '}');
		long head = brace ? (long)(brace - text) : len;
		// The line before the closing brace may or may not carry its comma.
		while (head > 0 && (text[head - 1] == '\n' || text[head - 1] == '\r' || text[head - 1] == ' ' ||
							text[head - 1] == '\t')) {
			head--;
		}
		bool need_comma = head > 0 && text[head - 1] != ',' && text[head - 1] != '{';
		if (snprintf(out, sizeof(out), "%.*s%s\n    \"assets_version\": \"%s\"\n}\n", (int)head, text,
					 need_comma ? "," : "", assets_version) >= (int)sizeof(out)) {
			free(text);
			return false;
		}
		bool added = write_text(info, out);
		free(text);
		return added;
	}
	const char *p = strchr(at + strlen(key), ':');
	if (!p) {
		free(text);
		return false;
	}
	p++;
	while (*p == ' ' || *p == '\t') {
		p++;
	}
	if (*p != '"') {
		free(text);
		return false;
	}
	p++;
	const char *end = strchr(p, '"');
	if (!end) {
		free(text);
		return false;
	}
	size_t head = (size_t)(p - text);
	if ((size_t)snprintf(out, sizeof(out), "%.*s%s%s", (int)head, text, assets_version, end) >= sizeof(out)) {
		free(text);
		return false;
	}
	bool ok = write_text(info, out);
	free(text);
	return ok;
}

// ---------------------------------------------------------------------------
// the transaction
// ---------------------------------------------------------------------------

static bool backup_target(const char *path) {
	char src[512], dst[512];
	snprintf(src, sizeof(src), "/%s", path);
	sonix_path(dst, sizeof(dst), "");
	if (!dst[0]) {
		return false;
	}
	char backup[512];
	snprintf(backup, sizeof(backup), "%sbackup/%s", dst, path);
	if (!file_exists(src)) {
		return plan_append("remove", 0, path);
	}
	// The mode is the file's own, not 0644: a rollback that turns an executable
	// into a readable file is a device whose Bluetooth helper no longer runs, and
	// the bundle is exactly where such files travel.
	struct stat st;
	long mode = stat(src, &st) == 0 ? (long)(st.st_mode & 0777) : 0644;
	if (!copy_file(src, backup, mode)) {
		return false;
	}
	return plan_append("restore", mode, path);
}

static void rollback_from_plan(void) {
	char plan[512];
	sonix_path(plan, sizeof(plan), "backup/.plan");
	FILE *f = fopen(plan, "rb");
	if (!f) {
		return;
	}
	char dir[512];
	sonix_path(dir, sizeof(dir), "");
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		char action[16], path[PATH_LEN];
		long mode = 0;
		if (sscanf(line, "%15s %lo %191s", action, &mode, path) != 3) {
			// the "remove" form carries no mode
			if (sscanf(line, "%15s %191s", action, path) != 2) {
				continue;
			}
			mode = 0;
		}
		char target[512], backup[512];
		snprintf(target, sizeof(target), "/%s", path);
		snprintf(backup, sizeof(backup), "%sbackup/%s", dir, path);
		if (strcmp(action, "restore") == 0) {
			if (copy_file(backup, target, mode > 0 ? mode : 0644)) {
				(void)chown(target, 1004, 1004);
			}
		} else {
			unlink(target);
		}
	}
	fclose(f);
	sync();
}

bundle_state_t bundle_apply_staged(char *why, size_t why_n) {
	char tar_path[512], pending[512], sha[512], where[512];
	sonix_path(pending, sizeof(pending), "pending");
	sonix_path(sha, sizeof(sha), "bundle.sha256");
	sonix_path(where, sizeof(where), "bundle.path");
	// The archive is wherever the staging left it: the network path downloads to
	// sonix/update.tar, a package installed from the card stays where the user
	// put it and names itself in bundle.path.
	sonix_path(tar_path, sizeof(tar_path), "update.tar");
	if (where[0] && file_exists(where)) {
		char *named = NULL;
		long named_len = 0;
		if (read_file(where, &named, &named_len) && named_len > 0) {
			while (named_len > 0 && (named[named_len - 1] == '\n' || named[named_len - 1] == ' ')) {
				named[--named_len] = 0;
			}
			if (named[0]) {
				snprintf(tar_path, sizeof(tar_path), "%s", named);
			}
		}
		free(named);
	}
	// `bundle.sha256` is written by a player that staged a bundle itself. A package
	// with the bundle folded in was staged by an older player, which knows nothing
	// of that file -- there the per-file digests in the manifest are the check, and
	// this sidecar is simply absent.
	if (!tar_path[0] || !file_exists(pending) || !file_exists(tar_path)) {
		snprintf(why, why_n, "nothing staged");
		if (!tar_path[0]) {
			say("bundle: no card: sonix/ is under none of the mount names");
		}
		return BUNDLE_NOTHING;
	}
	if (file_exists("/data/components.trial")) {
		say("bundle: already applied, waiting for the trial to commit");
		// Already applied by an earlier start that has not committed yet. Applying
		// again would rewrite the trial counter and a set that breaks the player
		// would then never reach the limit -- it would loop forever instead.
		snprintf(why, why_n, "already applied, waiting for the trial");
		return BUNDLE_NOTHING;
	}
	// A bundle has no archive-level digest of its own: the package's digest is the
	// index's business, and here the digests in the manifest are what holds -- every
	// file is checked as it is written. `bundle.sha256` is honoured when a player
	// wrote one (a staged bundle), and absent for a package folded by an older
	// player.
	if (file_exists(sha) && !archive_digest_ok(tar_path)) {
		snprintf(why, why_n, "the archive does not match its digest");
		say("bundle: refused: the archive does not match bundle.sha256");
		return BUNDLE_FAILED;
	}

	FILE *f = fopen(tar_path, "rb");
	if (!f) {
		snprintf(why, why_n, "cannot open the archive");
		return BUNDLE_FAILED;
	}
	tar_entry_t e;
	bundle_t b;
	memset(&b, 0, sizeof(b));
	bool ok = false;
	bool failed = false;
	char *manifest = NULL;
	if (!tar_next(f, 0, &e) || strcmp(e.name, "manifest.json") != 0 || e.size <= 0 ||
		e.size > MANIFEST_MAX) {
		snprintf(why, why_n, "no manifest.json first in the archive");
		failed = true;
		goto done;
	}
	manifest = malloc((size_t)e.size + 1);
	if (!manifest) {
		snprintf(why, why_n, "out of memory for the manifest");
		failed = true;
		goto done;
	}
	if (fseek(f, e.data, SEEK_SET) != 0 || fread(manifest, 1, (size_t)e.size, f) != (size_t)e.size) {
		snprintf(why, why_n, "cannot read the manifest");
		failed = true;
		goto done;
	}
	manifest[e.size] = 0;

	// Two layouts, one archive read:
	//
	//   manifest.json (components) -> sonix_player -> files     a bundle
	//   manifest.json (player)     -> sonix_player -> bundle.json -> files
	//                                                          a bundle inside a
	//                                                          player package
	//
	// The second is how an old player -- one that cannot read a bundle and does not
	// know it is there -- still delivers one: it installs the binary and ignores
	// the rest, and the player it starts applies the rest on its first boot.
	// One layout, because a release publishes one file: the package's own
	// manifest, the binary the launcher swaps, then the bundle.
	//   manifest.json (kind player) -> sonix_player -> bundle.json -> files
	// A package without bundle.json is an ordinary player-only one, and there is
	// nothing here to apply.
	{
		tar_entry_t player_entry, bundle_entry;
		if (!tar_next(f, e.next, &player_entry) || strcmp(player_entry.name, "sonix_player") != 0) {
			snprintf(why, why_n, "the archive has no sonix_player after the manifest");
			failed = true;
			goto done;
		}
		if (!tar_next(f, player_entry.next, &bundle_entry) || strcmp(bundle_entry.name, "bundle.json") != 0) {
			say("bundle: the package carries no component bundle");
			snprintf(why, why_n, "no bundle in the package");
			fclose(f);
			free(manifest);
			return BUNDLE_NOTHING;
		}
		if (bundle_entry.size <= 0 || bundle_entry.size > MANIFEST_MAX) {
			snprintf(why, why_n, "bundle.json is %ld bytes", bundle_entry.size);
			failed = true;
			goto done;
		}
		char *embedded = malloc((size_t)bundle_entry.size + 1);
		if (!embedded) {
			snprintf(why, why_n, "out of memory for bundle.json");
			failed = true;
			goto done;
		}
		if (fseek(f, bundle_entry.data, SEEK_SET) != 0 ||
			fread(embedded, 1, (size_t)bundle_entry.size, f) != (size_t)bundle_entry.size) {
			free(embedded);
			snprintf(why, why_n, "cannot read bundle.json");
			failed = true;
			goto done;
		}
		embedded[bundle_entry.size] = 0;
		free(manifest);
		manifest = embedded;
		e = bundle_entry; // the files follow this member
	}

	if (!manifest_parse(manifest, &b, why, why_n)) {
		failed = true;
		goto done;
	}
	ok = true; // the manifest is good; the loop below turns this back off on a mismatch

	// Every file has to be in the archive, with the promised size and digest,
	// before anything on the rootfs is touched. The staging directory is on the
	// card for the same reason the archive is: the rootfs has 5 MB free.
	char stage[512];
	sonix_path(stage, sizeof(stage), "stage");
	remove_tree(stage);
	if (!mkdir_p(stage)) {
		snprintf(why, why_n, "cannot create the staging directory");
		failed = true;
		goto done;
	}
	long offset = e.next; // the first file, right after bundle.json
	for (int i = 0; i < b.file_count && ok; i++) {
		// The binary was extracted by the player during staging and is swapped by
		// the launcher, so the archive's copy is only checked, never written.
		if (!tar_next(f, offset, &e)) {
			snprintf(why, why_n, "the archive ends before %s", b.files[i].path);
			ok = false;
			break;
		}
		const char *want = b.files[i].path;
		char expected[PATH_LEN + 8];
		snprintf(expected, sizeof(expected), BUNDLE_PREFIX "%s", want);
		if (strcmp(e.name, expected) != 0) {
			snprintf(why, why_n, "the archive has %s where the manifest says %s", e.name, expected);
			ok = false;
			break;
		}
		if (e.size != b.files[i].size) {
			snprintf(why, why_n, "%s is %ld bytes, the manifest says %ld", want, e.size, b.files[i].size);
			ok = false;
			break;
		}
		char dest[512];
		snprintf(dest, sizeof(dest), "%s/%s", stage, want);
		if (!stage_member(f, &e, dest, b.files[i].sha)) {
			snprintf(why, why_n, "%s does not match its digest", want);
			ok = false;
			break;
		}
		offset = e.next;
	}
	if (!ok) {
		failed = true;
		goto done;
	}

	// Backup first, then replace one file at a time: the peak cost on the rootfs
	// is one file, not the whole set.
	char backup[512];
	sonix_path(backup, sizeof(backup), "backup");
	remove_tree(backup);
	if (!mkdir_p(backup)) {
		snprintf(why, why_n, "cannot create the backup directory");
		failed = true;
		goto done;
	}
	if (!backup_target("usr/resource/sonix/components/system-info.json")) {
		snprintf(why, why_n, "cannot back up system-info.json");
		failed = true;
		goto done;
	}
	for (int i = 0; i < b.file_count; i++) {
		char src[512], dest[512];
		snprintf(src, sizeof(src), "%s/%s", stage, b.files[i].path);
		snprintf(dest, sizeof(dest), "/%s", b.files[i].path);
		if (!backup_target(b.files[i].path) || !copy_file(src, dest, b.files[i].mode)) {
			snprintf(why, why_n, "cannot write %s", b.files[i].path);
			rollback_from_plan();
			failed = true;
		goto done;
		}
		// The image is 1004:1004 throughout (install_tree.sh's final chown), and
		// a file re-created by an update would otherwise be root's and stand out.
		// A card that does not do ownership (FAT) fails this and it does not
		// matter there.
		(void)chown(dest, 1004, 1004);
	}

	// The leftovers: everything we once shipped that this bundle does not name.
	for (int i = 0; i < b.known_count; i++) {
		if (file_listed(&b, b.known[i])) {
			continue;
		}
		char target[512];
		snprintf(target, sizeof(target), "/%s", b.known[i]);
		if (!file_exists(target)) {
			continue;
		}
		if (!backup_target(b.known[i]) || unlink(target) != 0) {
			snprintf(why, why_n, "cannot remove the leftover %s", b.known[i]);
			rollback_from_plan();
			failed = true;
		goto done;
		}
	}

	if (!identity_write(b.assets_version)) {
		snprintf(why, why_n, "cannot write system-info.json");
		rollback_from_plan();
		failed = true;
		goto done;
	}

	// The trial: a set that lets the interface come up has committed; one that
	// does not, twice, is undone by bundle_trial_expired() before the fonts and
	// the language files are read.
	if (!write_text("/data/components.trial", "1\n")) {
		snprintf(why, why_n, "cannot write the trial marker");
		rollback_from_plan();
		failed = true;
		goto done;
	}
	sync();
	ok = true;

done:
	if (f) {
		fclose(f);
	}
	if (ok && !failed) {
		say("bundle: applied %d files, version %s, assets %s", b.file_count, b.version, b.assets_version);
	} else {
		ok = false;
		say("bundle: failed: %s", why);
	}
	free(manifest);
	bundle_free(&b);
	return ok ? BUNDLE_APPLIED : BUNDLE_FAILED;
}

// ---------------------------------------------------------------------------
// the trial and the commit
// ---------------------------------------------------------------------------

// What a trial rollback and a commit both drop: the set is spent either way.
static void drop_staging(void) {
	char dir[512];
	sonix_path(dir, sizeof(dir), "");
	if (!dir[0]) {
		return;
	}
	char path[512];
	snprintf(path, sizeof(path), "%sstage", dir);
	remove_tree(path);
	snprintf(path, sizeof(path), "%sbackup", dir);
	remove_tree(path);
	snprintf(path, sizeof(path), "%supdate.tar", dir);
	unlink(path);
	snprintf(path, sizeof(path), "%sbundle.sha256", dir);
	unlink(path);
	snprintf(path, sizeof(path), "%sbundle.path", dir);
	unlink(path);
}

bool bundle_abort_trial(void) {
	if (!file_exists("/data/components.trial")) {
		return false;
	}
	say("bundle: the set cannot come up, rolling it back now");
	rollback_from_plan();
	unlink("/data/components.trial");
	drop_staging();
	char pending[512];
	sonix_path(pending, sizeof(pending), "pending");
	if (pending[0]) {
		unlink(pending);
	}
	sync();
	return true;
}

void bundle_commit(void) {
	unlink("/data/components.trial");
	drop_staging();
	sync();
}

bool bundle_trial_expired(void) {
	char *text = NULL;
	long len = 0;
	if (!read_file("/data/components.trial", &text, &len)) {
		return false;
	}
	long count = strtol(text, NULL, 10);
	free(text);

	if (count < TRIAL_LIMIT) {
		// The first start after applying the set is not a failure yet: this is the
		// second chance, and the interface coming up now writes the commit.
		char next[16];
		snprintf(next, sizeof(next), "%ld\n", count + 1);
		write_text("/data/components.trial", next);
		return false;
	}

	// Twice without an interface: the set is the reason, not the binary. Undo it
	// from the card and drop everything that names it, or the next boot applies it
	// again and the device never starts.
	say("bundle: the set never came up twice, rolling it back");
	rollback_from_plan();
	unlink("/data/components.trial");
	drop_staging();
	char pending[512];
	sonix_path(pending, sizeof(pending), "pending");
	if (pending[0]) {
		unlink(pending);
	}
	sync();
	return true;
}
