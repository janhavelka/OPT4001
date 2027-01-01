/// @file OPT4001.h
/// @brief Main driver class for OPT4001.
#pragma once

#include <cstddef>
#include <cstdint>

#include "OPT4001/CommandTable.h"
#include "OPT4001/Config.h"
#include "OPT4001/Status.h"
#include "OPT4001/Version.h"

namespace OPT4001 {

/// Driver state for health monitoring.
enum class DriverState : uint8_t {
  UNINIT,   ///< No active device, including a pending attach.
  READY,    ///< Driver is initialized and has no consecutive I2C failures.
  DEGRADED, ///< Driver is initialized with failures below the offline threshold.
  OFFLINE   ///< Consecutive I2C failures reached the threshold. A label, no call is refused.
};

/// Return a stable library-owned name for a driver state.
/// @param state Driver state to describe.
/// @return Static storage; invalid enum values return `"UNKNOWN"`.
constexpr const char* driverStateName(DriverState state) {
  switch (state) {
    case DriverState::UNINIT: return "UNINIT";
    case DriverState::READY: return "READY";
    case DriverState::DEGRADED: return "DEGRADED";
    case DriverState::OFFLINE: return "OFFLINE";
  }
  return "UNKNOWN";
}

/// Cross-library alias for `driverStateName()`.
/// @param state Driver state to describe.
/// @return Static storage; invalid enum values return `"UNKNOWN"`.
constexpr const char* toString(DriverState state) { return driverStateName(state); }

/// Decoded measurement sample from RESULT/FIFO registers.
struct Sample {
  uint16_t resultReg = 0;
  uint16_t resultLsbCrcReg = 0;
  /// Result exponent from `RESULT[15:12]`. Valid decoded samples use 0..8.
  uint8_t exponent = 0;
  /// 20-bit result mantissa assembled from `RESULT[11:0]` and `RESULT_LSB[15:8]`.
  uint32_t mantissa = 0;
  /// Linear ADC codes (`mantissa << exponent`) after bounds validation.
  uint32_t adcCodes = 0;
  /// The 4-bit counter wraps modulo 16. A change can predate a pending shot.
  uint8_t counter = 0;
  /// Received 4-bit CRC nibble from `RESULT_LSB_CRC[3:0]`.
  uint8_t crc = 0;
  /// True when the received CRC matches the datasheet XOR equations.
  bool crcValid = false;
  /// Lux scaled by package variant from validated ADC codes.
  float lux = 0.0f;
};

/// Four-deep burst frame ordered newest to oldest within the history window.
/// After power-up or a reset the slots hold zeros until four measurements have
/// ended. Such a slot reads as a valid 0 lux sample with counter 0. The counter
/// cannot always tell it from a dark one, so count the measurements since then.
///
/// `newest` maps to RESULT registers 0x00/0x01. `fifo0`, `fifo1`, and `fifo2`
/// map to FIFO shadow pairs 0x02/0x03, 0x04/0x05, and 0x06/0x07. Each `Sample`
/// carries its own received CRC nibble and `crcValid` flag; burst APIs return an
/// aggregate status for the frame.
struct BurstFrame {
  Sample newest;
  Sample fifo0;
  Sample fifo1;
  Sample fifo2;
};

/// Decoded FLAGS register.
struct Flags {
  uint16_t raw = 0;
  bool overload = false;
  bool conversionReady = false;
  bool highThreshold = false;
  bool lowThreshold = false;
};

/// Decoded device identification register.
struct DeviceIdInfo {
  /// Raw register 0x11 value.
  uint16_t raw = 0;
  /// DIDH bits [11:0], expected `cmd::DIDH_EXPECTED`.
  uint16_t didh = 0;
  /// DIDL bits [13:12], expected `cmd::DIDL_EXPECTED`.
  uint8_t didl = 0;
  /// True when fixed/reserved bits [15:14] are clear.
  bool reservedBitsClear = true;
  /// True only when fixed bits, DIDL, and DIDH all match the OPT4001 pattern.
  bool matchesExpected = false;
};

/// Decoded CONFIGURATION register fields.
struct ConfigurationInfo {
  uint16_t raw = 0;
  bool quickWake = false;
  bool reservedBitSet = false;
  Range range = Range::AUTO;
  ConversionTime conversionTime = ConversionTime::MS_100;
  Mode mode = Mode::POWER_DOWN;
  InterruptLatch interruptLatch = InterruptLatch::LATCHED;
  InterruptPolarity interruptPolarity = InterruptPolarity::ACTIVE_LOW;
  FaultCount faultCount = FaultCount::FAULTS_1;
  bool valid = true;
};

/// Decoded INT_CONFIGURATION register fields.
struct IntConfigurationInfo {
  uint16_t raw = 0;
  bool fixedPatternValid = false;
  bool reservedBitSet = false;
  IntDirection intDirection = IntDirection::PIN_OUTPUT;
  IntConfig intConfig = IntConfig::THRESHOLD;
  bool burstMode = true;
  bool valid = true;
};

/// Snapshot of cached configuration and runtime state without I2C access.
///
/// This is the driver's cache, not a live hardware readback. After raw register
/// writes, external resets, brownout, or partial multi-register failures, treat
/// the hardware/cache relation as dirty until `recover()` or `resetAndReapply()`
/// re-applies configuration and any required registers are read back.
struct SettingsSnapshot {
  bool initialized = false;
  DriverState state = DriverState::UNINIT;
  PackageVariant packageVariant = PackageVariant::SOT_5X3;
  uint8_t i2cAddress = cmd::I2C_ADDR_DEFAULT;
  uint32_t i2cTimeoutMs = 0;
  uint8_t offlineThreshold = 0;
  bool verifyCrc = true;
  bool hasNowMsHook = false;
  bool hasGpioReadHook = false;
  bool hasCooperativeYieldHook = false;
  int intPin = -1;
  bool quickWake = false;
  Range range = Range::AUTO;
  ConversionTime conversionTime = ConversionTime::MS_100;
  Mode mode = Mode::POWER_DOWN;
  Mode pendingMode = Mode::POWER_DOWN;
  InterruptLatch interruptLatch = InterruptLatch::LATCHED;
  InterruptPolarity interruptPolarity = InterruptPolarity::ACTIVE_LOW;
  FaultCount faultCount = FaultCount::FAULTS_1;
  IntDirection intDirection = IntDirection::PIN_OUTPUT;
  IntConfig intConfig = IntConfig::THRESHOLD;
  bool burstMode = true;
  Threshold lowThreshold{};
  Threshold highThreshold{0x0B, 0x0FFF};
  bool sampleAvailable = false;  ///< Same readiness evidence as conversionReady.
  bool hasSample = false;
  bool lastSampleValid = false;
  bool conversionStarted = false;
  bool conversionReady = false;
  uint32_t conversionStartMs = 0;
  uint32_t sampleTimestampMs = 0;
  uint8_t lastCounter = 0;
  uint32_t lastAdcCodes = 0;
  float lastLux = 0.0f;
  /// True when hardware may differ from the desired settings. This includes
  /// uncertain single writes, partial updates, raw writes and reset errors.
  /// A successful full configuration application clears it.
  bool hardwareConfigDirty = false;
  /// Original status that first marked `hardwareConfigDirty`; `OK` means an
  /// intentional successful raw register write made the cache relationship
  /// uncertain.
  Status hardwareConfigDirtyError = Status::Ok();
  /// A validated callback/configuration set is cached. Appended to preserve the
  /// positional meaning of existing aggregate initializers.
  bool bound = false;
};

/// Answer to one SMBus alert response read.
struct AlertResponse {
  uint8_t address = 0;              ///< 7-bit address of the device that answered.
  bool aboveHighThreshold = false;  ///< Last bit of the answer. An OPT4001 sends FLAG_H.
};

/// OPT4001 driver class.
///
/// Public methods are not internally synchronized and are not ISR-safe. Use one
/// task/context per instance or protect the instance and the application-owned
/// I2C transport with external serialization. Transport callbacks must not
/// re-enter the same driver instance.
///
/// Normal tracked I2C requires successful begin() or completion of the
/// attach job. In UNINIT these operations return Err::NOT_INITIALIZED.
/// OFFLINE is a label for the application: the driver refuses no call in it.
///
/// Times: a reading up to 60 s older than the start of a wait counts as no time
/// passed. Look at a running wait at least once in 49.7 days minus 60 s, later
/// the 32-bit time repeats. A call without its own time limit takes at most its
/// number of transfers times Config::i2cTimeoutMs, plus the time by which the
/// adapter can pass that limit: recover() 9 transfers, begin() and
/// resetAndReapply() 5, a setter of a CONFIGURATION or INT field 4,
/// setThresholds() and getThresholds() 2, readSample() and readBurst() 3,
/// without burst mode 5 and 11. readRegisters() needs one per register without
/// burst mode.
///
/// Settings of the sensor: every read of a threshold, CONFIGURATION or INT
/// register is compared with the last settings. One difference ends the trust in
/// all of them, as after invalidateDeviceState(). Such a read happens in
/// recover(), in the readbacks, while a one-shot runs, after an all-zero result
/// (also the value of a restarted sensor) and before TIMEOUT in continuous mode.
/// A restart between two one-shots stays unseen: the trigger writes
/// CONFIGURATION, so the light is right, but thresholds and INT settings have
/// their reset values. If you need them, compare getThresholds() now and then.
/// Settings that equal the reset values cannot show a restart. Then a restart
/// during a measurement can give one false result of 0 lux.
///
/// Calls that write to the chip. All registers are volatile: there is no wear,
/// no write limit and no permanent function. A power cycle restores the reset
/// values. A failed write has an unknown effect, see hardwareConfigDirty().
/// Every other public call writes nothing, but each read of FLAGS clears it.
///
/// | Call | Writes | Undo |
/// | --- | --- | --- |
/// | begin(), recover() | Both thresholds, INT configuration and CONFIGURATION | The same with other settings |
/// | startAttach() | Later by poll(): as begin() | As begin() |
/// | poll() | The writes of the active job, listed at its start call | See the start call |
/// | startReadSample(), startReadBurst() | Nothing, poll() only reads | Not needed |
/// | startConfigureMeasurement(), configureMeasurement() | All four registers with the new fields | The same call with the old values |
/// | setRange(), setConversionTime(), setMode(), setQuickWake() | All four registers | The same call with the old value |
/// | setInterruptLatch(), setInterruptPolarity(), setFaultCount() | All four registers | The same call with the old value |
/// | setIntDirection(), setIntConfig(), setBurstMode() | All four registers | The same call with the old value |
/// | enableThresholdInterrupt(), enableThresholdInterruptLux() | All four registers | setIntConfig(), setIntDirection(), setThresholds() |
/// | enableConversionReadyInterrupt(), enableFifoFullInterrupt() | All four registers | setIntConfig(), setIntDirection() |
/// | setThresholds(), setThresholdsLux(), restoreDefaultThresholds() | Both thresholds | setThresholds() with the old values |
/// | writeConfiguration(), writeConfig() | CONFIGURATION, also a one-shot trigger | The same call with the old value |
/// | writeIntConfiguration(), writeIntConfig() | INT configuration | The same call with the old value |
/// | startConversion() | CONFIGURATION with a one-shot mode | powerDown() gives the shot up |
/// | readBlocking(), readFreshBlocking(), readBlockingLux() | As startConversion(), nothing in continuous mode | As startConversion() |
/// | powerDown(), end() | CONFIGURATION with power-down | setMode(), or begin() after end() |
/// | clearConversionReadyFlag() | FLAGS, clears the ready flag | None, the next measurement sets it |
/// | writeRegister16(), writeRegister() | The given register, without checks | recover() |
/// | softReset() | Reset of every device on the bus that supports the general call | begin() for this chip, each other driver for its own |
/// | resetAndReapply(), startResetAndReapply() | As softReset(), then all four registers | Each other driver for its own chip |
class OPT4001 {
public:
  OPT4001() = default;
  OPT4001(const OPT4001&) = delete;
  OPT4001& operator=(const OPT4001&) = delete;
  OPT4001(OPT4001&&) = delete;
  OPT4001& operator=(OPT4001&&) = delete;

