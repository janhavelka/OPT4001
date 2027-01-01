#!/usr/bin/env python3
"""Compare the driver tables with the code.

1. Every constant of CommandTable.h stands as a literal number in the native
   test, and no list is compared with itself.
2. The header table of writing calls names exactly the calls that write.
3. Every chip function of the data sheet has its README row, and each row names
   existing calls or says why there is none.
4. Every declared call has a definition in the class.
5. The console of the examples calls every public call. ONLY_IN_TESTS names the others,
   and the native test calls each of them.

The check then breaks its own input in memory. Each fault must be found.
"""
from __future__ import annotations

import collections
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = "include/OPT4001/OPT4001.h"
TEST = "test/test_driver/test_basic.cpp"
CONSOLE = "examples/common/Opt4001Console.cpp"
# The console has no use for these. The native test calls them.
ONLY_IN_TESTS = {
    "adcCodesToLux", "decodeDeviceId", "enableThresholdInterrupt", "getRangeFullScaleLux",
    "getRangeResolutionLux", "getVerifyCrc", "rawToAdcCodes", "rawToLux", "readConfig",
    "readFlagsRaw", "readIntConfig", "readRegister", "state", "tryReadFreshSample", "writeConfig",
    "writeIntConfig", "writeRegister",
}
CONSTANT_RE = re.compile(r"^static constexpr uint(?:8|16|32)_t (\w+)\s*=", re.MULTILINE)
LIST_RE = re.compile(r"^static constexpr (?:uint(?:8|32)_t (\w+)\[\]|float (\w+)(?:\[\])?) =", re.MULTILINE)
ROW_RE = re.compile(r'^\s*CONSTANT\((\w+), (?:0x[0-9A-F]+|\d+)U, "[^"]+"\)', re.MULTILINE)
BODY_RE = re.compile(
    r"^[\w:]+(?: [\w:]+)* \*?OPT4001::(\w+)\([^;{]*?\)(?: const)? \{\n(.*?)^\}",
    re.MULTILINE | re.DOTALL,
)
INLINE_RE = re.compile(r"\b(\w+)\([^;{}]*\)(?: const)?\s*\{([^{}]*)\}")
CALL_RE = re.compile(r"\b(\w+)\s*\(")
NAME_RE = re.compile(r"(\w+)\(\)")
DECLARATION_RE = re.compile(r"\b(\w+)\([^;{}()]*\)(?: const)?\s*;")
DEFINITION_RE = re.compile(
    r"^[\w:]+(?: [\w:]+)* \*?OPT4001::(\w+)\([^;{}()]*\)(?: const)? \{", re.MULTILINE
)

# TI SBOS993A, read independently of the README: section and function with the
# call that must stand in the row. None: the driver has no call for it.
CHIP_FUNCTIONS = {
    "§7.5 Power-on reset": None,
    "§8.3.3.1 Sample counter": "readSample",
    "§8.3.3.2 Output CRC": "setVerifyCrc",
    "§8.3.4 FIFO with three older results": "readBurst",
    "§8.4.1 Power-down mode": "powerDown",
    "§8.4.1 Continuous mode": "setMode",
    "§8.4.1 One-shot with forced or regular auto-range": "startConversion",
    "§8.4.1 One-shot by a pulse on INT": "setIntDirection",
    "§8.4.1 Quick wake": "setQuickWake",
    "§8.4.2 Thresholds and fault count": "setThresholds",
    "§8.4.2 INT latch and polarity": "setInterruptLatch",
    "§8.4.2 INT function": "setIntConfig",
    "§8.4.3 Light range": "setRange",
    "§8.4.4 Conversion time": "setConversionTime",
    "§8.4.5 Light in lux": "readLux",
    "§8.4.6 Resolution": "getRangeResolutionLux",
    "§8.5.1 Interface reset after SCL was low for 28 ms": None,
    "§8.5.1.1 Three addresses": "bind",
    "§8.5.2.1 High-speed mode": None,
    "§8.5.2.2 Burst read": "setBurstMode",
    "§8.5.2.3 Reset by general call 06h": "softReset",
    "§8.5.2.4 SMBus alert response": "readAlertResponse",
    "§8.6.1.13 Flags": "readFlags",
    "§8.6.1.14 Device ID": "readDeviceId",
}

texts: dict[str, str] = {}


class CheckFailed(Exception):
    pass


def read(path: str) -> str:
    if path not in texts:
        texts[path] = (ROOT / path).read_text(encoding="utf-8")
    return texts[path]


