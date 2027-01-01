# OPT4001 ambient light sensor driver

A C++17 driver for the Texas Instruments OPT4001. It supports PicoStar and
SOT-5X3 sensors, with Arduino and native ESP-IDF examples for ESP32-S2 and
ESP32-S3. The application owns the I2C bus, pins, timeouts and scheduling.
The driver uses injected callbacks, fixed storage and no framework headers.

Use a blocking one-shot for occasional readings, continuous mode for a stream,
or [poll jobs](#shared-bus-integration) to limit bus work per loop. The driver
decodes lux, CRC, the sample counter and three FIFO history slots. It also
supports manual and automatic range, quick wake, thresholds and interrupts.

**Release status** — Development is [unreleased](CHANGELOG.md#unreleased).
The planned first release is 1.0.0. The number in [library.json](library.json)
identifies a development build until release preparation.

## Choose the package and wiring

| Package | 7-bit I2C address | Lux per ADC code | Pins |
| --- | --- | ---: | --- |
| PicoStar (YMN) | `0x45` | 312.5 µlx | No ADDR or INT |
| SOT-5X3 (DTS) | `0x44`, `0x45`, `0x46` | 437.5 µlx | ADDR and configurable INT |

Both packages can answer at `0x45` with the same device ID. Set
`Config::packageVariant` to match the fitted part. The wrong scale affects
both lux readings and thresholds. The default is SOT-5X3 at `0x45`.

Use 1.6–3.6 V for VDD. The sensor requires VDD ≤ VI2C ≤ 5.5 V for the
I2C pull-up supply. Check the controller and every other device on the bus
before choosing that voltage. See [TI SBOS993A](https://www.ti.com/lit/ds/symlink/opt4001.pdf)
§§7.3 and 7.5 and the [address table](docs/reference/OPT4001_datasheet.md#i²c-addresses)
for the ambiguous ADDR=SCL entry.

## Installation

### PlatformIO

Add the repository to your project's `platformio.ini`. Pin a reviewed commit
for reproducible builds.

```ini
lib_deps =
  https://github.com/janhavelka/OPT4001.git
```

### Manual

Add `include/` to the compiler's include path and compile `src/OPT4001.cpp`.
The checked-in `include/OPT4001/Version.h` is generated from `library.json`.
A clean checkout needs no generation step.

### ESP-IDF

Keep the component directory named `OPT4001` and add it to
`EXTRA_COMPONENT_DIRS` before including `project.cmake`. Use
`REQUIRES OPT4001` in the consuming component. See the
[ESP-IDF guide](docs/integration/esp-idf.md) for a CMake example, the
I2C callbacks and build commands. It needs ESP-IDF 5.5.5 or newer.

## Quick start

This Arduino-ESP32 sketch uses a dedicated bus. Copy the example adapter
[Opt4001Bus.h](examples/common/Opt4001Bus.h) and the folder
[testkit](examples/common/testkit/) beside your `main.cpp` or sketch. They
are example code, separate from the public driver API. Any other I2C code
works too: `Config` takes two callbacks, `i2cWrite` and `i2cWriteRead`. Change
the pins and package for your board. The default configuration uses auto-range,
100 ms conversions and power-down between one-shots.

```cpp
#include <Arduino.h>
#include <Wire.h>
#include "OPT4001/OPT4001.h"
#include "Opt4001Bus.h"
#include "testkit/testkit_i2c_port.h"

OPT4001::OPT4001 sensor;
testkit::BoardI2c bus;  // Wire on Arduino, i2c_master.h on ESP-IDF

void setup() {
  Serial.begin(115200);
  if (bus.begin(8, 9) != 0) {  // SDA, SCL
    Serial.println("I2C setup failed");
    return;
  }

  OPT4001::Config cfg;
  cfg.packageVariant = OPT4001::PackageVariant::SOT_5X3;
  cfg.i2cAddress = 0x45;
  opt4001_bus::connect(cfg, bus);
  cfg.nowMs = [](void*) -> uint32_t { return millis(); };
  cfg.cooperativeYield = [](void*) { vTaskDelay(1); };

  const auto status = sensor.begin(cfg);
  if (!status.ok()) {
    Serial.println(OPT4001::errorName(status.code));
  }
}

void loop() {
  if (sensor.isInitialized()) {
    OPT4001::Sample sample;
    const auto status = sensor.readBlocking(sample, 500);
    if (status.ok()) {
      Serial.printf("%.3f lux\n", sample.lux);
    } else {
      Serial.println(OPT4001::errorName(status.code));
    }
  }
  delay(1000);
}
```

This example prints failed reads and tries again. After the sensor lost power
or the bus failed, call `recover()` to write the settings again. On ESP32 a
missing acknowledge looks like other errors of a transfer, so the adapter
reports `I2C_ERROR` and keeps the code of the framework in `Status::detail`.

## Reading samples

| Need | API and result |
| --- | --- |
| Start or wait for a one-shot | `readBlocking(sample, timeoutMs)` requires a progressing `Config::nowMs` clock. In continuous mode it waits for fresh data. |
| Check without waiting for conversion | `readSample()` returns `MEASUREMENT_NOT_READY` if no fresh evidence exists. `tryReadSample()` returns `OK` with `didRead = false` in that case. Both may perform I2C. |
| Inspect the current registers | `readLatestSample()` can return a repeated result. It updates the cache without advancing the fresh counter. |
| Read from RAM | `getLastSample()` returns the last cached decode, including warning frames. Check `crcValid` and the exponent before use. |
| Read history | `readBurst()` returns RESULT, FIFO0, FIFO1 and FIFO2 in newest-first order. `readSampleSlot(0)` requires freshness. Slots 1–3 read history directly. |

**Freshness.** For a pending one-shot, the driver checks CONFIGURATION
bits 5:4. The sensor clears them on completion. An old ready flag or changed
counter cannot finish that shot. A second trigger returns `BUSY` while the
shot is pending. A successful setter that reapplies CONFIGURATION or a
successful `powerDown()` gives up that result. Read it first to keep it.
Fresh means "not read before". In continuous mode the first fresh sample
after a new setting can still be one measured with the old setting.

Continuous and externally triggered reads start with FLAGS and then use the
4-bit sample counter. They reject a repeated valid counter. Exactly 16 missed
conversions can look like no change. INT can prompt a check. Reading FLAGS
clears it in the sensor. If a readiness check did that, the next `readFlags()`
still reports the overload and threshold bits it saw.

**CRC and numeric results.** Check the operation status before using an
output. `CRC_ERROR` carries decoded data. Inspect each slot of a burst.
Disabling `verifyCrc` suppresses checksum warnings, but `crcValid` is still
computed. An invalid exponent always gives `CRC_ERROR`, zero ADC codes,
NaN floating-point lux and zero integer lux. Neither an invalid exponent
nor a failed checksum establishes a new trusted counter.

**Timing.** Set `Config::mode` to `POWER_DOWN` or `CONTINUOUS`. For manual
one-shots, `startConversion()` returns `IN_PROGRESS` on acceptance. Use
`getOneShotBudgetMs(mode)` to account for wake-up and forced auto-range.
Allow extra time for range changes, bus traffic and scheduling. A blocking
timeout covers the wait after starting a conversion. Even a zero timeout
can issue the start write. A pending transfer may finish after the deadline.
If a failed trigger may have arrived, the next check or start reads the mode
immediately. A nonzero mode confirms activity. Zero allows a new start
without crediting a result to the failed trigger. A read returns `TIMEOUT`
once if no measurement arrives within four one-shot times plus one second.
In continuous mode it also needs 16 looks in a row without a new sample.
Set `Config::clockStepMs` if the clock advances in steps above 1 ms, for
example 10 for a FreeRTOS tick clock at 100 Hz.

| Index | Conversion setting | Time (µs) | Rounded up (ms) | Effective bits |
| ---: | --- | ---: | ---: | ---: |
| 0 | `US_600` | 600 | 1 | 9 |
| 1 | `MS_1` | 1000 | 1 | 10 |
| 2 | `MS_1_8` | 1800 | 2 | 11 |
| 3 | `MS_3_4` | 3400 | 4 | 12 |
| 4 | `MS_6_5` | 6500 | 7 | 13 |
| 5 | `MS_12_7` | 12700 | 13 | 14 |
| 6 | `MS_25` | 25000 | 25 | 15 |
| 7 | `MS_50` | 50000 | 50 | 16 |
| 8 | `MS_100` | 100000 | 100 | 17 |
| 9 | `MS_200` | 200000 | 200 | 18 |
| 10 | `MS_400` | 400000 | 400 | 19 |
| 11 | `MS_800` | 800000 | 800 | 20 |

## Shared-bus integration

One task should own the instance and bus, or the application must serialize
access to both. Callbacks must honour their timeout and must never re-enter
the same driver. Keep driver calls out of ISRs.

1. Configure `CONTINUOUS` and `burstMode = true`. Check `bind(cfg)` for
   `OK`, then `startAttach()` for `IN_PROGRESS`. Both calls are bus-silent.
2. While `pollBusy()`, call `poll(nowMs, 1)` once per owner turn. Each call
   issues at most one transport callback. Attach needs one ID read and four
   configuration writes. Proceed only on terminal `OK`.
3. Start `startReadBurst()` and check for `IN_PROGRESS`. Service it with the
   same poll loop. It can take multiple polls to establish readiness before
   the 16-byte transfer.
4. On `OK` or `CRC_ERROR`, save the poll status and check `getLastBurst(frame)`
   **before starting another read job**. Starting the next job invalidates
   the cached burst. Handle other errors before scheduling more work.

Poll read jobs require confirmed hardware burst mode. Synchronous reads also
work without it. They compare the LSB/CRC word before and after the other
register reads. A change returns `MEASUREMENT_NOT_READY`. Equal words cannot
guarantee an atomic snapshot. A rejected job start updates `lastPollStatus()`
and idle `poll()`. A competing start leaves the active job's status intact.

## Diagnostics and recovery

- `probe()` checks the full `DEVICE_ID` word (`0x0121`) without changing
  health. A mismatched ID returns `DEVICE_ID_MISMATCH` with the raw word in
  `detail`. A transport failure retains the adapter's status.
- Failed transfers in a row move the driver from `READY` to `DEGRADED` and
  at `offlineThreshold` to `OFFLINE`. Both are labels: no call is refused, and
  the next good transfer leads back to `READY`. `recover()` checks the identity
  and writes the desired configuration again. It also resets the freshness
  baseline, so a retained sample may repeat.
- Check `hardwareConfigDirty()` and `hardwareConfigDirtyError()` after raw
  writes or failed configuration updates. A timeout can follow delivery of
  a single configuration write, power-down or the first threshold at attach.
- Call `invalidateDeviceState()` when the sensor may have lost its settings:
  after a brown-out or power cycle of its supply, or after another driver sent
  a general-call reset. It sends nothing. Starts and sample reads then return
  `CONFIG_UNKNOWN` until `recover()` has written the settings and read them back.
- The driver finds some restarts alone. It compares every threshold,
  CONFIGURATION and INT register that it reads with the last settings, and one
  difference has the same effect as `invalidateDeviceState()`. It looks after an
  all-zero result and before `TIMEOUT` in continuous mode. A restart between two
  one-shots stays unseen: the light is right, but thresholds and INT settings
  have their reset values. If you need them, call `getThresholds()` from time to
  time.
- `powerDown()` reports write errors. `end()` attempts best-effort shutdown.
  `unbind()` releases the binding without I2C.
- **General-call reset affects the entire bus.** Use `softReset()`,
  `resetAndReapply()` or `startResetAndReapply()` only when all devices
  tolerate address `0x00` and command `0x06`. Then call
  `invalidateDeviceState()` and `recover()` on every other OPT4001 object. If
  delivery is uncertain, the same applies to this one.
- With `InterruptLatch::LATCHED` an alert holds INT until FLAGS are read or an
  SMBus alert response is answered. When several devices share the line,
  `readAlertResponse()` returns the address of one asserting device, lowest
  address first, and that device releases the line. Repeat it until the line is
  released. It needs the optional `Config::i2cRead` callback.

See the [driver contracts](docs/integration/driver-contracts.md) for clock
ownership, recovery, cancellation and numeric limits. The application handles
optical compensation, INT capture and input triggering.

## Chip Functions

Sections of TI SBOS993A and the calls for them. The header table at the
`OPT4001` class lists all calls that write. `tools/check_driver_tables.py`
compares both tables with the code.

| Section | Chip function | Calls |
| --- | --- | --- |
| §7.5 | Power-on reset | No call: the data sheet gives no start-up time. The application waits until the supply is stable, calls `begin()` and tries again after an error. |
| §8.3.3.1 | Sample counter | `readSample()`, `sampleCounterDelta()` |
| §8.3.3.2 | Output CRC | `readSample()`, `setVerifyCrc()` |
| §8.3.4 | FIFO with three older results | `readBurst()`, `startReadBurst()`, `readSampleSlot()` |
| §8.4.1 | Power-down mode | `powerDown()`, `setMode()` |
| §8.4.1 | Continuous mode | `setMode()`, `startConfigureMeasurement()`, `readSample()` |
| §8.4.1 | One-shot with forced or regular auto-range | `startConversion()`, `readBlocking()`, `getOneShotBudgetMs()` |
| §8.4.1 | One-shot by a pulse on INT | `setIntDirection()`, then `readSample()`. The application drives the pin. |
| §8.4.1 | Quick wake | `setQuickWake()`, `configureMeasurement()` |
| §8.4.2 | Thresholds and fault count | `setThresholds()`, `setThresholdsLux()`, `getThresholds()`, `restoreDefaultThresholds()`, `setFaultCount()` |
| §8.4.2 | INT latch and polarity | `setInterruptLatch()`, `setInterruptPolarity()`, `readIntPinAsserted()` |
| §8.4.2 | INT function: threshold, each conversion, each fourth conversion | `setIntConfig()`, `enableThresholdInterrupt()`, `enableConversionReadyInterrupt()`, `enableFifoFullInterrupt()` |
| §8.4.3 | Light range, automatic or one of nine | `setRange()`, `configureMeasurement()`, `getRangeFullScaleLux()` |
| §8.4.4 | Conversion time, 12 values | `setConversionTime()`, `configureMeasurement()`, `getConversionTimeUs()` |
| §8.4.5 | Light in lux, one scale for each package | `readLux()`, `readMilliLux()`, `readMicroLux()`, `adcCodesToLux()`, `luxToThreshold()` |
| §8.4.6 | Resolution | `getRangeResolutionLux()`, `getEffectiveBits()` |
| §8.5.1 | Interface reset after SCL was low for 28 ms | No call: the chip does this alone. Every transfer selects its register again, so the driver needs no action. |
| §8.5.1.1 | Three addresses | `bind()`, `begin()` |
| §8.5.2.1 | High-speed mode | No call: the controller sends the code 00001xxx before the address, so this belongs to the bus driver. |
| §8.5.2.2 | Burst read | `setBurstMode()`, `readBurst()`, `readRegisters()` |
| §8.5.2.3 | Reset by general call 06h, for every device on the bus that supports it | `softReset()`, `resetAndReapply()`, `startResetAndReapply()`, then `invalidateDeviceState()` on the other drivers |
| §8.5.2.4 | SMBus alert response, with the optional `i2cRead` callback | `readAlertResponse()` |
| §8.6.1.13 | Flags: overload, ready, high, low | `readFlags()`, `clearFlags()`, `clearConversionReadyFlag()` |
| §8.6.1.14 | Device ID | `readDeviceId()`, `probe()` |

## Examples

| Example | What it is |
| --- | --- |
| `examples/01_basic_bringup_cli/` | The diagnostic console on Arduino |
| `examples/esp_idf/basic/` | The same console on ESP-IDF |

`examples/common/` is example-only glue and is not part of the library. The
console is a diagnostic tool, not a production bus manager. It has no lock for
a bus that several tasks use. [examples/README.md](examples/README.md) says how
to set the pins, start the console and use it.

### Console commands

The console reaches every call of the driver and every register. Commands of the
classes `load` and `bus` act on something outside of the chip and run only with
the last word `confirm`. A program can send the same commands as requests with a
checksum. The native test compares this list with the console.

<!-- commands -->
```text
[console]
  help [group|command]             - [cached] List commands or explain one
  version                          - [cached] Library, commit, framework, board
  status                           - [cached] Last known state of driver and job
  result                           - [cached] End of the last command that was not cached
  cancel                           - [cached] Stop the running job
  color <on|off>                   - [cached] Colour of the text for people
[light]
  read                             - [clears] New measurement, wait for it, with its flags
  read forced                      - [clears] The same, the range is searched from the start
  read <count:1..10000>            - [clears] New measurements, one row for each
  start                            - [read] Start one measurement and do not wait (mode power)
  start forced                     - [read] The same, the range is searched from the start
  ready                            - [clears] Has a measurement ended? sample then finds out if it is new
  sample                           - [clears] Read it when it is ready
  value <lux|milli|micro>          - [clears] The same, only the light in this unit
  try <sample|lux>                 - [clears] One turn of a loop. init and recover make an old sample new again
  latest                           - [read] Read the result registers, ready or not
  slot <slot:0..3>                 - [clears] 0: as sample, 1 to 3: one of the stored samples
  burst                            - [clears] The new sample and the three before it
  last                             - [cached] The sample that was read last, and its age
  last burst                       - [cached] The four samples of the last burst
  flags                            - [clears] Read the flags, that clears them
  flags ready                      - [clears] Clear only the ready flag
  flags clear                      - [clears] Clear all flags
[chip]
  init                             - [setting] Start the driver with addr and package, default settings
  config                           - [read] Read all settings from the chip
  settings                         - [cached] Settings that the driver remembers, level at INT
  timing                           - [cached] Times and steps of the remembered settings
  range <0..8>                     - [setting] Range 0: 459 lx, each next one doubles it (SOT-5X3)
  range auto                       - [setting] The chip finds the range
  ctime <0..11>                    - [setting] Time 0: 0.6, 4: 6.5, 6: 25, 8: 100, 11: 800 ms
  mode <power|cont>                - [setting] Sleep between measurements, or measure all the time
  quick <on|off>                   - [setting] Sleep less deep, wakes 0.5 ms faster
  measure <range:0..12> <ctime:0..11> <power|cont> <on|off> - [setting] Range (12: auto), time, mode, quick
  i2c-burst <on|off>               - [setting] Several registers in one transfer
  crc                              - [cached] Does the driver look at the check sum?
  crc <on|off>                     - [setting] Driver ends a read with a wrong check sum as an error
  powerdown                        - [setting] Stop measuring
  recover                          - [setting] Write the last wanted settings again
  invalidate                       - [setting] Tell the driver that the chip lost its settings
  end                              - [setting] Stop measuring and the driver, init starts it again
  health                           - [cached] Counters and last errors of the driver
[int-pin]
  int                              - [cached] Is INT active? Needs the pin of the board
  int dir in                       - [setting] INT lets go, with int pol high it is held low. Clears the flags
  int dir out confirm              - [load] The chip drives INT
  int cfg <limits|sample|fifo> confirm - [load] What INT shows: limits, each or 4 samples
  int pol <low|high> confirm       - [load] Active level of INT
  int latch <on|off> confirm       - [load] on: INT stays until flags, off: until the light is back
  int faults <1|2|4|8> confirm     - [load] So many samples outside of the limits
  int th                           - [read] Read the limits
  int th <low:0..65535> <high:0..65535> confirm - [load] Limits as words
  int lux <low:0.000..15000000.000> <high:0.000..15000000.000> confirm - [load] Limits in lx
  int default confirm              - [load] Limits that no light reaches
  int on limits <low:0.000..15000000.000> <high:0.000..15000000.000> confirm - [load] Output with limits in lx
  int on sample confirm            - [load] Output with a pulse for each sample
  int on fifo confirm              - [load] Output with a pulse for four samples
  limit <word:0..65535>            - [cached] What a limit word means
  limit lux <0.000..15000000.000>  - [cached] Word for a light
[registers]
  reg <reg:0..11>                  - [read] Read a register, 12 is flags and 17 is id
  dump                             - [clears] Read registers 0 to 12, that clears the flags
  wreg <reg:8..11> <value:0..65535> confirm - [load] Raw write, recover puts the settings back
  config write <value:0..65535> confirm - [load] Register 10, the driver takes it over
  intcfg write <value:0..65535> confirm - [load] Register 11, the driver takes it over
[bus]
  scan                             - [read] Look for devices
  probe                            - [read] Does the chip answer with its identity?
  probe <addr:0x08..0x77>          - [read] Does a device answer at this address?
  id                               - [read] Read the identity
  addr                             - [cached] Selected address and package, and the address in use
  addr <addr:0x44..0x46>           - [cached] Select the address for init and own bind
  package <sot|pico>               - [cached] Select the package for init and own bind
  package use <sot|pico>           - [setting] Change it in the running driver
  alert confirm                    - [bus] Ask who holds INT (SMBus)
  busreset confirm                 - [bus] General call reset, then init
  busreset apply confirm           - [bus] General call reset, then the last settings again
  busrecover confirm               - [bus] Free a stuck bus
[owner]
  own                              - [cached] State of the jobs that own poll moves on
  own bind                         - [setting] Bind to the address of addr, without clock and transfer
  own attach                       - [setting] Check the identity and write the settings
  own read                         - [clears] Read the new sample
  own burst                        - [clears] Read the new sample and the three before it
  own measure <range:0..12> <ctime:0..11> <power|cont> <on|off> - [setting] As measure
  own reset confirm                - [bus] As busreset apply
  own poll <transfers:0..255>      - [setting] Move it on with so many transfers at most
  own unbind                       - [setting] Forget chip and settings, no transfer
[tests]
  stress <count:1..100000>         - [clears] Many measurements, one row for 100
  selftest                         - [setting] All kinds of calls. INT is off meanwhile, the flags are clear then
```

## Development

On Windows use the VS Code-managed PlatformIO installation through the
repository wrapper. The repository pins pioarduino `55.03.311` and
`platformio/native@1.2.1`.

```powershell
.\scripts\pio.cmd --version
.\scripts\pio.cmd test -e native -e native_console
.\scripts\pio.cmd run -e native_core_no_arduino
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
python tools/test_opt4001_hil.py
```

The [full checklist](docs/validation/release-checklist.md#local-checks)
includes contract checks, version verification, packaging, a clean consumer
and the native ESP-IDF builds. Native tests use a model of the chip.
`tools/test_opt4001_hil.py` runs the plan for a board against that model and
needs a C++17 compiler.

`tools/run_opt4001_hil.py` runs the same plan on a board and needs `pyserial`.
Read the [hardware procedure](docs/validation/hardware-validation-procedure.md)
first: the run changes settings of the chip and puts them back.

[Documentation index](docs/README.md) · [Contributing](CONTRIBUTING.md) ·
[MIT license](LICENSE)