  // === Lifecycle ===
  /// Validate and cache transport/configuration without touching I2C. This is
  /// the preferred first step for an application-owned single-transfer poller.
  /// A successful bind leaves the driver uninitialized until `startAttach()`
  /// completes (or legacy synchronous `begin()` is used).
  /// Every call resets the previous binding/runtime, including on validation
  /// failure, which leaves default config and no transport callbacks. Existing
  /// dirty-hardware evidence persists until full reapply or unbind(). Passing
  /// getConfig() from this instance is supported; the input is copied first.
  Status bind(const Config& config);
  /// Release the cached transport/configuration and all runtime state without
  /// touching I2C. Unlike `end()`, this never attempts to power down hardware.
  void unbind();
  bool isBound() const { return _bound; }
  /// Initialize the driver, verify Device ID, and apply the supplied config.
  /// A failed apply leaves the driver in UNINIT. Even the first threshold
  /// write marks hardwareConfigDirty() if it may have reached the device.
  /// Retry after the bus is healthy. Validation failure resets the previous
  /// binding as documented by bind(). Normal tracked I2C remains unavailable
  /// until initialization succeeds.
  Status begin(const Config& config);
  /// Advance conversion timing/poll state. Elapsed time is only a poll gate;
  /// readiness is reported only after hardware evidence is observed. After the
  /// timing gate or an INT hint, tick() may check readiness by I2C.
  /// An unconfirmed trigger permits an immediate mode check. Polling updates
  /// health; poll errors are retained in health state rather than returned
  /// because `tick()` is void. After a failed transfer tick() waits
  /// max(1, conversionTimeMs / 16) ms before the next one. A one-shot that does
  /// not end within its limit is given up, and the next fresh read returns
  /// TIMEOUT once. No I2C is attempted while `UNINIT` or during a poll job.
  /// Without Config::nowMs a time up to 60 s older than the newest one is ignored.
  /// Config::nowMs is authoritative when configured. Otherwise tick()/poll()
  /// feed one caller clock: an in-flight conversion's start timestamp is
  /// rebased on its first observation, which only ever delays a timing gate.
  /// Supply current time before synchronous work and keep this clock
  /// progressing; until first observed, synchronous readiness relies on
  /// hardware without a time gate. A sample cached before that first
  /// observation keeps its pre-epoch stamp of 0. Its `sampleAgeMs()` then counts
  /// from that unknown epoch with unsigned wraparound; this is not a measured
  /// acquisition age. Rebasing would instead make an old sample look recent.
  void tick(uint32_t nowMs);
  /// Best-effort shutdown. Attempts a raw power-down write only when
  /// initialized, ignores that write status, then clears runtime state and moves
  /// the driver to `UNINIT`. The validated transport/configuration remains bound
  /// for a later `startAttach()`; call `unbind()` for a bus-silent full release.
  void end();