def without_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", text)


def fail(message: str) -> None:
    raise CheckFailed(message)


def compare(what: str, expected: set[str], found: set[str]) -> None:
    if expected != found:
        fail(f"{what}: missing {sorted(expected - found)}, unknown {sorted(found - expected)}")


def check_constants() -> int:
    table = read("include/OPT4001/CommandTable.h")
    constants = CONSTANT_RE.findall(table)
    rows = ROW_RE.findall(read(TEST))
    if not constants or len(rows) != len(set(rows)):
        fail("no constants found or a constant has two rows")
    compare("constants in the test table", set(constants), set(rows))
    # Lists and floats are compared with literal numbers below the rows.
    lists = {a or b for a, b in LIST_RE.findall(table)}
    after_rows = read(TEST).split("CONSTANT(BUS_TIMEOUT_MS", 1)[-1].split("\n}\n", 1)[0]
    names = re.findall(r"cmd::(\w+)", after_rows)
    compare("lists in the test table", lists, set(names))
    if len(names) != len(set(names)):
        fail("a list stands twice in the test table, so it can be its own expected value")
    return len(rows) + len(lists)


def public_calls() -> tuple[set[str], str]:
    text = read(HEADER)
    start = text.index("class OPT4001 {")
    public = text[start:text.index("\nprivate:", start)]
    code = without_comments(public)
    declared = set(re.findall(r"\b(\w+)\([^;{]*\)(?: const)?\s*(?:;|\{)", code))
    return declared - {"OPT4001"}, code


def writing_calls(public: set[str], header_code: str) -> set[str]:
    bodies: dict[str, str] = {}
    for name, body in BODY_RE.findall(without_comments(read("src/OPT4001.cpp"))):
        bodies[name] = bodies.get(name, "") + body
    for name, body in INLINE_RE.findall(header_code):
        bodies.setdefault(name, body)
    writers = {name for name, body in bodies.items() if "_config.i2cWrite(" in body}
    if not writers:
        fail("no write callback found in the driver source")
    while True:
        more = {
            name for name, body in bodies.items()
            if name not in writers and writers & set(CALL_RE.findall(body))
        }
        if not more:
            break
        writers |= more
    # A start call writes nothing itself, but it decides what poll() writes.
    return (writers & public) | {name for name in public if name.startswith("start")}


def check_writers(public: set[str], header_code: str) -> int:
    rows = re.findall(r"^/// \| (.+?) \| .+? \| .+? \|$", read(HEADER), re.MULTILINE)
    listed = {name for row in rows for name in NAME_RE.findall(row)}
    compare("writing calls in the header table", writing_calls(public, header_code), listed)
    return len(listed)


def check_chip_functions(public: set[str]) -> int:
    helpers = set(CALL_RE.findall(without_comments(read("include/OPT4001/Config.h"))))
    section = read("README.md").split("\n## Chip Functions\n", 1)
    if len(section) != 2:
        fail("README has no chip function table")
    rows = re.findall(r"^\| (§\S+) \| (.+?) \| (.+?) \|$", section[1].split("\n## ", 1)[0],
                      re.MULTILINE)
    found = [f"{place} {re.split('[,:]', function)[0]}" for place, function, _ in rows]
    compare("chip functions in the README", set(CHIP_FUNCTIONS), set(found))
    if len(found) != len(CHIP_FUNCTIONS):
        fail("a chip function has two rows")
    for key, (place, function, calls) in zip(found, rows):
        names = set(NAME_RE.findall(calls))
        if CHIP_FUNCTIONS[key] is not None and CHIP_FUNCTIONS[key] not in names:
            fail(f"{key}: {CHIP_FUNCTIONS[key]}() is missing")
        if names - public - helpers:
            fail(f"{place} {function}: unknown calls {sorted(names - public - helpers)}")
        if not names and not calls.startswith("No call: "):
            fail(f"{place} {function}: neither a call nor a reason")
    return len(rows)


def check_definitions(header_code: str) -> int:
    code = header_code + without_comments(read("include/OPT4001/Config.h"))
    code = re.sub(r"\{[^{}]*\}", "{}", code)  # An inline body is no declaration.
    declared = collections.Counter(DECLARATION_RE.findall(code))
    source = without_comments(read("src/OPT4001.cpp"))
    defined = collections.Counter(DEFINITION_RE.findall(source))
    if not declared or declared - defined:
        fail(f"declared without a definition: {sorted(declared - defined)}")
    return sum(declared.values())


