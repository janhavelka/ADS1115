# ADS1115 Hardware Validation Plan

This is the operator procedure for the hardware evidence listed in
[`OPEN_ITEMS.md`](OPEN_ITEMS.md). Digital CLI runs qualify only CLI-observable
behavior; analog, electrical, timing, fault, and endurance claims need the
physical procedures below.

## Acceptance Rule

Mark a case `Pass` only when a dated results record identifies the exact clean
firmware commit, hardware, wiring, instruments, command, observed result, and
evidence location. ADS1115 has no identity register, so a successful probe and
configuration readback prove only reachability and plausibility.

Do not commit full serial transcripts, generated runner summaries, firmware
dumps, or superseded fixture notes. Store required lab evidence in the approved
evidence system and record its stable reference in the dated result.

## Record Identity Before Testing

Use `docs/ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md`. At minimum record:

- start/end time, operator, branch, full commit, tag/version, and clean/dirty
  state;
- host OS, tool versions, build time, firmware image hash and exact build/flash
  commands;
- for Arduino, the pioarduino release from the build log and the Arduino-ESP32
  and bundled ESP-IDF versions from the running CLI's `version` command;
- for native ESP-IDF, the output of `idf.py --version` and the running
  firmware's library version;
- ESP32 board/revision, ADS1115 module/revision, address strap, VDD, bus speed,
  pull-ups, wiring, ambient conditions, and instrument identifiers;
- externally serialized bus owner, transfer timeout, locking, recovery policy,
  and task cadence used by the target integration.

Suggested identity/build checks:

```text
git status --short
git branch --show-current
git rev-parse HEAD
git describe --tags --always --dirty
python scripts/generate_version.py check
python -m platformio run -e esp32s2dev
python -m platformio run -e esp32s3dev
```

On Windows, use `.\scripts\pio.cmd run -e <environment>` for PlatformIO
commands as required by the repository workflow.

Use a clean checkout and verify that the flashed image matches the intended
commit. Arduino builds report the Git revision and working-tree status.
Native ESP-IDF builds can report `unknown` for library Git metadata, and the
library timestamp defaults to `unknown` without `SOURCE_DATE_EPOCH`. In those
cases link the clean checkout, build log, image hash and flash log in the
results. Keep dirty or untraceable runs for diagnostics only.

## Digital CLI Runs

The Arduino diagnostic CLI is an operator surface, not a production bus
manager. First validate the runner without hardware:

```text
python tools/run_i2c_hil.py --parser-test
python tools/run_i2c_hil.py --dry-run --address 0x48 --address 0x49 --suite targeted
```

Live serial runs require the Python `pyserial` package. Use a separate output
directory for each run. Adjust address arguments to the physical setup,
list known-absent addresses explicitly, transfer any
required evidence to approved storage, then remove generated local output.

```text
python tools/run_i2c_hil.py --port <PORT> --address 0x48 --address 0x49 --absent-address 0x4A --absent-address 0x4B --suite targeted --stop-on-fail --out <EVIDENCE_DIR>
python tools/run_i2c_hil.py --port <PORT> --address 0x48 --address 0x49 --absent-address 0x4A --absent-address 0x4B --suite exhaustive --benchmark --stop-on-fail --out <EVIDENCE_DIR>
```

Check the contract, evidence and final verdicts. The contract covers only
CLI-observable behavior. `EVIDENCE_REQUIRED` leaves physical verification open
even when the process exits successfully. Use `--fail-on-evidence-required`
to make that verdict fail an automated run. Preserve coarse transport mappings
as observed. A generic read failure cannot establish an address NACK.

Add `--health-after-command` to capture timestamped, cache-only `drv` output
after each framed command except `drv` itself, including failed device
operations. Snapshots retain state, counters and last-error details without I2C, owner polls
or result consumption. They add serial overhead but never shorten an existing
quiet interval. Snapshot failures fail the associated command; lost framing or
a reset skips the snapshot until the runner's normal synchronization/cleanup.
Snapshots appear in the raw transcript and do not count as workload operations.
The CLI displays a zero timestamp as `never`. Check the counters too, because
an event can occur at time zero or without a direct clock hook.

## Electrical and Analog Procedure

- Keep each analog input between GND and VDD during measurements at every
  PGA setting (TI SBAS444E §5.3).
- Exercise all single-ended/differential MUX, PGA, and data-rate combinations
  required by the acceptance matrix. Record the applied DMM value, raw code,
  converted value, error, and predeclared tolerance.
