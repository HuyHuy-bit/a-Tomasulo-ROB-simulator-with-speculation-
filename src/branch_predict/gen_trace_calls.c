/*
 * gen_trace_calls.c
 *
 * Generates a synthetic trace with properly nested CALL/RETURN pairs,
 * for testing RAS (return address stack) prediction quality. See
 * shared/TRACE_FORMAT.md for CALL/RETURN semantics.
 *
  * Model: "main" is laid out first (pc 0), so any consumer that starts
 * fetching at pc 0 begins in the right place. It contains a sequence of
 * CALL instructions into a set of "functions", laid out after main.
 * Each function body may itself CALL an earlier-indexed function (never
 * a later or equal one -- this makes the call graph a DAG by
 * construction, so recursion is always finite, no cycles possible) and
 * always ends in exactly one RETURN.
 *
 * Deliberately NOT included: backward branches inside function bodies.
 * Branch outcomes in this project are a deterministic pure function of
 * src1 (see shared/branch_resolve.h) -- a "taken" backward branch is
 * taken every single time it's evaluated, so a naive backward loop
 * branch would infinite-loop under dynamic simulation. Keeping function
 * bodies straight-line (plus nested CALLs) avoids that entirely; loop
 * behavior is exercised by the ordinary dependency-density traces
 * instead.
 *
 * Usage:
 *   gen_trace_calls <num_functions> <avg_func_len> <num_call_sites> <output_file> [seed]
 *
 *   num_functions   : how many distinct function bodies to generate (max 64)
 *   avg_func_len    : average instructions per function body (+/- 40%)
 *   num_call_sites  : how many CALL instructions to place in "main"
 *   output_file     : path to write the trace to
 *   seed            : optional RNG seed (default 42)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"

#define NUM_REGS 32
#define MAX_FUNCTIONS 64
#define MAX_INSTR 500000
#define CALL_SENTINEL_BASE (-100000) /* branch_target encodes -100000 - callee_idx
                                         until patched to a real PC */

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target;
} instr_t;

static instr_t out[MAX_INSTR];
static int out_len = 0;
static int func_start[MAX_FUNCTIONS];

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
    ins->pc = out_len;
    ins->cls = cls;
    ins->dst = dst;
    ins->src1 = src1;
    ins->src2 = src2;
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

/* Emits a straight-line function body of ~len instructions, which may
 * CALL any function with index < my_index (DAG-safe, so recursion
 * always terminates), and always ends with exactly one RETURN. */
static void emit_function_body(int len, int my_index) {
    int i = 0;
    while (i < len - 1) {
        int can_call = my_index > 0;
        int do_call = can_call && (rand() % 100 < 10);
        if (do_call) {
            int callee = rand() % my_index; /* strictly lower index */
            emit(OP_CALL, -1, -1, -1, CALL_SENTINEL_BASE - callee);
        } else {
            emit_plain();
        }
        i++;
    }
    emit(OP_RETURN, -1, -1, -1, -1);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr,
            "Usage: %s <num_functions> <avg_func_len> <num_call_sites> <output_file> [seed]\n",
            argv[0]);
        return 1;
    }

    int num_functions = atoi(argv[1]);
    int avg_func_len = atoi(argv[2]);
    int num_call_sites = atoi(argv[3]);
    const char *outfile = argv[4];
    unsigned int seed = (argc >= 6) ? (unsigned int)atoi(argv[5]) : 42;

    if (num_functions <= 0 || num_functions > MAX_FUNCTIONS) {
        fprintf(stderr, "num_functions must be 1-%d\n", MAX_FUNCTIONS);
        return 1;
    }
    if (avg_func_len < 3) {
        fprintf(stderr, "avg_func_len must be >= 3\n");
        return 1;
    }

    srand(seed);

    /* --- Phase A: emit main at pc 0, calls use sentinel targets --- */
    for (int c = 0; c < num_call_sites; c++) {
        int filler = rand() % 4;
        for (int k = 0; k < filler; k++) emit_plain();

        int callee = rand() % num_functions;
        emit(OP_CALL, -1, -1, -1, CALL_SENTINEL_BASE - callee);
    }
    for (int k = 0; k < 5; k++) emit_plain(); /* trailing filler */
    int main_len = out_len; /* dynamic execution stops once pc reaches here
                                with no pending calls -- main has no RETURN
                                of its own since nothing calls into it */

    /* --- Phase B: emit function bodies 0..num_functions-1, back to
     * back, recording each one's real start PC as it's laid out --- */
    for (int fidx = 0; fidx < num_functions; fidx++) {
        int jitter = (rand() % (avg_func_len * 8 / 10 + 1)) - (avg_func_len * 4 / 10);
        int len = avg_func_len + jitter;
        if (len < 3) len = 3;
        func_start[fidx] = out_len;
        emit_function_body(len, fidx);
    }

    /* --- Phase C: patch every CALL's sentinel target to the real
     * function start PC now that all functions are laid out --- */
    for (int i = 0; i < out_len; i++) {
        if (out[i].cls == OP_CALL && out[i].branch_target <= CALL_SENTINEL_BASE) {
            int callee = CALL_SENTINEL_BASE - out[i].branch_target;
            out[i].branch_target = func_start[callee];
        }
    }

    FILE *f = fopen(outfile, "w");
    if (!f) { perror("fopen"); return 1; }
    /* Header line, parsed specially by sim_branch_predict.c. Dynamic
     * simulation halts when fetch_pc reaches main_len (end of main,
     * which has no RETURN of its own -- nothing calls into main). */
    fprintf(f, "MAIN_LEN %d\n", main_len);
    for (int i = 0; i < out_len; i++) {
        instr_t *ins = &out[i];
        fprintf(f, "%d %s %d %d %d %d\n",
                ins->pc, op_class_name(ins->cls), ins->dst, ins->src1,
                ins->src2, ins->branch_target);
    }
    fclose(f);

    fprintf(stderr,
        "Generated %d instructions (%d functions, %d call sites, entry pc=0) -> %s\n",
        out_len, num_functions, num_call_sites, outfile);
    return 0;
}
