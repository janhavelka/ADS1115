# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
Dates follow the [published GitHub releases](https://github.com/janhavelka/ADS1115/releases) in UTC.

## [Unreleased]

### Fixed

- `getThresholds()` now treats a mismatching low word as drift even when the
  high read then fails. Observed drift also sets `hardwareConfigDirty()` with
  `READBACK_MISMATCH` and the observed word.
- `setComparatorQueue()` and `writeConfig()` refuse to enable the comparator
  with retained thresholds that are neither ordered nor the conversion-ready
  pattern. They return `INVALID_CONFIG` without bus access. Before, a later
  recovery could verify such a setup.
- `setThresholds()` chooses the write order from the cached pair, so a running
  comparator no longer sees a high threshold at or below the low one. A change
  without such an order is refused with `INVALID_CONFIG`; disable the comparator
  first.
- No apply, recovery or shutdown leaves an enabled comparator with thresholds that
  are not proven, also when it is cancelled, expires or fails. The profile replay
  switches an enabled comparator off first, which is one more transfer, and reads
  both thresholds back before the last CONFIG write turns it on. The replay no
  longer notices a restart of the chip between that readback and this write, see
  `getThresholds()`.
- After a failed, raw or partial threshold write or a CONFIG readback that shows
  other settings, `setThresholds()`, `setComparatorQueue()`, `writeConfig()`, the
  CONFIG setters and direct starts answer `CONFIG_UNKNOWN` without bus access if
  they would leave the comparator on. `disableComparator()` and raw access need no
  proven thresholds.
- A shutdown from `UNKNOWN` trust no longer edits the retained last verified
  profile record.
- `readBlocking()` and `shutdown()` keep the first failure when the clock also
  stalls: as return value, in the terminal result and in the dirty diagnostic.
  `CLOCK_STALLED` then stands in the new `OperationResult::laterStatus`.
- A cancel or deadline between the CONFIG write of a continuous profile and its
  readback now waits the quiet interval (`RECONCILIATION_REQUIRED`) before the
  terminal result, for initialize, apply and recover.
- A final CONFIG readback that shows a converting device after a single-shot
  apply blocks a direct start. The next apply or recovery stops the device first.
- The Arduino example adapters report Wire result 2 as `I2C_ERROR` with detail 2.
  Arduino-ESP32 also returns it for lock and controller failures, so it is no
  proof of an address NACK.
- Continuous readiness now accounts for a slower conversion still running
  across rate changes, repeated CONFIG updates and early register reads.
  An interrupted shutdown or replay can no longer report fresh samples
  from a stopped ADC. Restarting from idle discards old delays, and clockless
  changes preserve time already measured by `service()` or `tick()`.
- Direct single-shot `readLatestRaw()` preserves active timing so ordinary
  readiness polling can confirm completion and allow the next start.
- The Arduino owner example now gives the clock directly to `Wire.begin()`.
  Changing the clock before the first device handle exists can fail on
  Arduino-ESP32 3.3.11. The example also keeps the repeated-start transfer
  together so Wire can release its lock after the read.
- The first poll after a long gap ends an expired operation. Before, a poll 24.9
  to 49.7 days late could still start transfers. Quiet intervals also end after
  such a gap, and an older clock reading no longer ends a direct conversion wait.
- After a failed conversion read, readiness comes from the chip again or, in
  continuous mode, after a new interval.
- A direct conversion whose chip stays busy ends with `TIMEOUT` instead of "not
  ready" for ever. Recovery is then required. This also holds after a failed read
  of the value, and a new start is then refused while the chip reports busy.
- A clock reading older than one the driver already had no longer starts a
  conversion wait or quiet interval, so such a wait cannot end too early. An idle
  `poll()` now counts as a reading too.
- An owner read whose start was confirmed but whose CONFIG check failed or whose
  clock stopped now records the reason in `hardwareConfigDirtyError()`.
- A recovery that finds other settings than the verified ones, for example after
  an unreported reset, no longer returns to `VERIFIED` when it is cancelled,
  expires or fails before its first write. `hardwareConfigDirtyError()` then shows
  `READBACK_MISMATCH` with the observed word.

### Added

- `generalCallReset()` sends the general call reset of the data sheet. It resets
  every device on the bus that supports it, so only the owner of the bus may use
  it. This driver then needs a recovery, other drivers need
  `invalidateDeviceState()` and a recovery.
- `readAlertResponse()` sends the SMBus alert response and returns the address and
  status bit of the device that answered. It needs the new optional `i2cRead`
  callback in `DriverConfig` or `Config`.
- `invalidateDeviceState()` tells the driver, without bus access, that the chip
  may have restarted. Typed reads and direct starts wait for a recovery, a
  shutdown in between does not lift this. The same holds after
  `generalCallReset()`.
- `OperationResult::laterStatus` keeps the first later failure beside the first
  one, for example a deadline that passes during the quiet interval.
- `DriverConfig::clockStepMs` and `Config::clockStepMs` (default 1) lengthen the
  conversion waits for a coarse clock.
- The class documentation lists all calls that write to the chip, and the README
  lists every chip function with its calls. `tools/check_driver_tables.py`
  compares both tables and the literal constant table of the native test with
  the code.

- `examples/README.md`, a list of all console commands in the README, and a PC
  test of the shipped console with a model of the chip (`native_console`).
- New console commands: `config` with all settings of the chip, `status`,
  `result`, `cancel`, `color`, `help <group>`, `help <command>`, `start <mux>`,
  `latest`, `probe <addr>`, `alert`, `busreset`, `busrecover`, `invalidate` and
  `own apply`. `cancel` stops every command that runs.

### Changed

- The console is new and now the same on Arduino and ESP-IDF. It is on the shared
  parts in `examples/common/testkit/`. Every command ends with one line that has
  code, detail and effect, a program can send requests with a checksum, and no
  command blocks the input. The driver codes `BUSY` and `CANCELLED` are shown as
  `DRIVER_BUSY` and `DRIVER_CANCELLED`, because the short words belong to the
  command that runs.
- The hardware test runner is new: `tools/run_ads1115_hil.py`, a table of cases on
  the shared runner in `tools/testkit/`. It sends every command of the console on
  both frameworks, compares all settings after each change, puts them back and gives
  one verdict with an exit code. A restart, a late answer, a missing sample or a
  setting that is not back can no longer pass. The voltages at the inputs come from a
  bench file. CI runs it against the console with a model of the chip, good and with
  faults. `tools/run_i2c_hil.py` and its suites are gone.
- These console words do something else than before:

  | Command | Before | Now |
  | --- | --- | --- |
  | `config`, `cfg` | CONFIG register and remembered settings | All settings, read from the chip |
  | `settings` | The same as `config` | Only the remembered settings |
  | `addr <a>` | Started the driver at this address | Only selects it, then `init` |
  | `raw` | In continuous mode the data register, ready or not | Only a finished conversion, `latest` reads the register at once |
  | `poll` | Said no for ever after an error of the loop | Second name of `ready`, which then says `failed` |
  | `comp` | Mixed chip and remembered settings | Only what the chip has |
  | `comp mode`, `comp pol`, `comp latch`, `comp queue 1`, `comp th`, `comp rdy` | Ran at once | Need `confirm`, because ALERT/RDY may switch something |
  | `wreg`, `config write` | Ran at once | Need `confirm` |
  | `comp disable`, `comp queue disable` | Refused during a job, during a conversion and after a raw write | Work in every state and end the job first |
  | `comp th 0 -32768` | Refused | The limits of the ready pin, the same as `comp rdy` |
  | `own bind` | Kept the remembered profile, took an address | Default settings at the address of `addr` |
  | `own poll` | Without a number too, showed the result | Needs a number, the operation shows its result at its own end |
  | `own init`, `own read` and the others | Ended after 5 s | Wait for `own poll` or `cancel`, at most a day |
  | `stress` | 10 cycles without a number | Needs the number |
  | `selftest` | On ESP-IDF it left other settings | Puts everything back, also the ready pin, and compares |
  | Numbers | Cut or wrapped when too large | Refused |
  | Any command during a job | Partly moved the job on | `BUSY` |

- The examples take the address of the chip from the build define
  `ADS1115_I2C_ADDRESS` in `examples/common/BoardConfig.h`, 0x48 without it. The test
  runner needs a firmware that starts with its chip, the option `--address` of the old
  runner is gone.
- The examples run I2C at 380 kHz instead of 400 kHz, because the ESP32 holds SCL
  low for less than the 1300 ns of Fast mode at 400 kHz.
- The Arduino monitor uses DTR only on the ESP32-S2. Elsewhere DTR and RTS select
  reset and boot mode.
- The version shows the full commit hash, also on ESP-IDF, and `unknown` instead
  of `clean` when Git fails.
- `readRaw()` in continuous mode no longer returns a value from before the last
  start or setting change. It answers `CONVERSION_NOT_READY` until a conversion
  with the present settings is done and `CONFIG_UNKNOWN` while the conversion
  state is uncertain. After that it returns the latest value at any time. Without
  `nowMs` it needs `tick()` or `service()` calls, and latest reads in between do
  not delay it. `readLatestRaw()` still reads at once without a check; use it
  where the old behaviour is wanted.
- `Config::offlineThreshold` 0 now switches the `OFFLINE` label off. Before, it
  acted as 1.
- The ESP-IDF component now requires ESP-IDF 5.5.5 instead of 5.0 or newer. The
  native CI build moved from 5.3.5 to 5.5.5 for both targets. One more build
  checks the ESP32-S3 with ESP-IDF 6.1.
- PlatformIO now applies Git metadata and optional `SOURCE_DATE_EPOCH` time
  to project sources only, avoiding unnecessary framework rebuilds.
- The driver reuses its bound transport settings and candidate thresholds.
  Public signatures are unchanged. Rebuild consumers with the updated headers
  because the private object layout changed.
- Unified the author, copyright and contact metadata for THYMOS Solution
  s.r.o. and Jan Havelka (`info@thymos.cz`).
- Clarified the owner and direct API contracts, analog operating limits,
  continuous sampling and hardware evidence requirements.

### Removed

- Console commands `job`, `job single`, `job apply`, `job poll`, `job cancel` (use
  `own read`, `own apply`, `own poll`, `cancel`), `own cancel` (use `cancel`),
  `stress_mix` (its calls are in `selftest`), `verbose`, `?`, and `ch`, `diff`,
  `gain`, `rate`, `mode` without a value (use `config` or `settings`). Commands in
  upper case are refused.
- The own I2C and console helpers of the examples (`I2cTransport.h`,
  `I2cScanner.h`, `HealthView.h`, `CliStyle.h`, `Log.h` and
  `Ads1115IdfI2cTransport`). `examples/common/Ads1115Bus.h` replaces the
  transport for both frameworks.
- Duplicate compatibility paths, unused example and test state, and a
  redundant serial prompt check. The HIL runner still requires a complete
  prompt for each command.
- The completed readiness prompt and superseded audit copies. The
  documentation index links to the original findings in Git history.

## [2.0.2] - 2026-09-12

### Added

- Added opt-in HIL health snapshots after each completed command, retaining
  timestamped cache-only state/counter/error evidence without advancing jobs
  or consuming results. Missing snapshot evidence fails the associated command.
- Added fault-model regressions for uncertain CONFIG effects, slow-rate and
  continuous-mode drift, stale OS-idle probes, recovery interruption, and
  synchronous clock failures; explicit status-number and four-address guards
  protect compatibility and transport routing.
- Added bounded `own bind/init/read/poll/cancel/recover/shutdown/unbind`
  commands to the diagnostic Arduino CLI and targeted HIL coverage of their
  intermediate, terminal, cancellation, and binding states. The plan restores
  and verifies the clocked compatibility binding before later diagnostic/soak
  commands.

### Fixed

- The HIL runner now rejects partial serial writes immediately, preserves the
  host-side error, and does not read, flush, or issue a follow-up health command
  after incomplete command transmission. A soak that reaches its duration
  without completing a cycle now fails while still running its bounded cleanup.
- The owner-safe README quick start now constructs `DriverConfig` using C++11-
  compatible member assignment, matching the core library's documented minimum
  language level.
- Removed unnecessary scanner console flushes. The native USB flush API can
  discard queued text on a transient disconnected observation; normal queued
  writes retain ordering.
- HIL health capture now checks every complete status/counter/time line and
  any recorded error details, rejecting deleted or partial diagnostic evidence.
- The diagnostic Arduino CLI supplies the desired frequency directly to `Wire.begin`.
  This avoids Arduino-ESP32 3.3.11's false `setClock` failure on a newly opened
  bus with no device handles, which previously stopped initialization before
  any sensor transfer. Native coverage verifies the initialization frequency.
- Example startup bus clear uses open-drain releases, one bounded clock-wait
  deadline, and checks both lines before Wire initialization. Native regressions
  reproduce the former active-HIGH drive and cover held lines and clock wrap.
- The diagnostic `own bind [address]` accepts only 0x48..0x4B, preserves the
  existing binding on rejection, and reports the bound address separately from
  the last initialized address so real missing-device recovery can be tested.
- Owner-cancellation HIL now shares the conservative 8-SPS reconciliation
  delay with other cancellation and cleanup paths. Cleanup accepts an already
  completed cancellation only with matching terminal state/status and no I2C.
- HIL staged-read plans now explicitly arm the post-write conversion wait
  before delaying and requiring completion. The old plans mistook the correct
  zero-callback arm step for a failure.
- Corrected the diagnostic startup message to reflect the adapter's existing
  per-callback Wire timeout configuration.
- Increased the README and production owner example's initialization/recovery
  deadline from 200 ms to 500 ms. With a 20-ms callback cap, the prior budget
  could expire during a valid conservative idle preflight and profile replay.
  Read budgets now include both the extra callback and the wait for one
  readiness retry.
- Aligned the README, ESP-IDF guide, and Doxygen contracts with conditional idle
  verification, persistent conversion uncertainty, owner health timestamps,
  and configuration generations that can advance before a sample read fails.
- Doxygen now selects the root README by path, avoiding duplicate main pages
  from `docs/README.md` with the 1.9.8 version used by CI.
- Unknown write errors now preserve hardware uncertainty by default. Transport
  callbacks must finish synchronously; a callback returning `IN_PROGRESS` maps
  to `INDETERMINATE` with its original detail and counts as a transport failure.
- Raw CONFIG writes, ambiguous CONFIG failures, and continuous-to-single-shot
  transitions retain possible conversion activity independently of the cached
  mode. Recovery and initialization stop uncertain or observed active hardware,
  wait using the conservative 8-SPS bound, and verify idle before full profile
  replay. A potentially stale immediate OS-idle probe cannot bypass this guard.
  Applying a profile from continuous or uncertain activity uses the same path.
- CONFIG drift invalidates the cached conversion timing in both owner and
  compatibility readiness paths. Reconciliation uses the slowest-rate bound and
  retains uncertain activity until explicit idle verification; passive waiting
  alone no longer claims continuous-mode drift is idle.
- `begin()`, `recover()`, and conversion-ready profile application now drive
  timed recovery through a bounded compatibility runner. Required idle waits
  with a missing or stalled clock return an error and remain available for
  explicit owner polling. Diagnostic CLI verification and job polling handle
  these stages and mode transitions.
- Successful `writeConfig()` promotes the normalized settings as the recovery
  target, matching typed setters. Raw register writes retain their diagnostic
  override contract and do not replace the desired profile.
- Legacy poll facades derive `done` from operation activity even when a different
  operation's terminal result is pending; the token remains available exactly
  once through `takeResult()`.
- Public API comments now describe configuration trust, cancellation after
  verified idle, original-error preservation, verified-commit generations, and
  shared clock domains. The README documents the release behavior and pinned
  installation.
- Native builds enable compiler warnings; ESP-IDF component packages explicitly
  exclude local PlatformIO state and HIL logs.
- The Arduino example transport now applies the driver-supplied per-callback
  timeout to each Wire transfer instead of discarding it. It previously relied
  on the single value latched by `initWire()`, so the driver's deadline
  partitioning had no effect on the diagnostic bring-up path. The owner-safe and
  ESP-IDF example transports already honored it.
- The ESP-IDF example `selftest` no longer reports a spurious failure. It called
  `readVoltage()` after `readRaw()` had consumed single-shot readiness, so the
  check always returned `Err::CONVERSION_NOT_READY` on working hardware. It now
  starts and awaits its own conversion, matching the Arduino CLI.
- The abandoned-conversion quiet interval now uses the same signed, wrap-safe
  deadline comparison as every other wait gate in the driver. The previous
  unsigned elapsed-time form treated any backwards step of the supplied clock as
  a completed interval and could release reconciliation early.
- Corrected the ALERT/RDY readiness documentation. The pin is sampled only after
  the conversion interval has elapsed, so it was never an early-readiness
  signal; in single-shot mode an asserted pin substitutes for the CONFIG OS read
  and therefore also skips that read's config-drift check, and in continuous
  mode it has no effect at all.
- A failed or mismatched owner CONFIG readiness poll no longer permanently
  prevents recovery. Bus-silent reconciliation publishes the original error;
  known single-shot activity can clear after its guard, while detected drift
  remains uncertain until recovery explicitly establishes idle.
- An abandoned single-shot conversion is no longer publishable. `_conversionReady`
  is cleared on every non-success exit from the conversion read and on
  cancellation after a verified readiness check.
- Reconciliation now carries its intended terminal state instead of deriving it
  from the error code, so a transport-level `Err::TIMEOUT` inside one callback is
  no longer reported as whole-operation `TIMED_OUT`.
- Conversion-ready ALERT/RDY no longer disables readiness in continuous mode.
  The pin is sampled only after the conversion interval has elapsed, and when it
  is not asserted the timing and OS-bit paths still apply. Previously, binding
  the GPIO made `readConversionReady()` incapable of ever returning true,
  because the datasheet conversion-ready pulse is about 8 us.
- `writeConfig()` normalizes the reserved PGA aliases `110b` and `111b` to the
  canonical `101b` encoding, so the typed cache matches hardware bit for bit.
  Previously the next masked CONFIG comparison raised a spurious
  `Err::READBACK_MISMATCH` and set `hardwareConfigDirty()`.
- Successful direct setters and `setThresholds()` commit their change as the new
  desired profile, so `recover()` and `startRecover()` replay what the operator
  set instead of silently reverting to the profile captured at `bind()`/`begin()`
  while reporting success.
- Direct compatibility readiness polling no longer promotes configuration trust
  to `VERIFIED` or increments the configuration generation from a CONFIG-only
  readback that never read the threshold registers. It still detects CONFIG
  drift; owner-safe typed reads retain their verified-commit behavior.
- Continuous-mode settle windows are honored in three cases that skipped them:
  initialization no longer exempts itself from the two-period settle,
  `readLatestRaw()` no longer resets the settle counter, and a compatibility
  facade driving `poll()` without a monotonic hook now leaves the conversion
  timestamp explicitly unarmed for `tick()`/`service(nowMs)` instead of
  measuring the interval from zero.
- `getThresholds()` no longer overwrites the desired/cache thresholds with a
  diagnostic observation; mismatches invalidate trust and recovery replays the
  committed profile.
- Owner readiness retries are data-rate-bounded instead of polling OS every
  millisecond, and the blocking stopped-clock heuristic no longer falsely trips
  after only 1,024 fast same-tick iterations.
- Initialization transport now contributes to health diagnostics, while state
  remains `UNINIT` until initialization succeeds. Initialization and recovery
  share tracked probe/error mapping; public `probe()` remains untracked.
- Conversion-ready recognition now accepts every datasheet-valid threshold-MSB
  and enabled-queue encoding rather than one convenience-writer profile.
- Owner shutdown now exposes `APPLYING`, commits single-shot mode as desired,
  and restores prior trust after a definite pre-write failure.
- Idle legacy job pollers now report `RESULT_NOT_AVAILABLE`, and unbound
  `getAppliedProfile()` no longer mutates its output.
- Replaced the `UINT32_MAX` conversion-timestamp sentinel with explicit validity,
  preserving real timestamps and wraparound at that value.
- Raw-write address NACK no longer marks clean hardware state dirty.
- Single-shot and continuous-settle timing guards now begin after potentially
  blocking transport callbacks have returned, including owner-polled starts.
- Shutdown now proves OS idle before publishing success, preserves its idle
  guard across zero-budget polls and read errors, retries persistent busy
  indications within the deadline, and reconciles cancellation, timeout, and
  stopped-clock exits bus-silently. Unknown or dirty pre-shutdown hardware uses
  the conservative 8-SPS guard instead of trusting the cached data rate.
- The native fake now has opt-in CONFIG/OS conversion lifecycle behavior,
  post-callback time advancement, and a reset helper that clears every sticky
  status and read mask used by fault-injection tests.
- The HIL raw CONFIG exercise uses the non-converting `0x0583` value.

### Changed

- Documented the remaining release and native ESP-IDF production-example work,
  the intentional acquisition/API limits, and commit-specific CI evidence.
- Documented two datasheet constraints the driver cannot enforce: comparator
  threshold codes must be recalculated when the PGA range changes
  (`setGain()`, `startRead()`), and a latched ALERT/RDY assertion is cleared as
  a side effect of any driver conversion read (`ComparatorLatch`). Added the
  50 us power-up wait and the analog input-impedance caveat to the README
  contract list.
- Removed a vacuously-true CONFIG range check in `writeConfig()`. Every field
  occupies its full encoding space after masking, so the `INVALID_PARAM` branch
  was unreachable; PGA alias normalization is unchanged.
- `service()` no longer duplicates the readiness timing rule. It delegates to
  the readiness path, which already owns the two-period continuous settle.
- Corrected the differential-channel count, the data-rate tolerance wording, the
  continuous-mode settle step, and two missing I2C limits in the datasheet
  reference notes.
- `enableConversionReadyPin()` applies through the shared operation engine, and
  the duplicate synchronous apply/verify implementation (`_applyConfig()`,
  `_verifyConfigReadback()`) is removed. The five hand-rolled copies of the
  conversion-abandon sequence are folded into one helper, and
  `_buildConfigRegister()` delegates to `_buildConfigRegisterFor()`.
- Corrected Doxygen contracts that did not match the implementation: transaction
  counts for `readRaw()` and `readBlocking()`, the readiness time-source
  requirement, `pollApplyConfig()`'s `nowMs`, `setThresholds()` ordering versus
  the conversion-ready pattern, the dirty-state effect of
  `cancelActiveOperation()`, `disableComparator()`'s threshold behavior,
  `getConfig()`'s exposure of the live transport callbacks, and the `Mux`
  "default" marker.
- Reduced the documentation set to durable current contracts: removed completed
  audit backlogs, obsolete internal process material, embedded HIL reports, and
  duplicated validation/evidence tracking while preserving the reusable hardware
  procedures, results template, and datasheet reference corpus.
- Lowered the framework-neutral core and packed-component requirement to C++11,
  added ESP-IDF repository-file exclusions, deterministic build metadata with
  optional `SOURCE_DATE_EPOCH`, and compile-time register/enum contract checks.
- Hardened the native fake, CLI dispatch checker, and HIL plan/classification;
  the full plan now restores a complete nominal profile after benchmarks.
- The owner-safe example now demonstrates two bounded application-owned
  recovery attempts before latching failure.
- Synchronous shutdown requires `Config::nowMs` only for continuous or
  untrusted hardware state. A verified clean single-shot profile keeps its
  clockless write/readback path; if that path observes busy hardware or a
  post-write verification failure, it returns boundedly with owner-driven
  reconciliation still active.

### Removed

- Dead `Err::OFFLINE` guard in `writeRegister16()`; the library never produces
  that status.
- `_jobMux` / `_jobGain`, a second authoritative copy of the MUX and gain already
  held in `_channelRequest` and kept in lockstep by hand across seven use sites.
- Unused `<climits>` include in `src/ADS1115.cpp`.
- The repository root from the ESP-IDF example's `INCLUDE_DIRS`, left behind when
  the example stopped sharing the Arduino CLI sources; nothing resolves through
  it. Doxygen `EXCLUDE_PATTERNS` entries that the explicit `INPUT` list can never
  reach, three of which would have excluded every input under a checkout path
  containing a `test`, `.git` or `.pio` segment.

## [2.0.1] - 2026-08-05

### Fixed

- Kept explicitly staged diagnostic jobs under `job poll` ownership in both
  Arduino and ESP-IDF loops so zero and bounded callback budgets remain
  observable instead of being consumed by background service.
- Gave operator-polled diagnostic jobs their own finite deadline through the
  owner API so serial command round trips cannot consume scheduler-sized job
  deadlines before an explicit completion poll.
- Hardened the HIL gate so exhaustive runs include full and targeted boundary
  coverage, all current error statuses are rejected, self-test skips fail the
  contract, any soak command failure fails the soak, and a failed prerequisite
  plan cannot silently continue into a requested soak.
- Added owner-safe native regressions for profile commit, tokened shutdown,
  recovery after failed initialization, and signed saturation flags; the suite
  now contains 178 tests.
- Propagated fallible Arduino `Wire.begin()` and `Wire.setClock()` setup results
  in both examples and made disabled native ESP-IDF ALERT/RDY pin handling
  compile-time safe.
- Made the Windows PlatformIO wrapper UTF-8-safe and made HIL serial
  reattachment discard stale partial input through an explicit firmware-side
  ASCII CAN handler before accepting a fresh bus-silent version response.
- Isolated the Windows wrapper's PlatformIO package/cache state by default so
  projects pinned to older pioarduino releases cannot replace the 55.03.311
  framework and toolchain packages during a build, and shortened its default
  path to avoid pioarduino archive extraction failures on legacy Win32 paths.
- Made long HIL runs reject invalid acceptance arguments, record skipped and
  partial work, enforce an optional command-latency limit, retain failure
  diagnostics, and always attempt bounded cancellation, recovery, nominal
  profile restoration, and final health capture before exit.
- Fixed the HIL cleanup sequence for a duration cutoff after a confirmed
  conversion start: it now performs the required zero-budget poll to anchor the
  post-callback quiet interval before its bounded delay and terminal poll. If
  reconciliation cannot be proven terminal, cleanup records the remaining work
  as `NOT_RUN` instead of unsafely switching devices or replaying configuration.
- Added exhaustive real-hardware coverage for post-write cancellation,
  bus-silent reconciliation, dirty-state visibility, and verified profile
  recovery; both populated devices passed the expanded contract.
- Asserted DTR for ESP32-S2/S3 native USB CDC monitoring and HIL sessions;
  leaving DTR deasserted allowed COM enumeration but silently blocked the
  diagnostic CLI on pioarduino 55.03.311.
- Fixed the PlatformIO release archive so it includes the required generated
  `Version.h`, and made CI unpack and compile the actual packed core.
- Made the CI package filename derive from `library.json` so release version
  bumps cannot leave stale artifact names in the workflow.
- Extended the native ESP-IDF contract guard to retain its required `vfs`
  component.

### Changed

- Exact-pinned Arduino example builds to pioarduino `platform-espressif32`
  `55.03.311` (Arduino-ESP32 `3.3.11`, bundled ESP-IDF `5.5.5`), corrected the
  ESP32-S2 upload reset token for esptool 5, and made the diagnostic version
  output and HIL gate verify the exact runtime framework stack. The native
  ESP-IDF CI baseline remains independently pinned to `v5.3.5`.
- Reduced the active documentation set to current API, portability, and
  hardware-validation guidance; removed product-specific and superseded HIL
  material while preserving the datasheet/reference corpus.
- Upgraded GitHub Actions to the Node 24 generations of checkout, cache, and
  setup-python and removed the now-completed CI-maintenance backlog.
- Scoped the version generator to this library by removing a dormant
  TunnelMonitor dependency-pin parser and generated-header branch.
- Documented owner-loop terminal handling, transport callback obligations,
  address/profile changes, deadlines, sample validity/timestamps, cancellation,
  and migration constraints in the README and installed public headers.
- Made Doxygen extract documented public contracts only, fail on undocumented
  or malformed contracts and unresolved references, and run as an explicit CI
  job.
- Preserved both the full and curated datasheet-derived Markdown transcript
  corpus for human and AI-assisted contract review.
- Aligned contributor, security, Doxygen, and engineering-contract
  documentation with the 2.0 owner-safe lifecycle.
- Simplified mandatory configuration verification, framework-neutral native
  tests, example transport helpers, source filters, and core guard logic
  without changing the public compatibility surface.
- Reused the compatibility voltage helper's single PGA/LSB lookup instead of
  maintaining a duplicate internal table, without changing API behavior.
- Recorded external ESP32-S2 Arduino diagnostic HIL evidence for clean firmware
  commit `559933a` on pioarduino `55.03.311` as record
  `ads1115_559933a_20260804`. It covers CLI-observable digital behavior only.

### Removed

- Removed five unreferenced Arduino example helper headers, unused scanner,
  styling, logging, and board constants, and one unused private core helper.
- Removed historical HIL transcripts/summaries, superseded fixture notes,
  completed audit/release material, and product-specific TunnelMonitor backlog
  from the active library tree.
- Removed the legacy unclassified HIL capture helper; the classified runner is
  now the single supported serial validation path.
- Removed a dead operation timestamp, unused Arduino/Wire native-test stubs,
  one-file logging configuration shim, redundant CMake version-header
  generation, and the unbuilt TI registry example snapshot.

## [2.0.0] - 2026-07-22

**Compatibility**

- Existing error enum numeric values remain unchanged; `CANCELLED`,
  `CONFIG_UNKNOWN`, `RESULT_NOT_AVAILABLE`, `TOKEN_MISMATCH`, and
  `INDETERMINATE` are appended.
- The 1.x `Config`, blocking, direct setter/register, and staged-job APIs remain
  available for diagnostic/source migration, but lifecycle, verification,
  health admission, continuous reads, and shutdown behavior changed. Review
  "Migrating From 1.x And Advanced Diagnostics" in `README.md` before updating
  production callers.

### Added

- Fixed-memory owner API: `bind()`, tokened `startInitialize()`,
  `startApplyProfile()`, `startRecover()`, `startRead()`, `startShutdown()`,
  transaction-budgeted `poll()`, bus-silent `cancelActiveOperation()`,
  exactly-once `takeResult()`, and bus-silent `unbind()`.
- `DriverConfig`, complete `DeviceProfile` / `ComparatorProfile`, and typed
  `ChannelRequest` contracts with validation before I2C.
- Explicit `ConfigurationState`, configuration generation, `OperationKind`,
  `OperationState`, `OperationToken`, cancellation disposition, and terminal
  hardware-uncertainty reporting.
- Atomic `SampleResult` provenance: raw code, rounded ADC-input microvolts,
  application channel ID, MUX, PGA, data rate, flags, verified configuration
  generation, and successful-sample sequence.
- Pure bounded helpers for profile/request validation, SPS lookup, worst-case
  conversion time, gain full scale, integer microvolt conversion, MUX input
  mapping, and multi-channel deadline derivation.
- Native fault injection for applied-then-error writes, token/result lifetime,
  per-poll budgets, deadline reconciliation, cancellation after each effect
  stage, unknown configuration, passive health, verified shutdown, continuous
  settling, active-conversion rebind rejection, owner-time health timestamps,
  post-callback abandoned-conversion timing, multi-callback deadline
  partitioning, staged terminal acknowledgement, threshold-profile trust, and
  bus-silent teardown. The native suite now contains 174 tests.
- A compiled owner-safe Arduino example with a static shared-bus mutex,
  deadline-aware callback timeout policy, and one callback per owner-loop pass.

### Changed

- Owner initialization/recovery always writes and reads back both thresholds
  plus masked CONFIG fields. ADS1115 reachability/readback remains plausibility,
  not chip identity.
- Owner single-shot reads verify CONFIG before reading conversion data and
  publish samples only from `VERIFIED`, clean configuration state.
- Whole-operation deadlines partition the remaining time across each poll's
  callback budget, so the sum of callback timeout caps cannot exceed the
  remaining boundary. Conversion waits consume no transport budget.
- Cancel/timeout after a confirmed or ambiguous start now enters bus-silent
  wait-idle reconciliation timed from the first post-callback owner poll;
  abandoned conversions cannot be reused under a new MUX or gain.
- Health `OFFLINE` is now a passive diagnostic threshold. It no longer denies
  owner-authorized transport callbacks or owns recovery admission.
- `end()` is bus-silent. Hardware idle is requested explicitly through
  `startShutdown()` or the synchronous `shutdown()` compatibility facade.
- Compatibility `begin()` now performs mandatory readback regardless of the
  supplied `strictInitVerify` value. The field remains for source migration.
- Direct typed/raw mutation APIs are classified as advanced diagnostics and
  move configuration trust to `UNKNOWN`/dirty until verified replay.
- Diagnostic CLIs now complete typed mutations with a bounded full
  apply/readback, acknowledge staged terminal tokens, and test continuous mode
  through latest-raw success plus explicit scaled-read rejection.
- Production acquisition is fixed-profile single-shot OS polling. Continuous
  latest-register and ALERT/RDY GPIO paths remain diagnostic; continuous timing
  now accounts for -10% rate tolerance and two settling periods after change.
- PlatformIO Core is pinned to `6.1.19`, PlatformIO Native to `1.2.1`,
  pioarduino espressif32 to the exact `54.03.20` archive, and ESP-IDF CI to the
  `v5.3.5` image digest. Host runner/compiler variability remains explicit.

**Validation limits**

- No 2.0 hardware evidence at release. Final boards, analog accuracy, shared-bus
  contention, cancellation/timeout, electrical faults, and production workload
  all still require current evidence.

## [1.2.0] - 2026-06-25

### Added
- Appended `Err::CLOCK_STALLED` for blocking waits whose injected monotonic
  clock does not advance.
- `SettingsSnapshot::hardwareConfigDirtyAddress` for preserving the address
  associated with dirty hardware/cache diagnostics.
- HIL runner `--fail-on-unknown`, contract/evidence verdict reporting, and
  summary-anchored `stress_mix` failure parsing.

### Changed
- `readBlocking()` now waits for a fresh continuous-mode sample instead of
  returning the latest continuous conversion register immediately.
- `startApplyConfigJob()` now supports normal continuous-mode conversion state
  and only rejects active single-shot conversions.
- The ESP-IDF diagnostic example now supports `addr <0x48..0x4B>`, reports
  dirty/timebase settings fields, and uses `service(nowMs)` for observable
  periodic driver work.
- `bool conversionReady()` is now explicitly marked compatibility-only;
  examples and normal tests use `readConversionReady(bool&)`.
- HIL runner analog/electrical evidence gaps are reported as
  `EVIDENCE_REQUIRED`; `UNKNOWN` is reserved for genuinely ambiguous runner
  outcomes.
- Release-facing docs now collapse obsolete HIL reports and tracked local
  summaries into one compact validation summary.

### Fixed
- First poll-single-shot CONFIG write failures no longer mark hardware/cache
  dirty for definite address absence.
- `stress_mix` HIL validation no longer accepts an earlier progress `fail=0`
  when the final summary reports failures.

## [1.1.0] - 2026-06-03

### Added
- ESP-IDF component metadata, generated-version CMake support, and a native
  ESP-IDF `i2c_master` example with full bring-up CLI command parity.
- `tools/check_idf_example_contract.py` to guard ESP-IDF example structure,
  native-driver dependencies, and CLI parity.
- `SettingsSnapshot` struct for reading cached configuration and runtime state without I2C.
- `getSettings(SettingsSnapshot&)` method to populate a settings snapshot.
- `Status::is(Err)` method for type-safe error code comparison.
- `Status::operator bool()` explicit conversion for concise success checks.
- `readRegister()` and `writeRegister()` compatibility aliases for `readRegister16()` / `writeRegister16()`.
- `readConversionReady(bool&)` for conversion readiness checks with explicit transport error reporting.
- `conversionReady(bool&)` status-returning alias while keeping the existing bool-only convenience overload.
- `service(uint32_t)` status-returning periodic service while keeping `tick(uint32_t)` for compatibility.
- `shutdown()` public API for explicit best-effort single-shot idle handling before `end()`.
- `readLatestRaw(int16_t&)` for continuous-mode latest-register reads without promising a fresh sample.
- `Config::strictInitVerify` for optional writable-register read-back plausibility checks.
- `hardwareConfigDirty()` and `hardwareConfigDirtyError()` diagnostics for partial apply and raw diagnostic writes.
- Appended `Err::OFFLINE`, `Err::UNSUPPORTED_OPERATION`, `Err::READBACK_MISMATCH`, and `Err::HARDWARE_CONFIG_DIRTY` without reordering existing status values.
- Datasheet PGA alias handling for raw CONFIG writes: encodings `110` and `111` are accepted as `+/-0.256 V`.
- Native coverage for register-modeled conversion reads, readiness failures, ALERT/RDY readiness, setter rollback, register validation, and stalled-clock blocking timeouts.
- Native coverage proving latched `OFFLINE` blocks normal I2C operations without touching the bus while `recover()` remains the explicit recovery path.
- Native coverage for invalid config boundaries, tracked I2C status taxonomy, strict read-back recover branches, signed threshold/scaling boundaries, setter rollback variants, and dirty-state preservation.
- Version metadata checks now verify `library.json`, `idf_component.yml`, `Doxyfile`, and generated `Version.h` agree.
- Limited COM19 HIL evidence for address handling, restore sequencing,
  initialized-address selftests, and short stress runs. The superseded fixture
  material was pruned in the later repository cleanup.

### Changed
- Driver core timing/yield ownership moved fully behind application callbacks;
  Arduino examples now provide explicit timing hooks instead of relying on core fallbacks.
- Doxyfile project metadata now matches `library.json`.
- Core guard script now rejects framework leakage and dynamic allocation patterns
  in `include/` and `src/`, including Arduino/Wire symbols, ESP-IDF/FreeRTOS
  symbols, logging calls, `std::string`, `std::vector`, and heap allocation.
- Reference documentation now uses a human-readable vendor PDF name and separates compact chip notes from full PDF extraction under `docs/reference/extracted-md/` and `docs/reference/pdf-extracted-md/`.
- Explicit recovery bypass internals now use the shared `ScopedOfflineI2cAllowance` / `_reassertOfflineLatch()` procedure so failed recovery attempts that begin from `OFFLINE` keep the latch asserted.
- Continuous-mode readiness now tracks the configured data-rate interval instead of reporting ready immediately.
- CLI `poll`, `selftest`, and mixed stress paths now handle `Err::IN_PROGRESS` correctly and preserve readiness I2C errors.
- README now documents conversion, configuration, comparator, ALERT/RDY, and configuration constraint APIs.
- `begin()` failure now clears stale cached configuration/runtime state, and successful startup no longer seeds runtime health counters.
- Health behavior is now standardized on latched `OFFLINE`: normal public I2C operations return `Err::OFFLINE` with `Driver is offline; call recover()` and do not touch I2C until `recover()` succeeds.
- Hardware validation wording now uses pending evidence rows instead of implying
  fresh HIL coverage.
- The ESP-IDF example now exposes the same user-visible commands, help,
  diagnostics, status output, register access, comparator controls, stress
  paths, and self-test flow as the Arduino CLI without including Arduino CLI
  sources or compatibility facades.
- `examples/common/` is now Arduino example glue only; the IDF example owns its
  native stdio CLI, GPIO, timing, scan, and transport code.
- Release-facing documentation now has an explicit `docs/README.md` index that
  points to current guidance and the retained reference corpus.
- README validation wording now distinguishes limited COM19 HIL evidence from
  hardware validation that remains pending.

### Fixed
- Typed config and comparator setters no longer commit cached configuration changes when their I2C writes fail.
- Raw register helpers now reject pointers outside the ADS1115 `0x00..0x03` map, and reject conversion-register writes to read-only `0x00`, before touching the bus.
- Example diagnostic error strings now include granular `I2C_*` status codes.
- `readBlocking()` now has a finite escape path if an injected clock hook stops advancing.
- Arduino CLI address selection now preserves the previously initialized driver
  and transport callbacks when probing an absent requested address.
- HIL capture waits for the CLI prompt before sending the next command, avoiding
  overlapped long-running stress commands.

## [1.0.0] - 2026-04-05

Includes work tagged v0.2.1, v0.3.0 and v0.4.0 without separate GitHub releases.

### Added

- Public lifecycle introspection helpers: `isInitialized()` and `getConfig()`.
- Public tracked raw-register helpers: `readRegister16()` and `writeRegister16()`.
- `Err::MEASUREMENT_NOT_READY` alias for cross-library uniformity.
- Granular I2C transport status codes: `I2C_NACK_ADDR`, `I2C_NACK_DATA`, `I2C_TIMEOUT`, and `I2C_BUS`.
- `CommandHandler.h` example helper for serial command parsing (`cmd::readLine`, `cmd::match`, `cmd::parseInt`).
- `HealthDiag.h` example helper with verbose health diagnostics, color-coded output, snapshots, diffs, and `HealthMonitor` class for continuous monitoring.

### Changed

- Promoted to v1.0.0 as a feature-complete, production-oriented API-stable candidate pending dated hardware validation evidence.
- Hardware/build validation status must be tracked through explicit run logs,
  not inferred from this changelog entry.

**Earlier development work**

- `end()` now best-effort returns the ADC to single-shot idle and clears cached conversion state.
- `recover()` now clears conversion state and re-applies cached configuration after the tracked probe succeeds.
- Bringup CLI now exposes `reg` / `wreg` diagnostics for raw register inspection and service writes.
- Documented the newer transport contract in the README, including granular `I2C_*` status mapping, `i2cUser` usage, and manager-owned timeout guidance.
- `examples/common/I2cTransport.h` now uses `TwoWire*` via `i2cUser`, validates buffer parameters, and treats per-call `timeoutMs` as advisory.
- Added native coverage for raw transport parameter validation.
- `I2cScanner.h` upgraded: advanced table-format scan, bus recovery via `recoverBus()`, timeout support, yield() calls, common address hints, `LOG_SERIAL` macro usage.
- `I2cTransport.h` upgraded: `TwoWire*` via user pointer (no global Wire), null pointer checks, 128-byte buffer validation, detailed per-error-code mapping, `ARDUINO_ARCH_ESP32` guards.
- `BusDiag.h` updated to use `i2c_scanner::scan(Wire)` and include `<Wire.h>`.
- `Log.h`: added `LOGV` runtime-verbose macro, ESP32-S3 USB CDC delay in `log_begin()`.
- `BuildConfig.h`: added Doxygen header comment block.
- `main.cpp` example updated to use `bus_diag::scan()`, set `cfg.i2cUser = &Wire`, corrected includes.

### Fixed

- `_i2cWriteRaw()` and `_i2cWriteReadRaw()` now reject null and zero-length transactions before calling the injected transport.

## [0.2.0] - 2026-03-01

### Changed
- Unified `01_basic_bringup_cli` command behavior and operator-facing output clarity.
- Updated `docs/IDF_PORT.md` to reflect current timing-hook architecture and no direct core timing calls in driver core.

### Fixed
- CLI reporting consistency for probe/stress/health paths in the bringup example.

## [0.1.2] - 2026-02-28

### Added
- Unified example framework helpers under `examples/common/*` (`BuildConfig`, `BusDiag`, `CliShell`, `HealthView`, `TransportAdapter`).
- `docs/IDF_PORT.md` for standardized ESP-IDF portability guidance.
- CLI/timing contract checks via `tools/check_cli_contract.py` and `tools/check_core_timing_guard.py`.

### Changed
- Consolidated example workflow to canonical `examples/01_basic_bringup_cli`.
- Aligned CI/test layout to the shared unification profile (`test/test_basic.cpp`, platform and workflow updates).

## [0.1.1] - 2026-02-22

### Fixed
- `readBlocking()` tight CPU spin loop without `yield()` — could trigger ESP32 watchdog timeout at low data rates (up to 130 ms at 8 SPS)
- `readBlocking()` stale deadline calculation when joining an already-running conversion (BUSY path)
- `readBlocking()` not clearing `_conversionStarted` on timeout — caused all subsequent `startConversion()` calls to permanently return BUSY
- `int16_t compThresholdLow` default `0x8000` narrowing conversion — changed to portable `-32768`
- `enableConversionReadyPin()` same narrowing fix for high threshold assignment
- Example CLI unbounded serial input buffer — capped at 128 characters to prevent heap exhaustion
- Example CLI unbounded `read N` / `stress N` iteration count — capped at 10 000 / 100 000
- Test `RUN_TEST` macro missing `try` block — was a syntax error
- Test assertions used `assert()` which calls `abort()` — replaced with throwing macros that report file and line
- Test Arduino.h stub missing `#include <string>` and `yield()` stub
- Test Wire.h stub `write(uint8_t)` buffer overflow — added bounds check
- Test Wire.h stub `write(buf, len)` returned `len` instead of actual bytes written
- Test Wire.h stub `available()` unsigned underflow when `_rxIdx > _rxLen`

## [0.1.0] - 2026-01-20

### Added
- ADS1115 driver with injected I2C transport and health tracking
- Single-shot and continuous conversion APIs with voltage helpers
- Comparator configuration and ALERT/RDY support
- Bringup CLI example for ESP32-S2 / ESP32-S3

[Unreleased]: https://github.com/janhavelka/ADS1115/compare/v2.0.2...HEAD
[2.0.2]: https://github.com/janhavelka/ADS1115/compare/v2.0.1...v2.0.2
[2.0.1]: https://github.com/janhavelka/ADS1115/compare/v2.0.0...v2.0.1
[2.0.0]: https://github.com/janhavelka/ADS1115/compare/v1.2.0...v2.0.0
[1.2.0]: https://github.com/janhavelka/ADS1115/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/janhavelka/ADS1115/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/janhavelka/ADS1115/compare/v0.2.0...v1.0.0
[0.2.0]: https://github.com/janhavelka/ADS1115/compare/v0.1.2...v0.2.0
[0.1.2]: https://github.com/janhavelka/ADS1115/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/janhavelka/ADS1115/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/janhavelka/ADS1115/releases/tag/v0.1.0
