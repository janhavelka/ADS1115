# Fix both ADS1115 conversion readiness defects in one pass

Work in this ADS1115 checkout. Implement, test, review, commit and push both
fixes from the [functional audit](../functional-audit-2026-12-25.md). Finish
the work in this session. Keep the two fixes independently testable. They
share timing state, so review their combined behavior before declaring success.

## Establish the baseline and assign reviewers

1. Read [AGENTS.md](../../AGENTS.md) and any applicable nested instructions.
   Fetch, inspect the current branch, upstream and working tree, and fast-forward
   only if safe. Record the starting SHA. Stay on this branch and preserve
   unrelated work, including changes in shared files. Only the lead edits
   shared files, runs builds and performs Git mutations.
2. Before editing, inspect [CI](../../.github/workflows/ci.yml),
   [platformio.ini](../../platformio.ini), the
   [public contract](../../include/ADS1115/ADS1115.h),
   [timing hooks](../../include/ADS1115/Config.h),
   [implementation](../../src/ADS1115.cpp) and
   [native tests](../../test/test_basic.cpp). The audit was rechecked at
   `c4c5c33`. Work against the current checkout. If a fix has landed since
   then, verify its behavior and fill only remaining gaps.
3. **Spawn two read-only subagents in parallel.** Give the first the continuous
   path and the second the single-shot path. Each must trace the public calls,
   state changes and transport counts, check the relevant TI clauses, and
   propose a failing regression plus a control that would catch an unsafe fix.
   Ask for source locations and counterexamples. Review both reports yourself
   and resolve disagreements against the code, tests and datasheet.
4. Use [TI ADS111x SBAS444E](../reference/ADS111x_datasheet_revE.pdf),
   §§5.5, 7.4.2.1, 7.4.2.2, 8.1.2 and Table 8-3. Verify the edition. The
   [13 historical findings](../RETAINED_BRANCH_AUDIT.md) are outside this
   patch. Keep hardware qualification open. Do not change the bus adapters,
   CLI, build pins, workflows, release versions or generated header.

## Reproduce both failures before fixing them

Run the native baseline. Add focused Unity tests in `test/test_basic.cpp` and
register each with `RUN_TEST` in `main()`. Run them against the unchanged
driver and capture a failing assertion for each defect still present. If a
case already passes, explain which code now satisfies it. Keep failing
intermediate work local. Reuse `FakeBus`, `makeConfig(bus)`, the injected clock,
`modelConversionState = true`, counters and existing fault controls. Seed the
conversion register explicitly. The fake advances its conversion model on
access or `updateFakeConversionState(bus)`, so advance it at the intended
boundaries. It does not generate sample values. Assert public status, readiness,
timing and transfer counts independently of any new private fields.

## 1. Continuous sampling after a CONFIG change

**Required invariant.** A conversion underway finishes with the old settings.
Wait for that conversion to finish and for one complete conversion at the
final settings before indicating freshness. A continuous readiness check
must remain bus-silent. An asserted ALERT/RDY cannot shorten the wait.

- Trace `setDataRate()`, the other `_writeConfigOnly()` callers, `writeConfig()`,
  `_readConversionReadyAt()`, `service()`, `tick()` and `readLatestRaw()`.
  Capture the previous rate before the setter overwrites it. Apply timing
  changes only after a successful CONFIG write. Invalidate cached readiness.
  Share the calculation across the two typed write paths.
- Reuse the guarded period `D(rate) = ceil(worstCaseConversionTimeUs(rate) / 1000)`
  with integer arithmetic. The current bounds are 140 ms at 8 SPS and 3 ms
  at 860 SPS. Two periods of the new rate alone lose the old conversion.
  One conservative bound after a continuous-to-continuous write is
  `max(D(previous), remainingOlderMs, D(new)) + D(new)`. Carry forward only
  the portion for a conversion that could still be running. Never sum whole
  settling delays across writes. Explain the bound used and when it expires.
- Use the clock **after** the write callback. Use wrap-safe elapsed arithmetic
  and explicit validity. Without a clock hook, retain the bound until
  `service(nowMs)` or `tick(nowMs)` arms it. Never credit unknown elapsed time.
  Preserve the existing two-period start after verified continuous initialization
  or replay and the normal one-period cadence after consuming a settled sample.
  Check reset, mode changes, shutdown, unbind and verified recovery for stale state.
- Keep continuous `readRaw()` and `readLatestRaw()` immediate, one transfer
  each. With a clock, keep the original settling deadline across early reads.
  Also allow a full current-rate period after the latest successful read.
  Use the later of those two boundaries without restarting the old slow
  interval on each read. Compare elapsed times safely across wrap. Preserve
  desired profile updates, trust state, dirty diagnostics and rollback.
  Raw `writeRegister16(cmd::REG_CONFIG, ...)` already requires reconciliation.
  Keep that path separate from typed `writeConfig()`.

### Continuous acceptance cases