- For profiles using ALERT/RDY, capture conversion-ready behavior at 8, 128
  and 860 SPS. Choose instrument bandwidth and sample rate for approximately
  8 µs pulses in continuous mode (TI SBAS444E §7.3.8).
- For comparator profiles, drive the applicable traditional or window
  crossings and verify polarity, latch clearing and queue depths electrically.
- For address straps, record a separate physical setup for each address. Note
  the SDA-strap timing caveat for `0x4A`.

## Fault, Recovery, and Endurance Procedure

Use safe current limiting for stuck-line and brownout work. For each injected
fault, record the physical action, transaction stage when known, exact returned
`Status`, health/trust/dirty diagnostics, and the result of the explicit
recovery/resync path. Do not call an ambiguous partial write clean merely
because a later probe succeeds.

Choose positive soak duration, consecutive-failure limit, maximum command
latency, supply range, and thermal range before running. The runner rejects
duplicate or overlapping present/absent addresses and benchmark requests on a
suite that does not execute benchmarks. A typical automated command is:

```text
python tools/run_i2c_hil.py --port <PORT> --address <ADDR> --suite exhaustive --benchmark --soak --soak-duration-s <SECONDS> --soak-max-consecutive-failures <LIMIT> --soak-max-latency-s <SECONDS> --out <EVIDENCE_DIR>
```

Record start/end time, duration, cycles and commands, classified results,
maximum and mean latency, reset reason, final health/trust state, supply, and
ambient temperature. Serial disconnects and host exceptions are failures or
invalidated runs, not implicit passes.

The repeated soak workload is an endurance subset: blocking and continuous
reads, boundary gain/rate changes, scalar stress, a staged single-shot job,
health/probe, and recovery. The exhaustive prerequisite covers the other CLI
contracts once; neither phase replaces calibrated analog, ALERT/RDY,
comparator-crossing, physical-fault, shared-bus, supply, or thermal evidence.
For multiple populated addresses, one invocation shares the requested duration
across them; run a separate soak per address when the duration applies to each
device.

At every normal, timeout, failure-threshold, or handled-interrupt exit, the
runner performs a bounded epilogue: re-synchronize framing, cancel staged work,
use a zero-budget poll to anchor any required post-callback quiet interval,
wait beyond the worst-case 8-SPS conversion bound, and require a terminal or
inactive result. Only then may it recover each populated address, restore
single-shot mode, gain 2 and rate 4, and capture final settings and health. If
reconciliation cannot be proven terminal, the runner stops before unsafe device
reuse and records the remaining cleanup as `NOT_RUN`. Any failed epilogue step
fails the soak. The summary distinguishes completed and partial cycles, lists
per-command counts and worst latency, and retains bounded individual failure
rows; commands skipped by `--stop-on-fail` are also recorded as `NOT_RUN`.

## Native ESP-IDF Runs

On a host with the intended ESP-IDF toolchain, build and run the native example
on both targets:

```text
idf.py --version
idf.py -C examples/esp_idf/basic set-target esp32s2 build
idf.py -C examples/esp_idf/basic -p <PORT> flash monitor
idf.py -C examples/esp_idf/basic set-target esp32s3 build
idf.py -C examples/esp_idf/basic -p <PORT> flash monitor
```

Record the IDF version, board, wiring, bus-owner policy, exact error mapping,
and compact build/flash/monitor outcomes. Retain only small physical references
needed to support electrical claims. CI builds and Arduino runs do not
substitute for these physical native-IDF runs.

## Arduino missing-address diagnostic

1. Record a known populated address. Finish any pending operation, then use
   `own bind <address>` with a verified empty address in `0x48` through `0x4B`.
   Binding is bus-silent. Check the bound address with `own`. The `addr`
   command shows `NONE` for the initialized driver until initialization succeeds.
2. Run `own init` and poll to completion. Record the transport result. After
   failed initialization, `own read 0` should return `NOT_INITIALIZED` without
   accessing the bus. Run `own recover` and poll to completion.
3. Bind the populated address again. Initialize and verify a successful
   `own read 0`, polling each operation to completion.

For each accepted operation, repeat `own poll 255` until `Done: YES`. The
driver allows at most three callbacks per poll. Poll promptly within the
CLI's five-second deadline and continue through any reconciliation after
timeout. The CLI consumes and prints the terminal result automatically.
Keep this trace separate from healthy soak counters. A target that never
initialized remains `UNINIT` and cannot demonstrate a READY-to-OFFLINE
transition after unplugging.

## Closeout

Record identity, a concise result matrix, failures, remaining gaps and stable
physical-evidence references. Remove resolved items from the active follow-up
list. Leave unrun hardware cases explicitly open.
