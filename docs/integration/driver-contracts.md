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
  Zero switches the `OFFLINE` label off.
  A tracked success resets the consecutive count. During recovery, a successful
  ID read counts as a transfer success. An unexpected ID then counts as a
  separate device failure.
- `OFFLINE` is a label. No call is refused because of it, and the next good
  transfer leads back to `READY`. The application decides how often it tries.
  `recover()` verifies the device ID, reapplies the desired configuration and
  reads all four registers back.
- `softReset()`, `resetAndReapply()` and the staged reset job issue a
  bus-wide general call. A successful `softReset()` leaves the driver in
  `UNINIT`. Use a reset only if every device on the bus can tolerate it.
  If the reset may have arrived despite an error, all three paths return
  that error and the sensor state is lost, see the next section. Reset clears
  both result words to zero (TI SBOS993A §8.5.2.3, p. 23 and §§8.6.1.1–2, p. 26).
- `powerDown()` is the explicit error-reporting one-write shutdown. `end()`
  makes one power-down attempt if the driver is initialized, also in
  `OFFLINE`, ignores its result and moves to `UNINIT`. Use `unbind()` when the owner requires a bus-silent path.

## Lost Sensor State

The sensor state is lost after `invalidateDeviceState()`, after a general-call
reset with an uncertain result, if `recover()` cannot read its settings back,
and if a register word that the driver reads differs from the last settings.
One difference ends the trust in all settings. Then:

- The driver keeps the desired settings. It drops the cached samples, counter
  baseline, pending shot, readiness and burst framing, and sets
  `hardwareConfigDirty`.
- Starts, sample reads and readiness checks return `CONFIG_UNKNOWN` without I2C.
  `tick()` sends nothing. Readbacks, raw access, `probe()`, `powerDown()`,
  `setThresholds()`, `writeConfiguration()` with a stable mode and
  `writeIntConfiguration()` stay open and do not end this state.
- `recover()`, `resetAndReapply()`, every setter that writes all four registers
  and the matching poll jobs end it.

The comparison covers the words 0x08 to 0x0B of every typed and raw register
read. A running one-shot is no difference. After a raw write or a failed write
the settings are dirty already, and nothing is compared. So until the next full
apply a dark sample cannot be told from a restarted sensor. The readback itself
returns `OK` with the value of the sensor. These calls read such a word without
being asked for it:

- a readiness check of a pending one-shot (CONFIGURATION),
- a read of the newest sample that gave two zero words: darkness gives them, and
  so does a restarted sensor. The driver reads the first register whose setting
  differs from its reset value. If all settings equal the reset values, nothing
  can tell the two apart and no transfer is made. Read jobs count this transfer,
- the end of the wait in continuous mode, before `TIMEOUT`. A read job sends
  nothing after its limit, so call `readConfiguration()` after its `TIMEOUT`.

A restart between two one-shots stays unseen. The next trigger writes
CONFIGURATION, so the light is right, but thresholds and INT settings have their
reset values.

A plain failed write only marks the settings dirty and refuses no read. Each
sample holds its own exponent, so its lux value does not depend on a setting.

## SMBus Alert Response

`readAlertResponse()` reads one byte from address 0x0C through the optional
`Config::i2cRead` callback. TI SBOS993A §8.5.2.4: the sensor answers only with
`InterruptLatch::LATCHED`. It sends its address and FLAG_H as the last bit, and
lets INT go. FLAG_H and FLAG_L stay. If several devices answer, the lowest
address wins and the others keep the line low, so repeat the call until the line
is released. The answer proves nothing about this sensor, so health and settings
stay. `INVALID_CONFIG` means that the callback is missing.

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
Ages calculated from those stamps are not measured event ages. Supply time before synchronous work when event ages matter. Later
synchronous calls use the last observed caller time. Feed that clock regularly
when relying on timing gates. Pass the same clock domain to `sampleAgeMs()`.
The age query does not update the driver's clock.

All waits, limits and ages use one rule. A reading up to 60 s older than the
start counts as no time passed: the clock was adjusted, or a task handed over
an older value. Every other distance is time that passed, also beyond 25 and
35 days. `tick()` and `poll()` ignore a caller time up to 60 s older than the
newest one. Call the driver at least once in 49 days.

