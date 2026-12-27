# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

No GitHub release has been published. All changes below are development work
for the first intended release, **1.0.0**; previous build numbers did not
represent published releases.

### Added

- Regression coverage for the staged readiness fixes and the INT hint and CRC
  counter-veto paths that the earlier suite did not reach. New malformed-frame
  and example rollback/watch regressions are checked by temporarily removing
  their production fixes and verifying that the tests fail.
- `tools/check_ci_action_pins.py`, preserving the one durable guard that lived inside
  the removed `check_readiness_claims.py`: every GitHub Action must be pinned to a
  full commit SHA.
- `docs/code_audit.md`, covering every audit finding, corrected/rejected
  proposals, verification evidence and remaining hardware limits.
- Native regressions for timing, readiness, CRC, framing and lifecycle behavior,
  plus HIL/parser/command-checker regressions discovered by CI.

- Bus-silent `bind()` / `unbind()` lifecycle and a five-instruction
  `startAttach()` path for sole-owner I2C task integration.
- Explicit error-reporting `powerDown()` and bus-silent `cancelPollJob()` with
  partial-write dirty-state provenance.
- DEVICE_ID-qualified `discover`, complete poll-job commands, runtime color,
  native-IDF health monitoring, and bounded `selfcheck` parity in both CLIs.
- Shared example-only fixed line/text storage with overlong-line discard and
  recovery regressions.
- SBOS993A device/core/CLI/test feature matrix in
  `docs/reports/feature-matrix-20260808.md`.

- Poll-chunked job API: `poll(nowMs, maxInstructions)`, `pollBusy()`,
  `lastPollStatus()`, `startReadSample()`, `startReadBurst()`,
  `getLastBurst()`, `startConfigureMeasurement()`, and
  `startResetAndReapply()`.
- Native tests for shared status+burst read budgets, delay gates, chunked
  config apply budgets, and failure-stop status reporting.
- Stable library-owned `errorName()` / `driverStateName()` and `toString()`
  helpers, including defined fallback names for invalid enum casts.
- Native tests for coherent sample transfers, FLAGS raw-access side effects,
  PicoStar INT restrictions, and invalid numeric-helper inputs.

- Production-oriented OPT4001 driver with injected I2C transport, tracked health
  state, and framework-neutral public headers/source.
- PicoStar/YMN and SOT-5X3/DTS package support with address validation and
  package-specific lux scaling.
- Power-down, continuous, one-shot, and forced-auto-range measurement flows.
- Decoded sample, FIFO/burst readout, CRC verification policy, raw register
  helpers, threshold helpers, interrupt presets, and sample-cache helpers.
- Explicit public contracts for lifecycle, freshness, blocking bounds, FIFO CRC
  aggregation, dirty hardware/cache state, FLAGS/INT behavior, transport
  errors, and numeric conversion bounds.
- Arduino ESP32-S2/S3 diagnostic CLI example and reusable example-local
  integration helpers.
- ESP-IDF component metadata, root CMake component support, and a native
  `examples/esp_idf/basic` diagnostic application using `app_main`,
  fixed-buffer CLI input, ESP-IDF timer/GPIO APIs, and
  `driver/i2c_master.h` transport glue.
- Guard scripts for core framework/timing boundaries, CLI command contracts,
  ESP-IDF example boundaries, version-header reproducibility, readiness claims,
  and public API documentation.
- Hardware-validation procedure, pending hardware-validation log, and optional
  bounded serial HIL runner for future board evidence capture.
- Documentation index for release-facing docs, validation evidence, reference
  material, and historical hardening reports.

### Changed

- Unified author, copyright and contact metadata: THYMOS Solution s.r.o.,
  Jan Havelka, info@thymos.cz.
- Centralized the CRC-aware duplicate-counter rule for synchronous sample,
  burst, slot and poll reads. Existing checksum-invalid counter behavior is
  preserved, with the invalid-exponent exclusion described above.
- Clarified pre-clock health timestamps, ungated synchronous readiness before a
  clock exists, and rounded nominal values on all three full-scale accessors.
  Integration documentation now agrees with the sample timestamp policy, and
  the README identifies the existing ESP-IDF target restriction.

