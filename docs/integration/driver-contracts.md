# Driver Contracts

This document keeps the durable driver and application-integration contracts in
one place. Per-method contracts live as Doxygen comments in
`include/OPT4001/OPT4001.h`.

## Lifecycle And Health

- `bind(const Config&)` validates and caches configuration without touching I2C.
  `unbind()` releases the transport and runtime state without touching I2C.
- `startAttach()` plus `poll(nowMs, 1)` performs the identity read and four
  configuration writes with at most one transport callback per owner poll.
- `begin(const Config&)` validates configuration, probes `DEVICE_ID`, then
  applies cached configuration synchronously for compatibility.
- Invalid input to `bind()` or `begin()` drops the old binding and resets
  cached configuration and runtime state. An invalid setter argument leaves
  the current configuration intact.
- Probe or apply failures after a valid config leave the normalized config
  cached for diagnostics and later `probe()`, while the lifecycle remains
  `UNINIT`.
- All public tracked I2C goes through the tracked wrappers. Validation and
  precondition failures do not update health.
- While initialized, a tracked bus failure counts toward `offlineThreshold`.
  The state is `DEGRADED` below the threshold and `OFFLINE` at the threshold.
  A tracked success resets the consecutive count. During recovery, a successful
  ID read counts as a transfer success. An unexpected ID then counts as a
  separate device failure.
- In `OFFLINE`, normal I2C calls are blocked. Raw `probe()`, manual
  `recover()` and explicit reset paths can still access the bus.
  `recover()` verifies the device ID and reapplies the desired configuration.
  A failed recovery that began offline preserves the offline latch.
- `softReset()`, `resetAndReapply()` and the staged reset job issue a
  bus-wide general call. A successful `softReset()` leaves the driver in
  `UNINIT`. Use a reset only if every device on the bus can tolerate it.
- `powerDown()` is the explicit error-reporting one-write shutdown. `end()`
  intentionally retains its older best-effort raw power-down attempt and then
  moves to `UNINIT`. Use `unbind()` when the owner requires a bus-silent path.

## Transport Status

`probe()` uses raw transport and does not update health. Transport errors remain
specific when the adapter can distinguish them:

- `I2C_NACK_ADDR`
- `I2C_NACK_DATA`
- `I2C_TIMEOUT`
- `I2C_BUS`
- `I2C_ERROR`

`probe()`, attach, `begin()` and `recover()` reject a mismatched `DEVICE_ID`
with `DEVICE_ID_MISMATCH`. A standalone `readDeviceId()` reports the read
status. Inspect `DeviceIdInfo::matchesExpected` to check the pattern.

`INVALID_CONFIG` and `INVALID_PARAM` indicate integration or validation
failures, including a missing adapter handle. An adapter may also refuse a
transfer locally with `BUSY` or `OFFLINE`. These refusals leave device health
and known hardware settings unchanged. Blocking reads return a refused start
immediately. They wait only when a conversion is pending.

Report bus faults with an `I2C_*` status. Use `I2C_NACK_ADDR` only for a
definite address-phase rejection and `I2C_ERROR` for a NACK of unknown phase.
A READY health snapshot does not override an explicit configuration error.

## Clock And Waits

When `Config::nowMs` is set, it is the authoritative clock for synchronous
operations, `tick()` and `poll()`. The latter two ignore their timestamp argument
for timing. Without the hook, the driver uses the last timestamp supplied to
`tick()`/`poll()`. Their first observation establishes the epoch and rebases an
in-flight conversion's start to delay its timing gate conservatively. Cached
sample and health timestamps are not rebased: a pre-clock zero stamp means the
event time is unknown, not that the event occurred at the first observation.
Unsigned age calculations from those stamps are not measured event ages and
can wrap. Supply time before synchronous work when event ages matter. Later
synchronous calls use the last observed caller time. Feed that clock regularly
when relying on timing gates. Pass the same clock domain to `sampleAgeMs()`.
The age query does not update the driver's clock.

Before any time source is available, synchronous nonblocking readiness helpers
can still inspect hardware evidence, but cannot enforce conversion or retry
gates. Repeated `conversionReady()` calls can therefore repeatedly consume
clear-on-read FLAGS until a trusted sample counter exists. Provide `nowMs`, or
establish and regularly advance the caller clock, to bound that polling. Blocking
helpers require `Config::nowMs`. Each wait-loop observation subtracts the
unsigned clock delta from the remaining budget or expires the wait before
another probe. This covers the full range through `UINT32_MAX` even if a
clock step skips the deadline. Successive observations must be less than
2^32 ms apart. A separate guard reports `INVALID_CONFIG` if the clock
does not advance within 1,000,000 consecutive loop observations. That guard is
a broken-clock fail-safe, not a portable measure of elapsed time. The clock
must meet this progress contract; a cooperative hook that blocks for a scheduler
tick is recommended on the supported examples.

