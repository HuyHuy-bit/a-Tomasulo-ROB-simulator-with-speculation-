/*
 * sim_tomasulo.c
 *
 * Cycle-by-cycle Tomasulo simulator: reservation stations, register
 * status table (tag-based renaming), functional unit latencies from
 * shared/latencies.h, and CDB result broadcast (configurable width)
 * with oldest-instruction-first arbitration. No ROB / speculation --
 * see reservation_station.h's header comment for scope.
 *
 * Each cycle runs five phases, in this order:
 *
 *   1. RETIRE (no CDB)   Every station with a completed result and NO
 *                   destination register (STORE, BRANCH -- dst_reg < 0)
 *                   retires immediately: nothing else can be waiting on
 *                   its value, so it doesn't need a CDB slot. Previously
 *                   these DID consume a CDB slot for a value nobody
 *                   read, wasting ~1/4 of CDB bandwidth on a typical mix
 *                   (see README). A retiring BRANCH additionally
 *                   resolves control flow here (ground truth from
 *                   shared/branch_resolve.h, exactly as sim_inorder.c
 *                   uses it) and redirects fetch -- see ISSUE below.
 *
 *   2. WRITEBACK    Up to cdb_width stations with a completed,
 *                   unbroadcast result (oldest in program order wins
 *                   ties) broadcast on the CDB: every station waiting
 *                   on a winner's tag (Qj/Qk == tag) has that operand
 *                   marked ready, and the register status table entry
 *                   is cleared IF it still points at this tag (a later
 *                   instruction that renamed the same register again
 *                   must NOT be overwritten -- this is exactly how
 *                   Tomasulo eliminates WAR/WAW without stalling). Each
 *                   broadcasting station is then freed.
 *
 *   3. EXECUTE      Every station currently executing ticks down one
 *                   cycle; if it reaches zero, its result becomes
 *                   ready-to-broadcast (computed as a dummy scalar --
 *                   this simulator is about TIMING and DEPENDENCY
 *                   correctness, not real arithmetic).
 *
 *   4. EXEC-START   Every non-executing, busy station whose operands
 *                   are now both ready (Qj == 0 && Qk == 0) begins
 *                   executing this cycle. Because this runs AFTER
 *                   writeback in the same cycle, a value broadcast this
 *                   cycle can let a dependent instruction begin
 *                   executing the very same cycle -- same-cycle CDB
 *                   forwarding, a standard (and clearly documented,
 *                   for hand-verification) simplification.
 *
 *   5. ISSUE        Up to issue_width next program-order instructions
 *                   are issued this cycle (strictly in order -- the
 *                   first one that can't get a free RS, or that would
 *                   issue past an unresolved branch, stops the rest for
 *                   this cycle too): allocate the station, snapshot each
 *                   operand as ready (from the register file) or
 *                   pending (Qj/Qk = the current producer's tag from
 *                   the register status table), then rename:
 *                   register_status[dst] = this instruction's new tag.
 *                   A BRANCH sets pending_branch_tag and issue stalls
 *                   (no speculation) until phase 1 resolves it and
 *                   redirects fetch_pc.
 *
 * Usage:
 *   sim_tomasulo <trace_file> [cdb_width] [issue_width] [rs_scale]
 *
 *   All three default to 1, reproducing the original single-issue,
 *   single-CDB, unscaled-RS-count behavior exactly.
 *
 * Prints the classic textbook "instruction status" table (Issue / Exec
 * Complete / Write Result cycle per instruction) for hand verification
 * when the trace is small (<= 64 instructions); always prints summary
 * IPC and a stall-cycle breakdown.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "latencies.h"
#include "branch_resolve.h"
#include "reservation_station.h"

#define MAX_INSTR 200000 /* matches sim_inorder.c/sim_branch_predict.c, so
                             the real dep-density benchmark traces can be
                             run and compared for IPC, not just the small
                             whiteboard demo */
#define STATUS_TABLE_MAX 64 /* only dump the per-instruction table (Issue/
                                ExecSt/ExecCp/WriteB) for traces this small
                                -- it's a hand-verification aid, not meant
                                for 5000-instruction dumps */

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target; /* real target for BRANCH; used at retire time to
                           redirect fetch -- see reservation_station.h */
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

/* Per-program-index result timestamps, for the final status table.
 * static: at MAX_INSTR=200000 these are ~3.2MB combined, too big for the
 * stack as locals. */
