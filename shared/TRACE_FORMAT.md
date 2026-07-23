# Instruction Trace Format

This document defines the synthetic instruction trace format used by
`gen_trace.c` and consumed by the in-order baseline simulator and,
later, the Tomasulo + ROB simulator. Keeping this format stable across
both simulators is what makes IPC comparisons between them valid.

## File Format

Plain text, one instruction per line, space-separated fields:

```
<pc> <op_class> <dst> <src1> <src2> <branch_target_or_-1>
```

| Field              | Type   | Description                                                   |
|--------------------|--------|-----------------------------------------------------------------|
| `pc`               | int    | Program counter (instruction index, starts at 0, increments 1) |
| `op_class`         | string | One of: `ALU`, `LOAD`, `STORE`, `MUL`, `DIV`, `BRANCH`, `NOP`   |
| `dst`               | int    | Destination register number (0-31), or `-1` if none            |
| `src1`             | int    | Source register 1 (0-31), or `-1` if none                      |
| `src2`             | int    | Source register 2 (0-31), or `-1` if none                      |
| `branch_target`    | int    | Target PC if `op_class == BRANCH`, else `-1`                    |

### Example

```
0 ALU 3 1 2 -1
1 LOAD 4 3 -1 -1
2 ALU 5 4 4 -1
3 BRANCH -1 5 -1 7
4 ALU 6 1 1 -1
5 STORE -1 6 3 -1
6 MUL 7 6 6 -1
7 ALU 8 7 1 -1
```

## Op Classes and Semantics

- **ALU**: integer arithmetic/logic. Reads `src1`, `src2` (if present), writes `dst`.
- **LOAD**: memory read. Reads `src1` as base address register, writes `dst`.
- **STORE**: memory write. Reads `src1` (base) and `src2` (data). No `dst`.
- **MUL / DIV**: multi-cycle arithmetic. Reads `src1`, `src2`, writes `dst`.
- **BRANCH**: control flow. Reads `src1` as condition register. `dst` is
  always `-1`. `branch_target` gives the taken-path PC; fall-through is
  `pc + 1`. Outcome (taken/not-taken) is resolved by the simulator's branch
  resolution logic, not encoded in the trace itself.
- **NOP**: no operands, no effect. Used for padding/alignment in generated
  traces if needed.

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

## Compatibility Note (Tomasulo + ROB forward-look)

The Tomasulo + ROB simulator consumes this exact same trace format and
the exact same `latencies.h`. No trace-format changes are anticipated;
if any become necessary (e.g. encoding memory addresses for
disambiguation), they will be added as new optional trailing fields so
existing traces and the in-order simulator remain valid.
