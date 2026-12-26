# ADS1115 functional bug audit

2026-12-25 · [`main` at `3a1ac30b6e16`](https://github.com/janhavelka/ADS1115/commit/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30)

**2 confirmed functional bugs.**

## Scope and evidence

Framework-neutral driver lifecycle, tokened initialization, profile application, recovery, cancellation, deadline enforcement, sample provenance, register and compatibility acquisition paths, comparator settings, scaling and health tracking. Reviewed public API contracts, native test cases, CI workflow and checked-in ADS1115 datasheet reference.

Compiled the checked-in core as C++11 using g++ with a local injected register backend and monotonic clock. Two focused probes reproduced the readiness errors below. The 8-to-860 SPS transition reported ready after 6 ms despite the old conversion period, and a single-shot read after observing OS idle returned raw 4660 but left readiness false and the next conversion start BUSY. Datasheet section 7.4.2 confirms that the current continuous conversion finishes at its previous settings. Remaining paths were reviewed statically. Full native, SDK and hardware suites were not run.

[`src/ADS1115.cpp:188-301`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L188-L301) · [`src/ADS1115.cpp:380-535`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L380-L535) · [`src/ADS1115.cpp:537-1019`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L537-L1019) · [`src/ADS1115.cpp:1441-1799`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L1441-L1799) · [`src/ADS1115.cpp:2507-2694`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L2507-L2694) · [`test/test_basic.cpp:5864-5906`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/test/test_basic.cpp#L5864-L5906) · [`.github/workflows/ci.yml:50-81`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/.github/workflows/ci.yml#L50-L81)

## 1. Continuous readiness is premature after increasing data rate

**Medium severity.** The fake bus was still on its 139 ms conversion when the driver reported ready at 6 ms. The risk is a stale sample during a rate increase. This test did not observe a physical ADC.

[`src/ADS1115.cpp:1920-1939`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L1920-L1939) · [`src/ADS1115.cpp:2700-2713`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L2700-L2713) · [`src/ADS1115.cpp:1577-1595`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L1577-L1595) · [`src/ADS1115.cpp:2344-2347`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L2344-L2347) · [`docs/reference/pdf-extracted-md/ADS111x_datasheet_revE.md:1127-1130`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/docs/reference/pdf-extracted-md/ADS111x_datasheet_revE.md#L1127-L1130) · [`include/ADS1115/ADS1115.h:558-565`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/include/ADS1115/ADS1115.h#L558-L565)

**Reproduction** Initialize continuous conversion at 8 SPS and call setDataRate(SPS_860) just after an old conversion starts. Advance the clock by 6 ms and call readConversionReady() before reading the conversion register.

**Observed behavior** The driver reports a fresh sample after two rounded 860 SPS periods. The device may still be completing an 8 SPS conversion for up to about 139 ms before starting the first conversion at the new setting, so a caller can read an old sample while believing the new configuration has settled.

**Recommended fix** Retain the prior in-flight conversion bound when committing a continuous configuration change. Require a conservative old-conversion remainder plus one new conversion period, including repeated mutations and raw CONFIG writes.

**Regression test** Model a continuous 8 SPS conversion underway during a successful switch to 860 SPS. Verify readiness stays false through the old period and becomes true only after a new-period completion. Repeat via writeConfig() and rapid successive rate changes.

## 2. Single-shot latest read can block subsequent direct starts

**Medium severity.** The direct single-shot path can stall after an externally verified read. The driver can recover through `service()` or `tick()`, which rearms the timer for the next readiness check.

[`include/ADS1115/ADS1115.h:596-602`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/include/ADS1115/ADS1115.h#L596-L602) · [`src/ADS1115.cpp:1560-1575`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L1560-L1575) · [`src/ADS1115.cpp:1650-1677`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L1650-L1677) · [`src/ADS1115.cpp:1441-1453`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L1441-L1453) · [`src/ADS1115.cpp:2405-2409`](https://github.com/janhavelka/ADS1115/blob/3a1ac30b6e16f1e7da15e5f98dd524ee9f688c30/src/ADS1115.cpp#L2405-L2409)

**Reproduction** Using Config::nowMs, start a direct single-shot conversion, wait its conversion interval, independently verify OS idle with readConfig(), then use the documented readLatestRaw() bypass. Advance the clock and call readConversionReady() or startConversion() again.

**Observed behavior** The raw value is returned and `_conversionStartMsValid` is cleared while `_conversionStarted` remains true. Direct readiness polling cannot rearm the timestamp, so a new direct start reports `BUSY`. In the host retest, one `service()` call rearmed the timer and another after a full conversion interval allowed the next start.

**Recommended fix** Maintain a valid in-flight timestamp until the driver explicitly verifies hardware idle, or reconcile and clear the single-shot activity latch when consuming an externally established ready sample. Ensure readiness polling can recover the latch without a separate service call.

**Regression test** With a clock callback and fake device reporting OS idle, start a conversion, read CONFIG to establish readiness, call readLatestRaw(), and verify the next acquisition can proceed through the regular direct API without tick(), rebind or recovery.
