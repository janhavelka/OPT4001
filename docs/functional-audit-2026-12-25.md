# OPT4001 functional bug audit

2026-12-25 · [`main` at `58bd2843a4cf`](https://github.com/janhavelka/OPT4001/commit/58bd2843a4cfe7540d95e0b886648e824dce291d)

> **2026-12-27 review** · [Two software defects confirmed, one power-down
> scenario conditional on flag retention](audit-triage.md#december-findings).
> The [original assessment](https://github.com/janhavelka/OPT4001/blob/2713a9fa852f38dfe16580239c0df77191c12b84/docs/functional-audit-2026-12-25.md)
> counted all three as confirmed. The dated observations below used a host model.

## Scope and evidence

OPT4001 portable driver lifecycle, configuration rollback, status and freshness paths, bounded poll jobs, numeric/CRC and sample decoding, public contracts, fake transport tests and pinned SBOS993A datasheet

Compiled the unchanged driver with a deterministic standalone C++17 fake bus. The focused probe reproduced all three findings. OFFLINE and an active poll job each returned status OK and didRead=false. A post-write timeout left hardware threshold 1, cached threshold 0 and dirty=false. Two fresh samples with counters 0 and 1 followed by a mode change to power-down caused a third successful read of counter 1. Compared the flag lifetime against the included original SBOS993A PDF page 32, Figure 8-36. No physical hardware was exercised.

The native Unity test binary passed all 172 tests with none ignored. It was built directly from the driver and test sources with MinGW GCC 15.1 on Windows.

[`src/OPT4001.cpp:297-331`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L297-L331) · [`src/OPT4001.cpp:556-657`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L556-L657) · [`src/OPT4001.cpp:818-971`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L818-L971) · [`src/OPT4001.cpp:1396-1419`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1396-L1419) · [`src/OPT4001.cpp:1912-2003`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1912-L2003) · [`src/OPT4001.cpp:2052-2265`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2052-L2265) · [`src/OPT4001.cpp:2359-2446`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2359-L2446) · [`src/OPT4001.cpp:2523-2770`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2523-L2770) · [`src/OPT4001.cpp:2833-2909`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2833-L2909) · [`include/OPT4001/OPT4001.h:189-193`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/include/OPT4001/OPT4001.h#L189-L193) · [`include/OPT4001/OPT4001.h:345-403`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/include/OPT4001/OPT4001.h#L345-L403) · [`test/test_basic.cpp:117-161`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/test/test_basic.cpp#L117-L161) · [`test/test_basic.cpp:3166-3189`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/test/test_basic.cpp#L3166-L3189) · [`docs/reference/OPT4001_datasheet.md:791-802`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/docs/reference/OPT4001_datasheet.md#L791-L802)

## 1. Timing gate masks OFFLINE and active poll-job contention

**Low severity.** The host recheck returned `OK` with `didRead=false` in both cases. This hides status while the gate is closed. No sample is published and the health and job states remain observable separately.

[`include/OPT4001/OPT4001.h:189-193`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/include/OPT4001/OPT4001.h#L189-L193) · [`src/OPT4001.cpp:1097-1121`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1097-L1121) · [`src/OPT4001.cpp:1912-1949`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1912-L1949) · [`src/OPT4001.cpp:2299-2306`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2299-L2306) · [`src/OPT4001.cpp:800-809`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L800-L809)

**Reproduction** Begin in continuous mode with offlineThreshold=1 and a 100 ms conversion time. At the unchanged clock time force an I2C error in readFlags(), then call tryReadFreshSample(). Separately begin normally, startReadSample(), and call tryReadFreshSample() before the conversion gate opens.

**Observed behavior** Both calls returned OK with didRead=false in the probe, masking OFFLINE and BUSY respectively. readSample() and synchronous burst/slot-zero paths share the same readiness helper and can similarly report MEASUREMENT_NOT_READY instead. On these paths the timing gate can return before the transport admission checks. `conversionReady(bool&)` already checks `OFFLINE` before the timing gate. Applications can mistake a latched transport failure or owner conflict for ordinary conversion delay.

**Recommended fix** Check initialized, offline and active poll ownership before the timing and cached-readiness branches for fresh synchronous operations. Apply the same status precedence across all fresh read entry points while retaining poll-job internal access.

**Regression test** Exercise fresh read, try-read and conversionReady immediately after offline latching and while a read job is active with an unelapsed timing gate. Require OFFLINE or BUSY as applicable, no transport callbacks and unchanged cached state.

## 2. First threshold write can change hardware with no dirty indication

**Medium severity.** A transport that committed the low threshold before timing out reproduced the divergence. The caller sees the timeout but cannot rely on the clean indicator to confirm the previous setting.

[`src/OPT4001.cpp:1396-1419`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1396-L1419) · [`src/OPT4001.cpp:2523-2552`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2523-L2552) · [`src/OPT4001.cpp:2660-2669`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2660-L2669) · [`src/OPT4001.cpp:2846-2855`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2846-L2855) · [`test/test_basic.cpp:127-130`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/test/test_basic.cpp#L127-L130) · [`test/test_basic.cpp:3166-3171`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/test/test_basic.cpp#L3166-L3171)

**Reproduction** Call setThresholds({0,1},{0,2}) on an initialized driver. Have the transport apply the first register write to THRESHOLD_L and return I2C_TIMEOUT, representing a transaction whose terminal status is uncertain.

**Observed behavior** The probe returned `I2C_TIMEOUT` after the transport applied low threshold 1. The cached threshold stayed 0 and `hardwareConfigDirty()` remained false. The existing failure tests reject the write before it takes effect. The synchronous and staged measurement setters normally replay the cached low threshold, so this test establishes a changed value only for `setThresholds()`.

**Recommended fix** Record uncertainty whenever a configuration write was attempted and its outcome can include a hardware effect. Distinguish locally rejected calls from uncertain transport completion. Preserve the first dirty error and clear the flag only after successful full reapplication.

**Regression test** Exercise `setThresholds()` with a transport that commits the first register and then returns `I2C_TIMEOUT`. Contrast this with a local rejection before any callback. Require cached desired values to remain intact and hardwareConfigDirty() to indicate uncertainty until recover() succeeds.

## 3. Power-down can admit a duplicate sample if the ready flag persists

**Medium severity.** With the ready flag retained across a configuration write, both `powerDown()` and `setMode(POWER_DOWN)` accepted counter 1 twice on the host. This depends on flag retention, which has not been tested on silicon.

[`src/OPT4001.cpp:1266-1279`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1266-L1279) · [`src/OPT4001.cpp:378-393`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L378-L393) · [`src/OPT4001.cpp:1912-1969`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L1912-L1969) · [`src/OPT4001.cpp:2833-2843`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2833-L2843) · [`src/OPT4001.cpp:2862-2879`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/src/OPT4001.cpp#L2862-L2879) · [`test/test_basic.cpp:147-157`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/test/test_basic.cpp#L147-L157) · [`docs/reference/OPT4001_datasheet.md:794-802`](https://github.com/janhavelka/OPT4001/blob/58bd2843a4cfe7540d95e0b886648e824dce291d/docs/reference/OPT4001_datasheet.md#L794-L802)

**Reproduction** In continuous mode read one fresh sample through FLAGS and then a second through the counter path, which leaves FLAGS latched. Call setMode(POWER_DOWN) or powerDown(), then readSample() without another conversion. The original datasheet page 32 specifies that conversion-ready clears through a read or a nonzero write of register 0x0C.

**Observed behavior** In the probe, the second accepted sample had counter 1 and FLAGS=4. After setMode(POWER_DOWN), readSample() again returned OK with counter 1. Configuration application clears the trusted counter baseline but does not explicitly clear FLAGS. The old flag is accepted as evidence of a newly completed conversion, and the inactive power-down state passes the timing gate. The repository fake clears the ready bit on every configuration write. The duplicate was reproduced in a model that preserves this bit in accordance with the cited flag-clear rules. Confirm that behavior on a device before claiming a hardware failure.

**Recommended fix** Retain or reestablish a trusted counter baseline through compatible configuration changes and explicitly reconcile stale conversion-ready evidence when starting a new acquisition epoch. Avoid consuming unrelated latched flags and account for external hardware-triggered samples in power-down mode.

**Regression test** Model the datasheet flag lifetime by preserving FLAGS across configuration writes. Accept counters 0 and 1 via the initial flag and counter paths, switch to power-down, require no duplicate fresh delivery, then trigger and complete a genuine new conversion and require its changed counter to be accepted.