  /// Start a five-instruction attach job: one DEVICE_ID read followed by four
  /// configuration writes. `poll(nowMs)` defaults to at most one transport
  /// callback, allowing a sole bus-owner task to budget attachment precisely.
  /// Call `bind()` first. Completion moves the driver to READY. The first
  /// threshold write has the same dirty-state rules as begin().
  Status startAttach();

  /// Explicit, error-reporting power down. Performs one tracked CONFIGURATION
  /// write. Success gives up a pending one-shot result and keeps the trusted
  /// counter. Uncertain delivery keeps the desired mode, marks settings dirty
  /// and requires a mode check before crediting a pending conversion.
  Status powerDown();

  bool isInitialized() const { return _initialized; }
  const Config& getConfig() const { return _config; }

  // === Diagnostics (probe uses raw transport, recover uses tracked transport) ===
  /// Probe the currently cached transport/address using raw I2C without
  /// requiring a successful lifecycle and without updating health, runtime
  /// state, or driver state. Requires
  /// configured I2C callbacks in the cached config. A successful probe means the
  /// DEVICE_ID register pattern is exactly the expected OPT4001 value; it is not
  /// optical or measurement-path validation. Transport statuses are returned
  /// without being collapsed to `DEVICE_NOT_FOUND`; a successful I2C read with
  /// an unexpected ID returns `DEVICE_ID_MISMATCH`.
  Status probe();
  /// Attempt recovery using tracked Device ID readback and config re-apply.
  /// Transport failures and Device ID mismatches update health counters. Use
  /// this after CONFIG_UNKNOWN, OFFLINE or suspected dirty hardware/cache state
  /// from raw writes, partial multi-register application, brownout, or external
  /// reset. Writes the settings of the last successful call and reads all four
  /// registers back. Success clears dirty config state, returns to `READY` and
  /// starts a new counter sequence to support external resets. A failure before
  /// the readback preserves duplicate detection. If the readback fails or finds
  /// another value, the sensor state is lost as after invalidateDeviceState().
  /// FLAGS bits that a readiness check has cleared stay for the next readFlags().
  Status recover();
  /// Tell the driver that the sensor may have lost or changed its settings,
  /// without I2C. Call it after a power loss, brown-out or reset of the sensor,
  /// also after a general call reset by another bus user. Cached samples, a
  /// pending one-shot and the counter baseline are dropped. Starts and sample
  /// reads return CONFIG_UNKNOWN without I2C until recover(), resetAndReapply()
  /// or a setter that writes all four registers succeeds. Readbacks, raw access,
  /// probe() and powerDown() stay open. The desired settings stay.
  /// @return OK, NOT_INITIALIZED, or BUSY during a poll job: end or cancel it first.
  Status invalidateDeviceState();
  /// Perform the documented general-call reset (address 0x00, data 0x06).
  /// This is bus-wide and leaves the driver in
  /// `UNINIT` state on success. All reset paths return the transport error on
  /// uncertain delivery. They keep desired settings, mark them dirty and lose
  /// the sensor state as after invalidateDeviceState(). Call that on every other
  /// OPT4001 object of the bus and recover the other devices too.
  Status softReset();
  /// General-call reset followed by re-applying the cached configuration.
  /// See softReset() for uncertain delivery.
  Status resetAndReapply();
  /// Ask the bus which device holds its latched alert line, with an SMBus alert
  /// response (TI SBOS993A section 8.5.2.4). It needs Config::i2cRead,
  /// InterruptLatch::LATCHED and the threshold function of INT. The asserting
  /// device with the lowest address answers and releases its line, so the answer
  /// can come from another device than this one. Repeat it until the line is
  /// released. FLAGS, settings and conversions stay, and the transfer does not
  /// count in the health data. One transfer.
  /// @param[out] out The answer; unchanged on failure.
  /// @return OK; NOT_INITIALIZED; BUSY during a poll job; INVALID_CONFIG without
  ///         the callback; otherwise the callback status. No device answers when
  ///         no alert is latched. Only an adapter that can prove it reports
  ///         I2C_NACK_ADDR.
  Status readAlertResponse(AlertResponse& out);
  Status readDeviceId(uint16_t& value);
  Status readDeviceId(DeviceIdInfo& out);
  Status getSettings(SettingsSnapshot& out) const;
  /// True when hardware may differ from the desired configuration, including
  /// uncertain delivery of a reset, configuration or initial threshold write.
  /// Persists across reads and bind(). Full reapplication or unbind() clears it.
  bool hardwareConfigDirty() const { return _hardwareConfigDirty; }
  /// First status that marked `hardwareConfigDirty()`; `OK` means an intentional
  /// successful raw register write made the cache relationship uncertain.
  Status hardwareConfigDirtyError() const { return _hardwareConfigDirtyError; }

  // === Driver State ===
  DriverState state() const { return _driverState; }
  /// Alias for state() used by shared diagnostics.
  DriverState driverState() const { return state(); }
  bool isOnline() const {
    return _driverState == DriverState::READY ||
           _driverState == DriverState::DEGRADED;
  }

