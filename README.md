# A Tomasulo + ROB Simulator with Speculation

A cycle-accurate timing model of out-of-order execution, built up in
four stages: an in-order scalar baseline, branch prediction, Tomasulo's
algorithm with register renaming, and a reorder buffer with full
speculative execution driven by a tournament branch predictor. It models
timing and dependencies, not architectural values — it is a timing
model, not an emulator.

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
                     predictor from branch_predict/. DONE.
traces/              Generated synthetic traces with controlled
                     dependency density.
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
    Measured over 38,550 dynamic branches: 4.86% global, 11.53% local,
    4.03% tournament. Global wins here too — see the correction below.
  - *correlated* (`gen_trace_correlated.c`, new) — the actual textbook
    case for a global predictor: groups of independent leader branches
    followed by a follower branch whose outcome is a pure function of
    the *preceding branches'* actual outcomes (`if (a) …; if (b) …;
    if (a && b) …`). A follower's own history is near-random, so local
    cannot learn it; gshare's global history register has exactly the
    leaders' outcomes sitting in its low bits, so it can. Measured over
    24,030 dynamic branches: 12.67% global vs. 37.54% local — a 3.0x
    gap, and the largest local/global separation in the project.

    *Correction (an earlier version of this README got this wrong).*
    That earlier text claimed the loop-periodic benchmark structurally
    favors local and that global "has nothing to win" there. It is
    contradicted by the measurement: on loop-periodic, global mispredicts
    4.86% vs. local's 11.53% — global wins that benchmark too. The reason
    is that a loop body in `gen_trace_loops.c` contains no branches, so
    the low bits of the global history register hold that same branch's
    own recent outcomes: global history *subsumes* local history there,
    and gshare indexes 4096 entries by GHR XOR PC while local indexes
    1024 entries by history alone (the Alpha 21264 PAg arrangement). This
    is not table aliasing — PC-indexing local's pattern table makes it
    worse, 16.87% vs. 11.53%, not better. So the loop benchmark does not
    isolate a local-only advantage; the only stream in this project where
    local genuinely wins is the synthetic per-PC pattern asserted by
    `test_predictors`, which is why that check exists as a unit test on
    the predictors rather than as a claim about a trace.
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
  global ever swap which one wins on either. These are synthetic streams
  fed straight to the predictors, not traces: the per-PC stream is the
  one case where local wins, and it is deliberately contrived to be that
  case.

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
  the synthetic traces with controlled dependency density. At default 1-wide config, Tomasulo
  beats in-order at every density (e.g. dep10: IPC 0.79 vs 0.57; dep90:
  IPC 0.69 vs 0.51 -- the gap narrows as RAW density rises, since
  there's less independent work for Tomasulo to reorder around). Widening
  to `sim_tomasulo <trace> 2 2 2` (2-wide CDB/issue, 2x RS counts) pushes
  IPC past 1.0 (e.g. dep50: 0.74 -> 1.39), confirming from the printed
  stall-cycle breakdown that the single CDB was the binding constraint.

- **ROB + speculation** — built, validated. `src/rob_spec/` adds a
  reorder buffer and real speculation on top of the Tomasulo core it
  reuses directly (`reservation_station.h`) plus the tournament
  predictor it reuses directly (`predictors.h`) — no forked copies.
  Renaming now points at ROB slots, results write into the ROB rather
  than the register file, and commit is strictly in program order from
  the ROB head. A BRANCH no longer stalls issue: it is predicted and
  execution runs past it speculatively. When the branch resolves and the
  prediction was wrong, every younger RS/ROB entry is discarded and the
  register map is rolled back from a checkpoint taken at that branch's
  issue. `make run-rob` runs the 6-instruction demo; because that demo
  has no branches, its Issue/ExecSt/ExecCp/WriteB columns and IPC match
  `sim_tomasulo` exactly, with an added Commit column showing in-order
  retirement lagging out-of-order writeback.

  Correctness is enforced by an assertion in the commit path: an
  independent walker recomputes the non-speculative instruction stream
  from `shared/branch_resolve.h`, and every committed instruction must
  match it. Any checkpoint, squash, or rename bug diverges immediately
  rather than silently producing a plausible-but-wrong IPC. `make check`
  runs this across four configurations (`1 1 1 4` through `4 4 4 64`),
  which is what caught the three real bugs found while building it:
  restoring a checkpoint could resurrect a tag that had already
  committed and freed its ROB slot; a consumer issued between a
  producer's writeback and its commit would wait forever for a CDB
  broadcast that had already happened; and squashes had to rebuild the
  ROB before recomputing the register map, not after.

  `make compare` now reports all three engines. In-order → Tomasulo →
  ROB is monotonic at every dependency density (dep10: 0.57 → 0.79 →
  0.85; dep90: 0.51 → 0.69 → 0.75). Speculation's win is smaller than
  renaming's here because these traces are only ~12% branches and the
  tournament predictor already hits ~95% on them, so there is not much
  branch stall left to remove. Widening the machine is where the ROB
  pays off — `sim_rob <trace> 4 4 4 64` reaches IPC 2.12 on dep50 vs
  0.80 at 1-wide, since in-order commit is what makes a wide window
  safe to keep full.

## Build & Run

```bash
make run                       # build, generate traces, run in-order sim
make run NUM_INSTR=20000       # larger traces
make run-bp                    # build & run branch predictor benchmarks
make run-tomasulo              # build & run Tomasulo demo (6-instr status table)
make run-rob                   # build & run ROB demo (adds in-order Commit column)
make compare                   # in-order vs Tomasulo vs ROB IPC, side by side
make check                     # predictor asserts + Tomasulo golden file + ROB speculation check

# sim_tomasulo takes optional width/scale args (all default to 1):
src/tomasulo/sim_tomasulo traces/trace_dep50.txt <cdb_width> <issue_width> <rs_scale>

# sim_rob takes the same plus ROB size (default 16):
src/rob_spec/sim_rob traces/trace_dep50.txt <cdb_width> <issue_width> <rs_scale> <rob_size>
src/rob_spec/sim_rob traces/trace_dep50.txt 4 4 4 64    # wide OOO: IPC 2.12
```

## Design Principle

`shared/latencies.h` and `shared/TRACE_FORMAT.md` are the single source
of truth for op-class latencies and trace encoding. Every simulator
added to this project must include them directly rather than
forking/copying — this is what keeps IPC numbers comparable once the
Tomasulo and ROB simulators exist alongside the in-order baseline.
