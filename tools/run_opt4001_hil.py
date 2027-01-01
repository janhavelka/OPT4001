"""Tests an OPT4001 on a board over its console. Usage: python tools/run_opt4001_hil.py --help

The board runs examples/01_basic_bringup_cli or examples/esp_idf/basic. docs/validation/hardware-validation-procedure.md says
what to wire and how to start. --plan cover needs a person who covers the sensor.
"""
import re
import sys

from testkit import BASE, main, row

TIMES_US = [600, 1000, 1800, 3400, 6500, 12700, 25000, 50000, 100000, 200000, 400000, 800000]      # SBOS993A table 8-4
DARKER = 5              # a covered sensor has at most one part in 5 of the light

OF_CHIP = dict(range="auto", ctime="8", mode="power", quick="off", int_cfg="limits", int_latch="on", int_pol="low", int_faults="1", low="0", high="49151")
OF_INIT = {**OF_CHIP, "burst": "on", "int_dir": "out", "check_crc": "on"}
OTHER = dict(range="3", ctime="4", mode="power", quick="on", burst="off", int_dir="in", int_cfg="sample", int_latch="off", int_pol="high", int_faults="4", low="4386", high="8738")


# ---------------------------------------------------------------- steps
def ask(command, code="OK", effect="none", more=None, **fields):
    return dict(command=command, expect=dict(code=code, effect=effect, fields=fields), **more or {})


def put(command, **after):
    """A command that changes the chip, and the settings that must then differ."""
    return dict(command=command, expect=dict(effect="changed"), after=after)


def refused(code, *commands):
    return [ask(command, code) for command in commands]


END = dict(effect="changed", fields=dict(verified="yes"))       # of a job that writes settings


def by_hand(command, *polls, end=None, beside=()):
    """A job that only "own poll" moves on. polls: (transfers, done, effect). beside: steps after the first poll."""
    steps = [ask(f"own poll {n}", effect=effect, transfers=str(n), done="yes" if done else "no") for n, done, effect in polls]
    return [dict(command=command, job="steps"), *steps[:1], *beside, *steps[1:], end or dict(command=None, expect=END)]


def let_go(line, **after):
    """The off command. With int pol high the chip holds the line low."""
    return dict(command="int dir in", expect=dict(effect="changed", fields=dict(int_line=line)), after=after)


INIT = put("init", **OF_INIT)
# The same without an alert that older limits have left in the chip. INT would show it as soon as it is an output again.
QUIET = [let_go("released", int_dir="in"), put("int default confirm", low="0", high="49151"), put("mode power", mode="power"), ask("flags clear", effect="changed"), INIT]
SET_OTHER = [put("measure 3 4 power on", range="3", ctime="4", mode="power", quick="on"), put("i2c-burst off", burst="off"), put("int dir in", int_dir="in"),
             put("int cfg sample confirm", int_cfg="sample"), put("int latch off confirm", int_latch="off"), put("int pol high confirm", int_pol="high"),
             put("int faults 4 confirm", int_faults="4"), put("int th 0x1122 0x2222 confirm", low="4386", high="8738")]
ADDRESS = dict(state=["addr"], own=["addr", "used"])      # so init belongs to what puts everything back
OWN = ["bound", "initialized", "driver_job", "last_status", "has_sample", "new_samples"]
DRIVER = dict(state=["status"], own=["dirty"], free=["state", "dirty_error", "conversion"])
READY = ask("status", state="READY", dirty="no", driver_job="no", job="none")


def numbers(answer, name):
    """The values of all rows: counter, counter.1, counter.2"""
    return [int(value) for key, value in answer.items() if key.split(".")[0] == name]


def follow(answer, saved):
    """Each sample is the next measurement of the chip, so none is an old one."""
    counters = numbers(answer, "counter")
    good = len(counters) > 1 and all((b - a) % 16 == 1 for a, b in zip(counters, counters[1:]))
    return None if good else f"the counters {counters} do not follow each other"


def four(answer, saved):
    """The new sample and the three before it."""
    counters = numbers(answer, "counter")
    good = len(counters) == 4 and all((a - b) % 16 == 1 for a, b in zip(counters, counters[1:]))
    return None if good else f"the counters {counters} are not those of four measurements, the newest first"


def counter_in(dump):
    """dump reads result, settings and flags in one transfer, so what it shows belongs together, however slow the PC is."""
    return int(dump["value.1"], 16) >> 4 & 15


def still_single(answer, saved):
    """The mode field of a single measurement goes back to 0 when the measurement is there."""
    is_new = counter_in(answer) != int(saved["old"]["counter"])
    wanted = "0x32c8" if is_new else "0x32e8"
    return None if answer["value.10"] == wanted else f"register 10 is {answer['value.10']} with{'' if is_new else 'out'} a new measurement, {wanted} wanted"


