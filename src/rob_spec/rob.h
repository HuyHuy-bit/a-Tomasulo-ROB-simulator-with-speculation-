/*
 * rob.h
 *
 * Reorder buffer built on top of src/tomasulo/reservation_station.h.
 * Adds in-order commit and branch speculation (tournament predictor
 * from src/branch_predict/predictors.h) on top of the existing RS/CDB
 * machinery. Register renaming now points at ROB slots instead of
 * committing at CDB time; a mispredicted branch is recovered by
 * restoring a register-map checkpoint taken at that branch's issue and
 * discarding every RS/ROB entry issued after it.
 */

#ifndef ROB_H
#define ROB_H

#include "reservation_station.h"
#include "predictors.h"

#define ROB_MAX_SIZE 256

typedef struct {
    int busy;
    int tag;
    int program_index;
    int dst_reg;
    int ready;
    int is_branch;
    int predicted_taken;
    int checkpoint[NUM_REGS];
} rob_entry_t;

typedef struct {
    tomasulo_state_t core;
    rob_entry_t rob[ROB_MAX_SIZE];
    int rob_size;
    int rob_head;
    int rob_tail;
    int rob_used;
    tournament_predictor_t bp;
} rob_state_t;

static inline void rob_init(rob_state_t *s, int rs_scale, int cdb_width, int issue_width, int rob_size) {
    tomasulo_init(&s->core, rs_scale, cdb_width, issue_width);
    memset(s->rob, 0, sizeof(s->rob));
    if (rob_size < 2) rob_size = 2;
    if (rob_size > ROB_MAX_SIZE) rob_size = ROB_MAX_SIZE;
    s->rob_size = rob_size;
    s->rob_head = s->rob_tail = s->rob_used = 0;
    tournament_init(&s->bp);
}

static inline int rob_full(rob_state_t *s) { return s->rob_used >= s->rob_size; }

static inline int rob_alloc(rob_state_t *s, int tag, int program_index, int dst_reg,
                             int is_branch, int predicted_taken) {
    int slot = s->rob_tail;
    rob_entry_t *r = &s->rob[slot];
    r->busy = 1;
    r->tag = tag;
    r->program_index = program_index;
    r->dst_reg = dst_reg;
    r->ready = 0;
    r->is_branch = is_branch;
    r->predicted_taken = predicted_taken;
    if (is_branch) memcpy(r->checkpoint, s->core.register_status, sizeof(r->checkpoint));
    s->rob_tail = (s->rob_tail + 1) % s->rob_size;
    s->rob_used++;
    return slot;
}

static inline rob_entry_t *rob_find(rob_state_t *s, int tag) {
    int idx = s->rob_head;
    for (int n = 0; n < s->rob_used; n++) {
        if (s->rob[idx].busy && s->rob[idx].tag == tag) return &s->rob[idx];
        idx = (idx + 1) % s->rob_size;
    }
    return NULL;
}

/* Discards every RS/ROB entry younger than branch (tag > branch->tag)
 * and restores the register map to how it looked right before the
 * branch issued. Tags are globally monotonic, so "younger" is just a
 * tag comparison regardless of which RS group or ROB slot holds it.
 *
 * A checkpoint tag is only reinstated if it is STILL in flight. Between
 * the checkpoint and the squash a producer may have committed and freed
 * its ROB slot, and reinstating that dead tag would leave a consumer
 * waiting forever on a broadcast that already happened -- the register
 * file holds the committed value, so the correct mapping is 0. */
static inline void rob_squash_after(rob_state_t *s, rob_entry_t *branch) {
    int branch_tag = branch->tag;

    for (int g = 0; g < RS_GROUP_NUM; g++)
        for (int i = 0; i < s->core.rs_count[g]; i++)
            if (s->core.stations[g][i].busy && s->core.stations[g][i].tag > branch_tag)
                s->core.stations[g][i].busy = 0;

    int idx = s->rob_head;
    int kept = 0;
    for (int n = 0; n < s->rob_used; n++) {
        if (s->rob[idx].tag <= branch_tag) kept++;
        else s->rob[idx].busy = 0;
        idx = (idx + 1) % s->rob_size;
    }
    s->rob_used = kept;
    s->rob_tail = (s->rob_head + kept) % s->rob_size;

    for (int r = 0; r < NUM_REGS; r++) {
        if (s->core.register_status[r] <= branch_tag) continue;
        int old = branch->checkpoint[r];
        s->core.register_status[r] = (old && rob_find(s, old)) ? old : 0;
    }
}

static inline void rob_commit_advance(rob_state_t *s) {
    s->rob[s->rob_head].busy = 0;
    s->rob_head = (s->rob_head + 1) % s->rob_size;
    s->rob_used--;
}

#endif /* ROB_H */
