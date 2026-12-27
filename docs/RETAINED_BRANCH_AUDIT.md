# Retained branch review

The branch inventory records the 2026-10-23 review of `main` at
`381236ebfed813cd7a9aca34520ce031d8a0ff6b`. The [individual findings](#historical-findings-reconciled-with-current-source)
were rechecked on 2026-12-27. Both reviews used a clean, synchronized
`main` as their baseline. No retained branch was merged, changed or deleted.

## Decision

No important ADS1115 implementation was found stranded on an unmerged branch.
The only branch with commits outside `main` contains an exploration report and
implementation prompts, not a different driver, tests, or port. Its actionable
software findings have been implemented or superseded. Hardware qualification
remains open in [OPEN_ITEMS.md](OPEN_ITEMS.md); merging the report cannot supply
that evidence.

**Recommendation:** retire the exploration branch as an active work queue after
preserving its tip in a durable archive reference. The four other retained tips
below are already ancestors of `main` and are also retirement candidates. This
is a recommendation, not authorization or a record of branch deletion.

## Exact branch inventory

Counts are `git rev-list --left-right --count <main>...<tip>`: commits only on
the reviewed main, then commits only on the retained tip. All remote branches
were inspected; `origin/HEAD` is a symbolic alias, not another candidate.

| Retained `origin/` branch | Full tip SHA | Main-only / branch-only | Disposition |
| --- | --- | --- | --- |
| `exploration/ads1115-industry-standard` | `d6f163534d59ad8bdd4b597bfd7f64a93615ac94` | 88 / 1 | Unmerged documentation; findings reviewed below. |
| `feature/idf-port` | `4292bc9cd7c2e3639eaca2f92379f3992348a6a1` | 84 / 0 | Already contained; no port implementation to recover. |
| `hardening/ads1115-industry-readiness` | `65f6fdcc5c7b1d4da2d94eec5e4393614598e3f7` | 88 / 0 | Already contained. |
| `hardening/ads1115-industry-standard-p0` | `49e8df9e95a0242758079cb2133c1c8028051668` | 55 / 0 | Already contained. |
| `hardening/tunnelmonitor-suitability-reaudit` | `e84930f1cba3d75d8818eaaae83a08156cff7c7c` | 39 / 0 | Already contained; local branch has the same tip. |

The one unique commit is
`d6f163534d59ad8bdd4b597bfd7f64a93615ac94`. Its long subject begins
`docs: add integration examples, CI evidence, and HIL validation matrix`;
the actual patch changes `AGENTS.md` and adds
`docs/ADS1115_INDUSTRY_STANDARD_EXPLORATION.md`, nine sequenced prompt files,
and their consolidated prompt document. It changes **no** `src/`, `include/`,
`test/`, example, or workflow file. `git cherry <main> <tip>` reports `+`,
which establishes a unique patch, not a missing implementation.

## Historical findings reconciled with current source

**2026-12-27 recheck at [`c4c5c33`](https://github.com/janhavelka/ADS1115/commit/c4c5c336e878758df6ff881097a4d9fe8916b531).**
None of the 13 [original findings](https://github.com/janhavelka/ADS1115/blob/d6f163534d59ad8bdd4b597bfd7f64a93615ac94/docs/ADS1115_INDUSTRY_STANDARD_EXPLORATION.md)
establishes an open driver defect at this revision. H2 and M5 still need
physical evidence for product claims. The [two current readiness defects](functional-audit-2026-12-25.md)
are separate findings. The five retained tips and their ancestry are unchanged.
The counts above remain specific to the October snapshot.

### High severity in the original report

| ID and claim | Verdict and evidence |
| --- | --- |
| H1 · Failed `begin()` hides partial writes | **Fixed.** The [apply steps](../src/ADS1115.cpp#L635-L758) retain the original failure and mark possibly changed hardware dirty. [Initialization tests](../test/test_basic.cpp#L859-L1081) cover failed writes 2 and 3, readback failures and a later failed probe. The registered first-write [address NACK](../test/test_basic.cpp#L2850) and [ambiguous failure](../test/test_basic.cpp#L2925) tests exercise profile apply. See the separate `begin()` checks below. |
| H2 · Release claims exceed hardware evidence | **Claim corrected. Qualification open.** The [1.0 entry](../CHANGELOG.md#100---2026-04-05) now qualifies readiness. The [ESP32-S2 record](../CHANGELOG.md#201---2026-08-05) covers CLI-observable digital behavior at `559933a` only. It cannot establish current board, analog or workload performance. Keep the gaps in [OPEN_ITEMS.md](OPEN_ITEMS.md). |
| H3 · `BUSY` and generic readback errors obscure causes | **Resolved under the current contract.** [Unsupported modes](../src/ADS1115.cpp#L1441-L1453) and [readback mismatches](../src/ADS1115.cpp#L2738-L2758) have distinct errors. `BUSY` still covers active work and an unconsumed result. [Blocking reads](../src/ADS1115.cpp#L1712-L1731) no longer adopt a busy conversion. The proposed blanket OFFLINE rejection conflicts with [passive health](../test/test_basic.cpp#L5434-L5467). |
| H4 · Raw register writes silently invalidate the cache | **Fixed.** [Successful raw writes](../src/ADS1115.cpp#L2571-L2599) mark hardware dirty. Raw CONFIG also requires conversion reconciliation. [Owner reads](../src/ADS1115.cpp#L492-L504) and [scaled reads](../src/ADS1115.cpp#L1680-L1695) require verified state. Immediate register diagnostics remain available. A [definite address NACK](../test/test_basic.cpp#L6243-L6257) leaves clean state intact. |

### Medium severity in the original report

| ID and claim | Verdict and evidence |
| --- | --- |
| M1 · Boolean readiness hides errors | **True for the deprecated overload only.** The [original API](https://github.com/janhavelka/ADS1115/blob/d6f163534d59ad8bdd4b597bfd7f64a93615ac94/include/ADS1115/ADS1115.h#L162-L175) already exposed `readConversionReady(bool&)`. Today both [status-returning forms](../include/ADS1115/ADS1115.h#L545-L577) preserve transport failures. The [tests](../test/test_basic.cpp#L1639-L1703) distinguish them from the lossy wrapper. |
| M2 · `tick()` discards I2C status | **Documented compatibility limit.** [`tick()`](../src/ADS1115.cpp#L1200-L1225) discards the return value. [Tracked transport failures](../test/test_basic.cpp#L1705-L1744) still reach health counters and the last error. Use `service(nowMs)` for immediate status or owner `poll()` for production work. |
| M3 · Optional clock affects more than blocking reads | **Core contract clarified.** [Without a clock hook](../include/ADS1115/Config.h#L270-L281), direct readiness needs advancing service or tick times. Direct transport timestamps are zero and the [settings snapshot](../src/ADS1115.cpp#L1395-L1396) flags the missing hook. The [Arduino](../examples/01_basic_bringup_cli/main.cpp#L213-L232) and [IDF](../examples/esp_idf/basic/main/main.cpp#L485-L498) health displays still label zero as “never”, so a real event at time zero is ambiguous. |
| M4 · Blocking reads flood the bus | **Partly overstated, polling fixed.** The [old retry loop](https://github.com/janhavelka/ADS1115/blob/d6f163534d59ad8bdd4b597bfd7f64a93615ac94/src/ADS1115.cpp#L474-L594) could repeat CONFIG checks while OS was busy. The first successful data read ended the loop. [Current blocking reads](../src/ADS1115.cpp#L1702-L1776) use one-transfer polls, a stalled-clock guard and [rate-limited OS retries](../src/ADS1115.cpp#L854-L896). The adapter must honor its timeout. |
| M5 · ESP-IDF example lacks NACK phase detail | **Backend limitation.** The [transfer callbacks](../examples/esp_idf/basic/main/Ads1115IdfI2cTransport.cpp#L109-L139) use [`mapEspError()`](../examples/esp_idf/basic/main/Ads1115IdfI2cTransport.cpp#L15-L31). The mapper keeps the native error in `detail`. The separate address probe cannot identify the failed phase of a combined transfer. [Mapping limits](IDF_PORT.md#esp-idf-error-mapping-limits) are explicit. Electrical fault tests remain open. |
| M6 · Native edge cases lack coverage | **Coverage added.** Registered tests exercise [invalid inputs](../test/test_basic.cpp#L621-L755), [initialization faults](../test/test_basic.cpp#L859-L1081), [transport errors](../test/test_basic.cpp#L1475-L1541), [signed thresholds and scaling](../test/test_basic.cpp#L3063-L3149), [configuration rollback](../test/test_basic.cpp#L3165-L3212) and [comparator rollback](../test/test_basic.cpp#L3331-L3370). H1 distinguishes direct and shared first-write tests. |

### Low severity in the original report

| ID and claim | Verdict and evidence |
| --- | --- |
| L1 · FreeRTOS-specific core comment | **Editorial, removed.** The old comment introduced no runtime dependency. [Cooperative yield](../src/ADS1115.cpp#L2795-L2799) delegates to an optional application callback. |
| L2 · Differential measurement wording | **Clarification only. Reject the proposed “simultaneous” wording.** [TI SBAS444E](reference/ADS111x_datasheet_revE.pdf) §7.3.1 describes two differential signals. Table 8-3 lists four selectable differential pairs, three sharing AIN3. One pair is selected per conversion. The [README](../README.md#features) distinguishes the two counts. |
| L3 · Static guard misses framework and allocation patterns | **Tooling gap addressed.** The [guard](../tools/check_core_timing_guard.py#L9-L54) checks delay calls, framework headers and types, allocation and logging patterns. [Source scanning](../tools/check_core_timing_guard.py#L79-L107) is lexical and cannot prove the absence of all indirect dependencies. |

### What the recheck covered

The native suite passed all 218 registered tests. Separate temporary C++11
probes injected an ambiguous timeout after applying each of the three
`begin()` writes in turn and a definite address NACK before each write.
Every case preserved the injected code and detail. All three timeouts left
dirty state. Only the first-write address NACK preserved clean state because
no earlier write had succeeded. These six cases used the native fake
and are outside the registered count.

The original branch prompts and test totals describe an earlier implementation.
The current [CI workflow](../.github/workflows/ci.yml) builds the native IDF
example for both ESP32-S2 and ESP32-S3. Board qualification remains separate.

## Work still needed

**P1 for a production qualification claim: execute the existing evidence queue.**
Use [OPEN_ITEMS.md](OPEN_ITEMS.md) as the single queue: current Arduino stack
requalification, final-board analog/strap validation, fault and recovery paths,
shared-bus scheduling/endurance, native-IDF hardware, and comparator/ALERT only
for enabled product profiles. Acceptance requires exact source/build identity,
fixture and wiring, observed statuses and timing, raw artifact location/hash,
and explicit unrun cases using the existing result template. Old green builds,
parser checks, and fake tests cannot close these items.

No additional branch-only software change is recommended from this review. A
new defect discovered during qualification should receive a focused current-main
fix and regression test; do not reopen the complete old prompt sequence.

## Reproduce and complete the retain/retire workflow

Run from the repository root. These comparison commands are read-only; use the
recorded main SHA so future documentation commits do not change the comparison.

```powershell
git status --short --branch
git for-each-ref --format="%(refname:short) %(objectname)" refs/heads refs/remotes/origin
git rev-list --left-right --count 381236ebfed813cd7a9aca34520ce031d8a0ff6b...origin/exploration/ads1115-industry-standard
git cherry 381236ebfed813cd7a9aca34520ce031d8a0ff6b origin/exploration/ads1115-industry-standard
git show --stat d6f163534d59ad8bdd4b597bfd7f64a93615ac94
git show d6f163534d59ad8bdd4b597bfd7f64a93615ac94:docs/ADS1115_INDUSTRY_STANDARD_EXPLORATION.md
git merge-base --is-ancestor origin/feature/idf-port 381236ebfed813cd7a9aca34520ce031d8a0ff6b
```

1. Refresh refs before any later retirement decision and repeat the comparisons
   for every tip in the inventory. A moved tip needs a new review.
2. Preserve any non-ancestor tip with a named archive tag/reference and record
   its full SHA; verify that archive is available remotely before branch removal.
3. Keep open hardware work in the existing queue, independent of branch lifetime.
4. Retire obsolete branch names only as a separate explicit maintenance action.
   No merge or cherry-pick is needed to recover functionality identified here.

## October verification and future CI

The October review checked ancestry, commit counts, patch uniqueness and
changed files, then compared the source, tests, documentation and workflow.
The commands below passed. That review did not run native tests, build
firmware, test hardware or dispatch remote CI.

```powershell
python tools/check_core_timing_guard.py
python tools/check_cli_contract.py
python tools/check_idf_example_contract.py
git diff --check
```

Final documentation whitespace, local Markdown links, and every full commit SHA
were checked and passed. For a future substantial implementation change, reuse CI: native tests
(`.\scripts\pio.cmd test -e native` on Windows), the four Arduino environments
`esp32s3dev`, `esp32s2dev`, `owner_safe_s3`, `owner_safe_s2`, Doxygen, version
metadata, HIL parser/dry-run, package validation, and both native IDF targets.
CI pins PlatformIO 6.1.19 and the digest-pinned ESP-IDF 5.3.5 image. Verify the
exact final implementation commit's terminal CI result; this documentation-only
review does not dispatch remote CI.
