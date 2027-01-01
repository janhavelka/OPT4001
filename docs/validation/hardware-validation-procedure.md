# OPT4001 Hardware Validation Procedure

A repeatable procedure for bringing up an OPT4001 board and capturing evidence
for the behaviour the native tests cannot prove: optical response, INT pulses,
FIFO timing, address straps, and fault/recovery paths.

## Session Record

Fill these fields before running any hardware or hardware-in-loop test.

| Field | Value |
| --- | --- |
| Date |  |
| Operator |  |
| Board |  |
| MCU target |  |
| Firmware commit |  |
| Library commit |  |
| Sensor package variant | PicoStar / SOT-5X3 |
| Sensor address wiring |  |
| Optical setup |  |
| Reference lux meter model/calibration |  |
| Cover glass/window details |  |
| Serial port / baud |  |
| I2C pullups / bus speed |  |
| INT wiring / pullup / capture channel |  |
| Logic analyzer model/sample rate |  |
| Pass/fail notes |  |

Save command transcripts, wiring notes, optical readings, analyzer traces and
failures with the session record. Only claim results supported by the captures.
Remove private details before sharing evidence.

## Build And Static Checks

Run the [local checks](release-checklist.md#local-checks) from the repository
root, including the native tests, build matrix and package checks. Record the
commit and results.

## Runs With The Hardware Test Runner

`tools/run_opt4001_hil.py` sends every command of the diagnostic console to a
board, compares the answers and all settings, puts the old settings back and ends
with one verdict.

### What to wire

One OPT4001 at SDA GPIO 8 and SCL GPIO 9 with pull-ups, supply and ground. The run
changes what INT does. If something hangs on INT that must not switch, leave `load` out
of the bench file, then INT never gets active. But it then tests no limits and no level.

- **Light.** Put the sensor in steady light between 100 and 250 lx. That is inside
  of range 0 of both packages, so every range can show it. Use daylight without
  clouds or a lamp on direct current. A lamp on the mains flickers, and the short
  measurements see that. Nobody may cast a shadow during the run.
- **INT.** To test the level of INT, connect it to GPIO 4 with a pull-up of 10 kOhm
  and build the firmware with `OPT4001_INT_PIN=4`. Then write `INT 4` into the
  wiring text of the bench file. Without it these tests are in the list of what was
  not tested. PicoStar has no INT pin.
- **PicoStar.** Build the firmware with `OPT4001_PICOSTAR=1`. For another address of
  the SOT-5X3 than `0x45` build it with `OPT4001_I2C_ADDRESS`. The
  [examples](../../examples/README.md) say how.

### The bench file

Copy `docs/hil/bench.example.json` to a place outside of the repository, one file for
each chip, and change:

| Field | What to write |
| --- | --- |
| `board` | The six digits that `version` shows as `board` |
| `label` | Your name for the board, as it is written on it |
| `target` | `esp32s3` or `esp32s2` |
| `dtr` | `true` for the ESP32-S2 with Arduino (USB CDC with TinyUSB), else `false` |
| `part` | Type and package as you read them on the chip or its order. With the word `PicoStar` the run expects a PicoStar, else a SOT-5X3. `part_proof` stays `register`: the chip proves that it is an OPT4001, but not which package it has |
| `probe` | The address that the ADDR pin selects |
| `supply_mv`, `wiring` | What you measured and connected |
| `other_devices` | Every other device on the bus as `{"addr": "0x44", "name": "second OPT4001", "general_call_ok": true}` |
| `allowed_classes` | Leave `bus` out if a device must not see a general call reset, and `load` if something at INT must not switch |
| `load` | What is connected to INT, and for how many seconds it may be on |
| `ranges` | `ulx`: the lowest and the highest light in microlux, see below |
| `operator` | Your initials |

For `ulx` read a lux meter beside the sensor, at the same distance and angle, and add to
both sides:

- the error of the meter and what the light changes during the run,
- 5 % for the linearity of the chip below 459 lx (328 lx for the PicoStar), 2 % above,
- 4 % for another kind of lamp, 0.4 % between two ranges,
- 0.015 % for each degree away from 25 °C.

The data sheet gives the last three as typical values (TI SBOS993A §7.5). A cover glass
or a window takes light away, so put it over the meter too. With a meter of 5 % the
limits are about 15 % around the reading. Without `ranges` the run only checks that
light, code and check sum belong together.

### The run

Flash the console from a clean checkout, press reset, close every terminal and run
from this same checkout (`pyserial` is needed for a port):

```text
python tools/run_opt4001_hil.py --bench <BENCH_FILE> --dry-run --full
python tools/run_opt4001_hil.py --bench <BENCH_FILE> --port <PORT> --framework arduino --full
python tools/run_opt4001_hil.py --bench <BENCH_FILE> --port <PORT> --framework arduino --full --plan cover
```

The run wants known settings, `int pol low` and an INT that is not active. If somebody has
worked with the console, type `int dir in`, `powerdown`, `flags clear` and `init` first.

The first line opens nothing and lists every command. The second one needs nobody and
takes some minutes. In the third one a person covers the sensor when the runner asks,
and the runner compares the light before, under the cover and after it.
`--framework esp-idf` is for the ESP-IDF example. Without `--full` or an `--allow` option
the runner only reads, and `--plan cover` is BLOCKED because its questions need
`--allow-setting`. `--soak-cycles <N>` or `--soak-seconds <S>` makes the soak case at
the end longer, up to 7 days. `--help` lists all options.

| Verdict | Exit code | Meaning |
| --- | --- | --- |
| PASS | 0 | Everything that the options allow ran and was good, and the settings are as before |
| FAIL | 1 | Board, chip or library did something wrong, for example a restart or a late answer |
| BLOCKED | 2 | Nothing was tested, for example wrong firmware or a wrong bench file |
| INCONCLUSIVE | 3 | Nobody can tell, for example after Ctrl+C or a lost port |

`result.json` in `hil_logs/<run_id>/` has every step and in `not_tested` what this
run says nothing about. Only the `result.json` of the newest full run for each target and
framework is stored, as `docs/hil/<run_id>.json`. If a run was killed,
`--restore-from <FOLDER>` puts the settings back.

CI runs the same plan against the console with a model of the chip, and again with one
fault each that must not pass: `python tools/test_opt4001_hil.py`. This is no hardware
evidence.

**Not yet proven on a real part.** The sensor clears the mode field of register 10
when a one-shot ends (TI SBOS993A §8.4.1, Figure 8-3). Every one-shot of the driver
depends on it, and so far only the data sheet says so. The case `mode_field` reads
register 10 before a one-shot, during it and after it. If this case fails, stop and keep
the result: then no reading by one-shot can be trusted.

The sections below are for what the runner cannot see. Use the console by hand for them,
see the [examples](../../examples/README.md). Issue one command at a time. `help` shows all
of them.

## Address And Package Matrix

The ID register of both packages is the same, so a response at `0x45` cannot establish
the package type. Build the firmware for the physical part before recording lux.

- For PicoStar/YMN expect the fixed address `0x45` with no ADDR or INT pin. `addr 0x44`
  and `init` must end with an error.
- For SOT-5X3/DTS make one run for each ADDR strap: GND, VDD and SDA. Record the strap
  for each setup. Test ADDR=SCL only on a fixture wired for it. Keep the trace separate
  because the datasheet lists the same address as ADDR=VDD.

`addr` and `package` select, `init` then starts the driver with the default settings.

## Conversion-Time Sweep

The runner reads with all twelve conversion times and looks at the value, the check sum
and the number of bits. It does not measure the time. Set `mode power`, then run `ctime 0`
followed by `read` with an analyzer on the bus. Repeat for 1 through 11. Record the index,
the time from the start write to the cleared mode field, counter and CRC for each. The
nominal times in milliseconds are 0.6, 1, 1.8, 3.4, 6.5, 12.7, 25, 50, 100, 200, 400
and 800.

## Freshness And Counter Behavior

Start a continuous 100 ms run with `measure 12 8 cont on`, then run `read 32`. The
counters must go on by one, modulo 16. Then run `try sample` twice and compare them with
the bus trace. An unchanged, valid counter must not be delivered twice as fresh. A polled
INT level can prompt a counter check but cannot prove freshness.

To test power-down retention, return to `mode power` so each read triggers one
conversion. Issue `start` and after 200 ms `sample`, and both once more. Do not use
`read`, it also reads FLAGS. Confirm in the trace that both samples checked
CONFIGURATION until its mode bits 5:4 were zero and returned different counters. Send
`powerdown` and exclude an intervening conversion or trigger in the trace. Use `flags` once
to capture the ready bit, then `try sample` immediately and again after 100 ms. Record
whether ready survived the configuration write. Neither call should publish the old
result. A new `read` should deliver a changed counter. Preserve the trace because another
FLAGS read clears the evidence.

## FIFO / Burst

The runner compares the counters of four stored samples with and without burst
transfers, and each of them with `slot 1` to `slot 3`. For the timing run `measure 12 8 cont on` and `i2c-burst on`. Allow at least four
completed conversions before issuing `burst`. Expect the counters to step back by one
modulo 16 from newest to oldest. `slot 0` through `slot 3` read one sample each and can
span different conversions, and `slot 0` may report `MEASUREMENT_NOT_READY` immediately
after a burst. Require a captured pulse or other independent hardware evidence for
FIFO-full timing.

## INT / Threshold Validation

Use SOT-5X3 with a pull-up and a logic analyzer or timestamped GPIO capture. PicoStar has
no INT pin. With a wire at INT the runner compares the level at rest, with an alert and
after `int dir in`, in both polarities. In continuous mode it counts measurements with
`int faults 4`: three do not set the flag, the fourth one does. Pulses, a light that
crosses the limits, the other fault counts and INT with `int latch off` need this:

1. Run `measure 12 8 cont on`, `int latch on confirm`, `int faults 1 confirm` and
   `int pol low confirm`.
2. Run `int on limits 1 1000 confirm`. Vary the illumination through both thresholds.
   Capture the INT line and `int` before issuing `flags`. Record the latched and cleared
   states. Repeat with `int latch off confirm`, where INT keeps its state between the
   limits, and with other fault counts and polarity.
3. Issue `int on sample confirm` and capture several conversion pulses. Then issue
   `int on fifo confirm` and check for a pulse every four conversions. A single `int`
   cannot establish pulse timing.
4. On a fixture that supports external triggering, run `powerdown` and `int dir in`. Run
   `read` to establish a counter baseline, then apply a controlled trigger. Capture the
   trigger and the changed result with `try sample` after the conversion.

## Optical Validation

Record reference lux meter model, calibration status, distance, light source,
sensor orientation, cover glass/window details, and expected tolerance before
testing.

Minimum points:

| Scene | Required record |
| --- | --- |
| Dark / covered sensor | Reference lux, OPT4001 lux, sample counter, CRC state. |
| Stable indoor light | Reference lux, OPT4001 lux, tolerance calculation. |
| Bright light | Reference lux, range/exponent, saturation/overload flags. |
| Under glass/window | Glass/window material, transmission assumption, before/after lux. |
| IR-rich source if available | Source type, reference reading, OPT4001 reading, notes. |

Application-specific optical compensation belongs outside the driver unless a
separate calibration policy is documented.

## Fault And Recovery

Run fault tests only on a fixture designed for them. Confirm that every device on the
bus can tolerate a general-call reset before you use `busreset`.

| Fault | Required evidence |
| --- | --- |
| Address NACK | Confirm the phase on the trace. Record code and detail of `probe` and `read`. A transfer reports a generic `I2C_ERROR`, only `probe <addr>` can tell `I2C_NACK_ADDR`. |
| Unplug/replug | Use repeated `read` commands and `health` to record failures up to `OFFLINE`. Record latencies and manual recovery with `recover`. |
| Power cycle/brownout | Use other settings than after power on, for example `range 3`. Record `config` and `settings` before the fault, after it and after `recover`. The driver sees the loss only when it reads a register that holds a setting. |
| Reset/reapply | Record the answer of `busreset apply confirm` and read back with `config`. |
| Stuck bus | Record the timeout and what `busrecover confirm` does. |
| Offline label | Verify that reads in `OFFLINE` still reach the bus and that the first good one restores `READY`. `probe` leaves the state alone. |

## Framework Matrix

Record result and log link for each:

| Framework / target | Build evidence | Hardware evidence |
| --- | --- | --- |
| Arduino ESP32-S2 |  |  |
| Arduino ESP32-S3 |  |  |
| Pure ESP-IDF ESP32-S2 |  |  |
| Pure ESP-IDF ESP32-S3 |  |  |

Static checks and CI configuration are useful, but completed build logs and
hardware transcripts are required before claiming validation for a target.
