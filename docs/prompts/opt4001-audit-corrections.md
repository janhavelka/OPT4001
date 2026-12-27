# Implement and verify the OPT4001 audit corrections

You are the lead embedded engineer working in the OPT4001 repository. Complete
all seven cases below in **one run on the existing branch**. Spawn subagents,
implement the fixes, prove them with regressions, audit the combined result,
commit and push the changes, and verify CI on the exact final commit. Keep
working through implementation and verification after presenting your plan.

Use [the triage report](../audit-triage.md) at `8b0a3a2` for the reproductions.
The [December audit](../functional-audit-2026-12-25.md) provides context.
Cases 1–3 correspond to December findings 1–3. Cases 4–7 are the four
additional observations. Six cases reproduced as software defects. Case 3
is a conditional risk that must be handled under both flag models. Leave
the closed September findings and unrelated improvements out of scope.

## Start with the repository

1. Read [AGENTS.md](../../AGENTS.md) and any applicable nested instructions.
   Before editing, run `git status --short --branch`, `git fetch --prune`,
   `git branch -vv` and `git rev-list --left-right --count 'HEAD...@{upstream}'`.
   Inspect local and upstream changes. Fast-forward only when safe. Record the
   starting SHA and existing staged, unstaged and untracked work. Never stash,
   discard, overwrite or commit others' work. Do not create branches or worktrees.
2. Inspect [CI](../../.github/workflows/ci.yml), `platformio.ini`, the checker
   scripts, [driver contracts](../integration/driver-contracts.md), public
   Doxygen and the actual callers. Use current symbols if lines have moved.
3. On Windows use **only** `.\scripts\pio.cmd` for PlatformIO. Check
   `.\scripts\pio.cmd --version` first. If it cannot find the managed Core,
   stop and report that per AGENTS.md. Never install a replacement Core.
   Establish the native and Python baseline using the commands below. The
   triage run had 172 native and 27 Python tests. Record actual counts and
   investigate differences.
4. Preserve public signatures, enums, configuration layout and lifecycle.
   Keep the core framework-neutral, deterministic and allocation-free in
   steady operation. Retain injected, bounded I2C, raw probe semantics, tracked
   health accounting, four driver states, manual recovery and per-poll budgets.
   Reuse existing helpers. No new framework, hidden retries, bus ownership,
   library logging, framework delays or test behavior in production.

## Delegate and integrate

Spawn three subagents with the repository instructions and relevant cases.
Use waves if slots are limited. Keep ownership explicit.

| Subagent | First assignment | Required return |
| --- | --- | --- |
| Driver contracts | Read-only review of cases 1, 2 and 5, including adapter status mappings and old tests | Trace every affected entry point, identify conflicting expectations and propose failure controls. |
| Freshness | Read-only review of cases 3 and 4 across sync, staged, reset and recovery paths | Map where readiness, counters, timestamps and caches are cleared. Test the proposal against an unchanged result and a simulated counter advance. |
| Diagnostics | Own changes for cases 6 and 7 in the Arduino CLI, HIL runner and their two Python test files only | Return focused before/after test evidence and a diff summary. Coordinate the write window with the lead. |

The lead owns `src/OPT4001.cpp`, headers, `test/test_basic.cpp`, documentation,
all Git mutations, PlatformIO runs and remote CI. Have the diagnostics agent
start with read-only analysis and edit during the fourth chunk to keep earlier
commits independently testable. Do not run competing builds in shared output
directories. Read each agent's evidence and verify it yourself. If delegation
is unavailable, disclose that and perform the same reviews sequentially.

## Implementation and regression criteria

For each chunk, add the regression first and demonstrate the expected failure
on the old implementation. Confirm the failure is a behavioral assertion.
Use the existing native fake and Unity suite, registering every new native
test with `RUN_TEST` in `test/test_basic.cpp`. Extend existing Python unittest
harnesses. Keep injected faults opt-in and deterministic. If upstream already
fixed a case, prove it with a passing regression and avoid redundant changes.

### Commit 1 — Preserve fresh-read errors and report uncertain thresholds

#### 1. Check synchronous read access before readiness

Trace `_refreshReadinessEvidence()`, `conversionReady(bool&)`,
`readFreshBlocking()` and the tracked wrappers. For otherwise valid calls,
apply this precedence before cached readiness, conversion or retry gates,
GPIO hints, one-shot startup and blocking waits.

| State | Required result |
| --- | --- |
| Uninitialized, including pending attach | `NOT_INITIALIZED` |
| Initialized and offline, including an active reset job | `OFFLINE` for normal callers |
| Initialized and online with an active poll job | `BUSY` for non-owner synchronous calls |
| Available but no fresh evidence | Preserve ordinary not-ready semantics |