- Aligned invalid `Err` and `DriverState` display-name fallbacks with the
  cross-library `"UNKNOWN"` convention used by mature workspace I2C drivers.
  Valid enum values, numeric ordering, names, and all driver behavior remain
  unchanged.
- Re-audited public status, lifecycle, health, dirty-state, and private
  raw/tracked/address/config/poll naming against mature peers. Existing names
  remain the compatible shared vocabulary; no cosmetic API or internal rename
  was added.

- Aligned private transport-address helpers and example health/status output
  with the stable library-owned naming used by mature workspace I2C drivers.
- Reduced example-only health and CLI helpers to the paths exercised by the
  diagnostic applications, while retaining typed dirty-state visibility.
- Replaced completed implementation prompts and an empty NOT-RUN HIL report
  with durable feature, naming, integration, and validation documentation.
- Updated the fully pinned CI artifact uploader to its Node 24-based release,
  removing the deprecated Node 20 runtime annotation.

- Diagnostic `stress` and `stress_mix` are finite cooperative owner-loop
  sessions. Measurement phases use `poll(..., 1)` so a service iteration
  performs at most one transport callback.
- The version generator now synchronizes `idf_component.yml`, Doxygen project
  metadata, and the supported security branch from `library.json`.
- CLI contracts verify help and handler visibility, fixed-buffer overflow
  recovery, qualified discovery, owner jobs, health/color parity, and absence
  of superseded blocking stress handlers.

- Non-burst raw register-window reads now issue one bounded transaction per
  16-bit register, preserving contiguous byte semantics without hardware
  pointer auto-increment.
- Arduino and native ESP-IDF CLIs now share the documented conversion-start
  acceptance/readiness flow, latest-register `raw` semantics, register-byte
  formatting, and stronger executable command-contract checks.
- Native ESP-IDF `stress_mix` and `selftest` now exercise bounded mixed
  operations instead of aliases/minimal placeholders.
- Lux-to-threshold conversion rounds to the nearest representable register
  quantum.

- `readBurst()` now shares the tracked RESULT/FIFO burst block decoder used by
  poll-chunked sample jobs and caches the most recently completed burst frame.
- `tryReadSample()` is documented as a synchronous diagnostic/convenience path,
  not an instruction-budgeted poll job.
- Arduino and native ESP-IDF diagnostics now share library-owned status/state
  names. The native IDF CLI adds bounded address/package selection, blocking and
  poll-friendly reads, FIFO slots, watch/stop, decoded configuration, threshold
  conversion, interrupt presets, timing/scaling, raw registers, and colorized
  sectioned help.
- PlatformIO pins the Arduino platform to pioarduino `55.03.311` and native
  tests to `platformio/native@1.2.1` for reproducible workspace builds.
- CI uses the stable Ubuntu 24.04 runner, PlatformIO Core `6.1.19`, and
  full-commit action pins; guard/package/HIL parser gates are enforced in the
  workflow.

- Removed Arduino `millis()` and `yield()` fallbacks from the driver core;
  applications provide `Config::nowMs` and optional `Config::cooperativeYield`
  when blocking helpers need wall-clock time or cooperative scheduling.
- Standardized health behavior on latched `OFFLINE`: normal public I2C APIs
  return `BUSY` and do not touch the bus until `recover()` succeeds.
- Reworked the ESP-IDF example from an Arduino compatibility path into a native
  ESP-IDF diagnostic CLI while preserving command parity through repo-local
  contract checks.
- Expanded the Arduino diagnostic CLI with version, reset/recover, decoded
  config/ID, threshold, FIFO, INT, helper-conversion, health, stress, self-test,
  watch, and status commands.
- Made `include/OPT4001/Version.h` deterministic, generated from
  `library.json`, and intentionally tracked so clean manual, CMake, and ESP-IDF
  consumers can include `OPT4001/OPT4001.h` without PlatformIO generation.
