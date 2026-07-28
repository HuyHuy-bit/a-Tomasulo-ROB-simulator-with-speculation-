/*
 * gen_trace_loops.c
 *
 * Generates a trace of several independent, back-to-back loop
 * constructs, each with a backward-branch loop-exit condition governed
 * by resolve_branch_taken_periodic() (shared/branch_resolve.h): taken
 * (keep looping) every iteration except the Nth, where each loop has
 * its own period derived from its branch's src1 value. This is what
 * lets local/global/tournament predictors actually be told apart --
 * the plain dependency-density traces don't vary branch behavior at
 * all (dep_percent only affects ALU/LOAD/STORE register reuse), so
 * they produce identical predictor results regardless of dep_percent.
 *
 * Layout: loop 0's body, loop 0's exit branch (backward-target =
 * loop 0's start), loop 1's body, loop 1's exit branch, etc. Because
 * outcome is periodic and self-terminating (goes not-taken every Nth
 * visit), each loop naturally falls through into the next one after
 * its period elapses -- no CALL/RETURN or explicit control needed.
 *
 * Usage:
 *   gen_trace_loops <num_loops> <body_len> <output_file> [seed] [outer_iters]
 *
 *   num_loops   : how many independent loop constructs to emit
 *   body_len    : instructions in each loop's body, before the exit branch
 *   output_file : path to write the trace to
 *   seed        : optional RNG seed (default 42)
 *   outer_iters : optional outer repeat count (default 30)
 *
 * Without outer_iters, each of the num_loops branches executes only its
 * own period (3..10) times in the ENTIRE program -- nowhere near enough
 * dynamic visits for a table-based predictor to converge (every GHR^PC
 * or per-PC index gets touched once or twice, then the trace ends). The
 * outer_iters wrap re-runs the whole loop set that many times via one
 * final backward branch (pc 0 -> end, period = outer_iters), so each
 * inner branch gets ~outer_iters x its trip count worth of visits and
 * predictors actually get to train. visit_count keeps incrementing
 * across wraps, so each loop's periodic pattern continues seamlessly.
 *
 * Output has a "LOOP_PERIODIC" header line, parsed specially by
 * sim_branch_predict.c to select the periodic ground-truth model.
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
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <num_loops> <body_len> <output_file> [seed]\n", argv[0]);
        return 1;
    }

    int num_loops = atoi(argv[1]);
    int body_len = atoi(argv[2]);
    const char *outfile = argv[3];
    unsigned int seed = (argc >= 5) ? (unsigned int)atoi(argv[4]) : 42;
    int outer_iters = (argc >= 6) ? atoi(argv[5]) : 30;

    if (num_loops <= 0) { fprintf(stderr, "num_loops must be positive\n"); return 1; }
    if (body_len < 1)   { fprintf(stderr, "body_len must be >= 1\n"); return 1; }
    if (outer_iters < 1) { fprintf(stderr, "outer_iters must be >= 1\n"); return 1; }

    srand(seed);

    int program_start = out_len; /* 0 -- the outer wrap branch's target */

    for (int L = 0; L < num_loops; L++) {
        int loop_start = out_len;
        for (int k = 0; k < body_len; k++) emit_plain();
        /* Exit branch: src1's low 3 bits pick the period (3..10, see
         * resolve_branch_taken_periodic). branch_target loops back to
         * this loop's own start -- when the periodic ground truth goes
         * not-taken (every Nth visit), execution falls through into the
         * NEXT loop's body instead. */
        int src1 = rand_reg();
        emit(OP_BRANCH, -1, src1, -1, loop_start);
    }

    /* Outer wrap: re-run the whole loop set outer_iters times so every
     * inner branch accumulates enough dynamic visits to train a
     * predictor. src2 = outer_iters selects the explicit-trip-count form
     * of resolve_branch_taken_periodic() (src1 is irrelevant here since
     * src2 > 0 takes precedence). */
    if (outer_iters > 1) {
        emit(OP_BRANCH, -1, 0, outer_iters, program_start);
    }

    FILE *f = fopen(outfile, "w");
    if (!f) { perror("fopen"); return 1; }
    fprintf(f, "LOOP_PERIODIC\n");
    for (int i = 0; i < out_len; i++) {
        instr_t *ins = &out[i];
        fprintf(f, "%d %s %d %d %d %d\n",
                ins->pc, op_class_name(ins->cls), ins->dst, ins->src1,
                ins->src2, ins->branch_target);
    }
    fclose(f);

    fprintf(stderr, "Generated %d instructions (%d loops, body_len=%d, outer_iters=%d) -> %s\n",
            out_len, num_loops, body_len, outer_iters, outfile);
    return 0;
}
