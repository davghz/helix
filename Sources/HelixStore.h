#ifndef HELIX_STORE_H
#define HELIX_STORE_H
#include "HelixDNA.h"

// A directory descriptor is also the interprocess flock. Hold it only for I/O.
int hxBootUUID(uuid_t id);
// Read without creating files, migrating old state, or replaying retirements.
// Returns 1 for existing state, 0 for absent, -1 on error.
int hxStoreReadSnapshot(const char *directory, HXGenome *g);
int hxStoreOpen(const char *directory, HXGenome *g);
int hxStoreSave(int dir, const HXGenome *g);
int hxAtomicWrite(int dir, const char *name, const void *data, size_t size);
int hxReadBlob(int dir, const char *name, void *data, size_t capacity, size_t *length);
enum { HX_SETTLED = 1, HX_CRASH, HX_UNKNOWN };
extern const char *const hxDispositions[];
int hxStoreRetire(int dir, HXGenome *g, const uuid_t id, unsigned outcome);
void hxFlightName(char *dst, const uuid_t id);
#endif
