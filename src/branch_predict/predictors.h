/*
 * predictors.h
 *
 * Branch/target predictor implementations for evaluation against the
 * in-order baseline's ground-truth branch resolution (shared/branch_
 * resolve.h). All predictors here are direction predictors (local,
 * gshare, tournament) plus two target predictors (BTB, RAS).
 *
 * Design mirrors standard textbook implementations (Hennessy & Patterson
 * Ch. 3 / McFarling 1993):
 *
 *   - LOCAL: a per-branch-PC history register indexes a per-branch
 *     pattern table (2-bit saturating counters). Captures per-branch
 *     repeating patterns (e.g. "taken 7 times, not-taken once").
 *
 *   - GSHARE (global): a single global history register (GHR) of the
 *     last N branch outcomes, XORed with the branch PC, indexes a
 *     shared pattern table of 2-bit counters. Captures cross-branch
 *     correlation.
 *
 *   - TOURNAMENT: a meta-predictor table (indexed by PC) of 2-bit
 *     counters that learns, per branch, whether LOCAL or GSHARE has
 *     been more accurate recently, and selects that predictor's
 *     direction prediction.
 *
 *   - BTB: direct-mapped tag/target cache indexed by PC. Used to
 *     predict the target address of taken branches (and, in this
 *     project, is compared against RAS for RETURN target prediction to
 *     show why RAS is necessary).
 *
 *   - RAS: fixed-depth return address stack. Push on CALL, pop-and-
 *     predict on RETURN.
 *
 * All tables are sized as compile-time constants; sizes are chosen to
 * be small enough to show realistic aliasing effects, not just achieve
 * near-100% accuracy trivially.
 */

#ifndef PREDICTORS_H
#define PREDICTORS_H

#include <stdint.h>
#include <string.h>

/* ---------- 2-bit saturating counter helpers ---------- */
/* 0,1 = predict not-taken (strongly/weakly); 2,3 = predict taken (weakly/strongly) */
static inline int ctr_predict_taken(uint8_t ctr) { return ctr >= 2; }
static inline void ctr_update(uint8_t *ctr, int taken) {
    if (taken) { if (*ctr < 3) (*ctr)++; }
    else       { if (*ctr > 0) (*ctr)--; }
}

/* ================= LOCAL PREDICTOR ================= */
#define LOCAL_PHT_BITS 10
#define LOCAL_PHT_SIZE (1 << LOCAL_PHT_BITS)
#define LOCAL_PHT_MASK (LOCAL_PHT_SIZE - 1)
#define LOCAL_HIST_BITS 8   /* per-branch history register width */
#define LOCAL_HIST_MASK ((1 << LOCAL_HIST_BITS) - 1)

typedef struct {
    uint16_t bht[LOCAL_PHT_SIZE];   /* per-PC local history register, indexed by pc hash */
    uint8_t  pht[LOCAL_PHT_SIZE];   /* pattern table, indexed by that history */
} local_predictor_t;

static inline void local_init(local_predictor_t *p) {
    memset(p, 0, sizeof(*p));
    /* Weakly TAKEN, not weakly not-taken: a cold 2-bit counter is a pure
     * guess either way, and every benchmark trace in this project is
     * taken-majority (loop bodies, if-chains), so this removes a
     * systematic cold-start penalty rather than introducing a bias. */
    for (int i = 0; i < LOCAL_PHT_SIZE; i++) p->pht[i] = 2;
}

static inline int local_index_bht(int pc) { return pc & LOCAL_PHT_MASK; }

static inline int local_predict(local_predictor_t *p, int pc) {
    int bht_idx = local_index_bht(pc);
    int hist = p->bht[bht_idx] & LOCAL_HIST_MASK;
    return ctr_predict_taken(p->pht[hist]);
}

static inline void local_update(local_predictor_t *p, int pc, int taken) {
    int bht_idx = local_index_bht(pc);
    int hist = p->bht[bht_idx] & LOCAL_HIST_MASK;
    ctr_update(&p->pht[hist], taken);
    p->bht[bht_idx] = ((p->bht[bht_idx] << 1) | (taken ? 1 : 0)) & LOCAL_HIST_MASK;
}

/* ================= GSHARE (GLOBAL) PREDICTOR ================= */
/* GHR width and PHT size are independent knobs: a shorter history
 * converges faster (fewer distinct indices to train) while the table can
 * stay large enough to avoid destructive aliasing between unrelated PCs.
 * Previously these were the same constant, so history length could not
 * be tuned without also resizing (and re-training) the whole table. */
#define GLOBAL_HIST_BITS 10
#define GLOBAL_HIST_MASK ((1u << GLOBAL_HIST_BITS) - 1)
#define GLOBAL_PHT_BITS 12
#define GLOBAL_PHT_SIZE (1 << GLOBAL_PHT_BITS)
#define GLOBAL_PHT_MASK (GLOBAL_PHT_SIZE - 1)

