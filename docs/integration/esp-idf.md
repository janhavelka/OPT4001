# ESP-IDF Integration

The repository root is an ESP-IDF component. The [manifest](../../idf_component.yml)
requires ESP-IDF 6.0.0 or later and lists ESP32-S2 and ESP32-S3. CI builds the
native diagnostic application in `examples/esp_idf/basic` on both targets.

## Boundary

- Entry point: `app_main()`.
- I2C: `driver/i2c_master.h` with `i2c_new_master_bus()`,
  `i2c_master_bus_add_device()`, `i2c_master_probe()`,
  `i2c_master_transmit()`, and `i2c_master_transmit_receive()`.
- The CLI reads nonblocking stdin with `getchar()`. Its 192-byte buffer accepts
  191 bytes plus the terminator and discards an overlong line through the
  next line ending. Commands can still block. Each `watch` attempt uses a
  blocking read with a 1500 ms wait budget.
- Timing/yield: `esp_timer_get_time()` and FreeRTOS task APIs through example
  transport callbacks.
- Forbidden in IDF examples: `Arduino.h`, `Wire.h`, `String`, `Serial`,
  `TwoWire`, `ArduinoCompat`, `IdfArduinoCompat`, and compiling Arduino example
  sources into the IDF example.

The driver core remains framework-neutral. Hardware access is injected through
`Config::i2cWrite`, `Config::i2cWriteRead`, optional `Config::gpioRead`,
`Config::nowMs`, and `Config::cooperativeYield`.

For a single-I2C-owner task, call bus-silent `bind()`, start `startAttach()`,
then call `poll(nowMs, 1)` from the owner loop. The default instruction budget
performs at most one transport callback per poll. The same job mechanism covers
sample, FIFO burst, configuration, and reset/reapply work; `cancelPollJob()` is
bus-silent. Driver instances require caller serialization and callbacks must
not re-enter the same instance.

## Component Use

ESP-IDF identifies local components by their directory name. Keep the checkout
directory named `OPT4001`, matching the example's `REQUIRES OPT4001`; rename a
GitHub ZIP extraction such as `OPT4001-main` before building the example.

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

The example disables `INT_PIN` by default (`GPIO_NUM_NC`). When enabled, it
configures that GPIO as an input with an internal pull-up.
Connect the required external pull-up as well (10 kOhm typical); the internal
pull-up does not replace it. PicoStar has no INT pin.

The example defaults to `CONFIG_FREERTOS_HZ=1000`. Conversion-poll waits and the
cooperative hook call `vTaskDelay(1)` so IDLE and lower-priority tasks can run.
An existing `sdkconfig` takes precedence over defaults. At 100 Hz a tick spans
10 ms. The actual delay depends on tick phase and scheduling. Timeout checks
still use elapsed milliseconds.

`include/OPT4001/Version.h` is generated from `library.json` and committed, so a
clean ESP-IDF checkout can include `OPT4001/OPT4001.h` without running
PlatformIO or a Python pre-generation step.

## Transport Status Mapping

The example adapter preserves `esp_err_t` in `Status::detail`.

| IDF result | OPT4001 status | Notes |
| --- | --- | --- |
| `ESP_OK` | `OK` | Transaction succeeded. |
| `ESP_ERR_TIMEOUT` | `I2C_TIMEOUT` | Timeout is distinguishable. |
| `ESP_ERR_INVALID_RESPONSE` | `I2C_ERROR` | Transaction-level NACK/invalid response; address vs data phase is not exposed by this transaction API. |
| `ESP_ERR_INVALID_ARG` | `INVALID_PARAM` | Adapter/API argument failure. |
| Missing adapter context/device handle | `INVALID_CONFIG` | Host configuration error; does not change device transport health. |
| `ESP_ERR_INVALID_STATE` | `I2C_BUS` | Driver or bus state fault. |
| Other `esp_err_t` | `I2C_BUS` | Raw value is kept in `detail`. |

`probe()` reads the full `DEVICE_ID` register pattern through this transport. A
successful I2C read with an unexpected ID returns `DEVICE_ID_MISMATCH`; timeout,
bus, and generic transaction failures are preserved as transport statuses.
The example `scan` command reports ACKs only. `discover` checks the device ID
at each supported address, reusing the active handle and creating temporary
handles for other addresses. Use `pkg` and `addr` to select the profile at
runtime. A response at `0x45` cannot distinguish the two packages.

## Example Contracts

Run the CLI, framework boundary and version checks from the repository root.

```sh
python tools/check_cli_contract.py
python tools/check_driver_tables.py
python tools/check_idf_example_contract.py
python tools/check_core_timing_guard.py
python tools/check_version_header_contract.py
```

When adding an Arduino CLI command, add the matching native IDF command or
document why parity is not applicable.

## Builds

In an activated ESP-IDF environment, run these commands from the repository
root. Use a clean example directory or preserve existing build output and
`sdkconfig` files before switching targets with `set-target`.

```sh
idf.py -C examples/esp_idf/basic set-target esp32s3 build
idf.py -C examples/esp_idf/basic set-target esp32s2 build
```

CI runs the same target builds with Espressif's ESP-IDF CI action.

