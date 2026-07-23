/*
 * sim_branch_predict.c
 *
 * Evaluates local, gshare (global), and tournament branch direction
 * predictors, plus BTB and RAS target predictors, against ground-truth
 * control flow.
 *
 * Three trace modes, auto-detected from the file's first line:
 *
 *   1. Plain dependency-density traces (from src/inorder/gen_trace.c):
 *      first line is a normal instruction. These contain BRANCH but no
 *      CALL/RETURN. Branch outcomes are a static function of src1 (see
 *      resolve_branch_taken()), which means -- importantly -- these
 *      traces do NOT vary branch behavior with dep_percent at all, so
 *      they're of limited use for telling predictors apart. They're
 *      still measured for completeness (and BTB target accuracy).
 *
 *   2. Loop-periodic traces (from gen_trace_loops.c): first line is
 *      "LOOP_PERIODIC". Every branch is a loop-exit whose outcome
 *      depends on how many times it's been dynamically visited (see
 *      resolve_branch_taken_periodic()) -- a realistic, genuinely
 *      learnable pattern. This is the primary benchmark for comparing
 *      local/global/tournament direction-prediction accuracy.
 *
 *   3. Call/return traces (from gen_trace_calls.c): first line is
 *      "MAIN_LEN <n>". These contain CALL/RETURN but no BRANCH (by
 *      construction, see gen_trace_calls.c). RAS accuracy is measured,
 *      alongside a naive "BTB-only" return-target predictor for
 *      comparison, to demonstrate why RAS is needed.
 *
 * Usage:
 *   sim_branch_predict <trace_file>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"
#include "branch_resolve.h"
#include "predictors.h"

#define MAX_INSTR 500000
#define MAX_CALL_DEPTH 4096

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target;
} instr_t;

static instr_t prog[MAX_INSTR];
static int prog_len = 0;
static int main_len = -1;       /* >= 0 => call/return trace */
static int is_loop_periodic = 0; /* 1 => loop-periodic trace */
static long visit_count[MAX_INSTR]; /* per-pc dynamic visit counter, loop-periodic mode only */

