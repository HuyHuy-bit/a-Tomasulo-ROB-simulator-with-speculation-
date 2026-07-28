/*
 * sim_tomasulo.c
 *
 * Cycle-by-cycle Tomasulo simulator: reservation stations, register
 * status table (tag-based renaming), functional unit latencies from
 * shared/latencies.h, and single-CDB result broadcast with
 * oldest-instruction-first arbitration. No ROB / speculation -- see
 * reservation_station.h's header comment for scope.
 *
 * Each cycle runs four phases, in this order:
 *
 *   1. WRITEBACK   One station with a completed, unbroadcast result
 *                   (oldest in program order wins if several are ready)
 *                   broadcasts on the CDB: every station waiting on its
 *                   tag (Qj/Qk == tag) has that operand marked ready,
 *                   and the register status table entry is cleared IF
 *                   it still points at this tag (an instruction that
 *                   issued later and renamed the same register again
 *                   must NOT be overwritten -- this is exactly how
 *                   Tomasulo eliminates WAR/WAW without stalling).
 *                   The broadcasting station is then freed.
 *
 *   2. EXECUTE      Every station currently executing ticks down one
 *                   cycle; if it reaches zero, its result becomes
 *                   ready-to-broadcast (computed as a dummy scalar --
 *                   this simulator is about TIMING and DEPENDENCY
 *                   correctness, not real arithmetic).
 *
 *   3. EXEC-START   Every non-executing, busy station whose operands
 *                   are now both ready (Qj == 0 && Qk == 0) begins
 *                   executing this cycle. Because this runs AFTER
 *                   writeback in the same cycle, a value broadcast this
 *                   cycle can let a dependent instruction begin
 *                   executing the very same cycle -- same-cycle CDB
 *                   forwarding, a standard (and clearly documented,
 *                   for hand-verification) simplification.
 *
 *   4. ISSUE        If the next program-order instruction's RS group
 *                   has a free station, issue it: allocate the
 *                   station, snapshot each operand as ready (from the
 *                   register file) or pending (Qj/Qk = the current
 *                   producer's tag from the register status table),
 *                   then rename: register_status[dst] = this
 *                   instruction's new tag.
 *
 * Usage:
 *   sim_tomasulo <trace_file>
 *
 * Prints the classic textbook "instruction status" table (Issue / Exec
 * Complete / Write Result cycle per instruction) for hand verification,
 * plus summary IPC.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"
#include "reservation_station.h"

#define MAX_INSTR 1024 /* generous for a whiteboard-traceable demo; this
                           simulator issues one instruction per cycle and
                           prints a full status table, so it's not meant
                           for the large IPC-benchmark traces */

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target; /* unused -- see reservation_station.h scope note */
} instr_t;

static instr_t prog[MAX_INSTR];
static int prog_len = 0;

