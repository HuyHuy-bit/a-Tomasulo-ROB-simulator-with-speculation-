/*
 * gen_trace.c
 *
 * Synthetic instruction trace generator, per shared/TRACE_FORMAT.md.
 *
 * Usage:
 *   gen_trace <num_instructions> <dep_percent> <output_file> [seed]
 *
 *   num_instructions : how many instructions to generate
 *   dep_percent      : 0-100, probability (%) that a new instruction's
 *                       src register reuses a recently-written dst,
 *                       creating a RAW hazard
 *   output_file       : path to write the trace to
 *   seed              : optional RNG seed (default: 42, for reproducibility)
 *
 * Design notes:
 * - We keep a small sliding window of "recently written" registers
 *   (the last N distinct dst regs) to draw dependent sources from. This
 *   models realistic short-distance RAW hazards rather than uniformly
 *   random ones spread across the whole register file.
 * - Branches are inserted at a fixed rate (~12%) with a target that is
 *   always a valid earlier-or-later PC within the trace, so the
 *   simulator's BTB/predictor logic has real (taken/not-taken) branches
 *   to chew on.
 * - Op class mix (excluding branches) is weighted to look like a typical
 *   integer workload: mostly ALU, some loads/stores, a few MUL/DIV.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"

#define NUM_REGS 32
#define DEP_WINDOW 4      /* how many recent dst regs we remember */
#define BRANCH_RATE 12    /* percent chance a given instruction is a branch */

typedef struct {
    int reg;
    int valid;
} recent_dst_t;

static recent_dst_t recent[DEP_WINDOW];
static int recent_head = 0;

static void record_dst(int reg) {
    if (reg < 0) return;
    recent[recent_head].reg = reg;
    recent[recent_head].valid = 1;
    recent_head = (recent_head + 1) % DEP_WINDOW;
}

static int pick_recent_dst(void) {
    /* Pick among valid recent dsts; if none yet, fall back to random reg. */
    int valid_idxs[DEP_WINDOW];
    int n = 0;
    for (int i = 0; i < DEP_WINDOW; i++) {
        if (recent[i].valid) valid_idxs[n++] = i;
    }
    if (n == 0) return rand() % NUM_REGS;
    return recent[valid_idxs[rand() % n]].reg;
}

static int rand_reg(void) {
    return rand() % NUM_REGS;
}

/* Weighted pick of a non-branch op class. Weights roughly:
 * ALU 55%, LOAD 20%, STORE 15%, MUL 7%, DIV 3% */
static op_class_t pick_op_class(void) {
    int r = rand() % 100;
    if (r < 55) return OP_ALU;
    if (r < 75) return OP_LOAD;
    if (r < 90) return OP_STORE;
    if (r < 97) return OP_MUL;
    return OP_DIV;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr,
            "Usage: %s <num_instructions> <dep_percent> <output_file> [seed]\n",
            argv[0]);
        return 1;
    }

    int num_instr = atoi(argv[1]);
    int dep_percent = atoi(argv[2]);
    const char *outfile = argv[3];
    unsigned int seed = (argc >= 5) ? (unsigned int)atoi(argv[4]) : 42;

    if (num_instr <= 0) {
        fprintf(stderr, "num_instructions must be positive\n");
        return 1;
    }
    if (dep_percent < 0 || dep_percent > 100) {
        fprintf(stderr, "dep_percent must be 0-100\n");
        return 1;
    }

    srand(seed);

    FILE *f = fopen(outfile, "w");
    if (!f) {
        perror("fopen");
        return 1;
    }

    for (int pc = 0; pc < num_instr; pc++) {
        int is_branch = (rand() % 100) < BRANCH_RATE;

        if (is_branch) {
            /* Pick a target that's a valid PC different from pc+1,
             * somewhere else in the trace (forward or backward). */
            int target;
            do {
                target = rand() % num_instr;
            } while (target == pc + 1 || target == pc);

            int src1 = rand_reg();
            fprintf(f, "%d BRANCH -1 %d -1 %d\n", pc, src1, target);
            continue;
        }

        op_class_t cls = pick_op_class();
        int use_dep = (rand() % 100) < dep_percent;

        int dst = -1, src1 = -1, src2 = -1;

        switch (cls) {
            case OP_ALU:
            case OP_MUL:
            case OP_DIV:
                dst  = rand_reg();
                src1 = use_dep ? pick_recent_dst() : rand_reg();
                src2 = use_dep ? pick_recent_dst() : rand_reg();
                record_dst(dst);
                break;
            case OP_LOAD:
                dst  = rand_reg();
                src1 = use_dep ? pick_recent_dst() : rand_reg();
                record_dst(dst);
                break;
            case OP_STORE:
                src1 = use_dep ? pick_recent_dst() : rand_reg();  /* base */
                src2 = use_dep ? pick_recent_dst() : rand_reg();  /* data */
                break;
            default:
                break;
        }

        fprintf(f, "%d %s %d %d %d -1\n",
                pc, op_class_name(cls), dst, src1, src2);
    }

    fclose(f);
    fprintf(stderr, "Generated %d instructions (dep_percent=%d%%) -> %s\n",
            num_instr, dep_percent, outfile);
    return 0;
}
