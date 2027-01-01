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
native transport and build commands.

## Quick start

This Arduino-ESP32 sketch uses a dedicated bus. Copy the example adapter
[I2cTransport.h](examples/common/I2cTransport.h) beside your `main.cpp` or
sketch. It is example code, separate from the public driver API. Change the
pins and package for your board. The default configuration uses auto-range,
100 ms conversions and power-down between one-shots.

```cpp
#include <Arduino.h>
#include <Wire.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "OPT4001/OPT4001.h"
#include "I2cTransport.h"

OPT4001::OPT4001 sensor;

void setup() {
  Serial.begin(115200);
  constexpr uint16_t timeoutMs = 50;
  if (!Wire.begin(8, 9, 400000)) {
    Serial.println("I2C setup failed");
    return;
  }
  Wire.setTimeOut(timeoutMs);

  OPT4001::Config cfg;
  cfg.packageVariant = OPT4001::PackageVariant::SOT_5X3;
  cfg.i2cAddress = 0x45;
  cfg.i2cTimeoutMs = timeoutMs;
  cfg.i2cUser = &Wire;
  cfg.i2cWrite = transport::wireWrite;
  cfg.i2cWriteRead = transport::wireWriteRead;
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
or the bus failed, call `recover()` to write the settings again. The example
adapter relies on the Wire timeout set
by the bus owner. On ESP32, Wire result 2 can indicate several failures,
so the adapter reports `I2C_ERROR` and preserves the code in `Status::detail`.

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

| CLI index | Conversion setting | Time (µs) | Rounded up (ms) | Effective bits |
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

The [Arduino CLI](examples/01_basic_bringup_cli/main.cpp) and
[native ESP-IDF CLI](examples/esp_idf/basic/main/main.cpp) are diagnostic
examples. Check board pins before flashing. Start with `help`, `version`,
`probe`, `id` and `cfg` at 115200 baud. Use `read` for a measurement.
`diag` skips FLAGS. `selftest` can consume flags and run recovery.

## Development

On Windows use the VS Code-managed PlatformIO installation through the
repository wrapper. The repository pins pioarduino `55.03.311` and
`platformio/native@1.2.1`.

```powershell
.\scripts\pio.cmd --version
.\scripts\pio.cmd test -e native
.\scripts\pio.cmd run -e native_core_no_arduino
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
python -m unittest discover -s tools -p 'test_*.py'
python tools/hil_opt4001_runner.py --parser-self-test
python tools/hil_opt4001_runner.py --cli idf --group smoke --dry-run
```

The [full checklist](docs/validation/release-checklist.md#local-checks)
includes contract checks, version verification, packaging, a clean consumer
and both native ESP-IDF builds. Native tests use a fake transport.

Live serial runs require `pyserial`. Read the
[hardware procedure](docs/validation/hardware-validation-procedure.md)
before using the runner. Even the smoke group scans and changes device
state. Inspect the transcripts in `hil_logs/` before claiming hardware results.

[Documentation index](docs/README.md) · [Contributing](CONTRIBUTING.md) ·
[MIT license](LICENSE)
