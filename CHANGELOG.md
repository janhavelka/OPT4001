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
- `invalidateDeviceState()` tells the driver, without bus access, that the sensor
  may have lost its settings. Starts and sample reads then return the new
  `CONFIG_UNKNOWN` until `recover()` or another full apply succeeds.
- `readAlertResponse()` sends the SMBus alert response and returns the address and
  status bit of the device that answered. It needs the new optional
  `Config::i2cRead` callback.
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
- `OFFLINE` is a label. No call is refused because of it, a good transfer
  leads back to `READY`, and `offlineThreshold = 0` switches the label off.
  The application controls recovery. `probe()` remains independent of health.
- A fresh read returns `TIMEOUT` once if no measurement arrives within four
  one-shot times plus one second. In continuous mode it also needs 16 looks in
  a row without a new sample.
- The start after a one-shot that did not end writes power-down and triggers
  only if the mode field reads zero. Otherwise it returns `BUSY`.
- A raw write of a one-shot mode counts as a running one-shot.
- `getThresholds()` only reads. It no longer replaces the desired thresholds.
- Burst jobs with `IntConfig::FIFO_FULL` wait whole clock steps that cover four
  conversions, plus one step. Set the new `Config::clockStepMs` if the clock
  advances in steps above 1 ms. `writeIntConfiguration()` starts this wait too.
- While `startAttach()` runs, the start of another poll job returns `BUSY`. It
  returned `NOT_INITIALIZED` before.
- Burst framing follows the last confirmed hardware setting. Synchronous
  reads fall back to individual registers if burst mode is uncertain.
  Poll read jobs require confirmed burst mode.
- A register word that differs from the last settings ends the trust in all
  settings. The driver compares every readback, and looks by itself after an
  all-zero result and before `TIMEOUT` in continuous mode. So a restart of the
  sensor no longer gives a false 0 lux, if one setting differs from its reset
  value.
- `recover()` reads the four setting registers back and needs nine transfers.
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
- Confirm one-shot completion from CONFIGURATION. Ignore stale FLAGS and
  counters during the shot. Reject overlapping triggers and check uncertain
  writes before retriggering. A successful setter that reapplies CONFIGURATION
  or a successful `powerDown()` gives up the pending result.
- Keep waits, limits and ages correct if the clock steps back by up to 60 s and
  for intervals above 25 days. Ignore an older time handed to `tick()`.
- Report overload and threshold flags that a readiness check of the driver has
  cleared with the next `readFlags()`.
- Leave all output arguments unchanged if a read fails or finds nothing new.
- Wait between two checks of `tick()` after a failed transfer.
- Drop measurement state and burst framing after an uncertain general-call
  reset. Starts and sample reads return `CONFIG_UNKNOWN` until a full apply.
- Time gates, retries and samples from transfer completion. Check the read
  deadline before each transfer. Keep the four-period FIFO gate with cached
  readiness or an INT hint.
- Report rejected poll-job starts when idle. Preserve an active job's status.
- Reject the next float above each package's maximum lux threshold.
- Check initialization and poll ownership before synchronous
  fresh reads. Propagate readiness failures and expire waits across clock
  wrap, including the maximum timeout. Preserve pre-clock sample timestamps.
- Reject invalid ranges, numeric inputs and overflowing register windows.
  Decode every burst slot and report invalid exponents with `CRC_ERROR` even
  when checksum warnings are disabled. Keep suspect frames out of the
  trusted counter baseline.
- Compare complete LSB/CRC words around split sample and history reads.
  Preserve readiness on movement. Reject unsupported PicoStar INT use.
- Retain desired settings and record the first uncertain write, including
  typed configuration, power-down and the initial low threshold.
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
