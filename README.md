# ADS1115 Driver Library

Framework-neutral ADS1115 16-bit ADC driver for ESP32-S2 and ESP32-S3 Arduino
and ESP-IDF consumers. Applications inject transport callbacks and retain
ownership of handles, pins, locking, clock rate, timeouts, recovery, retries
and scheduling.

For production, a single bus owner starts each operation, advances it with
`poll()` and consumes the result once. The driver uses fixed memory. Synchronous
calls and direct register access are available for bring-up and diagnostics.

This guide follows the checked-out source. **The v2.0.2 tag predates the
conversion readiness fixes.** See [Unreleased in the changelog](CHANGELOG.md)
for changes since that release.

## Production Contract

Run the following sequence in a serialized I2C owner task. For each accepted
operation, keep polling until `done` and check its result before proceeding.

```text
bind()                        zero I2C
startInitialize(...)          zero I2C
poll(now, transactionBudget)  only owner-safe call that performs I2C
takeResult(token, result)     zero I2C, exactly once

startRead(...)                zero I2C
poll(...)                     bounded start / wait / verify / read steps
takeResult(token, result)     check status and sampleValid

startShutdown(...)            zero I2C, request hardware idle
poll(...)                     request and verify idle
takeResult(token, result)     check shutdown succeeded
unbind()                      zero I2C
```

The owner-safe API provides:

- one operation at a time, with its terminal result retained until consumed;
- nonzero operation tokens and exactly-once result consumption;
- absolute, wrap-safe whole-operation deadlines;
- a caller-selected callback budget per `poll()` call, clamped to three;
- per-transfer timeout clamping to the remaining operation deadline;
- mandatory profile readback before configuration becomes `VERIFIED`;
- bus-silent cancellation with post-start wait-idle reconciliation;
- fixed-memory `SampleResult` provenance and deterministically rounded nominal
  ADC-input microvolts;
- passive health diagnostics that never suppress owner-authorized I2C.

Serialize all driver calls externally and keep them out of interrupt handlers.

## Features

- No Arduino, Wire, ESP-IDF, FreeRTOS, logging, heap, or global-bus dependency
  in `include/` or `src/`
- Injected, non-owning I2C transport with explicit callback timeouts
- Four legal address straps: `0x48`/GND, `0x49`/VDD, `0x4A`/SDA, `0x4B`/SCL
- Two differential or four single-ended measurements across the eight
  `MUX[2:0]` encodings, four of them differential
- Six PGA ranges from +/-6.144 V through +/-0.256 V
- Eight data rates from 8 SPS through 860 SPS
- Correct signed two's-complement conversion handling
- Single-shot production acquisition; continuous mode retained as an advanced
  diagnostic surface
- Typed comparator-disabled, threshold, and conversion-ready profiles
- Partial/ambiguous write diagnostics and explicit configuration trust state
- ESP-IDF component metadata, and one diagnostic console for Arduino and ESP-IDF

## Scope And Project Status

Both frameworks use the same core owner API. The Arduino owner loop shows
shared-bus integration. The diagnostic console is one source for both.

Production acquisition intentionally supports one single-shot request at a
time, using CONFIG polling. Continuous acquisition and the legacy GPIO
readiness shortcut are diagnostic surfaces. Channel scanning, buffering,
interrupt scheduling, sample timestamps, calibration, and bus recovery policy
belong to the application. Board and workload qualification remains in
[`docs/OPEN_ITEMS.md`](docs/OPEN_ITEMS.md).

## Installation

The framework-neutral core requires C++11. Repository examples use C++17.
Pin production dependencies to an approved tag or full commit. For example,
this PlatformIO pin includes both readiness fixes and the updated owner example.

```ini
lib_deps =
  https://github.com/janhavelka/ADS1115.git#cbb0f6ed43f90fc3bb79a7101512dbbfb3d72b14
```

The ESP-IDF component needs ESP-IDF 5.5.5 or newer. Place the repository under
the application's `components/` directory and pin the same revision, for example
with a Git submodule. The native component example is under
`examples/esp_idf/basic`. A source-vendored installation must preserve both
`include/ADS1115/` and `src/`.

## Transport Adapter Contract

Transport/context lifetime, bus handles, pins, locking, clock rate, retries,
recovery, and scheduling remain application-owned. Each callback invocation
must represent one bounded physical transfer attempt: acquire the external
lock, perform the transfer, and release the lock within the supplied timeout.
Do not hide retry, recovery, or multiple transfer attempts inside a callback;
an ambiguous mutating write must remain observable to the driver.

Callback buffers are valid only for the call. Preserve meaningful transport
failures in `Status` and native detail codes in `Status::detail`. Report address
or data NACK only when the transport can prove the phase. A generic NACK after
a potentially mutating write is not definite address absence. All callbacks
and driver calls require serialized task context and are not ISR-safe.

Callbacks must complete synchronously. `IN_PROGRESS` from a callback is an
invalid transport outcome and becomes `INDETERMINATE`, preserving its detail.
For writes, only `I2C_NACK_ADDR` and pre-transfer `INVALID_CONFIG`/
`INVALID_PARAM` prove no effect. Every other error conservatively leaves
hardware uncertain, including a lock timeout; never relabel it as an address
NACK to avoid reconciliation.