static void load_trace(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror("fopen"); exit(1); }

    /* Peek first token to detect a header line (MAIN_LEN or LOOP_PERIODIC). */
    char first_word[32];
    long pos = ftell(f);
    if (fscanf(f, "%31s", first_word) == 1 && strcmp(first_word, "MAIN_LEN") == 0) {
        if (fscanf(f, "%d", &main_len) != 1) {
            fprintf(stderr, "malformed MAIN_LEN header\n");
            exit(1);
        }
    } else if (strcmp(first_word, "LOOP_PERIODIC") == 0) {
        is_loop_periodic = 1;
    } else {
        fseek(f, pos, SEEK_SET); /* not a header line, rewind */
    }

    char op_str[16];
    int pc, dst, src1, src2, target;
    prog_len = 0;
    while (fscanf(f, "%d %15s %d %d %d %d", &pc, op_str, &dst, &src1, &src2, &target) == 6) {
        if (prog_len >= MAX_INSTR) {
            fprintf(stderr, "trace too large (max %d)\n", MAX_INSTR);
            exit(1);
        }
        op_class_t cls;
        if (!op_class_from_name(op_str, &cls)) {
            fprintf(stderr, "unknown op class '%s' at pc=%d\n", op_str, pc);
            exit(1);
        }
        instr_t *ins = &prog[prog_len++];
        ins->pc = pc; ins->cls = cls;
        ins->dst = dst; ins->src1 = src1; ins->src2 = src2;
        ins->branch_target = target;
    }
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <trace_file>\n", argv[0]);
        return 1;
    }

    load_trace(argv[1]);
    if (prog_len == 0) { fprintf(stderr, "empty trace\n"); return 1; }

    local_predictor_t loc;       local_init(&loc);
    global_predictor_t glob;     global_init(&glob);
    tournament_predictor_t tourney; tournament_init(&tourney);
    btb_t btb;                   btb_init(&btb);
    ras_t ras;                   ras_init(&ras);

    long total_branches = 0, local_mispredicts = 0, global_mispredicts = 0, tourney_mispredicts = 0;
    long btb_target_checks = 0, btb_target_misses = 0;

    long total_returns = 0, ras_mispredicts = 0, btb_only_return_mispredicts = 0;
    long total_calls = 0;

    /* Ground-truth call stack (unbounded, for computing the actual
     * dynamic return target -- NOT the predictor under test). */
    static int gt_stack[MAX_CALL_DEPTH];
    int gt_top = 0;

    int pc = 0;
    long dynamic_instrs = 0;
    int is_call_trace = (main_len >= 0);

    /* Termination differs per trace mode:
     *  - call/return: DAG call graph, no branches at all by
     *    construction -- terminates naturally once main completes with
     *    an empty call stack.
     *  - loop-periodic: every branch is self-terminating (periodic
     *    ground truth eventually goes not-taken, falling into the next
     *    loop), so it terminates naturally once pc runs off the array.
     *  - plain dependency-density: branches are a deterministic pure
     *    function of src1 alone (see resolve_branch_taken()), so a
     *    backward-taken branch would loop forever if we waited for pc
     *    to leave array bounds -- run a fixed dynamic instruction
     *    budget instead, exactly like sim_inorder.c's
     *    "while (committed < prog_len)". */
    int self_terminating = is_call_trace || is_loop_periodic;
    long dynamic_budget = self_terminating ? -1 : (long)prog_len;

    while (1) {
        if (pc < 0 || pc >= prog_len) break;
        if (is_call_trace && pc >= main_len && gt_top == 0) {
            /* Reached end of main with nothing left to return through:
             * program complete. */
            break;
        }
        if (!self_terminating && dynamic_instrs >= dynamic_budget) break;
        if (dynamic_instrs > 20L * prog_len + 100000) {
            fprintf(stderr, "watchdog: simulation not converging, aborting\n");
            return 1;
        }
        dynamic_instrs++;

        instr_t *ins = &prog[pc];

        if (ins->cls == OP_BRANCH) {
            int local_pred = local_predict(&loc, pc);
            int global_pred = global_predict(&glob, pc);
            int tourney_pred = tournament_predict(&tourney, pc);
            int actual;
            if (is_loop_periodic) {
                actual = resolve_branch_taken_periodic(ins->src1, visit_count[pc]);
                visit_count[pc]++;
            } else {
                actual = resolve_branch_taken(ins->src1);
            }

            total_branches++;
            if (local_pred != actual) local_mispredicts++;
            if (global_pred != actual) global_mispredicts++;
            if (tourney_pred != actual) tourney_mispredicts++;

            local_update(&loc, pc, actual);
            global_update(&glob, pc, actual);
            tournament_update(&tourney, pc, actual);

            if (actual) {
                btb_target_checks++;
                int predicted_target = btb_predict(&btb, pc);
                if (predicted_target != ins->branch_target) btb_target_misses++;
                btb_update(&btb, pc, ins->branch_target);
                pc = ins->branch_target;
            } else {
                pc = pc + 1;
            }

        } else if (ins->cls == OP_CALL) {
            total_calls++;
            int return_addr = pc + 1;
            if (gt_top >= MAX_CALL_DEPTH) {
                fprintf(stderr, "ground-truth call stack overflow (corrupt trace?)\n");
                return 1;
            }
            gt_stack[gt_top++] = return_addr;
            ras_push(&ras, return_addr);
            pc = ins->branch_target;

        } else if (ins->cls == OP_RETURN) {
            total_returns++;
            int actual_target = (gt_top > 0) ? gt_stack[--gt_top] : -1;

            int ras_predicted = ras_predict(&ras);
            if (ras_predicted != actual_target) ras_mispredicts++;
            ras_pop(&ras);

            /* Naive comparison predictor: a plain BTB indexed by the
             * RETURN's own pc, with no call-stack awareness at all.
             * Demonstrates why RAS is needed -- a shared RETURN
             * instruction has a different correct target per call site. */
            int btb_only_predicted = btb_predict(&btb, pc);
            if (btb_only_predicted != actual_target) btb_only_return_mispredicts++;
            btb_update(&btb, pc, actual_target);

            pc = actual_target;

        } else {
            pc = pc + 1;
        }
    }

    printf("=== sim_branch_predict results ===\n");
    const char *mode_label = is_call_trace ? "call/return"
                            : is_loop_periodic ? "loop-periodic"
                            : "plain dependency-density";
    printf("trace: %s (%s)\n", argv[1], mode_label);
    printf("dynamic instructions executed: %ld\n", dynamic_instrs);
    printf("\n");

    if (total_branches > 0) {
        printf("-- Direction predictors (%ld branches) --\n", total_branches);
        printf("  local      mispredicts: %6ld  (%.2f%% misprediction rate)\n",
               local_mispredicts, 100.0 * local_mispredicts / total_branches);
        printf("  global     mispredicts: %6ld  (%.2f%% misprediction rate)\n",
               global_mispredicts, 100.0 * global_mispredicts / total_branches);
        printf("  tournament mispredicts: %6ld  (%.2f%% misprediction rate)\n",
               tourney_mispredicts, 100.0 * tourney_mispredicts / total_branches);
        printf("\n-- BTB target prediction (%ld taken branches) --\n", btb_target_checks);
        if (btb_target_checks > 0) {
            printf("  target misses: %6ld  (%.2f%% miss rate)\n",
                   btb_target_misses, 100.0 * btb_target_misses / btb_target_checks);
        }
    }

    if (total_returns > 0) {
        printf("-- RAS vs naive BTB-only return-target prediction (%ld returns, %ld calls) --\n",
               total_returns, total_calls);
        printf("  RAS          mispredicts: %6ld  (%.2f%% misprediction rate)\n",
               ras_mispredicts, 100.0 * ras_mispredicts / total_returns);
        printf("  BTB-only     mispredicts: %6ld  (%.2f%% misprediction rate)\n",
               btb_only_return_mispredicts, 100.0 * btb_only_return_mispredicts / total_returns);
        printf("  RAS overflow evictions:  %6ld\n", ras.overflow_count);
        printf("  RAS underflow attempts:  %6ld\n", ras.underflow_count);
    }

    return 0;
}
