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
commit and results. Preview both command plans without opening a serial port.

```bash
python tools/hil_opt4001_runner.py --cli arduino --group all-safe --dry-run
python tools/hil_opt4001_runner.py --cli idf --group all-safe --dry-run
```

For live tests, select the correct firmware and wiring first. The runner's
`--package` and `--address` options only label the log. Use `--strict-expected`
to flag missing tokens for commands with expected patterns. A `Usage:`
diagnostic fails the command in both modes. Check the Markdown or JSON log for
complete responses, including the final stress summaries. Set `--idle-timeout`
longer than quiet gaps in output and allow enough time for each command with
`--command-timeout` and `--stress-timeout`.

## CLI Command Notes

Both consoles accept the commands below unless a framework is named. Use
`help` to check the flashed firmware. Issue one command at a time and wait
for each session to finish before changing settings. Bare `watch` reports
state. Use `stop` to cancel an active session.

## Address And Package Matrix

Both examples start with SOT-5X3 at `0x45`. On an isolated fixture, use
`discover` to check device IDs at the supported addresses. A response at
`0x45` cannot establish package type. Select the profile that matches the
physical part before recording lux.

- For PicoStar/YMN, leave Arduino's `board::INT_PIN` disabled. From the
  default address select `pkg pico`. Expect fixed address `0x45` with no
  ADDR or INT pin. Check that selecting another address is rejected.
- For SOT-5X3/DTS, start from the default package and select the wired address
  with `addr 0x44`, `addr 0x45` or `addr 0x46`. Record the ADDR strap for
  each setup. Test ADDR=SCL only on a fixture wired for it. Keep the trace
  separate because the datasheet lists the same address as ADDR=VDD.

Both CLIs apply a profile change immediately and attempt to restore the
previous profile on failure. Check the status, `pkg`, `addr`, `probe` and
`id`. Arduino `init` restores the compiled defaults, so omit it after a
profile change.

## Smoke test

Run on a fixture where bus scanning and configuration changes are allowed.

```text
version
scan
probe
id
cfg
state
read
lux
selftest
```

`scan` detects ACKs. Verify that `probe` succeeds and `id` reports the
expected fixed pattern. Record any `CRC_ERROR` and inspect the frame before
using a reading. The ESP-IDF smoke group uses `drv` for the health report.

**Smoke tests can consume evidence.** Initial readiness checks and both
self-tests can read clear-on-read FLAGS. Both self-tests call `recover()`.
Arduino also changes thresholds and INT settings during the test and attempts
to restore them. Its INT presets require SOT-5X3, so on PicoStar run the
individual smoke commands without Arduino `selftest` and record that omission.

## Conversion-Time Sweep

Both CLIs accept conversion-time indices. Set `mode power`, then run
`ctime 0` followed by `read`. Verify with `tryread` that the same valid
counter is not returned as fresh. Repeat for indices 1 through 11. Record
the index, measured latency, counter and CRC for each. The corresponding nominal
times in milliseconds are 0.6, 1, 1.8, 3.4, 6.5, 12.7, 25, 50, 100, 200,
400 and 800. The runner's `--group ctime` alternates settings and reads.

## Freshness And Counter Behavior

Start a continuous 100 ms run with `measure auto 8 cont 1`, then run
`watch 32 250`. Let it finish. Record counter movement modulo 16. The host
can skip conversions at this cadence. Check the last sample with `sample`
and `sampleage`. Compare two immediate `tryread` calls against the bus trace.
An unchanged, valid counter must not be delivered twice as fresh. A polled
INT level can prompt a counter check but cannot prove freshness.

To test power-down retention, return to `mode power` so each read triggers
one conversion. Issue `read 2`. Confirm in the trace that both reads checked
CONFIGURATION until its mode bits 5:4 were zero, left FLAGS alone and returned
different counters. That the sensor clears these bits after a one-shot is not
yet proven on a real part, and every one-shot of the driver depends on it. So
also read register 0x0A before and after a one-shot. Send `powerdown` and exclude
an intervening conversion or trigger in the trace.
Use `flags` once to capture the ready bit, then `tryread` immediately and
again after 100 ms. Record whether ready survived the configuration write.
Neither call should publish the old result. A new `read` should deliver a
changed counter. Preserve the trace because another FLAGS read clears the
evidence.

## FIFO / Burst

Run `measure auto 8 cont 1` and `burst 1`. Allow at least four completed
conversions before issuing `readburst`. Bare `burst` displays the configured
transfer mode. Record the counters and CRC state for `RESULT`, `FIFO0`,
`FIFO1` and `FIFO2` in the same frame and check the aggregate status. Expect
the counters to step back by one modulo 16 from newest to oldest.

To inspect individual slots, issue `slot 0` through `slot 3`. These can span
different conversions. Arduino waits for readiness before each slot command.
ESP-IDF reads directly, so `slot 0` may report `MEASUREMENT_NOT_READY`
immediately after a burst. Require a captured pulse or other independent
hardware evidence for FIFO-full timing.

## INT / Threshold Validation

Use SOT-5X3 with a pull-up and a logic analyzer or timestamped GPIO capture.
PicoStar has no INT pin. For `intpin`, enable the connected GPIO in
`examples/common/BoardConfig.h` for Arduino or the `INT_PIN` constant in
`examples/esp_idf/basic/main/main.cpp` for ESP-IDF before building.

1. Run `measure auto 8 cont 1`, `int latch 1` and `int faults 1`. Select
   active-low polarity with Arduino `int pol low` or ESP-IDF `int pol 0`.
2. Run `int th 1 1000`. Vary the illumination through both thresholds.
   Capture the INT line and `intpin` before issuing `flags`. Record the
   latched and cleared states. Repeat for other fault counts and polarity.
3. Issue `int ready` and capture several conversion pulses. Then issue
   `int fifo` and check for a pulse every four conversions. A single
   `intpin` sample cannot establish pulse timing.
4. On a fixture that supports external triggering, enter `powerdown` and
   configure the sensor pin as input with Arduino `int dir in` or ESP-IDF
   `int dir 0`. Run `read` to establish a counter baseline, then apply a
   controlled trigger. Capture the trigger and the changed result with
   `tryread` after the conversion.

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

Run fault tests only on a fixture designed for them. The runner's
`--include-fault` option issues `resetreapply` and requires
`--confirm-faults I_ACCEPT_BUS_RESET_RISK`. Confirm that every device on the
bus can tolerate a general-call reset before using either.

| Fault | Required evidence |
| --- | --- |
| Address NACK | Confirm the phase on the trace. Record `probe` and `read` status and detail. Adapters may report a generic `I2C_ERROR`. |
| Unplug/replug | Use repeated tracked reads and `drv` to record failures up to `OFFLINE`. Record latencies and manual recovery. |
| Power cycle/brownout | Record `config`, `intcfg` and `snapshot` before the fault, after it and after `recover`. An external reset alone does not set the dirty flag. |
| Reset/reapply | Record `resetreapply` status and read back `config` and `intcfg`. |
| Stuck bus | Record timeout and recovery behavior. |
| Offline label | Verify that reads in `OFFLINE` still reach the bus and that the first good one restores `READY`. A raw `probe` leaves the state alone. |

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
