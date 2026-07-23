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
shared/             Canonical latencies.h and TRACE_FORMAT.md, reused
                     by every simulator stage below so IPC comparisons
                     stay valid across the whole project.
src/inorder/         In-order scalar 5-stage pipeline baseline. DONE.
src/branch_predict/  Local, global (gshare), and tournament branch
                     predictors + BTB + RAS. Not started.
src/tomasulo/        Tomasulo's algorithm: reservation stations,
                     register status table, CDB. Not started.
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
- **Branch prediction** — not started.
- **Tomasulo (renaming only, no ROB)** — not started.
- **ROB + speculation** — not started. This is the project's end goal:
  a full OOO engine, whiteboard-traceable, measured against the
  in-order baseline's IPC.

## Build & Run

```bash
make run                       # build, generate traces, run in-order sim
make run NUM_INSTR=20000       # larger traces
```

## Design Principle

`shared/latencies.h` and `shared/TRACE_FORMAT.md` are the single source
of truth for op-class latencies and trace encoding. Every simulator
added to this project must include them directly rather than
forking/copying — this is what keeps IPC numbers comparable once the
Tomasulo and ROB simulators exist alongside the in-order baseline.
