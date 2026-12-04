// HelixTest.c — prove the genome learns. Run on-device.
//
// Scenario: three processes. One always loads cleanly (SpringBoard), one
// always crashes (BadProcess), one is never attempted. Then an adversarial
// scenario: a process that loads fine at first and starts crashing later —
// evolution should notice and shut it down.
#include "HelixDNA.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (cond) printf("  ok   %s\n", msg); \
    else { printf("  FAIL %s\n", msg); failures++; } \
} while (0)

int main(void) {
    printf("== Helix genome test\n");

    HXGenome g;
    memset(&g, 0, sizeof g);
    g.version = 1;
    g.mutationRate = 0.08f;
    g.crashPenalty = 2.5f;
    g.loadReward = 1.0f;
    g.dormancyThreshold = -1.0f;

    HXGene *sb = hxGenomeObserve(&g, "SpringBoard", "com.apple.springboard");
    HXGene *bad = hxGenomeObserve(&g, "BadProcess", "com.example.bad");
    CHECK(sb && bad, "two genes registered");
    CHECK(g.count == 2, "genome count is 2");
    CHECK(hxGenomeShouldInject(&g, "NeverSeen"), "unseen process gets one free try");

    // SpringBoard: loads fine, repeatedly
    for (int i = 0; i < 5; i++) hxGenomeReport(&g, sb, true, false);
    CHECK(sb->fitness > 0.5f, "clean loads raise fitness above 0.5");
    CHECK(sb->enabled == 1, "clean process stays enabled");
    printf("       SpringBoard fitness=%.3f attempts=%u successes=%u\n",
           sb->fitness, sb->attempts, sb->successes);

    // BadProcess: crashes every time
    for (int i = 0; i < 5; i++) hxGenomeReport(&g, bad, false, true);
    CHECK(bad->fitness < g.dormancyThreshold, "crasher falls below dormancy threshold");
    CHECK(bad->enabled == 0, "crasher goes dormant");
    CHECK(hxGenomeShouldInject(&g, "BadProcess") == false, "dormant gene is skipped");
    printf("       BadProcess fitness=%.3f attempts=%u crashes=%u\n",
           bad->fitness, bad->attempts, bad->crashes);

    // evolution should also tighten strategy after a high crash rate
    float rate_before = g.mutationRate;
    float penalty_before = g.crashPenalty;
    hxGenomeEvolve(&g);
    printf("       after evolve: mutationRate %.3f -> %.3f, crashPenalty %.2f -> %.2f\n",
           rate_before, g.mutationRate, penalty_before, g.crashPenalty);
    CHECK(g.crashPenalty >= penalty_before, "crash penalty never loosens after crashes");
    CHECK(g.generation == 1, "generation incremented");

    // perseverance: a healthy gene must not be culled by mutation alone
    int evolutions = 0;
    for (int i = 0; i < 40; i++) { hxGenomeReport(&g, sb, true, false); hxGenomeEvolve(&g); }
    evolutions = 40;
    CHECK(sb->enabled == 1, "healthy process survives 40 generations");
    printf("       after %d gens: SpringBoard fitness=%.2f enabled=%u\n",
           evolutions, sb->fitness, sb->enabled);

    // a gene that degrades late must eventually be retired
    HXGene *drift = hxGenomeObserve(&g, "Drifty", "com.example.drifty");
    for (int i = 0; i < 3; i++) hxGenomeReport(&g, drift, true, false);
    float healthy = drift->fitness;
    for (int i = 0; i < 12; i++) { hxGenomeReport(&g, drift, false, true); hxGenomeEvolve(&g); }
    printf("       Drifty healthy=%.2f -> now %.2f enabled=%u\n",
           healthy, drift->fitness, drift->enabled);
    CHECK(drift->fitness < healthy, "late-onset crasher loses fitness");
    CHECK(drift->enabled == 0, "late-onset crasher is retired");

    // save/load roundtrip
    CHECK(hxGenomeSave(&g) == 0, "genome saved");
    HXGenome g2;
    CHECK(hxGenomeLoad(&g2) == 1, "genome loaded back");
    CHECK(g2.count == g.count, "gene count survives roundtrip");
    CHECK(g2.generation == g.generation, "generation survives roundtrip");

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
