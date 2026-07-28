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
  builds and runs three benchmark types:
  - *loop-periodic* (`gen_trace_loops.c`) — the primary direction-
    predictor benchmark. Branch outcome depends on dynamic visit count
    (classic loop-exit pattern), not a static field, so local/global/
    tournament actually differ. Result: local far outperforms global
    (aliasing across many independent loops sharing one GHR-indexed
    table), and tournament correctly tracks local rather than dragging
    global's failure along.
  - *call/return* (`gen_trace_calls.c`) — RAS benchmark. RAS achieves
    ~0% misprediction vs. a naive BTB-only predictor's ~98%, since a
    single `RETURN` instruction is reached from many call sites with
    genuinely different correct targets.
  - *plain dependency-density* (`gen_trace.c`, reused from the in-order
    baseline) — included for reference, but branch behavior there is a
    static function of `src1` and is NOT affected by `dep_percent` at
    all, so these traces don't meaningfully differentiate predictors.
    Documented as a known limitation rather than hidden.

- **Tomasulo (renaming only, no ROB)** — built, validated. Reservation
  stations grouped by functional unit (ALU/MUL-DIV/LOAD/STORE/BRANCH),
  a register status table implementing tag-based renaming, and
  single-CDB result broadcast with oldest-instruction-first
  arbitration. Issues strictly in program order (one per cycle,
  structural-hazard-limited by RS availability); does not speculate
  past branches -- that's Week 8's job. `make run-tomasulo` runs the
  canonical 6-instruction demo (`src/tomasulo/tomasulo_demo.txt`) and
  prints a hand-verifiable instruction-status table (Issue / Exec Start
  / Exec Complete / Write Result per instruction). The demo is
  constructed to exercise, and was hand-verified against, all three
  core mechanics: a RAW chain (LOAD -> MUL -> DIV), a WAW hazard on `r6`
  correctly resolved by renaming (a later ALU instruction reuses `r6`
  and writes it back *before* the original MUL producer does, and the
  DIV waiting on the original MUL value correctly ignores the newer
  write), and out-of-order completion (instructions finish in program
  order 0,2,4,1,5,3 -- not issue order).

- **ROB + speculation** — not started. This is the project's end goal:
  a full OOO engine, whiteboard-traceable, measured against the
  in-order baseline's IPC.

## Build & Run

```bash
make run                       # build, generate traces, run in-order sim
make run NUM_INSTR=20000       # larger traces
make run-bp                    # build & run branch predictor benchmarks
make run-tomasulo              # build & run Tomasulo demo (6-instr status table)
```

## Design Principle

`shared/latencies.h` and `shared/TRACE_FORMAT.md` are the single source
of truth for op-class latencies and trace encoding. Every simulator
added to this project must include them directly rather than
forking/copying — this is what keeps IPC numbers comparable once the
Tomasulo and ROB simulators exist alongside the in-order baseline.
