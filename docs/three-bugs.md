# Three speculation bugs found by an in-commit assertion

The ROB simulator (`src/rob_spec/`) does not trust its own output. Every
instruction that commits is checked, in the commit path, against an
independent walk of the non-speculative instruction stream:

```c
/* src/rob_spec/sim_rob.c, COMMIT phase */
assert(r->program_index == verify_pc);
instr_t *vins = &prog[verify_pc];
verify_pc = (vins->cls == OP_BRANCH && resolve_branch_taken(vins->src1))
            ? vins->branch_target : verify_pc + 1;
```

`verify_pc` walks the same ground truth (`shared/branch_resolve.h`) the
in-order baseline executes, so anything the speculative machinery gets
wrong — a bad checkpoint, a squash that keeps too much or too little, a
rename pointing at a dead tag — surfaces as a committed instruction that
is not the one that should have retired. A second guard sits beside it: a
watchdog that aborts a run which stops making progress.

This matters because the failure mode of a timing model is not a crash.
It is a plausible IPC.

`make check` runs six configurations (`1 1 1 4 0` through `4 4 4 64 1`,
varying CDB width, issue width, RS scale, ROB size, and memory mode)
rather than one, because these bugs are configuration-dependent — the
measurements below show two of the three passing silently under some
configurations and failing under others.

Each section below reintroduces the bug into the current code and reports
what actually happens, over `traces/trace_dep{10,50,90}.txt` at three
configurations each (9 runs).

---

## Bug 1 — a checkpoint resurrected a tag that had already committed

A branch checkpoints the register map at issue, and a misprediction
restores it. But between the checkpoint and the squash, a producer named
in that checkpoint may have written back *and committed*, freeing its ROB
slot. Restoring the checkpoint verbatim reinstates a dead tag, so the next
consumer of that register waits for a broadcast that already happened.

**Fix** (`src/rob_spec/rob.h`) — reinstate a checkpoint tag only if it is
still in flight; otherwise the register file already holds the committed
value and the correct mapping is "no producer":

```c
int old = branch->checkpoint[r];
s->core.register_status[r] = (old && rob_find(s, old)) ? old : 0;
```

**Reintroduced** (`= old;` unconditionally): **7 of 9 runs abort** on the
watchdog. The two survivors — dep50 at 1-wide and dep90 at 2-wide — finish
and print an IPC. A single-configuration check would have had a 2-in-9
chance of calling this code correct.

---

## Bug 2 — a consumer waited for a broadcast that had already happened

With a ROB, a producer's result lands in the ROB at writeback and stays
there until commit. A consumer issued inside that window reads
`register_status[src]`, finds a nonzero tag, and waits on a CDB broadcast
that has already gone out.

**Fix** (`src/rob_spec/sim_rob.c`, ISSUE phase) — ask the ROB whether the
producer is already `ready`, and if so take the value directly:

```c
int producer = st.core.register_status[ins->src1];
rob_entry_t *pr = producer ? rob_find(&st, producer) : NULL;
if (producer == 0 || (pr && pr->ready)) { e->Qj = 0; e->Vj = ins->src1; }
else { e->Qj = producer; }
```

**Reintroduced** (drop the `pr->ready` test): **9 of 9 runs abort** on the
watchdog. This is the benign one — it cannot produce a wrong number,
only a hang.

---

## Bug 3 — the squash recomputed the register map against a stale ROB

`rob_squash_after()` discards every RS/ROB entry younger than the branch
*and* restores the register map. The map restore calls `rob_find()` to ask
"is this tag still in flight?", so it has to run against the post-squash
ROB, not the pre-squash one.

**Fix** — ordering: rebuild the ROB bookkeeping first, then recompute the
map against it.

**Reintroduced** (map loop moved before the rebuild): **0 of 9 runs fail.**
This is worth stating plainly rather than leaving out. The ordering is no
longer load-bearing, because the discard loop clears each squashed entry's
`busy` flag in the same pass, and `rob_find()` skips entries that are not
busy — so it cannot see squashed entries regardless of when it runs. The
ordering is now belt-and-braces, and the check as written would not catch
its removal.

---

## The same technique applied to memory ordering

The load/store queue is checked the same way: every load records the value
it received at execute time — forwarded from the store queue or read from
memory — and commit asserts it still equals architectural memory.

```c
if (vins->cls == OP_STORE) {
    if (vins->addr >= 0) mem[vins->addr] = r->program_index + 1;
    lsq_free(&st, r->tag);
} else if (vins->cls == OP_LOAD && vins->addr >= 0) {
    assert(load_value[r->program_index] == mem[vins->addr]);
}
```

An assertion is worth only what its inputs reach, and here the random
traces do not reach far enough. Two deliberate mutations of the queue —
forwarding from the *older* of two matching stores, and assuming a store
whose address is not yet generated does not alias — leave **all five
5,000-instruction traces passing at every configuration**, because two
stores to one address are rarely in flight together by chance.

`src/rob_spec/lsq_demo.txt` is 10 instructions built to force both cases:
two live stores to address 20 followed by a load, and a store whose
address waits on a 10-cycle DIV followed by a load to that address. Both
mutations abort on it immediately. It runs in `make check` in both memory
modes.

## What this generalizes to

1. Check the committed stream against an independent model, in the same
   commit path, on every run — not in a separate test that has to be
   remembered.
2. Run the check across configurations. Bug 1 passed 2 of 9.
3. Reintroduce each bug once the fix is in, and confirm the check fails.
   Bug 3 is only known to be unreachable because that was measured.