- Exercise `readSample()`, `readBurst()`, `readSampleSlot(0)`,
  `tryReadFreshSample()`, `tryReadSample()`, `conversionReady(bool&)`,
  `readFreshBlocking()` and their sample/lux delegates. Set `ready` and
  `didRead` false on rejection. Keep the bool-only overload's false result.
  Leave latest reads and FIFO history slots 1–3 outside freshness gating.
- Use continuous mode at 100 ms. Latch offline with `offlineThreshold=1` and
  a failed `readFlags()`. Separately start a read job while healthy. Test the
  initial closed gate, a retry interval after a miss, an open gate and cached
  evidence. Include a 2 ms blocking timeout with 1 ms yields and a zero
  timeout. A blocked caller must return immediately without I2C, GPIO probes,
  yielding, consuming evidence, changing caches, health or poll ownership.
- Verify the owner can still finish within its callback budget. Preserve
  explicit reset/recovery access and validation errors. Distinguish poll
  contention from an already pending one-shot that a blocking caller can
  legitimately await. Keep `OK` with `didRead=false` for a healthy pending
  read and data-bearing `CRC_ERROR` for a frame warning.

#### 2. Mark a possibly changed first threshold write dirty

Cover both `setThresholds()` and `enableThresholdInterrupt()`. The latter
stages new thresholds before calling `_applyConfig()`. Preserve the previous
desired configuration by value. Stop on the first failure and return its
original code, detail and static message. Do not retry or write a rollback.

- Add a fake write mode that **stores** the selected low register `0x08`
  and then returns `I2C_TIMEOUT`. Keep pre-store failure injection available.
  Start at low 0, request `{0,1}` and `{0,2}` on SOT-5X3. Require one attempted
  write, hardware low 1, high unchanged, cached low 0, dirty true and the
  original timeout as first cause in both getters and `getSettings()`.
  Inspect fake registers directly. `getThresholds()` refreshes the cache.
- Repeat for `setThresholdsLux(1,2)` and `enableThresholdInterruptLux(1,2)`
  from low 0 on SOT-5X3. Expect hardware low 9 and cached low 0. For
  `restoreDefaultThresholds()` start at low 1 and expect hardware low 0
  and cached low 1. Start both interrupt cases with `IntConfig::EVERY_CONVERSION`
  so that restoration of the previous interrupt settings is observable.
- Base uncertainty on the callback contract and whether a value may change.
  Treat timeout, generic I2C error, bus error and uncertain data-phase NACK
  conservatively. With no preceding writes, a definite `I2C_NACK_ADDR` counts
  as a bus failure and leaves a clean configuration clean. Local refusal,
  adapter validation errors, `BUSY` and `OFFLINE` before any write leave
  health and dirty state unchanged. A second-write address NACK after a
  successful low change must still mark the partial update dirty.
- Revisit `assertApplyConfigFailureDirtyState(1, false)`. A generic
  `I2C_ERROR` gives the driver no guarantee about delivery even when the fake
  fails before storing. Explain any corrected assertion and retain a definite
  non-delivery control. Check later-write failures, unchanged low replay by
  synchronous and staged measurement setters, attach and reset separately.
  Do not mark every failed first write dirty indiscriminately.
- Count each eligible tracked outcome once while initialized. Validation
  and precondition failures stay health-neutral. Preserve the first dirty
  reason across unrelated reads, later failures and bus-silent rebinding.
  Verify successful full reapplication restores hardware and clears dirty state.
  Preserve the documented explicit `unbind()` behavior and raw-write provenance.

### Commit 2 — Prevent duplicate delivery across power-down and failed recovery

Use a shared test setup for cases 3 and 4. In continuous mode at 100 ms,
seed CRC-valid samples with counters 0 then 1 and mantissas 320 then 321.
Advance one period and set ready for each sample. Accept the first via FLAGS
and the second via the counter. Verify `FLAGS=0x0004` remains set after the
second read. Freeze the result and prevent automatic completion during the
duplicate check. Test beyond the next timing and retry gates as well as
immediately, so a delay alone cannot pass the test.

#### 3. Handle either ready-flag lifetime across power-down

- Check [TI SBOS993A](../reference/OPT4001_datasheet.pdf), §8.4.1 and
  §8.6.1.13, Figure 8-36. A read or nonzero write to `0x0C` clears ready.
  The effect of writing `0x0A` on this bit is unresolved. Keep the existing
  fake behavior by default and add a switch to retain ready on configuration
  writes. Run the same tests under both models.
