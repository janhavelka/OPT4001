"""Tests the plans of run_opt4001_hil.py on this PC. Usage: python tools/test_opt4001_hil.py [part of a name ...]"""
import io
import runpy
import subprocess
import sys
from pathlib import Path

from testkit.plan_test import SETTINGS, Run, main

ROOT = Path(__file__).resolve().parents[1]
DRIVER, CONSOLE, CHIP, PROGRAM = "src/OPT4001.cpp", "examples/common/Opt4001Console.cpp", "test/FakeOpt4001.h", "test/hil/program.cpp"
PICO = dict(part="OPT4001YMNR PicoStar", wiring="SDA 8, SCL 9, pull-ups 4k7")
FULL = dict(probe=dict(addr="0x44"), other_devices=[dict(addr=addr, name="OPT4001", general_call_ok=True) for addr in ("0x45", "0x46")])
BRIGHT = dict(ranges=dict(ulx=[550000000, 650000000]))
COVER = ("--full", "--plan", "cover")


def good(name, *words, **more):
    return Run(name, arguments=(SETTINGS, *words), **more)


def fault(found_by, name, file, old, new, words=(), **more):
    return Run(name, file, old, new, found_by, arguments=(SETTINGS, *words), **more)


def stop(event, command):
    return Run(f"{event} after {command}", stop=(event, command), arguments=(SETTINGS,))


RUNS = [
    good("good chip"),
    good("somebody has changed the settings before", "used"),
    good("all three addresses in use", "0x44", "full", bench=FULL),
    good("a slow chip", "slow"),
    good("PicoStar", "pico", bench=PICO),
    good("more light than range 0 shows", "bright", bench=BRIGHT),
    good("a person covers the sensor", "cover", "quick", options=COVER),
    Run("the sensor sees no cover", found_by="dark", options=COVER),
    Run("firmware for the other package", found_by="start", arguments=(SETTINGS, "pico")),
    # the chip
    fault("read", "the other package on the board", CHIP, "luxPerCode = 437.5e-6", "luxPerCode = 312.5e-6"),
    fault("read", "the mode field stays after a measurement", CHIP, "runs_ = false, reg[0x0A] &= 0xFFCF;", "runs_ = false;"),
    fault("read", "the chip starts no measurement", CHIP, "losesMeasurements = false", "losesMeasurements = true"),
    fault("read", "wrong check sums", CHIP, "badCheckSum = false", "badCheckSum = true"),
    fault("range", "one range shows less light", CHIP, "uint64_t m = codes >> e;", "uint64_t m = (e == 6 ? codes / 2 : codes) >> e;"),
    fault("limits", "one bit of a limit is stuck", CHIP, "if (place == 0x08 || place == 0x09", "if (place == 0x08) word &= 0xFEFF;\n    if (place == 0x08 || place == 0x09"),
    fault("read", "a short measurement with more bits than it has", CHIP, "    m &= ~((uint64_t{1} << (20 - BITS[reg[0x0A] >> 6 & 15])) - 1);\n", "    (void)BITS;\n"),
    fault("flags", "INT does not let go", CHIP, "if (isLatched()) intActive = false;", ""),
    fault("int_level", "INT stays driven as an input", CHIP, "return !(reg[0x0B] & 0x10) || (", "return ("),
    fault("fault_count", "one fault too few", CHIP, "needed = 1u << (reg[0x0A] & 3);", "needed = (reg[0x0A] & 3) ? (1u << (reg[0x0A] & 3)) - 1 : 1;"),
    fault("fault_count", "one fault too many", CHIP, "needed = 1u << (reg[0x0A] & 3);", "needed = (reg[0x0A] & 3) ? (1u << (reg[0x0A] & 3)) + 1 : 1;"),
    fault("absent", "somebody answers where nobody should be", "", "", "", words=["full"]),
    fault("alert", "no answer to the SMBus alert", CHIP, "alerts_ = isLatched() && !shownElse();", "alerts_ = false;"),
    fault("busreset", "no reset by the general call", CHIP, "      reset();\n      return true;", "      return true;"),
    fault("mixed", "the chip starts again while the soak runs", CHIP, "++measurements;", "++measurements;\n    static int n = 0;\n    if (reg[8] == 1 && ++n == 100) return reset();", is_short=True),
    # the driver
    fault("read", "the first look ends a measurement of a slow chip", DRIVER, "    if (mode == Mode::POWER_DOWN) {\n      // An uncertain", "    if (true) {\n      // An uncertain", words=["slow"]),
    fault("one_shot", "an old sample counts as a new one", DRIVER, "  return !_lastFreshCounterValid ||", "  return true ||"),
    fault("history", "the stored samples in a wrong order", DRIVER, "regs[6], regs[7], out.fifo2", "regs[4], regs[5], out.fifo2"),
    fault("history", "a wrong order only without burst", DRIVER, "static_cast<uint8_t>(msbReg + i), words[i]", "static_cast<uint8_t>(msbReg + (i > 3 ? i ^ 2 : i)), words[i]"),
    fault("history", "two slots show the same sample", DRIVER, "cmd::REG_RESULT + (slot * 2U)", "cmd::REG_RESULT + (slot == 3U ? 4U : slot * 2U)"),
    fault("history", "a row of the burst is missing", CONSOLE, "&frame.newest, &frame.fifo0, &frame.fifo1, &frame.fifo2}", "&frame.newest, &frame.fifo0, &frame.fifo1}"),
    fault("range", "a setting is not written", DRIVER, "  Status st = _writeThresholds(low, high);\n  if (!st.ok()) {\n    return st;\n  }\n  st = _write", "  Status st = Status::Ok();\n  if (_config.range == Range::RANGE_8) return st;\n  st = _write"),
    # the console
    fault("read", "light in a wrong unit", CONSOLE, "(codes * numerator + 5) / 10;", "(codes * numerator + 5) / 100;"),
    fault("int_cfg", "int cfg changes the direction too", CONSOLE, "return verified(c, dev().setIntConfig(", "(void)dev().setIntDirection(opt::IntDirection::PIN_INPUT);\n  return verified(c, dev().setIntConfig("),
    fault("one_shot", "start changes a setting", CONSOLE, "Result start(Call&) { return", "Result start(Call&) { (void)dev().setFaultCount(opt::FaultCount::FAULTS_4); return"),
    fault("range", "saturated only with all 20 bits", CONSOLE, "s.mantissa >= 0x100000u - (1u << (20 - dev().getEffectiveBits()))", "s.mantissa == 0xFFFFF", words=["bright"], bench=BRIGHT),
    fault("mixed", "stress shows more light with the shortest time", CONSOLE, "static_cast<int64_t>(microLux(s.adcCodes))", "static_cast<int64_t>(microLux(s.adcCodes)) + (dev().getEffectiveBits() == 9 ? 100000000 : 0)"),
    fault("flags", "a read of the flags says effect=none", CONSOLE, "const bool changes = !rxSize || isAlert || (", "const bool changes = !rxSize || isAlert || (false && "),
    fault("selftest", "selftest puts nothing back", CONSOLE, "if (wrote) restore(c, before);", "c.restored(wrote);"),
    fault("absent", "int dir in needs the driver", CONSOLE, "const Result r = takeLoad(isHeld);", "const Result r = answer(dev().setIntDirection(opt::IntDirection::PIN_INPUT));"),
    fault("int_level", "int dir in lets an active high line go", CONSOLE, "isHeld = (polarity & cmd::MASK_INT_POL) != 0;", "isHeld = false;"),
    fault("owner", "own measure says verified=no", CONSOLE, "return verified(c, byHand(c, dev().startConfigureMeasurement(", "return (byHand(c, dev().startConfigureMeasurement("),
    fault("own_reset", "own reset says verified=no", CONSOLE, "Result ownReset(Call& c) { return verified(c, ", "Result ownReset(Call& c) { return ("),
    fault("help", "a general call without confirm", CONSOLE, 'Row("busreset apply", "", Class::Bus,', 'Row("busreset apply", "", Class::Setting,'),
    fault("crc", "crc off does nothing", CONSOLE, "dev().setVerifyCrc(c.isOn(0))", "dev().setVerifyCrc(true)"),
    # stopped in the middle
    stop("ctrl_c", "int on limits 0 0.01 confirm"),
    stop("ctrl_c", "busreset confirm"),
    stop("ctrl_c", "end"),
    stop("ctrl_c", "reg 11"),           # while INT is active
    stop("restore-from", "reg 11"),
    stop("port_lost", "invalidate"),
    stop("port_lost", "own unbind"),
    stop("restore-from", "int th 0x1122 0x2222 confirm"),
    stop("restore-from", "wreg 10 0x3208 confirm"),
    stop("release", "read forced"),
]

