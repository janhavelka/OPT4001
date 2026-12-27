#!/usr/bin/env python3
"""Regression tests for the OPT4001 HIL runner classifier and dry-run plan."""

from __future__ import annotations

import contextlib
import io
import tempfile
import unittest

import hil_opt4001_runner as hil


class EmptySerial:
    def __init__(self) -> None:
        self.written = b""

    @property
    def in_waiting(self) -> int:
        return 0

    def write(self, data: bytes) -> int:
        self.written += data
        return len(data)

    def flush(self) -> None:
        pass

    def read(self, size: int) -> bytes:
        return b""


class HilOpt4001RunnerParserTest(unittest.TestCase):
    def run_main(self, args: list[str]) -> tuple[int, str]:
        stdout = io.StringIO()
        with contextlib.redirect_stdout(stdout):
            code = hil.main(args)
        return code, stdout.getvalue()

    def test_smoke_plan_covers_common_contract_with_opt4001_aliases(self) -> None:
        arduino = hil.selected_commands(hil.parse_args(["--cli", "arduino", "--dry-run"]))
        idf = hil.selected_commands(hil.parse_args(["--cli", "idf", "--dry-run"]))

        for commands in (arduino, idf):
            with self.subTest(commands=commands):
                self.assertIn("version", commands)
                self.assertIn("scan", commands)
                self.assertIn("probe", commands)
                self.assertIn("id", commands)
                self.assertIn("cfg", commands)  # settings snapshot/readback command

        self.assertIn("state", arduino)  # health/state alias
        self.assertIn("drv", idf)        # health/state alias

    def test_timing_and_fifo_plans_use_cli_indices_and_read_history(self) -> None:
        for cli in ("arduino", "idf"):
            with self.subTest(cli=cli):
                args = hil.parse_args(["--cli", cli, "--group", "ctime", "--group", "fifo"])
                commands = hil.selected_commands(args)
                for index in range(12):
                    self.assertEqual([f"ctime {index}", "read"], commands[2 * index:2 * index + 2])
                self.assertEqual(["measure auto 8 cont 1", "burst 1", "readburst"], commands[24:27])
                slots = ["slot 1", "slot 2", "slot 3"]
                if cli == "arduino":
                    slots.insert(0, "slot 0")
                self.assertEqual(slots, commands[27:])

    def test_interrupt_and_reset_groups_require_opt_in(self) -> None:
        for cli, polarity in (("arduino", "low"), ("idf", "0")):
            with self.subTest(cli=cli):
                args = ["--cli", cli, "--group", "all-safe", "--dry-run"]
                code, output = self.run_main(args)
                self.assertEqual(0, code)
                self.assertNotIn("int ", output)
                self.assertNotIn("resetreapply", output)
                commands = hil.selected_commands(hil.parse_args(args + ["--include-int"]))
                self.assertEqual(["int latch 1", f"int pol {polarity}", "int faults 1",
                                  "threshold 1 1000", "int th 1 1000", "intpin", "flags",
                                  "int ready", "int fifo"], commands[-9:])
                code, output = self.run_main(args + ["--include-fault"])
                self.assertEqual(2, code)
                self.assertNotIn("resetreapply", output)

    def test_dry_run_lists_commands_without_hardware_pass_claim(self) -> None:
        code, output = self.run_main(["--dry-run", "--cli", "arduino", "--group", "smoke"])

        self.assertEqual(0, code)
        lines = output.strip().splitlines()
        self.assertIn("version", lines)
        self.assertIn("scan", lines)
        self.assertIn("probe", lines)
        self.assertIn("cfg", lines)
        self.assertNotIn("flags", lines)
        self.assertNotIn("PASS", output)
        self.assertNotIn("FAIL", output)

    def test_parser_self_test_mode_runs_without_serial(self) -> None:
        code, output = self.run_main(["--parser-self-test"])

        self.assertEqual(0, code)
        self.assertIn("Parser self-test PASSED", output)

    def test_missing_port_is_rejected_before_serial_import(self) -> None:
        code, output = self.run_main([])

        self.assertEqual(2, code)
        self.assertIn("--port is required", output)

    def test_failure_tokens_are_failures(self) -> None:
        samples = (
            "Status: DEVICE_NOT_FOUND",
            "Status: DEVICE_ID_MISMATCH",
            "Status: I2C_ERROR",
            "Status: I2C_NACK_ADDR",
            "Status: I2C_NACK_DATA",
            "Status: I2C_TIMEOUT",
            "Status: I2C_BUS",
            "Status: TIMEOUT",
            "Status: NOT_INITIALIZED",
            "Status: INVALID_CONFIG",
            "Status: INVALID_PARAM",
            "Status: OFFLINE",
            "Status: BUSY",
            "selftest failed=1",
            "Stress complete failures: 2",
        )

        for sample in samples:
            with self.subTest(sample=sample):
                status, reason = hil.classify_output(sample)
                self.assertEqual("FAIL", status)
                self.assertNotEqual("", reason)

    def test_usage_diagnostics_override_other_response_tokens(self) -> None:
        cases = (
            ("Usage: watch [count] [intervalMs]", "watch xyz"),
            ("[W] Usage: watch [count] [intervalMs]", "watch xyz"),
            ("[W] Usage: read [force] [N]", "read xyz"),
            ("> [W] Usage: read [force] [N]", "read xyz"),
            ("  \t> uSaGe: watch force [count] [intervalMs]", "watch force xyz"),
            ("\x1b[33m[W]\x1b[0m Usage: slot <0..3>", "slot xyz"),
            ("Status: OK\r\n  [W] Usage: read [force] [N]", "read xyz"),
            ("Status: CRC_ERROR\nUsage: read [force] [N]", "read xyz"),
        )
        for sample, command in cases:
            for strict in (False, True):
                with self.subTest(sample=sample, command=command, strict=strict):
                    status, reason = hil.classify_output(hil.strip_ansi(sample), command, strict)
                    self.assertEqual("FAIL", status)
                    self.assertIn("usage:", reason.lower())

    def test_zero_failure_counters_are_not_failures(self) -> None:
        samples = (
            "selftest fail=0 OK",
            "Stress complete failures: 0",
            "Last error: never\nStatus: OK\n",
        )

        for sample in samples:
            with self.subTest(sample=sample):
                status, _ = hil.classify_output(sample)
                self.assertEqual("PASS", status)

    def test_settings_and_help_prose_are_not_failure_statuses(self) -> None:
        samples = (
            ("Settings snapshot:\n  Timeout / offline threshold: 50 ms / 5\n", "cfg"),
            ("online    Show online/offline state\n", "help"),
            ("Memory usage: 20%\n", "help"),
            ("Job busy: false\n", "job"),
        )
        for sample, command in samples:
            with self.subTest(sample=sample):
                status, _ = hil.classify_output(sample, command, strict_expected=True)
                self.assertEqual("PASS", status)

    def test_uppercase_failure_tokens_without_status_prefix_are_failures(self) -> None:
        # State and diagnostic output also carry status names without "Status:".
        for sample in ("state=OFFLINE", "lastError=TIMEOUT", "job: BUSY"):
            with self.subTest(sample=sample):
                status, _ = hil.classify_output(sample)
                self.assertEqual("FAIL", status)

    def test_warning_tokens_are_warnings(self) -> None:
        for sample in ("Status: CRC_ERROR", "Status: MEASUREMENT_NOT_READY", "Status: CONVERSION_NOT_READY"):
            with self.subTest(sample=sample):
                status, reason = hil.classify_output(sample)
                self.assertEqual("WARN", status)
                self.assertIn("ERROR" if "CRC" in sample else "READY", reason)

    def test_strict_data_commands_treat_not_ready_as_unknown(self) -> None:
        status, reason = hil.classify_output(
            "Status: MEASUREMENT_NOT_READY", "burst", strict_expected=True
        )

        self.assertEqual("UNKNOWN", status)
        self.assertEqual("MEASUREMENT_NOT_READY", reason)

    def test_expected_address_and_device_id_output_can_pass_when_no_error_token(self) -> None:
        text = (
            "I2C scan:\n"
            "  found 0x45\n"
            "DEVICE_ID raw=0x0121 didh=0x121 didl=0 reserved_clear=true match=true\n"
            "Status: OK\n"
        )

        status, reason = hil.classify_output(text)
        self.assertEqual("PASS", status)
        self.assertEqual("response captured", reason)

    def test_strict_expected_tokens_can_return_unknown(self) -> None:
        status, reason = hil.classify_output("prompt only", "probe", strict_expected=True)

        self.assertEqual("UNKNOWN", status)
        self.assertEqual("missing expected response token", reason)

    def test_benchmark_group_repeats_configured_command(self) -> None:
        args = hil.parse_args([
            "--dry-run",
            "--group", "benchmark",
            "--benchmark-command", "lux",
            "--benchmark-count", "3",
        ])

        self.assertEqual(["lux", "lux", "lux"], hil.selected_commands(args))

    def test_invalid_numeric_args_are_rejected(self) -> None:
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            with self.assertRaises(SystemExit):
                hil.parse_args(["--stress-count", "0"])
            with self.assertRaises(SystemExit):
                hil.parse_args(["--command-timeout", "-1"])

    def test_no_serial_response_is_failure(self) -> None:
        serial = EmptySerial()

        result = hil.run_command(serial, "probe", timeout_s=0.001, idle_s=0.0)

        self.assertEqual(b"probe\n", serial.written)
        self.assertEqual("FAIL", result.status)
        self.assertEqual("no response before timeout", result.reason)

    def test_ansi_escape_sequences_do_not_hide_failure_tokens(self) -> None:
        clean = hil.strip_ansi("\x1b[31mStatus: I2C_TIMEOUT\x1b[0m")

        status, reason = hil.classify_output(clean)
        self.assertEqual("FAIL", status)
        self.assertEqual("I2C_TIMEOUT", reason)

    def test_log_contains_boot_transcript_and_unknown_count(self) -> None:
        args = hil.parse_args(["--dry-run"])
        results = [
            hil.CommandResult("probe", "prompt only", "UNKNOWN",
                              "missing expected response token", 0.125)
        ]

        with tempfile.TemporaryDirectory() as tmp:
            path = hil.pathlib.Path(tmp) / "hil.md"
            hil.write_log(path, args, results, boot_output="boot banner")
            text = path.read_text(encoding="utf-8")

        self.assertIn("## Boot Transcript", text)
        self.assertIn("boot banner", text)
        self.assertIn("| 0 | 0 | 0 | 1 | 0 |", text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