- Separate trusted duplicate history from transient readiness, conversion
  ownership and publication caches. Inspect `_clearRuntimeState()`,
  `_finishApplyConfig()` and all their callers. Preserve valid counter evidence
  across compatible same-device changes. Cover `powerDown()`,
  `setMode(POWER_DOWN)`, synchronous and staged measurement reconfiguration
  and the `writeConfiguration()` control. Keep `powerDown()` at one tracked
  write, with no mode change on failure. Avoid extra destructive FLAGS reads
  that could also consume threshold events.
- Require `MEASUREMENT_NOT_READY` or `OK` with `didRead=false` for the old
  valid result, including after explicit FLAGS capture. No new publication or
  timestamp refresh. Advance past the retry gate, then deliver counter 2
  exactly once. For the simulated SOT-5X3 external trigger, configure
  `IntDirection::PIN_INPUT` before collecting the baseline samples.
  Preserve 15 → 0 wrap, conservative equal-counter
  rejection, invalid-CRC/exponent rules, repeatable `readLatestSample()`,
  idle poll rejection and the four-period FIFO-full poll gate.
- Verify that a simulated device reset or a new binding can accept its first valid
  conversion even if its counter equals the previous device's. Exercise
  synchronous and poll reset/reapply. Document the chosen successful recovery
  boundary after a possible external reset. Do not infer reset from a failed
  configuration attempt or permanently suppress fresh reads in power-down.

#### 4. Preserve duplicate protection when recovery fails

Use the **unmodified default flag model**, `offlineThreshold=3`, an online
driver and a clock above 100 ms. Set `bus.failWriteCall = bus.writeCalls + 1`.
Let the identity check succeed and the first low write fail before storing.
Assert no CONFIGURATION write occurred. `recover()` must report the original
failure and leave the initialized driver degraded. A subsequent fresh read
must reject counter 1 and accept counter 2 after the retry gate opens.

Inspect the premature runtime clear before `_applyConfig()`. Prefer deferring
destructive changes until successful application. Preserve new health, dirty
and burst-framing diagnostics on failure. Avoid restoring an entire driver
snapshot. Check failed ID reads, mismatch, later write failures, successful
recovery and reassertion of a pre-existing offline latch on failed recovery.

### Commit 3 — Honor the full blocking timeout range

#### 5. Expire even when elapsed time skips UINT32_MAX

In `readFreshBlocking()`, measure progress with successive unsigned 32-bit
clock deltas. Compare each delta against the remaining budget before
subtracting, or accumulate in a wider integer. Account for wrap between
observations. Avoid signed half-range comparisons, timeout clamps, extra
clock sources or iteration counts as elapsed time.

- Disable fake completion. Advance time by `1u << 30` ms per cooperative yield
  with `timeoutMs=UINT32_MAX`. Require `TIMEOUT` at the fourth advance, before
  another probe. Make the fake yield hook fail the test on the ninth yield
  even if no I2C callbacks run, so the old implementation cannot hang.
  Include a step from elapsed `UINT32_MAX - 1` across wrap by 2 ms.
- Cover continuous and one-shot waits, early success at maximum timeout,
  zero and short timeouts, ordinary wrap, a slow advancing clock and a
  stalled clock. Preserve the missing-clock error, 1,000,000 unchanged-clock
  guard, cooperative yielding, CRC/data and transport propagation, and
  outstanding one-shot state on timeout. State the assumption that successive
  observations are less than one full 32-bit clock period apart.

### Commit 4 — Finish Arduino watch sessions and reject HIL usage errors

#### 6. Finalize the last failed continuous watch attempt

Fix `handleWatch()` in `examples/01_basic_bringup_cli/main.cpp`. A failed
`conversionReady()` currently decrements and returns before completion.
Record and print the error, update cadence and consume one attempt. Skip
the sample read and reach normal `finishWatch(false)` exactly once at zero.

Extend `watch_source()` in `tools/test_cli_workflows.py` to inject
`I2C_TIMEOUT` at readiness. With one attempt left, require inactive state, zero samples,
one normal summary containing `fail=1`, no cancellation and no output or
polls on four further calls. Inspect captured output because finalization
resets counters. With two attempts, verify the first error leaves the session
active and the next scheduled success produces one combined summary.
An ordinary pending result consumes no attempt. Preserve the 5 ms retry
gate, ready cadence, one-shot handling and explicit stop.

#### 7. Make usage diagnostics fail the HIL command