  // === Health Tracking ===
  /// Health tracking counts tracked transport outcomes after initialization and
  /// an explicit device-identity mismatch observed by `recover()`. Validation
  /// errors, precondition failures, and diagnostic `probe()` outcomes do not
  /// count. A tracked success resets consecutive failures and moves
  /// `DEGRADED`/`OFFLINE` back to `READY`. Lifetime counters saturate at
  /// `UINT32_MAX` and `consecutiveFailures()` saturates at `UINT8_MAX`;
  /// timestamps use `Config::nowMs` when available, otherwise the last
  /// tick()/poll() timestamp (0 before the first observation).
  /// A pre-observation health timestamp remains 0 after the clock is observed;
  /// it is not rebased because the event's actual time is unknown. Supply and
  /// advance the clock before tracked I/O when health ages must be meaningful.
  uint32_t lastOkMs() const { return _lastOkMs; }
  /// Time of the last tracked failure, in the same clock domain as lastOkMs().
  /// Pre-observation failures retain 0; the first clock observation does not
  /// invent a recent failure time. Also 0 when no failure has been recorded.
  uint32_t lastErrorMs() const { return _lastErrorMs; }
  Status lastError() const { return _lastError; }
  uint8_t consecutiveFailures() const { return _consecutiveFailures; }
  uint32_t totalFailures() const { return _totalFailures; }
  uint32_t totalSuccess() const { return _totalSuccess; }

