# Examples

| Folder | What it does |
| --- | --- |
| `01_basic_bringup_cli/` | Diagnostic console on Arduino |
| `esp_idf/basic/` | The same console on ESP-IDF |
| `common/` | Sources of the console and the I2C callbacks for both frameworks |
| `common/testkit/` | Shared console and I2C bus, a copy that is never edited here |

SDA is GPIO 8 and SCL is GPIO 9. `common/BoardConfig.h` changes that. Both I2C
lines need pull-ups.

Three build defines describe the chip and its wiring:

| Define | Default | Meaning |
| --- | --- | --- |
| `OPT4001_I2C_ADDRESS` | `0x45` | Address by the ADDR pin of the SOT-5X3: `0x44` GND, `0x45` VDD, `0x46` SDA |
| `OPT4001_PICOSTAR` | `0` | `1` for the PicoStar. Its address is always `0x45` |
| `OPT4001_INT_PIN` | `-1` | GPIO that is connected to INT of the SOT-5X3, `-1` for none |

With PlatformIO they stand in `build_flags`, for example `-DOPT4001_INT_PIN=4`, for
ESP-IDF in the environment variable `EXTRA_CPPFLAGS`. A wrong address, or an INT pin
that is no GPIO of the ESP32, ends the build. The package decides what one
step of the result means, and the chip cannot tell it. With the wrong package every
light is wrong by a factor of 1.4.

## Start the console

```bash
python -m platformio run -e esp32s3dev -t upload -t monitor
idf.py -C examples/esp_idf/basic set-target esp32s3 build flash monitor
```

Both work with ESP32-S3 (USB Serial/JTAG) and ESP32-S2 (USB CDC). Use
`esp32s2dev` or `esp32s2` for the S2.

The start frees the bus and writes the default settings: automatic range, 100 ms,
sleep between measurements, limits that no light reaches. INT is an output then, as
after power on. The start does not wait for a terminal, so press Enter if you see no
prompt.

## A first session

```text
> version
> probe
> config
> read
> ctime 11
> read 10
> ctime 8
> stress 100
> selftest
```

`help` lists all commands, `help light` one group and `help read` one command.
Commands are lower case, numbers are decimal or `0x`. `cancel` stops a command
that runs. The list is also in the [README](../README.md#console-commands).

- `read` starts a measurement, waits for it and then reads the flags, which clears
  them. So its `overload` belongs to all measurements since the last time that the
  flags were read. `saturated` means that the value is the end of its range.
- `read 10` and `stress 100` go on after a lost transfer or a wrong check sum. Any
  other error ends them, and they never write other settings.
- `start`, `ready` and `sample` do the same step by step. In `mode cont` only `ready`
  and `sample` are needed.
- Until the driver has seen a sample, `ready`, `sample` and all others that want a new
  one look for it in the flags. That clears them too, and the end says
  `effect=changed`.
- After `init`, `recover` or a restart of the ESP32 the last measurement counts as new
  once more, for example for `sample` and `try`. `flags clear` before it prevents that.
- `cancel` and `int dir in` stop a command at once, also in a measurement of 800 ms.
- `latest` and `slot 1` also show a measurement that was read before. Compare the
  `counter`.
- `config` reads all settings from the chip. `settings` shows what the driver
  remembers. After `wreg` or a restart of the chip they differ until `recover`.
- `recover` writes the last wanted settings, so INT can be an output again.
- `BUSY` means that another command runs. `DRIVER_BUSY` is the `BUSY` of the driver,
  for example `start` while a measurement still runs.
- `addr 0x44` and `package pico` only select. `init` then starts the driver there.
  `package use` changes the package of the running driver.
- `probe` asks for the identity. If the driver is not started, it asks at the last
  address where the identity was right. `probe 0x45` only sees that a device answers.
- `selftest` tries all kinds of calls, writes the old settings back, reads them again
  and says `restored=yes`. `cleanup` names an error on this way back, also if the next
  try was good. INT is not active meanwhile, and after it the flags are clear. After
  `wreg` it asks for `recover` first. A chip with another identity gets no write.

## Commands that ask first

INT can switch something on your board. So the `int` commands that turn it on or
change when it switches, and the raw writes, need `confirm`:

```text
> int lux 0 1 confirm
> start
> int
> flags
> int dir in
```

Here each light above 1 lx makes INT active until `flags` reads the flags. `read` reads
them too, so it also lets INT go. `int` and the `int_level` of `settings` need
`OPT4001_INT_PIN`.

`int dir in` never asks, ends a running command and works in every state. INT lets the
line go, which is the first transfer, and the end says `int_line=released`. Then the
flags are cleared, so no old alert comes back when INT is an output again. In `mode cont`
the next light outside of the limits is a new alert, so type `int default confirm` or
`powerdown` too. While INT is an input, a low pulse at the pin starts a measurement.

INT is an open drain output with a pull-up. With `int pol high` a line that the chip
lets go is active. So `int dir in` holds it low there and says `int_line=held_low`: INT
stays an output with the function `limits`, the latch is on, and no light reaches the
limits. `init` and a restart of the ESP32 set `int pol low` again, and then the line is
high at rest. Do not use `int pol high` for a load that may not switch on then.

If the driver is not started, `int dir in` shows the last address where the identity was
right and asks for the identity again. Another chip gets no write. After that
`own attach` needs a new `own bind`.

`busreset`, `busrecover` and `alert` ask too, because other devices on the bus take
part. `busreset` ends the driver, `busreset apply` writes the settings again.

## The owner style by hand

The `own` commands start a job of the driver that moves on only with `own poll`, so
every step can be watched, and stopped with `cancel`:

```text
> own measure 12 6 cont off
> own poll 1
> own
> own poll 3
> own read
> own poll 3
> mode power
```

After `own bind` the driver has no clock (`own` shows it), so `selftest` wants `init`
first.