- Updated README, metadata, SECURITY, assumptions, and reports to distinguish
  local source/build evidence from pending real-device and pure ESP-IDF build
  evidence.
- Narrowed Doxygen inputs to maintained API and reference documents so
  generated docs do not promote historical audit reports as primary API pages.

### Removed

- `docs/CODE_AUDIT_REVIEW.md`, superseded by `docs/code_audit.md`.
- Broken example `LOG_SERIAL` indirection, unused serial initialization and bus
  recovery helpers, duplicate color helpers, and resident poll-step burst scratch.
- The closed `AUDIT-FINDINGS.md` work list; its verification and dispositions
  are recorded in `docs/code_audit.md`.
- Dead code: an unreachable `lsb > 0.0f` branch in `luxToThreshold()` that also hid
  the range check; `examples/common/TransportAdapter.h`, an alias namespace nothing
  included; and roughly 110 lines in `scripts/generate_version.py` copied from an
  unrelated project and gated on the checkout being named `tunnelmonitor`.
- Documentation and tooling left over from an agent-driven hardening campaign:
  `docs/reports/` (three dated audit reports), `docs/validation/validation-status.md`,
  `tools/check_readiness_claims.py` and `tools/check_public_api_docs.py`. The latter
  two pinned exact README headings, a GitHub Actions run number, dated report
  filenames and exact Doxygen phrasing, which made honest documentation edits fail CI.

### Fixed

- Arduino continuous `watch` prints its summary and ends the session when
  the last readiness check fails.
- The HIL runner rejects CLI usage diagnostics, including prefixed and
  colored responses, in both default and strict modes.
- Blocking reads expire across clock wrap even when a clock step skips
  the maximum `uint32_t` timeout.
- Power-down, same-device configuration changes and failed recovery preserve
  duplicate detection even if a previous conversion left its ready flag set.
  A retained flag no longer releases a newly started one-shot early.
- Synchronous fresh reads report offline or poll ownership errors before
  checking readiness, including cached evidence and short blocking waits.
- Local adapter refusals preserve health and known hardware settings.
  Blocking reads propagate a refused one-shot start immediately.
- Threshold setters retain the desired configuration and report the first
  dirty cause when a changed low threshold may have reached the device.
- Failed Arduino and ESP-IDF profile changes restore the previous initialized,
  bound-only, or unbound driver state using a saved configuration value. Failed
  ESP-IDF transport rollback releases the binding instead of retaining an
  address that disagrees with the transport handle.
- Arduino watch throttles readiness retries in both continuous and one-shot
  modes without imposing the retry interval on the requested sample cadence.
  Its continuous summary identifies counter gaps as not checked.
- Unsupported sample exponents return data-bearing `CRC_ERROR` with CRC warning
  reporting enabled or disabled, allowing fresh-read APIs to consume readiness
  consistently. Their counters cannot veto readiness or advance its trusted
  baseline, even if the checksum matches. Raw numeric helper argument validation
  remains `INVALID_PARAM`.
- Readiness proven by the sample counter now releases one-shot ownership, as the
  conversion-ready flag path already did. Because counter evidence is the only
  path used once a baseline exists, a completed one-shot previously stayed "in
  progress" and `startConversion()` refused to retrigger for a full read timeout,
  freezing any host loop faster than that on a stale reading. The poll counter
  path also releases ownership before frame transfer, so cancellation or a later
  data-read failure cannot strand a completed one-shot.
- The caller-clock startup rebase no longer moves the cached sample timestamp
  forward. Rebasing it made an arbitrarily old sample report a near-zero
  `sampleAgeMs()`; the pre-clock stamp now stays zero instead of inventing a
  recent acquisition time. Such ages remain unknown and can wrap. Only the
  conversion gate, where moving forward merely delays readiness, is rebased.
- The poll read job no longer lets an asserted INT level skip the conversion
  gate. That gate carries the FIFO_FULL four-conversion burst window, so a
  sampled level could complete a burst job after a single conversion and publish
  three stale FIFO slots as a fresh frame. Readiness already cached by `tick()`
  or explicit FLAGS reads now respects the same FIFO history gate.