static int t_issue[MAX_INSTR], t_exec_start[MAX_INSTR], t_exec_complete[MAX_INSTR], t_writeback[MAX_INSTR];

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <trace_file> [cdb_width] [issue_width] [rs_scale]\n", argv[0]);
        return 1;
    }
    int cdb_width  = (argc >= 3) ? atoi(argv[2]) : 1;
    int issue_width = (argc >= 4) ? atoi(argv[3]) : 1;
    int rs_scale   = (argc >= 5) ? atoi(argv[4]) : 1;

    load_trace(argv[1]);
    if (prog_len == 0) { fprintf(stderr, "empty trace\n"); return 1; }

    tomasulo_state_t st;
    tomasulo_init(&st, rs_scale, cdb_width, issue_width);

    int fetch_pc = 0;   /* next static instruction to fetch/issue -- dynamic,
                            redirected by resolved branches, same convention
                            as sim_inorder.c's fetch_pc */
    long cycle = 0;
    long completed = 0;

    /* Stall-cycle breakdown, so a slow run is attributable rather than
     * just "IPC is low": which resource was the binding constraint. */
    long issue_stall_structural[RS_GROUP_NUM] = {0};
    long issue_stall_branch = 0;
    long cdb_contention_cycles = 0; /* more producers ready than cdb_width this cycle */
    long cdb_idle_cycles = 0;       /* no producer had a result ready this cycle */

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

        /* ---- 1. RETIRE (no CDB): STORE/BRANCH, dst_reg < 0 ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < st.rs_count[g]; i++) {
                rs_entry_t *e = &st.stations[g][i];
                if (e->busy && e->result_ready && e->dst_reg < 0) {
                    e->writeback_cycle = (int)cycle;
                    t_writeback[e->program_index] = (int)cycle;
                    completed++;

                    if (e->op == OP_BRANCH) {
                        instr_t *bins = &prog[e->program_index];
                        int taken = resolve_branch_taken(bins->src1);
                        fetch_pc = taken ? bins->branch_target : (e->program_index + 1);
                        st.pending_branch_tag = 0; /* resolved -- issue may resume */
                    }

                    e->busy = 0;
                    e->result_ready = 0;
                }
            }
        }

        /* ---- 2. WRITEBACK: up to cdb_width oldest ready producers ---- */
        {
            int ready_count = 0;
            for (int g = 0; g < RS_GROUP_NUM; g++)
                for (int i = 0; i < st.rs_count[g]; i++)
                    if (st.stations[g][i].busy && st.stations[g][i].result_ready) ready_count++;

            int broadcasts = 0;
            for (int round = 0; round < st.cdb_width; round++) {
                int chosen_group = -1, chosen_idx = -1, chosen_age = -1;
                for (int g = 0; g < RS_GROUP_NUM; g++) {
                    for (int i = 0; i < st.rs_count[g]; i++) {
                        rs_entry_t *e = &st.stations[g][i];
                        if (e->busy && e->result_ready) {
                            if (chosen_group == -1 || e->program_index < chosen_age) {
                                chosen_group = g; chosen_idx = i; chosen_age = e->program_index;
                            }
                        }
                    }
                }
                if (chosen_group == -1) break; /* nothing left ready this cycle */

                rs_entry_t *e = &st.stations[chosen_group][chosen_idx];
                int tag = e->tag;
                int value = e->result_value;

                /* forward to every station waiting on this tag */
                for (int g = 0; g < RS_GROUP_NUM; g++) {
                    for (int i = 0; i < st.rs_count[g]; i++) {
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
                broadcasts++;
            }
            if (broadcasts == 0) cdb_idle_cycles++;
            else if (ready_count > broadcasts) cdb_contention_cycles++;
        }

        /* ---- 3. EXECUTE: tick every currently-executing station ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < st.rs_count[g]; i++) {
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

        /* ---- 4. EXEC-START: operands ready, not yet executing ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < st.rs_count[g]; i++) {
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

        /* ---- 5. ISSUE: up to issue_width, strictly in program order ---- */
        for (int w = 0; w < st.issue_width; w++) {
            if (st.pending_branch_tag != 0) { issue_stall_branch++; break; }
            if (fetch_pc < 0 || fetch_pc >= prog_len) break; /* nothing to fetch */

            instr_t *ins = &prog[fetch_pc];
            rs_group_t g = rs_group_for_op(ins->cls);
            int idx = rs_find_free(&st, g);
            if (idx < 0) { issue_stall_structural[g]++; break; } /* structural hazard */

            rs_entry_t *e = &st.stations[g][idx];
            memset(e, 0, sizeof(*e));
            e->busy = 1;
            e->op = ins->cls;
            e->dst_reg = ins->dst;
            e->tag = st.next_tag++;
            e->program_index = fetch_pc;
            e->issue_cycle = (int)cycle;
            t_issue[fetch_pc] = (int)cycle;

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

            if (ins->cls == OP_BRANCH) {
                /* No speculation: issue stalls behind this branch (phase 1
                 * resolves it and redirects fetch_pc) instead of guessing. */
                st.pending_branch_tag = e->tag;
                fetch_pc++;
                break;
            }
            fetch_pc++;
        }
    }

    if (prog_len <= STATUS_TABLE_MAX) {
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
        printf("\n");
    }

    printf("=== summary ===\n");
    printf("trace: %s\n", argv[1]);
    printf("config: cdb_width=%d issue_width=%d rs_scale=%d\n", st.cdb_width, st.issue_width, rs_scale < 1 ? 1 : rs_scale);
    printf("total cycles: %ld\n", cycle);
    printf("instructions: %d\n", prog_len);
    printf("IPC: %.4f\n", (double)prog_len / (double)cycle);
    printf("issue stalls (branch unresolved): %ld\n", issue_stall_branch);
    {
        static const char *group_name[RS_GROUP_NUM] = {"ALU", "MULDIV", "LOAD", "STORE", "BRANCH"};
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            printf("issue stalls (RS_%s full): %ld\n", group_name[g], issue_stall_structural[g]);
        }
    }
    printf("CDB contention cycles (more results ready than CDB width): %ld\n", cdb_contention_cycles);
    printf("CDB idle cycles (no result ready): %ld\n", cdb_idle_cycles);

    return 0;
}