typedef struct {
    uint32_t ghr;                    /* global history register (GLOBAL_HIST_BITS wide) */
    uint8_t  pht[GLOBAL_PHT_SIZE];   /* indexed by ghr XOR pc bits */
} global_predictor_t;

static inline void global_init(global_predictor_t *p) {
    memset(p, 0, sizeof(*p));
    for (int i = 0; i < GLOBAL_PHT_SIZE; i++) p->pht[i] = 2; /* weakly taken, see local_init */
}

static inline int global_index(global_predictor_t *p, int pc) {
    return (p->ghr ^ (uint32_t)pc) & GLOBAL_PHT_MASK;
}

static inline int global_predict(global_predictor_t *p, int pc) {
    return ctr_predict_taken(p->pht[global_index(p, pc)]);
}

static inline void global_update(global_predictor_t *p, int pc, int taken) {
    int idx = global_index(p, pc);
    ctr_update(&p->pht[idx], taken);
    p->ghr = ((p->ghr << 1) | (taken ? 1 : 0)) & GLOBAL_HIST_MASK;
}

/* ================= TOURNAMENT PREDICTOR ================= */
#define META_TABLE_SIZE (1 << 12)
#define META_TABLE_MASK (META_TABLE_SIZE - 1)

typedef struct {
    local_predictor_t local;
    global_predictor_t global;
    uint8_t meta[META_TABLE_SIZE]; /* 0,1 -> prefer local; 2,3 -> prefer global */
} tournament_predictor_t;

static inline void tournament_init(tournament_predictor_t *p) {
    local_init(&p->local);
    global_init(&p->global);
    for (int i = 0; i < META_TABLE_SIZE; i++) p->meta[i] = 1; /* weak preference: local */
}

static inline int tournament_index_meta(int pc) { return pc & META_TABLE_MASK; }

static inline int tournament_predict(tournament_predictor_t *p, int pc) {
    int prefer_global = ctr_predict_taken(p->meta[tournament_index_meta(pc)]);
    return prefer_global ? global_predict(&p->global, pc)
                          : local_predict(&p->local, pc);
}

static inline void tournament_update(tournament_predictor_t *p, int pc, int taken) {
    int local_pred = local_predict(&p->local, pc);
    int global_pred = global_predict(&p->global, pc);

    /* Update meta-counter only when the two predictors disagree --
     * standard tournament-predictor training rule (McFarling 1993):
     * reward whichever one was right when they diverged. */
    if (local_pred != global_pred) {
        int meta_idx = tournament_index_meta(pc);
        int global_was_right = (global_pred == taken);
        ctr_update(&p->meta[meta_idx], global_was_right);
    }

    local_update(&p->local, pc, taken);
    global_update(&p->global, pc, taken);
}

/* ================= BTB (target cache) ================= */
#define BTB_SIZE 512
#define BTB_MASK (BTB_SIZE - 1)

typedef struct {
    int valid[BTB_SIZE];
    int tag[BTB_SIZE];     /* full pc, to detect aliasing */
    int target[BTB_SIZE];
} btb_t;

static inline void btb_init(btb_t *b) { memset(b, 0, sizeof(*b)); }

static inline int btb_index(int pc) { return pc & BTB_MASK; }

/* Returns predicted target, or -1 on a BTB miss (no entry / tag mismatch). */
static inline int btb_predict(btb_t *b, int pc) {
    int idx = btb_index(pc);
    if (b->valid[idx] && b->tag[idx] == pc) return b->target[idx];
    return -1;
}

static inline void btb_update(btb_t *b, int pc, int target) {
    int idx = btb_index(pc);
    b->valid[idx] = 1;
    b->tag[idx] = pc;
    b->target[idx] = target;
}

/* ================= RAS (return address stack) ================= */
#define RAS_DEPTH 8

typedef struct {
    int stack[RAS_DEPTH];
    int top; /* number of valid entries, 0..RAS_DEPTH */
    long overflow_count;  /* pushes that had to evict the oldest entry */
    long underflow_count; /* pops attempted on an empty stack */
} ras_t;

static inline void ras_init(ras_t *r) { memset(r, 0, sizeof(*r)); }

static inline void ras_push(ras_t *r, int return_addr) {
    if (r->top == RAS_DEPTH) {
        /* overflow: evict oldest (shift down), lose that entry */
        r->overflow_count++;
        memmove(&r->stack[0], &r->stack[1], (RAS_DEPTH - 1) * sizeof(int));
        r->stack[RAS_DEPTH - 1] = return_addr;
    } else {
        r->stack[r->top++] = return_addr;
    }
}

/* Predicts the return target WITHOUT popping (predictor peeks at fetch
 * time, before the RETURN's real outcome is known). */
static inline int ras_predict(ras_t *r) {
    if (r->top == 0) { r->underflow_count++; return -1; }
    return r->stack[r->top - 1];
}

/* Actually pops -- called once the RETURN has genuinely executed. */
static inline void ras_pop(ras_t *r) {
    if (r->top > 0) r->top--;
}

#endif /* PREDICTORS_H */
