/*
 * test_predictors.c
 *
 * Smallest possible regression check for predictors.h: feeds each
 * predictor a synthetic outcome stream directly (no trace files) and
 * asserts the qualitative result the two benchmarks in this project
 * depend on:
 *
 *   - a per-PC repeating pattern (no cross-branch correlation) ->
 *     local must mispredict less than global.
 *   - a globally-correlated pattern (follower depends on preceding
 *     branches' outcomes, not its own history) -> global must
 *     mispredict less than local.
 *
 * If either predictor regresses (e.g. the cold-start init or the GHR/
 * PHT split gets undone), one of these flips and the assert fires.
 *
 * Usage: test_predictors   (no args; exits 0 on success)
 */

#include <assert.h>
#include <stdio.h>
#include "predictors.h"

/* ---- per-PC repeating pattern, zero cross-branch correlation ---- */
static void test_local_favored(void) {
    local_predictor_t loc;   local_init(&loc);
    global_predictor_t glob; global_init(&glob);

    long local_mp = 0, global_mp = 0;
    const int num_pcs = 16;
    const int period = 5; /* taken except every 5th visit, like a loop exit */

    for (int visit = 0; visit < 400; visit++) {
        for (int pc = 0; pc < num_pcs; pc++) {
            int actual = (visit % period) != (period - 1);
            if (local_predict(&loc, pc) != actual) local_mp++;
            if (global_predict(&glob, pc) != actual) global_mp++;
            local_update(&loc, pc, actual);
            global_update(&glob, pc, actual);
        }
    }

    printf("local_favored: local_mp=%ld global_mp=%ld\n", local_mp, global_mp);
    assert(local_mp < global_mp);
}

/* ---- globally-correlated pattern: follower = AND of last 2 leaders ---- */
static void test_global_favored(void) {
    local_predictor_t loc;   local_init(&loc);
    global_predictor_t glob; global_init(&glob);

    long local_mp = 0, global_mp = 0;
    unsigned int true_ghr = 0;
    unsigned int rng = 12345;

    for (int iter = 0; iter < 2000; iter++) {
        int leader_pcs[2] = {100, 101};
        for (int k = 0; k < 2; k++) {
            rng = rng * 1664525u + 1013904223u;
            int actual = (rng >> 16) & 1; /* ~50/50, independent each time */
            int pc = leader_pcs[k];
            if (local_predict(&loc, pc) != actual) local_mp++;
            if (global_predict(&glob, pc) != actual) global_mp++;
            local_update(&loc, pc, actual);
            global_update(&glob, pc, actual);
            true_ghr = (true_ghr << 1) | (unsigned int)actual;
        }
        /* follower: taken iff both preceding leaders were taken */
        int pc = 200;
        int actual = (true_ghr & 0x3u) == 0x3u;
        if (local_predict(&loc, pc) != actual) local_mp++;
        if (global_predict(&glob, pc) != actual) global_mp++;
        local_update(&loc, pc, actual);
        global_update(&glob, pc, actual);
        true_ghr = (true_ghr << 1) | (unsigned int)actual;
    }

    printf("global_favored: local_mp=%ld global_mp=%ld\n", local_mp, global_mp);
    assert(global_mp < local_mp);
}

int main(void) {
    test_local_favored();
    test_global_favored();
    printf("test_predictors: all checks passed\n");
    return 0;
}
