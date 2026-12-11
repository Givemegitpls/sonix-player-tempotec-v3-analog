#ifndef UPDATEINDEX_H
#define UPDATEINDEX_H

#include <stdbool.h>
#include <stddef.h>

#include "playerupdate.h"

// What the index says about this device, out of the JSON the player fetched.
//
// Separated from the fetching so it can be exercised without a network: the
// document is a string here, and `tools/updateindex_test.c` runs it over the
// shapes a release has had and will have -- an entry with a component bundle, one
// without, a bundle named without a digest, another board, a document that is not
// JSON at all.
//
// `index_url` is where the document came from: a package with no explicit `url`
// is looked for beside it, which is how a release's assets are addressed.
bool updateindex_parse(const char *body, const char *index_url, playerupdate_remote_t *out, char *why, size_t why_n);

#endif /* UPDATEINDEX_H */