## Owner-Safe Quick Start

Transport callbacks must serialize the shared bus and honor the supplied
timeout. The Arduino example in `examples/02_owner_safe_poll/main.cpp`
runs at most one I2C callback per pass and subtracts the wait for its mutex
from the limit of the transfer. The callbacks for Arduino and ESP-IDF are in
`examples/common/Ads1115Bus.h`, on top of the shared bus class in
`examples/common/testkit/`. Serialize all access to the same I2C controller and
verify the complete callback latency on the target.

```cpp
#include "ADS1115/ADS1115.h"

// File scope.
ADS1115::ADS1115 adc;
ADS1115::OperationToken token;
bool initializationPending = false;

// In setup():
ADS1115::DriverConfig transport;
transport.i2cWrite = appI2cWrite;
transport.i2cWriteRead = appI2cWriteRead;
transport.i2cUser = &sharedBusOwner;
transport.transferTimeoutMs = 20;

ADS1115::DeviceProfile profile;
profile.i2cAddress = 0x48;
profile.defaultMux = ADS1115::Mux::AIN0_GND;
profile.defaultGain = ADS1115::Gain::FSR_2_048V;
profile.dataRate = ADS1115::DataRate::SPS_128;
profile.mode = ADS1115::Mode::SINGLE_SHOT;
profile.comparator.use = ADS1115::ComparatorUse::OFF;

ADS1115::Status st = adc.bind(transport, profile); // no I2C
if (st.ok()) {
  const uint32_t nowMs = appNowMs();
  // At a 20-ms transfer cap, 500 ms covers idle preflight, full replay,
  // one readiness retry, and owner scheduling allowance.
  st = adc.startInitialize(nowMs, nowMs + 500U, token); // no I2C
  initializationPending = st.inProgress();
}

// On each serialized owner-loop pass while initializationPending:
if (initializationPending) {
  ADS1115::PollResult progress = adc.poll(appNowMs(), 1);
  // done is authoritative. During reconciliation, status may be an error while
  // done remains false and the owner must continue bus-silent polling.
  if (progress.done) {
    ADS1115::OperationResult result;
    ADS1115::Status access = adc.takeResult(token, result);
    initializationPending = false;
    if (access.ok() && result.status.ok()) {
      // Initialization completed with verified, clean configuration.
    }
  }
}
```

Schedule a read only after initialization succeeds:

```cpp
ADS1115::ChannelRequest request;
request.channelId = 7; // application meaning, preserved in SampleResult
request.mux = ADS1115::Mux::AIN2_GND;
request.gain = ADS1115::Gain::FSR_1_024V;

const uint32_t nowMs = appNowMs();
const uint32_t retryIntervalMs =
    (ADS1115::worstCaseConversionTimeUs(profile.dataRate) + 7999U) / 8000U;
const uint32_t durationMs =
    ADS1115::operationDeadlineMs(1, profile.dataRate,
                                 4 * transport.transferTimeoutMs +
                                 retryIntervalMs + 5U);
st = adc.startRead(request, nowMs, nowMs + durationMs, token);
```

`operationDeadlineMs()` returns a duration, not an absolute timestamp. It uses
the datasheet's -10% data-rate tolerance plus a one-millisecond conversion
guard and the caller's scheduling margin. The read example reserves four
callbacks: start, initial OS check, one OS retry, and conversion read. It adds
the retry interval and 5 ms of total scheduling allowance. Adapt these budgets
to the actual owner cadence and callback cap; the helper cannot infer them
from a `DataRate` alone. With the shown 20-ms cap, initialization/recovery can
need 140 ms of idle guard, ten callbacks including one idle retry, and an 18-ms
retry interval. A 500-ms deadline leaves 142 ms for owner scheduling.

## Profiles And Configuration Trust

`DriverConfig` contains only the non-owning transport binding and transfer cap.
`DeviceProfile` is the complete desired volatile hardware profile: address,
default MUX/gain, data rate, mode, and comparator configuration.
`ChannelRequest` records the application channel ID, MUX, and gain for one
single-shot conversion.

Successful owner initialization and recovery perform:

1. CONFIG-register reachability probe;
2. single-shot idle request, conservative wait, and CONFIG/OS verification when
   activity is observed or remains uncertain;
3. one CONFIG write that switches the comparator off, if it was on and step 2
   was not needed;
4. low-threshold and high-threshold writes, then readback of both;
5. CONFIG write and readback. Only this write turns a comparator on.

ADS1115 has no chip-ID register. This proves address reachability and register
profile plausibility, not silicon identity. The dynamic OS bit is excluded from
writable-field equality, but single-shot idle verification checks it separately.
The initialization/recovery reachability read is health-tracked; the public
diagnostic `probe()` intentionally remains raw and leaves health unchanged.

Configuration state is explicit:

| State | Meaning |
| --- | --- |
| `UNBOUND` | No transport/profile binding exists. |
| `UNCONFIGURED` | Bound, but hardware has not been verified. |
| `APPLYING` | A profile-changing owner operation is active. |
| `VERIFIED` | All writable profile fields matched readback. |
| `UNKNOWN` | Hardware/cache agreement cannot safely label or scale a sample. |

