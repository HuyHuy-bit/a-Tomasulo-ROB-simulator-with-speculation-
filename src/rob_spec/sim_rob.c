/*
 * sim_rob.c
 *
 * Tomasulo + reorder buffer: speculates past branches using the
 * tournament predictor (src/branch_predict/predictors.h), executes
 * out of order same as src/tomasulo/sim_tomasulo.c, but commits
 * strictly in program order through the ROB (src/rob_spec/rob.h).
 * A misprediction, detected when the branch itself resolves, squashes
 * every younger RS/ROB entry and restores the pre-branch register map.
 *
 * Per-cycle phases: RETIRE (no CDB; resolves branches, may squash) ->
 * WRITEBACK (CDB, writes into the ROB, not the register map) ->
 * EXECUTE -> EXEC-START -> COMMIT (in-order, from ROB head) -> ISSUE
 * (predicts and speculates past branches instead of stalling).
 *
 * Usage:
 *   sim_rob <trace_file> [cdb_width] [issue_width] [rs_scale] [rob_size]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "latencies.h"
#include "branch_resolve.h"
#include "rob.h"

#define MAX_INSTR 200000
#define STATUS_TABLE_MAX 64

typedef struct {
    int pc;
    op_class_t cls;
    int dst, src1, src2;
    int branch_target;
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
            fprintf(stderr, "trace too large for sim_rob (max %d)\n", MAX_INSTR);
            exit(1);
        }
        op_class_t cls;
        if (!op_class_from_name(op_str, &cls)) {
            fprintf(stderr, "unknown op class '%s' at pc=%d\n", op_str, pc);
            exit(1);
        }
        if (cls == OP_CALL || cls == OP_RETURN) {
            fprintf(stderr, "sim_rob does not model CALL/RETURN -- pc=%d\n", pc);
            exit(1);
        }
        instr_t *ins = &prog[prog_len++];
        ins->pc = pc; ins->cls = cls;
        ins->dst = dst; ins->src1 = src1; ins->src2 = src2;
        ins->branch_target = target;
    }
    fclose(f);
}

static int t_issue[MAX_INSTR], t_exec_start[MAX_INSTR], t_exec_complete[MAX_INSTR];
static int t_writeback[MAX_INSTR], t_commit[MAX_INSTR];

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <trace_file> [cdb_width] [issue_width] [rs_scale] [rob_size]\n", argv[0]);
        return 1;
    }
    int cdb_width   = (argc >= 3) ? atoi(argv[2]) : 1;
    int issue_width = (argc >= 4) ? atoi(argv[3]) : 1;
    int rs_scale    = (argc >= 5) ? atoi(argv[4]) : 1;
    int rob_size    = (argc >= 6) ? atoi(argv[5]) : 16;

    load_trace(argv[1]);
    if (prog_len == 0) { fprintf(stderr, "empty trace\n"); return 1; }

    rob_state_t st;
    rob_init(&st, rs_scale, cdb_width, issue_width, rob_size);

    int fetch_pc = 0;
    int verify_pc = 0;
    long cycle = 0;
    long completed = 0;
    long branches_resolved = 0, mispredicts = 0, squashes = 0;

    long issue_stall_structural[RS_GROUP_NUM] = {0};
    long issue_stall_rob_full = 0;
    long cdb_contention_cycles = 0;
    long cdb_idle_cycles = 0;

    for (int i = 0; i < prog_len; i++) {
        t_issue[i] = t_exec_start[i] = t_exec_complete[i] = t_writeback[i] = t_commit[i] = -1;
    }

    long watchdog = 400L * prog_len + 2000;

    while (completed < prog_len) {
        cycle++;
        if (cycle > watchdog) {
            fprintf(stderr, "watchdog: simulation not converging, aborting\n");
            return 1;
        }

        /* ---- RETIRE (no CDB): STORE/BRANCH, dst_reg < 0 ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < st.core.rs_count[g]; i++) {
                rs_entry_t *e = &st.core.stations[g][i];
                if (!(e->busy && e->result_ready && e->dst_reg < 0)) continue;

                t_writeback[e->program_index] = (int)cycle;
                rob_entry_t *r = rob_find(&st, e->tag);

                if (e->op == OP_BRANCH) {
                    instr_t *bins = &prog[e->program_index];
                    int actual = resolve_branch_taken(bins->src1);
                    tournament_update(&st.bp, bins->pc, actual);
                    branches_resolved++;

                    if (actual != r->predicted_taken) {
                        mispredicts++;
                        squashes++;
                        rob_squash_after(&st, r);
                        fetch_pc = actual ? bins->branch_target : (e->program_index + 1);
                    }
                }

                if (r) r->ready = 1;
                e->busy = 0;
                e->result_ready = 0;
            }
        }

        /* ---- WRITEBACK: up to cdb_width oldest ready producers ---- */
        {
            int ready_count = 0;
            for (int g = 0; g < RS_GROUP_NUM; g++)
                for (int i = 0; i < st.core.rs_count[g]; i++)
                    if (st.core.stations[g][i].busy && st.core.stations[g][i].result_ready) ready_count++;

            int broadcasts = 0;
            for (int round = 0; round < st.core.cdb_width; round++) {
                int chosen_group = -1, chosen_idx = -1, chosen_age = -1;
                for (int g = 0; g < RS_GROUP_NUM; g++) {
                    for (int i = 0; i < st.core.rs_count[g]; i++) {
                        rs_entry_t *e = &st.core.stations[g][i];
                        if (e->busy && e->result_ready &&
                            (chosen_group == -1 || e->program_index < chosen_age)) {
                            chosen_group = g; chosen_idx = i; chosen_age = e->program_index;
                        }
                    }
                }
                if (chosen_group == -1) break;

                rs_entry_t *e = &st.core.stations[chosen_group][chosen_idx];
                int tag = e->tag;
                int value = e->result_value;

                for (int g = 0; g < RS_GROUP_NUM; g++) {
                    for (int i = 0; i < st.core.rs_count[g]; i++) {
                        rs_entry_t *w = &st.core.stations[g][i];
                        if (!w->busy) continue;
                        if (w->Qj == tag) { w->Qj = 0; w->Vj = value; }
                        if (w->Qk == tag) { w->Qk = 0; w->Vk = value; }
                    }
                }

                rob_entry_t *r = rob_find(&st, tag);
                if (r) r->ready = 1;
                t_writeback[e->program_index] = (int)cycle;

                e->busy = 0;
                e->result_ready = 0;
                broadcasts++;
            }
            if (broadcasts == 0) cdb_idle_cycles++;
            else if (ready_count > broadcasts) cdb_contention_cycles++;
        }

        /* ---- EXECUTE ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < st.core.rs_count[g]; i++) {
                rs_entry_t *e = &st.core.stations[g][i];
                if (e->busy && e->started_execute && !e->result_ready && e->remaining_cycles > 0) {
                    e->remaining_cycles--;
                    if (e->remaining_cycles == 0) {
                        e->result_ready = 1;
                        e->result_value = e->tag * 1000 + (int)cycle;
                        e->exec_complete_cycle = (int)cycle;
                        t_exec_complete[e->program_index] = (int)cycle;
                    }
                }
            }
        }

        /* ---- EXEC-START ---- */
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            for (int i = 0; i < st.core.rs_count[g]; i++) {
                rs_entry_t *e = &st.core.stations[g][i];
                if (e->busy && !e->started_execute && e->Qj == 0 && e->Qk == 0) {
                    e->started_execute = 1;
                    e->remaining_cycles = OP_LATENCY[e->op];
                    e->exec_start_cycle = (int)cycle;
                    t_exec_start[e->program_index] = (int)cycle;
                    if (e->remaining_cycles == 0) {
                        e->result_ready = 1;
                        e->result_value = e->tag * 1000 + (int)cycle;
                        e->exec_complete_cycle = (int)cycle;
                        t_exec_complete[e->program_index] = (int)cycle;
                    }
                }
            }
        }

        /* ---- COMMIT: in-order, from ROB head, unbounded width ---- */
        while (st.rob_used > 0 && st.rob[st.rob_head].busy && st.rob[st.rob_head].ready) {
            rob_entry_t *r = &st.rob[st.rob_head];

            /* Speculation is only correct if what actually retires is the
             * non-speculative stream. verify_pc walks ground truth
             * independently; any squash/checkpoint bug diverges here. */
            assert(r->program_index == verify_pc);
            instr_t *vins = &prog[verify_pc];
            verify_pc = (vins->cls == OP_BRANCH && resolve_branch_taken(vins->src1))
                        ? vins->branch_target : verify_pc + 1;

            if (r->dst_reg >= 0 && st.core.register_status[r->dst_reg] == r->tag) {
                st.core.register_status[r->dst_reg] = 0;
            }
            t_commit[r->program_index] = (int)cycle;
            completed++;
            rob_commit_advance(&st);
        }

        /* ---- ISSUE: up to issue_width, predicting past branches ---- */
        for (int w = 0; w < st.core.issue_width; w++) {
            if (fetch_pc < 0 || fetch_pc >= prog_len) break;
            if (rob_full(&st)) { issue_stall_rob_full++; break; }

            instr_t *ins = &prog[fetch_pc];
            rs_group_t g = rs_group_for_op(ins->cls);
            int idx = rs_find_free(&st.core, g);
            if (idx < 0) { issue_stall_structural[g]++; break; }

            int is_branch = (ins->cls == OP_BRANCH);
            int predicted_taken = is_branch ? tournament_predict(&st.bp, ins->pc) : 0;
            int tag = st.core.next_tag++;

            rs_entry_t *e = &st.core.stations[g][idx];
            memset(e, 0, sizeof(*e));
            e->busy = 1;
            e->op = ins->cls;
            e->dst_reg = ins->dst;
            e->tag = tag;
            e->program_index = fetch_pc;
            e->issue_cycle = (int)cycle;
            t_issue[fetch_pc] = (int)cycle;

            if (ins->src1 >= 0) {
                int producer = st.core.register_status[ins->src1];
                rob_entry_t *pr = producer ? rob_find(&st, producer) : NULL;
                if (producer == 0 || (pr && pr->ready)) { e->Qj = 0; e->Vj = ins->src1; }
                else { e->Qj = producer; }
            } else { e->Qj = 0; e->Vj = 0; }
            if (ins->src2 >= 0) {
                int producer = st.core.register_status[ins->src2];
                rob_entry_t *pr = producer ? rob_find(&st, producer) : NULL;
                if (producer == 0 || (pr && pr->ready)) { e->Qk = 0; e->Vk = ins->src2; }
                else { e->Qk = producer; }
            } else { e->Qk = 0; e->Vk = 0; }

            if (ins->dst >= 0) st.core.register_status[ins->dst] = tag;

            rob_alloc(&st, tag, fetch_pc, ins->dst, is_branch, predicted_taken);

            fetch_pc = is_branch ? (predicted_taken ? ins->branch_target : fetch_pc + 1) : fetch_pc + 1;
        }
    }

    if (prog_len <= STATUS_TABLE_MAX) {
        printf("=== sim_rob: instruction status table ===\n");
        printf("trace: %s (%d instructions)\n\n", argv[1], prog_len);
        printf("%-4s %-8s %-12s %6s %6s %6s %6s %6s\n",
               "pc", "op", "dst,s1,s2", "Issue", "ExecSt", "ExecCp", "WriteB", "Commit");
        for (int i = 0; i < prog_len; i++) {
            instr_t *ins = &prog[i];
            char operands[24];
            snprintf(operands, sizeof(operands), "r%d,r%d,r%d", ins->dst, ins->src1, ins->src2);
            printf("%-4d %-8s %-12s %6d %6d %6d %6d %6d\n",
                   ins->pc, op_class_name(ins->cls), operands,
                   t_issue[i], t_exec_start[i], t_exec_complete[i], t_writeback[i], t_commit[i]);
        }
        printf("\n");
    }

    printf("=== summary ===\n");
    printf("trace: %s\n", argv[1]);
    printf("config: cdb_width=%d issue_width=%d rs_scale=%d rob_size=%d\n",
           st.core.cdb_width, st.core.issue_width, rs_scale < 1 ? 1 : rs_scale, st.rob_size);
    printf("total cycles: %ld\n", cycle);
    printf("instructions: %d\n", prog_len);
    printf("IPC: %.4f\n", (double)prog_len / (double)cycle);
    if (branches_resolved > 0) {
        printf("branches resolved: %ld  mispredicts: %ld  (%.2f%%)  squashes: %ld\n",
               branches_resolved, mispredicts, 100.0 * mispredicts / branches_resolved, squashes);
    }
    {
        static const char *group_name[RS_GROUP_NUM] = {"ALU", "MULDIV", "LOAD", "STORE", "BRANCH"};
        for (int g = 0; g < RS_GROUP_NUM; g++) {
            printf("issue stalls (RS_%s full): %ld\n", group_name[g], issue_stall_structural[g]);
        }
    }
    printf("issue stalls (ROB full): %ld\n", issue_stall_rob_full);
    printf("CDB contention cycles: %ld\n", cdb_contention_cycles);
    printf("CDB idle cycles: %ld\n", cdb_idle_cycles);

    return 0;
}
