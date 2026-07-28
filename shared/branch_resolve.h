/*
 * branch_resolve.h
 *
 * Ground-truth branch/call/return resolution, shared by every simulator
 * in this project (in-order baseline, branch predictor harness, and
 * later Tomasulo/ROB). Keeping this in one place guarantees that
 * "what actually happened" is identical no matter which simulator is
 * asking -- predictors are graded against the same reality the in-order
 * baseline executes.
 *
 * Conditional branches (BRANCH): outcome is deterministic, derived from
 * src1's register number so results are reproducible across runs.
 * Roughly 50/50 taken/not-taken by construction.
 *
 * CALL: always "taken" (unconditional jump-and-link to branch_target).
 * RETURN: always "taken" (unconditional jump to the return address).
 * Neither CALL nor RETURN go through resolve_branch() -- they're
 * handled by the caller directly, since they're never mispredicted in
 * the "taken/not-taken" sense, only in the "which target" sense (that's
 * what the RAS is for).
 */

#ifndef BRANCH_RESOLVE_H
#define BRANCH_RESOLVE_H

#include "latencies.h"

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target;
} resolvable_instr_t;

static inline int resolve_branch_taken(int src1) {
    return (src1 * 2654435761u) % 100 < 50;
}

/*
 * resolve_branch_taken_periodic()
 *
 * A SEPARATE ground-truth model, used only by src/branch_predict/'s
 * loop-benchmark traces (gen_trace_loops.c / sim_branch_predict.c) --
 * NOT used by sim_inorder.c or the plain dependency-density traces, so
 * this does not change any previously-validated in-order baseline
 * results.
 *
 * Models a classic loop-exit branch: taken (keep looping) on every
 * visit except the Nth, where N ("period") is the loop's trip count.
 * This is realistic (most real loop-back branches behave exactly this
 * way) and, critically, is NOT predictable from a static field alone --
 * it depends on how many times this specific branch has already
 * executed dynamically, which is exactly the kind of pattern local/
 * global/tournament predictors are built to learn. visit_count is
 * 0-indexed (0 on the branch's first-ever dynamic execution).
 *
 * The trip count comes from src2 when the trace encodes one explicitly
 * (src2 > 0), else from src1 as before (periods 3..10). The explicit
 * form exists so gen_trace_loops.c can emit a long-trip OUTER loop that
 * re-runs the whole loop set -- without it every branch in the trace
 * executes at most 10 times in the entire program and no predictor ever
 * gets enough visits to train.
 */
static inline int resolve_branch_taken_periodic(int src1, int src2, long visit_count) {
    int period = (src2 > 0) ? src2 : 3 + (src1 % 8); /* default periods 3..10 */
    return (visit_count % period) != (period - 1);
}

/*
 * resolve_branch_taken_correlated()
 *
 * Ground truth for src/branch_predict/'s CORRELATED benchmark
 * (gen_trace_correlated.c). Models the classic McFarling motivation for
 * a GLOBAL history predictor:
 *
 *     if (a) ...;        <- leader branch
 *     if (b) ...;        <- leader branch
 *     if (a && b) ...;   <- follower: outcome is fully determined by
 *                           the two PRECEDING branch outcomes
 *
 * A follower's own local history is near-random, so a per-branch local
 * predictor cannot learn it; the last N global outcomes determine it
 * exactly, so gshare can. This is the only benchmark in the project
 * where a global predictor can beat a local one -- the loop benchmark
 * has zero cross-branch correlation by construction.
 *
 *   src2 <  0  -> leader:   ~50/50, deterministic in (src1, visit_count)
 *   src2 >  0  -> follower: AND of the low src2 bits of true_ghr
 *
 * true_ghr is the shadow register of ACTUAL outcomes maintained by the
 * simulator (never a predictor's GHR), most-recent outcome in bit 0.
 */
static inline int resolve_branch_taken_correlated(int src1, int src2,
                                                  unsigned int true_ghr,
                                                  long visit_count) {
    if (src2 <= 0) {
        /* Leader: mix pc-derived src1 with the visit count so the
         * sequence is deterministic but not a constant. */
        unsigned int h = ((unsigned int)src1 * 2654435761u) ^ ((unsigned int)visit_count * 40503u);
        return (h >> 13) & 1;
    }
    /* Follower: taken iff every one of the last src2 real outcomes was taken. */
    unsigned int mask = (src2 >= 32) ? 0xFFFFFFFFu : ((1u << src2) - 1u);
    return (true_ghr & mask) == mask;
}

#endif /* BRANCH_RESOLVE_H */
