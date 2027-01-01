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
- A diagnostic console for ESP32-S2 and ESP32-S3, the same on Arduino and ESP-IDF,
  a hardware test runner and a [board procedure](docs/validation/hardware-validation-procedure.md).
- Tests of the driver with a fake transport, of the shipped console with a model of
  the chip and of the hardware test plan on that model, strict C++ compilation,
  package consumer checks and CI builds for both targets and frameworks.
- `examples/README.md` and a list of all console commands in the README.
- New console commands: `status`, `result`, `cancel`, `help <group>`, `help <command>`,
  `latest`, `value`, `probe <addr>`, `last burst`, `package use`, `alert`,
  `busrecover`, `invalidate`, `int on` and `limit`. `cancel` stops every command that
  runs.
- The build define `OPT4001_INT_PIN` of the examples, for a wire at INT. A number that
  is no GPIO of the ESP32 ends the build.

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
- The console is new and now the same on Arduino and ESP-IDF. It is on the shared
  parts in `examples/common/testkit/`. Every command ends with one line that has
  code, detail and effect, a program can send requests with a checksum, and no
  command blocks the input. The driver codes `BUSY` and `CANCELLED` are shown as
  `DRIVER_BUSY` and `DRIVER_CANCELLED`, because the short words belong to the
  command that runs.
- The hardware test runner is new: `tools/run_opt4001_hil.py`, a table of cases on
  the shared runner in `tools/testkit/`. It sends every command of the console on
  both frameworks, compares all settings after each change, puts them back and gives
  one verdict with an exit code. The light comes from a bench file. CI runs it
  against the console with a model of the chip, good and with faults.
- These console words do something else than before:

  | Command | Before | Now |
  | --- | --- | --- |
  | `status` | Read the flags and cleared them | State of driver and job from RAM, use `flags` |
  | `config`, `cfg` | Register 10, or live and remembered settings | All settings, read from the chip |
  | `settings` | The same as `cfg` | Only the remembered settings |
  | `addr <a>`, `pkg <p>` | Started the driver with it | `addr` and `package` only select it, then `init` |
  | `init` | On Arduino with the compiled package and address | With what `addr` and `package` selected |
  | `probe` | Refused without a started driver | Asks the chip that has answered last then |
  | `sample` | The stored sample | Reads a new one, `last` shows the stored one |
  | `read` | Light and frame | Also reads and clears the flags, for `overload` |
  | `read <n>` | 1 to 20 | 1 to 10000, `cancel` stops it |
  | `stress` | 10 reads without a number | Needs the number, up to 100000, one row for each 100 reads |
  | `burst` | Showed or set the transfer mode | Reads the four samples, `i2c-burst` sets the mode |
  | `slot <n>` | Waited for a new sample first on Arduino | Reads at once |
  | `int` | On Arduino register 11 and the limits | Is INT active? |
  | `int th <low> <high>` | Limits in lx and INT as output | Only the limits, as words. `int lux` takes lx, `int on limits` also switches INT on |
  | `int cfg <f>` | `threshold`, `conv`, `fifo`, a number on ESP-IDF | `limits`, `sample`, `fifo` |
  | `int dir in` | Only the direction | Also clears the flags, and with `int pol high` INT holds the line low |
  | `int pol`, `int latch`, `int dir` | Numbers on ESP-IDF | `low` and `high`, `on` and `off`, `in` and `out` |
  | `measure <r> ...` | `auto` and a missing last argument | 12 is automatic, all four arguments |
  | `reg <r>` | Any register, also 12 | 0 to 11. 12 is `flags`, because a read clears it, and 17 is `id` |
  | `wreg <r> <v>` | Any register | 8 to 11 |
  | `scan` | A map of all addresses, 400 kHz | The addresses from 0x08 on that answer, at 100 kHz |
  | `selftest` | Could leave other settings after an error | Puts the old settings back, reads them again and says `restored=yes` |
  | Other words for a value, for example `crc 1` or `mode continuous` | Taken | Refused, `help` lists the words |
  | Commands for INT, raw writes, general call reset | Ran at once | Need the last word `confirm` |
  | Any command during a job | Partly moved the job on | `BUSY` |

