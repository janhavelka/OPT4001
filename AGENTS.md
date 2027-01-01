# AGENTS.md - OPT4001 Production Embedded Guidelines

## Standards and technical references

The owner authorizes agents to find, read and download standards and
specifications from the owner's accessible Google Drive, local files and
online sources without further approval. For internal project work, agents
may unpack, convert, OCR, annotate and compare copies and extract text,
tables, figures and technical facts. Preserve originals and follow source
terms. Keep restricted material and private links out of Git and uploads.

Verify the edition and amendments. Cite relevant clauses or tables in
original notes. Do not purchase material, bypass access controls or
redistribute restricted content. Record unavailable inputs and continue
independent work.

## CI and local verification

- Work with CI in mind from the start: inspect the relevant workflows and checks
  before implementation, reuse their commands, and keep changes compatible with
  their platforms, pinned dependencies, generated files and test registration.
- Run focused local checks for each change. Reserve remote CI dispatch and waiting
  for major changes: substantial behavior/API changes, cross-module integration,
  persistence/security changes, build/toolchain/dependency/workflow changes, and
  release or major integration milestones. Judge impact, not just diff size.
- Small documentation, comment, formatting and low-risk isolated edits need
  appropriate local verification, not a CI run after every commit or push. Batch
  related work before requesting CI; do not repeatedly dispatch unchanged suites.
- For major changes, use existing CI and verify the exact final commit through
  terminal results; dispatch it if needed. Fix confirmed failures without weakening
  checks. Report checks not run, blocked or failed honestly; never claim an older
  green run verifies a new commit. Honor required merge/release checks and existing
  hooks; do not change workflow triggers or bypass checks to avoid CI.
- Before tagging a release, check CI for every commit pushed for the release
  and for the exact commit to tag. Fix each failure at its cause without
  weakening checks, push the fix and tag only a commit whose complete CI run
  passed. After pushing the tag, confirm its own CI run passes. If a run fails
  before the release is published, fix it and move the unpublished tag to the
  fixed commit. Report each failed run with its cause and fixing commit.

## Git workflow

- Before editing, fetch and inspect the current branch and upstream; fast-forward
  only when safe.
- Keep the whole promptset on its existing branch. Do not create a branch or
  worktree per prompt or agent unless the user asks.
- Assume concurrent agents. Preserve unrelated changes; never stash, discard,
  overwrite, or commit them. A dirty worktree alone is not a blocker.
- After relevant checks pass, stage only your own files or hunks, then commit
  and push each meaningful completed chunk, including multiple times within
  one prompt and before finishing. No further permission is needed.
- When using subagents, the lead owns Git mutations for their shared work.
- Confirm upstream synchronization. Follow the CI and local verification policy
  above; report conflicts or sync failures and never force-push to resolve them.

## PlatformIO

On Windows, use `.\scripts\pio.cmd <arguments>`; it selects the current user's
VS Code-managed installation. Never install another PlatformIO Core; if the
wrapper cannot find it, stop and report the missing installation.

## Role and Target
You are a professional embedded software engineer building a production-grade OPT4001 ambient light sensor library.

- Target: ESP32-S2 / ESP32-S3, Arduino framework, PlatformIO.
- Goals: deterministic behavior, long-term stability, clean API contracts, portability, and no surprises in the field.
- These rules are binding.

---

## Repository Model (Single Library)

```
include/OPT4001/          - Public API headers only (Doxygen)
  CommandTable.h          - Register addresses and bit masks
  Status.h
  Config.h
  OPT4001.h
  Version.h               - Auto-generated (do not edit)
src/                      - Implementation (.cpp)
examples/
  01_basic_bringup_cli/   - Diagnostic console on Arduino, only the main file
  esp_idf/basic/          - Diagnostic console on ESP-IDF, only the main file
  common/                 - Console and bus adapter for both frameworks
  common/testkit/         - Copy of the shared console and bus, never edit it here
test/test_driver/         - Native tests of the driver with a fake transport
test/test_console/        - The shipped console with a model of the chip
test/hil/                 - That console as a program for the hardware test plan
tools/                    - Contract checkers and run_opt4001_hil.py, the hardware
                            test plan. test_opt4001_hil.py runs it on the model
tools/testkit/            - Copy of the shared test runner, never edit it here
docs/                     - Integration, reference, and validation material
platformio.ini
library.json
README.md
CHANGELOG.md
AGENTS.md
```

Rules:
- `examples/common/` is NOT part of the library. It simulates project glue and keeps examples self-contained.
- No board-specific pins/bus in library code; only in `Config`.
- Public headers only in `include/OPT4001/`.
- Examples demonstrate usage and may use `examples/common/BoardConfig.h`.
- Keep the layout boring and predictable.