  // === Measurement API ===
  /// Trigger a one-shot. A pending shot returns BUSY. If delivery was uncertain,
  /// first read CONFIGURATION. A nonzero mode confirms activity and returns BUSY.
  /// Zero allows a new trigger immediately. A read error leaves the shot unresolved.
  /// A confirmed wait expires after 4 * getOneShotBudgetMs(ONE_SHOT_FORCED_AUTO)
  /// + 1000 ms. Expiry neither proves completion nor cancels hardware. A fresh
  /// read reports the expiry once with TIMEOUT. The sensor ignores a trigger
  /// while it measures, so the next start first writes power-down and reads
  /// CONFIGURATION. It returns BUSY without a trigger if the mode is not zero.
  Status startConversion();
  Status startConversion(Mode mode);
  /// Run the active poll-chunked job for at most `maxInstructions` I2C
  /// instructions. One register read/write or one burst RESULT/FIFO block read
  /// counts as one instruction; CPU-only CRC/lux decode and delay gates do not.
  /// Returns `IN_PROGRESS` while the job is waiting, out of budget, or not yet
  /// ready. Use `pollBusy()` to distinguish an active job from idle state.
  /// Clock selection follows tick(). Read jobs return TIMEOUT after
  /// 4 * getOneShotBudgetMs(ONE_SHOT_FORCED_AUTO) + 1000 ms from first poll().
  /// A continuous mode that gives no new samples ends the same way. Read
  /// CONFIGURATION then: a restarted sensor is found by that read.
  /// The deadline is checked before each transfer. An in-flight transfer may
  /// finish late. Gates, retries and samples use time after the relevant I2C.
  /// A successful probe with no result delays retry by max(1, conversionTimeMs / 16) ms.
  Status poll(uint32_t nowMs, uint8_t maxInstructions = 1);
  /// @return true while a poll-chunked sample/config/reset job is active.
  bool pollBusy() const;
  /// Last poll or poll-job start status, including a rejected start while idle.
  /// An idle poll() returns this status. A competing start returns BUSY and
  /// leaves the active job's status unchanged.
  Status lastPollStatus() const { return _lastPollStatus; }
  /// Start a poll-chunked fresh newest-sample read. The job uses the burst
  /// RESULT/FIFO block path and caches `newest`; retrieve it with
  /// `getLastSample()`. Requires observed hardware burst mode. POWER_DOWN with
  /// no pending conversion or captured readiness returns MEASUREMENT_NOT_READY.
  Status startReadSample();
  /// Start a poll-chunked fresh RESULT/FIFO burst read. Requires
  /// observed hardware burst mode and an active conversion/captured readiness;
  /// retrieve the completed frame with `getLastBurst()`.
  Status startReadBurst();
  /// Return the most recent synchronous readBurst() or poll burst frame.
  /// Starting either poll read invalidates it; sample-only jobs do not refill it.
  Status getLastBurst(BurstFrame& out) const;
  /// Start a poll-chunked coherent measurement configuration write. The job
  /// applies the same four-register sequence as the synchronous configuration
  /// path but stops when `maxInstructions` is exhausted or a write fails.
  Status startConfigureMeasurement(Range range, ConversionTime time, Mode mode,
                                   bool quickWake = false);
  /// Start a poll-chunked general-call reset plus cached-configuration reapply.
  /// Each bus-wide reset or apply write costs one instruction. See softReset()
  /// for uncertain delivery.
  Status startResetAndReapply();
  /// Cancel an active poll-chunked job without touching I2C. Cancellation is
  /// idempotent when idle. If confirmed configuration/reset writes may have
  /// partially applied, the cache/hardware relationship is marked dirty.
  Status cancelPollJob();
  /// Status-returning fresh-readiness check.
  /// Synchronous fresh reads check initialization and poll ownership before
  /// consulting cached evidence or waiting. Rejection returns NOT_INITIALIZED
  /// or BUSY respectively and leaves ready false.
  /// A pending one-shot uses CONFIGURATION bits 5:4 after the gate or an INT
  /// hint. Only a confirmed trigger followed by mode zero proves completion.
  /// After uncertain delivery the first check is immediate. Zero then ends
  /// the wait without a result. A poll read job returns MEASUREMENT_NOT_READY.
  /// Without a pending shot the first probe uses clear-on-read FLAGS after
  /// the gate. Later counter probes preserve FLAGS. INT is only a hint.
  /// Returns CONFIG_UNKNOWN after the sensor state is lost, see
  /// invalidateDeviceState() and the class text.
  /// A wait has the limit of startConversion() and then returns TIMEOUT once. In
  /// continuous mode it counts from the last fresh sample or setting, and the
  /// driver must also have looked 16 times in a row without a new counter.
  /// Without any clock there is no limit.
  /// Without Config::nowMs and before the first tick()/poll() timestamp,
  /// conversion/retry timing gates are disabled; repeated checks may repeatedly
  /// read clear-on-read FLAGS. Supply and advance a clock to throttle probes.
  /// @param[out] ready True when evidence permits a frame read. A retained
  /// flag can still yield MEASUREMENT_NOT_READY if the frame is a duplicate.
  /// @return Status::Ok() with ready=false when no sample is ready; transport
  /// errors, TIMEOUT and CONFIG_UNKNOWN are returned
  Status conversionReady(bool& ready);
  /// Convenience readiness check with the same clock/FLAGS behavior as the
  /// Status-returning overload. Transport/poll errors are collapsed to false.
  bool conversionReady();
  /// Read the current RESULT registers without proving freshness. This returns
  /// the latest register contents and may return the same sample repeatedly.
  /// Callers that need newly completed conversions should use readSample(),
  /// tryReadFreshSample(), or readFreshBlocking().
  /// Two zero words stand there until the first measurement has ended.
  /// A split pair that changes during the read returns MEASUREMENT_NOT_READY.
  /// Invalid exponents always return CRC_ERROR, regardless of verifyCrc, with
  /// raw fields preserved, adcCodes = 0, and lux = NaN. crcValid still reports
  /// the received checksum comparison independently of exponent validity.
  Status readLatestSample(Sample& out);
  /// Read a fresh sample using conversionReady() evidence. One-shot completion
  /// proves freshness even if the 4-bit counter has wrapped. Without burst mode
  /// the driver reads LSB/CRC, MSB, then LSB/CRC. A mismatch returns
  /// MEASUREMENT_NOT_READY and preserves output, cache, counter and readiness.
  /// On `OK` or `CRC_ERROR`, readiness is cleared and the cache updates. Only a
  /// counter from a CRC-valid sample with a valid exponent updates the freshness
  /// baseline, even with CRC reporting disabled; the same conversion may be
  /// returned again after a frame warning. Every other status leaves `out` alone.
  /// Outside a confirmed one-shot, equal valid counters are rejected even
  /// with a ready flag. That flag can describe an already consumed result.
  /// This check survives same-device mode and configuration changes.
  /// Exactly 16 (or a multiple of 16) conversions between reads can alias;
  /// readLatestSample() is available when duplicate acceptance is intentional.
  /// Resolving the initial ready flag reads FLAGS. The next readFlags() still
  /// reports the overload and threshold flags that this read cleared, but a
  /// latched INT output has let go.
  Status readSample(Sample& out);
  /// Read a fresh four-sample history frame in RESULT, FIFO0, FIFO1, FIFO2 order.
  ///
  /// The returned status is aggregate. `OK` means all decoded slots satisfied
  /// the selected CRC policy and exponent bounds. `CRC_ERROR` means at least one
  /// decoded slot failed enabled CRC verification or exponent validation;
  /// inspect each slot's `crcValid`/`crc` and `exponent` fields. After a
  /// successful register transfer, all four slots are decoded and populated.
  /// `crcValid` is always computed, whatever `Config::verifyCrc` is set to; when
  /// verification is disabled, a CRC mismatch simply does not change the
  /// aggregate status. An invalid exponent always returns CRC_ERROR with
  /// adcCodes = 0 and lux = NaN for that slot.
  /// Framing follows the last successful INT_CONFIGURATION write/readback,
  /// with uncertain writes/reset attempts disabling burst framing until proven
  /// again. External register changes require readback or recover(); the driver
  /// does not monitor out-of-band writes or brownouts continuously.
  /// Without burst framing, nine transfers bracket the newest MSB and three
  /// history pairs with two reads of the newest LSB/CRC word. A mismatch has
  /// the same effect as in readSample(). Equal words cannot prove atomicity.
  Status readBurst(BurstFrame& out);
  /// Read one slot from the 4-deep history window: 0 = newest RESULT, 1 = FIFO0,
  /// 2 = FIFO1, 3 = FIFO2. Slot 0 consumes freshness; slots 1-3 are direct FIFO
  /// shadow reads and carry independent `crcValid` state.
  Status readSampleSlot(uint8_t slot, Sample& out);
  Status getLastSample(Sample& out) const;
  /// True after at least one sample has been cached. Cached samples are
  /// convenience data and are not proof of freshness.
  bool hasSample() const { return _lastSampleValid; }
  /// Fresh samples given out since bind(), also by poll jobs. A cached sample is
  /// new if this number has changed. Wraps at UINT32_MAX.
  uint32_t freshSampleCount() const { return _freshSampleCount; }
  uint32_t sampleTimestampMs() const;
  /// Age of the cached sample in milliseconds.
  /// @param nowMs Current timestamp in the driver's selected clock domain.
  /// This query never updates the driver clock.
  /// @return `nowMs - sampleTimestampMs()` when a sample exists, otherwise 0;
  /// also 0 for a nowMs up to 60 s older than the sample
  uint32_t sampleAgeMs(uint32_t nowMs) const;
  /// Fresh lux read using `readSample()` semantics. On `CRC_ERROR`, the decoded
  /// output is still written and freshness is consumed.
  Status readLux(float& lux);
  /// Fresh milli-lux read using `readSample()` semantics. On `CRC_ERROR`, the
  /// decoded output is still written and freshness is consumed.
  Status readMilliLux(uint32_t& milliLux);
  /// Fresh micro-lux read using `readSample()` semantics. On `CRC_ERROR`, the
  /// decoded output is still written and freshness is consumed.
  Status readMicroLux(uint64_t& microLux);
  /// Blocking read helpers require `Config::nowMs` and poll until a fresh sample,
  /// timeout, transport error, or stalled-clock diagnostic. Each I2C transaction
  /// is bounded by `Config::i2cTimeoutMs`; `Config::cooperativeYield`, when
  /// configured, is called between polls. On `CRC_ERROR`, sample/lux output is
  /// still populated. A timeout does not cancel an in-flight hardware one-shot;
  /// later readiness polling may still consume that conversion.
  /// A pending one-shot uses the same mode check as conversionReady().
  /// If the adapter refuses a new start with BUSY, the caller receives
  /// that status immediately.
  /// @pre `Config::nowMs` must be configured, monotonic, and non-blocking.
  /// Consecutive wait-loop observations must be less than 2^32 - 60000 ms apart.
  /// The longest time is timeoutMs plus the transfers of one start (2) and of the
  /// last look (see readSample()), each with Config::i2cTimeoutMs.
  /// The full uint32_t timeout range is supported across clock wrap. A measurement
  /// that never ends gives TIMEOUT earlier, at the limit named at startConversion().
  /// It must advance within 1,000,000 consecutive unchanged-clock loop
  /// iterations, otherwise INVALID_CONFIG is returned. This fail-safe cannot
  /// distinguish a stopped clock from a slower-than-contracted clock.
  Status readBlocking(Sample& out, uint32_t timeoutMs = 1000);
  Status readBlocking(Sample& out, Mode mode, uint32_t timeoutMs);
  Status readFreshBlocking(Sample& out, uint32_t timeoutMs = 1000);
  Status readFreshBlocking(Sample& out, Mode mode, uint32_t timeoutMs);
  Status readBlockingLux(float& lux, uint32_t timeoutMs = 1000);
  Status readBlockingLux(float& lux, Mode mode, uint32_t timeoutMs);
  /// Poll-friendly fresh helper: returns OK with didRead=false if no fresh sample
  /// is ready yet. If a sample was read successfully, or read with CRC warning,
  /// didRead is set true. Compatibility helper: this is a synchronous
  /// diagnostic/convenience path, not an instruction-budgeted `poll()` job.
  Status tryReadSample(Sample& out, bool& didRead);
  Status tryReadFreshSample(Sample& out, bool& didRead);
  /// Poll-friendly helper returning lux directly without treating "not ready" as an error.
  /// If a sample was read successfully, or read with CRC warning, didRead is set true.
  Status tryReadLux(float& lux, bool& didRead);