Profile generation increments after each verified profile commit and after a
read-specific MUX/PGA CONFIG is verified ready. Raw writes,
ambiguous/partial writes, post-effect cancellation, and operation timeout can
move the state to `UNKNOWN`. `startRead()` rejects unverified or dirty state;
use a successful `startRecover()` operation to replay and verify the profile.
`startApplyProfile()` cannot change the bound I2C address; use a quiescent
`unbind()` followed by `bind()` for an address change.

## Operations, Budgets, And Results

The five owner operations below return `Err::IN_PROGRESS` and a token when
accepted. Starting them is bus-silent. The direct compatibility call
`startConversion()` writes CONFIG immediately.
`poll(nowMs, maxTransactions)` is the only owner-safe call that
touches I2C. A budget of zero is bus-silent; values above three are clamped.
Conversion-time wait polls consume zero callbacks.

| Operation | Callback sequence | Callbacks |
| --- | --- | ---: |
| `startInitialize()` | tracked probe, idle reconciliation or comparator off if needed, 3 writes, 3 readbacks | 7 normally, 8 with the comparator on, 8 + idle polls during reconciliation |
| `startApplyProfile()` | conditional probe and idle reconciliation, comparator off if needed, 3 writes, 3 readbacks | 6 normally, 7 with the comparator on, one more with a probe alone, 8 + idle polls during reconciliation |
| `startRecover()` | tracked probe, idle reconciliation or comparator off if needed, 3 writes, 3 readbacks | 7 normally, 8 with the comparator on, 8 + idle polls during reconciliation |
| `startRead()` | single-shot CONFIG write, masked CONFIG verification, conversion read | 2 + readiness polls |
| `startShutdown()` | single-shot CONFIG write, idle wait if needed, CONFIG/OS verification | 1 + readiness polls |

A single-shot read normally needs three callbacks, because the driver waits the
full worst-case conversion interval before its first readiness poll. A device
that still reports `OS` busy at that point is re-polled at one eighth of the
worst-case conversion interval, rounded up to milliseconds, until the deadline.
This is about 18 ms at 8 SPS and 1 ms at the fastest rates, so size read
deadlines for at least one retry.

The conversion interval is armed on the first owner poll after the blocking
start callback returns. Shutdown uses the same post-callback boundary when
leaving continuous mode, waits a full worst-case conversion interval, and only
commits success after CONFIG matches and OS reports idle. If configuration trust
is unknown or dirty, shutdown conservatively uses the slowest 8-SPS interval
instead of relying on cached mode or rate fields.

Initialization and recovery probe the hardware before replay. If conversion
state remains uncertain or CONFIG shows continuous mode or an active
conversion, they first write single-shot mode, wait the conservative 8-SPS
interval, and verify both CONFIG and OS idle.
Profile apply uses the same path for tracked continuous or uncertain conversion
state. Only then does the full profile replay begin. Additional idle polls are
bounded by the operation deadline; size the deadline for the extra transfers,
up to 140 ms for the initial idle wait, and scheduling jitter.

Callback timeout caps are partitioned across the requested poll budget so their
sum cannot exceed `deadline - nowMs` as sampled at the poll boundary. Every cap
is also limited by `transferTimeoutMs`. The owner must pass `nowMs` from the same
monotonic time domain used at start. Deadlines must be in the future by at most
`INT32_MAX` milliseconds. `tick(nowMs)` and `service(nowMs)` use that same
domain when forwarding an active operation to `poll()`. The caller's clock
must advance for timed waits to complete; each asynchronous poll remains
bounded even if the caller supplies the same timestamp repeatedly.
Use a counter that never goes back, such as the time since start, not the time
of day. After a step back of up to 60 s, waits and time limits stand still until
the clock has passed its old reading. After a larger step they can end at once.

When a poll budget allows multiple callbacks, `nowMs` is sampled only at the
poll boundary and the remaining timeout is divided conservatively between the
callbacks. Use a budget of one when the system requires one-transfer scheduling
or wants to make unused callback time available to a later scheduler cycle.

The time limit counts from the start call. The first poll at or after it ends
the operation, and a poll with a time up to 60 s older than the start counts
as no time passed. The first poll may come at most 49.7 days minus 60 s after
the start, because the 32-bit time repeats. A running callback cannot be
stopped, so an operation can pass its deadline by the longest time of one
transfer.

A conversion wait or quiet interval begins with the first reading after the
transfer. When several tasks hand over their readings out of order, one that is
older than a reading the driver already had begins no wait.

Set `DriverConfig::clockStepMs` (or `Config::clockStepMs`) when the owner clock
advances in larger steps than 1 ms, for example to 10 for a 100-Hz tick. Every
conversion wait then lasts whole steps that cover the slowest conversion, plus
one step.

Size every operation deadline for all possible callbacks in the table plus
owner scheduling jitter. `operationDeadlineMs()` helps with conversion time,
but the application must add callback and scheduling allowance for initialize,
apply, recover, read, and shutdown operations.

`PollResult::done` is the terminal indicator. In reconciliation,
`PollResult::status` can already carry a preserved transport failure while
`done` remains false; keep polling until terminal, then call `takeResult()` and
inspect `OperationResult::status`.

