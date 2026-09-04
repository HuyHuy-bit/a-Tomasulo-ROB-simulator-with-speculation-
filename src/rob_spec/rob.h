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
 *
 * Also holds the load/store queue: memory ops enter it in program order at
 * issue, a memory op's address is generated once its base register is
 * ready (not at issue), and a load may only execute once its ordering
 * against every older store is decided -- either by disambiguation (the
 * addresses provably differ) or by forwarding the store's data straight
 * out of the queue.
 */

#ifndef ROB_H
#define ROB_H

#include "reservation_station.h"
#include "predictors.h"

#define ROB_MAX_SIZE 256
#define LSQ_SIZE ROB_MAX_SIZE  /* memory ops are a subset of ROB entries, so this never fills */

/* Memory-ordering policy for loads, selected per run. */
#define MEM_INORDER      0  /* conservative: a load waits for every older store */
#define MEM_DISAMBIGUATE 1  /* a load passes older stores it provably does not alias */

/* Why a load could not start executing this cycle. */
#define LOAD_GO         0
#define LOAD_WAIT_ORDER 1  /* MEM_INORDER: an older store is still unresolved */
#define LOAD_WAIT_ADDR  2  /* an older store's address is not generated yet */
#define LOAD_WAIT_DATA  3  /* an older store aliases and its data is not in the queue yet */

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
    int busy;
    int tag;             /* same monotonic tag as this instruction's RS/ROB entry */
    int program_index;
    int is_store;
    int addr;            /* from the trace; -1 means "not modeled", i.e. aliases everything */
    int addr_ready;      /* address generated (base register available) */
    int data_ready;      /* stores: data operand present in the queue, so it can forward */
    int value;
} lsq_entry_t;

typedef struct {
    tomasulo_state_t core;
    rob_entry_t rob[ROB_MAX_SIZE];
    int rob_size;
    int rob_head;
    int rob_tail;
    int rob_used;
    lsq_entry_t lsq[LSQ_SIZE];
    tournament_predictor_t bp;
} rob_state_t;

static inline void rob_init(rob_state_t *s, int rs_scale, int cdb_width, int issue_width, int rob_size) {
    tomasulo_init(&s->core, rs_scale, cdb_width, issue_width);
    memset(s->rob, 0, sizeof(s->rob));
    if (rob_size < 2) rob_size = 2;
    if (rob_size > ROB_MAX_SIZE) rob_size = ROB_MAX_SIZE;
    s->rob_size = rob_size;
    s->rob_head = s->rob_tail = s->rob_used = 0;
    memset(s->lsq, 0, sizeof(s->lsq));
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

    for (int i = 0; i < LSQ_SIZE; i++)
        if (s->lsq[i].busy && s->lsq[i].tag > branch_tag) s->lsq[i].busy = 0;

    for (int r = 0; r < NUM_REGS; r++) {
        if (s->core.register_status[r] <= branch_tag) continue;
        int old = branch->checkpoint[r];
        s->core.register_status[r] = (old && rob_find(s, old)) ? old : 0;
    }
}

/* ---------------- load/store queue ---------------- */

/* ponytail: linear scans over LSQ_SIZE entries. Real hardware uses an
 * address CAM; at a 256-entry window this is not worth the machinery. */
static inline lsq_entry_t *lsq_alloc(rob_state_t *s, int tag, int program_index,
                                     int is_store, int addr, int value) {
    for (int i = 0; i < LSQ_SIZE; i++) {
        lsq_entry_t *m = &s->lsq[i];
        if (m->busy) continue;
        m->busy = 1; m->tag = tag; m->program_index = program_index;
        m->is_store = is_store; m->addr = addr; m->value = value;
        m->addr_ready = 0; m->data_ready = 0;
        return m;
    }
    return NULL;
}

static inline lsq_entry_t *lsq_find(rob_state_t *s, int tag) {
    for (int i = 0; i < LSQ_SIZE; i++)
        if (s->lsq[i].busy && s->lsq[i].tag == tag) return &s->lsq[i];
    return NULL;
}

static inline void lsq_free(rob_state_t *s, int tag) {
    lsq_entry_t *m = lsq_find(s, tag);
    if (m) m->busy = 0;
}

/* A -1 address is unknown, so it must be assumed to alias. */
static inline int lsq_addr_match(int a, int b) { return a < 0 || b < 0 || a == b; }

/* Decides whether a load may execute now, and where its data comes from:
 * the youngest older store that aliases it, else memory. */
static inline int lsq_load_may_start(rob_state_t *s, lsq_entry_t *ld, int mem_mode,
                                     int *value, int *forwarded) {
    lsq_entry_t *src = NULL;
    for (int i = 0; i < LSQ_SIZE; i++) {
        lsq_entry_t *m = &s->lsq[i];
        if (!m->busy || !m->is_store || m->tag > ld->tag) continue;
        if (mem_mode == MEM_INORDER) {
            if (!m->addr_ready || !m->data_ready) return LOAD_WAIT_ORDER;
        } else if (!m->addr_ready) {
            return LOAD_WAIT_ADDR;
        }
        if (!lsq_addr_match(m->addr, ld->addr)) continue;
        if (!m->data_ready) return LOAD_WAIT_DATA;
        if (!src || m->tag > src->tag) src = m;
    }
    *forwarded = (src != NULL);
    *value = src ? src->value : 0;
    return LOAD_GO;
}

static inline void rob_commit_advance(rob_state_t *s) {
    s->rob[s->rob_head].busy = 0;
    s->rob_head = (s->rob_head + 1) % s->rob_size;
    s->rob_used--;
}

#endif /* ROB_H */
