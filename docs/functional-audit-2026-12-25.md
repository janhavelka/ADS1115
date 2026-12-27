# ADS1115 functional bug audit

**Both findings stand at medium severity on the direct compatibility API.**
Neither reproduction shows a failure in a standalone owner `startRead()` /
`poll()` / `takeResult()` sequence. A stuck direct conversion can block a
later owner request on the same instance.

The [original audit](https://github.com/janhavelka/ADS1115/blob/66c3634b57bbde5a8ffb0364f7b48003a1786f6f/docs/functional-audit-2026-12-25.md)
covered [`3a1ac30`](https://github.com/janhavelka/ADS1115/commit/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30)
on 2026-12-25. The 2026-12-27 review used
[`c4c5c33`](https://github.com/janhavelka/ADS1115/commit/c4c5c336e878758df6ff881097a4d9fe8916b531).
The driver, public headers and native tests were unchanged between those commits.
The [retained branch review](RETAINED_BRANCH_AUDIT.md) covers the 13 older findings.

## 1. Continuous readiness can be early after a rate increase

**Keep · Medium.** A caller relying on `readConversionReady()` can read a
result from before the change. The [API contract](../include/ADS1115/ADS1115.h#L558-L585)
offers that check for freshness. Calling `readRaw()` or `readLatestRaw()` by
itself deliberately returns the latest register contents. Owner `startRead()`
rejects continuous mode with `UNSUPPORTED_OPERATION`.

### Reproduction and controls

Start each case with an 8 SPS continuous conversion just underway. Change the
rate, then call `readConversionReady()` 5 ms and 6 ms after the final write.

| Successful change | At 5 ms | At 6 ms | Time left on the modeled 8 SPS conversion at the second check |
| --- | --- | --- | --- |
| `setDataRate(SPS_860)` | OK, false | OK, true | 134 ms |
| `writeConfig()` changing only the rate to 860 SPS | OK, false | OK, true | 134 ms |
| `setDataRate()` to 475 SPS, then 860 SPS 1 ms later | OK, false | OK, true | 133 ms |
| Raw `writeRegister16(REG_CONFIG, ...)` to 860 SPS | CONFIG_UNKNOWN, false | CONFIG_UNKNOWN, false | 134 ms |

The [rate setter](../src/ADS1115.cpp#L1920-L1939) and
[`writeConfig()`](../src/ADS1115.cpp#L2012-L2046) update the cached rate.
[Settling](../src/ADS1115.cpp#L2700-L2713) and the
[readiness check](../src/ADS1115.cpp#L1547-L1596) use two periods at that
new rate. At 860 SPS each guarded period rounds to 3 ms. Both checks used
zero I2C transfers. Exclude [raw CONFIG writes](../src/ADS1115.cpp#L2571-L2599)
from this defect. They already force reconciliation.

TI SBAS444E §7.4.2.2 says the current conversion finishes under the old
settings. Section 5.5 allows a 10% slower data rate, giving an 8 SPS period
of up to about 138.9 ms. The [driver](../src/ADS1115.cpp#L194-L204) adds
1 ms. The [fake](../test/test_basic.cpp#L99-L103) rounds that up to
**140 ms**. Even the nominal 125 ms period
exceeds 6 ms. The conversion register holds the last completed result (§8.1.2).
The host test establishes premature readiness. It cannot measure a physical
sample or establish how often a caller would get stale data.

**Fix and regression criterion.** Preserve a bound on the remaining old
conversion across successive typed changes. Allow a full conversion at the
final settings before reporting fresh data. Verify the setter, `writeConfig()`
and rapid sequence separately. Confirm readiness remains blocked after a
successful raw CONFIG write until reconciliation.

## 2. A single-shot bypass read can block the next start

**Keep · Medium.** The original claim of permanent busy was too broad.
The stall persists under direct readiness polling alone. It occurs when
the caller establishes readiness independently, as allowed by the
[`readLatestRaw()` contract](../include/ADS1115/ADS1115.h#L596-L602).

### Reproduction and controls

1. Set `Config::nowMs`, select single-shot mode at 128 SPS and call
   `startConversion()`. Advance by the guarded interval of 10 ms.
2. Check `OS=1` with `readConfig()` (TI SBAS444E §7.4.2.1 and Table 8-3).
   Call `readLatestRaw()` directly. It returned the seeded value `0x1234`.
3. Advance by 1 second three times. At each step `readConversionReady()`
   returned OK with `ready=false` and `startConversion()` returned `BUSY`.
   These calls made no bus transfers. A subsequent owner `startRead()` on
   the same instance also returned `BUSY`.

[`readConfig()`](../src/ADS1115.cpp#L1974-L1982) only reads the register.
A [successful bypass read](../src/ADS1115.cpp#L1650-L1677) clears
`_conversionStartMsValid` while leaving `_conversionStarted` set.
[Direct readiness](../src/ADS1115.cpp#L1560-L1576) rearms an invalid timer
only in continuous mode. Both [direct](../src/ADS1115.cpp#L1441-L1453) and
[owner](../src/ADS1115.cpp#L482-L505) starts still see an active conversion.

| Control | Observed outcome |
| --- | --- |
| Obtain `ready=true` through `readConversionReady()` before the bypass read | The next direct start returned `IN_PROGRESS`. |
| Inject a timeout on the bypass read | The error propagated. Normal readiness polling and restart still worked. |
| After the stall, call [`service(nowMs)`](../src/ADS1115.cpp#L1200-L1225) once | It rearmed the timer. An immediate start still returned `BUSY`. |
| After rearming, wait 10 ms and call either `service()` or `readConversionReady()` | One CONFIG read established idle. The next direct start returned `IN_PROGRESS`. |

**Fix and regression criterion.** Preserve the active single-shot timer
across a bypass read so the next due readiness check can verify OS and release
the active state without `service()`. A conversion-register read alone cannot
prove idle. Also test that a premature bypass cannot authorize an overlapping
start while OS remains busy.

## Verification limits

The Windows native suite passed all 218 cases with
`.\scripts\pio.cmd test -e native`. Separate temporary C++11 probes used
[`FakeBus`](../test/test_basic.cpp#L19-L147) with `modelConversionState=true`,
`makeConfig(bus)`, a seeded conversion register and a controlled clock.
The fake models completion times and OS state. It does not generate ADC codes.
These probes are separate from the registered suite. The existing
[continuous test](../test/test_basic.cpp#L1862-L1887) keeps the rate fixed
and the [direct error tests](../test/test_basic.cpp#L5864-L5906) exercise
failed or mismatched CONFIG reads.

The [checked-in datasheet](reference/ADS111x_datasheet_revE.pdf) and
[TI's ADS1115 datasheet](https://www.ti.com/lit/ds/symlink/ads1115.pdf)
both identify SBAS444E, revised December 2024. No board measurements or
firmware builds were used in this review.