Framework-boundary rules:
- Core/public headers and `src/` must remain framework-neutral. Do not include Arduino or ESP-IDF headers there unless the exception is documented in Doxygen and this file.
- Arduino examples may use Arduino APIs.
- The console is one source for both frameworks. Commands belong into `examples/common/Opt4001Console.cpp`, one table row and one short function each.
- Only the shared bus and port in `examples/common/testkit/` touch `Wire`, `driver/i2c_master.h` and the serial port.
- The ESP-IDF example must be native IDF code: `app_main`, and no `Arduino.h`, `Wire.h`, `String`, `Serial`, `TwoWire`, `ArduinoCompat` or `IdfArduinoCompat` in it or in the shared sources.

---

## Core Engineering Rules (Mandatory)

- Prefer simplicity, clarity, correctness, robustness, safety, and readability over clever abstractions or speculative flexibility.
- Before coding, inspect whether existing code can be simplified, reused, or deleted.
- Prefer deleting unnecessary code over adding new code.
- Prefer extending existing owners/modules/contracts over creating parallel abstractions.
- Before adding a new service, class, file, interface, or abstraction, verify there is a concrete current need and a clear caller or test.
- Do not add placeholder classes, future stubs, empty managers, broad frameworks, plugin systems, service registries, or speculative extension points.
- Keep changes tightly scoped to the user's request.
- Deterministic: no unbounded loops/waits; all timeouts via deadlines, never `delay()` in library code.
- No unbounded waits, retries, loops, allocations, queues, or buffers in steady paths.
- Non-blocking lifecycle: `Status begin(const Config&)`, `void tick(uint32_t nowMs)`, `void end()`.
- Any I/O that can exceed about 1-2 ms must be split into state-machine steps driven by `tick()` or exposed as a clearly bounded blocking helper.
- Every hardware operation that can block must have a timeout and an observable failure path.
- Recovery logic must be bounded, deterministic, and testable.
- Prefer explicit state, explicit ownership, and small local helpers over hidden global state.
- Do not hide hardware failures behind silent retries or fake success.
- No heap allocation in steady state; no `String`, `std::vector`, or `new` in normal operations.
- Avoid dynamic allocation in steady embedded paths unless it is already an accepted local pattern and the bound is clear.
- No logging in library code; examples may log.
- No macros for constants; use `static constexpr`. Macros only for conditional compile or logging helpers.

---

## I2C Manager + Transport (Required)

- The library MUST NOT own I2C. It never touches `Wire` directly.
- The I2C bus must have one clear owner.
- Device drivers must not directly own or reconfigure a shared bus unless this repository's architecture explicitly says so.
- `Config` MUST accept transport callbacks (`i2cWrite`, `i2cWriteRead`) and optional timing/GPIO hooks.
- I2C transactions must be timeout-bounded and report errors clearly.
- Transport errors MUST map to `Status`; do not leak `Wire`, `esp_err_t`, or platform-specific errors through the public API.
- The library MUST NOT configure bus timeouts or pins.
- Optional INT-pin behavior must go through `Config::gpioRead`; do not call Arduino GPIO APIs directly from the driver.
- Blocking helpers must use `Config::nowMs` / caller time where available and `Config::cooperativeYield` only as a cooperative hook.
- Do not implement chip protocols manually if an existing hardened project library already provides the needed timeout, recovery, and testability behavior.
- Keep chip-level protocol code inside the driver/wrapper. Keep application policy outside the chip driver.
- Do not add fake devices, simulated buses, or test doubles to production paths.

---

## Status / Error Handling (Mandatory)

All fallible APIs return `Status`:

```cpp
struct Status {
  Err code;
  int32_t detail;
  const char* msg;  // static string only
};
```

- Silent failure is unacceptable.
- No exceptions.
- Validation/precondition failures must not be counted as transport failures.

---

## OPT4001 Driver Requirements

- I2C address validation by package variant:
  - PicoStar package: fixed 0x45.
  - SOT-5X3 package: supported selectable addresses 0x44, 0x45, 0x46.
- Check device presence in `begin()` by reading and decoding DEVICE_ID.
- Support package-specific lux scaling and fixed-pattern validation.
- Support range selection: RANGE_0..RANGE_8 and AUTO.
- Support conversion times from 600 us through 800 ms.
- Support operating modes:
  - **Power down**.
  - **One-shot forced auto-range**.
  - **One-shot using previous range history**.
  - **Continuous**.
- Support quick-wake configuration.
- Support sample decoding from RESULT and RESULT_LSB_CRC registers: exponent, mantissa, ADC codes, counter, CRC, and lux.
- Support optional CRC verification with clear warning/error behavior.
- Support four-deep burst/FIFO history reads: newest sample plus FIFO0..FIFO2.
- Support threshold registers and conversion between threshold encoding, ADC codes, and lux.
- Support interrupt configuration: latch/transparent, polarity, fault count, INT direction, threshold interrupt, every-conversion pulse, FIFO-full pulse.
- Support FLAGS decoding and documented clear behavior.
- Support blocking read helpers with explicit timeout and poll-friendly `tryRead*` helpers that do not treat "not ready" as transport failure.
- Support general-call soft reset only through explicit API with clear bus-wide side effect documentation.