static void load_trace(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror("fopen"); exit(1); }

    char op_str[16];
    int pc, dst, src1, src2, target;
    prog_len = 0;
    while (fscanf(f, "%d %15s %d %d %d %d", &pc, op_str, &dst, &src1, &src2, &target) == 6) {
        if (prog_len >= MAX_INSTR) {
            fprintf(stderr, "trace too large for sim_tomasulo (max %d; use a smaller demo)\n", MAX_INSTR);
            exit(1);
        }
        op_class_t cls;
        if (!op_class_from_name(op_str, &cls)) {
            fprintf(stderr, "unknown op class '%s' at pc=%d\n", op_str, pc);
            exit(1);
        }
        if (cls == OP_CALL || cls == OP_RETURN) {
            fprintf(stderr, "sim_tomasulo does not model CALL/RETURN (RAS is a "
                             "branch_predict concept, not a Tomasulo one) -- pc=%d\n", pc);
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

    tomasulo_state_t st;
    tomasulo_init(&st);

    int next_issue = 0;
    long cycle = 0;
    long completed = 0;

    /* Per-program-index result timestamps, for the final status table. */
    int t_issue[MAX_INSTR], t_exec_start[MAX_INSTR], t_exec_complete[MAX_INSTR], t_writeback[MAX_INSTR];
    for (int i = 0; i < prog_len; i++) {
        t_issue[i] = t_exec_start[i] = t_exec_complete[i] = t_writeback[i] = -1;
    }

    long watchdog = 200L * prog_len + 1000;

    while (completed < prog_len) {
        cycle++;
        if (cycle > watchdog) {
            fprintf(stderr, "watchdog: simulation not converging, aborting\n");
            return 1;
        }

        /* ---- 1. WRITEBACK: pick oldest ready-to-broadcast station ---- */
        {
            int chosen_group = -1, chosen_idx = -1, chosen_age = -1;
            for (int g = 0; g < RS_GROUP_NUM; g++) {
                for (int i = 0; i < RS_GROUP_COUNT[g]; i++) {
                    rs_entry_t *e = &st.stations[g][i];
                    if (e->busy && e->result_ready) {
                        if (chosen_group == -1 || e->program_index < chosen_age) {
                            chosen_group = g; chosen_idx = i; chosen_age = e->program_index;
                        }
                    }
                }
            }
            if (chosen_group != -1) {
                rs_entry_t *e = &st.stations[chosen_group][chosen_idx];
                int tag = e->tag;
                int value = e->result_value;

                /* forward to every station waiting on this tag */
                for (int g = 0; g < RS_GROUP_NUM; g++) {
                    for (int i = 0; i < RS_GROUP_COUNT[g]; i++) {
                        rs_entry_t *w = &st.stations[g][i];
                        if (!w->busy) continue;
                        if (w->Qj == tag) { w->Qj = 0; w->Vj = value; }
                        if (w->Qk == tag) { w->Qk = 0; w->Vk = value; }
                    }
                }
                /* clear register status ONLY if it still points at this
                 * tag -- a later instruction may have already renamed
                 * the same register again (WAW), and that newer mapping
                 * must win. This is the actual WAR/WAW elimination. */
                if (e->dst_reg >= 0 && st.register_status[e->dst_reg] == tag) {
                    st.register_status[e->dst_reg] = 0;
                }

                e->writeback_cycle = (int)cycle;
                t_writeback[e->program_index] = (int)cycle;
                completed++;

                e->busy = 0;
                e->result_ready = 0;
            }
        }

        /* ---- 2. EXECUTE: tick every currently-executing station ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < RS_GROUP_COUNT[g]; i++) {
                rs_entry_t *e = &st.stations[g][i];
                if (e->busy && e->started_execute && !e->result_ready && e->remaining_cycles > 0) {
                    e->remaining_cycles--;
                    if (e->remaining_cycles == 0) {
                        e->result_ready = 1;
                        /* dummy result value -- see file header note */
                        e->result_value = e->tag * 1000 + (int)cycle;
                        e->exec_complete_cycle = (int)cycle;
                        t_exec_complete[e->program_index] = (int)cycle;
                    }
                }
            }
        }

        /* ---- 3. EXEC-START: operands ready, not yet executing ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < RS_GROUP_COUNT[g]; i++) {
                rs_entry_t *e = &st.stations[g][i];
                if (e->busy && !e->started_execute && e->Qj == 0 && e->Qk == 0) {
                    e->started_execute = 1;
                    e->remaining_cycles = OP_LATENCY[e->op];
                    e->exec_start_cycle = (int)cycle;
                    t_exec_start[e->program_index] = (int)cycle;
                    if (e->remaining_cycles == 0) {
                        /* shouldn't happen given our latency table (all >=1),
                         * but guard anyway for robustness */
                        e->result_ready = 1;
                        e->result_value = e->tag * 1000 + (int)cycle;
                        e->exec_complete_cycle = (int)cycle;
                        t_exec_complete[e->program_index] = (int)cycle;
                    }
                }
            }
        }

        /* ---- 4. ISSUE: next program-order instruction, if RS free ---- */
        if (next_issue < prog_len) {
            instr_t *ins = &prog[next_issue];
            rs_group_t g = rs_group_for_op(ins->cls);
            int idx = rs_find_free(&st, g);
            if (idx >= 0) {
                rs_entry_t *e = &st.stations[g][idx];
                memset(e, 0, sizeof(*e));
                e->busy = 1;
                e->op = ins->cls;
                e->dst_reg = ins->dst;
                e->tag = st.next_tag++;
                e->program_index = next_issue;
                e->issue_cycle = (int)cycle;
                t_issue[next_issue] = (int)cycle;

                if (ins->src1 >= 0) {
                    int producer = st.register_status[ins->src1];
                    if (producer == 0) { e->Qj = 0; e->Vj = ins->src1; }
                    else                { e->Qj = producer; }
                } else {
                    e->Qj = 0; e->Vj = 0;
                }
                if (ins->src2 >= 0) {
                    int producer = st.register_status[ins->src2];
                    if (producer == 0) { e->Qk = 0; e->Vk = ins->src2; }
                    else                { e->Qk = producer; }
                } else {
                    e->Qk = 0; e->Vk = 0;
                }

                if (ins->dst >= 0) {
                    st.register_status[ins->dst] = e->tag; /* renaming */
                }

                next_issue++;
            }
        }
    }

    printf("=== sim_tomasulo: instruction status table ===\n");
    printf("trace: %s (%d instructions)\n\n", argv[1], prog_len);
    printf("%-4s %-8s %-12s %6s %6s %6s %6s\n",
           "pc", "op", "dst,s1,s2", "Issue", "ExecSt", "ExecCp", "WriteB");
    for (int i = 0; i < prog_len; i++) {
        instr_t *ins = &prog[i];
        char operands[24];
        snprintf(operands, sizeof(operands), "r%d,r%d,r%d", ins->dst, ins->src1, ins->src2);
        printf("%-4d %-8s %-12s %6d %6d %6d %6d\n",
               ins->pc, op_class_name(ins->cls), operands,
               t_issue[i], t_exec_start[i], t_exec_complete[i], t_writeback[i]);
    }

    printf("\n=== summary ===\n");
    printf("total cycles: %ld\n", cycle);
    printf("instructions: %d\n", prog_len);
    printf("IPC: %.4f\n", (double)prog_len / (double)cycle);

    return 0;
}