def fourth(answer, saved):
    """The flag is set from the fourth measurement outside of the limits on."""
    count = (counter_in(answer) - int(saved["inside"]["counter"])) % 16
    is_high = int(answer["value.12"], 16) & 2 != 0
    return None if is_high == (count >= 4) else f"above_high={'yes' if is_high else 'no'} after {count} measurements outside of the limits"


def as_row(n):
    """The stored sample n stands in row n of the burst before."""
    def judge(answer, saved):
        other = [key for key in ("ulx", "codes", "exponent", "counter", "crc") if answer[key] != saved["burst"][f"{key}.{n}"]]
        return f"slot {n} and row {n} of the burst have another {' and '.join(other)}" if other else None
    return judge


# ---------------------------------------------------------------- the plan
class Bench:
    def __init__(self, bench):
        self.address, self.others = bench["probe"]["addr"], [x["addr"] for x in bench["other_devices"]]
        self.everybody = sorted([self.address, *self.others])
        self.pico = "picostar" in bench["part"].lower()
        self.step_ulx = 312.5 if self.pico else 437.5           # light of one code
        self.light = bench.get("ranges", {}).get("ulx")
        wire = re.search(r"\bINT (\d+)\b", bench["wiring"])     # "SDA 8, SCL 9, INT 4": GPIO 4, and the firmware is built for it
        self.int_gpio = None if self.pico or not wire else wire[1]

    def word(self, lux):
        """The limit word below this light."""
        code, exponent = int(lux * 1000000 / self.step_ulx) >> 8, 0
        while code > 0xFFF:
            code, exponent = code >> 1, exponent + 1
        return str(exponent << 12 | code)

    def wanted(self, ctime, exponent=None):
        """The light of the bench file as this range shows it. A short measurement has 9 bits, the longest 20, what is missing is 0.
        Without exponent: the range that this light needs, or the next one, which the chip may take near the end of a range."""
        if exponent is None:
            exponent = min(8, (int(self.light[1] / self.step_ulx) >> 20).bit_length() + 1)
        full, step = (0xFFFFF << exponent) * self.step_ulx, (1 << 11 - ctime + exponent) * self.step_ulx
        return [min(self.light[0], full) - step - 1, min(self.light[1], full) + step + 1]

    def between(self, ctime):
        """The lowest and the highest light of a job."""
        def judge(answer, saved):
            light = numbers(answer, "min_ulx") + numbers(answer, "max_ulx")
            low, high = self.wanted(ctime) if self.light else (0, 2**40)
            return None if light and all(low <= x <= high for x in light) else f"{light} ulx, {low} to {high} wanted"
        return judge

    def light_only(self, answer, saved):
        light = int(answer["ulx"]) if "ulx" in answer else 1000 * int(answer["mlx"])
        low, high = self.wanted(8) if self.light else (0, 2**40)
        return None if low - 1000 <= light <= high + 1000 else f"{light / 1e6} lx, {low / 1e6} to {high / 1e6} wanted"

    def sample(self, ctime=8):
        """Light and code belong together, the check sum is good, the bits that a short measurement does not have are 0 (8.4.6), and
        the light is in the range of the bench file."""
        def judge(answer, saved):
            code, exponent, light = int(answer["codes"]), int(answer["exponent"]), int(answer["ulx"])
            missing = (1 << 11 - ctime) - 1
            is_full = code >> exponent >= 0xFFFFF - missing
            if abs(code * self.step_ulx - light) > 1:
                return f"code {code} is not {light / 1e6} lx"
            if answer["crc"] != "ok" or answer["saturated"] != ("yes" if is_full else "no"):
                return f"crc={answer['crc']} saturated={answer['saturated']} with the code {code}"
            if not is_full and code >> exponent & missing:
                return f"the code {code} has more than {9 + ctime} bits"
            low, high = self.wanted(ctime, exponent) if self.light else (0, 2**40)
            return None if low <= light <= high else f"{light / 1e6} lx, {low / 1e6} to {high / 1e6} wanted"
        return judge


def wakes(us):
    """A single measurement takes the time of the setting, and so much more after a deep sleep (8.4.1)."""
    return lambda answer, saved: None if int(answer["single_us"]) - int(answer["conversion_us"]) == us else f"{us} us wanted"


def read_ms(ctime):
    """Limit of one measurement: more than three times the time of the setting, and the transfers."""
    return 4000 + 3 * TIMES_US[ctime] // 1000