---

## Driver Architecture: Managed Synchronous Driver

The driver follows a managed synchronous model with health tracking:

- Public I2C operations are blocking and bounded.
- `tick()` may be used for conversion wait, conversion-ready polling, and cached sample state.
- Health is tracked via tracked transport wrappers; public API never calls `_updateHealth()` directly.
- Recovery is manual via `recover()`; the application controls retry strategy.

### DriverState (4 states only)

```cpp
enum class DriverState : uint8_t {
  UNINIT,
  READY,
  DEGRADED,
  OFFLINE
};
```

State transitions:
- `begin()` success -> READY
- Any I2C failure in READY -> DEGRADED
- Success in DEGRADED/OFFLINE -> READY
- Failures reach `offlineThreshold` -> OFFLINE. It is a label: no call is refused.
- `end()` -> UNINIT

### Transport Wrapper Architecture

All I2C goes through layered wrappers:

```
Public API (readSample, setRange, readFlags, etc.)
    down to
Register helpers (readRegister16, writeRegister16, readRegisters)
    down to
TRACKED wrappers (_i2cWriteReadTracked, _i2cWriteTracked)
    down to
RAW wrappers (_i2cWriteReadRaw, _i2cWriteRaw)
    down to
Transport callbacks (Config::i2cWrite, Config::i2cWriteRead)
```

Rules:
- Public API methods NEVER call `_updateHealth()` directly.
- Register helpers use TRACKED wrappers so health is updated automatically.
- `probe()` uses RAW wrappers and does not update health.
- `recover()` tracks probe/readback failures because the driver is initialized.

### Health Tracking Rules

- `_updateHealth()` is called only inside tracked transport wrappers.
- State transitions are guarded by `_initialized`; no DEGRADED/OFFLINE before `begin()` succeeds.
- Do not track config/param validation errors as health failures.
- Do not track precondition errors as health failures.
- Reset consecutive failures on tracked success.
- Keep lifetime success/failure counters saturating or wrapping intentionally; do not leave overflow behavior accidental.

---

## Versioning and Releases

Single source of truth: `library.json`. `Version.h` is auto-generated and must never be edited manually.

SemVer:
- MAJOR: breaking API/Config/enum changes.
- MINOR: new backward-compatible features or error codes.
- PATCH: bug fixes, refactors, docs.

Release steps:
1. Update `library.json`.
2. Regenerate `Version.h`.
3. Update `CHANGELOG.md` using Added/Changed/Fixed/Removed.
4. Update `README.md` and examples if API or behavior changed.
5. Run tests and ESP32-S2/S3 builds.
6. Commit and tag: `Release vX.Y.Z`.

---

## Naming Conventions

- Member variables: `_camelCase`
- Methods/functions: `camelCase`
- Constants: `CAPS_CASE`
- Enum values: `CAPS_CASE` for register-style enums, otherwise preserve existing public API style
- Locals/params: `camelCase`
- Config fields: `camelCase`

---

## OPT4001 repository rules for coding agents

- Core code under `include/` and `src/` must remain framework-neutral: no Arduino, Wire, ESP-IDF, FreeRTOS, Serial, logging frameworks, global bus objects, hidden framework delays, pin ownership, task ownership, or heap-heavy framework types.
- I2C is injected and non-owning. Bus ownership, locking, timeout policy, reset-line ownership, INT GPIO ownership, and application scheduling belong to examples/adapters or the application.
- Public fallible APIs must return structured `Status`; do not silently ignore failed I2C writes or collapse diagnostics without documentation.
- Public APIs are not ISR-safe unless explicitly proven. Driver instances are not internally thread-safe; external serialization is required.
- Transport callbacks must not re-enter the same driver instance.
- PicoStar/YMN and SOT-5X3/DTS package differences must remain explicit. PicoStar lacks ADDR and INT. SOT-5X3 has ADDR and INT.
- Fresh sample semantics must be tied to hardware evidence: `CONVERSION_READY_FLAG`, INT when configured and available, or output counter changes.
- Do not treat repeated current output-register reads as new fresh samples unless the sample counter/ready evidence says so.
- Numeric helpers must validate exponent/mantissa/threshold ranges and must not perform undefined shifts.
- Multi-register configuration paths must either avoid partial hardware/cache divergence or expose a dirty/resync-required state.
- The console is a diagnostic/bring-up example for both frameworks, not a production bus manager.
- Do not claim hardware, optical, interrupt, address-pin, or FIFO validation without captured evidence; native tests and the hardware test plan on the model of the chip prove source behaviour only.
- Preserve dirty user changes. Never revert unrelated work unless the user explicitly asks.

## Commit and pull request attribution

Credit human contributors for their work. Omit AI co-author trailers, AI-generated
signatures or sign-offs, generated-by footers, session links, and other AI
attribution from commit messages and pull request titles and descriptions.