In `tools/hil_opt4001_runner.py`, correct the trailing word boundary after
`Usage:` in `FAIL_PATTERNS`. Match a diagnostic line case-insensitively with
optional leading whitespace, an optional serial prompt `> ` and an optional
`[W]` prefix, in that order. Handle multiline responses after existing ANSI
stripping. Failure must outrank success tokens, warnings and strict
expected-pattern checks.

Add a case to `parser_self_test()` and regressions in
`tools/test_hil_opt4001_runner_parser.py`. Require `FAIL` in default and
strict modes for plain `Usage: watch [count] [intervalMs]` with command
`watch xyz`, Arduino and IDF `[W] Usage:` output, mixed case, colored tags
and `> [W] Usage: read [force] [N]`. Test a preceding `Status: OK` line and,
separately, a preceding `Status: CRC_ERROR` line. Keep ordinary help, settings and
`Memory usage: 20%` free of false failures. Retain existing `WARN`,
`UNKNOWN` and uppercase status behavior.

## Self-audit, verification and delivery

1. For each chunk, review the actual diff, update affected Doxygen,
   `docs/integration/driver-contracts.md`, README and `CHANGELOG.md` under
   Unreleased as appropriate. Preserve the dated evidence. No version bump,
   release, tag, workflow changes or manual edits to generated files.
   Run focused tests and `git diff --check`. Stage only owned hunks, inspect
   `git diff --cached` and `git diff --cached --check`, then commit and push
   each completed chunk according to AGENTS.md. No force pushes.
2. Audit your cumulative changes with `git diff <starting-sha>..HEAD` and
   `git diff --check <starting-sha>..HEAD`. Inspect pending changes separately.
   Rotate the subagents into read-only review of work they did not author.
   Have Diagnostics challenge error precedence, dirty causes and clock
   arithmetic, Freshness check reset boundaries, stale evidence and poll
   budgets, and Driver contracts verify diagnostic output, test registration
   and documentation.
   Require a reproducer or source trace for each objection. Resolve valid
   objections, rerun affected tests and recheck the final diff yourself.
   Record the failure before each fix and the passing result afterward.
   For case 3, distinguish the two flag models in the results. For any
   upstream fix, record the passing baseline and trace the code that
   already satisfies the case.
   If needed, use an isolated temporary source copy for a targeted mutation.
   Never revert shared files to conduct a mutation test.
3. Run the complete local checks below from the repository root on Windows.
   Check every exit code. Use the current workflow equivalents on other hosts.

```powershell
python tools/check_core_timing_guard.py
python tools/check_ci_action_pins.py
python tools/check_cli_contract.py
python tools/check_idf_example_contract.py
python tools/check_version_header_contract.py
python scripts/generate_version.py check
python tools/check_clean_consumer_package.py
python tools/hil_opt4001_runner.py --parser-self-test
python -m unittest discover -s tools -p 'test_*.py'
.\scripts\pio.cmd test -e native
.\scripts\pio.cmd run -e native_core_no_arduino
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
$archive = Join-Path $env:TEMP ("OPT4001-" + [guid]::NewGuid() + ".tar.gz")
.\scripts\pio.cmd pkg pack . --output $archive
git diff --check
git status --short --branch
```

Run native ESP-IDF builds for `esp32s3` and `esp32s2` when available using
`idf.py -C examples/esp_idf/basic set-target <target> build`. Protect existing
local configurations. Verify generated files stayed unchanged and clean up
only artifacts you created. Record local toolchain blockers separately.

4. This is a cross-module behavior change. Reuse the push-triggered CI run
   for the final SHA. Use `gh run list --workflow ci.yml --commit <sha>` and
   verify `headSha` with `gh run view <run-id> --json headSha,status,conclusion,jobs,url`.
   Only if needed, dispatch `gh workflow run ci.yml --ref <current-branch>`
   and verify the resulting SHA. Use `gh run watch <run-id> --exit-status`
   and inspect the final jobs. Require native tests, library validation and
   both Arduino and both ESP-IDF builds to pass. Diagnose failures, fix
   their causes, push corrections and verify the new SHA. Never weaken a
   check, bypass a hook or claim a previous green run covers a later commit.
   Fetch and confirm `git rev-list --left-right --count 'HEAD...@{upstream}'`
   reports zero on both sides. Report any divergence or sync failure.
5. Return a seven-row report with the change, regression name, baseline
   behavior and final result for each case. Include review findings
   and resolutions, commit SHAs, local counts, exact CI link and status,
   synchronization, blockers and remaining risks. Keep the hardware question
   explicit. Host tests establish behavior under modeled inputs. No physical
   power-down, optical, INT, FIFO or bus-fault validation may be claimed
   without a captured device trace.
