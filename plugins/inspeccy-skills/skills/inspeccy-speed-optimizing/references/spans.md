# Span measurement recipes

Substitute the project's artifact paths, machine and ROMs. Check
`inspeccy --capabilities` for `span_stats_version` first.

## Configuration

```json
{"version":1,"spans":[
  {"name":"handler","start":{"symbol":"Interrupt"},"end":{"symbol":"InterruptDone"}},
  {"name":"step","start":{"symbol":"EffectStep"},"end":{"symbol":"InterruptDone"}},
  {"name":"main_turn","start":{"symbol":"MainLoop"}},
  {"name":"blit","start":{"pc":"$C853"},"end":{"pc":"$C91F"},"budget_cycles":20000}
]}
```

A location is a `symbol`, or a `pc` (number or `$hex` string) with an optional
8K physical `page` on a Next. Use the project's real labels; these names are
illustrative. `end` must be an instruction every path through the span reaches,
normally the first instruction of the common exit. A span without `end` is the
period between visits to `start`.

## Run

```text
inspeccy --tap output/program.tap --machine 48k --rom48 48.rom --sld code/program.sld --seconds 240 --span-stats spans.json --no-dump --no-bmp --no-status
```

Symbols from `--sld` are accepted without a build manifest; the report then
marks them unverified, so make sure the SLD is from the build being run. With a
NEX and a manifest, pass `--build-manifest` in place of `--sld`.

Each span prints one line to stderr:

```text
span handler: n=13765 min=227 median=28763 p95=46576 max=54700 (93.20% of 58688) over=0 worst_at_cycle=555247197
```

The JSON report (`spans.json.result.json`, or `--span-stats-out`) adds `mean`,
`total`, `median_percent`, `reentered`, `open_at_end`, the `worst` span's
`start_cycle` and `start_emulated_ns`, and how many samples the percentiles
cover. The compact figures are also in the status and batch reports under
`span_stats`.

## Lost interrupts

The result line carries `ints=N missed=M`. Loading and start-up code that runs
with interrupts disabled loses some, so find the baseline first: run only up to
the address where the program's steady state begins (after its own set-up, not
its entry point) and read `missed` there:

```text
inspeccy --tap output/program.tap --machine 48k --rom48 48.rom --seconds 600 --until-pc 0x8000 --no-dump --no-bmp --no-status
```

A longer run with the same `missed` lost nothing after that point.

With `batch_assertions_version`, make the baseline and check inside one plan
after loading has finished:

```json
{"version":1,"steps":[
  {"op":"let","name":"missed_before","value":{"metric":"missed_interrupts"}},
  {"op":"run","cycles":1000000},
  {"op":"expect","name":"no new missed frames","left":{"metric":"missed_interrupts"},"right":{"saved":"missed_before"}},
  {"op":"checkpoint","path":"states/measured.json"}
]}
```

For a routine with a known stack, entry mapping and return sentinel, put
`{"op":"expect","left":{"metric":"last_cycles"},"compare":"le","right":20000}`
after its bounded `call`. Choose the threshold from the actual budget. The
measurement includes the routine's RET and any intervening interrupts, but
not an injected CALL instruction. It is not a substitute for whole-frame
span measurements. Save a new baseline per repeat when checking deltas.

## Looking at the worst frame

`worst.start_cycle` is an absolute cycle count. Stop a little before it and
keep the state.

```text
inspeccy --tap /abs/output/program.tap --machine 48k --rom48 /abs/48.rom --cycles 555200000 --dump-out worst.json --no-bmp --no-status
```

Then resume for a frame or two. Budgets on a resume are relative to the dump.
Pick what the question needs:

```text
inspeccy --resume worst.json --sld code/program.sld --cycles 120000 --span-stats spans.json --no-dump --no-bmp --no-status
inspeccy --resume worst.json --cycles 120000 --trace-out-bin worst.btr --no-dump --no-bmp --no-status
inspeccy --resume worst.json --seconds 1 --pixel-accurate --video-out frames/f%04d.bmp --no-dump --no-status
```

The first repeats the measurement on that stretch alone, with finer spans if
wanted. The second writes a trace for the viewer or `--trace-decode`. The third
shows frames drawn after resuming; dumps do not preserve completed-frame
history or UART peers. For original-run visual evidence, replay from the source
and use native `capture`/`checkpoint` steps around the measured interval.

## Before and after

Keep one command and one span file per program and rerun it unchanged after
each edit. Compare `max`, `p95`, `median` and `missed`. A change that lowers the
median and leaves the maximum where it was has not bought any margin.

## Without span statistics

An executable that does not report `span_stats_version` can still measure one
span at a time with a batch: alternate `run` steps with `until_pc` at the start
and the end address, and take the difference of the `cycles` in consecutive
observations. It is slower and the statistics must be computed from the
observations by a script. Prefer updating the executable.