def job_ms(ctime, count):
    """The same for a job. The console allows two measurements with the longest range search, 0.6 s and 1 s once for each."""
    return 2000 + count * (2 * TIMES_US[ctime] // 1000 + 700)


def table(cases, not_tested):
    return dict(
        library="OPT4001", chip="OPT4001", start_writes="config,thresholds,int",
        commands=BASE + [
            row("read", "-", "clears"),
            row("read", "forced", "clears"),
            row("read", "<count:1..10000>", "clears"),
            row("start", "-", "read"),
            row("start", "forced", "read"),
            row("ready", "-", "clears"),
            row("sample", "-", "clears"),
            row("value", "<lux|milli|micro>", "clears"),
            row("try", "<sample|lux>", "clears"),
            row("latest", "-", "read"),
            row("slot", "<slot:0..3>", "clears"),
            row("burst", "-", "clears"),
            row("last"),
            row("last burst"),
            row("flags", "-", "clears"),
            row("flags ready", "-", "clears"),
            row("flags clear", "-", "clears"),
            row("init", "-", "setting"),
            row("config", "-", "read"),
            row("settings"),
            row("timing"),
            row("range", "<0..8>", "setting"),
            row("range", "auto", "setting"),
            row("ctime", "<0..11>", "setting"),
            row("mode", "<power|cont>", "setting"),
            row("quick", "<on|off>", "setting"),
            row("measure", "<range:0..12> <ctime:0..11> <power|cont> <on|off>", "setting"),
            row("i2c-burst", "<on|off>", "setting"),
            row("crc"),
            row("crc", "<on|off>", "setting"),
            row("powerdown", "-", "setting"),
            row("recover", "-", "setting"),
            row("invalidate", "-", "setting"),
            row("end", "-", "setting"),
            row("health"),
            row("int"),
            row("int dir", "in", "setting"),
            row("int dir", "out", "load"),
            row("int cfg", "<limits|sample|fifo>", "load"),
            row("int pol", "<low|high>", "load"),
            row("int latch", "<on|off>", "load"),
            row("int faults", "<1|2|4|8>", "load"),
            row("int th", "-", "read"),
            row("int th", "<low:0..65535> <high:0..65535>", "load"),
            row("int lux", "<low:0.000..15000000.000> <high:0.000..15000000.000>", "load"),
            row("int default", "-", "load"),
            row("int on", "limits <low:0.000..15000000.000> <high:0.000..15000000.000>", "load"),
            row("int on", "sample", "load"),
            row("int on", "fifo", "load"),
            row("limit", "<word:0..65535>"),
            row("limit", "lux <0.000..15000000.000>"),
            row("reg", "<reg:0..11>", "read"),
            row("dump", "-", "clears"),
            row("wreg", "<reg:8..11> <value:0..65535>", "load"),
            row("config write", "<value:0..65535>", "load"),
            row("intcfg write", "<value:0..65535>", "load"),
            row("scan", "-", "read"),
            row("probe", "<addr:0x08..0x77>", "read"),
            row("id", "-", "read"),
            row("addr"),
            row("addr", "<addr:0x44..0x46>"),
            row("package", "<sot|pico>"),
            row("package use", "<sot|pico>", "setting"),
            row("alert", "-", "bus"),
            row("busreset", "-", "bus"),
            row("busreset apply", "-", "bus"),
            row("busrecover", "-", "bus"),
            row("own"),
            row("own bind", "-", "setting"),
            row("own attach", "-", "setting"),
            row("own read", "-", "clears"),
            row("own burst", "-", "clears"),
            row("own measure", "<range:0..12> <ctime:0..11> <power|cont> <on|off>", "setting"),
            row("own reset", "-", "bus"),
            row("own poll", "<transfers:0..255>", "setting"),
            row("own unbind", "-", "setting"),
            row("stress", "<count:1..100000>", "clears"),
            row("selftest", "-", "setting"),
        ],
        config=dict(
            read=["config"],
            free=["low_ulx", "high_ulx"],           # say the same as low and high
            set=dict(
                addr="addr {addr}", used="init", dirty="recover", clock="init",        # only in cases with the state addr, own or status
                range="range {range}", ctime="ctime {ctime}", mode="mode {mode}", quick="quick {quick}", burst="i2c-burst {burst}",
                int_cfg="int cfg {int_cfg} confirm", int_latch="int latch {int_latch} confirm", int_pol="int pol {int_pol} confirm", int_faults="int faults {int_faults} confirm",
                check_crc="crc {check_crc}", low="int th {low} {high} confirm", high="int th {low} {high} confirm",
                active="flags",         # only in cases with the state int. No old limit can set the alert again, and INT does not drive yet
                int_dir={"in": "int dir in", "out": "int dir out confirm"})),          # last, it lets INT switch
        cases=cases, not_tested=not_tested)


def normal(bench):
    b, package = Bench(bench), "picostar" in bench["part"].lower() and "pico" or "sot"
    empty = next((a for a in ("0x46", "0x44", "0x45") if a not in b.everybody), None) if not b.pico else None
    wait = dict(until=dict(ready="yes"), tries=40, wait_ms=50)              # behind a read, because without an older sample the driver reads the flags
    alert = {} if b.int_gpio is None else dict(state=["int"], own=["active"])
    read = ask("read", effect="changed", more=dict(judge=b.sample()))
    measure = [ask("start"), dict(command="ready", **wait)]
    measured = [("light", "no range ulx in the bench file, so only that value, code and check sum belong together")] if not b.light else []

    def outside(count):
        """One measurement inside of the limits, so the chip counts from 0, then so many outside."""
        return [put("int default confirm", high="49151"), ask("read", effect="changed", more=dict(save="inside")), put("int th 0 0 confirm", high="0"), ask("mode cont", effect="changed"),
                *[dict(command="ready", **wait), dict(command="sample")] * count, ask("dump", effect="changed", more=dict(judge=fourth)), ask("mode power", effect="changed")]

    def stress(count, ctime, **more):
        return dict(command=f"stress {count}", job=True, limit_ms=job_ms(ctime, count), expect=dict(effect="changed", fields=dict(ok=str(count), failed="0")), judge=b.between(ctime), **more)

    not_tested = [("color", "only changes the text for people"),
                  ("covered sensor", "needs a person: --plan cover"),
                  ("speed of the measurements", "needs a time base that is better than the console"),
                  ("mode field after a measurement", "case one_shot reads it, but not that the value and the field change at the same moment"),
                  ("INT as input that starts a measurement", "needs a driver at INT"),
                  ("fault counts 2 and 8, and INT with int latch off", "only written and read back"),
                  ("short loss of the supply", "only seen while the settings are not those after power on")] + measured
    full = 0xFFFFF * b.step_ulx         # of range 0
    not_tested.append(("light outside of a range", f"range 0 ends at {full / 1e6:.0f} lx, more light shows only the end, its flags and no value") if b.light and b.light[1] >= full
                      else ("overload and saturation", f"need more than {full / 1e6:.0f} lx, the end of range 0"))
    if b.int_gpio is None:
        not_tested.append(("level of INT", "PicoStar has no INT pin" if b.pico else "the wiring in the bench file names no INT with its GPIO, for example INT 4"))
    if not empty:
        not_tested.append(("start without a chip", "no address of the SOT-5X3 is free"))

    int_cases = [] if b.int_gpio is None else [
        dict(id="int_level", kind="check", **alert, steps=[
            *QUIET, ask("flags", effect="changed"), ask("int", active="no"), ask("settings", int_level="high"),
            put("int on limits 0 0.01 confirm", low="0", high="0"), ask("read", effect="changed"), ask("int", active="no"),        # read takes the flags, that lets INT go
            *measure, ask("int", active="yes"), ask("settings", int_level="low"), ask("reg 11", value="0x8011"),
            ask("flags", effect="changed", above_high="yes"), ask("int", active="no"), *measure, ask("int", active="yes"),
            let_go("released", int_dir="in"), ask("settings", int_level="high"),
            *measure, ask("settings", int_level="high"), ask("flags", effect="changed", above_high="yes"),                         # an alert, but no output
            put("int dir out confirm", int_dir="out"), put("int pol high confirm", int_pol="high"), ask("settings", int_level="low"), ask("int", active="no"),
            *measure, ask("int", active="yes"), ask("settings", int_level="high"),
            let_go("held_low", high="49151"), ask("settings", int_level="low"), *measure, ask("settings", int_level="low")])]
    cases = [
        # ------------------------------------------------ only looks
        dict(id="start", kind="check", steps=[
            READY, ask("addr", addr=b.address, used=b.address, package=package), ask(f"package {package}", package=package), ask(f"addr {b.address}", addr=b.address, used=b.address),
            dict(command="config", expect=dict(fields=dict(int_pol="low")), save="start"), dict(command="settings", same="start", free=["package", "int_level"]),
            *([] if b.int_gpio is None else [ask("int", active="no")]),
            ask("own", bound="yes", initialized="yes", driver_job="no"), ask("health", online="yes", failures="0"),
            dict(command="help powerdown", expect=dict(fields={"class": "setting"})), ask("cancel", stopped="none")]),
        dict(id="bus", kind="check", steps=[
            dict(command="scan", job=True, limit_ms=60000, expect=dict(fields=dict(
                found=str(len(b.everybody)), **{f"addr.{i}" if b.others else "addr": a for i, a in enumerate(b.everybody)}))),
            ask("probe", addr=b.address), ask(f"probe {b.address}", addr=b.address), ask("id", id="0x0121", match="yes"),
            *([ask(f"probe {empty}", "I2C_NACK_ADDR")] if empty else [])]),
        dict(id="read", kind="check", steps=[
            INIT, {**read, "measured": ["ulx"]}, ask("read forced", effect="changed", more=dict(judge=b.sample())),
            dict(command="read 4", job=True, limit_ms=job_ms(8, 4), expect=dict(effect="changed", fields=dict(ok="4", failed="0")), judge=follow)]),
        dict(id="mode_field", kind="check", steps=[              # every single measurement of the driver depends on this field (8.4.1, figure 8-3)
            INIT, put("ctime 11", ctime="11"), ask("reg 10", value="0x32c8"), ask("read", effect="changed", more=dict(save="old")), ask("start"), ask("dump", effect="changed", more=dict(judge=still_single)),
            dict(command="ready", **wait), ask("reg 10", value="0x32c8"), dict(command="sample", judge=b.sample(11)), put("ctime 8", ctime="8")]),
        dict(id="one_shot", kind="check", steps=[
            INIT, read, READY, dict(command="reg 10", save="idle"), ask("sample", "MEASUREMENT_NOT_READY"), *measure, ask("status", conversion="ready"),
            dict(command="reg 10", same="idle"),                          # the chip has cleared the mode field
            dict(command="sample", judge=b.sample(), save="one"), dict(command="last", same="one", free=["full_mlx", "step_ulx", "at_ms", "age_ms"]), dict(command="latest", same="one"),
            ask("sample", "MEASUREMENT_NOT_READY"), ask("ready", ready="no"),
            ask("start forced"), ask("start", "DRIVER_BUSY"), dict(command="ready", **wait), dict(command="sample", judge=b.sample()),
            *[step for unit in ("lux", "milli", "micro") for step in (*measure, ask(f"value {unit}", more=dict(judge=b.light_only)))],
            *measure, dict(command="try sample", expect=dict(fields=dict(new="yes")), judge=b.sample()), ask("try lux", new="no")]),
        dict(id="history", kind="check", steps=[
            INIT, *[step for burst in ("on", "off") for step in (
                put(f"i2c-burst {burst}", burst=burst), *[step for _ in range(3) for step in (*measure, dict(command="sample"))], *measure,
                dict(command="burst", judge=four, save="burst"), dict(command="last burst", same="burst"), *[dict(command=f"slot {n}", judge=as_row(n)) for n in (1, 2, 3)])]]),
        dict(id="calculate", kind="check", steps=[
            INIT, ask("limit 0xBFFF", codes=str(0xFFF << 19), ulx=str(int((0xFFF << 19) * b.step_ulx))), ask("limit 0x1234", codes=str(0x234 << 9)),
            ask("limit lux 100", word=[1, 65535], mlx=[99900, 100100]), ask("timing", conversion_us="100000", single_us="100500", forced_us="101000", bits="17")]),
        # ------------------------------------------------ each setting
        dict(id="range", kind="write", field="range", test_values=["8", "0"], during=[
            step for n in range(9) for step in (put(f"range {n}", range=str(n)), ask("read", effect="changed", exponent=str(n), more=dict(judge=b.sample())))]
             + [put("range auto", range="auto"), read]),
        dict(id="ctime", kind="write", field="ctime", test_values=["0", "11"], during=[
            step for n, us in enumerate(TIMES_US) for step in (
                put(f"ctime {n}", ctime=str(n)), ask("timing", conversion_us=str(us), bits=str(9 + n)),
                ask("read", effect="changed", more=dict(judge=b.sample(n), limit_ms=read_ms(n))))]),
        dict(id="mode", kind="write", field="mode", test_values=["cont", "power"], during=[
            put("mode power", mode="power"), read, put("mode cont", mode="cont"), dict(command="ready", **wait), dict(command="sample", judge=b.sample(), save="first"),
            dict(command="ready", **wait), dict(command="sample", judge=lambda answer, saved: None if answer["counter"] != saved["first"]["counter"] else "the same sample twice"),
            put("powerdown", mode="power")]),
        dict(id="quick", kind="write", field="quick", test_values=["on", "off"], during=[
            put("quick on", quick="on"), ask("timing", more=dict(judge=wakes(0))), read, put("quick off", quick="off"), ask("timing", more=dict(judge=wakes(500))), read]),
        dict(id="i2c_burst", kind="write", field="burst", test_values=["off", "on"], during=[
            put("i2c-burst off", burst="off"), read, put("i2c-burst on", burst="on"), read]),
        dict(id="measure", kind="check", steps=[
            read, put("measure 5 6 cont on", range="5", ctime="6", mode="cont", quick="on"), dict(command="ready", **wait), ask("sample", exponent="5", more=dict(judge=b.sample(6))),
            put("measure 12 8 power off", range="auto", ctime="8", mode="power", quick="off"), read]),
        dict(id="int_cfg", kind="write", field="int_cfg", test_values=["sample", "fifo"]),
        dict(id="int_pol", kind="write", field="int_pol", test_values=["high", "low"]),
        dict(id="int_latch", kind="write", field="int_latch", test_values=["off", "on"]),
        dict(id="int_faults", kind="write", field="int_faults", test_values=["8", "2"]),
        dict(id="int_dir", kind="write", field="int_dir", test_values=["in", "out"]),
        dict(id="limits", kind="check", steps=[
            put("int th 0x1122 0x2222 confirm", low="4386", high="8738"), ask("reg 8", value="0x1122"), ask("reg 9", value="0x2222"),
            put("int lux 10 1000 confirm", low=b.word(10), high=b.word(1000)), ask("int th", low_mlx=[9900, 10100], high_mlx=[999000, 1001000]),
            put("int default confirm", low="0", high="49151")]),
        dict(id="int_on", kind="check", steps=[
            *([put("int dir in", int_dir="in"), put("int on sample confirm", int_dir="out", int_cfg="sample"), put("int dir in", int_dir="in"), put("int on fifo confirm", int_dir="out", int_cfg="fifo")] if not b.pico
              else refused("INVALID_CONFIG", "int on sample confirm", "int on fifo confirm"))]),
        # ------------------------------------------------ flags and SMBus alert, needs no wire at INT
        dict(id="flags", kind="check", **alert, steps=[
            *QUIET, ask("flags", effect="changed"), *measure, dict(command="sample"),
            ask("flags ready", effect="changed"), ask("flags", effect="changed", ready="no", above_high="no", below_low="no"),
            put("int th 0 0 confirm", low="0", high="0"), *measure, dict(command="sample"), ask("flags", effect="changed", above_high="yes", below_low="no"),
            ask("flags", effect="changed", ready="no", above_high="no", below_low="no"),
            put("int th 0xBFFF 0xBFFF confirm", low="49151", high="49151"), *measure, dict(command="sample"), ask("flags", effect="changed", above_high="no", below_low="yes")]),
        dict(id="fault_count", kind="check", **alert, steps=[       # 800 ms each, so the commands fit between them. INT is off, it could switch at any time
            *QUIET, let_go("released", int_dir="in"), put("ctime 11", ctime="11"), put("int faults 4 confirm", int_faults="4"), *outside(3), *outside(4)]),
        dict(id="alert", kind="check", **alert, steps=[
            *QUIET, ask("flags clear", effect="changed"), ask("flags", effect="changed"), ask("alert confirm", "I2C_ERROR"),
            put("int th 0 0 confirm", low="0", high="0"), *measure, ask("alert confirm", effect="changed", addr=b.address, side="high"), ask("alert confirm", "I2C_ERROR"),
            ask("flags", effect="changed", above_high="yes"),               # the flag stays
            put("int th 0xBFFF 0xBFFF confirm", low="49151", high="49151"), *measure, ask("alert confirm", effect="changed", addr=b.address, side="low"),
            ask("flags", effect="changed", below_low="yes")]),
        *int_cases,
        # ------------------------------------------------ registers, start and stop
        dict(id="registers", kind="check", **DRIVER, steps=[
            *SET_OTHER, READY,
            put("wreg 8 0x1234 confirm", low="4660", dirty="yes"), put("recover", **OTHER, dirty="no"),
            put("wreg 9 0x4321 confirm", high="17185", dirty="yes"), put("recover", **OTHER, dirty="no"),
            put("wreg 10 0x3208 confirm", **{k: v for k, v in OF_CHIP.items() if k not in ("int_cfg", "low", "high")}, dirty="yes"), put("recover", **OTHER, dirty="no"),
            put("wreg 11 0x8011 confirm", int_dir="out", int_cfg="limits", burst="on", dirty="yes"), put("recover", **OTHER, dirty="no"),
            put("config write 0x0E0B confirm", range="3", ctime="8", quick="off", int_latch="on", int_pol="low", int_faults="8", dirty="no"),
            put("intcfg write 0x800D confirm", int_dir="in", int_cfg="fifo", burst="on", dirty="no"), READY]),
        dict(id="init", kind="check", **ADDRESS, steps=[*SET_OTHER, INIT, READY,
                                             put("mode cont", mode="cont"), ask("end", effect="changed"), ask("read", "NOT_INITIALIZED"), put("init", mode="power"), READY]),
        dict(id="crc", kind="check", steps=[
            ask("crc off", more=dict(after=dict(check_crc="off"))), ask("crc", check_crc="off"), read, ask("crc on", more=dict(after=dict(check_crc="on"))), ask(f"package use {package}"), read]),
        dict(id="invalidate", kind="check", **DRIVER, steps=[
            *SET_OTHER, ask("invalidate", more=dict(after=dict(dirty="yes"))), ask("sample", "CONFIG_UNKNOWN"), put("recover", **OTHER, dirty="no"), READY]),
        dict(id="busreset_apply", kind="check", **DRIVER, steps=[*SET_OTHER, put("busreset apply confirm", **OTHER, dirty="no"), READY]),
        dict(id="busreset", kind="check", **ADDRESS, steps=[
            *SET_OTHER, ask("busreset confirm", effect="changed"), ask("read", "NOT_INITIALIZED"), ask("dump", "NOT_INITIALIZED"), INIT, READY]),
        dict(id="busrecover", kind="check", steps=[put("busrecover confirm"), read]),
        dict(id="selftest", kind="test", command="selftest", limit_ms=30000),
        *([dict(id="absent", kind="check", **ADDRESS, steps=[
            ask(f"probe {empty}", "I2C_NACK_ADDR"), ask(f"addr {empty}", addr=empty, used=b.address), ask("init", "I2C_ERROR"), ask("status", state="UNINIT"), ask("read", "NOT_INITIALIZED"),
            ask("int dir in", effect="changed", addr=b.address, int_line="released"),         # goes to the last chip with the right identity
            ask(f"addr {b.address}"), INIT, READY])] if empty else []),
        # ------------------------------------------------ jobs that "own poll" moves on
        dict(id="owner", kind="check", state=["addr", "own"], own=["used", "clock"], free=OWN, steps=[
            *SET_OTHER, ask("own unbind"), ask("own", bound="no"), ask("read", "NOT_INITIALIZED"), ask("own bind"), ask("own", bound="yes", initialized="no", clock="no"),
            *by_hand("own attach", (1, False, "none"), (1, False, "changed"), (3, True, "changed"), end=dict(command=None, expect=END, after={**OF_INIT, "clock": "no"})),
            *by_hand("own measure 4 7 cont on", (1, False, "changed"), (3, True, "changed"),
                     beside=[*refused("BUSY", "read", "range 5", "own attach"), ask("status", job="own measure", driver_job="yes")]),
            dict(wait_ms=200, after=dict(range="4", ctime="7", mode="cont", quick="on")),
            *by_hand("own read", (1, False, "changed"), (1, True, "none"), end=dict(command=None, expect=dict(effect="changed"), judge=b.sample(7))), dict(wait_ms=200),
            *by_hand("own burst", (1, False, "none"), (1, True, "none"), end=dict(command=None)),
            ask("own poll 1", "NO_JOB"), put("init", **OF_INIT, clock="yes"), READY]),
        dict(id="own_reset", kind="check", **DRIVER, steps=[
            *SET_OTHER, *by_hand("own reset confirm", (1, False, "changed"), (4, True, "changed"), end=dict(command=None, expect=END, after=dict(**OTHER, dirty="no")))]),
        dict(id="cancel", kind="check", **DRIVER, steps=[       # the job takes at least 100 s, also on a fast PC
            put("ctime 8", ctime="8"), dict(command="stress 1000", job=True, limit_ms=job_ms(8, 1000), cancel_ms=1000, expect=dict(code="CANCELLED", effect="changed", fields=dict(failed="0")), judge=b.between(8)),
            ask("result", name="stress"), ask("status", job="none"), READY, put("mode power", mode="power"),        # the chip still measures, register 10 would show it
            dict(command="own measure 3 3 power on", job="steps"), ask("cancel", stopped="own measure"), dict(command=None, expect=dict(code="CANCELLED")), READY,
            dict(command="own measure 3 3 power on", job="steps"), ask("own poll 1", effect="changed"), ask("cancel", stopped="own measure"),
            dict(command=None, expect=dict(code="CANCELLED", effect="changed"))]),
        # ------------------------------------------------ commands that must do nothing
        dict(id="refused", kind="check", steps=[
            *refused("BAD_ARGUMENT", "read 0", "read 10001", "read x", "slot 4", "reg 12", "reg 17", "probe 0x07", "stress 0", "addr 0x43", "value lx", "limit 65536", "limit lux -1"),
            *refused("UNKNOWN_COMMAND", "reset", "reset confirm", "RANGE 1", "range1")]),
        dict(id="refused_setting", kind="check", steps=[
            *refused("BAD_ARGUMENT", "range 9", "range -1", "range x", "ctime 12", "ctime", "mode single", "quick 2", "i2c-burst x", "measure 1 2 cont", "measure 13 0 cont on", "own poll 256"),
            *refused("INVALID_PARAM", "measure 9 8 power off"), dict(wait_ms=0, after={})]),
        dict(id="refused_load", kind="check", steps=[
            *refused("CONFIRM_MISSING", "int dir out", "int cfg sample", "int pol high", "int latch off", "int faults 2", "int th 1 2", "int lux 1 2", "int default", "int on sample", "int on fifo",
                     "int on limits 1 2", "wreg 8 0", "config write 0", "intcfg write 0"),
            *refused("BAD_ARGUMENT", "int cfg 2 confirm", "int th 5 confirm", "int th -1 5 confirm", "int faults 3 confirm", "wreg 7 0 confirm", "wreg 12 0 confirm", "config write 0x10000 confirm"),
            dict(wait_ms=0, after={})]),
        dict(id="refused_bus", kind="check", steps=[*refused("CONFIRM_MISSING", "alert", "busreset", "busreset apply", "busrecover", "own reset"),
                                                    *refused("BAD_ARGUMENT", "busreset aply confirm"), dict(wait_ms=0, after={})]),
        # ------------------------------------------------ for a long time
        dict(id="mixed", kind="soak", cycles=5, cycle_ms=30000, fresh="counter of the chip, it must go on by one for each sample", cycle=[
            INIT, put("int th 0x0001 0xBFFE confirm", low="1", high="49150"), put("int dir in", int_dir="in"), read,
            put("mode cont", mode="cont"), dict(command="ready", **wait), dict(command="sample", judge=b.sample()), put("mode power", mode="power"),
            dict(command="read 4", job=True, limit_ms=job_ms(8, 4), expect=dict(effect="changed", fields=dict(ok="4", failed="0")), judge=follow),
            put("ctime 11", ctime="11"), ask("read", effect="changed", more=dict(judge=b.sample(11), limit_ms=read_ms(11))), put("ctime 0", ctime="0"), stress(200, 0, after={}),
            put("range 8", range="8"), ask("read", effect="changed", more=dict(judge=b.sample(0))), put("recover"), READY, ask("id", match="yes"), ask("health", total_failed="0")]),
        dict(id="same", kind="check", steps=[ask("status", dirty="no"), ask("dump", effect="changed"), dict(command="config", save="chip"), dict(command="settings", same="chip", free=["package", "int_level"])]),
    ]
    return table(cases, not_tested)


def cover(bench):
    b = Bench(bench)

    def measured(name, **more):
        """Each case sets something, so without --allow-setting there is none left and nobody gets values without their question."""
        return dict(id=name, kind="check", steps=[
            put("measure 12 8 power off", range="auto", ctime="8", mode="power", quick="off"),
            dict(command="read 3", job=True, limit_ms=job_ms(8, 3), expect=dict(effect="changed", fields=dict(ok="3", failed="0")), **more)])

    def darker(answer, saved):
        dark, before = max(numbers(answer, "ulx")), min(numbers(saved["light"], "ulx"))
        return None if dark * DARKER < before else f"covered: {dark / 1e6} lx, before: {before / 1e6} lx"

    def same(answer, saved):
        now, before = numbers(answer, "ulx")[0], numbers(saved["light"], "ulx")[0]
        return None if before / 2 < now < before * 2 else f"without the cover: {now / 1e6} lx, before: {before / 1e6} lx"

    def person(name, question, answer, other):
        """recover writes what the chip has already, so nothing is left changed."""
        return dict(id=name, kind="person", command="recover", question=question, answers=[answer, other], answer=answer, off=dict(command="recover", answer=answer))

    return table([
        measured("light", save="light", judge=follow),
        person("covered", "Cover the sensor so that no light reaches it, and hold it so until the next question. Is it covered?", "covered", "open"),
        measured("dark", judge=darker),
        person("uncovered", "Take the cover away. Is the sensor open again?", "open", "covered"),
        measured("light_again", judge=same),
    ], [("everything else", "--plan normal")])


if __name__ == "__main__":
    sys.exit(main(dict(normal=normal, cover=cover), __file__))