For an accepted operation, when `PollResult::done` becomes true, call
`takeResult()` with the matching token. An idle poll can also return `done=true`
without any result; `done` means no operation is active, not that it succeeded.
A wrong token returns `TOKEN_MISMATCH` without consuming the result.
Reading twice returns `RESULT_NOT_AVAILABLE`. A new operation remains blocked
until the pending terminal result is consumed.

`OperationResult::status` is the operation outcome. A successful read sets
`sampleValid` and publishes one `SampleResult` containing:

- raw signed code and rounded ADC-input microvolts;
- application channel ID, MUX, gain, and data rate;
- configuration generation and monotonic successful-sample sequence;
- verified-configuration and positive/negative code-limit flags.

Configuration generation counts verified configuration commits, including a
read's CONFIG/OS verification even when settings are unchanged. That commit
precedes the conversion-register read, so the generation can advance even if
the sample read later fails or is cancelled. Sample sequence advances only
when a successful sample is published.

The result is a value object. No pointer into mutable driver storage is exposed.
It contains a sequence and configuration provenance, but no timestamp,
freshness, or board-level validity. The application must attach its chosen
capture/completion timestamp and freshness policy.

## Cancellation And Timeout Safety

`cancelActiveOperation()` never performs I2C.

- Before any hardware effect, cancellation publishes `CANCELLED` immediately.
- While a confirmed or ambiguous conversion may still be active, cancellation
  enters `RECONCILING`. Subsequent polls remain bus-silent until the proven
  worst-case conversion interval has elapsed. Once OS/readback has proved the
  conversion idle, cancellation can terminate without that quiet wait.
- New reads and configuration mutations remain blocked during reconciliation.
- The abandoned conversion is never published or reused for another MUX.
- If the start callback already returned an ambiguous transport failure, that
  original failure remains the terminal result. `OperationResult::laterStatus`
  reports the first later one: `TIMEOUT`, `CANCELLED` or `CLOCK_STALLED`.

When configuration is untrusted, the quiet interval uses the slowest 8-SPS
conversion bound (140 ms). Waiting alone cannot stop an unexpectedly continuous
device. After a raw/ambiguous CONFIG write or observed profile drift, conversion
state therefore remains uncertain until a successful explicit recovery,
profile apply, or shutdown establishes idle. Consume the failed operation's
terminal result before starting that reconciliation operation.

A deadline reached while the conversion may still be active follows the same
wait-idle rule and publishes `TIMED_OUT`. Cancelled or timed-out reads before
readiness verification, and profile-changing cancellations/timeouts, retain
`UNKNOWN`/dirty diagnostics when hardware may have changed; recover before the
next typed read. A blocking facade can therefore return `TIMEOUT` or
`CLOCK_STALLED` while the operation is still `RECONCILING`; continue owner
`poll()` calls with advancing time until `done`, then call `takeResult()` with
the token from `activeOperationToken()` before starting another operation.

## Units And Pure Helpers

`rawToMicrovolts()` uses bounded 64-bit integer arithmetic and rounded rational
scaling. `SampleResult::microvolts` is voltage at the selected ADS1115 input,
not a board-level engineering unit. Divider ratio, shunt value, amplifier gain,
offset, calibration, polarity, protection, and disconnect semantics belong to
the board/product layer.

Other bus-silent helpers include:

- `validateDeviceProfile()`, `validateComparatorProfile()`, and
  `validateChannelRequest()`;
- `dataRateSps()` and `worstCaseConversionTimeUs()`;
- `gainFullScaleMicrovolts()`;
- `isSingleEnded()`, `positiveInput()`, and `negativeInput()`;
- `operationDeadlineMs()`.

## Comparator And ALERT/RDY

`ComparatorProfile::use` distinguishes disabled output, threshold comparison,
and the datasheet conversion-ready threshold pattern. Invalid combinations and
threshold ordering are rejected before I2C. Comparator thresholds are signed
raw ADC codes. Gain setters and per-request gains preserve those codes, so the
voltage trip points change with gain. Applications that require fixed voltage
thresholds must recalculate the codes and apply a matching profile when PGA
changes.

The comparator never runs with a pair that is not proven to be usable
(TI SBAS444E §8.1.4). A profile replay switches an enabled output off, writes and
reads back both thresholds, and turns the output on with the last write, so
ALERT/RDY is released for the time of five transfers, plus the idle wait if the
chip has to be stopped first. If a replay ends between the first and the last of
these writes, the output stays off.

While the thresholds are unproven, typed calls that would write an enabled
comparator answer `CONFIG_UNKNOWN` without bus access and a shutdown switches the
output off. `disableComparator()` and raw writes do not need proven thresholds.
While the conversion state is uncertain, for example after
`invalidateDeviceState()`, every direct register write answers `BUSY`. Recovery,
an apply and a shutdown work in both states.

For conversion-ready mode the ADS1115 requires only low-threshold bit 15 clear,
high-threshold bit 15 set, and an enabled comparator queue. Mode, latch,
polarity, queue depth, and the remaining threshold bits do not disable that
signaling. `enableConversionReadyPin()` writes the canonical traditional,
non-latching, ASSERT_1, `0x0000/0x8000` form.

