#!/usr/bin/env python3
"""The ESP-IDF example runs the shared console without Arduino, and its settings open the right port."""
from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
EXAMPLE = "examples/esp_idf/basic"
SHARED_SOURCES = ("Opt4001Console.cpp", "testkit/testkit_console.cpp")
NO_ARDUINO = (f"{EXAMPLE}/main/main.cpp", "examples/common/Opt4001Console.cpp", "examples/common/Opt4001Console.h",
              "examples/common/Opt4001Bus.h", "examples/common/BoardConfig.h")
FORBIDDEN_IDF_TOKENS = ("Arduino.h", "Wire.h", "TwoWire", "String", "Serial", "ArduinoCompat", "millis(", "delay(")
PARTS = ("OPT4001", "esp_driver_i2c", "esp_driver_gpio", "esp_timer", "freertos")
# Each change of main/CMakeLists.txt must be refused, else the check below sees nothing.
WRONG_CMAKE = (
    *((rf"(REQUIRES\b.*) {part}\b", r"\1") for part in PARTS),
    (r"PRIV_INCLUDE_DIRS", "INCLUDE_DIRS"),
    (r'(PRIV_INCLUDE_DIRS .*)', r'\1\n  INCLUDE_DIRS "include"'),
)
SETTINGS = {
    "sdkconfig.defaults": ("CONFIG_ESP_CONSOLE_USB_CDC_RX_BUF_SIZE=256", "CONFIG_ESP_MAIN_TASK_STACK_SIZE=6144",
                           "CONFIG_FREERTOS_HZ=1000"),
    "sdkconfig.defaults.esp32s2": ("CONFIG_ESP_CONSOLE_USB_CDC=y",),
    "sdkconfig.defaults.esp32s3": ("CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y",),
}


def fail(msg: str) -> None:
    print(f"IDF example contract FAILED: {msg}")
    raise SystemExit(1)


def read(name: str) -> str:
    path = ROOT / name
    if not path.is_file():
        fail(f"missing {name}")
    return path.read_text(encoding="utf-8")


def require_token(name: str, token: str) -> None:
    if token not in read(name):
        fail(f"{name} missing token '{token}'")


def cmake_problem(text: str) -> str:
    """The main component names what it uses, and nobody else gets its folders."""
    code = re.sub(r"#.*", "", text)
    call = re.search(r"idf_component_register\((.*?)\)", code, re.DOTALL)
    if not call:
        return "has no idf_component_register()"
    named = re.search(r"\bREQUIRES\b(.*)", call[1], re.DOTALL)
    missing = [part for part in PARTS if not named or part not in named[1].split()]
    if missing:
        return f"misses the component {missing[0]}"
    private = re.findall(r"\b(?:PRIV_)?INCLUDE_DIRS\b", call[1]) == ["PRIV_INCLUDE_DIRS"]
    return "" if private else "must have PRIV_INCLUDE_DIRS and no INCLUDE_DIRS"


def main() -> int:
    read("CMakeLists.txt")
    read(f"{EXAMPLE}/CMakeLists.txt")
    require_token(f"{EXAMPLE}/main/main.cpp", 'extern "C" void app_main()')

    for name in NO_ARDUINO:
        code = re.sub(r"//.*", "", read(name))
        for token in FORBIDDEN_IDF_TOKENS:
            if token in code:
                fail(f"{name} contains Arduino token '{token}'")

    cmake = f"{EXAMPLE}/main/CMakeLists.txt"
    text = read(cmake)
    if cmake_problem(text):
        fail(f"{cmake} {cmake_problem(text)}")
    for pattern, replacement in WRONG_CMAKE:
        wrong = re.sub(pattern, replacement, text)
        if wrong == text or not cmake_problem(wrong):
            fail(f"the check does not see this change of {cmake}: {pattern}")
    require_token("examples/common/BoardConfig.h", "GPIO_IS_VALID_GPIO(INT_PIN)")
    require_token(cmake, 'set(common "../../../common")')
    for source in SHARED_SOURCES:
        require_token(cmake, f'"${{common}}/{source}"')
    require_token(cmake, 'include("${common}/testkit/testkit_git.cmake")')
    require_token(cmake, "testkit_git(${COMPONENT_LIB} OPT4001)")
    for name, lines in SETTINGS.items():
        for line in lines:
            require_token(f"{EXAMPLE}/{name}", line)

    for token in ("esp32s2", "esp32s3", 'idf: ">=5.5.5"'):
        require_token("idf_component.yml", token)

    print("IDF example contract PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
