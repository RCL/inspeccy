# Inspeccy experiment recipes

Substitute the project's actual artifact paths. These CLI commands work from
either agent's shell; check `--capabilities` before selecting newer operations.

```text
inspeccy --capabilities
inspeccy --nex output/program.nex --build-manifest output/program.build.json --batch experiment.json --batch-out result.json --no-dump --no-bmp --no-status
inspeccy --resume seed.json --build-manifest output/program.build.json --cycles 100000 --inspect-out stopped.json --no-dump --no-bmp --no-status
```

An ordinary run needs a duration or stop condition; a batch owns its per-step
budgets. `run.cycles` is an additional budget; `run.until_pc` optionally has
`until_page` to distinguish banks. A `call` pushes its `return_pc`; select a
valid stack and sentinel for the fixture rather than copying another program.

```json
{"version":1,"steps":[
  {"op":"let","name":"before","value":{"symbol":"Counter","type":"u16le"}},
  {"op":"run","cycles":10000},
  {"op":"expect","name":"counter advances","left":{"symbol":"Counter","type":"u16le"},"compare":"gt","right":{"saved":"before"}},
  {"op":"checkpoint","path":"states/after.json"},
  {"op":"capture","mode":"current","path":"frames/after.bmp"},
  {"op":"read_state","stack_words":8,"pc_bytes":16}
]}
```

All steps are validated before batch mutation. Exit 4 means invalid input;
exit 9 means execution/assertion failure; exit 3 means artifact I/O failure.
Read `error`, `failed_step` and
`failure`, including its bounded `state`, before escalating to a dump.
Observations carry step/name/cycles; `read_state` returns a `state` object.
`--inspect-out` writes a wrapper with `stop` and the same `state` object.

`expect` supports `eq/ne/lt/le/gt/ge`, signed integers, register operands such
as `{"register":"F","mask":1}`, memory types `u8/u16le/u32le/i8/i16le/i32le`,
and `{"saved":"before","add":1}`. Save a new baseline in each repeat to
check individual updates. `{"metric":"last_cycles"}` measures the preceding
run/call; `cycles` is relative to this batch. `interrupts`, `missed_interrupts`
and `wall_nanos` are cumulative, so save a baseline before checking a delta.
Counter arithmetic does not implicitly wrap.

Use `fill` with `page`, `offset`, `length` and a byte `value` to initialize
fixture RAM; `symbol` may replace `page`. All ranges stay within one 8K page.
For verified unbanked RAM symbols, add root `"symbol_slots":{"4":4}` (example
CPU slot 4 to physical page 4). Banked SLD symbols keep their own pages.

Check `batch_assertions_version`, `batch_artifacts_version` and
`batch_symbol_slots_version` in capabilities. Artifact paths are relative to
the plan file. Use `frame-{step}.bmp` or `state-{step}.json` in repeats; the
placeholder is the expanded operation index. At most 256 artifacts are allowed.
Resume a checkpoint with the normal `--resume` command, matching the build
manifest. `--no-dump` does not suppress explicit checkpoints. `capture` mode
`completed` requires `--pixel-accurate` and a completed frame; `current` is a
still of stopped state. Dumps do not restore UART peers or completed-frame
history, so keep visual evidence in the original run when those matter.

IRQ configuration (use the project's actual guard, not this illustrative name):

```json
{"version":1,"sources":["frame"],"max_events":64,"guards":[
  {"name":"update_busy","source":"frame","symbol":"UpdateGuard","type":"u8","idle_value":0}
]}
```

Pass `--irq-diagnostics irq.json --irq-diagnostics-out irq-result.json` with an
ordinary run or batch. For an EQU without a page, replace `symbol` with explicit
`page` and `offset` from the verified project mapping. Probes cannot cross 8K
boundaries. Omit `guards` to capture only expired pulses. `sources` accepts
frame/line; `max_events:0` retains aggregate counts only. Inspect `summary`,
`locations`, `events` and omitted/overflow counts. History starts afresh each
invocation, including when resuming a snapshot.
