#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <math.h>
#include "HelixStore.h"
#include "HelixV1.h"

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/var/jb/tmp/hx-sandbox";
    HXGenome *g = calloc(1, sizeof *g);
    V1Genome *old = calloc(1, sizeof *old);
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    size_t n = 0;
    if (hxReadBlob(dfd, "genome.bin", old, sizeof *old, &n)) { perror("read"); return 1; }
    printf("read n=%zu ver=%u count=%u\n", n, old->version, old->count);
    hxExpandV1(g, old);
    printf("after expand: ver=%u count=%u thr=%u\n", g->version, g->count, g->threshold);
    printf("epoch null=%d  mut=%f pen=%f rew=%f dorm=%f\n",
           uuid_is_null(g->epoch), g->mutationRate, g->crashPenalty, g->loadReward, g->dormancyThreshold);
    int bad = -1;
    for (unsigned i = 0; i < g->count; ++i) {
        const HXGene *p = &g->genes[i];
        int why = 0;
        if (!memchr(p->bundle, 0, sizeof p->bundle)) why = 1;
        else if (!p->bundle[0]) why = 2;
        else if (!memchr(p->bundleID, 0, sizeof p->bundleID)) why = 3;
        else if (!memchr(p->tweak, 0, sizeof p->tweak)) why = 4;
        else if (!isfinite(p->fitness)) why = 5;
        else if (p->enabled > 1) why = 6;
        if (why) { bad = i; printf("gene %u why=%d bundle='%.20s' enabled=%u fit=%f\n", i, why, p->bundle, p->enabled, p->fitness); break; }
    }
    printf("first bad gene=%d\n", bad);
    printf("save=%d\n", hxStoreSave(dfd, g));
    return 0;
}
