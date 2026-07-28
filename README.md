# A Tomasulo + ROB Simulator with Speculation

A cycle-accurate simulator project exploring out-of-order execution:
starting from an in-order scalar baseline, adding branch prediction,
then building up Tomasulo's algorithm with register renaming, and
finally a reorder buffer with full speculative execution driven by a
tournament branch predictor.

Reference: Hennessy & Patterson, *Computer Architecture: A Quantitative
Approach*, Chapter 3.

## Structure

```
shared/             Canonical latencies.h, TRACE_FORMAT.md, and
                     branch_resolve.h, reused by every simulator stage
                     below so results stay comparable across the whole
                     project.
src/inorder/         In-order scalar 5-stage pipeline baseline. DONE.
src/branch_predict/  Local, global (gshare), and tournament branch
                     predictors + BTB + RAS. DONE.
src/tomasulo/        Tomasulo's algorithm: reservation stations,
                     register status table, CDB. DONE.
src/rob_spec/        Reorder buffer + speculative execution, built on
                     top of tomasulo/, integrating the tournament
                     predictor from branch_predict/. Not started.
traces/              Generated synthetic instruction traces.
docs/                Design notes and write-ups.
```

## Status

- **In-order baseline** — built, validated. 5-stage pipeline (IF/ID/EX/
  MEM/WB) with forwarding, load-use stalls, structural stalls for
  multi-cycle EX ops (single EX unit), predict-not-taken branch
  resolution. `make run` builds it, generates traces at several RAW
  dependency densities, and reports IPC.

- **Branch prediction** — built, validated. Local, gshare (global), and
  tournament direction predictors; BTB target cache; RAS. `make run-bp`
  builds and runs four benchmark types:
  - *loop-periodic* (`gen_trace_loops.c`) — branch outcome depends on
    dynamic visit count (classic loop-exit pattern), not a static field.
    Each loop set now also repeats `outer_iters` times (default 30) via
    an outer wrap branch, so every branch actually accumulates enough
    visits to train its predictor table — without that repeat, each of
    the 200 branches only fires 3–10 times in the whole program and
    every predictor is still cold when the trace ends. (An earlier
    version of this benchmark had exactly that bug: gshare measured
    ~77% mispredicts, worse than always-predicting-not-taken, purely
    from never training — not from any real weakness in gshare itself.)
  - *correlated* (`gen_trace_correlated.c`, new) — the actual textbook
    case for a global predictor: groups of independent leader branches
    followed by a follower branch whose outcome is a pure function of
    the *preceding branches'* actual outcomes (`if (a) …; if (b) …;
    if (a && b) …`). A follower's own history is near-random, so local
    cannot learn it; gshare's global history register has exactly the
    leaders' outcomes sitting in its low bits, so it can. Measured:
    global ~13% mispredicts vs. local's ~38%. The loop-periodic
    benchmark above cannot show this — each of its branches depends only
    on its own visit count, with zero cross-branch correlation, so local
    is structurally favored there and global has nothing to win on.
  - *call/return* (`gen_trace_calls.c`) — RAS benchmark. RAS achieves
    ~0% misprediction vs. a naive BTB-only predictor's ~98%, since a
    single `RETURN` instruction is reached from many call sites with
    genuinely different correct targets.
  - *plain dependency-density* (`gen_trace.c`, reused from the in-order
    baseline) — included for reference, but branch behavior there is a
    static function of `src1` and is NOT affected by `dep_percent` at
    all, so these traces don't meaningfully differentiate predictors.
    Documented as a known limitation rather than hidden.

  `make check` runs `test_predictors` — a small assert-based regression
  guard that feeds each predictor a synthetic per-PC-repeating stream and
  a synthetic globally-correlated stream directly, and fails if local/
  global ever swap which one wins on either.

- **Tomasulo (renaming only, no ROB)** — built, validated. Reservation
  stations grouped by functional unit (ALU/MUL-DIV/LOAD/STORE/BRANCH),
  a register status table implementing tag-based renaming, and CDB
  result broadcast (configurable width, default 1) with
  oldest-instruction-first arbitration. Issue width, CDB width, and
  RS-count scaling are all optional CLI args (see below), defaulting to
  1× so the original single-issue/single-CDB behavior is unchanged.
  `make run-tomasulo` runs the canonical 6-instruction demo
  (`src/tomasulo/tomasulo_demo.txt`) and prints a hand-verifiable
  instruction-status table (Issue / Exec Start / Exec Complete / Write
  Result per instruction). The demo is constructed to exercise, and was
  hand-verified against, all three core mechanics: a RAW chain
  (LOAD -> MUL -> DIV), a WAW hazard on `r6` correctly resolved by
  renaming (a later ALU instruction reuses `r6` and writes it back
  *before* the original MUL producer does, and the DIV waiting on the
  original MUL value correctly ignores the newer write), and
  out-of-order completion (instructions finish in program order
  0,2,4,1,5,3 -- not issue order). `make check` diffs this demo's output
  against a checked-in golden file (`tomasulo_demo.expected`) so future
  changes can't silently break it.

  Does not speculate past branches: issuing a BRANCH stalls further
  issue until it retires, at which point fetch is redirected to the
  real taken/not-taken target from `shared/branch_resolve.h` -- the same
  ground truth `sim_inorder.c` uses, so both simulators run the same
  dynamic instruction stream and their IPC numbers are directly
  comparable. Real speculation (predict, execute past unresolved
  branches, squash on misprediction) is Week 8's ROB.

  Two throughput bugs were also fixed here: STORE and BRANCH results
  (which have no destination register) previously still consumed a CDB
  broadcast slot for a value nobody was waiting on -- about a quarter of
  CDB bandwidth on a typical instruction mix -- and now retire directly
  without touching the CDB. And the simulator previously capped traces
  at 1024 instructions, so it had never actually been run against the
  5000-instruction benchmark traces at all.

  `make compare` runs `sim_inorder` and `sim_tomasulo` side by side over
  the dependency-density traces. At default 1-wide config, Tomasulo
  beats in-order at every density (e.g. dep10: IPC 0.79 vs 0.57; dep90:
  IPC 0.69 vs 0.51 -- the gap narrows as RAW density rises, since
  there's less independent work for Tomasulo to reorder around). Widening
  to `sim_tomasulo <trace> 2 2 2` (2-wide CDB/issue, 2x RS counts) pushes
  IPC past 1.0 (e.g. dep50: 0.74 -> 1.39), confirming from the printed
  stall-cycle breakdown that the single CDB was the binding constraint.

- **ROB + speculation** — not started. This is the project's end goal:
  a full OOO engine, whiteboard-traceable, measured against the
  in-order baseline's IPC.

## Build & Run

```bash
make run                       # build, generate traces, run in-order sim
make run NUM_INSTR=20000       # larger traces
make run-bp                    # build & run branch predictor benchmarks
make run-tomasulo              # build & run Tomasulo demo (6-instr status table)
make compare                   # sim_inorder vs sim_tomasulo IPC, side by side
make check                     # predictor regression asserts + Tomasulo golden-file diff

# sim_tomasulo also takes optional width/scale args (all default to 1):
src/tomasulo/sim_tomasulo traces/trace_dep50.txt <cdb_width> <issue_width> <rs_scale>
```

## Design Principle

`shared/latencies.h` and `shared/TRACE_FORMAT.md` are the single source
of truth for op-class latencies and trace encoding. Every simulator
added to this project must include them directly rather than
forking/copying — this is what keeps IPC numbers comparable once the
Tomasulo and ROB simulators exist alongside the in-order baseline.