Before any time source is available, synchronous nonblocking readiness helpers
can still inspect hardware evidence, but cannot enforce conversion or retry
gates. Outside a pending one-shot, repeated `conversionReady()` calls may
consume clear-on-read FLAGS until a trusted counter exists. Provide `nowMs`, or
establish and regularly advance the caller clock, to bound that polling. Blocking
helpers require `Config::nowMs`. Each wait-loop observation subtracts the
time passed from the remaining budget or expires the wait before
another probe. This covers the full range through `UINT32_MAX` even if a
clock step skips the deadline. A separate guard reports `INVALID_CONFIG` if the clock
does not advance within 1,000,000 consecutive loop observations. That guard is
a broken-clock fail-safe, not a portable measure of elapsed time. The clock
must meet this progress contract; a cooperative hook that blocks for a scheduler
tick is recommended on the supported examples.

The driver reads the clock after the final configuration or trigger write,
after a readiness probe and after a sample transfer. The conversion gate,
retry interval and sample age start at those respective times. A successful
probe that finds no ready sample delays the next probe by
`max(1, conversionTimeMs / 16)` ms when a clock is available.
Poll read jobs have a limit of
`4 * getOneShotBudgetMs(ONE_SHOT_FORCED_AUTO) + 1000` milliseconds from their
first poll, including time spent awaiting owner scheduling. Each read job
checks the deadline before each transfer, even in a batch. A transfer already
in flight may finish late and count. The transport timeout still applies.
The same bound limits a confirmed one-shot. The first read after it returns
`TIMEOUT`, also if `tick()` found the end. Expiry gives up the wait without
claiming a result or cancelling the physical conversion. The sensor ignores a
trigger while it measures, so the next start first writes power-down and reads
CONFIGURATION. If the mode is not zero, it returns `BUSY` without a trigger. In continuous mode a read returns `TIMEOUT` if the
bound passed and 16 checks in a row found no new sample. One check proves
nothing, because the counter repeats after 16 conversions. Then the wait
starts again.

`tick()` sends at most one transfer. After a failed one it waits for the
retry interval, so a dead bus does not cost one transport timeout per loop.
Without a clock hook this pause starts with the next time handed over.

## Freshness And Samples

TI SBOS993A (revised December 2022), §8.4.1 and Figure 8-3, pp. 13–14,
and §8.6.1.11, p. 30, describe register triggers. The sensor ignores an
overlapping trigger. It clears CONFIGURATION bits 5:4 after the measurement.

For a pending driver one-shot, readiness checks read CONFIGURATION (0x0A)
after the time gate or a SOT-5X3 INT hint. A nonzero mode keeps the shot
pending. Zero after a confirmed trigger proves completion even if the
counter has wrapped. Neither a changed counter nor a ready flag identifies
this shot. This rule also applies to `tick()`, blocking reads and poll jobs.
Reading FLAGS still clears the hardware flags.

`startConversion()` and a typed one-shot `writeConfiguration()` return
`BUSY` while a confirmed shot is pending. A successful setter that reapplies
CONFIGURATION or a successful `powerDown()` gives up the pending result.
Read it first if it matters. Observing completion releases the shot before
frame retrieval. Cancelling a read job at that point can leave an unread
result. Starting a new shot discards that evidence.

If a failed trigger may have arrived, the shot is pending but unconfirmed.
The same rule applies if another CONFIGURATION write may have interrupted
it, and after a raw write of a one-shot mode. The next readiness check or trigger request reads
0x0A immediately. A nonzero mode confirms activity in the reported mode.
A new trigger returns `BUSY`. Zero ends the wait without proving a result.
Readiness is false, a read job ends with `MEASUREMENT_NOT_READY`, and a new
start can write its trigger at once. A failed mode read returns its error
and leaves the shot unresolved. A local refusal or address NACK on the
initial trigger creates no pending shot.

Continuous mode and power-down without a pending shot use FLAGS and the
counter. This includes external triggers on SOT-5X3. INT may prompt a
counter check. It cannot prove freshness.

- `readBurst()` synchronously returns the newest sample plus three FIFO
  history slots. Use `startReadBurst()` and `poll()` when a shared bus
  requires a callback budget.
- `readSampleSlot(0)` keeps fresh-current-sample semantics.
- `readSampleSlot(1..3)` reads FIFO shadow slots directly and does not require
  or consume a fresh-current-sample token.
- For continuous or external conversions, the first readiness probe after
  the gate uses FLAGS. Once a trusted counter exists, probes leave FLAGS
  untouched.
- `FLAGS` reads are clear-on-read. A readiness check of the driver keeps the
  overload and threshold bits it has seen. The next `readFlags()` or
  `readFlagsRaw()` adds them to the value of the register, and `clearFlags()`
  drops them. `readRegister16()` and `readRegisters()` return only the register.

