# ESP-IDF Integration

The repository root is an ESP-IDF component. The [manifest](../../idf_component.yml)
requires ESP-IDF 5.5.5 or later and lists ESP32-S2 and ESP32-S3. CI builds the
diagnostic console in `examples/esp_idf/basic` for both targets, with 5.5.5 and
with 6.1. The sources of the library contain no version switch. Only
`examples/esp_idf/basic/main/CMakeLists.txt` asks for the version, because the USB
console of the ESP32-S2 is a component of its own in ESP-IDF 6.

## Boundary

- Entry point: `app_main()`.
- The console is one source for Arduino and ESP-IDF, `examples/common/Opt4001Console.cpp`.
  `main.cpp` of each framework only starts it.
- I2C: `testkit::BoardI2c` in `examples/common/testkit/`, on `driver/i2c_master.h`.
  `examples/common/Opt4001Bus.h` connects it with the callbacks of the driver.
- Serial port, time and waiting: `testkit::BoardPort` in the same folder, on the
  console port of ESP-IDF, `esp_timer` and FreeRTOS.
- Forbidden in the IDF example and in the shared sources: `Arduino.h`, `Wire.h`,
  `String`, `Serial`, `TwoWire`, `ArduinoCompat` and `IdfArduinoCompat`.

The console is a diagnostic tool. It has no lock for a bus that several tasks use.

The driver core remains framework-neutral. Hardware access is injected through
`Config::i2cWrite`, `Config::i2cWriteRead`, optional `Config::i2cRead`,
`Config::gpioRead`, `Config::nowMs`, and `Config::cooperativeYield`.

For a single-I2C-owner task, call bus-silent `bind()`, start `startAttach()`,
then call `poll(nowMs, 1)` from the owner loop. The default instruction budget
performs at most one transport callback per poll. The same job mechanism covers
sample, FIFO burst, configuration, and reset/reapply work; `cancelPollJob()` is
bus-silent. Driver instances require caller serialization and callbacks must
not re-enter the same instance.

## Component Use

ESP-IDF identifies local components by their directory name. Keep the checkout
directory named `OPT4001`, matching the example's `REQUIRES OPT4001`; rename a
GitHub ZIP extraction such as `OPT4001-main` before building the example. The
example names every component that it uses, and its include folders are private.

The example already includes the repository root. For a separate application
beside the checkout, add the following before including `project.cmake` in
the application's top-level `CMakeLists.txt`. Add `REQUIRES OPT4001` to the
consuming component's `idf_component_register()` call.

```cmake
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../OPT4001")
```

The application owns the I2C bus, locking, timeout policy, bus-wide reset policy,
INT GPIO setup, ISR attachment, ISR-to-task signaling, and pin lifetime. The
driver only consumes the configured callbacks.

The example uses no INT pin by default. With `OPT4001_INT_PIN` in
`examples/common/BoardConfig.h` it configures that GPIO as an input with an
internal pull-up. A number that is no GPIO of the target ends the build. Connect the required external pull-up as well (10 kOhm typical);
the internal pull-up does not replace it. PicoStar has no INT pin.

`sdkconfig.defaults` sets `CONFIG_FREERTOS_HZ=1000`. An existing `sdkconfig` takes
precedence over defaults. At 100 Hz a tick spans 10 ms, so a wait takes longer.
Timeout checks still use elapsed milliseconds.

`include/OPT4001/Version.h` is generated from `library.json` and committed, so a
clean ESP-IDF checkout can include `OPT4001/OPT4001.h` without running
PlatformIO or a Python pre-generation step.

## Transport Status Mapping

The `i2c_master` calls return broad `esp_err_t` values and do not prove a missing
acknowledge. `examples/common/Opt4001Bus.h` maps them so, and keeps the raw code in
`Status::detail`:

| Result of the bus class | OPT4001 status | Notes |
| --- | --- | --- |
| Transfer completed | `OK` | |
| `ESP_ERR_TIMEOUT` | `I2C_TIMEOUT` | Does not prove an absent device or the failed phase. |
| Refused before the bus was used | `INVALID_PARAM` | Nothing was sent. |
| No acknowledge of an address-only probe | `I2C_NACK_ADDR` | The only case that proves an absent address. A transfer never gives it. |
| Any other `esp_err_t` | `I2C_ERROR` | A write may have reached the sensor. |

An own adapter may use `I2C_NACK_ADDR` and `I2C_NACK_DATA` for a transfer only if its
backend can tell the phase.

`probe()` reads the full `DEVICE_ID` register pattern through this transport. A
successful I2C read with an unexpected ID returns `DEVICE_ID_MISMATCH`; timeout,
bus, and generic transaction failures are preserved as transport statuses.
A response at `0x45` cannot distinguish the two packages.

## Example Contracts

Run the CLI, framework boundary and version checks from the repository root.

```sh
python tools/testkit/check_copy.py
python tools/check_cli_contract.py
python tools/check_driver_tables.py
python tools/check_idf_example_contract.py
python tools/check_core_timing_guard.py
python tools/check_version_header_contract.py
```

## Builds

In an activated ESP-IDF environment, run these commands from the repository
root. Use a clean example directory or preserve existing build output and
`sdkconfig` files before switching targets with `set-target`.

```sh
idf.py -C examples/esp_idf/basic set-target esp32s3 build
idf.py -C examples/esp_idf/basic set-target esp32s2 build
```

Both work with every supported ESP-IDF version. CI runs them with Espressif's
ESP-IDF CI action for 5.5.5 and 6.1.

