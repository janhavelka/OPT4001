# Release Checklist

Use this checklist before tagging and publishing a release. `library.json`
is the version source for the generated `include/OPT4001/Version.h`.

## Version

No release has been published yet. Prepare **1.0.0** as the first release.
Consolidate all current development notes from `Unreleased` into that entry.
Earlier development build numbers do not consume published release versions.

- Update `library.json`.
- Run `python scripts/generate_version.py sync`.
- Run `python scripts/generate_version.py check`.
- Update `CHANGELOG.md`.
- Update README/docs/examples for any API or behavior change.
- Review the synchronized `Version.h`, `idf_component.yml`, `Doxyfile` and
  supported-version row in `SECURITY.md`. Commit them with the version change.
- At first publication, update the development-only wording in the README,
  changelog, security policy and this checklist.

## Local Checks

Run from the repository root and check each exit code. On Windows,
`scripts\pio.cmd` selects the VS Code-managed PlatformIO installation.

```powershell
python tools/check_core_timing_guard.py
python tools/check_cli_contract.py
python tools/check_driver_tables.py
python tools/check_ci_action_pins.py
python tools/testkit/check_copy.py
python tools/test_opt4001_hil.py
python tools/run_opt4001_hil.py --bench docs/hil/bench.example.json --dry-run --full
python tools/testkit/check_results.py
python tools/check_idf_example_contract.py
python tools/check_version_header_contract.py
python tools/check_clean_consumer_package.py
python scripts/generate_version.py check
.\scripts\pio.cmd test -e native -e native_console
.\scripts\pio.cmd run -e native_core_no_arduino
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
$archive = Join-Path $env:TEMP ("OPT4001-" + [guid]::NewGuid() + ".tar.gz")
.\scripts\pio.cmd pkg pack . --output $archive
git diff --check
git status --short --branch
```

After inspecting the archive, remove only that file with
`Remove-Item -LiteralPath $archive`. Check that builds left generated files
unchanged.

When ESP-IDF is installed, also run the [native ESP-IDF builds](../integration/esp-idf.md#builds).

## CI

Check CI for each commit pushed for the release. Before tagging, verify that
the complete [CI workflow](../../.github/workflows/ci.yml) passed for the exact
commit to tag. Compare the run's `headSha` with that commit and inspect every
job. Fix failures at their cause, push the corrections and verify the new SHA.

- Native tests pass.
- Framework-neutral native core consumer compiles and links without Arduino or
  Wire include paths.
- Guard scripts pass.
- The hardware test plan passes on the model of the chip, and each fault in it is
  found.
- PlatformIO ESP32-S3 build passes.
- PlatformIO ESP32-S2 build passes.
- Clean package consumer check passes.
- PlatformIO package pack passes.
- Pure ESP-IDF builds pass for `esp32s3` and `esp32s2`, with 5.5.5 and with 6.1.

## Documentation And Claims

- README install instructions are current for PlatformIO, manual use, and
  ESP-IDF component use.
- `docs/validation/hardware-validation-procedure.md` matches the console.
- `CHANGELOG.md` has an entry for every user-visible change.

## Hardware

If the release changes measurement, freshness, INT, FIFO, or recovery behaviour,
run the [board procedure](hardware-validation-procedure.md) and attach the
reviewed `result.json` to the release. Keep private details and restricted
material out of published evidence.

## Tag

After merge, confirm that `HEAD`, local `main` and `origin/main` all point
to the verified SHA. Substitute the release version below.

```bash
git tag -a vX.Y.Z -m "Release vX.Y.Z" HEAD
git push origin vX.Y.Z
gh workflow run ci.yml --ref vX.Y.Z
```

The workflow's push trigger covers `main` only. Dispatch the tag run as shown
and confirm it used the tag and verified SHA. Wait for every job to pass before
publishing. If a failure needs a code fix, verify the corrected commit first,
move only the unpublished tag, then repeat tag CI. Record each failed run,
its cause and the fixing commit.