- Test-only: the transaction-address assertions no longer read past the 256-entry
  recorder; the bound is now the named `FakeBus::ADDRESS_CAPACITY`, shared by the
  recording and asserting sites.
- Blocking fresh reads use elapsed-time deadlines and a separate stalled-clock
  diagnostic; rapid clock polling no longer consumes a millisecond-based spin
  allowance before a conversion can finish.
- Timing uses one clock domain: the configured clock hook, or caller timestamps
  observed through `tick()`/`poll()`, with startup timestamps rebased when needed.
- Readiness polling respects conversion/retry gates, uses counter evidence once
  a baseline exists, and does not accept a polled INT level as a fresh sample.
  Inactive power-down read jobs are rejected and abandoned reads/one-shots are
  bounded so they cannot hold the driver busy indefinitely.
- Typed and raw FLAGS reads retain observed readiness in software. CRC-invalid
  samples do not advance the trusted counter baseline, even with warning
  reporting disabled, and CRC errors take precedence over invalid sample fields.
- I2C framing follows observed burst configuration, including raw writes and
  uncertain write outcomes. Non-burst FIFO reads detect counter movement during
  assembly instead of silently returning a shifted window.
- Bus-silent rebinding preserves existing dirty-configuration evidence, and
  `end()` applies poll cancellation rules before shutdown. Lifecycle, timestamp,
  burst-cache, nominal full-scale and counter-wrap limits are clarified.
- Completed the earlier selfcheck fix: a failed threshold capture now stops
  before mutating checks. Both CLIs restore the previous profile after failed
  address/package changes and report rollback failures.
- Example scheduler hooks and IDF short waits block for at least one tick; the
  IDF example configures an enabled INT input and classifies an unconfigured
  adapter as `INVALID_CONFIG`. Its default scheduler cadence is now 1000 Hz.
- Example `measure` and `job measure` commands share validated parsers within
  each framework. Integer parsing rejects unsigned negatives and overflow.
  Blocking `read N` is limited to 20 samples; watch status/help, readiness-poll
  cadence, continuous-mode counter diagnostics and status colors are corrected.
- HIL output classification no longer mistakes ordinary lowercase status words
  for errors; IDF command coverage requires executable dispatch entries.
- Native fake timing rounds microsecond budgets only once, FLAGS zero writes
  preserve the register, and transaction address/reset-payload coverage is explicit.
- `getConversionTimeUs()` / `getConversionTimeMs()` now apply the
  `isValidConversionTime()` guard their documentation already promised, instead of
  indexing a 12-entry table unchecked.
- `selfcheck` in the Arduino example no longer restores a threshold window it never
  successfully read. A failed initial `getThresholds()` left the locals
  default-constructed, so the restore wrote `0x0000`/`0x0000` over the device's
  configured window while the run still displayed as passing.
- `config write <hex>` in the Arduino example accepts `Err::IN_PROGRESS` as the
  success it is; `writeConfiguration()` returns it when the written MODE selects a
  one-shot, and the CLI previously reported that as a failure and skipped the readback.
- Corrected public documentation that contradicted the implementation:
  `Sample::crcValid` is always computed regardless of `Config::verifyCrc`,
  `consecutiveFailures()` saturates at `UINT8_MAX` rather than `UINT32_MAX`, and the
  class-level `OFFLINE` exception list omitted `probe()`, `startResetAndReapply()`
  and `poll()`.
- Corrected `docs/reference/OPT4001_datasheet.md` against SBOS993A: the CRC section
  described `X[3:0]` as a zero-syndrome when it is the expected CRC nibble, the
  PicoStar pin table was labelled Bottom View where Figure 6-1 is Top View, and the
  SOT-5X3 resolution table reproduced a vendor arithmetic typo (`47.344`, now
  `57.344`, annotated as a deviation from the printed source).
- The packaged library no longer ships the vendor reference PDFs; `pkg pack` output
  drops from roughly 10 MB to 0.13 MB.

- Corrected the public health description to include the deliberately counted
  `recover()` device-identity mismatch instead of claiming that every health
  failure originates in a tracked transport wrapper.

