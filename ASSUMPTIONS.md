# OPT4001 Implementation Assumptions

These choices affect how an application configures the sensor and interprets
its readings. See the [driver contracts](docs/integration/driver-contracts.md)
for timing, recovery and error handling.

## Assumptions

1. `Config::packageVariant` defaults to `PackageVariant::SOT_5X3`.
   For PicoStar, set `PackageVariant::PICOSTAR`, use address `0x45`, and leave
   the INT hook disabled. Both packages can respond at `0x45` with the same
   device ID. Selecting the wrong package changes the lux and threshold scale.

2. `bind()` and `begin()` accept only `POWER_DOWN` or `CONTINUOUS`.
   In power-down, call `startConversion()` or a blocking read helper for a
   one-shot. Writing a one-shot mode through `writeConfiguration()` also
   triggers a conversion and returns `IN_PROGRESS`.

3. Fresh-sample readiness requires hardware evidence.
   Elapsed conversion time is only a gate for bounded register polling. Fresh
   reads require the conversion-ready flag or a sample-counter advance from the
   last trusted fresh sample. A latched flag can outlive a conversion, so
   a valid frame with the same counter is rejected even after power-down.
   A polled SOT-5X3 INT level can prompt a counter check. It cannot reliably
   capture a roughly 1 µs conversion/FIFO pulse or distinguish another
   source holding a shared line asserted. The application owns any interrupt
   capture and signaling.

4. High-speed I2C entry and SMBus alert response are not wrapped as dedicated
   driver APIs.
   The application or bus controller handles these bus-wide procedures.

5. Window-transmission and similar optical calibration factors are left to the
   application layer.
   The application notes discuss those corrections, but they depend on system
   mechanics such as cover-glass transmission and enclosure geometry, so the
   library does not bake them into the core lux conversion path.

6. Full-scale and resolution helpers treat `Range::AUTO` as the maximum range.
   In auto-range mode the sensor can land on any exponent from 0 to 8, so the
   driver cannot know a single fixed full-scale or resolution value from config
   alone. Helpers such as `getCurrentFullScaleLux()` and
   `getCurrentResolutionLux()` use range 8 when configured for `AUTO`.
   Use `getSampleFullScaleLux()` and `getSampleResolutionLux()` for a frame's
   exponent. Resolution uses the currently configured conversion time.
   Full-scale values are rounded nominal values.

7. INT-pin hardware trigger is not wrapped as a core driver helper.
   The datasheet documents using the SOT-5X3 INT pin as a one-shot trigger
   input. Configure `IntDirection::PIN_INPUT` and generate the trigger at
   the board layer. The driver only samples GPIO through `Config::gpioRead`.
