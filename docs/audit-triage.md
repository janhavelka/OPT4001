# OPT4001 audit triage

Reviewed 2026-12-27 against [`main` at `2713a9f`](https://github.com/janhavelka/OPT4001/tree/2713a9fa852f38dfe16580239c0df77191c12b84).

## What remains actionable

Keep **two software defects** from the [December audit](functional-audit-2026-12-25.md).
The third finding needs a device trace to establish what happens across a
successful power-down. The [September report](code_audit.md) covers 47 earlier
IDs and nine follow-ups. None warrants reopening as originally scoped.

| December ID | Decision | Impact and next check |
| --- | --- | --- |
| [2](#2-first-threshold-write) | **Keep · medium** | A first write can change the threshold before timing out. Mark the configuration dirty when either threshold-setting path leaves the outcome uncertain. |
| [1](#1-status-before-a-fresh-read) | **Keep · low** | Fresh reads can hide `OFFLINE` or `BUSY` while waiting. Enforce the documented status before checking readiness. The bus remains protected. |
| [3](#3-freshness-across-power-down) | **Conditional** | A stale ready bit can admit an old sample after power-down. Confirm flag and output retention on hardware before assigning field severity. |

The [additional observations](#additional-observations) cover a duplicate
after failed recovery, a maximum-timeout edge case, a stuck watch session
and a false HIL pass. The recovery case reproduced **without a mode write**.

Jump to the older [driver findings](#driver-and-native-tests),
[examples and tooling](#examples-and-tooling), [follow-ups](#nine-follow-ups-and-two-additional-readiness-fixes)
or [disputed claims](#ten-disputed-claims-in-the-original-appendix).

## December findings

The driver and test sources match the December baseline `58bd284`. The checks
below used the unchanged driver with [the native fake](../test/test_basic.cpp#L38-L236),
continuous mode, a 100 ms conversion time and a controlled clock. The probes
wrapped the write callback for two specific experiments. One returned a timeout
after a successful low-threshold store. The other restored the previous ready
bit after the fake wrote CONFIGURATION. Each experiment also ran without the
injected behavior.

### 1. Status before a fresh read

**Confirmed status inconsistency.** The [public contract](../include/OPT4001/OPT4001.h#L186-L193)
promises `OFFLINE` for normal I2C operations. The [poll contract](integration/driver-contracts.md#poll-chunked-jobs)
reserves tracked I2C for the owner. With `offlineThreshold=1`, fail one
`readFlags()` call. In a separate run, call `startReadSample()` on a healthy
device. Make the nonblocking calls below at the initial timestamp, then run
the blocking check with an advancing clock. The same results occurred during
the retry interval after a readiness miss.

| Call while waiting | Offline | Active read job |
| --- | --- | --- |
| `tryReadFreshSample()` | `OK`, no sample | `OK`, no sample |
| `readSample()`, `readBurst()`, `readSampleSlot(0)` | `MEASUREMENT_NOT_READY` | `MEASUREMENT_NOT_READY` |
| `conversionReady(bool&)` | `OFFLINE`, false | `OK`, false |
| `readFreshBlocking(sample, 2)` with a 1 ms advance per yield | `TIMEOUT` | `TIMEOUT` |

[`_refreshReadinessEvidence()`](../src/OPT4001.cpp#L1912-L1949) can return before
[the transport checks](../src/OPT4001.cpp#L2299-L2312). Once the gate opened,
the try-read returned `OFFLINE` or `BUSY`. With readiness already cached, an
active job allowed `conversionReady(bool&)` to return `OK` and true, but the
sample read returned `BUSY`. No competing I2C callback ran and no sample was
published. The original bus failure and job ownership remained observable.
The [boolean convenience overload](../include/OPT4001/OPT4001.h#L380-L382)
intentionally collapses errors.

### 2. First threshold write

**Confirmed diagnostic defect.** Have the write callback store register
`0x08` and then return `I2C_TIMEOUT`. This models an uncertain completion.
The caller receives the timeout. Both [`hardwareConfigDirty()`](../include/OPT4001/OPT4001.h#L287-L293)
and the snapshot's dirty flag remain false, with dirty reason `OK`, even
though the low register and desired configuration disagree.

| Operation | Low register after timeout | Cached low | Dirty |
| --- | --- | --- | --- |
| `setThresholds({0,1},{0,2})` | 1 | 0 | false |
| `enableThresholdInterrupt({0,1},{0,2})` on SOT-5X3 | 1 | 0 | false |
| `setThresholdsLux(1,2)` on SOT-5X3 | 9 | 0 | false |
| `enableThresholdInterruptLux(1,2)` on SOT-5X3 | 9 | 0 | false |
| `restoreDefaultThresholds()` starting from low 1 | 0 | 1 | false |

There are two underlying paths. [`setThresholds()`](../src/OPT4001.cpp#L1396-L1419)
restores the cache on first-write failure. [`enableThresholdInterrupt()`](../src/OPT4001.cpp#L1524-L1558)
stages new thresholds and restores the cache after [`_applyConfig()`](../src/OPT4001.cpp#L2523-L2556)
returns early. The other three calls delegate, so all five reproduce one defect.

**Controls.** Invalid input made zero writes. Failure before the first write
took effect left both values unchanged. Failure on the second write correctly
marked dirty. The synchronous and staged measurement-only setters wrote the
same low value already present. A successful `recover()` restored agreement.
The [existing failure injection](../test/test_basic.cpp#L117-L145) runs before
the register store, so its passing tests cannot rule this out. A correction
should distinguish uncertain completion from local refusal and preserve the
first dirty reason.

### 3. Freshness across power-down

**Conditional duplicate.** Seed CRC-valid samples with counters 0 and 1 and
mantissas 320 and 321. Set the ready bit for each, advance one period per
sample and call `readSample()`. The first read observes FLAGS. The second
observes the changed counter and leaves
`FLAGS=0x0004`. Hold the result registers fixed and issue no new conversion.
Both [`powerDown()`](../src/OPT4001.cpp#L378-L393) and
[`setMode(POWER_DOWN)`](../src/OPT4001.cpp#L1266-L1279) discard the trusted
counter through [runtime clearing](../src/OPT4001.cpp#L2833-L2879).

| Control | Immediate `readSample()` |
| --- | --- |
| Repository fake clears ready on a configuration write | `MEASUREMENT_NOT_READY` for both calls |
| Preserve ready across that write, changing nothing else | `OK` with the same counter 1 and mantissa for both calls |
| Clear ready first, then call `powerDown()` | `MEASUREMENT_NOT_READY` |
| Use [`writeConfiguration()`](../src/OPT4001.cpp#L1668-L1698) to select power-down with ready retained | `MEASUREMENT_NOT_READY` because the counter baseline survives |

A subsequent simulated conversion with counter 2 was accepted in each case.
[TI SBOS993A, rev. A](https://www.ti.com/lit/ds/symlink/opt4001.pdf),
§8.4.1 and §8.6.1.13, Figure 8-36, specify standby behavior and clearing
ready by reading `0x0C` or writing a nonzero value there. They do not explicitly
settle retention across a mode write to `0x0A`. The [bundled PDF](reference/OPT4001_datasheet.pdf#page=32)
and TI's online copy agree on the bit description. The
[fake's extra clear](../test/test_basic.cpp#L147-L157) is a model assumption.

For a device check, capture the two result reads, the power-down write and the
first subsequent FLAGS and result reads. Exclude an intervening conversion
or trigger. An extra diagnostic FLAGS read would itself consume the evidence.

## September findings

The [original list](https://github.com/janhavelka/OPT4001/blob/d6e2eeb9e7df361bd4b4880d912a653a897d831a/AUDIT-FINDINGS.md)
described `56b509a` and included some fixes by `d6e2eeb`. The implementations,
examples, tests and tools in `f4dec25` match the reviewed revision. The
decisions below distinguish a valid historical issue from its current status.
Source and test numbers refer to lines at `2713a9f`.

### Driver and native tests

| ID | Decision | Evidence in [driver](../src/OPT4001.cpp), [API](../include/OPT4001/OPT4001.h) or [tests](../test/test_basic.cpp) |
| --- | --- | --- |
| 1 | Fixed, overstated | The iteration cap could expire early. Universal hardware failure and specific ESP32 latency lacked measurements. Elapsed time and clock stalls are now separate (driver 1039–1076, test 3916). See the separate maximum-timeout case below. |
| 2 | Fixed, overstated | Clock domains could mix. Permanent loss of every gate was too broad. The hook takes precedence. Without it, the first caller timestamp rebases a pending gate (driver 2989–3015, tests 3936, 3966). |
| 3a | Fixed with a clock | Conversion and retry gates precede destructive FLAGS probes. Clockless callers have the documented limit in F (driver 1912–1949, test 3983). |
| 3b | Fixed | Poll chooses the counter after a baseline exists. A stale counter no longer causes a FLAGS fallback (driver 2592–2622, test 4010). |
| 3c | Fixed, overstated | The old loop could exhaust its finite instruction budget on immediate retries. Each poll was already bounded. Retry timing is now separate from conversion start (driver 2620–2622, 2820–2831). |
| 3d | Fixed | A job could stay active across calls without new evidence. Idle starts now fail and the first poll starts a deadline. The caller must keep advancing time and polling (tests 4042, 4069). |
| 4a | Fixed, overstated | A sampled INT level could falsely establish readiness. TI Table 8-2 specifies 1 µs pulses. Detection probability depends on sampling. INT now only prompts a counter check (driver 1921–1945, tests 2595, 4086). |
| 4b | Fixed | Typed and raw reads retain a set ready bit. A burst ending on the high byte cannot supply it. A non-burst one-byte request reads the full word internally (driver 1760–1808, tests 4104, 4138). |
| 4c | Fixed | Bad CRC or exponent cannot advance the accepted baseline or veto a frame as a duplicate. A preliminary counter probe still sees only the low word (driver 1923–1935, 1995–2003, 2895–2908, tests 4148, 4190). |
| 4d | Reject proposed override | A full 16-count wrap really can hide conversions. A latched flag can also describe an already accepted conversion. Allowing every flag to override equality admits duplicates (API 391–403, test 4246). |
| 5a | Fixed within ownership contract | Framing follows observed writes and readback. An unobserved external writer still requires resynchronization. Reset enables burst, bit 0 of `0x8011` (TI Figure 8-34, tests 4275, 4306). |
| 5b | Mitigated | The ninth read rejects detected movement against a trusted newest sample. Non-burst history remains non-atomic across wraps, torn words or corrupt guard reads (driver 919–929, API 424–427, test 4322). |
| 6 | Reject blanket counting | Callback validation errors remain visible and health-neutral under [the callback contract](../include/OPT4001/Config.h#L12-L21). Bus faults require `I2C_*`. Counting all errors would misclassify 9h (driver 2299–2342, test 4339). |
| 7a | Fixed | Shared readiness handling preserves continuous state and releases completed one-shots, including counter proof during a poll (driver 1952–1969, 2613, tests 4686, 4723, 4736). |
| 7b | Fixed, narrowed | Malformed exponents used to return a parameter error before consuming readiness. The old decoder already populated fields. Frame classification now uses `CRC_ERROR` (driver 2420–2445, tests 4364–4536). |
| 7c | Fixed | Bus-silent binding retains existing dirty evidence. December finding 2 concerns creating that evidence on the first failure (driver 174–194, test 4537). |
| 7d | Clarified | Validation failure tears down the old binding. The API says so and the driver copies aliased `getConfig()` input first (API 203–223, tests 693, 4537). |
| 7e | Clarified | INT assertion uses applied polarity and requires initialization (API 494–500, driver 1192–1201). |
| 7f | Clarified | Both burst paths populate the cache. Either poll read invalidates it on start, and a sample-only job does not refill it (API 354–356, driver 685, 711, 886, 931, 2640). |
| 7g | Cleanup | Poll scratch is local to the transfer step. The memory saving depends on the target layout (driver 2629). |
| 7h | Retain sentinel | Invalid conversion-time getters return zero. Binding and setters reject invalid enums before timing calculations. Clamping would conceal the error (driver 215, 1250–1263, 2177–2189). |
| 7i | Corrected example | Full scales are nominal. SOT range 8 is 117441 lx, **above** the decoded maximum of 117440.4 lx (TI Table 8-3 and §8.4.5, API 631–642, tests 1432, 3290). |
| 7j | Simplified | Non-burst reads consistently use word transactions, including short requests. Span validation remains in place (driver 1760–1788, test 4104). |
| 7k | Fixed, narrowed | `end()` now cancels partial attach/reset jobs. Replaying unchanged low thresholds in a measurement job did not demonstrate divergence (driver 334–335, 748–752, 778–797, test 4554). |
| 8 | Coverage improved | The old suite missed specific scenarios but already tested stalled clocks and poll budgets. New tests include slow clocks, FLAGS, framing, and addresses (3916–4359, 4568–4617). December's controls expose remaining gaps. |

### Examples and tooling

| ID | Decision | Evidence in [Arduino](../examples/01_basic_bringup_cli/main.cpp), [IDF](../examples/esp_idf/basic/main/main.cpp), [IDF transport](../examples/esp_idf/basic/main/Opt4001IdfI2cTransport.cpp) or [tools](../tools) |
| --- | --- | --- |
| 9a | Fixed, overstated | A failed capture could cause a destructive restore. The old `reportCheck` counted the failure, so an all-pass summary was unsupported. Both capture failures now abort before mutation (Arduino 1609–1629). |
| 9b | Fixed | Raw config writes now print readback on both `OK` and one-shot `IN_PROGRESS` (Arduino 2127–2133). |
| 9c | Fixed, narrowed | A tick conversion could round to zero. [FreeRTOS](https://github.com/FreeRTOS/FreeRTOS-Kernel/blob/main/tasks.c#L2258-L2298) can reschedule on zero while leaving the caller runnable. Both waits now request one tick (IDF 558–585). |
| 9d | Fixed, narrowed | Yielding alone gave no guarantee of lower-priority execution. Both callbacks now block for a tick. Actual starvation was never measured (Arduino 403, IDF transport 115–117). |
| 9e | Fixed when enabled | The optional INT pin defaults to disabled. `configureI2c()` now configures input and pull-up and checks the result. Permanent assertion was hypothetical (IDF 23, 1385–1396). |
| 9f | Documented constraint | The example still uses `REQUIRES OPT4001`. The [IDF guide](integration/esp-idf.md#L35-L41) specifies the checkout name. A renamed archive can still fail to resolve. |
| 9g | Retain target scope | [The manifest](../idf_component.yml) matches the S2/S3 build matrix. A portable core alone does not establish support for other targets. |
| 9h | Fixed | Missing IDF context or device handle returns `INVALID_CONFIG`. It remains visible without attributing an integration fault to the sensor (IDF transport 49–54, 62, 90). |
| 9i | Fixed | Both CLIs save configuration by value, stop active sessions and attempt rollback. A second failure can prevent restoration. See A and B (Arduino 1198–1221, IDF 815–852). |
| 9j | Fixed | Continuous watch retries use a separate timestamp. An already-ready sample can follow the requested interval (Arduino 765–791). See C. |
| 9k | Fixed | Only host-paced one-shots count gaps. Continuous sampling can legitimately skip many conversions (Arduino 602–609). See I. |
| 9l | Presentation fixed | Progress, CRC warnings and pending measurements use warning colors. Returned status codes are unchanged (Arduino 445–458). |
| 9m | Fixed within each CLI | `measure` and `job measure` share a local parser in each framework. The two frameworks still have distinct token aliases (Arduino 297–320, IDF 198–224). |
| 9n | Bounded | Both `read N` commands cap the count at 20. Each attempt can still block. `watch N 0` allows cancellation between steps (Arduino 2199–2209, IDF 1045–1065). |
| 9o | Help corrected | Bare `watch` inspects state. A count starts a session (Arduino 1841–1843, 2224, 2253). |
| 9p | Cleanup | Board initialization, shell input and logging now use `Serial`. The old mismatch required redirecting the macro (examples/common/BoardConfig.h, CliShell.h, Log.h). |
| 9q | Cleanup | Shared colors live in `CliStyle.h`. The unused recovery and log initialization helpers are gone. No sensor fault was demonstrated. |
| 10a | Fixed, narrowed | Uppercase `TIMEOUT`, `OFFLINE` and `BUSY` still fail. The corresponding mixed-case help and settings prose passes (hil_opt4001_runner.py 28–34, parser tests 117–133). |
| 10b | Checker improved | A quoted help string alone no longer suffices. The checker searches for dispatcher comparisons and a mutation test removes a handler. Text matching cannot prove execution (check_idf_example_contract.py 213–219). |
| 10c | Test gap closed | Native test 4568 checks recorder bounds, addresses 0x44–0x46 and general call 0x00 with first byte 0x06 for all three reset paths. The original code already routed correctly. |
| 10d | Fake fixed | A zero FLAGS write preserves its bits. A nonzero write clears ready (native tests 143–160, 4603). This says nothing about writes to CONFIGURATION in December finding 3. |
| 10e | Test gap closed | Native tests 4104–4136 and 4603–4684 cover raw FLAGS, one-shot and invalid configuration, blocking lux CRC, online state, interrupt latch and overload. |

### Nine follow-ups and two additional readiness fixes

The [CLI workflow tests](../tools/test_cli_workflows.py#L339-L372) exercise
extracted production functions. They do not execute the full applications.

| ID | Decision | Evidence |
| --- | --- | --- |
| A | Fixed | IDF `rebeginWithProfile()` restores the previous handle and lifecycle, including bound-only state. Failed handle rollback unbinds explicitly. |
| B | Fixed | After a rejected replacement, Arduino `rebeginWithConfig()` restores the previous state with `begin`, `bind` or `unbind`. A successful bound-only CLI change can still use defaults at Arduino 2019 and 2039. |
| C | Fixed | Both watch paths space pending checks by 5 ms without imposing a 5 ms minimum on ready samples (Arduino 765–840). |
| D | Documented limit | Pre-clock health and sample timestamps stay zero. Their unsigned ages can wrap and do not measure event age (API 230–238, 309–320, test 4832). |
| E | Fixed | Exponents 9–15 produce a frame error even with CRC reporting disabled or a matching checksum. The checksum result stays factual (driver 2420–2445, tests 4383–4536). |
| F | Documented limit | Before a clock exists, synchronous checks can repeatedly consume FLAGS. Provide and advance a clock for throttling (API 370–382). |
| G | Cleanup | Five call sites use the same trusted-counter duplicate check (driver 837, 881, 914, 963, 2635). Test 2638 uses explicit FLAGS evidence to reach these checks with a bad checksum. |
| H | Clarified | All three full-scale getters specify nominal values. Use `rawToLux(exponent, 0xFFFFF)` for the decoded maximum (API 631–642). |
| I | Presentation fixed | Continuous watch prints `n/a` for unchecked gaps in its sample summary. One-shot sessions retain the count (Arduino 693–705). |
| Counter proof during poll | Fixed | Cancelling after counter evidence no longer retains one-shot ownership (driver 2610–2617, test 4736). |
| Cached readiness with FIFO full | Fixed | The poll burst still waits four periods with cached evidence or asserted INT. Elapsed time alone cannot prove all four slots changed (driver 2571–2594, tests 4763, 4805). |

### Ten disputed claims in the original appendix

| Original claim | Disposition after recheck |
| --- | --- |
| `pkg pico` cannot succeed | Reject. Arduino rebuilds the profile at 2026–2044. Address 0x45 with no INT hook is valid. Other configurations can fail validation. |
| Unsigned parsing accepted negatives | Valid historical defect. The original rejection overlooked the sign allowed by `strtoul`. Both parsers now reject negative input and overflow. See [integer parser tests](../tools/test_cli_integer_parsers.py). |
| Overall HIL timeout drops work silently | Reject silent success. The runner records a failure before stopping and exits nonzero. It checks between commands and omits the remaining tail (runner 503–506, 526). |
| The fake cannot model burst-disabled reads | Partly true. It always increments, but TI §8.5.2.2 specifies no byte pattern for an overlong read with burst disabled. Checking the requested transfer lengths tests the driver directly (native test 4275). |
| An IDF checker expression can never match | Reject. The first expression at checker 152 matches a conditional whose middle operand uses the comma operator. This also illustrates the limits of regex checks. |
| Cancelling unchanged threshold writes proves divergence | Reject that example. The writes replay the same values. The separate attach/reset cancellation issue was valid (7k). |
| The counter-probe overloads differed in practice | **Partly valid.** At `d6e2eeb`, after a consumed one-shot and with empty FLAGS, a host trace showed a single FLAGS read synchronously. An idle `poll(now,4)` alternated FLAGS and counter for four reads. That establishes different I/O, without proving data corruption. The idle start is now rejected (3d). |
| Remove the unreachable poll case and final return | Reject. Removing each separately breaks the strict GCC build with switch coverage and return-path errors, respectively (driver 589–657). |
| The fake one-shot budget could differ | Valid historical defect. The same historical build gave 102 ms in the fake and 101 ms in the driver for 100 ms forced-auto with standby wake. The fake now rounds once (native test 4858). |
| Dirty reason is inaccessible | Reject. The getter and `getSettings()` expose a recorded reason. December finding 2 concerns an error that never gets recorded there. |

### Other entries marked already fixed

These are checks of the original work list's preliminary changes. Overlaps
with numbered findings count once.

| Entry | Recheck |
| --- | --- |
| Invalid conversion-time index | Guarded before table access (7h). |
| Unreachable LSB check | Removed. `luxToThreshold()` checks the scaled range directly (driver 2209–2220). |
| CRC validity documentation | Matches unconditional checksum comparison at driver 2429. |
| Failure-counter width | The API distinguishes the saturating 8-bit consecutive count from 32-bit totals (API 305–324). |
| Offline exceptions | Probe and explicit recovery/reset paths are listed. December finding 1 identifies an exception to the broader normal-read promise. |
| SOT resolution correction | TI Table 8-6 prints 47.344. At 9 effective bits and exponent 6, 437.5 µlx × 2¹¹ × 2⁶ gives 57.344 lx. The [summary](reference/OPT4001_datasheet.md#L748-L752) identifies the discrepancy. |
| CRC equations | TI Figure 8-14 gives the expected nibble. The driver compares it with the received value. |
| PicoStar pin orientation | Top view matches TI Figure 6-1. |
| Vendor PDF packaging | The local PlatformIO archive contained no PDFs. The old approximate archive size is incidental. |
| IDF build outputs | `.gitignore` covers `sdkconfig`, `sdkconfig.old` and `dependencies.lock`. |
| Unrelated version-generation logic | The project-name branch is absent. The generated-file check passed. |
| Transport alias | The obsolete header and checker dependency are absent. |
| CI action pinning | The standalone check runs in the workflow and passed locally. |
| Self-check threshold capture | The final implementation aborts on either failed capture (9a). |
| One-shot configuration write | Accepted status and readback verified (9b). |
| Historical documentation cleanup | The retired reports and prose checkers are absent. The application summaries now distinguish display response (SBOA566, pp. 1–2) and OPT4041 dimensions from PicoStar packaging (SSZTD81, Figures 4–5). |

## Additional observations

These are separate cases found while checking the reports. They are excluded
from the original finding counts.

### Failed recovery can publish an old sample

1. With the unmodified fake and `offlineThreshold=3`, repeat the counter
   0 → 1 sequence from [finding 3](#3-freshness-across-power-down). Leave
   FLAGS set and the clock above 100 ms.
2. Set `bus.failWriteCall = bus.writeCalls + 1`. Call
   [`recover()`](../src/OPT4001.cpp#L409-L439) while online. The identity
   check succeeds. Recovery clears the baseline and start timestamp, then
   the first low-threshold write fails before changing any register.
3. The initialized driver is now `DEGRADED`. Call `readSample()` immediately.
   The trace showed reads starting at `0x0C` and `0x00`, followed by `OK`
   with the same counter 1 and mantissa 321. Health returned to `READY`.

The duplicate requires no assumption about flag retention across a mode write.
No write to `0x0A` occurred during recovery. A regression should reject the
duplicate while accepting the next genuinely changed counter.

### Maximum blocking timeout can be missed

With no ready sample and `timeoutMs=UINT32_MAX`, [the loop](../src/OPT4001.cpp#L1056-L1076)
expires only if it observes exactly that elapsed value. Even increments can
skip it every wrap. A bounded simulation advancing 2³⁰ ms per yield crossed
two wraps and ended only on an injected I2C error after nine yields.
[The existing test](../test/test_basic.cpp#L1356-L1383) covers early success.
This is separate from the old premature timeout.

### Continuous watch can stay active with zero remaining

Start with one attempt. Inject `I2C_TIMEOUT` from `conversionReady()`.
[`handleWatch()`](../examples/01_basic_bringup_cli/main.cpp#L765-L874)
decrements and returns before finishing. Four subsequent calls still left the
session active with zero remaining. A manual stop clears it.

### HIL can accept usage output

[The usage regex](../tools/hil_opt4001_runner.py#L20-L24) requires a word
boundary between a colon and a space, both non-word characters.
`classify_output("Usage: watch [count] [intervalMs]", "watch xyz", True)`
returned `PASS`. The command has no strict expected pattern. This false
pass is separate from 10a's false failures.

## Verification limits

Local checks passed with PlatformIO Core 6.1.19, MinGW GCC 15.2 and Python
3.13. They included all 172 native tests, the strict framework-neutral build,
all 27 Python tests, the HIL parser self-test, repository contract checks,
generated-file checks, package inspection and a clean consumer build.
Temporary host probes exercised the December cases and additional observations
without modifying the driver or the registered tests.

The probes demonstrate software behavior under stated inputs. No board,
optical measurements, physical bus faults or INT/FIFO traces were involved.
The historical CI run in the September report applies to its cited commit.
