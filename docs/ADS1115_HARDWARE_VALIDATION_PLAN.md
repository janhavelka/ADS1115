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

Do not commit full serial transcripts, firmware dumps, or superseded fixture
notes. Store required lab evidence in the approved evidence system and record its
stable reference in the dated result. Only the `result.json` of the newest full
run for each target and framework is stored, as `docs/hil/<run_id>.json`.

## Record Identity Before Testing

Use `docs/ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md`. At minimum record:

- start/end time, operator, branch, full commit, tag/version, and clean/dirty
  state;
- host OS, tool versions, build time, firmware image hash and exact build/flash
  commands;
- for Arduino, the pioarduino release from the build log and the Arduino-ESP32
  and bundled ESP-IDF versions from the running CLI's `version` command;
- for native ESP-IDF, the output of `idf.py --version` and of `version` on the
  running firmware;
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
commit. The console shows commit and working-tree status on both frameworks at
the start and with `version`. A build from a package without Git shows `unknown`.
Then link the clean checkout, build log, image hash and flash log in the results.
Keep dirty or untraceable runs for diagnostics only.

## Runs with the Hardware Test Runner

`tools/run_ads1115_hil.py` sends every command of the diagnostic console to a
board, compares the answers and all settings, puts the old settings back and ends
with one verdict. The console is a diagnostic tool, not a production bus manager.

### What to wire

One ADS1115 at SDA GPIO 8 and SCL GPIO 9 with pull-ups, supply and ground. Connect
each input to a steady voltage between GND and VDD and measure it there with a
meter. AIN0 needs less than 0.25 V, so that it is inside of every range. An input
without a known voltage may stay open, then its value is not judged. Leave
ALERT/RDY without a load, because the runner switches it. Nobody has to do anything
during the run.

Each source needs a resistance below about 1 kOhm, for example a divider of two
1 kOhm resistors, which has 500 Ohm. The input is a switched capacitor and loads the
source with typically 710 kOhm in the ranges 0.512 V and 0.256 V, but with 2.4 MOhm
or more in the larger ones (TI SBAS444E §§5.5, 7.3.2). So the value would depend on
the range: 50 kOhm lose 7 %, 1 kOhm loses 0.14 %.

### The bench file

Copy `docs/hil/bench.example.json` to a place outside of the
repository, one file for each chip, and change:

| Field | What to write |
| --- | --- |
| `board` | The six digits that `version` shows as `board` |
| `label` | Your name for the board, as it is written on it |
| `target` | `esp32s3` or `esp32s2` |
| `dtr` | `true` for the ESP32-S2 with Arduino (USB CDC with TinyUSB), else `false` |
| `part` | Type, package and marking of the chip as you read them. It has no identity register, so `part_proof` stays `person` |
| `probe` | The address that the ADDR pin selects. For another one than 0x48 build the firmware with the define `ADS1115_I2C_ADDRESS`, see `examples/README.md` |
| `supply_mv`, `wiring` | What you measured and connected |
| `other_devices` | Every other device on the bus as `{"addr": "0x49", "name": "second ADS1115", "general_call_ok": true}` |
| `allowed_classes` | Leave `bus` out if a device must not see a general call reset, and `load` if ALERT/RDY is connected to something that must not switch |
| `load` | What is connected to ALERT/RDY, and for how many seconds it may be on |
| `ranges` | For each input the lowest and highest voltage in microvolts, see below. Leave an open input out |
| `operator` | Your initials |

For `ranges` take the voltage at the input from the meter and add to both sides:

- the error of the meter and what the source drifts during the run,
- 0.25 % of the voltage for the gain of the chip: 0.15 % error and 0.1 % between two
  ranges, both the limit at 25 °C,
- the source resistance divided by 710 kOhm, 0.14 % for 1 kOhm,
- 0.6 mV for an offset of 3 steps in the range 6.144 V.

### The run

Flash the console from a clean checkout, press reset, close every terminal and run
from this same checkout (`pyserial` is needed for a port):

```text
python tools/run_ads1115_hil.py --bench <BENCH_FILE> --dry-run --full
python tools/run_ads1115_hil.py --bench <BENCH_FILE> --port <PORT> --framework arduino --full
```

The first line opens nothing and lists every command. `--framework esp-idf` is for
the ESP-IDF example. Without `--full` or an `--allow` option the runner only reads.
A full run takes some minutes. `--soak-cycles <N>` or `--soak-seconds <S>` makes the
two soak cases at its end longer, each up to 7 days. `--help` lists all options.

| Verdict | Exit code | Meaning |
| --- | --- | --- |
| PASS | 0 | Everything that the options allow ran and was good, and the settings are as before |
| FAIL | 1 | Board, chip or library did something wrong, for example a restart or a late answer |
| BLOCKED | 2 | Nothing was tested, for example wrong firmware or a wrong bench file |
| INCONCLUSIVE | 3 | Nobody can tell, for example after Ctrl+C or a lost port |

`result.json` in `hil_logs/<run_id>/` has every step and in `not_tested` what this
run says nothing about. A PASS does not replace the electrical, analog, timing and
fault evidence below. If a run was killed, `--restore-from <FOLDER>` puts the
settings back.

CI runs the same plan against the console with a model of the chip, and again with
one fault each that must not pass: `python test/hil/run.py`. With `--program <FILE>`
it only builds this console, which the runner takes with its own `--program <FILE>`.
This is no hardware evidence.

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

Choose the length of the soak, supply range and thermal range before running, for
example `--soak-seconds 3600`. The number of cycles is fixed before the start from the
slowest allowed cycle, 20 s for the mixed soak and 5 s for the other one, so a fast
board ends earlier. The first bad answer ends a soak. Record start and end time,
cycles, verdict, supply and ambient temperature.

The mixed soak repeats blocking and continuous reads, the slowest and fastest rate,
the widest and narrowest range, an operation of the owner style, `recover` and
`probe`. The second soak reads 250 times in each cycle. Both set limits that a restart
of the chip loses, and compare all settings after the reads. Neither replaces
calibrated analog, ALERT/RDY, comparator-crossing, physical-fault, shared-bus,
supply, or thermal evidence.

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

## Missing-address diagnostic

The runner tests a start at an empty address in its case `absent`, if one of the four
addresses is free. By hand:

1. Record a known populated address. Select a verified empty address, for example
   with `addr 0x4B`, and use `own bind`. Both are bus-silent. `addr` shows the
   selected address and the one in use.
2. Run `own init` and poll to completion. Record the transport result. After
   failed initialization, `own read 0` should return `NOT_INITIALIZED` without
   accessing the bus. Run `own recover` and poll to completion.
3. Select the populated address and bind again. Initialize and verify a successful
   `own read 0`, polling each operation to completion.

For each accepted operation, repeat `own poll 255` until the operation says its
end. The driver allows at most three callbacks per poll. The console takes and
shows the result by itself, `cancel` ends an operation at any time.
Keep this trace separate from healthy soak counters. A target that never
initialized remains `UNINIT` and cannot demonstrate a READY-to-OFFLINE
transition after unplugging.

## Closeout

Record identity, a concise result matrix, failures, remaining gaps and stable
physical-evidence references. Remove resolved items from the active follow-up
list. Leave unrun hardware cases explicitly open.
