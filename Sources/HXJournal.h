#ifndef HX_JOURNAL_H
#define HX_JOURNAL_H

#include "HXLog.h"
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

// Launch directories retained per writer uid under v3/flights.
#ifndef HX_FLIGHTS_PER_UID
#define HX_FLIGHTS_PER_UID 64
#endif

typedef struct {
    const char *stem;
    const char *plistPath;
    const char *partnerPath;
    const char *reason;
    bool accepted;
    const struct stat *identity;
    const unsigned char *uuid;    // Optional 16-byte Mach-O UUID.
    const unsigned char *sha256;  // Optional 32-byte content digest.
} HXJournalCandidate;

typedef enum {
    HX_JOURNAL_PREPARED = 1, HX_JOURNAL_BEGIN, HX_JOURNAL_RETURNED,
    HX_JOURNAL_FAILED, HX_JOURNAL_PARTIAL
} HXJournalPhase;
typedef struct HXJournal HXJournal;

// NULL on error with errno set. Success acknowledges the manifest and PREPARED.
// All candidate pointers need only remain valid for the duration of this call.
HXJournal *hxJournalPrepare(const char *stateDir, const HXLogIdentity *identity,
                            const HXJournalCandidate *candidates, size_t count,
                            const unsigned char *policyEpoch, uint32_t generation);
// UINT32_MAX means no specific candidate for PARTIAL. Returns 0 on publication.
int hxJournalRecord(HXJournal *journal, HXJournalPhase phase, uint32_t candidateIndex,
                    const unsigned char *candidateUUID, int32_t result);
// A FAILED transition can carry up to 4096 raw dlerror bytes.
#define HX_JOURNAL_DETAIL_MAX 4096
int hxJournalFailed(HXJournal *journal, uint32_t candidateIndex,
                    const unsigned char *candidateUUID, int32_t result, const char *detail);
void hxJournalClose(HXJournal *journal);

#endif
