# Contributing to OPT4001

Read [AGENTS.md](https://github.com/janhavelka/OPT4001/blob/main/AGENTS.md)
before changing the driver. Keep each pull
request focused and use a descriptive [Conventional Commits](https://www.conventionalcommits.org/)
message. Discuss breaking API changes and new dependencies first.

## Code and tests

- Keep `include/OPT4001/` and `src/` framework-neutral. The application owns
  I2C, pins, locking and scheduling. Use the existing callbacks and `Status`
  diagnostics. Keep steady-state work bounded and allocation-free.
- Use C++17 and the repository's [.clang-format](.clang-format). Use
  `_camelCase` for members, `camelCase` for functions and `CAPS_CASE` for
  `static constexpr` constants.
- Add a regression for changed behaviour. Driver tests use a fake transport in
  [test/test_driver](test/test_driver/test_basic.cpp).
- The console test compares a whole session with `test/test_console/session.txt` and
  the command list with `README.md`. After a wanted change run
  `pio test -e native_console -a --write` and review the difference. A new command
  also needs its row and a case in [tools/run_opt4001_hil.py](tools/run_opt4001_hil.py),
  else `tools/test_opt4001_hil.py` fails.
- Never edit `examples/common/testkit/`, `test/testkit/` and `tools/testkit/`, they
  are copies.
- Update the Doxygen contract and relevant guides. Record user-visible changes
  under [Unreleased](CHANGELOG.md#unreleased). Keep hardware claims tied to
  [captured evidence](docs/validation/hardware-validation-procedure.md).

## Before opening a pull request

Run the [local checks](docs/validation/release-checklist.md#local-checks),
including the native tests, the hardware test plan on the model of the chip, the
strict C++ build and the packaged consumer. Check the Arduino and [native ESP-IDF targets](docs/integration/esp-idf.md#builds)
for affected examples. On Windows use `.\scripts\pio.cmd` to select the
VS Code-managed PlatformIO installation.

Review the [CI workflow](.github/workflows/ci.yml) and run `git diff --check`.
CI also checks for unexpected changes to tracked files after generation.
Include the commands you ran and any checks you could not run in your PR.

## Generated files

`library.json` owns the development version. For a version change, update
the manifest and run both commands from the repository root.

```sh
python scripts/generate_version.py sync
python scripts/generate_version.py check
```

Review and commit the synchronized `include/OPT4001/Version.h`,
`idf_component.yml` version, `Doxyfile` project number and `SECURITY.md`
support row. Follow the [release checklist](docs/validation/release-checklist.md)
before publishing.