The production owner-safe read path uses CONFIG OS-bit polling. It does not own
or sample a GPIO. Legacy ALERT/RDY support remains an advanced diagnostic path.
In single-shot mode the driver samples the pin only after the worst-case
conversion interval. An asserted pin replaces the CONFIG OS read and skips
that read's config-drift check. Continuous readiness uses elapsed time alone.
With `ComparatorLatch::LATCHING` an assertion lasts until the conversion data are
read or an SMBus alert response is answered. When several devices share the
line, `readAlertResponse()` returns the address of one asserting device, lowest
address first, and that device releases the line. Repeat it until the line is
released. It needs the optional `i2cRead` callback.
ALERT/RDY is open drain and needs a board-selected pull-up. Conversion-ready
pulses can be short (approximately 8 us in continuous mode), so a reviewed GPIO,
edge/latch policy, and electrical validation are required before product use.

## Health And Fault Ownership

`READY`, `DEGRADED`, and `OFFLINE` summarize consecutive tracked transport
results. Counters include initialization callbacks, saturate, and reset
consecutive failures on success. Before initialization completes, those counters
and timestamps are updated while `DriverState` remains `UNINIT`. Owner-safe
bindings use a fixed passive offline threshold of five; compatibility `Config`
can select another one. `offlineThreshold = 0` switches the `OFFLINE` label off,
failures then stay `DEGRADED`.

Health is passive. `OFFLINE` never blocks a callback selected by the external
owner and never starts retries or bus recovery. The application remains the only
owner of admission, retry, backoff, reset, and recovery policy.
Likewise, `DriverState::READY` alone is not proof that a sample is publishable.
Require successful terminal completion, `sampleValid`, and verified clean
configuration provenance.
Tracked callbacks executed by owner operations timestamp health with the newest
reading given to `poll(nowMs, ...)`; legacy direct calls use the optional
`Config::nowMs` hook.

Multi-register writes can partially reach hardware. The dirty diagnostic records
the error for the latest hardware-affecting step of the current operation; a
first ambiguous write error is retained until a later effect provides more
specific evidence. Definite address NACKs do not dirty previously clean state.
The affected address remains available through
`SettingsSnapshot::hardwareConfigDirtyAddress`. Only a complete verified replay
clears the dirty state.

Call `invalidateDeviceState()` when the application knows that the chip may have
lost its settings: after a brown-out or power cycle of its supply, or after
another driver or bus user sent a general call reset. The driver cannot see such a
restart by itself, a restarted chip still answers with its reset values. Even a
replay can end with `OK` when the chip restarts during its last transfers, and a
typed read does not show the loss, because it writes CONFIG again. An enabled
comparator then has the reset thresholds and never signals. If you depend on it,
call `getThresholds()` after a replay and from time to time: other values than the
wanted ones make the state `UNKNOWN`.

`invalidateDeviceState()` sends nothing. During an operation it answers `BUSY`:
finish or cancel the operation, call it again, then recover. Typed reads and
direct starts are refused until a successful recovery or apply, also after a
shutdown in between. When a recovery finds other settings than the verified ones,
the trust stays `UNKNOWN` until a complete replay, even if it is cancelled at
once. A driver object that was bound after a restart of the host knows nothing
about the chip until `begin()` or `startInitialize()` succeeds.

## Migrating From 1.x And Advanced Diagnostics

Version 2 retains the 1.x API for migration, bring-up and service tools.
Review the following behavior changes before upgrading.

| Surface | 2.0 contract |
| --- | --- |
| `Config` / `begin()` | Synchronous compatibility facade; initialization now always performs full readback. |
| `recover()` / `shutdown()` | Bounded synchronous facades over the same engine. Recovery normally uses 7 callbacks, 8 with an enabled comparator; active or uncertain conversion state adds idle reconciliation before replay. Shutdown uses one write plus bounded CONFIG/OS readiness polls. Timed idle waits require `Config::nowMs`; a clean verified single-shot shutdown retains a clockless write/readback path. |
| `end()` | Bus-silent alias for `unbind()`; call `shutdown()` explicitly when hardware idle is required. |
| Direct setters / `writeConfig()` | Advanced diagnostics; a successful mutation becomes the desired recovery profile and makes profile state `UNKNOWN` until verified replay. |
| Raw register writes | Advanced diagnostics; mark cache/hardware state dirty and preserve ambiguous write failures. Raw CONFIG writes require conversion reconciliation; raw writes do not replace the desired recovery profile. |
| `conversionReady()` bool overload | Lossy compatibility only; `false` conflates not-ready and error. |
| Blocking reads | Bounded compatibility convenience requiring `Config::nowMs`; single-shot verified profiles only. |
| Continuous mode | Direct diagnostics only; owner-safe `startRead()` deliberately rejects it. |
| Legacy staged jobs | Compatibility wrappers over the owner operation engine. |