  // === Flags / Status ===
  /// Read FLAGS register. Register 0x0C is clear-on-read; this clears the
  /// device's latched FLAGS view, including conversion-ready and threshold flags.
  /// The driver captures a set ready bit unless a one-shot is pending or
  /// a reset is uncertain. An older flag cannot complete a pending shot.
  /// The result also holds the overload and threshold flags that an earlier
  /// readiness check of the driver has cleared in the chip.
  /// Raw reads of 0x0C or raw blocks spanning 0x0C have the same hardware side
  /// effect.
  Status readFlags(Flags& out);
  /// The word of readFlags(), with the same side effects.
  Status readFlagsRaw(uint16_t& value);
  /// Clear CONVERSION_READY_FLAG only by writing a non-zero value to 0x0C; this
  /// clears driver readiness evidence for the pending conversion.
  Status clearConversionReadyFlag();
  /// Clear all sticky status indications using the documented clear-on-read
  /// behavior; this clears driver readiness evidence for the latched view.
  Status clearFlags();
  /// Read the configured INT GPIO hook and report assertion using INT_POL.
  /// @param[out] asserted True when the configured pin is active
  /// @return Status::Ok() on success, INVALID_CONFIG when no INT hook is available.
  /// Returns NOT_INITIALIZED until initialization has applied the INT polarity.
  /// INT is an open-drain SOT_5X3-only signal. The application owns pullups,
  /// GPIO setup, ISR attachment, ISR-to-task signaling, debouncing, and pin
  /// lifetime; the driver only samples the configured `gpioRead` hook.
  /// `asserted` is false after every error.
  Status readIntPinAsserted(bool& asserted) const;

  // === Configuration ===
  /// Select the package-specific address and lux scaling profile.
  /// @param variant Package variant to select.
  /// @return `INVALID_PARAM` for an invalid variant/address combination, or
  /// `INVALID_CONFIG` when selecting PicoStar while an INT hook is configured;
  /// returns `BUSY` while a staged poll job owns decoding/configuration state.
  Status setPackageVariant(PackageVariant variant);
  PackageVariant getPackageVariant() const { return _config.packageVariant; }

  /// A successful setter that reapplies CONFIGURATION during a one-shot
  /// gives up that result. Read the shot before changing settings to keep it.
  /// Continuous mode: fresh means not read before, not measured after the last
  /// setting. A result that ended unread before a setter can be the next fresh
  /// sample. Its lux value is right, because the sample holds its own exponent.
  /// Read and drop one sample after the setter to get only newer ones.
  Status setRange(Range range);
  Range getRange() const { return _config.range; }

  Status setConversionTime(ConversionTime time);
  ConversionTime getConversionTime() const { return _config.conversionTime; }

  /// Set stable operating mode. One-shot modes are triggered via startConversion().
  Status setMode(Mode mode);
  Mode getMode() const { return _config.mode; }

  Status setQuickWake(bool enable);
  bool getQuickWake() const { return _config.quickWake; }

  /// Set host-side CRC verification policy. Returns `BUSY` during a poll job.
  Status setVerifyCrc(bool enable);
  bool getVerifyCrc() const { return _config.verifyCrc; }

  Status setInterruptLatch(InterruptLatch latch);
  InterruptLatch getInterruptLatch() const { return _config.interruptLatch; }

  Status setInterruptPolarity(InterruptPolarity polarity);
  InterruptPolarity getInterruptPolarity() const { return _config.interruptPolarity; }

  Status setFaultCount(FaultCount count);
  FaultCount getFaultCount() const { return _config.faultCount; }

  Status setIntDirection(IntDirection direction);
  IntDirection getIntDirection() const { return _config.intDirection; }

  Status setIntConfig(IntConfig config);
  IntConfig getIntConfig() const { return _config.intConfig; }

  Status setBurstMode(bool enable);
  bool getBurstMode() const { return _config.burstMode; }

  /// Write raw threshold registers after field-range validation. This low-level
  /// setter does not enforce `low <= high`; interrupt convenience helpers do.
  /// Uncertain delivery of a changed low value or failure after the low write
  /// marks hardware dirty. On failure the desired thresholds stay unchanged.
  Status setThresholds(const Threshold& low, const Threshold& high);
  /// Read the threshold registers. The desired thresholds stay, so recover()
  /// writes those of the last successful setter even if the chip lost them.
  /// Both outputs stay unchanged if a read fails.
  Status getThresholds(Threshold& low, Threshold& high);
  Status getThresholdsLux(float& lowLux, float& highLux);
  Status setThresholdsLux(float lowLux, float highLux);
  /// Apply range / conversion-time / stable-mode / quick-wake together in one coherent update.
  Status configureMeasurement(Range range, ConversionTime time, Mode mode, bool quickWake = false);
  /// Restore threshold registers to their documented reset defaults.
  Status restoreDefaultThresholds();
  /// Convenience helper for common SOT_5X3 output-mode threshold interrupt use.
  /// Configures INT as open-drain output with `INT_CFG=THRESHOLD`; hardware
  /// threshold/SMBus-alert behavior still needs target-board validation.
  /// Returns `INVALID_CONFIG` for PicoStar, which has no INT pin.
  Status enableThresholdInterrupt(const Threshold& low, const Threshold& high);
  /// Convenience helper for common output-mode threshold interrupt use with lux values.
  Status enableThresholdInterruptLux(float lowLux, float highLux);
  /// Configure SOT_5X3 INT as an open-drain output pulse after every conversion.
  /// The application owns pullup, GPIO/ISR setup, and hardware validation.
  /// Returns `INVALID_CONFIG` for PicoStar, which has no INT pin.
  Status enableConversionReadyInterrupt();
  /// Configure SOT_5X3 INT as an open-drain output pulse when the 4-deep FIFO
  /// window is full. The application owns pullup, GPIO/ISR setup, and hardware
  /// validation. Returns `INVALID_CONFIG` for PicoStar.
  Status enableFifoFullInterrupt();

  Status readConfiguration(uint16_t& value);
  Status readConfiguration(ConfigurationInfo& out);
  /// One-shot modes trigger a conversion. A confirmed pending shot returns
  /// BUSY without a write. Uncertain delivery follows startConversion() rules.
  /// Failed writes preserve desired settings and mark them dirty if delivery
  /// was possible. A successful stable mode gives up any pending shot.
  Status writeConfiguration(uint16_t value);
  Status readIntConfiguration(uint16_t& value);
  Status readIntConfiguration(IntConfigurationInfo& out);
  /// Uncertain delivery marks settings dirty and withdraws burst framing.
  /// Desired settings change only on success. In continuous mode the wait for
  /// the next sample starts again.
  Status writeIntConfiguration(uint16_t value);
  Status readConfig(uint16_t& value) { return readConfiguration(value); }
  Status writeConfig(uint16_t value) { return writeConfiguration(value); }
  Status readIntConfig(uint16_t& value) { return readIntConfiguration(value); }
  Status writeIntConfig(uint16_t value) { return writeIntConfiguration(value); }