if __name__ == "__main__":
    if "--bench" in sys.argv:       # main() runs this file in place of the runner, so that the plan "cover" has a person who answers
        sys.stdin = io.StringIO("covered\ncovered\nopen\nopen\n")
        runpy.run_path(str(ROOT / "tools/run_opt4001_hil.py"), run_name="__main__")
    # Without the right for its questions the plan "cover" may not measure.
    no_right = subprocess.run([sys.executable, "-B", ROOT / "tools/run_opt4001_hil.py", "--bench", ROOT / "docs/hil/bench.example.json", "--plan", "cover", "--dry-run"], capture_output=True, text=True)
    if no_right.returncode != 2:
        sys.exit(f"BAD  --plan cover without --allow-setting ends with {no_right.returncode}, not BLOCKED (2)\n{no_right.stdout}")
    sys.exit(main(ROOT, "tools/test_opt4001_hil.py", "docs/hil/bench.example.json", RUNS, commit="3f9d2c41b07e5a6689fe01d2c3b4a5968770e1f2",
                  options=("--full", "--soak-cycles", "2"), sources=["examples/common/testkit/testkit_console.cpp", CONSOLE, DRIVER, PROGRAM],
                  flags=["-std=c++17", "-Iinclude", "-Iexamples", "-Iexamples/common/testkit"], never_sent=["command color <on|off>"], args=sys.argv[1:]))
