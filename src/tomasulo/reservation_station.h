/*
 * reservation_station.h
 *
 * Core data structures for the Tomasulo simulator (no ROB -- that's
 * Week 8 / src/rob_spec/). See shared/latencies.h for per-op-class
 * cycle counts (reused unchanged) and shared/TRACE_FORMAT.md for the
 * instruction encoding.
 *
 * Scope note: this simulator does NOT speculate past branches -- a
 * BRANCH occupies its reservation station and resolves like any other
 * instruction, but ISSUE stalls behind it (no further instruction is
 * fetched) until it retires, at which point fetch is redirected to the
 * real outcome (taken/not-taken), exactly matching sim_inorder.c's
 * ground truth. This is "no speculation, but correct control flow" --
 * it costs a bubble per branch instead of guessing, which is precisely
 * the gap Week 8's ROB + branch predictor is there to close (predict,
 * execute past unresolved branches, squash on misprediction).
 *
 * Reservation stations are grouped by functional unit type. Each group
 * has a fixed count of stations (the structural resource constraint at
 * issue time, scaled by rs_scale -- see tomasulo_init); once an
 * instruction is issued into a station with both operands ready,
 * execution starts immediately -- there's no separate "functional unit"
 * contention modeled beyond the RS count itself and a CDB of
 * configurable width (cdb_width instructions may write results back per
 * cycle, arbitrated oldest-instruction-first when more are ready than
 * there is CDB bandwidth). issue_width instructions may be issued per
 * cycle, subject to RS availability and the branch stall above.
 */

#ifndef RESERVATION_STATION_H
#define RESERVATION_STATION_H

#include "latencies.h"
#include <string.h>

#define NUM_REGS 32

typedef enum {
    RS_GROUP_ALU,
    RS_GROUP_MULDIV,
    RS_GROUP_LOAD,
    RS_GROUP_STORE,
    RS_GROUP_BRANCH,
    RS_GROUP_NUM
} rs_group_t;

/* Station counts per group -- small on purpose, so a demo trace of a
 * handful of instructions can still show real structural contention
 * and stay whiteboard-sized. */
static const int RS_GROUP_COUNT[RS_GROUP_NUM] = {
    [RS_GROUP_ALU]    = 3,
    [RS_GROUP_MULDIV] = 2,
    [RS_GROUP_LOAD]   = 2,
    [RS_GROUP_STORE]  = 2,
    [RS_GROUP_BRANCH] = 2,
};

static inline rs_group_t rs_group_for_op(op_class_t cls) {
    switch (cls) {
        case OP_ALU:    return RS_GROUP_ALU;
        case OP_MUL:
        case OP_DIV:    return RS_GROUP_MULDIV;
        case OP_LOAD:   return RS_GROUP_LOAD;
        case OP_STORE:  return RS_GROUP_STORE;
        case OP_BRANCH: return RS_GROUP_BRANCH;
        default:        return RS_GROUP_ALU; /* NOP etc, harmless default */
    }
}

typedef struct {
    int busy;
    op_class_t op;
    int dst_reg;         /* -1 if this instruction writes no register (STORE/BRANCH) */
    int Vj, Vk;           /* operand "values" -- dummy scalars, timing/dependency is
                              what's under test here, not real arithmetic results */
    int Qj, Qk;           /* producer tag of each operand, 0 = ready (no pending producer) */
    int tag;              /* this station's own unique tag, used by others' Qj/Qk and CDB */
    int program_index;    /* position in program order, for age-based CDB arbitration
                              and for printing the status table in program order */

    int started_execute;
    int remaining_cycles;
    int result_ready;     /* execution finished, waiting for a CDB slot to broadcast */
    int result_value;

    /* Bookkeeping for the cycle-by-cycle status table dump. */
    int issue_cycle;
    int exec_start_cycle;
    int exec_complete_cycle;
    int writeback_cycle;
} rs_entry_t;

#define RS_MAX_PER_GROUP 32 /* upper bound per group once scaled by rs_scale
                                (default rs_scale=1 uses only the first
                                RS_GROUP_COUNT[g] of these, byte-identical
                                to the old fixed-size behavior) */

typedef struct {
    rs_entry_t stations[RS_GROUP_NUM][RS_MAX_PER_GROUP];
    int rs_count[RS_GROUP_NUM];            /* RS_GROUP_COUNT[g] * rs_scale, capped at RS_MAX_PER_GROUP */
    int register_status[NUM_REGS];        /* 0 = register file has the current value;
                                              nonzero = tag of the RS that will produce it */
    int next_tag;
    int cdb_width;                        /* result broadcasts per cycle */
    int issue_width;                      /* instructions issued per cycle */
    int pending_branch_tag;               /* nonzero => a branch is in flight;
                                              ISSUE stalls until it retires and
                                              clears this (no speculation) */
} tomasulo_state_t;

/* rs_scale/cdb_width/issue_width all default to 1 if < 1 is passed, which
 * reproduces the original fixed single-issue/single-CDB/RS_GROUP_COUNT
 * behavior exactly -- the hand-verified 6-instruction demo is run with
 * these defaults and its output is unaffected by this generalization. */
static inline void tomasulo_init(tomasulo_state_t *s, int rs_scale, int cdb_width, int issue_width) {
    memset(s, 0, sizeof(*s));
    s->next_tag = 1; /* tag 0 is reserved to mean "no producer / ready" */
    if (rs_scale < 1) rs_scale = 1;
    for (int g = 0; g < RS_GROUP_NUM; g++) {
        int c = RS_GROUP_COUNT[g] * rs_scale;
        if (c > RS_MAX_PER_GROUP) c = RS_MAX_PER_GROUP;
        s->rs_count[g] = c;
    }
    s->cdb_width = (cdb_width < 1) ? 1 : cdb_width;
    s->issue_width = (issue_width < 1) ? 1 : issue_width;
    s->pending_branch_tag = 0;
}

/* Finds a free station in the given group, or -1 if none available
 * (structural hazard -- issue must stall). */
static inline int rs_find_free(tomasulo_state_t *s, rs_group_t g) {
    for (int i = 0; i < s->rs_count[g]; i++) {
        if (!s->stations[g][i].busy) return i;
    }
    return -1;
}

#endif /* RESERVATION_STATION_H */
