# Tomasulo + ROB Simulator with Speculation

A cycle-accurate C simulator that shows how a processor evolves from a
five-stage in-order pipeline into a speculative, out-of-order machine. The
project implements Tomasulo scheduling, register renaming, dynamic branch
prediction, in-order retirement through a reorder buffer, and load/store
disambiguation.

The simulator models instruction timing and dependencies rather than
architectural values. Its purpose is to make the performance impact of each
microarchitectural feature measurable and directly comparable.

![IPC comparison across the three execution engines](docs/ipc.png)

## Results

On the generated trace with 50% RAW dependency density:

| Configuration | IPC | Improvement |
| --- | ---: | ---: |
| 1-wide in-order baseline | 0.53 | — |
| 1-wide Tomasulo + ROB | 0.81 | **1.53x** over baseline |
| 4-wide Tomasulo + ROB | 1.97 | **2.4x** over 1-wide ROB |
| 4-wide ROB without memory disambiguation | 1.66 | — |

Memory disambiguation contributes **18.7%** of the 4-wide result by allowing
loads to pass older stores that provably access different addresses. On the
low-dependency trace, it improves IPC by **28.3%** (2.34 to 3.01).

Run `make compare` to reproduce the three-engine comparison or `make plot` to
regenerate the chart from live simulator runs.

## What I Built

### In-order baseline

A scalar IF/ID/EX/MEM/WB pipeline with forwarding, load-use stalls,
multi-cycle execution-unit stalls, and predict-not-taken branch handling. This
provides the performance baseline used by every later stage.

### Branch prediction

Local, gshare, and tournament direction predictors, plus a branch target
buffer and return address stack. Dedicated traces exercise loop behavior,
cross-branch correlation, and call/return prediction.

The correlated benchmark demonstrates the value of global history: gshare
records a **12.67%** misprediction rate versus **37.54%** for the local
predictor. On the call/return benchmark, the return address stack reduces
misprediction from approximately **98%** with a BTB alone to approximately
**0%**.

### Tomasulo scheduling

Reservation stations and a register-status table provide dynamic scheduling
and tag-based register renaming. Functional units are separated by operation
class, while a configurable common data bus uses oldest-instruction-first
arbitration. Issue width, CDB width, and reservation-station capacity can all
be scaled from the command line.

### Reorder buffer and speculation

The ROB preserves precise, in-order retirement while instructions execute and
complete out of order. Branches no longer block issue: the simulator predicts
their direction, checkpoints the rename map, and squashes younger work on a
misprediction. Results are written to ROB entries and become architectural
only at commit.

### Load/store queue

The load/store queue models address dependencies, conservative ordering,
memory disambiguation, and store-to-load forwarding. Stores update memory only
when they commit. Loads may bypass non-aliasing stores or forward from the
youngest matching older store.

## Correctness

Performance numbers are guarded by invariants rather than accepted because
they look plausible:

- An independent non-speculative walker computes the expected dynamic
  instruction stream. Every committed ROB instruction must match it.
- Every load records the value received during execution and checks it against
  architectural memory when it commits.
- A hand-verifiable Tomasulo program covers a RAW chain, a WAW hazard resolved
  by renaming, and out-of-order completion. Its timing table is checked against
  a golden file.
- A targeted load/store program forces forwarding between aliased stores and a
  load blocked by an unresolved store address.
- Predictor tests verify the expected behavior of local and global history on
  purpose-built streams.

These checks caught three speculation bugs that produced believable—but
incorrect—IPC results. See [Three Bugs That Made the Simulator Look
Faster](docs/three-bugs.md) for the debugging write-up.

## Architecture

```text
shared/             Canonical latencies, trace format, and branch resolution
src/inorder/         Five-stage in-order reference pipeline
src/branch_predict/  Predictors, BTB, RAS, tests, and benchmark generators
src/tomasulo/        Reservation stations, renaming, and CDB scheduling
src/rob_spec/        ROB, speculation, recovery, and load/store queue
traces/              Synthetic traces with controlled dependency density
tools/               IPC plotting script
docs/                Results chart and debugging notes
```

Shared latency and trace definitions keep all engines on the same workload and
make their IPC results comparable.

## Build and Run

Requirements: a C11 compiler, GNU Make, and Python 3 with Matplotlib for plots.

```bash
make compare         # build and compare in-order, Tomasulo, and ROB IPC
make check           # run predictor, scheduling, speculation, and LSQ checks
make run-bp          # run the branch-prediction benchmarks
make run-tomasulo    # print the six-instruction Tomasulo timing table
make run-rob         # print the same demo with in-order commit timing
make plot            # regenerate docs/ipc.png
```

The out-of-order simulators also accept configurable machine widths:

```bash
# <cdb_width> <issue_width> <rs_scale> <rob_size> <mem_mode>
src/rob_spec/sim_rob traces/trace_dep50.txt 4 4 4 64 1
```

`mem_mode=1` enables memory disambiguation and forwarding; `mem_mode=0` makes
each load wait for all older stores.

## Scope

This is a timing model, not an ISA emulator. It focuses on pipeline scheduling,
dependency handling, speculation, recovery, and memory ordering. The design is
based on the concepts in Hennessy and Patterson's *Computer Architecture: A
Quantitative Approach*, Chapter 3.