With a clock, a successful probe that finds no ready sample delays the next
probe by `max(1, conversionTimeMs / 16)` ms without restarting the conversion.
Poll read jobs have a limit of
`4 * getOneShotBudgetMs(ONE_SHOT_FORCED_AUTO) + 1000` milliseconds from their
first poll, including time spent awaiting owner scheduling. A lost one-shot
completion is also abandoned after that bound when the driver services it or
tries to start another conversion. Abandonment releases software state without
cancelling a physical conversion. Each I2C callback remains bounded
by the transport timeout, so a wait deadline can be exceeded by an in-flight
transaction and scheduling delay.

## Freshness And Samples

- Fresh samples require hardware evidence: `CONVERSION_READY_FLAG` or output
  counter advance. A polled SOT-5X3 INT level is only a hint to check the counter,
  never proof that a conversion completed.
- `readBurst()` synchronously returns the newest sample plus three FIFO
  history slots. Use `startReadBurst()` and `poll()` when a shared bus
  requires a callback budget.
- `readSampleSlot(0)` keeps fresh-current-sample semantics.
- `readSampleSlot(1..3)` reads FIFO shadow slots directly and does not require
  or consume a fresh-current-sample token.
- After a valid freshness baseline exists, readiness probes use the counter and
  leave FLAGS untouched. Before that baseline exists, FLAGS supplies the initial
  completion evidence after the conversion gate.
- `FLAGS` reads are clear-on-read. Any API path that reads `FLAGS` can consume
  that latched hardware view.

Typed and raw FLAGS reads preserve an observed conversion-ready bit in software;
a subsequent read of cleared FLAGS does not erase that evidence. Valid samples
with the same counter as the last accepted fresh sample are still rejected.
With a trusted counter, a captured flag can prompt a frame read but cannot
end a pending one-shot on its own. The driver waits for a changed counter or
an accepted frame. Rejecting a duplicate leaves the one-shot pending.
The counter wraps every 16 conversions, so a complete missed wrap cannot be
distinguished from no new conversion while preserving latched FLAGS. An old
ready flag can also remain set after a counter-based read. Use
`readLatestSample()` when freshness cannot be established, and sample faster
than a full counter wrap when every conversion matters.

