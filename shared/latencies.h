/*
 * latencies.h
 *
 * Shared execution-latency table for all op classes, used by BOTH the
 * in-order baseline simulator and the Tomasulo + ROB simulator. Do not
 * fork or duplicate this file — include it directly from both, so IPC
 * numbers between the two simulators remain comparable.
 *
 * Latency = number of cycles the instruction occupies its functional
 * unit's EXECUTE stage (i.e. cycles beyond the standard 1-cycle base).
 * A latency of 1 means the instruction completes execute in a single
 * cycle with no extra stalling beyond normal pipeline flow.
 */

#ifndef LATENCIES_H
#define LATENCIES_H

#include <string.h>

typedef enum {
    OP_ALU,
    OP_LOAD,
    OP_STORE,
    OP_MUL,
    OP_DIV,
    OP_BRANCH,
    OP_CALL,     /* unconditional jump-and-link; pushes return addr onto RAS */
    OP_RETURN,   /* unconditional jump to address popped from RAS */
    OP_NOP,
    OP_NUM_CLASSES  /* keep last */
} op_class_t;

/* Cycle latency per op class. Index with op_class_t. */
static const int OP_LATENCY[OP_NUM_CLASSES] = {
    [OP_ALU]    = 1,
    [OP_LOAD]   = 2,   /* models a fast L1 hit */
    [OP_STORE]  = 1,   /* store completes execute in 1 cyc (write buffer) */
    [OP_MUL]    = 3,
    [OP_DIV]    = 10,
    [OP_BRANCH] = 1,
    [OP_CALL]   = 1,
    [OP_RETURN] = 1,
    [OP_NOP]    = 1,
};

/* String <-> op_class_t helpers, shared so the trace parser in both
 * simulators stays in sync. */
static inline const char *op_class_name(op_class_t c) {
    switch (c) {
        case OP_ALU:    return "ALU";
        case OP_LOAD:   return "LOAD";
        case OP_STORE:  return "STORE";
        case OP_MUL:    return "MUL";
        case OP_DIV:    return "DIV";
        case OP_BRANCH: return "BRANCH";
        case OP_CALL:   return "CALL";
        case OP_RETURN: return "RETURN";
        case OP_NOP:    return "NOP";
        default:        return "UNKNOWN";
    }
}

static inline int op_class_from_name(const char *s, op_class_t *out) {
    if (!strcmp(s, "ALU"))    { *out = OP_ALU;    return 1; }
    if (!strcmp(s, "LOAD"))   { *out = OP_LOAD;   return 1; }
    if (!strcmp(s, "STORE"))  { *out = OP_STORE;  return 1; }
    if (!strcmp(s, "MUL"))    { *out = OP_MUL;    return 1; }
    if (!strcmp(s, "DIV"))    { *out = OP_DIV;    return 1; }
    if (!strcmp(s, "BRANCH")) { *out = OP_BRANCH; return 1; }
    if (!strcmp(s, "CALL"))   { *out = OP_CALL;   return 1; }
    if (!strcmp(s, "RETURN")) { *out = OP_RETURN; return 1; }
    if (!strcmp(s, "NOP"))    { *out = OP_NOP;    return 1; }
    return 0;
}

#endif /* LATENCIES_H */
