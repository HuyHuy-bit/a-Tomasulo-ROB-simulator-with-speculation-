/*
 * gen_trace_correlated.c
 *
 * Generates a trace where branch outcomes are genuinely CORRELATED
 * across branches -- the actual motivation for a global (gshare)
 * predictor, per McFarling 1993. gen_trace_loops.c's benchmark cannot
 * show this: each of its branches' outcomes depends only on its own
 * visit count, so a per-branch local predictor is structurally the
 * right tool there and global can never win.
 *
 * Each group emitted here is the classic pattern:
 *
 *     if (a) ...;        <- leader branch, ~50/50, independent
 *     if (b) ...;        <- leader branch, ~50/50, independent
 *     if (a && b) ...;   <- follower: outcome is a pure function of the
 *                           two PRECEDING branches' actual outcomes
 *
 * A follower's own local history is close to random (it depends on
 * OTHER branches, not repeats of itself), so LOCAL cannot learn it.
 * gshare's global history register, though, has exactly those leader
 * outcomes sitting in its low bits when the follower is reached, so
 * GSHARE can learn it perfectly. See resolve_branch_taken_correlated()
 * in shared/branch_resolve.h for the ground-truth model.
 *
 * Layout: num_groups groups, each `leaders_per_group` leader branches
 * (separated by body_len filler instructions) followed by one follower
 * branch testing the AND of all of them, wrapped in an outer repeat
 * branch so the pattern recurs enough times for predictors to train
 * (mirrors gen_trace_loops.c's outer_iters trick).
 *
 * Usage:
 *   gen_trace_correlated <num_groups> <leaders_per_group> <body_len> <output_file> [seed] [outer_iters]
 *
 *   num_groups        : how many independent if-chain groups to emit
 *   leaders_per_group  : leader branches per group (the "N" in a&&b&&...)
 *   body_len           : filler instructions between branches
 *   output_file        : path to write the trace to
 *   seed               : optional RNG seed (default 42)
 *   outer_iters        : optional outer repeat count (default 30)
 *
 * Output has a "CORRELATED" header line, parsed specially by
 * sim_branch_predict.c to select the correlated ground-truth model and
 * maintain the shadow true-outcome global history it needs.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"

#define NUM_REGS 32
#define MAX_INSTR 200000

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target;
} instr_t;

static instr_t out[MAX_INSTR];
static int out_len = 0;

static int rand_reg(void) { return rand() % NUM_REGS; }

static op_class_t pick_body_op_class(void) {
    int r = rand() % 100;
    if (r < 60) return OP_ALU;
    if (r < 78) return OP_LOAD;
    if (r < 90) return OP_STORE;
    if (r < 96) return OP_MUL;
    return OP_DIV;
}

static void emit(op_class_t cls, int dst, int src1, int src2, int target) {
    if (out_len >= MAX_INSTR) {
        fprintf(stderr, "trace too large (max %d)\n", MAX_INSTR);
        exit(1);
    }
    instr_t *ins = &out[out_len];
    ins->pc = out_len; ins->cls = cls;
    ins->dst = dst; ins->src1 = src1; ins->src2 = src2;
    ins->branch_target = target;
    out_len++;
}

static void emit_plain(void) {
    op_class_t cls = pick_body_op_class();
    int dst = -1, src1 = -1, src2 = -1;
    switch (cls) {
        case OP_ALU: case OP_MUL: case OP_DIV:
            dst = rand_reg(); src1 = rand_reg(); src2 = rand_reg();
            break;
        case OP_LOAD:
            dst = rand_reg(); src1 = rand_reg();
            break;
        case OP_STORE:
            src1 = rand_reg(); src2 = rand_reg();
            break;
        default:
            break;
    }
    emit(cls, dst, src1, src2, -1);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "Usage: %s <num_groups> <leaders_per_group> <body_len> <output_file> [seed] [outer_iters]\n", argv[0]);
        return 1;
    }

    int num_groups = atoi(argv[1]);
    int leaders_per_group = atoi(argv[2]);
    int body_len = atoi(argv[3]);
    const char *outfile = argv[4];
    unsigned int seed = (argc >= 6) ? (unsigned int)atoi(argv[5]) : 42;
    int outer_iters = (argc >= 7) ? atoi(argv[6]) : 30;

    if (num_groups <= 0)        { fprintf(stderr, "num_groups must be positive\n"); return 1; }
    if (leaders_per_group <= 0) { fprintf(stderr, "leaders_per_group must be positive\n"); return 1; }
    if (body_len < 1)           { fprintf(stderr, "body_len must be >= 1\n"); return 1; }
    if (outer_iters < 1)        { fprintf(stderr, "outer_iters must be >= 1\n"); return 1; }

    srand(seed);

    int program_start = out_len; /* 0 -- the outer wrap branch's target */

    for (int g = 0; g < num_groups; g++) {
        /* leaders_per_group independent leader branches (branch_target
         * is irrelevant since ground truth never takes them -- see
         * resolve_branch_taken_correlated: src2 <= 0 is the leader
         * case, and the simulator doesn't redirect pc on these in
         * correlated mode, it just records the outcome into true_ghr).
         * src2 = -1 marks "leader". */
        for (int k = 0; k < leaders_per_group; k++) {
            for (int b = 0; b < body_len; b++) emit_plain();
            int src1 = rand_reg();
            emit(OP_BRANCH, -1, src1, -1, -1);
        }
        /* Follower: src2 = leaders_per_group selects the AND-of-last-N
         * form in resolve_branch_taken_correlated(). */
        for (int b = 0; b < body_len; b++) emit_plain();
        emit(OP_BRANCH, -1, 0, leaders_per_group, -1);
    }

    /* Outer wrap: re-run the whole group set outer_iters times so the
     * pattern recurs enough for predictors to train (same trick as
     * gen_trace_loops.c). src2 = outer_iters selects the periodic form;
     * this branch is a plain LOOP_PERIODIC-style branch, not part of the
     * correlated pattern itself. */
    if (outer_iters > 1) {
        emit(OP_BRANCH, -1, 0, outer_iters, program_start);
    }

    FILE *f = fopen(outfile, "w");
    if (!f) { perror("fopen"); return 1; }
    fprintf(f, "CORRELATED\n");
    for (int i = 0; i < out_len; i++) {
        instr_t *ins = &out[i];
        fprintf(f, "%d %s %d %d %d %d\n",
                ins->pc, op_class_name(ins->cls), ins->dst, ins->src1,
                ins->src2, ins->branch_target);
    }
    fclose(f);

    fprintf(stderr, "Generated %d instructions (%d groups x %d leaders, body_len=%d, outer_iters=%d) -> %s\n",
            out_len, num_groups, leaders_per_group, body_len, outer_iters, outfile);
    return 0;
}