- These commands have a new name:

  | Before | Now |
  | --- | --- |
  | `readburst`, `fifo` | `burst`, which no longer starts a measurement: `start` first |
  | `lux`, `mlux`, `ulux` | `value lux`, `value milli`, `value micro`, `start` first too |
  | `read force`, `readblocking`, `start force` | `read forced`, `read`, `start forced` |
  | `tryread`, `trylux`, `raw` | `try sample`, `try lux`, `latest` |
  | `rreg`, `flags_raw` | `reg`, `flags` |
  | `poll`, `drdy` | `ready` |
  | `sampleage`, `snapshot`, `identify`, `scale` | `last`, `settings`, `id`, `timing` |
  | `state`, `online` | `health` or `status` |
  | `qwake`, `quickwake`, `pkg` | `quick`, `package` |
  | `int ready`, `int fifo`, `intpin` | `int on sample`, `int on fifo`, `int` |
  | `latch`, `pol`, `fault` | `int latch`, `int pol`, `int faults` |
  | `threshold`, `threshold raw`, `threshold default` | `int lux` and `int th`, `int default` |
  | `thcalc`, `thdecode`, `intcfg` | `limit lux`, `limit`, `config` |
  | `flags readyclear`, `clearflags` | `flags ready`, `flags clear` |
  | `reset`, `resetreapply` | `busreset`, `busreset apply` |
  | `bind`, `attach`, `unbind`, `job ...` | `own bind`, `own attach`, `own unbind`, `own ...` |
  | `watch`, `stop` | `read <n>` or `stress <n>`, `cancel` |
  | `selfcheck`, `discover` | `selftest`, `scan` and then `id` |

- The examples run I2C at 380 kHz instead of 400 kHz, because the ESP32 holds SCL
  low for only 1250 ns at 400 kHz and Fast mode asks for 1300 ns.
- The lowest ESP-IDF version is 5.5.5 instead of 6.0.0. CI builds the example with
  5.5.5 and 6.1, each for ESP32-S3 and ESP32-S2.
- `GIT_COMMIT` of a PlatformIO build has all 40 digits instead of a short number, so
  the hardware test runner can compare it with its checkout. `GIT_STATUS` is
  `unknown` instead of `clean` if Git cannot tell the state. Both are `unknown` if the
  library is only a folder in another repository. `VERSION_FULL` shows both.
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
- Report ESP32 Wire initialization failure. Preserve ambiguous Wire failures
  as `I2C_ERROR` so uncertain writes can trigger resynchronization.

### Removed

- Framework timing fallbacks from the driver, unused Arduino/Wire native
  test stubs and redundant private state.
- Console commands `healthmon` and `verbose` (every command shows its result and
  effect), `stress_mix` (its calls are in `selftest`), `diag` (use `config`, `settings`
  and `health`), `demo`, `regs` (use `dump` or `reg`), `flags raw`, `status_raw`, `adc2lux` and
  `raw2lux` (each sample shows its code and its light), `?`, and `range`, `ctime`,
  `mode`, `quick`, `i2c-burst`, `int latch` and the like without a value (use `config`
  or `settings`). Commands in upper case are refused.
- These values of the old console: the mantissa, the check sum bits, the raw words
  beside a decoded register (use `reg`), the register names in `dump`, the reserved bits,
  the parts of the identity, the success rate, the build time, the callbacks and limits
  of the driver, the counter gaps and the rate of `watch`, and the table of all
  ranges. `timing` shows the full range and the step of the range in use.
- The own I2C and console helpers of the examples (`I2cTransport.h`, `I2cScanner.h`,
  `HealthView.h`, `CliStyle.h`, `Log.h` and others, and `Opt4001IdfI2cTransport`).
  `examples/common/Opt4001Bus.h` replaces the transport for both frameworks.
- The old runner `tools/hil_opt4001_runner.py` with its groups.
- Completed implementation prompts, superseded audit reports and obsolete
  validation records. The maintained [documentation index](docs/README.md)
  links the current contracts, reference notes and verification procedures.
- Vendor PDFs from PlatformIO archives. The originals remain in the repository.