- Removed an unreachable private readiness helper whose power-down inference
  was not part of the driver's hardware-evidence freshness path.
- Removed the unused legacy example command parser, avoiding a second parser
  with silent truncation semantics beside the bounded shared line buffer.
- Updated current validation evidence, CI links, commands, generated metadata,
  and Doxygen inputs without claiming physical validation.
- Kept example health-rate formatting correct when two saturated lifetime
  counters would overflow a 32-bit intermediate.

- Prevented both CLIs from silently dispatching truncated overlong commands.
- Removed Arduino command-path `String` allocation and aligned Arduino/native
  IDF parser and diagnostic behavior.
- Preserved the documented legacy `end()` power-down attempt while providing a
  separate bus-silent release API instead of redefining shutdown semantics.

- Rejected overflowing `size_t` register windows before transport instead of
  truncating the register span and forwarding an oversized read.
- Made blocking deadlines correct across the full `uint32_t` timeout range and
  retained truthful in-flight one-shot state after a host timeout.
- Made sample full-scale/resolution helpers return NaN for invalid hardware
  result exponents instead of silently treating them as auto-range.
- Prevented cache-only package/CRC setters from changing or losing policy while
  a staged poll job owns the driver state.
- Fixed Arduino one-shot watch and IDF burst/scaled-read helpers that treated
  the documented `IN_PROGRESS` start result as failure.
- Fixed Arduino burst, slot-0, milli-lux, and micro-lux commands that consumed
  the fresh token in a priming read before the requested operation.

- Read RESULT and RESULT_LSB_CRC in one transaction when burst mode is enabled,
  preventing mixed fields when a conversion completes between two reads.
- Kept generic FLAGS reads/writes synchronized with cached freshness evidence,
  without incorrectly marking cached hardware configuration dirty.
- Rejected impossible PicoStar INT GPIO hooks and interrupt-output presets
  before bus I/O.
- Made invalid range, conversion-time, and one-shot budget helpers honor their
  documented `NaN`/zero contracts instead of returning plausible values.
- Corrected native ESP-IDF conversion-time parsing so `ctime 0..11` maps to the
  enum values shown by the CLI rather than ambiguous rounded millisecond values.

- Guarded raw-register APIs before successful `begin()`, after `end()`, and
  while the driver is latched `OFFLINE`.
- Preserved probe and startup transport error detail while keeping `probe()`
  free of health side effects.
- Validated full `DEVICE_ID` fixed-pattern fields instead of accepting only a
  partial DIDH match.
- Tied fresh-sample reads to flag, INT, or counter evidence and prevented stale
  samples from being reported as fresh.
- Propagated readiness-poll transport errors through `tryRead*()` and blocking
  helper paths instead of flattening them into not-ready or timeout results.
- Added finite polling caps for blocking read helpers using injected time.
- Hardened raw lux, threshold, range, conversion-time, and CRC paths with
  independent vectors, invalid-input handling, and wider intermediates.
- Decoded all four burst/FIFO slots after transfer success and preserved
  per-slot CRC fields while returning aggregate CRC status.
- Marked hardware/cache dirty state after partial multi-register write failures
  and cleared it only after successful reapply or recovery.
- Stop recompiling the Arduino framework on every PlatformIO build.
  `generate_version.py` now also runs as a `post:` script and adds the build
  time and commit to project sources only. Without the `post:` entry it warns
  and keeps the old global defines.

**Known Limitations**

- No completed real-device smoke, optical reference, address-pin matrix, INT
  capture, FIFO physical timing/order, or fault/recovery logs are included.
- Hardware/HIL validation was explicitly deferred because board, package,
  serial, wiring, optical, INT capture, and operator approval metadata were not
  provided.
- Pure ESP-IDF builds are configured in CI, but no completed local or CI
  ESP-IDF build log was captured for the initial development baseline.
- General-call reset is bus-wide; applications and HIL fixtures must explicitly
  approve that path before running reset/fault validation.
- Optical compensation remains application-specific and should be characterized
  with the final product enclosure/window and reference meter setup.
