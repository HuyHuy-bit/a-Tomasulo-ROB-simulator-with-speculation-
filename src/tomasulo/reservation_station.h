/*
 * reservation_station.h
 *
 * Core data structures for the Tomasulo simulator (no ROB -- that's
 * Week 8 / src/rob_spec/). See shared/latencies.h for per-op-class
 * cycle counts (reused unchanged) and shared/TRACE_FORMAT.md for the
 * instruction encoding.
 *
 * Scope note: this simulator issues instructions strictly in PROGRAM
 * ORDER (one per cycle, structural-hazard-limited by RS availability)
 * and does NOT speculate past branches -- it just occupies a branch
 * reservation station and resolves the branch like any other
 * instruction, without redirecting fetch or flushing anything. Real
 * speculation (predict, execute past unresolved branches, squash on
 * misprediction) is exactly what Week 8's ROB adds. This keeps Week 7
 * focused on its actual subject: reservation stations, tag-based
 * renaming, and CDB arbitration.
 *
 * Reservation stations are grouped by functional unit type. Each group
 * has a fixed count of stations (the structural resource constraint at
 * issue time); once an instruction is issued into a station with both
 * operands ready, execution starts immediately -- there's no separate
 * "functional unit" contention modeled beyond the RS count itself and
 * the single shared CDB used for broadcasting results (only one
 * instruction may write its result back per cycle, arbitrated
 * oldest-instruction-first when several finish around the same time).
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

typedef struct {
    rs_entry_t stations[RS_GROUP_NUM][8]; /* 8 >= max(RS_GROUP_COUNT), fixed upper bound */
    int register_status[NUM_REGS];        /* 0 = register file has the current value;
                                              nonzero = tag of the RS that will produce it */
    int next_tag;
} tomasulo_state_t;

static inline void tomasulo_init(tomasulo_state_t *s) {
    memset(s, 0, sizeof(*s));
    s->next_tag = 1; /* tag 0 is reserved to mean "no producer / ready" */
}

/* Finds a free station in the given group, or -1 if none available
 * (structural hazard -- issue must stall). */
static inline int rs_find_free(tomasulo_state_t *s, rs_group_t g) {
    for (int i = 0; i < RS_GROUP_COUNT[g]; i++) {
        if (!s->stations[g][i].busy) return i;
    }
    return -1;
}

#endif /* RESERVATION_STATION_H */