In continuous mode, `readRaw()` answers `CONVERSION_NOT_READY` after `begin()`,
recovery, an apply or a CONFIG setter, until a conversion with the present
settings is done, and `CONFIG_UNKNOWN` while the conversion state is uncertain.
After that it returns the latest value at any time, also the same one again.
Check `readConversionReady()` first for a fresh sample. `readLatestRaw()` returns
the register at once without any check.
After a typed CONFIG change during sampling, the ADC finishes any conversion in
progress under its old settings (TI SBAS444E §7.4.2.2). The driver allows
the longer of the previous and new guarded periods, or any longer remaining
time from an earlier change, then one full period at the new rate. Switching
from 8 to 860 SPS therefore takes 140 + 3 = 143 ms from write completion.
An early read preserves that deadline. `readConversionReady()` then also requires
one current period after the read, `readRaw()` does not. A restart from idle needs two periods at the new rate.
Only verified replay restores profile trust after an interrupted shutdown.
Without `Config::nowMs`, use advancing `service(nowMs)` or `tick(nowMs)` calls.
Without these calls either, `readRaw()` never gets ready in continuous mode; use
`readLatestRaw()` there.
The first call after a write arms the wait. Later changes retain the progress
already measured by those calls.

In direct single-shot mode, prefer `readRaw()` for a readiness-checked read.
If you verified idle independently and used `readLatestRaw()` before the
driver confirmed completion, call `readConversionReady()` and wait for `OK`
with `ready=true` before starting again. The bypass preserves the original
start time. Reading the conversion register alone cannot prove the ADC is
idle. If the driver had already reported ready, no second check is needed.
After a failed read the next readiness check asks the chip again.
A chip that stays busy one interval plus the 8-SPS interval after a direct start
gives `TIMEOUT` and needs recovery.

Status enum values from 1.x retain their numeric values. New 2.0 values are
appended: `CANCELLED`, `CONFIG_UNKNOWN`, `RESULT_NOT_AVAILABLE`,
`TOKEN_MISMATCH`, and `INDETERMINATE`. Version 2.0 was a major release because
lifecycle, verification, shutdown, health-admission, continuous-read, and
configuration-trust behavior changed.

## Examples

| Example | Intent | Limits |
| --- | --- | --- |
| `examples/02_owner_safe_poll/` | Production ownership pattern: static mutex, shared-bus timeout enforcement, tokened operations, one callback per scheduler pass, and two bounded owner-driven recovery attempts before failure is latched. | Example pins, recovery policy, and sample channel meaning must be replaced by the product profile. |
| `examples/01_basic_bringup_cli/` | The diagnostic console on Arduino. | It is a diagnostic tool, not a production bus manager. It does not include a shared-bus mutex. |
| `examples/esp_idf/basic/` | The same console on ESP-IDF. | The same. |

`examples/common/` is example-only glue and is not part of the library.
`examples/README.md` says how to start them.

### Console commands

The console reaches every call of the driver and every register. Commands of the
classes `load` and `bus` act on something outside of the chip and run only with
the last word `confirm`. A program can send the same commands as requests with a
checksum. The native test compares this list with the console.

<!-- commands: help of the console -->
```text
[console]
  help [group|command]             - [cached] List commands or explain one
  version                          - [cached] Library, commit, framework, board
  status                           - [cached] Last known state of driver and job
  result                           - [cached] End of the last command that was not cached
  cancel                           - [cached] Stop the running job
  color <on|off>                   - [cached] Colour of the text for people
[measure]
  read                             - [read] New conversion, wait for it (mode single)
  read <count:1..10000>            - [read] New conversions, one row for each (mode single)
  start                            - [read] Start a conversion and do not wait
  start <mux:0..7>                 - [setting] Switch the input and start. read and voltage then want recover
  ready                            - [read] Is the conversion of start ready? failed: lost by an error
  raw                              - [read] Read the code when it is ready
  latest                           - [read] Read the data register, ready or not
  voltage                          - [read] Read the voltage when it is ready (mode single)
[chip]
  init                             - [setting] Start the driver at the address of addr, default settings
  config                           - [read] Read all settings from the chip
  settings                         - [cached] Settings that the driver remembers, level at ALERT/RDY
  timing                           - [cached] Times and step of the remembered settings
  ch <ain:0..3>                    - [setting] Input AINx to GND
  diff <pair:0..3>                 - [setting] Inputs 0: AIN0-AIN1, 1: 0-3, 2: 1-3, 3: 2-3
  gain <0..5>                      - [setting] Range 0: 6.144, 1: 4.096, 2: 2.048 to 5: 0.256 V
  rate <0..7>                      - [setting] Speed 0: 8, 1: 16 to 4: 128, 5: 250, 6: 475, 7: 860 SPS
  mode <single|cont>               - [setting] Single conversions or one after the other
  shutdown                         - [setting] Stop measuring, the chip sleeps in mode single
  recover                          - [setting] Write the last wanted settings again, can switch ALERT/RDY on
  invalidate                       - [setting] Tell the driver that the chip lost its settings
  health                           - [cached] Counters and last errors of the driver
[comparator]
  comp                             - [read] Read the comparator settings from the chip
  comp disable                     - [setting] Switch ALERT/RDY off, works in every state
  comp queue disable               - [setting] Switch ALERT/RDY off
  comp queue <1|2|4> confirm       - [load] ALERT/RDY on after so many conversions
  comp th <low:-32768..32767> <high:-32768..32767> confirm - [load] Limits as codes, low < high
  comp mode <trad|window> confirm  - [load] Above high until below low, or outside
  comp pol <low|high> confirm      - [load] Active level of ALERT/RDY
  comp latch <0..1> confirm        - [load] 1: ALERT/RDY stays until data is read
  comp rdy confirm                 - [load] ALERT/RDY shows the end of each conversion
[registers]
  reg <reg:0..3>                   - [read] Data, config, low limit, high limit
  wreg <reg:1..3> <value:0..65535> confirm - [load] Raw write, after it the driver wants recover
  config write <value:0..65535> confirm - [load] Config word that the driver takes over
[bus]
  scan                             - [read] Look for devices
  probe                            - [read] Does the chip answer? It has no identity
  probe <addr:0x08..0x77>          - [read] Does a device answer at this address?
  addr                             - [cached] Selected address and the one in use
  addr <addr:0x48..0x4B>           - [cached] Select the address for init and own bind
  alert confirm                    - [bus] Ask who holds ALERT (SMBus)
  busreset confirm                 - [bus] General call reset
  busrecover confirm               - [bus] Free a stuck bus
[owner]
  own                              - [cached] State of the operations that own poll moves on
  own bind                         - [setting] Bind to the address of addr, without clock and transfer
  own init                         - [setting] Write and compare the settings
  own apply                        - [setting] Write the last good settings again, can switch ALERT/RDY on
  own recover                      - [setting] Write the last wanted settings again, can switch ALERT/RDY on
  own shutdown                     - [setting] Stop measuring
  own read <ain:0..3>              - [setting] Switch to AINx and read once
  own poll <transfers:0..255>      - [setting] Move it on, at most 3 at a time
  own unbind                       - [setting] Forget chip and settings, no transfer
[tests]
  stress <count:1..100000>         - [read] Many reads, one row for 100
  selftest                         - [setting] All kinds of calls, ALERT/RDY off meanwhile
```

