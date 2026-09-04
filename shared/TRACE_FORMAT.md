# Instruction Trace Format

This document defines the synthetic instruction trace format used by
`gen_trace.c` and consumed by the in-order baseline simulator and,
later, the Tomasulo + ROB simulator. Keeping this format stable across
both simulators is what makes IPC comparisons between them valid.

## File Format

Plain text, one instruction per line, space-separated fields:

```
<pc> <op_class> <dst> <src1> <src2> <target_or_addr_or_-1>
```

| Field              | Type   | Description                                                   |
|--------------------|--------|-----------------------------------------------------------------|
| `pc`               | int    | Program counter (instruction index, starts at 0, increments 1) |
| `op_class`         | string | One of: `ALU`, `LOAD`, `STORE`, `MUL`, `DIV`, `BRANCH`, `CALL`, `RETURN`, `NOP` |
| `dst`               | int    | Destination register number (0-31), or `-1` if none            |
| `src1`             | int    | Source register 1 (0-31), or `-1` if none                      |
| `src2`             | int    | Source register 2 (0-31), or `-1` if none                      |
| `target_or_addr`   | int    | Target PC if `op_class` is `BRANCH`/`CALL`; data address if `LOAD`/`STORE`; `-1` otherwise |

### Example

```
0 ALU 3 1 2 -1
1 LOAD 4 3 -1 12
2 ALU 5 4 4 -1
3 BRANCH -1 5 -1 7
4 ALU 6 1 1 -1
5 STORE -1 6 3 12
6 MUL 7 6 6 -1
7 ALU 8 7 1 -1
```

## Op Classes and Semantics

- **ALU**: integer arithmetic/logic. Reads `src1`, `src2` (if present), writes `dst`.
- **LOAD**: memory read. Reads `src1` as base address register, writes `dst`.
  The last field holds the data address it reads. A simulator that models
  memory ordering learns that address only once the base register is
  available (address generation), not at issue.
- **STORE**: memory write. Reads `src1` (base) and `src2` (data). No `dst`.
  The last field holds the data address it writes. Address and data become
  available independently: the address needs only `src1`, the data needs
  `src2`, which is what creates the ambiguity window a load/store queue
  has to resolve.
- **MUL / DIV**: multi-cycle arithmetic. Reads `src1`, `src2`, writes `dst`.
- **BRANCH**: control flow. Reads `src1` as condition register. `dst` is
  always `-1`. `branch_target` gives the taken-path PC; fall-through is
  `pc + 1`. Outcome (taken/not-taken) is resolved by the simulator's branch
  resolution logic, not encoded in the trace itself.
- **CALL**: unconditional jump-and-link, used for RAS (return address
  stack) testing. `branch_target` gives the callee's entry PC (always
  taken -- there is no "not taken" case, unlike `BRANCH`). The consuming
  simulator pushes `pc + 1` onto its RAS when it executes a `CALL`.
  `dst`, `src1`, `src2` are all `-1`.
- **RETURN**: unconditional jump back to the caller, used for RAS
  testing. `branch_target` is always `-1` in the trace -- the actual
  target is *not* known statically; it's whatever the consuming
  simulator's RAS has on top when the `RETURN` executes (pushed there by
  the matching `CALL`). This is intentional: RAS prediction quality is
  judged by how often a predictor's *guess* at the return address
  matches what the RAS (ground truth) actually pops. `dst`, `src1`,
  `src2` are all `-1`.
- **NOP**: no operands, no effect. Used for padding/alignment in generated
  traces if needed.

Traces containing `CALL`/`RETURN` are produced by a separate generator
(`gen_trace_calls.c` in `src/branch_predict/`) built specifically to
emit properly nested call/return sequences, since a valid `RETURN`
requires a real call stack discipline (each function body executes
exactly one `RETURN`, and calls may nest). The main dependency-density
traces (from `gen_trace.c` in `src/inorder/`) never contain `CALL` or
`RETURN` -- they're pure straight-line-with-branches traces, and the
in-order baseline simulator is not expected to execute `CALL`/`RETURN`.

## Register Conventions

- 32 general-purpose integer registers, numbered 0-31.
- Register 0 is a normal read/write register in this synthetic model (no
  hardwired-zero convention, unlike RV32I) — kept simple since this trace
  format is not tied to a real ISA.
- `-1` in any register field means "not used by this instruction."

## Dependency Encoding

RAW (read-after-write) hazards are created naturally by `gen_trace.c`
reusing a recently-written `dst` register as a `src1`/`src2` in a
subsequent instruction. The generator's `dep_percent` knob controls how
often this happens (see `gen_trace.c` docs). The trace format itself has
no explicit dependency markers — dependencies are *discovered* by the
simulator via register number matching, exactly as real hardware would.

## Latencies

Per-op-class execution latency (in cycles) is **not** stored in the trace.
It lives in `latencies.h`, shared by both the in-order simulator and the
Tomasulo + ROB simulator. This keeps the trace format latency-agnostic —
the same trace can be replayed under different latency assumptions
without regenerating it.

## Memory Addresses

`LOAD`/`STORE` addresses reuse the existing last field rather than adding
a seventh one, so every simulator's six-field parser stays valid. The
in-order, branch-predictor, and Tomasulo simulators read that field only
for `BRANCH`/`CALL`, so they ignore it on memory ops; only `sim_rob`'s
load/store queue reads it. A `-1` there means "address not modeled", and
the load/store queue treats such an op as aliasing everything (the safe
assumption) — which is why the hand-written `tomasulo_demo.txt` still
runs unchanged.

Addresses are drawn from a 64-entry working set by `gen_trace.c`, with
30% of loads deliberately targeting a recently stored address, so that
disambiguation and store-to-load forwarding actually get exercised.
