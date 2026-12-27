# Changelog

This project follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)
and [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

The first planned release is **1.0.0**. Earlier development build numbers
do not represent published releases.

### Added

- Framework-neutral C++ driver with injected I2C, clock, yield and optional
  GPIO callbacks. Both PicoStar/YMN and SOT-5X3/DTS have explicit address,
  scaling and pin rules.
- Power-down, continuous and both one-shot modes, quick wake, nine manual
  ranges, auto-range and twelve conversion times from 600 µs to 800 ms.
- Fresh, latest and cached reads, lux in floating-point and integer units,
  four-slot history, per-sample CRC, thresholds, interrupt presets and raw
  register access.
- Bus-silent binding, staged attach, poll jobs with a transport callback
  budget, cancellation, explicit power-down and manual recovery.
- Health counters, stable status and state names, settings snapshots and
  diagnostics for uncertain hardware configuration.
- Arduino and native ESP-IDF diagnostic CLIs for ESP32-S2 and ESP32-S3,
  a serial hardware validation runner and a [board procedure](docs/validation/hardware-validation-procedure.md).
- Fake-transport tests, CLI and tooling regressions, strict C++ compilation,
  package consumer checks and CI builds for both targets and frameworks.

### Changed

- The application supplies the time base. Blocking helpers require
  `Config::nowMs`. Other operations can use timestamps supplied to `tick()`
  or `poll()`. A poll defaults to at most one transport callback.
- Normal tracked I2C stops when health reaches `OFFLINE`. The application
  controls recovery. `probe()` remains independent of health.
- Burst framing follows the last confirmed hardware setting. Synchronous
  reads fall back to individual registers if burst mode is uncertain.
  Poll read jobs require confirmed burst mode.
- Lux thresholds round to the nearest representable value. The 64-bit
  threshold conversion preserves the full encoded range.
- Both CLIs use bounded command storage and cooperative stress sessions.
  ESP-IDF uses native I2C, GPIO, timers and tasks.
- `library.json` supplies version metadata for the committed version header,
  ESP-IDF component, Doxygen and security support table.
- Driver snapshots now use the cached sample and readiness flag directly.
  The public source API is unchanged. Rebuild consumers because the private
  object layout changed.

### Fixed

- Validate the complete `DEVICE_ID` pattern. Preserve transport errors and
  exclude local adapter refusals from health accounting.
- Preserve the trusted sample counter through power-down, same-device
  reconfiguration and failed recovery. A stale flag cannot complete a new
  one-shot or make the previous valid sample fresh again.
- Release pending one-shots when the counter advances. Respect conversion
  and FIFO-full timing gates even with an asserted INT pin or cached evidence.
- Check initialization, offline state and poll ownership before synchronous
  fresh reads. Propagate readiness failures and expire waits across clock
  wrap, including the maximum timeout. Preserve pre-clock sample timestamps.
- Reject invalid ranges, numeric inputs and overflowing register windows.
  Decode every burst slot and report invalid exponents with `CRC_ERROR` even
  when checksum warnings are disabled. Keep suspect frames out of the
  trusted counter baseline.
- Detect movement during non-burst history reads. Preserve observed readiness
  across clear-on-read FLAGS access and reject unsupported PicoStar INT use.
- Retain the desired thresholds and record the first uncertain write,
  including a timeout on the first changed register.
- Restore previous CLI profiles after failed changes, reject truncated
  commands and validate measurement arguments. Finish Arduino watch sessions
  after the last failed readiness check and avoid restoring uncaptured
  thresholds during self-test.
- Report ESP32 Wire initialization failure. Preserve ambiguous Wire failures
  as `I2C_ERROR` so uncertain writes can trigger resynchronization.
- Correct the ESP-IDF conversion-time, FIFO and interrupt commands used in
  serial validation. Treat CLI usage diagnostics as failures.

### Removed

- Framework timing fallbacks from the driver, unused Arduino/Wire native
  test stubs, duplicate CLI helpers and redundant private state.
- Completed implementation prompts, superseded audit reports and obsolete
  validation records. The maintained [documentation index](docs/README.md)
  links the current contracts, reference notes and verification procedures.
- Vendor PDFs from PlatformIO archives. The originals remain in the repository.