Second names: `ver`, `readv`, `poll`, `begin`, `cfg`, `drv`, `state`.

## Chip Functions

Sections of TI SBAS444E and the calls for them. The header table at the
`ADS1115` class lists all calls that write. `tools/check_driver_tables.py`
compares both tables with the code.

| Section | Chip function | Calls |
| --- | --- | --- |
| §7.3.1 | Input multiplexer, 8 selections | `startRead()`, `setMux()`, `startConversion()` |
| §7.3.3 | Full-scale range, 6 ranges | `startRead()`, `setGain()`, `rawToMicrovolts()`, `rawToVoltage()`, `getLsbVoltage()` |
| §7.3.6 | Data rate, 8 rates, 10 percent tolerance | `startApplyProfile()`, `setDataRate()`, `worstCaseConversionTimeUs()`, `getConversionTimeMs()` |
| §7.3.7 | Comparator: mode, polarity, latch, queue, thresholds | `startApplyProfile()`, `setComparatorMode()`, `setComparatorPolarity()`, `setComparatorLatch()`, `setComparatorQueue()`, `disableComparator()`, `setThresholds()`, `getThresholds()` |
| §7.3.7 | Clear a latched ALERT/RDY by reading the conversion data | `startRead()`, `readRaw()`, `readLatestRaw()` |
| §7.3.8 | Conversion-ready output | `startApplyProfile()`, `enableConversionReadyPin()`, `readConversionReady()` |
| §7.3.9 | SMBus alert response, with the optional `i2cRead` callback | `readAlertResponse()` |
| §7.4.1 | Reset by general call 06h, for every device on the bus that supports it | `generalCallReset()`, then `invalidateDeviceState()` on the other drivers |
| §7.4.1 | Power-up reset | No call: the application waits about 50 us (§10.1) and then calls `begin()` or `startInitialize()`. |
| §7.4.2.1 | Single-shot conversion and power-down | `startRead()`, `startConversion()`, `readBlocking()`, `startShutdown()`, `shutdown()` |
| §7.4.2.2 | Continuous conversion | `startApplyProfile()`, `setMode()`, `readRaw()`, `readLatestRaw()` |
| §7.5.1 | Interface reset after 25 ms of bus idle | No call: the chip does this alone. Every transfer selects its register again, so the driver needs no action. |
| §7.5.1.1 | Four addresses, sampled continuously | `bind()`, `begin()` |
| §7.5.1.3 | High-speed mode | No call: the controller sends the code 00001xxx before the address, so this belongs to the bus driver. |
| §7.5.4 | Two's complement output code | `takeResult()`, `readRaw()`, `rawToMicrovolts()` |
| §8.1.1 | Address pointer | `readRegister16()`, `writeRegister16()` |
| §8.1.3 | Operational status bit | `poll()`, `readConversionReady()`, `readConfig()`, `writeConfig()` |

## Resource, Threading, And Electrical Contracts

1. Driver instances are neither thread-safe nor ISR-safe; serialize every call.
2. The application owns transport lifetime. Do not destroy/reconfigure the bus
   context while the driver remains bound.
3. The core allocates no heap memory and has no unbounded wait, retry, or queue.
4. A transport callback may block only up to its supplied timeout and must
   return a meaningful `Status`.
5. `unbind()` and `end()` are always bus-silent; shutdown is an explicit fallible
   operation. Cancel, finish reconciliation, and consume the result before
   unbinding active work. If hardware idle is required, complete a successful
   shutdown first. A quiet interval alone cannot stop continuous or uncertain
   conversion activity; unbinding only discards local state.
6. Keep each analog input between GND and VDD during operation, including
   both pins of a differential pair. The PGA sets code scaling. The absolute
   maximum ratings are stress limits (TI SBAS444E §§5.1, 5.3).
