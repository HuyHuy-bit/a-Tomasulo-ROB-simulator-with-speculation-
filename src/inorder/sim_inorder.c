/*
 * sim_inorder.c
 *
 * Cycle-by-cycle in-order scalar pipeline simulator (baseline).
 * 5 classic stages: IF, ID, EX, MEM, WB.
 *
 * Modeled hazards:
 *   - Structural: EX is a single unit. Multi-cycle ops (MUL/DIV/LOAD)
 *     occupy EX for OP_LATENCY[cls] cycles; no other instruction may
 *     enter EX until it's free (in-order issue).
 *   - Data (RAW): forwarding from EX/MEM and MEM/WB pipeline latches
 *     back into ID. A load-use hazard (consumer immediately follows a
 *     LOAD and needs its result) causes a 1-cycle stall since the loaded
 *     value isn't ready until MEM completes.
 *   - Control: branches are resolved at the end of EX. We predict
 *     not-taken at fetch. If the branch is actually taken (outcome is
 *     derived deterministically from src1's register value, see
 *     resolve_branch()), we flush the 2 younger instructions in
 *     IF/ID and redirect fetch to branch_target next cycle (2-cycle
 *     misprediction penalty).
 *
 * Usage:
 *   sim_inorder <trace_file>
 *
 * Output: per-run summary with cycle count, instructions committed,
 * IPC, and stall/flush breakdown.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"

#define MAX_INSTR 200000
#define NUM_REGS 32

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target;
} instr_t;

static instr_t prog[MAX_INSTR];
static int prog_len = 0;

/* Pipeline latch: holds instruction index into prog[], or -1 if bubble */
typedef struct {
    int idx;         /* index into prog[], -1 = bubble */
    int valid;
} latch_t;

/* Simple scoreboard: which register (if any) is the pending write target
 * for an in-flight instruction, and which pipeline stage it's in, so ID
 * can determine forwarding vs stalling. We track write-completion cycle
 * per register. */
static int reg_ready_cycle[NUM_REGS]; /* cycle at which reg value will be
                                          available for forwarding to ID;
                                          0 = always ready (no pending write) */

static int load_trace(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror("fopen"); exit(1); }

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
        ins->pc = pc;
        ins->cls = cls;
        ins->dst = dst;
        ins->src1 = src1;
        ins->src2 = src2;
        ins->branch_target = target;
    }
    fclose(f);
    return prog_len;
}

/* Deterministic branch outcome, derived from src1 register number so
 * results are reproducible across runs. Roughly 50/50 taken/not-taken. */
static int resolve_branch(instr_t *ins) {
    return (ins->src1 * 2654435761u) % 100 < 50;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <trace_file>\n", argv[0]);
        return 1;
    }

    load_trace(argv[1]);
    if (prog_len == 0) {
        fprintf(stderr, "empty trace\n");
        return 1;
    }

    /* Pipeline state */
    latch_t if_id = {-1, 0}, id_ex = {-1, 0}, ex_mem = {-1, 0}, mem_wb = {-1, 0};
    int ex_remaining = 0;      /* cycles left for current EX occupant */
    int fetch_pc = 0;          /* next instruction index to fetch */
    int committed = 0;

    long cycle = 0;
    long stall_cycles_data = 0;
    long stall_cycles_structural = 0;
    long flush_count = 0;

    for (int i = 0; i < NUM_REGS; i++) reg_ready_cycle[i] = 0;

    while (committed < prog_len) {
        cycle++;
        int inject_bubble_to_ex = 0;
        int stall_if = 0;

        /* ---- WB ---- */
        if (mem_wb.valid && mem_wb.idx >= 0) {
            committed++;
            mem_wb.valid = 0;
            mem_wb.idx = -1;
        }

        /* ---- MEM -> WB ---- */
        mem_wb = ex_mem;
        ex_mem.valid = 0;
        ex_mem.idx = -1;

        /* ---- EX (possibly multi-cycle) ---- */
        if (id_ex.valid && id_ex.idx >= 0 && ex_remaining == 0) {
            /* new instruction entering EX this cycle */
            instr_t *ins = &prog[id_ex.idx];
            ex_remaining = OP_LATENCY[ins->cls];
        }

        int ex_can_advance = 0;
        if (id_ex.valid && id_ex.idx >= 0) {
            ex_remaining--;
            if (ex_remaining <= 0) {
                ex_can_advance = 1;
                ex_remaining = 0;
            } else {
                stall_cycles_structural++;
            }
        }

        if (ex_can_advance) {
            instr_t *ins = &prog[id_ex.idx];
            /* Register becomes forward-able starting next cycle (EX/MEM latch) */
            if (ins->dst >= 0) reg_ready_cycle[ins->dst] = cycle + 1;

            /* Branch resolution happens here, end of EX */
            if (ins->cls == OP_BRANCH) {
                int taken = resolve_branch(ins);
                if (taken) {
                    /* Misprediction (we predicted not-taken at fetch):
                     * flush IF/ID and ID/EX-bound fetch, redirect PC. */
                    if (if_id.valid) flush_count++;
                    if_id.valid = 0; if_id.idx = -1;
                    fetch_pc = ins->branch_target;
                }
            }

            ex_mem = id_ex;
            id_ex.valid = 0; id_ex.idx = -1;
        } else {
            /* EX still busy with multi-cycle op; nothing moves to MEM */
            ex_mem.valid = 0; ex_mem.idx = -1;
        }

        /* ---- ID -> EX ---- */
        if (!ex_can_advance && id_ex.valid) {
            /* EX occupied (multi-cycle in progress) -> structural stall,
             * ID cannot issue into EX this cycle. */
            stall_if = 1;
        } else if (if_id.valid && if_id.idx >= 0) {
            instr_t *ins = &prog[if_id.idx];
            int need1 = ins->src1 >= 0;
            int need2 = ins->src2 >= 0;
            int wait1 = need1 && reg_ready_cycle[ins->src1] > cycle;
            int wait2 = need2 && reg_ready_cycle[ins->src2] > cycle;

            if (wait1 || wait2) {
                /* Data hazard: value not yet forwardable. Stall ID (and IF
                 * behind it), inject a bubble into EX instead. */
                stall_cycles_data++;
                stall_if = 1;
                inject_bubble_to_ex = 1;
            } else {
                id_ex = if_id;
                if_id.valid = 0; if_id.idx = -1;
            }
        } else {
            inject_bubble_to_ex = 1;
        }

        if (inject_bubble_to_ex && ex_can_advance) {
            id_ex.valid = 0; id_ex.idx = -1;
        }

        /* ---- IF -> ID ---- */
        if (!stall_if) {
            if (!if_id.valid && fetch_pc < prog_len) {
                if_id.idx = fetch_pc;
                if_id.valid = 1;
                fetch_pc++;
            }
        }
        /* if stall_if, if_id keeps holding its current instruction
         * (already true since we didn't touch it above) */

        if (cycle > 50L * prog_len + 1000) {
            fprintf(stderr, "watchdog: simulation not converging, aborting\n");
            return 1;
        }
    }

    double ipc = (double)committed / (double)cycle;
    printf("=== sim_inorder results ===\n");
    printf("trace: %s\n", argv[1]);
    printf("instructions committed: %d\n", committed);
    printf("cycles: %ld\n", cycle);
    printf("IPC: %.4f\n", ipc);
    printf("stall cycles (data/load-use): %ld\n", stall_cycles_data);
    printf("stall cycles (structural/multi-cycle EX): %ld\n", stall_cycles_structural);
    printf("branch mispredict flushes: %ld\n", flush_count);

    return 0;
}