Power-down and same-device reconfiguration preserve the last trusted counter
even when they clear the published sample and transient readiness. A later
conversion with a changed counter can still be read, including after an
external trigger. [TI SBOS993A](https://www.ti.com/lit/ds/symlink/opt4001.pdf),
§8.4.1 and §8.6.1.13, Figure 8-36, specify clearing ready on a read or a
nonzero write to FLAGS. They leave retention across a CONFIGURATION write
unspecified. The driver needs no additional FLAGS read in either case.

A failed `recover()` preserves the counter and cached sample. A new binding,
reset or successful recovery starts a new sequence so the first conversion
after a possible external reset can reuse the previous counter. If no reset
occurred, a retained flag and result can therefore repeat across successful
recovery. Reserve `recover()` for resynchronization.

## Poll-Chunked Jobs

Shared-bus owners can use:

- `bind()` / `startAttach()`
- `startReadSample()`
- `startReadBurst()`
- `startConfigureMeasurement(...)`
- `startResetAndReapply()`
- `poll(uint32_t nowMs, uint8_t maxInstructions)`
- `pollBusy()`
- `lastPollStatus()`
- `getLastBurst(BurstFrame&)`
- `cancelPollJob()`

One 16-bit register read, one 16-bit register write, or one RESULT/FIFO block
read counts as one instruction. CRC checks, lux conversion, cache updates, state
transitions, and delay gates are CPU-only and do not count. `FLAGS` reads count
because they are side-effecting register reads.

Sole-owner integrations should keep the default budget of one callback per
owner poll. Larger budgets are bounded diagnostic batching and intentionally
allow multiple callbacks in one `poll()` call.

While a poll job is active, `tick()` skips readiness I2C. Synchronous fresh
reads check initialization, the offline latch and poll ownership in that
order before consulting readiness or waiting. An unfinished attach returns
`NOT_INITIALIZED`, an offline driver returns `OFFLINE` even during a reset
job, and an online driver with an active job returns `BUSY`. A blocking read
can still wait for an existing one-shot when no poll job owns it.

Cancellation is bus-silent. If confirmed configuration or reset writes may
have reached hardware, cancellation marks `hardwareConfigDirty`; a cancelled
reset that reached the general-call write also leaves lifecycle `UNINIT`.

Both poll read jobs require confirmed hardware burst mode. Otherwise the
start call returns `INVALID_CONFIG`. In power-down, the driver also needs a
pending one-shot or captured readiness. An idle start returns
`MEASUREMENT_NOT_READY`. In continuous mode with `IntConfig::FIFO_FULL`,
`startReadBurst()` jobs wait four conversion periods even with cached
readiness. An elapsed read-job deadline returns `TIMEOUT` and releases
`pollBusy()`.

## Burst Framing And Consistency

The framing decision follows the observed `I2C_BURST` bit from successful
INT-configuration writes/readbacks, including raw access, rather than merely
the requested `Config::burstMode`. An uncertain INT configuration write
or general-call reset invalidates the burst assumption. Synchronous reads
then use individual register transactions. Poll block jobs require readback
or reapplication before they can run.

The application must serialize register ownership. After external changes,
`readIntConfiguration()` refreshes only the observed framing bit.
Use `recover()` to restore the full desired configuration after an external
reset or unexpected register changes.
The driver does not add a redundant configuration read to every data transfer
or claim to exclude an asynchronous power fault during a transfer.

With burst disabled, `readBurst()` assembles eight register reads and checks the
newest counter once more. A detected shift returns `MEASUREMENT_NOT_READY` and
does not publish that frame as the cached burst. This bounded check cannot prove
an atomic snapshot: a full modulo-16 wrap or a torn register pair can escape it,
and a CRC check is not collision-free. Keep CRC verification enabled and choose
bus speed/conversion cadence appropriate to the transfer duration. Inspect each
slot's `crcValid` when a CRC warning is returned.

## Dirty Configuration

Multi-register configuration writes can partially reach hardware. The driver
tracks dirty hardware/cache state when a failure occurs after a partial write.
This includes uncertain delivery of a changed first low threshold on either
threshold-setting path. A timeout, bus fault, generic I2C error or data NACK
can leave the sensor changed. Replaying the same low value, refusing a write
locally or receiving an address NACK on the first write leaves a clean
configuration clean. An address NACK still counts as a transport failure.
On error the desired thresholds stay unchanged. Call `recover()` to reapply
them before using `getThresholds()`, which replaces them with hardware values.
Successful raw writes to configuration, INT configuration or thresholds also
mark the settings dirty. Dirty state survives register reads and bus-silent
rebinding. A successful full configuration application during `begin()`,
attach or recovery clears it. `unbind()` releases the diagnostic state along
with the binding.

`getSettings(SettingsSnapshot&)` is cache-only and must not perform I2C. The
snapshot exposes `hardwareConfigDirty` and `hardwareConfigDirtyError`, matching
the direct diagnostics `hardwareConfigDirty()` and
`hardwareConfigDirtyError()`, so callers can see the root status that first made
configuration uncertain. When the dirty flag is set, an `OK` reason identifies
a successful raw register write. A clean configuration also returns `OK` for
the reason.

## Numeric And CRC Policy

- Numeric helpers validate exponent, mantissa, range, and threshold fields
  before shifting.
- Lux and threshold helpers use wider intermediates where required.
- Full-scale helpers return rounded nominal datasheet values, not exact numeric
  saturation bounds. Convert the maximum mantissa/exponent when an exact bound
  is needed. Invalid conversion-time helpers return zero as a sentinel; public
  configuration APIs reject invalid enums before applying them.
- CRC verification can return `CRC_ERROR` while still preserving decoded sample
  fields.
- An unsupported sample exponent also returns `CRC_ERROR`, even when
  `verifyCrc` is false or the CRC nibble matches. Raw fields and the actual CRC
  result remain available; ADC codes are zero and lux is NaN because numeric
  conversion is invalid. Fresh reads consume the evidence under the same
  data-bearing error contract. Public numeric helpers still return
  `INVALID_PARAM` for invalid caller arguments.
- Burst reads decode all four slots after transfer success and preserve per-slot
  CRC fields while returning aggregate CRC status.
- Samples with an invalid exponent or CRC remain data-bearing but do not veto
  captured readiness or change the last trusted freshness counter, including
  when CRC error reporting is disabled. A later valid read may deliver the same
  conversion again. `crcValid` reports the checksum comparison independently of
  exponent validity.