7. The ADDR pin is continuously sampled. Board strap choice and I2C/ALERT pull-up
   sizing are electrical design inputs, not driver policy.
8. The application owns power sequencing. The datasheet requires roughly 50 us
   after VDD is stable before the first transaction; the driver's first I2C call
   assumes the power-up reset already completed.
9. Analog source impedance is a board concern the driver cannot observe.
   Differential input impedance falls to about 710 kOhm at the +/-0.512 V and
   +/-0.256 V ranges, so buffer high-impedance sources or accept a gain error
   that no readback can detect.
10. `generalCallReset()` sends the I2C general-call reset (`0x06` to address
   `0x00`). It resets every device on the bus that implements it, not only this
   chip. The bus owner must account for all responders before using it, call
   `invalidateDeviceState()` on the other ADS1115 drivers and recover all reset
   devices (TI SBAS444E §7.5.1.2). No other driver call sends it.

## Validation And Reproducibility

Check the [CI runs](https://github.com/janhavelka/ADS1115/actions/workflows/ci.yml)
for the exact revision you plan to use. The workflow covers native tests of
the driver and of the shipped console with a model of the chip, the hardware
test plan against that console, good and with faults,
four Arduino firmware builds, two native ESP-IDF targets, documentation and
package validation.

CI pins PlatformIO Core `6.1.19`, PlatformIO Native `1.2.1`, and the exact
pioarduino espressif32 `55.03.311` release archive. That Arduino platform
supplies Arduino-ESP32 `3.3.11` and bundled ESP-IDF `5.5.5`. The Windows
`scripts/pio.cmd` wrapper uses the existing VS Code-managed PlatformIO
executable and installs no second Core. It defaults package/cache state to
the short `%SystemDrive%\.pio-ads1115` path so another project pinned to an
older pioarduino release cannot replace this project's framework or toolchain
packages and legacy Win32 extraction does not exceed `MAX_PATH`. Callers may
explicitly override `PLATFORMIO_CORE_DIR`; pioarduino `55.03.311` requires
PlatformIO Core 6.1.19 or newer. The native ESP-IDF CI build is pinned to
ESP-IDF `v5.5.5`, the lowest supported version, for both targets, and to `v6.1`
for one more ESP32-S3 build. CI action revisions, runner
images, Doxygen, and the host compiler still vary over time; builds are not
claimed bit-reproducible. Generated core-header metadata uses deterministic
`"unknown"` fallbacks; PlatformIO supplies UTC date/time only when
`SOURCE_DATE_EPOCH` is set, while continuing to report the Git commit and
working-tree status. `scripts/generate_version.py` runs as both `pre:` and
`post:` extra scripts; the `post:` run adds this metadata to project sources
only, so a new commit or a dirty tree does not rebuild the framework.

On Windows hosts with Win32 long-path support disabled, keep the wrapper's
short default or explicitly set `PLATFORMIO_CORE_DIR` to another short,
application-owned directory before the first package installation.

On Windows, replace `python -m platformio` below with `.\scripts\pio.cmd`.
Run native ESP-IDF commands in an environment with the selected IDF SDK active.
Run these checks from the repository root.

```bash
python tools/check_core_timing_guard.py
python scripts/generate_version.py check
python -m platformio test -e native -e native_console
python tools/testkit/check_copy.py
python tools/check_cli_contract.py
python tools/check_driver_tables.py
python tools/check_idf_example_contract.py
python test/hil/run.py
python tools/run_ads1115_hil.py --bench docs/hil/bench.example.json --dry-run --full
python tools/testkit/check_results.py
doxygen Doxyfile
python -m platformio run -e esp32s3dev
python -m platformio run -e esp32s2dev
python -m platformio run -e owner_safe_s3
python -m platformio run -e owner_safe_s2
python -m platformio pkg pack
idf.py -C examples/esp_idf/basic set-target esp32s3 build
idf.py -C examples/esp_idf/basic set-target esp32s2 build
```

PlatformIO package validation uses an explicit release allow-list, verifies
that the tracked generated `Version.h` is present, unpacks the archive, and
compiles the packed core with host C++11 and the packed console with C++17.
Repository-only CI, test, tool, and
reference files remain outside the consumer archive.

For board qualification, use the evidence checklist in [`docs/OPEN_ITEMS.md`](docs/OPEN_ITEMS.md) and the procedure in
[`docs/ADS1115_HARDWARE_VALIDATION_PLAN.md`](docs/ADS1115_HARDWARE_VALIDATION_PLAN.md).
It says how to wire a board and how to run `tools/run_ads1115_hil.py`. No result of
this runner is stored yet.

## Documentation

- [`CHANGELOG.md`](CHANGELOG.md) - release history and 2.0 migration notes
- [Documentation index](docs/README.md) - integration, validation and reference material
- `CONTRIBUTING.md` and `AGENTS.md` - contribution workflow and binding
  engineering rules
- [TI ADS111x Rev. E](https://www.ti.com/lit/ds/symlink/ads1115.pdf) - device specifications.
  The repository keeps a local copy and navigation notes in `docs/reference/`.
- `doxygen Doxyfile` - warning-enforced generated public API reference

## License

MIT License. See `LICENSE`.