Outside a pending shot or uncertain reset, typed and raw FLAGS reads preserve
a set ready bit. A subsequent read of cleared FLAGS keeps that evidence. A valid
frame with the last accepted counter is still rejected on this path.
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

In continuous mode "fresh" means "not read before". The first fresh sample
after a setter can still be one measured with the old settings. To be sure,
read and discard samples for one conversion time, or measure in power-down
with `startConversion()` after the setter. In one frame of `readBurst()` the
history slots can come from before a change in the same way.

A `recover()` that fails before its readback preserves the counter and cached
sample. A new binding,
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

When idle, `lastPollStatus()` and `poll()` report the most recent job status,
including a rejected start. During a job, a competing start returns `BUSY`
and leaves the active job's status unchanged.

While a poll job is active, `tick()` skips readiness I2C. Synchronous fresh
reads check initialization and poll ownership in that order before consulting
readiness or waiting. An unfinished attach returns `NOT_INITIALIZED` and any
other active job returns `BUSY`. `invalidateDeviceState()`,
`readAlertResponse()` and the start of another job check the job first.
A blocking read can still wait for an existing one-shot when no poll job owns
it.

Cancellation is bus-silent. If confirmed configuration or reset writes may
have reached hardware, cancellation marks `hardwareConfigDirty`; a cancelled
reset that reached the general-call write also leaves lifecycle `UNINIT`.

Both poll read jobs require confirmed hardware burst mode. Otherwise the
start call returns `INVALID_CONFIG`. In power-down, the driver also needs a
pending one-shot or captured readiness. An idle start returns
`MEASUREMENT_NOT_READY`. In continuous mode with `IntConfig::FIFO_FULL`,
`startReadBurst()` jobs wait four conversion periods after the final write
or last consumption, even with cached readiness or an INT hint
(SBOS993A Table 8-2, p. 16). Only time shows that the history is new, so this
wait lasts whole steps of `Config::clockStepMs` that cover four conversions,
plus one step. `writeIntConfiguration()` starts it too. Without a clock hook it starts with the next time handed to
`poll()` or `tick()`. An elapsed read-job deadline returns `TIMEOUT`
and releases `pollBusy()`.

## Burst Framing And Consistency

The framing decision follows the observed `I2C_BURST` bit from successful
INT-configuration writes/readbacks, including raw access, rather than merely
the requested `Config::burstMode`. An uncertain INT configuration write
or general-call reset invalidates the burst assumption. Synchronous reads
then use individual register transactions. Poll block jobs require readback
or reapplication before they can run.

The application must serialize register ownership. A readback that shows an
external change ends the trust in all settings. Use `recover()` to restore the
full desired configuration after an external reset or unexpected register
changes. The driver does not add a configuration read to every data transfer
or claim to exclude an asynchronous power fault during a transfer.

With burst disabled, a pair takes three reads in LSB/CRC, MSB, LSB/CRC
order. A history frame takes nine reads. The driver reads the newest LSB/CRC
word, newest MSB, three history pairs and newest LSB/CRC again. If the two
guard words differ, the driver returns `MEASUREMENT_NOT_READY` and preserves
output, cache, baseline and readiness. Retry once the window is stable.
Equal words cannot prove atomicity. A full counter wrap can escape detection
and CRCs can collide (SBOS993A §8.3.4 and Figure 8-14). With burst enabled
the data transfer still takes one transaction.

## Dirty Configuration

Multi-register configuration writes can partially reach hardware. The driver
tracks dirty hardware/cache state when a failure occurs after a partial write.
An uncertain `writeConfiguration()`, `writeIntConfiguration()` or `powerDown()`
also marks settings dirty. The desired settings stay unchanged. A timeout,
bus fault, generic I2C error or data NACK can follow delivery. Even the first
low threshold write can mark settings dirty in `begin()` or staged attach.
Only an initialized driver can treat the same low value as a replay.
Local refusal or an address NACK on the first write leaves a clean
configuration clean. An address NACK still counts as a transport failure.
On error the desired thresholds stay unchanged. Call `recover()` to reapply
them. `getThresholds()` only reads the sensor and never changes the desired
values.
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
- `luxToThreshold()` accepts the rounded maximum from `thresholdToLux({15, 4095})`.
  The limits are 15,028,716 lx for DTS and 10,734,797 lx for YMN. The next
  larger float returns `INVALID_PARAM` (SBOS993A §8.4.5, equations 6–10, p. 18).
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
