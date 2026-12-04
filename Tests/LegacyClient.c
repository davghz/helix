// A 0.3.0-size caller exercises the original exported names and its own buffer.
#include "HelixV1.h"
#include <stdlib.h>
#include <string.h>
int legacyLoad(V1Genome *) __asm__("_hxGenomeLoad");
int legacySave(const V1Genome *) __asm__("_hxGenomeSave");
V1Gene *legacyObserve(V1Genome *, const char *, const char *) __asm__("_hxGenomeObserve");
void legacyReport(V1Genome *, V1Gene *, bool, bool) __asm__("_hxGenomeReport");
void legacyEvolve(V1Genome *) __asm__("_hxGenomeEvolve");
bool legacyShouldInject(const V1Genome *, const char *) __asm__("_hxGenomeShouldInject");

int main(void) {
    struct { V1Genome old; uint64_t guard; } client = {.guard = UINT64_MAX};
    if (legacyLoad(&client.old) != 1 || client.guard != UINT64_MAX ||
        client.old.version != 1 || client.old.count != 2) return 1;
    V1Gene *p = legacyObserve(&client.old, "LegacyClient", "");
    if (!p) return 1;
    legacyReport(&client.old, p, true, false);
    legacyEvolve(&client.old);
    return client.guard != UINT64_MAX || p->successes != 1 ||
           !legacyShouldInject(&client.old, "LegacyClient") || legacySave(&client.old);
}
