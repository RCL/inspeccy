---
name: inspeccy-speed-optimizing
description: Measure and reduce how long ZX Spectrum or Spectrum Next code takes against the frame, using Inspeccy span statistics. Use when an effect, interrupt handler or main loop must fit a frame or a cycle budget, when asked how much frame time something uses, or to check that a speed change paid off; not for crashes or wrong output.
---

Speed work on these machines is budget work: a routine has to finish inside one
frame (or a known part of it), every frame, including its worst one. Measure
first, change one thing, measure again with the same run. Do not estimate cycle
counts by reading code when the emulator can count them.

Locate the project's Inspeccy executable, the built image and its SLD file as
the other Inspeccy skills describe. Run `inspeccy --capabilities` and check for
`span_stats_version`; an older executable needs the trace-based fallback in
[the recipes](references/spans.md).

## Choose the spans

A span is the cycle count between two program locations. Pick them from the
program's structure, not from where the slow code is guessed to be:

- The whole interrupt handler, from its first instruction to the instruction
  that begins its exit. This is the figure that must stay under the frame.
- Each stage inside it that has a clear start and end (the visual's step, the
  music player), so the worst frame can be attributed.
- One turn of the main loop, as a span with only a `start`: the period between
  visits. It includes the interrupts taken during the turn.

Up to 16 spans fit in one run, so measure the whole and its parts together.
Give a span its own `budget_cycles` when its limit is not the frame, for
example a routine that may use a third of it.

## Run it

Run long enough to cover every state the program has: a full loop of a demo,
every effect, the frames where one part hands over to the next. Worst frames
are rare and sit at transitions. Start from a snapshot taken after loading when
loading is slow, and keep the command so the same run can be repeated after
each change. Use the machine the program is for; contention and the frame
length are part of the answer and are on by default.

For an isolated routine regression, use native batch `call` followed by
`expect` on `last_cycles`, and save a `let` baseline for missed interrupts.
This needs `batch_assertions_version`; the recipes show both. Use native
`checkpoint`/`capture` steps to retain selected states and images without a
separate dump or symbol parser.

Read, in this order:

1. `max` and `max_percent` against the budget, and `over_budget`. This is
   whether it fits.
2. `missed` in the result line. Compare it with the count from a run that
   stops when the program proper starts: tape loaders run with interrupts off
   and lose them, which is not the program's fault. A count that grows
   afterwards means interrupts were lost.
3. `median` and `p95`. A median far below the maximum means a few bad frames,
   and the cure is in what those frames do. A median near the maximum means the
   routine is uniformly too slow.
4. `reentered` and `open_at_end`. Either can mean the span's end is not on the
   path taken, so the figures do not describe what was intended.

## Find the cause

Narrow by measurement. Split the slow span into stages and rerun. For a rare
worst frame, the report's `worst.start_cycle` says when it began: rerun with
`--cycles` set just below it and `--dump-out`, then resume that dump for a short
stretch with a trace, a coverage map or a pixel-accurate capture to see what the
program was doing. [The recipes](references/spans.md) have the commands.

## What the figures mean

- A span is wall time between two instruction boundaries. It includes interrupt
  handlers, DMA and contention that fall inside it, and excludes the interrupt
  acceptance before a handler's first instruction (19 T in IM 2).
- A handler that runs with interrupts disabled and overruns the frame loses the
  next interrupt; `missed` shows it. Code that overruns with interrupts enabled
  loses nothing: the next interrupt is taken on time and the unfinished work is
  merely late. Only a span shows that case.
- The budget defaults to the frame interrupt period when each span closed, so
  it follows a turbo change. Faster CPU modes change the cycle count of a
  frame, not its duration.
- These are emulator figures. Inspeccy's contention and interrupt timing are
  modelled, not measured from the board, and code that reads or writes screen
  memory during the display is the most sensitive to the difference. Do not
  declare a routine safe at 99% of the frame. Say what margin remains and let
  the user decide; a few percent is thin.

## Changing the code

Follow the project's own conventions and build. Prefer the change that removes
work from the worst frame over one that speeds up the average. Size and speed
trade against each other; when the program has a size limit, check it after
every speed change. Report the before and after figures for the same run, the
remaining margin, and anything that was not measured (other machines, real
hardware, parts of the program the run did not reach).