def check_console(public: set[str]) -> int:
    used = set(re.findall(r"\bdev\(\)\.(\w+)\(|\bd\.(\w+)\(", without_comments(read(CONSOLE))))
    names = {name for pair in used for name in pair if name} & public
    compare("public calls in the console", public - ONLY_IN_TESTS, names)
    tested = set(re.findall(r"\.(\w+)\(", without_comments(read(TEST))))
    compare("calls of ONLY_IN_TESTS in the native test", ONLY_IN_TESTS, ONLY_IN_TESTS & tested)
    return len(names)


def check_all() -> str:
    public, header_code = public_calls()
    constants = check_constants()
    writers = check_writers(public, header_code)
    functions = check_chip_functions(public)
    definitions = check_definitions(header_code)
    calls = check_console(public)
    return (f"{constants} constants, {writers} writing calls, {functions} chip functions, "
            f"{definitions} definitions, {calls} calls in the console")


def must_find(path: str, old: str, new: str, message: str) -> None:
    original = read(path)
    broken = re.sub(old, lambda _: new, original, count=1, flags=re.MULTILINE)
    if broken == original:
        fail(f"negative control changed nothing: {old}")
    texts[path] = broken
    try:
        check_all()
    except CheckFailed as error:
        if message not in str(error):
            fail(f"negative control for '{message}' found something else: {error}")
    else:
        fail(f"negative control not found: {message}")
    finally:
        texts[path] = original


def main() -> int:
    source = "src/OPT4001.cpp"
    alert_row = r"^\| §8\.5\.2\.4 .*\n"
    try:
        summary = check_all()
        must_find(TEST, r"^  CONSTANT\(BIT_CRC, .*\n", "", "missing ['BIT_CRC']")
        must_find(TEST, r"cmd::LUX_LSB_PICOSTAR == ", "", "missing ['LUX_LSB_PICOSTAR']")
        must_find(HEADER, r"^/// \| powerDown\(\).*\n", "", "missing ['end', 'powerDown']")
        must_find("README.md", alert_row, "", "missing ['§8.5.2.4 SMBus alert response']")
        must_find("README.md", alert_row, "| §7.5 | Power-on reset | No call: twice. |\n",
                  "missing ['§8.5.2.4 SMBus alert response']")
        must_find("README.md", r"^\| §8\.4\.1 \| Quick .*\n", "", "missing ['§8.4.1 Quick")
        must_find("README.md", alert_row,
                  "| §8.5.2.4 | SMBus alert response | `probe()` |\n", "readAlertResponse() is missing")
        must_find("README.md", r"`readMicroLux\(\)`", "`noSuchCall()`", "['noSuchCall']")
        must_find(source, r"^Status OPT4001::readAlertResponse\(", "Status OPT4001::other(",
                  "definition: ['readAlertResponse']")
        must_find(source, r"^bool OPT4001::conversionReady\(", "bool OPT4001::other(",
                  "definition: ['conversionReady']")
        must_find(source, r"^Status OPT4001::startConversion\(\)", "Status OPT4001::other()",
                  "definition: ['startConversion']")
        must_find(source, r"^uint8_t OPT4001::sampleCounterDelta\(", "uint8_t sampleCounterDelta(",
                  "definition: ['sampleCounterDelta']")
        must_find(TEST, r"_ARRAY\(timeUs, ", "_ARRAY(cmd::CONVERSION_TIME_US, ", "stands twice")
        must_find(TEST, r"const uint32_t timeUs\[\] = \{[^}]*\}",
                  "const uint32_t* timeUs = cmd::CONVERSION_TIME_US", "stands twice")
        must_find(CONSOLE, r"dev\(\)\.readAlertResponse\(", "dev().probe(", "missing ['readAlertResponse']")
        must_find(CONSOLE, r"dev\(\)\.readAlertResponse\(", "dev().state(", "unknown ['state']")
        must_find(CONSOLE, r"dev\(\)\.probe\(\)", "probe()  // dev().probe()", "missing ['probe']")
        texts[TEST] = read(TEST).replace(".tryReadFreshSample(", ".tryReadSample(")
        must_find(TEST, r"\A", "\n", "missing ['tryReadFreshSample']")
    except CheckFailed as error:
        print(f"Driver table check FAILED: {error}")
        return 1
    print(f"Driver table check PASSED: {summary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