| Exercise | Required result |
| --- | --- |
| Start continuous at 8 SPS. Immediately switch to 860 SPS, once with `setDataRate()` and separately with `writeConfig()` changing only DR. | From write completion, `OK` and false at +5, +6, +140 and +142 ms. True at +143 ms for the guarded periods above. Zero readiness I2C calls. Consume a sample and check false at +2 and true at +3 ms from consumption. |
| Change 8 → 475 → 860 SPS with a 1 ms gap. Repeat with an intervening MUX or gain change. | The original slower conversion still constrains readiness. Assert false before the safe boundary and true at the documented finite bound. Repeated changes cannot cause unbounded delay after writes stop. |
| In a fresh 8 → 860 SPS case, call `readRaw()` at +6 ms and `readLatestRaw()` at +141 ms. | Both reads return immediately. The first cannot erase the settling guard. The second requires a period after +141 ms. Expect false at +143 ms and true at +144 ms. |
| Exercise a slower final rate, unchanged rate, an already cached ready indication and asserted ALERT/RDY. | Successful mutation clears stale readiness. Preserve two-period settling where sufficient. No GPIO shortcut can report early. |
| Advance time inside the write callback, cross `UINT32_MAX`, then run a separate clockless case. | No pre-callback time is credited. Wrap and an initial timestamp of `UINT32_MAX` work. Clockless direct polls alone cannot advance the timer. External service time can. |
| Inject a definite address NACK, then separately an ambiguous CONFIG failure. Also perform a successful raw CONFIG write. | NACK preserves prior timing and cached settings. Ambiguity preserves the transport error and uncertainty. Raw or uncertain CONFIG requires reconciliation and yields `CONFIG_UNKNOWN` with false on readiness. Verified recovery restores normal behavior. |

## 2. Single-shot bypass read after independently establishing idle

**Required invariant.** Reading the conversion register alone cannot prove
idle. In `readLatestRaw()`, consume cached readiness on success while preserving
the original start time and its validity for an active single shot. Keep the
activity latch until normal readiness logic confirms completion. Avoid adding
a CONFIG read to the bypass, restarting the interval, or making `readConfig()`
mutate driver state. Preserve the existing OS, CONFIG drift and ALERT/RDY rules.

1. With `Config::nowMs`, start a direct 128 SPS single shot, advance 10 ms,
   observe OS idle via `readConfig()`, then call `readLatestRaw()` on seeded
   `0x1234`. Expect one CONVERSION read and raw 4660. With GPIO disabled,
   the next `readConversionReady()` at the **same time** must perform one
   CONFIG read and return `OK` with true. The next `startConversion()` must
   return `IN_PROGRESS` without `service()`, `tick()`, reset or another wait.
   Repeat with a valid owner `startRead()` after confirmation on a fresh
   instance. Complete the owner operation and consume its result exactly once.
2. Exercise repeated early bypasses, including a due CONFIG check with
   matching fields and OS still busy. For this control, extend the fake's
   `modeledConversionCompleteMs` past the 10 ms guard so the CONFIG read
   observes busy. Before the original interval expires,
   readiness must stay false without I2C. While still active, both kinds of
   start must return `BUSY` without a write. Once due and idle, normal polling
   must release the latch. A direct restart before driver confirmation is
   not required. Never clear active state just because a raw sample was read.
3. Inject a bypass transport timeout. Verify original code and detail, unchanged
   output and conversion timing, tracked health and a successful later poll.
   Cover driver-confirmed readiness followed by consumption, wraparound,
   clockless external service timing and CONFIG mismatch. Retain the existing
   ambiguous-write, reconciliation, job and pending-result protections.

## Integrate, challenge and verify

- Keep the framework-neutral C++11 core fixed-memory and bounded. Reuse the
  existing timing and tracked transport helpers. No new public APIs, enum
  values, blocking waits, retries, extra transfers or dependencies. Preserve
  owner transaction budgets, deadlines, cancellation, health accounting and
  bus-silent owner `start*()` calls. Direct `startConversion()` still writes
  CONFIG. Keep continuous owner reads unsupported.
- Update affected Doxygen contracts, stale timing comments, the relevant
  README compatibility text and `CHANGELOG.md` under Unreleased / Fixed.
  Keep the dated audit evidence intact. Distinguish immediate register
  access from a freshness indication and document how to resume direct starts.
- **Audit your own final diff.** Trace every write to the affected timing
  fields and verify success, failed write, failed read, rollback, mode switch,
  wrap, replay and reset paths. Check the regression expectations against TI
  and the public contract independently of the implementation.
- **Spawn a fresh read-only reviewer** for the combined diff against the
  starting SHA, including uncommitted changes. Have it actively seek an early
  freshness indication, stale or permanently blocked state, unintended I2C,
  incorrect recovery, and tests that would pass on the broken code. Resolve
  every finding with evidence, fix confirmed issues and repeat affected checks.
- Run the following from the repository root on Windows. Use only the managed
  PlatformIO wrapper. If its managed executable is missing, follow AGENTS.md.
  Recheck the live CI commands if they changed.

```powershell
python tools/check_core_timing_guard.py
.\scripts\pio.cmd test -e native
g++ -std=c++11 -Wall -Wextra -Wpedantic -Werror -Iinclude -fsyntax-only src/ADS1115.cpp
doxygen Doxyfile
python tools/check_cli_contract.py
python tools/check_idf_example_contract.py
python tools/run_i2c_hil.py --parser-test
python tools/run_i2c_hil.py --dry-run --address 0x48 --address 0x49 --suite targeted
python scripts/generate_version.py check
git diff --check
```

- Stage only your changes, check the staged diff and whitespace, then commit
  and push each completed, passing chunk per AGENTS.md. Keep the same branch.
  Never force-push, publish a release or tag. Confirm upstream synchronization.
- Treat the combined timing changes as a behavior change. Use existing CI for
  the exact final pushed SHA. Check the push run first, dispatch only if needed
  and avoid duplicate runs. Verify terminal results for native tests, docs,
  package validation, all four Arduino environments and both native ESP-IDF
  targets. Fix confirmed failures at their cause and verify the resulting SHA.
  Do not weaken checks or infer hardware success from host tests or dry runs.
- Report the before/after observations for each defect, the chosen timing
  bound, test totals and commands, self-audit and independent review outcomes,
  commit SHA(s), upstream status and exact CI run link and result. State any
  unresolved blockers, unrun checks and remaining hardware evidence limits.