  // === Raw Register Access ===
  /// Read a contiguous byte window from public 16-bit registers.
  /// Requires initialization via begin() or completed attach. Rejects blocks
  /// spanning reserved register gaps before I2C. Reads spanning FLAGS
  /// register 0x0C clear its latched view and return the word of the chip,
  /// without the bits that readFlags() adds. With burst mode
  /// disabled, one bounded two-byte transaction is used per register instead
  /// of relying on hardware pointer auto-increment.
  /// An odd burst read ending at
  /// the FLAGS high byte cannot capture the unread low-byte ready bit. Full
  /// INT_CONFIGURATION words also refresh the observed burst framing bit.
  /// `buf` stays unchanged if any transfer fails.
  Status readRegisters(uint8_t startReg, uint8_t* buf, size_t len);
  /// Read one public 16-bit register. Requires initialization. Returns
  /// `NOT_INITIALIZED` without I2C while `UNINIT`. Reserved addresses are
  /// rejected before I2C. FLAGS as for readRegisters().
  Status readRegister16(uint8_t reg, uint16_t& value);
  /// Write one public 16-bit register. Requires initialization. Returns
  /// `NOT_INITIALIZED` without I2C while `UNINIT`. Reserved addresses are
  /// rejected before I2C. Raw
  /// writes can make cached settings dirty; use typed setters or recover after
  /// diagnostic writes that change configuration, INT settings or thresholds.
  /// A possible CONFIGURATION write during a shot makes completion uncertain.
  /// A written one-shot mode counts as a shot of uncertain delivery.
  Status writeRegister16(uint8_t reg, uint16_t value);
  Status readRegister(uint8_t reg, uint16_t& value) { return readRegister16(reg, value); }
  Status writeRegister(uint8_t reg, uint16_t value) { return writeRegister16(reg, value); }

  // === Utility ===
  void decodeDeviceId(uint16_t raw, DeviceIdInfo& out) const;
  void decodeConfiguration(uint16_t raw, ConfigurationInfo& out) const;
  void decodeIntConfiguration(uint16_t raw, IntConfigurationInfo& out) const;
  /// Convert linear ADC codes to lux using the configured package scale.
  /// PicoStar uses 312.5e-6 lux/code; SOT-5X3 uses 437.5e-6 lux/code.
  float adcCodesToLux(uint32_t adcCodes) const;
  /// Decode result exponent/mantissa to linear ADC codes.
  /// Valid result exponents are 0..8 and mantissa is 20 bits
  /// (`0x00000..0xFFFFF`). Invalid inputs return `INVALID_PARAM` and write 0.
  Status rawToAdcCodes(uint8_t exponent, uint32_t mantissa, uint64_t& adcCodes) const;
  /// Status-returning raw result-to-lux conversion. On invalid input, writes
  /// quiet NaN to `lux` and returns `INVALID_PARAM`.
  Status rawToLux(uint8_t exponent, uint32_t mantissa, float& lux) const;
  /// Compatibility raw result-to-lux helper. Returns NaN for invalid input.
  float rawToLux(uint8_t exponent, uint32_t mantissa) const;
  /// Convert a threshold register to lux. Uses 64-bit ADC-code intermediates and
  /// returns NaN for invalid thresholds.
  float thresholdToLux(const Threshold& threshold) const;
  float getLuxLsb() const;
  /// Return the datasheet's rounded nominal full scale, not an exact decoded
  /// maximum for saturation comparisons. For an exact decoded maximum, use
  /// rawToLux(exponent, 0xFFFFF), with exponent 8 for AUTO. Invalid ranges
  /// return NaN.
  float getRangeFullScaleLux(Range range) const;
  /// Return the configured range's rounded nominal full scale (AUTO uses range
  /// 8), not an exact decoded maximum. See getRangeFullScaleLux().
  float getCurrentFullScaleLux() const;
  /// Return the sample exponent's rounded nominal full scale, not an exact
  /// decoded maximum for saturation comparisons. See getRangeFullScaleLux().
  /// Invalid exponents return NaN.
  float getSampleFullScaleLux(const Sample& sample) const;
  /// Invalid conversion times return 0.
  uint8_t getEffectiveBits(ConversionTime time) const;
  uint8_t getEffectiveBits() const;
  /// Invalid range or conversion-time inputs return NaN.
  float getRangeResolutionLux(Range range, ConversionTime time) const;
  float getCurrentResolutionLux() const;
  /// Return the sample exponent's resolution, or NaN for an invalid exponent.
  float getSampleResolutionLux(const Sample& sample) const;
  /// Invalid cached conversion times return 0 as an invalid-value sentinel;
  /// lifecycle and configuration APIs reject them before arming timing gates.
  uint32_t getConversionTimeUs() const;
  uint32_t getConversionTimeMs() const;
  /// Invalid one-shot mode inputs return 0.
  uint32_t getOneShotBudgetUs(Mode mode) const;
  uint32_t getOneShotBudgetMs(Mode mode) const;
  /// Encode lux to the nearest representable exponent/result threshold value.
  /// Rejects negative, non-finite and out-of-range lux values. The upper bound
  /// is the package's rounded thresholdToLux({15, 4095}), inclusive.
  Status luxToThreshold(float lux, Threshold& out) const;
  /// Decode a threshold register to exact linear ADC codes in a 64-bit container.
  /// Formula: `result << (8 + exponent)`. Writes 0 for an invalid threshold.
  Status thresholdToAdcCodes(const Threshold& threshold, uint64_t& adcCodes) const;
  /// Compatibility threshold decode. Saturates at UINT32_MAX instead of wrapping.
  uint32_t thresholdToAdcCodes(const Threshold& threshold) const;
  /// Return modulo-16 forward delta between hardware sample counters.
  uint8_t sampleCounterDelta(uint8_t previousCounter, uint8_t currentCounter) const;

private:
  enum class PollJob : uint8_t {
    NONE,
    ATTACH,
    READ_SAMPLE,
    READ_BURST,
    CONFIGURE_MEASUREMENT,
    RESET_AND_REAPPLY
  };

  enum class PollStep : uint8_t {
    IDLE,
    READ_DEVICE_ID,
    WAIT_READY,
    READ_BURST_BLOCK,
    CHECK_RESTART,
    WRITE_RESET,
    WRITE_THRESHOLD_L,
    WRITE_THRESHOLD_H,
    WRITE_INT_CONFIG,
    WRITE_CONFIG
  };

