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
 * visit except the Nth, where N ("period") is derived from src1. This
 * is realistic (most real loop-back branches behave exactly this way)
 * and, critically, is NOT predictable from a static field alone -- it
 * depends on how many times this specific branch has already executed
 * dynamically, which is exactly the kind of pattern local/global/
 * tournament predictors are built to learn. visit_count is 0-indexed
 * (0 on the branch's first-ever dynamic execution).
 */
static inline int resolve_branch_taken_periodic(int src1, long visit_count) {
    int period = 3 + (src1 % 8); /* periods 3..10 */
    return (visit_count % period) != (period - 1);
}

#endif /* BRANCH_RESOLVE_H */