  // === Transport Wrappers ===
  Status _i2cWriteReadRaw(const uint8_t* txBuf, size_t txLen,
                          uint8_t* rxBuf, size_t rxLen);
  Status _i2cWriteRawAddr(uint8_t addr, const uint8_t* buf, size_t len);
  Status _i2cWriteRaw(const uint8_t* buf, size_t len);
  Status _checkTrackedAccess() const;
  Status _i2cWriteReadTracked(const uint8_t* txBuf, size_t txLen,
                              uint8_t* rxBuf, size_t rxLen);
  Status _i2cWriteTrackedAddr(uint8_t addr, const uint8_t* buf, size_t len);
  Status _i2cWriteTracked(const uint8_t* buf, size_t len);

  // === Register Access ===
  Status _readRegister16Tracked(uint8_t reg, uint16_t& value);
  Status _writeRegister16Tracked(uint8_t reg, uint16_t value);
  Status _readRegister16Raw(uint8_t reg, uint16_t& value);
  Status _readSampleAt(uint8_t msbReg, Sample& out);
  Status _readGuardedRegisters(uint8_t msbReg, uint16_t* words, uint8_t count);
  Status _decodeBurstRegisters(const uint16_t* regs, BurstFrame& out) const;
  Status _decodeSampleRegisters(uint16_t resultReg, uint16_t lsbCrcReg, Sample& out) const;
  Status _readBurstBlockTracked(BurstFrame& out);

  // === Health Tracking ===
  Status _updateHealth(const Status& st);
  Status _recordFailure(const Status& st);

  // === Internal Helpers ===
  Status _writeThresholds(Threshold low, Threshold high);
  Status _applyConfig();
  Status _applyConfig(const Threshold& low, const Threshold& high);
  Status _startReadJob(PollJob job);
  Status _pollReadJob(uint8_t& remainingInstructions);
  Status _finishReadJob();
  Status _pollConfigJob(uint8_t& remainingInstructions);
  Status _pollResetAndReapplyJob(uint8_t& remainingInstructions);
  Status _finishPollJob(const Status& st);
  Status _pollInProgressStatus(const char* message) const;
  bool _pollReadGateElapsed(uint32_t nowMs) const;
  bool _fifoGateApplies() const;
  bool _timeKnown() const;
  void _startWait();
  bool _expireWait(uint32_t nowMs);
  uint32_t _readTimeoutMs() const;
  bool _readinessRetryElapsed(uint32_t nowMs) const;
  bool _readinessProbeDue(uint32_t nowMs) const;
  void _armReadinessRetry();
  Status _probeReadiness();
  Status _checkOneShotStart();
  void _recordOneShot(Mode mode, bool unproven);
  void _endShot(bool abandoned);
  void _observeRegister(uint8_t reg, uint16_t value);
  bool _expectedSetting(uint8_t reg, uint16_t& value) const;
  uint8_t _restartCheckRegister(const Sample& sample) const;
  Status _checkRestart(const Sample& sample);
  void _loseDeviceState(const Status& cause);
  void _captureReadinessFromFlags(uint16_t raw);
  void _finishApplyConfig();
  void _markHardwareConfigDirty(const Status& st);
  void _clearHardwareConfigDirty();
  void _clearRuntimeState();
  void _clearMeasurementState();
  void _cacheSampleAt(const Sample& sample, uint32_t nowMs);
  uint16_t _buildConfigurationRegister(Mode mode) const;
  uint16_t _buildConfigurationRegister(const Config& config, Mode mode) const;
  uint16_t _buildIntConfigurationRegister() const;
  uint16_t _buildIntConfigurationRegister(const Config& config) const;
  Status _validateDeviceId(uint16_t raw) const;
  Status _refreshReadinessEvidence(bool& ready);
  bool _intFreshEvidenceAsserted() const;
  bool _sampleCounterIsFresh(uint8_t counter) const;
  bool _sampleCounterIsTrusted(const Sample& sample) const;
  bool _sampleCounterIsDuplicate(const Sample& sample) const;
  void _markFreshSampleConsumed(const Sample& sample);
  void _clearReadinessEvidence();
  uint16_t _packThreshold(const Threshold& threshold) const;
  bool _thresholdValid(const Threshold& threshold) const;
  uint8_t _computeCrcNibble(uint8_t exponent, uint32_t mantissa, uint8_t counter) const;
  uint32_t _nowMs() const;
  void _observeHostMs(uint32_t nowMs);
  void _cooperativeYield() const;

  // === State ===
  Config _config;
  bool _bound = false;
  bool _initialized = false;
  DriverState _driverState = DriverState::UNINIT;
  bool _hardwareConfigDirty = false;
  Status _hardwareConfigDirtyError = Status::Ok();
  bool _hwBurstEnabled = false;
  bool _deviceStateLost = false;  // The settings in the chip are unknown.
  uint32_t _hostMs = 0;
  bool _timeBaseValid = false;

  // === Health Counters ===
  uint32_t _lastOkMs = 0;
  uint32_t _lastErrorMs = 0;
  Status _lastError = Status::Ok();
  uint8_t _consecutiveFailures = 0;
  uint32_t _totalFailures = 0;
  uint32_t _totalSuccess = 0;

  // === Conversion State ===
  bool _lastSampleValid = false;
  bool _conversionStarted = false;
  bool _conversionReady = false;
  uint32_t _readinessRetryMs = 0;
  bool _readinessRetryArmed = false;
  bool _retryNeedsTime = false;  // The pause starts with the next time given by the caller.
  uint32_t _conversionStartMs = 0;
  bool _waitNeedsTime = false;   // The wait starts with the next time given by the caller.
  bool _waitExpired = false;     // tick() gave up a one-shot, the next read reports it.
  uint8_t _staleLooks = 0;       // Looks in a row without a new sample.
  uint16_t _keptFlags = 0;       // Status flags that a readiness check has cleared.
  uint32_t _freshSampleCount = 0;
  uint32_t _lastSampleTimestampMs = 0;
  Sample _lastSample{};
  BurstFrame _lastBurst{};
  bool _lastBurstValid = false;
  Mode _pendingMode = Mode::POWER_DOWN;
  bool _oneShotUnproven = false;
  bool _shotAbandoned = false;   // Its wait has ended, the sensor may still measure.
  bool _oneShotReady = false;
  bool _lastFreshCounterValid = false;
  uint8_t _lastFreshCounter = 0;

  // === Poll-chunked Job State ===
  PollJob _pollJob = PollJob::NONE;
  PollStep _pollStep = PollStep::IDLE;
  Status _lastPollStatus = Status::Ok();
  Config _pollTargetConfig{};
  uint8_t _pollWritesApplied = 0;
  bool _pollResetApplied = false;
  bool _pollExecuting = false;
  Status _pollReadStatus = Status::Ok();
  uint32_t _pollReadStartMs = 0;
  bool _pollReadDeadlineArmed = false;
};

}  // namespace OPT4001
