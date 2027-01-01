/// @file OPT4001.cpp
/// @brief Implementation of OPT4001 driver.

#include "OPT4001/OPT4001.h"

#include <climits>
#include <cmath>
#include <limits>

namespace OPT4001 {
namespace {

bool isValidPackageVariant(PackageVariant variant) {
  return variant == PackageVariant::PICOSTAR || variant == PackageVariant::SOT_5X3;
}

bool isValidAddress(uint8_t addr, PackageVariant variant) {
  if (variant == PackageVariant::PICOSTAR) {
    return addr == cmd::I2C_ADDR_DEFAULT;
  }
  return addr == cmd::I2C_ADDR_GND ||
         addr == cmd::I2C_ADDR_DEFAULT ||
         addr == cmd::I2C_ADDR_SDA;
}

bool isValidRange(Range range) {
  const uint8_t value = static_cast<uint8_t>(range);
  return value <= 8U || value == static_cast<uint8_t>(Range::AUTO);
}

bool isValidConversionTime(ConversionTime time) {
  return static_cast<uint8_t>(time) <= static_cast<uint8_t>(ConversionTime::MS_800);
}

bool isValidMode(Mode mode) {
  return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(Mode::CONTINUOUS);
}

bool isOneShotMode(Mode mode) {
  return mode == Mode::ONE_SHOT || mode == Mode::ONE_SHOT_FORCED_AUTO;
}

bool isStableMode(Mode mode) {
  return mode == Mode::POWER_DOWN || mode == Mode::CONTINUOUS;
}

bool isValidInterruptLatch(InterruptLatch latch) {
  return latch == InterruptLatch::TRANSPARENT || latch == InterruptLatch::LATCHED;
}

bool isValidInterruptPolarity(InterruptPolarity polarity) {
  return polarity == InterruptPolarity::ACTIVE_LOW ||
         polarity == InterruptPolarity::ACTIVE_HIGH;
}

bool isValidFaultCount(FaultCount count) {
  return static_cast<uint8_t>(count) <= static_cast<uint8_t>(FaultCount::FAULTS_8);
}

bool isValidIntDirection(IntDirection direction) {
  return direction == IntDirection::PIN_INPUT ||
         direction == IntDirection::PIN_OUTPUT;
}

bool isValidIntConfig(IntConfig config) {
  return config == IntConfig::THRESHOLD ||
         config == IntConfig::EVERY_CONVERSION ||
         config == IntConfig::FIFO_FULL;
}

bool isValidSampleSlot(uint8_t slot) {
  return slot < cmd::SAMPLE_SLOT_COUNT;
}

bool isValidPublicRegisterAddress(uint8_t reg) {
  return reg <= cmd::REG_FLAGS || reg == cmd::REG_DEVICE_ID;
}

bool isValidPublicRegisterBlock(uint8_t startReg, size_t len) {
  if (len == 0) {
    return false;
  }
  const size_t registerSpan = (len - 1U) / 2U;
  if (registerSpan > static_cast<size_t>(UINT8_MAX - startReg)) {
    return false;
  }
  const uint16_t endReg = static_cast<uint16_t>(startReg) +
                          static_cast<uint16_t>(registerSpan);
  for (uint16_t reg = startReg; reg <= endReg; ++reg) {
    if (!isValidPublicRegisterAddress(static_cast<uint8_t>(reg))) {
      return false;
    }
  }
  return true;
}

bool rawWriteCanDirtyCachedSettings(uint8_t reg) {
  return reg == cmd::REG_CONFIGURATION ||
         reg == cmd::REG_INT_CONFIGURATION ||
         reg == cmd::REG_THRESHOLD_L ||
         reg == cmd::REG_THRESHOLD_H;
}

bool isLocalRefusal(Err code) {
  return code == Err::INVALID_CONFIG || code == Err::INVALID_PARAM ||
         code == Err::BUSY || code == Err::OFFLINE;
}

bool writeMayHaveReachedDevice(Err code) {
  // An address NACK counts against health, but no data was delivered.
  return !isLocalRefusal(code) && code != Err::I2C_NACK_ADDR;
}

static constexpr uint8_t RESULT_EXPONENT_MAX = 8U;
static constexpr uint32_t RESULT_MANTISSA_MAX = 0x000FFFFFU;
static constexpr uint8_t THRESHOLD_SHIFT_BASE = 8U;
static constexpr uint64_t THRESHOLD_ADC_CODES_MAX =
    static_cast<uint64_t>(cmd::THRESHOLD_RESULT_MAX)
    << (THRESHOLD_SHIFT_BASE + cmd::THRESHOLD_EXPONENT_MAX);

float invalidLuxValue() {
  return std::numeric_limits<float>::quiet_NaN();
}

float adcCodesToLux64(uint64_t adcCodes, float luxLsb) {
  return static_cast<float>(static_cast<double>(adcCodes) *
                            static_cast<double>(luxLsb));
}

Status deviceStateLostStatus() {
  return Status::Error(Err::CONFIG_UNKNOWN, "Sensor settings unknown, call recover()");
}

uint32_t ceilUsToMs(uint32_t microseconds) {
  return (microseconds + 999U) / 1000U;
}

// A fail-safe for a broken clock, not a substitute for the elapsed-time deadline.
// The clock contract requires progress within this many consecutive observations.
static constexpr uint32_t CLOCK_STALL_ITERATIONS = 1000000U;

static constexpr uint32_t CLOCK_STEP_MAX_MS = 100U;

// Looks in a row without a new sample before continuous mode reports TIMEOUT.
// One look proves nothing: after 16 unread conversions the counter is equal.
static constexpr uint8_t STALE_LOOKS = 16U;

// Milliseconds since startMs. A reading up to 60 s older than the start counts
// as zero. Every other distance is time that has passed, also past 2^31 ms.
uint32_t elapsedSince(uint32_t nowMs, uint32_t startMs) {
  static constexpr uint32_t OLDER_READING_MS = 60000U;
  const uint32_t elapsedMs = nowMs - startMs;
  return elapsedMs > UINT32_MAX - OLDER_READING_MS ? 0U : elapsedMs;
}

bool mergeSampleDecodeStatus(Status& aggregate, const Status& slotStatus) {
  if (slotStatus.ok()) {
    return true;
  }
  if (slotStatus.code == Err::CRC_ERROR) {
    if (aggregate.ok()) {
      aggregate = slotStatus;
    }
    return true;
  }
  if (aggregate.ok() || aggregate.code == Err::CRC_ERROR) {
    aggregate = slotStatus;
  }
  return false;
}

}  // namespace

// ============================================================================
// Lifecycle
// ============================================================================

Status OPT4001::bind(const Config& suppliedConfig) {
  // Accept the driver's own getConfig() reference without overwriting the input.
  const Config config = suppliedConfig;
  (void)cancelPollJob();
  _config = Config{};
  _bound = false;
  _initialized = false;
  _driverState = DriverState::UNINIT;
  _finishPollJob(Status::Ok());
  // A bus-silent bind cannot repair an already uncertain hardware/cache relation.
  _hwBurstEnabled = false;
  _hostMs = 0;
  _timeBaseValid = false;
  _clearRuntimeState();

  _lastOkMs = 0;
  _lastErrorMs = 0;
  _lastError = Status::Ok();
  _consecutiveFailures = 0;
  _totalFailures = 0;
  _totalSuccess = 0;
  _freshSampleCount = 0;

  if (config.i2cWrite == nullptr || config.i2cWriteRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "I2C callbacks required");
  }
  if (!isValidPackageVariant(config.packageVariant)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid package variant");
  }
  if (config.i2cTimeoutMs == 0) {
    return Status::Error(Err::INVALID_CONFIG, "I2C timeout must be > 0");
  }
  if (config.clockStepMs == 0 || config.clockStepMs > CLOCK_STEP_MAX_MS) {
    return Status::Error(Err::INVALID_CONFIG, "Clock step must be 1..100 ms");
  }
  if (!isValidAddress(config.i2cAddress, config.packageVariant)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid I2C address for package");
  }
  if (!isValidRange(config.range) || !isValidConversionTime(config.conversionTime)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid range or conversion time");
  }
  if (!isStableMode(config.mode)) {
    return Status::Error(Err::INVALID_CONFIG,
                         "Config mode must be POWER_DOWN or CONTINUOUS");
  }
  if (!isValidInterruptLatch(config.interruptLatch) ||
      !isValidInterruptPolarity(config.interruptPolarity) ||
      !isValidFaultCount(config.faultCount) ||
      !isValidIntDirection(config.intDirection) ||
      !isValidIntConfig(config.intConfig)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid interrupt configuration");
  }
  if (config.intPin < -1) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid INT pin");
  }
  if (config.packageVariant == PackageVariant::PICOSTAR &&
      (config.intPin >= 0 || config.gpioRead != nullptr)) {
    return Status::Error(Err::INVALID_CONFIG,
                         "PicoStar package has no INT pin");
  }
  if (!_thresholdValid(config.lowThreshold) || !_thresholdValid(config.highThreshold)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid threshold register value");
  }

  _config = config;
  _bound = true;
  return Status::Ok();
}

void OPT4001::unbind() {
  _hwBurstEnabled = false;
  _hostMs = 0;
  _timeBaseValid = false;
  _config = Config{};
  _bound = false;
  _initialized = false;
  _driverState = DriverState::UNINIT;
  _finishPollJob(Status::Ok());
  _clearHardwareConfigDirty();
  _clearRuntimeState();

  _lastOkMs = 0;
  _lastErrorMs = 0;
  _lastError = Status::Ok();
  _consecutiveFailures = 0;
  _totalFailures = 0;
  _totalSuccess = 0;
  _freshSampleCount = 0;
}

Status OPT4001::begin(const Config& config) {
  Status st = bind(config);
  if (!st.ok()) {
    return st;
  }

  st = probe();
  if (!st.ok()) {
    return st;
  }

  st = _applyConfig();
  if (!st.ok()) {
    return st;
  }

  _initialized = true;
  _driverState = DriverState::READY;
  return Status::Ok();
}

void OPT4001::tick(uint32_t nowMs) {
  _observeHostMs(nowMs);
  nowMs = _nowMs();
  if (!_initialized || _deviceStateLost || _pollJob != PollJob::NONE ||
      !_conversionStarted || _conversionReady) {
    return;
  }

  if (_readinessRetryElapsed(nowMs) && _readinessProbeDue(nowMs) && !_probeReadiness().ok()) {
    // A dead bus must not cost one transfer timeout in every loop pass. A time
    // given by the caller is older than the transfer, so wait for the next one.
    _armReadinessRetry();
    _retryNeedsTime = true;
    return;
  }
  // The next read reports the end of the wait. In continuous mode that read
  // finds the limit itself.
  if (!_conversionReady && _pendingMode != Mode::POWER_DOWN && _expireWait(nowMs)) {
    _waitExpired = true;
  }
}

void OPT4001::end() {
  (void)cancelPollJob();
  if (_initialized) {
    const uint16_t powerDownCfg = _buildConfigurationRegister(Mode::POWER_DOWN);
    const uint8_t payload[3] = {
      cmd::REG_CONFIGURATION,
      static_cast<uint8_t>(powerDownCfg >> 8),
      static_cast<uint8_t>(powerDownCfg & 0xFF)
    };
    (void)_i2cWriteRaw(payload, sizeof(payload));
  }

  _initialized = false;
  _driverState = DriverState::UNINIT;
  _finishPollJob(Status::Ok());
  _clearRuntimeState();
}

Status OPT4001::startAttach() {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!_bound) {
    return _lastPollStatus = Status::Error(Err::NOT_BOUND, "Driver not bound");
  }
  if (_initialized) {
    return _lastPollStatus = Status::Error(Err::BUSY, "Driver already initialized");
  }

  _pollTargetConfig = _config;
  _pollWritesApplied = 0;
  _pollResetApplied = false;
  _pollJob = PollJob::ATTACH;
  _pollStep = PollStep::READ_DEVICE_ID;
  _lastPollStatus = _pollInProgressStatus("Attach job started");
  return _lastPollStatus;
}

Status OPT4001::powerDown() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }

  const uint16_t configReg = _buildConfigurationRegister(Mode::POWER_DOWN);
  Status st = _writeRegister16Tracked(cmd::REG_CONFIGURATION, configReg);
  if (!st.ok()) {
    if (writeMayHaveReachedDevice(st.code)) {
      _markHardwareConfigDirty(st);
    }
    return st;
  }
  _config.mode = Mode::POWER_DOWN;
  _clearMeasurementState();
  return Status::Ok();
}

// ============================================================================
// Diagnostics
// ============================================================================

Status OPT4001::probe() {
  uint16_t deviceId = 0;
  Status st = _readRegister16Raw(cmd::REG_DEVICE_ID, deviceId);
  if (!st.ok()) {
    return st;
  }
  return _validateDeviceId(deviceId);
}

Status OPT4001::recover() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  uint16_t deviceId = 0;
  Status st = readDeviceId(deviceId);
  if (!st.ok()) {
    return st;
  }
  st = _validateDeviceId(deviceId);
  if (!st.ok()) {
    return _recordFailure(st);
  }

  st = _applyConfig();
  // Every word read back is compared, see _observeRegister().
  for (uint8_t reg = cmd::REG_THRESHOLD_L;
       st.ok() && reg <= cmd::REG_INT_CONFIGURATION; ++reg) {
    uint16_t value = 0;
    st = _readRegister16Tracked(reg, value);
    if (!st.ok()) {
      _loseDeviceState(st);
    } else if (_deviceStateLost) {
      st = deviceStateLostStatus();
    }
  }
  if (st.ok()) {
    // Recovery may follow an external reset. Only a completed recovery
    // starts a new counter sequence.
    _lastFreshCounterValid = false;
  }
  return st;
}

Status OPT4001::invalidateDeviceState() {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  _loseDeviceState(
      Status::Error(Err::CONFIG_UNKNOWN, "Device state invalidated by the application"));
  return Status::Ok();
}

Status OPT4001::readAlertResponse(AlertResponse& out) {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.i2cRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "Alert response requires Config::i2cRead");
  }
  uint8_t answer = 0;
  // Any device can answer or stay silent, so this is no proof about this sensor.
  const Status st = _config.i2cRead(cmd::ALERT_RESPONSE_ADDRESS, &answer, 1,
                                    _config.i2cTimeoutMs, _config.i2cUser);
  if (st.ok()) {
    out.address = static_cast<uint8_t>(answer >> 1);
    out.aboveHighThreshold = (answer & 1U) != 0U;
  }
  return st;
}

Status OPT4001::softReset() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  const uint8_t payload[1] = {cmd::GENERAL_CALL_RESET};
  Status st = _i2cWriteTrackedAddr(cmd::GENERAL_CALL_ADDRESS, payload, sizeof(payload));
  if (!st.ok()) {
    return st;
  }

  _initialized = false;
  _driverState = DriverState::UNINIT;
  _clearRuntimeState();
  return Status::Ok();
}

Status OPT4001::resetAndReapply() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  const Config savedConfig = _config;
  const uint8_t payload[1] = {cmd::GENERAL_CALL_RESET};
  Status st = _i2cWriteTrackedAddr(cmd::GENERAL_CALL_ADDRESS, payload, sizeof(payload));
  if (!st.ok()) {
    return st;
  }

  _config = savedConfig;
  _clearRuntimeState();

  st = _applyConfig();
  if (!st.ok()) {
    _markHardwareConfigDirty(st);
    _initialized = false;
    _driverState = DriverState::UNINIT;
    return st;
  }

  _initialized = true;
  _driverState = DriverState::READY;
  _consecutiveFailures = 0;
  return Status::Ok();
}

Status OPT4001::readDeviceId(uint16_t& value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  return _readRegister16Tracked(cmd::REG_DEVICE_ID, value);
}

Status OPT4001::readDeviceId(DeviceIdInfo& out) {
  uint16_t raw = 0;
  Status st = readDeviceId(raw);
  if (!st.ok()) {
    return st;
  }
  decodeDeviceId(raw, out);
  return Status::Ok();
}

Status OPT4001::getSettings(SettingsSnapshot& out) const {
  out.bound = _bound;
  out.initialized = _initialized;
  out.state = _driverState;
  out.packageVariant = _config.packageVariant;
  out.i2cAddress = _config.i2cAddress;
  out.i2cTimeoutMs = _config.i2cTimeoutMs;
  out.offlineThreshold = _config.offlineThreshold;
  out.verifyCrc = _config.verifyCrc;
  out.hasNowMsHook = (_config.nowMs != nullptr);
  out.hasGpioReadHook = (_config.gpioRead != nullptr);
  out.hasCooperativeYieldHook = (_config.cooperativeYield != nullptr);
  out.intPin = _config.intPin;
  out.quickWake = _config.quickWake;
  out.range = _config.range;
  out.conversionTime = _config.conversionTime;
  out.mode = _config.mode;
  out.pendingMode = _pendingMode;
  out.interruptLatch = _config.interruptLatch;
  out.interruptPolarity = _config.interruptPolarity;
  out.faultCount = _config.faultCount;
  out.intDirection = _config.intDirection;
  out.intConfig = _config.intConfig;
  out.burstMode = _config.burstMode;
  out.lowThreshold = _config.lowThreshold;
  out.highThreshold = _config.highThreshold;
  out.sampleAvailable = _conversionReady;
  out.hasSample = _lastSampleValid;
  out.lastSampleValid = _lastSampleValid;
  out.conversionStarted = _conversionStarted;
  out.conversionReady = _conversionReady;
  out.conversionStartMs = _conversionStartMs;
  out.sampleTimestampMs = _lastSampleTimestampMs;
  out.lastCounter = _lastSample.counter;
  out.lastAdcCodes = _lastSample.adcCodes;
  out.lastLux = _lastSample.lux;
  out.hardwareConfigDirty = _hardwareConfigDirty;
  out.hardwareConfigDirtyError = _hardwareConfigDirtyError;
  return Status::Ok();
}

// ============================================================================
// Measurement API
// ============================================================================

Status OPT4001::startConversion() {
  return startConversion(Mode::ONE_SHOT);
}

Status OPT4001::startConversion(Mode mode) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isOneShotMode(mode)) {
    return Status::Error(Err::INVALID_PARAM, "Mode must be a one-shot mode");
  }
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (_deviceStateLost) {
    return deviceStateLostStatus();
  }
  if (_config.mode == Mode::CONTINUOUS && !_oneShotUnproven) {
    return Status::Error(Err::BUSY, "Continuous mode active");
  }
  Status st = _checkOneShotStart();
  if (!st.ok()) {
    return st;
  }

  st = _writeRegister16Tracked(cmd::REG_CONFIGURATION, _buildConfigurationRegister(mode));
  if (!st.ok()) {
    return st;
  }

  _recordOneShot(mode, false);
  return Status{Err::IN_PROGRESS, 0, "Conversion started"};
}

void OPT4001::_recordOneShot(Mode mode, bool unproven) {
  _readinessRetryArmed = false;
  _conversionStarted = true;
  _clearReadinessEvidence();
  _startWait();
  _pendingMode = mode;
  _oneShotUnproven = unproven;
}

Status OPT4001::_checkOneShotStart() {
  if (_deviceStateLost) {
    return deviceStateLostStatus();
  }
  (void)_expireWait(_nowMs());
  if (_shotAbandoned) {
    // SBOS993A 8.4.1: the sensor ignores a trigger while it measures. Stop the
    // old shot and look at the mode, or its result would end the new wait.
    const Status st = _writeRegister16Tracked(cmd::REG_CONFIGURATION,
                                              _buildConfigurationRegister(Mode::POWER_DOWN));
    if (!st.ok()) {
      return st;
    }
    _recordOneShot(Mode::ONE_SHOT, true);
  }
  if (_oneShotUnproven) {
    const Status st = _probeReadiness();
    if (!st.ok()) {
      return st;
    }
  }
  if (_pendingMode != Mode::POWER_DOWN) {
    return Status::Error(Err::BUSY, "Conversion already in progress");
  }
  return Status::Ok();
}

void OPT4001::_endShot(bool abandoned) {
  _shotAbandoned = abandoned;
  _pendingMode = Mode::POWER_DOWN;
  _conversionStarted = _config.mode == Mode::CONTINUOUS;
}

Status OPT4001::poll(uint32_t nowMs, uint8_t maxInstructions) {
  _observeHostMs(nowMs);
  if (_pollJob == PollJob::NONE) {
    return _lastPollStatus;
  }

  uint8_t remaining = maxInstructions;
  Status st = _pollInProgressStatus("Poll job in progress");

  while (_pollJob != PollJob::NONE) {
    const uint8_t before = remaining;
    const bool wasPollExecuting = _pollExecuting;
    _pollExecuting = true;
    switch (_pollJob) {
      case PollJob::ATTACH:
        if (_pollStep == PollStep::READ_DEVICE_ID) {
          if (remaining == 0U) {
            st = _pollInProgressStatus("Poll instruction budget exhausted");
            break;
          }
          uint16_t deviceId = 0;
          st = _readRegister16Raw(cmd::REG_DEVICE_ID, deviceId);
          --remaining;
          if (!st.ok()) {
            st = _finishPollJob(st);
            break;
          }
          st = _validateDeviceId(deviceId);
          if (!st.ok()) {
            st = _finishPollJob(st);
            break;
          }
          _pollStep = PollStep::WRITE_THRESHOLD_L;
        }
        if (_pollJob != PollJob::NONE && remaining > 0U) {
          st = _pollConfigJob(remaining);
        } else if (_pollJob != PollJob::NONE) {
          st = _pollInProgressStatus("Poll instruction budget exhausted");
        }
        break;
      case PollJob::READ_SAMPLE:
      case PollJob::READ_BURST:
        st = _pollReadJob(remaining);
        break;
      case PollJob::CONFIGURE_MEASUREMENT:
        st = _pollConfigJob(remaining);
        break;
      case PollJob::RESET_AND_REAPPLY:
        st = _pollResetAndReapplyJob(remaining);
        break;
      case PollJob::NONE:
        st = Status::Ok();
        break;
    }
    _pollExecuting = wasPollExecuting;

    _lastPollStatus = st;
    if (_pollJob == PollJob::NONE || !st.inProgress()) {
      return st;
    }
    if (remaining == 0U || remaining == before) {
      return st;
    }
  }

  _lastPollStatus = st;
  return st;
}

bool OPT4001::pollBusy() const {
  return _pollJob != PollJob::NONE;
}

Status OPT4001::startReadSample() {
  return _startReadJob(PollJob::READ_SAMPLE);
}

Status OPT4001::startReadBurst() {
  return _startReadJob(PollJob::READ_BURST);
}

Status OPT4001::_startReadJob(PollJob job) {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!_initialized) {
    return _lastPollStatus = Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_deviceStateLost) {
    return _lastPollStatus = deviceStateLostStatus();
  }
  const bool burst = job == PollJob::READ_BURST;
  if (!_hwBurstEnabled) {
    return _lastPollStatus = Status::Error(Err::INVALID_CONFIG,
        burst ? "Poll burst requires I2C burst mode" : "Poll sample requires I2C burst mode");
  }
  if (_config.mode != Mode::CONTINUOUS && !_conversionStarted && !_conversionReady) {
    return _lastPollStatus = Status::Error(Err::MEASUREMENT_NOT_READY, "No conversion pending");
  }

  _pollReadDeadlineArmed = false;
  _readinessRetryArmed = false;
  _pollJob = job;
  _pollStep = PollStep::WAIT_READY;
  _lastBurstValid = false;
  _lastPollStatus = _pollInProgressStatus(
      burst ? "Read burst job started" : "Read sample job started");
  return _lastPollStatus;
}

Status OPT4001::getLastBurst(BurstFrame& out) const {
  if (!_lastBurstValid) {
    return Status::Error(Err::MEASUREMENT_NOT_READY, "No cached burst frame");
  }
  out = _lastBurst;
  return Status::Ok();
}

Status OPT4001::startConfigureMeasurement(Range range,
                                          ConversionTime time,
                                          Mode mode,
                                          bool quickWake) {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!_initialized) {
    return _lastPollStatus = Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidRange(range)) {
    return _lastPollStatus = Status::Error(Err::INVALID_PARAM, "Invalid range");
  }
  if (!isValidConversionTime(time)) {
    return _lastPollStatus = Status::Error(Err::INVALID_PARAM, "Invalid conversion time");
  }
  if (!isStableMode(mode)) {
    return _lastPollStatus = Status::Error(Err::INVALID_PARAM, "Mode must be POWER_DOWN or CONTINUOUS");
  }

  _pollTargetConfig = _config;
  _pollTargetConfig.range = range;
  _pollTargetConfig.conversionTime = time;
  _pollTargetConfig.mode = mode;
  _pollTargetConfig.quickWake = quickWake;
  _pollWritesApplied = 0;
  _pollResetApplied = false;
  _pollJob = PollJob::CONFIGURE_MEASUREMENT;
  _pollStep = PollStep::WRITE_THRESHOLD_L;
  _lastPollStatus = _pollInProgressStatus("Configure measurement job started");
  return _lastPollStatus;
}

Status OPT4001::startResetAndReapply() {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!_initialized) {
    return _lastPollStatus = Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  _pollTargetConfig = _config;
  _pollWritesApplied = 0;
  _pollResetApplied = false;
  _pollJob = PollJob::RESET_AND_REAPPLY;
  _pollStep = PollStep::WRITE_RESET;
  _lastPollStatus = _pollInProgressStatus("Reset and reapply job started");
  return _lastPollStatus;
}

Status OPT4001::cancelPollJob() {
  if (_pollJob == PollJob::NONE) {
    return Status::Ok();
  }

  const PollJob cancelledJob = _pollJob;
  const bool configurationMayDiffer =
      _pollWritesApplied > 0U || _pollResetApplied;
  const Status cancelled =
      Status::Error(Err::CANCELLED, "Poll job cancelled");
  if (configurationMayDiffer) {
    _markHardwareConfigDirty(cancelled);
  }
  if (cancelledJob == PollJob::ATTACH ||
      (cancelledJob == PollJob::RESET_AND_REAPPLY && _pollResetApplied)) {
    _initialized = false;
    _driverState = DriverState::UNINIT;
    _clearRuntimeState();
  }
  return _finishPollJob(cancelled);
}

Status OPT4001::conversionReady(bool& ready) {
  ready = false;
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  return _refreshReadinessEvidence(ready);
}

bool OPT4001::conversionReady() {
  bool ready = false;
  Status st = conversionReady(ready);
  return st.ok() && ready;
}

Status OPT4001::readSample(Sample& out) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  bool ready = false;
  Status readySt = _refreshReadinessEvidence(ready);
  if (!readySt.ok()) {
    return readySt;
  }
  if (!ready) {
    return Status::Error(Err::MEASUREMENT_NOT_READY, "Measurement not ready");
  }

  Sample sample;
  Status st = _readSampleAt(cmd::REG_RESULT, sample);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }

  if (_sampleCounterIsDuplicate(sample)) {
    _clearReadinessEvidence();
    return Status::Error(Err::MEASUREMENT_NOT_READY, "Measurement not ready");
  }

  _markFreshSampleConsumed(sample);
  out = sample;
  return st;
}

Status OPT4001::readLatestSample(Sample& out) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  Status st = _readSampleAt(cmd::REG_RESULT, out);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }

  _cacheSampleAt(out, _nowMs());
  return st;
}

Status OPT4001::readBurst(BurstFrame& out) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  bool ready = false;
  Status readySt = _refreshReadinessEvidence(ready);
  if (!readySt.ok()) {
    return readySt;
  }
  if (!ready) {
    return Status::Error(Err::MEASUREMENT_NOT_READY, "Measurement not ready");
  }

  Status status;
  BurstFrame frame;
  if (_hwBurstEnabled) {
    status = _readBurstBlockTracked(frame);
  } else {
    uint16_t regs[8];
    status = _readGuardedRegisters(cmd::REG_RESULT, regs, 8);
    if (!status.ok()) {
      return status;
    }
    status = _decodeBurstRegisters(regs, frame);
  }
  if (!status.ok() && status.code != Err::CRC_ERROR) {
    return status;
  }
  const Status restart = _checkRestart(frame.newest);
  if (!restart.ok()) {
    return restart;
  }
  if (_sampleCounterIsDuplicate(frame.newest)) {
    _clearReadinessEvidence();
    return Status::Error(Err::MEASUREMENT_NOT_READY, "Measurement not ready");
  }
  _lastBurst = frame;
  _lastBurstValid = true;
  _markFreshSampleConsumed(frame.newest);
  out = frame;
  return status;
}

Status OPT4001::readSampleSlot(uint8_t slot, Sample& out) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidSampleSlot(slot)) {
    return Status::Error(Err::INVALID_PARAM, "Sample slot must be 0..3");
  }

  if (slot == 0U) {
    return readSample(out);
  }

  const uint8_t msbReg = static_cast<uint8_t>(cmd::REG_RESULT + (slot * 2U));
  return _readSampleAt(msbReg, out);
}

Status OPT4001::getLastSample(Sample& out) const {
  if (!_lastSampleValid) {
    return Status::Error(Err::MEASUREMENT_NOT_READY, "No cached sample");
  }
  out = _lastSample;
  return Status::Ok();
}

uint32_t OPT4001::sampleTimestampMs() const {
  return _lastSampleTimestampMs;
}

uint32_t OPT4001::sampleAgeMs(uint32_t nowMs) const {
  if (!_lastSampleValid) {
    return 0;
  }
  return elapsedSince(nowMs, _lastSampleTimestampMs);
}

Status OPT4001::readLux(float& lux) {
  Sample sample;
  Status st = readSample(sample);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }
  lux = sample.lux;
  return st;
}

Status OPT4001::readMilliLux(uint32_t& milliLux) {
  uint64_t microLux = 0;
  Status st = readMicroLux(microLux);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }
  milliLux = static_cast<uint32_t>((microLux + 500ULL) / 1000ULL);
  return st;
}

Status OPT4001::readMicroLux(uint64_t& microLux) {
  Sample sample;
  Status st = readSample(sample);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }

  const uint64_t numerator =
      (_config.packageVariant == PackageVariant::PICOSTAR)
          ? cmd::MICRO_LUX_NUMERATOR_PICOSTAR
          : cmd::MICRO_LUX_NUMERATOR_SOT_5X3;
  microLux = (static_cast<uint64_t>(sample.adcCodes) * numerator + 5ULL) / 10ULL;
  return st;
}

Status OPT4001::readBlocking(Sample& out, uint32_t timeoutMs) {
  return readFreshBlocking(out, Mode::ONE_SHOT, timeoutMs);
}

Status OPT4001::readBlocking(Sample& out, Mode mode, uint32_t timeoutMs) {
  return readFreshBlocking(out, mode, timeoutMs);
}

Status OPT4001::readFreshBlocking(Sample& out, uint32_t timeoutMs) {
  return readFreshBlocking(out, Mode::ONE_SHOT, timeoutMs);
}

Status OPT4001::readFreshBlocking(Sample& out, Mode mode, uint32_t timeoutMs) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.nowMs == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "Blocking reads require Config::nowMs");
  }
  if (_config.mode != Mode::CONTINUOUS && !isOneShotMode(mode)) {
    return Status::Error(Err::INVALID_PARAM, "Mode must be a one-shot mode");
  }
  const Status access = _checkTrackedAccess();
  if (!access.ok()) {
    return access;
  }
  if (_deviceStateLost) {
    return deviceStateLostStatus();
  }
  if (_config.mode != Mode::CONTINUOUS) {
    const Status st = startConversion(mode);
    // BUSY can also mean the adapter refused to start a conversion.
    const bool alreadyPending = st.is(Err::BUSY) && _conversionStarted && !_oneShotUnproven;
    if (!st.inProgress() && !alreadyPending) {
      return st;
    }
  }

  uint32_t lastMs = _nowMs();
  uint32_t remainingMs = timeoutMs;
  uint32_t stalled = 0;
  while (remainingMs != 0U) {
    const uint32_t nowMs = _nowMs();
    // A single elapsed-from-start value can wrap past UINT32_MAX between polls.
    const uint32_t deltaMs = elapsedSince(nowMs, lastMs);
    if (deltaMs >= remainingMs) {
      break;
    }
    if (deltaMs != 0U) {
      remainingMs -= deltaMs;
      lastMs = nowMs;
      stalled = 0;
    } else if (++stalled >= CLOCK_STALL_ITERATIONS) {
      return Status::Error(Err::INVALID_CONFIG, "Config::nowMs is not advancing");
    }
    const Status st = readSample(out);
    if (st.ok() || st.code == Err::CRC_ERROR) {
      return st;
    }
    if (st.code != Err::MEASUREMENT_NOT_READY) {
      return st;
    }
    _cooperativeYield();
  }
  return Status::Error(Err::TIMEOUT, "Fresh sample timeout");
}

Status OPT4001::readBlockingLux(float& lux, uint32_t timeoutMs) {
  return readBlockingLux(lux, Mode::ONE_SHOT, timeoutMs);
}

Status OPT4001::readBlockingLux(float& lux, Mode mode, uint32_t timeoutMs) {
  Sample sample;
  Status st = readBlocking(sample, mode, timeoutMs);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }
  lux = sample.lux;
  return st;
}

Status OPT4001::tryReadSample(Sample& out, bool& didRead) {
  return tryReadFreshSample(out, didRead);
}

Status OPT4001::tryReadFreshSample(Sample& out, bool& didRead) {
  const Status st = readSample(out);
  didRead = st.ok() || st.is(Err::CRC_ERROR);
  return st.is(Err::MEASUREMENT_NOT_READY) ? Status::Ok() : st;
}

Status OPT4001::tryReadLux(float& lux, bool& didRead) {
  Sample sample;
  Status st = tryReadSample(sample, didRead);
  if (!st.ok() && st.code != Err::CRC_ERROR) {
    return st;
  }
  if (didRead) {
    lux = sample.lux;
  }
  return st;
}

// ============================================================================
// Flags / Status
// ============================================================================

Status OPT4001::readFlags(Flags& out) {
  uint16_t raw = 0;
  Status st = readFlagsRaw(raw);
  if (!st.ok()) {
    return st;
  }

  out.raw = raw;
  out.overload = (raw & cmd::MASK_OVERLOAD_FLAG) != 0;
  out.conversionReady = (raw & cmd::MASK_CONVERSION_READY_FLAG) != 0;
  out.highThreshold = (raw & cmd::MASK_FLAG_H) != 0;
  out.lowThreshold = (raw & cmd::MASK_FLAG_L) != 0;

  return Status::Ok();
}

Status OPT4001::readFlagsRaw(uint16_t& value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  uint16_t raw = 0;
  const Status st = _readRegister16Tracked(cmd::REG_FLAGS, raw);
  if (st.ok()) {
    value = static_cast<uint16_t>(raw | _keptFlags);
    _keptFlags = 0;
  }
  return st;
}

Status OPT4001::clearConversionReadyFlag() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  Status st = _writeRegister16Tracked(cmd::REG_FLAGS, 0x0001);
  if (st.ok()) {
    _clearReadinessEvidence();
  }
  return st;
}

Status OPT4001::clearFlags() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  Flags flags;
  Status st = readFlags(flags);
  if (st.ok()) {
    _clearReadinessEvidence();
  }
  return st;
}

Status OPT4001::readIntPinAsserted(bool& asserted) const {
  asserted = false;
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.packageVariant != PackageVariant::SOT_5X3) {
    return Status::Error(Err::INVALID_CONFIG, "INT pin unavailable on PicoStar package");
  }
  if (_config.intPin < 0 || _config.gpioRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "INT GPIO hook not configured");
  }

  const bool levelHigh = _config.gpioRead(_config.intPin, _config.gpioUser);
  asserted = (_config.interruptPolarity == InterruptPolarity::ACTIVE_HIGH)
                 ? levelHigh
                 : !levelHigh;
  return Status::Ok();
}

// ============================================================================
// Configuration
// ============================================================================

Status OPT4001::setPackageVariant(PackageVariant variant) {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  if (!isValidPackageVariant(variant)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid package variant");
  }
  if (!isValidAddress(_config.i2cAddress, variant)) {
    return Status::Error(Err::INVALID_PARAM, "Current I2C address invalid for package");
  }
  if (variant == PackageVariant::PICOSTAR &&
      (_config.intPin >= 0 || _config.gpioRead != nullptr)) {
    return Status::Error(Err::INVALID_CONFIG,
                         "PicoStar package has no INT pin");
  }
  _config.packageVariant = variant;
  return Status::Ok();
}

Status OPT4001::setRange(Range range) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidRange(range)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid range");
  }
  const Config oldConfig = _config;
  _config.range = range;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setConversionTime(ConversionTime time) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidConversionTime(time)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid conversion time");
  }
  const Config oldConfig = _config;
  _config.conversionTime = time;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setMode(Mode mode) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isStableMode(mode)) {
    return Status::Error(Err::INVALID_PARAM, "Use startConversion() for one-shot modes");
  }
  const Config oldConfig = _config;
  _config.mode = mode;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setQuickWake(bool enable) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  const Config oldConfig = _config;
  _config.quickWake = enable;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setVerifyCrc(bool enable) {
  if (_pollJob != PollJob::NONE) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  _config.verifyCrc = enable;
  return Status::Ok();
}

Status OPT4001::setInterruptLatch(InterruptLatch latch) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidInterruptLatch(latch)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid interrupt latch");
  }
  const Config oldConfig = _config;
  _config.interruptLatch = latch;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setInterruptPolarity(InterruptPolarity polarity) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidInterruptPolarity(polarity)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid interrupt polarity");
  }
  const Config oldConfig = _config;
  _config.interruptPolarity = polarity;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setFaultCount(FaultCount count) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidFaultCount(count)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid fault count");
  }
  const Config oldConfig = _config;
  _config.faultCount = count;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setIntDirection(IntDirection direction) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidIntDirection(direction)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid INT direction");
  }
  const Config oldConfig = _config;
  _config.intDirection = direction;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setIntConfig(IntConfig config) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidIntConfig(config)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid INT configuration");
  }
  const Config oldConfig = _config;
  _config.intConfig = config;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setBurstMode(bool enable) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  const Config oldConfig = _config;
  _config.burstMode = enable;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::setThresholds(const Threshold& low, const Threshold& high) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!_thresholdValid(low) || !_thresholdValid(high)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid threshold");
  }

  return _writeThresholds(low, high);
}

Status OPT4001::getThresholds(Threshold& low, Threshold& high) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  uint16_t lowRaw = 0;
  uint16_t highRaw = 0;
  Status st = _readRegister16Tracked(cmd::REG_THRESHOLD_L, lowRaw);
  if (!st.ok()) {
    return st;
  }
  st = _readRegister16Tracked(cmd::REG_THRESHOLD_H, highRaw);
  if (!st.ok()) {
    return st;
  }

  low.exponent = static_cast<uint8_t>((lowRaw & cmd::MASK_THRESHOLD_EXPONENT) >>
                                      cmd::BIT_THRESHOLD_EXPONENT);
  low.result = lowRaw & cmd::MASK_THRESHOLD_RESULT;
  high.exponent = static_cast<uint8_t>((highRaw & cmd::MASK_THRESHOLD_EXPONENT) >>
                                       cmd::BIT_THRESHOLD_EXPONENT);
  high.result = highRaw & cmd::MASK_THRESHOLD_RESULT;
  return Status::Ok();
}

Status OPT4001::getThresholdsLux(float& lowLux, float& highLux) {
  Threshold low;
  Threshold high;
  Status st = getThresholds(low, high);
  if (!st.ok()) {
    return st;
  }
  lowLux = thresholdToLux(low);
  highLux = thresholdToLux(high);
  return Status::Ok();
}

Status OPT4001::setThresholdsLux(float lowLux, float highLux) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  Threshold low;
  Threshold high;
  Status st = luxToThreshold(lowLux, low);
  if (!st.ok()) {
    return st;
  }
  st = luxToThreshold(highLux, high);
  if (!st.ok()) {
    return st;
  }
  return setThresholds(low, high);
}

Status OPT4001::configureMeasurement(Range range,
                                     ConversionTime time,
                                     Mode mode,
                                     bool quickWake) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidRange(range)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid range");
  }
  if (!isValidConversionTime(time)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid conversion time");
  }
  if (!isStableMode(mode)) {
    return Status::Error(Err::INVALID_PARAM, "Mode must be POWER_DOWN or CONTINUOUS");
  }

  const Config oldConfig = _config;
  _config.range = range;
  _config.conversionTime = time;
  _config.mode = mode;
  _config.quickWake = quickWake;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::restoreDefaultThresholds() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }

  const Threshold low{
      static_cast<uint8_t>((cmd::THRESHOLD_L_RESET & cmd::MASK_THRESHOLD_EXPONENT) >>
                           cmd::BIT_THRESHOLD_EXPONENT),
      static_cast<uint16_t>(cmd::THRESHOLD_L_RESET & cmd::MASK_THRESHOLD_RESULT)};
  const Threshold high{
      static_cast<uint8_t>((cmd::THRESHOLD_H_RESET & cmd::MASK_THRESHOLD_EXPONENT) >>
                           cmd::BIT_THRESHOLD_EXPONENT),
      static_cast<uint16_t>(cmd::THRESHOLD_H_RESET & cmd::MASK_THRESHOLD_RESULT)};
  return setThresholds(low, high);
}

Status OPT4001::enableThresholdInterrupt(const Threshold& low, const Threshold& high) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.packageVariant != PackageVariant::SOT_5X3) {
    return Status::Error(Err::INVALID_CONFIG,
                         "Threshold INT requires SOT-5X3 package");
  }
  if (!_thresholdValid(low) || !_thresholdValid(high)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid threshold");
  }
  uint64_t lowCodes = 0;
  uint64_t highCodes = 0;
  Status st = thresholdToAdcCodes(low, lowCodes);
  if (!st.ok()) {
    return st;
  }
  st = thresholdToAdcCodes(high, highCodes);
  if (!st.ok()) {
    return st;
  }
  if (lowCodes > highCodes) {
    return Status::Error(Err::INVALID_PARAM, "Low threshold must be <= high threshold");
  }

  const Config oldConfig = _config;
  _config.intDirection = IntDirection::PIN_OUTPUT;
  _config.intConfig = IntConfig::THRESHOLD;
  st = _applyConfig(low, high);
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::enableThresholdInterruptLux(float lowLux, float highLux) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (lowLux > highLux) {
    return Status::Error(Err::INVALID_PARAM, "Low lux threshold must be <= high lux threshold");
  }

  Threshold low;
  Threshold high;
  Status st = luxToThreshold(lowLux, low);
  if (!st.ok()) {
    return st;
  }
  st = luxToThreshold(highLux, high);
  if (!st.ok()) {
    return st;
  }
  return enableThresholdInterrupt(low, high);
}

Status OPT4001::enableConversionReadyInterrupt() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.packageVariant != PackageVariant::SOT_5X3) {
    return Status::Error(Err::INVALID_CONFIG,
                         "Conversion INT requires SOT-5X3 package");
  }

  const Config oldConfig = _config;
  _config.intDirection = IntDirection::PIN_OUTPUT;
  _config.intConfig = IntConfig::EVERY_CONVERSION;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::enableFifoFullInterrupt() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.packageVariant != PackageVariant::SOT_5X3) {
    return Status::Error(Err::INVALID_CONFIG,
                         "FIFO INT requires SOT-5X3 package");
  }

  const Config oldConfig = _config;
  _config.intDirection = IntDirection::PIN_OUTPUT;
  _config.intConfig = IntConfig::FIFO_FULL;
  Status st = _applyConfig();
  if (!st.ok()) {
    _config = oldConfig;
  }
  return st;
}

Status OPT4001::readConfiguration(uint16_t& value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  return _readRegister16Tracked(cmd::REG_CONFIGURATION, value);
}

Status OPT4001::readConfiguration(ConfigurationInfo& out) {
  uint16_t raw = 0;
  Status st = readConfiguration(raw);
  if (!st.ok()) {
    return st;
  }
  decodeConfiguration(raw, out);
  return Status::Ok();
}

Status OPT4001::writeConfiguration(uint16_t value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if ((value & cmd::MASK_CONFIGURATION_RESERVED) != 0) {
    return Status::Error(Err::INVALID_PARAM, "Configuration reserved bit must be 0");
  }

  const Range range =
      static_cast<Range>((value & cmd::MASK_RANGE) >> cmd::BIT_RANGE);
  const ConversionTime convTime =
      static_cast<ConversionTime>((value & cmd::MASK_CONVERSION_TIME) >>
                                  cmd::BIT_CONVERSION_TIME);
  const Mode mode =
      static_cast<Mode>((value & cmd::MASK_MODE) >> cmd::BIT_MODE);
  const InterruptLatch latch =
      static_cast<InterruptLatch>((value & cmd::MASK_LATCH) >> cmd::BIT_LATCH);
  const InterruptPolarity polarity =
      static_cast<InterruptPolarity>((value & cmd::MASK_INT_POL) >> cmd::BIT_INT_POL);
  const FaultCount faultCount =
      static_cast<FaultCount>((value & cmd::MASK_FAULT_COUNT) >> cmd::BIT_FAULT_COUNT);

  if (!isValidRange(range) ||
      !isValidConversionTime(convTime) ||
      !isValidMode(mode) ||
      !isValidInterruptLatch(latch) ||
      !isValidInterruptPolarity(polarity) ||
      !isValidFaultCount(faultCount)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid configuration value");
  }
  if (isOneShotMode(mode)) {
    const Status access = _checkOneShotStart();
    if (!access.ok()) {
      return access;
    }
  }

  Status st = _writeRegister16Tracked(cmd::REG_CONFIGURATION, value);
  if (!st.ok()) {
    if (writeMayHaveReachedDevice(st.code)) {
      _markHardwareConfigDirty(st);
    }
    return st;
  }

  _config.quickWake = (value & cmd::MASK_QWAKE) != 0;
  _config.range = range;
  _config.conversionTime = convTime;
  _config.interruptLatch = latch;
  _config.interruptPolarity = polarity;
  _config.faultCount = faultCount;
  if (isOneShotMode(mode)) {
    _config.mode = Mode::POWER_DOWN;
    _recordOneShot(mode, false);
    return Status{Err::IN_PROGRESS, 0, "Conversion started"};
  }

  _config.mode = mode;
  _readinessRetryArmed = false;
  _oneShotUnproven = false;
  _clearReadinessEvidence();
  _pendingMode = Mode::POWER_DOWN;
  _conversionStarted = mode == Mode::CONTINUOUS;
  _conversionStartMs = 0;
  if (_conversionStarted) {
    _startWait();
  }
  return Status::Ok();
}

Status OPT4001::readIntConfiguration(uint16_t& value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  return _readRegister16Tracked(cmd::REG_INT_CONFIGURATION, value);
}

Status OPT4001::readIntConfiguration(IntConfigurationInfo& out) {
  uint16_t raw = 0;
  Status st = readIntConfiguration(raw);
  if (!st.ok()) {
    return st;
  }
  decodeIntConfiguration(raw, out);
  return Status::Ok();
}

Status OPT4001::writeIntConfiguration(uint16_t value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if ((value & cmd::MASK_INTCFG_FIXED) != cmd::INTCFG_FIXED_BITS) {
    return Status::Error(Err::INVALID_PARAM, "INT configuration fixed pattern mismatch");
  }
  if ((value & cmd::MASK_INTCFG_RESERVED) != 0) {
    return Status::Error(Err::INVALID_PARAM, "INT configuration reserved bit must be 0");
  }

  const IntDirection direction =
      static_cast<IntDirection>((value & cmd::MASK_INT_DIR) >> cmd::BIT_INT_DIR);
  const IntConfig config =
      static_cast<IntConfig>((value & cmd::MASK_INT_CFG) >> cmd::BIT_INT_CFG);
  if (!isValidIntDirection(direction) || !isValidIntConfig(config)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid INT configuration value");
  }

  Status st = _writeRegister16Tracked(cmd::REG_INT_CONFIGURATION, value);
  if (!st.ok()) {
    if (writeMayHaveReachedDevice(st.code)) {
      _markHardwareConfigDirty(st);
    }
    return st;
  }

  _config.intDirection = direction;
  _config.intConfig = config;
  _config.burstMode = (value & cmd::MASK_I2C_BURST) != 0;
  if (_config.mode == Mode::CONTINUOUS) {
    _startWait();
  }
  return Status::Ok();
}

// ============================================================================
// Raw Register Access
// ============================================================================

Status OPT4001::readRegisters(uint8_t startReg, uint8_t* buf, size_t len) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (buf == nullptr || len == 0) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register block buffer");
  }
  if (!isValidPublicRegisterBlock(startReg, len)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register block");
  }
  // A block that fails half way must not change the caller's buffer. The
  // longest valid block holds the registers 0x00 to 0x0C.
  uint8_t block[(cmd::REG_FLAGS + 1U) * 2U] = {};
  if (_hwBurstEnabled) {
    const Status st = _i2cWriteReadTracked(&startReg, 1, block, len);
    if (!st.ok()) {
      return st;
    }
    // An odd last byte is not a whole register word.
    for (size_t offset = 0; offset + 1U < len; offset += 2U) {
      _observeRegister(static_cast<uint8_t>(startReg + (offset / 2U)),
                       static_cast<uint16_t>((block[offset] << 8) | block[offset + 1U]));
    }
  } else {
    for (size_t offset = 0; offset < len; offset += 2U) {
      uint16_t value = 0;
      const Status st =
          _readRegister16Tracked(static_cast<uint8_t>(startReg + (offset / 2U)), value);
      if (!st.ok()) {
        return st;
      }
      block[offset] = static_cast<uint8_t>(value >> 8);
      block[offset + 1U] = static_cast<uint8_t>(value & 0xFFU);
    }
  }
  for (size_t i = 0; i < len; ++i) {
    buf[i] = block[i];
  }
  return Status::Ok();
}

Status OPT4001::readRegister16(uint8_t reg, uint16_t& value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  return _readRegister16Tracked(reg, value);
}

Status OPT4001::writeRegister16(uint8_t reg, uint16_t value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  Status st = _writeRegister16Tracked(reg, value);
  if (st.ok() && reg == cmd::REG_FLAGS && value != 0U) {
    _clearReadinessEvidence();
  }
  if (rawWriteCanDirtyCachedSettings(reg) && writeMayHaveReachedDevice(st.code)) {
    if (st.ok()) {
      if (!_hardwareConfigDirty) {
        _hardwareConfigDirty = true;
        _hardwareConfigDirtyError = Status::Ok();
      }
    } else {
      _markHardwareConfigDirty(st);
    }
  }
  return st;
}

Status OPT4001::_readRegister16Tracked(uint8_t reg, uint16_t& value) {
  if (!isValidPublicRegisterAddress(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register address");
  }
  uint8_t rx[2] = {0, 0};
  Status st = _i2cWriteReadTracked(&reg, 1, rx, sizeof(rx));
  if (!st.ok()) {
    return st;
  }
  value = static_cast<uint16_t>((rx[0] << 8) | rx[1]);
  _observeRegister(reg, value);
  return Status::Ok();
}

void OPT4001::_observeRegister(uint8_t reg, uint16_t value) {
  if (reg == cmd::REG_FLAGS) {
    _captureReadinessFromFlags(value);
  } else if (reg == cmd::REG_INT_CONFIGURATION) {
    _hwBurstEnabled = (value & cmd::MASK_I2C_BURST) != 0U;
  }
  uint16_t expected = 0;
  if (!_expectedSetting(reg, expected)) {
    return;
  }
  if (reg == cmd::REG_CONFIGURATION && (value & cmd::MASK_MODE) != cmd::MASK_MODE) {
    value &= static_cast<uint16_t>(~cmd::MASK_MODE);  // A one-shot can still run.
  }
  if (value != expected) {
    // The chip restarted or somebody else wrote to it. Then no setting is sure.
    _loseDeviceState(
        Status::Error(Err::CONFIG_UNKNOWN, "Sensor does not hold the settings", reg));
  }
}

bool OPT4001::_expectedSetting(uint8_t reg, uint16_t& value) const {
  if (!_initialized || _hardwareConfigDirty) {
    return false;
  }
  switch (reg) {
    case cmd::REG_THRESHOLD_L: value = _packThreshold(_config.lowThreshold); return true;
    case cmd::REG_THRESHOLD_H: value = _packThreshold(_config.highThreshold); return true;
    case cmd::REG_CONFIGURATION: value = _buildConfigurationRegister(_config.mode); return true;
    case cmd::REG_INT_CONFIGURATION: value = _buildIntConfigurationRegister(); return true;
    default: return false;
  }
}

uint8_t OPT4001::_restartCheckRegister(const Sample& sample) const {
  // Darkness gives two zero words, and so does a chip that has restarted. One
  // setting that differs from its reset value tells them apart.
  if (sample.resultReg != cmd::RESULT_RESET ||
      sample.resultLsbCrcReg != cmd::RESULT_LSB_CRC_RESET) {
    return 0;
  }
  static constexpr uint16_t RESET_VALUES[] = {
      cmd::THRESHOLD_L_RESET, cmd::THRESHOLD_H_RESET, cmd::CONFIGURATION_RESET,
      cmd::INT_CONFIGURATION_RESET};
  for (uint8_t reg = cmd::REG_THRESHOLD_L; reg <= cmd::REG_INT_CONFIGURATION; ++reg) {
    uint16_t value = 0;
    if (_expectedSetting(reg, value) && value != RESET_VALUES[reg - cmd::REG_THRESHOLD_L]) {
      return reg;
    }
  }
  return 0;
}

Status OPT4001::_checkRestart(const Sample& sample) {
  const uint8_t reg = _restartCheckRegister(sample);
  if (reg == 0U) {
    return Status::Ok();
  }
  uint16_t value = 0;
  const Status st = _readRegister16Tracked(reg, value);
  return st.ok() && _deviceStateLost ? deviceStateLostStatus() : st;
}

Status OPT4001::_writeRegister16Tracked(uint8_t reg, uint16_t value) {
  if (!isValidPublicRegisterAddress(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register address");
  }
  const uint8_t tx[3] = {
    reg,
    static_cast<uint8_t>((value >> 8) & 0xFF),
    static_cast<uint8_t>(value & 0xFF)
  };
  const Status st = _i2cWriteTracked(tx, sizeof(tx));
  if (!writeMayHaveReachedDevice(st.code)) {
    return st;
  }
  if (reg == cmd::REG_CONFIGURATION) {
    const Mode mode = static_cast<Mode>((value & cmd::MASK_MODE) >> cmd::BIT_MODE);
    if (st.ok()) {
      _shotAbandoned = false;
    }
    if (_pendingMode != Mode::POWER_DOWN) {
      // A raw write or a failed setter may have stopped the shot. Successful
      // typed setters explicitly replace this state when they commit.
      _oneShotUnproven = true;
      _readinessRetryArmed = false;
    } else if (isOneShotMode(mode)) {
      _recordOneShot(mode, true);  // startConversion() knows more after success.
    }
  }
  if (reg == cmd::REG_INT_CONFIGURATION) {
    // A failed write may have reached hardware: fall back to single registers.
    _hwBurstEnabled = st.ok() && (value & cmd::MASK_I2C_BURST) != 0U;
  }
  return st;
}

// ============================================================================
// Utility
// ============================================================================

void OPT4001::decodeDeviceId(uint16_t raw, DeviceIdInfo& out) const {
  out.raw = raw;
  out.didh = static_cast<uint16_t>(raw & cmd::MASK_DIDH);
  out.didl = static_cast<uint8_t>((raw & cmd::MASK_DIDL) >> cmd::BIT_DIDL);
  out.reservedBitsClear = (raw & cmd::MASK_DEVICE_ID_RESERVED) == 0U;
  out.matchesExpected = out.reservedBitsClear &&
                        (out.didh == cmd::DIDH_EXPECTED) &&
                        (out.didl == cmd::DIDL_EXPECTED);
}

Status OPT4001::_validateDeviceId(uint16_t raw) const {
  DeviceIdInfo info;
  decodeDeviceId(raw, info);
  if (!info.matchesExpected) {
    return Status::Error(Err::DEVICE_ID_MISMATCH, "Unexpected device ID", raw);
  }
  return Status::Ok();
}

Status OPT4001::_refreshReadinessEvidence(bool& ready) {
  ready = false;
  const Status access = _checkTrackedAccess();
  if (!access.ok()) {
    return access;
  }
  if (_deviceStateLost) {
    return deviceStateLostStatus();
  }
  if (_waitExpired) {
    // First, because an older result that nobody has read can still stand there.
    _waitExpired = false;
    return Status::Error(Err::TIMEOUT, "No measurement within the time limit");
  }
  // Read the clock before the look: a measurement can end right after it, and
  // the task can rest there beyond the limit.
  const uint32_t nowMs = _nowMs();
  if (!_conversionReady && _readinessProbeDue(nowMs)) {
    const Status st = _probeReadiness();
    if (!st.ok()) {
      return st;
    }
  }
  ready = _conversionReady;
  if (!ready && _expireWait(nowMs)) {
    if (_config.mode == Mode::CONTINUOUS) {
      // A chip that has restarted stays in power-down.
      uint16_t raw = 0;
      const Status st = _readRegister16Tracked(cmd::REG_CONFIGURATION, raw);
      if (!st.ok()) {
        return st;
      }
      if (_deviceStateLost) {
        return deviceStateLostStatus();
      }
    }
    return Status::Error(Err::TIMEOUT, "No measurement within the time limit");
  }
  return Status::Ok();
}

void OPT4001::_startWait() {
  _conversionStartMs = _nowMs();
  _waitExpired = false;
  _staleLooks = 0;
  // Readiness needs proof from the sensor, so an early look does no harm. Only
  // the FIFO gate relies on time alone. Without a clock hook the newest time can
  // be older than the transfer, so that gate starts with the next given time.
  _waitNeedsTime = _config.nowMs == nullptr && (!_timeBaseValid || _fifoGateApplies());
}

bool OPT4001::_expireWait(uint32_t nowMs) {
  if (!_conversionStarted || _oneShotUnproven || !_timeKnown() ||
      elapsedSince(nowMs, _conversionStartMs) < _readTimeoutMs()) {
    return false;
  }
  if (_pendingMode != Mode::POWER_DOWN) {
    _endShot(true);  // The end of the wait does not prove the end of the conversion.
  } else if (_staleLooks < STALE_LOOKS) {
    return false;
  }
  _startWait();
  return true;
}

bool OPT4001::_readinessProbeDue(uint32_t nowMs) const {
  if (_oneShotUnproven) {
    return true;
  }
  if (!_readinessRetryElapsed(nowMs)) {
    return false;
  }
  if (_pollReadGateElapsed(nowMs)) {
    return true;
  }
  // INT may prompt a mode check or a synchronous counter check. It cannot
  // bypass the initial FLAGS gate or the continuous FIFO history gate.
  return (_pendingMode != Mode::POWER_DOWN ||
          (_lastFreshCounterValid && _pollJob == PollJob::NONE)) &&
         _intFreshEvidenceAsserted();
}

Status OPT4001::_probeReadiness() {
  uint16_t raw = 0;
  if (_pendingMode != Mode::POWER_DOWN) {
    // SBOS993A 8.4.1, Fig. 8-3. Only this trigger's mode identifies its
    // completion. The counter and FLAGS may belong to an unread older result.
    const Status st = _readRegister16Tracked(cmd::REG_CONFIGURATION, raw);
    if (!st.ok()) {
      return st;
    }
    if (_deviceStateLost) {
      return deviceStateLostStatus();
    }
    const Mode mode = static_cast<Mode>((raw & cmd::MASK_MODE) >> cmd::BIT_MODE);
    if (mode == Mode::POWER_DOWN) {
      // An uncertain write could have done nothing or stopped the shot.
      _conversionReady = !_oneShotUnproven;
      _oneShotReady = _conversionReady;
      _oneShotUnproven = false;
      _conversionStarted = false;
      _pendingMode = Mode::POWER_DOWN;
      _readinessRetryArmed = false;
      return Status::Ok();
    }
    _oneShotUnproven = false;
    _pendingMode = mode;
    if (mode == Mode::CONTINUOUS) {
      _endShot(false);  // The trigger never arrived, or a later write replaced it.
    }
  } else if (_lastFreshCounterValid) {
    const Status st = _readRegister16Tracked(cmd::REG_RESULT_LSB_CRC, raw);
    if (!st.ok()) {
      return st;
    }
    const uint8_t counter =
        static_cast<uint8_t>((raw & cmd::MASK_COUNTER) >> cmd::BIT_COUNTER);
    _conversionReady = _sampleCounterIsFresh(counter);
  } else {
    const Status st = _readRegister16Tracked(cmd::REG_FLAGS, raw);
    if (!st.ok()) {
      return st;
    }
    // This read cleared the register. readFlags() still has to report them.
    _keptFlags |= static_cast<uint16_t>(
        raw & (cmd::MASK_OVERLOAD_FLAG | cmd::MASK_FLAG_H | cmd::MASK_FLAG_L));
  }
  if (!_conversionReady) {
    if (_staleLooks < STALE_LOOKS) {
      ++_staleLooks;
    }
    _armReadinessRetry();
  }
  return Status::Ok();
}

void OPT4001::_armReadinessRetry() {
  _readinessRetryMs = _nowMs();
  _readinessRetryArmed = true;
}

void OPT4001::_captureReadinessFromFlags(uint16_t raw) {
  if (_pendingMode == Mode::POWER_DOWN && !_deviceStateLost &&
      (raw & cmd::MASK_CONVERSION_READY_FLAG) != 0U) {
    _conversionReady = true;
  }
}

bool OPT4001::_intFreshEvidenceAsserted() const {
  if (_config.packageVariant != PackageVariant::SOT_5X3 ||
      _config.intPin < 0 ||
      _config.gpioRead == nullptr ||
      _config.intDirection != IntDirection::PIN_OUTPUT) {
    return false;
  }
  if (_config.intConfig != IntConfig::EVERY_CONVERSION &&
      _config.intConfig != IntConfig::FIFO_FULL) {
    return false;
  }

  const bool levelHigh = _config.gpioRead(_config.intPin, _config.gpioUser);
  return (_config.interruptPolarity == InterruptPolarity::ACTIVE_HIGH)
             ? levelHigh
             : !levelHigh;
}

bool OPT4001::_sampleCounterIsFresh(uint8_t counter) const {
  return !_lastFreshCounterValid ||
         ((counter & (cmd::SAMPLE_COUNT_MODULO - 1U)) !=
          (_lastFreshCounter & (cmd::SAMPLE_COUNT_MODULO - 1U)));
}

bool OPT4001::_sampleCounterIsTrusted(const Sample& sample) const {
  // Malformed frames cannot prove counter equality or advance the baseline,
  // even when CRC mismatch reporting is disabled.
  return sample.crcValid && sample.exponent <= RESULT_EXPONENT_MAX;
}

bool OPT4001::_sampleCounterIsDuplicate(const Sample& sample) const {
  return !_oneShotReady && _sampleCounterIsTrusted(sample) && !_sampleCounterIsFresh(sample.counter);
}

void OPT4001::_clearReadinessEvidence() {
  _conversionReady = false;
  _oneShotReady = false;
}

void OPT4001::decodeConfiguration(uint16_t raw, ConfigurationInfo& out) const {
  out.raw = raw;
  out.quickWake = (raw & cmd::MASK_QWAKE) != 0;
  out.reservedBitSet = (raw & cmd::MASK_CONFIGURATION_RESERVED) != 0;
  out.range = static_cast<Range>((raw & cmd::MASK_RANGE) >> cmd::BIT_RANGE);
  out.conversionTime =
      static_cast<ConversionTime>((raw & cmd::MASK_CONVERSION_TIME) >> cmd::BIT_CONVERSION_TIME);
  out.mode = static_cast<Mode>((raw & cmd::MASK_MODE) >> cmd::BIT_MODE);
  out.interruptLatch =
      static_cast<InterruptLatch>((raw & cmd::MASK_LATCH) >> cmd::BIT_LATCH);
  out.interruptPolarity =
      static_cast<InterruptPolarity>((raw & cmd::MASK_INT_POL) >> cmd::BIT_INT_POL);
  out.faultCount =
      static_cast<FaultCount>((raw & cmd::MASK_FAULT_COUNT) >> cmd::BIT_FAULT_COUNT);
  out.valid = !out.reservedBitSet &&
              isValidRange(out.range) &&
              isValidConversionTime(out.conversionTime) &&
              isValidMode(out.mode) &&
              isValidInterruptLatch(out.interruptLatch) &&
              isValidInterruptPolarity(out.interruptPolarity) &&
              isValidFaultCount(out.faultCount);
}

void OPT4001::decodeIntConfiguration(uint16_t raw, IntConfigurationInfo& out) const {
  out.raw = raw;
  out.fixedPatternValid = (raw & cmd::MASK_INTCFG_FIXED) == cmd::INTCFG_FIXED_BITS;
  out.reservedBitSet = (raw & cmd::MASK_INTCFG_RESERVED) != 0;
  out.intDirection =
      static_cast<IntDirection>((raw & cmd::MASK_INT_DIR) >> cmd::BIT_INT_DIR);
  out.intConfig =
      static_cast<IntConfig>((raw & cmd::MASK_INT_CFG) >> cmd::BIT_INT_CFG);
  out.burstMode = (raw & cmd::MASK_I2C_BURST) != 0;
  out.valid = out.fixedPatternValid &&
              !out.reservedBitSet &&
              isValidIntDirection(out.intDirection) &&
              isValidIntConfig(out.intConfig);
}

float OPT4001::adcCodesToLux(uint32_t adcCodes) const {
  return adcCodesToLux64(adcCodes, getLuxLsb());
}

Status OPT4001::rawToAdcCodes(uint8_t exponent, uint32_t mantissa,
                              uint64_t& adcCodes) const {
  adcCodes = 0;
  if (exponent > RESULT_EXPONENT_MAX) {
    return Status::Error(Err::INVALID_PARAM, "Result exponent out of range", exponent);
  }
  if (mantissa > RESULT_MANTISSA_MAX) {
    const int32_t detail =
        (mantissa > static_cast<uint32_t>(INT32_MAX))
            ? INT32_MAX
            : static_cast<int32_t>(mantissa);
    return Status::Error(Err::INVALID_PARAM, "Result mantissa exceeds 20 bits",
                         detail);
  }

  adcCodes = static_cast<uint64_t>(mantissa) << exponent;
  return Status::Ok();
}

Status OPT4001::rawToLux(uint8_t exponent, uint32_t mantissa, float& lux) const {
  uint64_t adcCodes = 0;
  Status st = rawToAdcCodes(exponent, mantissa, adcCodes);
  if (!st.ok()) {
    lux = invalidLuxValue();
    return st;
  }

  lux = adcCodesToLux64(adcCodes, getLuxLsb());
  return Status::Ok();
}

float OPT4001::rawToLux(uint8_t exponent, uint32_t mantissa) const {
  float lux = invalidLuxValue();
  (void)rawToLux(exponent, mantissa, lux);
  return lux;
}

float OPT4001::thresholdToLux(const Threshold& threshold) const {
  uint64_t adcCodes = 0;
  Status st = thresholdToAdcCodes(threshold, adcCodes);
  if (!st.ok()) {
    return invalidLuxValue();
  }
  return adcCodesToLux64(adcCodes, getLuxLsb());
}

float OPT4001::getLuxLsb() const {
  return (_config.packageVariant == PackageVariant::PICOSTAR)
             ? cmd::LUX_LSB_PICOSTAR
             : cmd::LUX_LSB_SOT_5X3;
}

float OPT4001::getRangeFullScaleLux(Range range) const {
  if (!isValidRange(range)) {
    return invalidLuxValue();
  }
  uint8_t index = 8U;
  if (range != Range::AUTO) {
    const uint8_t value = static_cast<uint8_t>(range);
    if (value <= 8U) {
      index = value;
    }
  }
  return (_config.packageVariant == PackageVariant::PICOSTAR)
             ? cmd::RANGE_FULL_SCALE_LUX_PICOSTAR[index]
             : cmd::RANGE_FULL_SCALE_LUX_SOT_5X3[index];
}

float OPT4001::getCurrentFullScaleLux() const {
  return getRangeFullScaleLux(_config.range);
}

float OPT4001::getSampleFullScaleLux(const Sample& sample) const {
  if (sample.exponent > RESULT_EXPONENT_MAX) {
    return invalidLuxValue();
  }
  return getRangeFullScaleLux(static_cast<Range>(sample.exponent));
}

uint8_t OPT4001::getEffectiveBits(ConversionTime time) const {
  if (!isValidConversionTime(time)) {
    return 0;
  }
  return cmd::CONVERSION_EFFECTIVE_BITS[static_cast<uint8_t>(time)];
}

uint8_t OPT4001::getEffectiveBits() const {
  return getEffectiveBits(_config.conversionTime);
}

float OPT4001::getRangeResolutionLux(Range range, ConversionTime time) const {
  if (!isValidRange(range) || !isValidConversionTime(time)) {
    return invalidLuxValue();
  }
  const uint8_t effectiveBits = getEffectiveBits(time);

  uint8_t exponent = 8U;
  if (range != Range::AUTO) {
    const uint8_t value = static_cast<uint8_t>(range);
    if (value <= 8U) {
      exponent = value;
    }
  }

  const uint8_t paddedBits = static_cast<uint8_t>(20U - effectiveBits);
  const uint64_t adcStep = 1ULL << (paddedBits + exponent);
  return adcCodesToLux64(adcStep, getLuxLsb());
}

float OPT4001::getCurrentResolutionLux() const {
  return getRangeResolutionLux(_config.range, _config.conversionTime);
}

float OPT4001::getSampleResolutionLux(const Sample& sample) const {
  if (sample.exponent > RESULT_EXPONENT_MAX) {
    return invalidLuxValue();
  }
  return getRangeResolutionLux(static_cast<Range>(sample.exponent),
                               _config.conversionTime);
}

uint32_t OPT4001::getConversionTimeUs() const {
  if (!isValidConversionTime(_config.conversionTime)) {
    return 0U;
  }
  return cmd::CONVERSION_TIME_US[static_cast<uint8_t>(_config.conversionTime)];
}

uint32_t OPT4001::getConversionTimeMs() const {
  if (!isValidConversionTime(_config.conversionTime)) {
    return 0U;
  }
  return cmd::CONVERSION_TIME_MS_CEIL[static_cast<uint8_t>(_config.conversionTime)];
}

uint32_t OPT4001::getOneShotBudgetUs(Mode mode) const {
  if (!isOneShotMode(mode)) {
    return 0U;
  }
  uint32_t budgetUs = getConversionTimeUs();
  if (!_config.quickWake) {
    budgetUs += cmd::ONE_SHOT_STANDBY_US;
  }
  if (mode == Mode::ONE_SHOT_FORCED_AUTO) {
    budgetUs += cmd::FORCED_AUTO_RANGE_EXTRA_US;
  }
  return budgetUs;
}

uint32_t OPT4001::getOneShotBudgetMs(Mode mode) const {
  return ceilUsToMs(getOneShotBudgetUs(mode));
}

Status OPT4001::luxToThreshold(float lux, Threshold& out) const {
  if (!std::isfinite(lux) || lux < 0.0f) {
    return Status::Error(Err::INVALID_PARAM, "Lux threshold must be finite and >= 0");
  }

  if (lux > adcCodesToLux64(THRESHOLD_ADC_CODES_MAX, getLuxLsb())) {
    return Status::Error(Err::INVALID_PARAM, "Lux threshold exceeds register range");
  }

  const double scaledCodes =
      static_cast<double>(lux) / static_cast<double>(getLuxLsb());
  double bestError = std::numeric_limits<double>::infinity();
  for (uint8_t exponent = 0; exponent <= cmd::THRESHOLD_EXPONENT_MAX; ++exponent) {
    const uint8_t shift = static_cast<uint8_t>(THRESHOLD_SHIFT_BASE + exponent);
    const uint64_t quantum = 1ULL << shift;
    uint64_t result = static_cast<uint64_t>(
        (scaledCodes / static_cast<double>(quantum)) + 0.5);
    if (result > cmd::THRESHOLD_RESULT_MAX) {
      result = cmd::THRESHOLD_RESULT_MAX;
    }
    const double representedCodes = static_cast<double>(result * quantum);
    const double error = std::fabs(representedCodes - scaledCodes);
    if (error < bestError) {
      bestError = error;
      out.exponent = exponent;
      out.result = static_cast<uint16_t>(result);
    }
  }
  return Status::Ok();
}

Status OPT4001::thresholdToAdcCodes(const Threshold& threshold,
                                    uint64_t& adcCodes) const {
  adcCodes = 0;
  if (!_thresholdValid(threshold)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid threshold");
  }

  adcCodes = static_cast<uint64_t>(threshold.result) <<
             (THRESHOLD_SHIFT_BASE + threshold.exponent);
  return Status::Ok();
}

uint32_t OPT4001::thresholdToAdcCodes(const Threshold& threshold) const {
  uint64_t adcCodes = 0;
  Status st = thresholdToAdcCodes(threshold, adcCodes);
  if (!st.ok() || adcCodes > static_cast<uint64_t>(UINT32_MAX)) {
    return UINT32_MAX;
  }
  return static_cast<uint32_t>(adcCodes);
}

uint8_t OPT4001::sampleCounterDelta(uint8_t previousCounter, uint8_t currentCounter) const {
  return static_cast<uint8_t>((currentCounter - previousCounter) &
                              (cmd::SAMPLE_COUNT_MODULO - 1U));
}

// ============================================================================
// Transport Wrappers
// ============================================================================

Status OPT4001::_i2cWriteReadRaw(const uint8_t* txBuf, size_t txLen,
                                 uint8_t* rxBuf, size_t rxLen) {
  if (_config.i2cWriteRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "I2C read callback missing");
  }
  if (txBuf == nullptr || txLen == 0 || rxBuf == nullptr || rxLen == 0) {
    return Status::Error(Err::INVALID_PARAM, "Invalid I2C read parameters");
  }
  return _config.i2cWriteRead(_config.i2cAddress, txBuf, txLen,
                              rxBuf, rxLen, _config.i2cTimeoutMs,
                              _config.i2cUser);
}

Status OPT4001::_i2cWriteRawAddr(uint8_t addr, const uint8_t* buf, size_t len) {
  if (_config.i2cWrite == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "I2C write callback missing");
  }
  if (buf == nullptr || len == 0) {
    return Status::Error(Err::INVALID_PARAM, "Invalid I2C write parameters");
  }
  return _config.i2cWrite(addr, buf, len,
                          _config.i2cTimeoutMs, _config.i2cUser);
}

Status OPT4001::_i2cWriteRaw(const uint8_t* buf, size_t len) {
  return _i2cWriteRawAddr(_config.i2cAddress, buf, len);
}

Status OPT4001::_checkTrackedAccess() const {
  if (_pollJob != PollJob::NONE && !_pollExecuting) {
    return Status::Error(Err::BUSY, "Poll job already active");
  }
  return Status::Ok();
}

Status OPT4001::_i2cWriteReadTracked(const uint8_t* txBuf, size_t txLen,
                                     uint8_t* rxBuf, size_t rxLen) {
  const Status access = _checkTrackedAccess();
  if (!access.ok()) {
    return access;
  }
  return _updateHealth(_i2cWriteReadRaw(txBuf, txLen, rxBuf, rxLen));
}

Status OPT4001::_i2cWriteTracked(const uint8_t* buf, size_t len) {
  return _i2cWriteTrackedAddr(_config.i2cAddress, buf, len);
}

Status OPT4001::_i2cWriteTrackedAddr(uint8_t addr, const uint8_t* buf, size_t len) {
  const Status access = _checkTrackedAccess();
  if (!access.ok()) {
    return access;
  }
  const Status st = _i2cWriteRawAddr(addr, buf, len);
  if (addr == cmd::GENERAL_CALL_ADDRESS && writeMayHaveReachedDevice(st.code)) {
    _hwBurstEnabled = false;
    if (!st.ok()) {
      _loseDeviceState(st);
    }
  }
  return _updateHealth(st);
}

// ============================================================================
// Register Access
// ============================================================================

Status OPT4001::_readRegister16Raw(uint8_t reg, uint16_t& value) {
  uint8_t rx[2] = {0, 0};
  Status st = _i2cWriteReadRaw(&reg, 1, rx, sizeof(rx));
  if (!st.ok()) {
    return st;
  }
  value = static_cast<uint16_t>((rx[0] << 8) | rx[1]);
  return Status::Ok();
}

Status OPT4001::_readSampleAt(uint8_t msbReg, Sample& out) {
  if (_deviceStateLost) {
    return deviceStateLostStatus();
  }
  uint16_t words[2] = {};
  Status st;
  if (_hwBurstEnabled) {
    uint8_t buffer[4] = {};
    st = _i2cWriteReadTracked(&msbReg, 1, buffer, sizeof(buffer));
    words[0] = static_cast<uint16_t>((buffer[0] << 8) | buffer[1]);
    words[1] = static_cast<uint16_t>((buffer[2] << 8) | buffer[3]);
  } else {
    st = _readGuardedRegisters(msbReg, words, 2);
  }
  if (!st.ok()) {
    return st;
  }
  Sample sample;
  const Status decoded = _decodeSampleRegisters(words[0], words[1], sample);
  if (msbReg == cmd::REG_RESULT) {
    st = _checkRestart(sample);
    if (!st.ok()) {
      return st;
    }
  }
  out = sample;
  return decoded;
}

Status OPT4001::_readGuardedRegisters(uint8_t msbReg, uint16_t* words, uint8_t count) {
  // Bracket the MSB and any history reads with the complete LSB/CRC word.
  // Decode only after both observations agree.
  const uint8_t guardReg = static_cast<uint8_t>(msbReg + 1U);
  Status st = _readRegister16Tracked(guardReg, words[1]);
  if (!st.ok()) {
    return st;
  }
  for (uint8_t i = 0; i < count; ++i) {
    if (i == 1) {
      continue;
    }
    st = _readRegister16Tracked(static_cast<uint8_t>(msbReg + i), words[i]);
    if (!st.ok()) {
      return st;
    }
  }
  uint16_t after = 0;
  st = _readRegister16Tracked(guardReg, after);
  if (!st.ok()) {
    return st;
  }
  if (after != words[1]) {
    return Status::Error(Err::MEASUREMENT_NOT_READY, "Result changed during read");
  }
  return Status::Ok();
}

Status OPT4001::_readBurstBlockTracked(BurstFrame& out) {
  if (!_hwBurstEnabled) {
    return Status::Error(Err::INVALID_CONFIG, "Burst read requires proven I2C burst mode");
  }
  const uint8_t reg = cmd::REG_RESULT;
  uint8_t buffer[16] = {};
  Status st = _i2cWriteReadTracked(&reg, 1, buffer, sizeof(buffer));
  if (!st.ok()) {
    return st;
  }

  const uint16_t regs[8] = {
    static_cast<uint16_t>((buffer[0] << 8) | buffer[1]),
    static_cast<uint16_t>((buffer[2] << 8) | buffer[3]),
    static_cast<uint16_t>((buffer[4] << 8) | buffer[5]),
    static_cast<uint16_t>((buffer[6] << 8) | buffer[7]),
    static_cast<uint16_t>((buffer[8] << 8) | buffer[9]),
    static_cast<uint16_t>((buffer[10] << 8) | buffer[11]),
    static_cast<uint16_t>((buffer[12] << 8) | buffer[13]),
    static_cast<uint16_t>((buffer[14] << 8) | buffer[15]),
  };

  return _decodeBurstRegisters(regs, out);
}

Status OPT4001::_decodeBurstRegisters(const uint16_t* regs, BurstFrame& out) const {
  Status aggregate = Status::Ok();
  Status slotStatus = _decodeSampleRegisters(regs[0], regs[1], out.newest);
  (void)mergeSampleDecodeStatus(aggregate, slotStatus);
  slotStatus = _decodeSampleRegisters(regs[2], regs[3], out.fifo0);
  (void)mergeSampleDecodeStatus(aggregate, slotStatus);
  slotStatus = _decodeSampleRegisters(regs[4], regs[5], out.fifo1);
  (void)mergeSampleDecodeStatus(aggregate, slotStatus);
  slotStatus = _decodeSampleRegisters(regs[6], regs[7], out.fifo2);
  (void)mergeSampleDecodeStatus(aggregate, slotStatus);
  return aggregate;
}

Status OPT4001::_decodeSampleRegisters(uint16_t resultReg, uint16_t lsbCrcReg,
                                       Sample& out) const {
  out.resultReg = resultReg;
  out.resultLsbCrcReg = lsbCrcReg;
  out.exponent = static_cast<uint8_t>((resultReg & cmd::MASK_EXPONENT) >> cmd::BIT_EXPONENT);
  out.mantissa = (static_cast<uint32_t>(resultReg & cmd::MASK_RESULT_MSB) << 8) |
                 static_cast<uint32_t>((lsbCrcReg & cmd::MASK_RESULT_LSB) >> cmd::BIT_RESULT_LSB);
  out.counter = static_cast<uint8_t>((lsbCrcReg & cmd::MASK_COUNTER) >> cmd::BIT_COUNTER);
  out.crc = static_cast<uint8_t>(lsbCrcReg & cmd::MASK_CRC);
  out.crcValid = (_computeCrcNibble(out.exponent, out.mantissa, out.counter) == out.crc);

  uint64_t adcCodes = 0;
  Status numericStatus = rawToAdcCodes(out.exponent, out.mantissa, adcCodes);
  out.adcCodes = static_cast<uint32_t>(adcCodes);
  out.lux = numericStatus.ok() ? adcCodesToLux64(adcCodes, getLuxLsb())
                               : invalidLuxValue();

  if (!numericStatus.ok()) {
    // Invalid hardware data is a frame error, not a caller parameter error.
    // Preserve every decoded field and let fresh-read paths consume readiness.
    return Status::Error(Err::CRC_ERROR, "Sample exponent out of range", out.exponent);
  }
  if (_config.verifyCrc && !out.crcValid) {
    return Status::Error(Err::CRC_ERROR, "Sample CRC mismatch", out.crc);
  }
  return numericStatus;
}

// ============================================================================
// Health Tracking
// ============================================================================

Status OPT4001::_updateHealth(const Status& st) {
  if (!_initialized || st.inProgress() || isLocalRefusal(st.code)) {
    return st;
  }
  if (!st.ok()) {
    return _recordFailure(st);
  }

  _lastOkMs = _nowMs();
  _consecutiveFailures = 0;
  if (_totalSuccess < UINT32_MAX) {
    _totalSuccess++;
  }
  _driverState = DriverState::READY;
  return st;
}

Status OPT4001::_recordFailure(const Status& st) {
  _lastErrorMs = _nowMs();
  _lastError = st;
  if (_consecutiveFailures < UINT8_MAX) {
    _consecutiveFailures++;
  }
  if (_totalFailures < UINT32_MAX) {
    _totalFailures++;
  }
  _driverState = (_config.offlineThreshold != 0 &&
                  _consecutiveFailures >= _config.offlineThreshold)
                     ? DriverState::OFFLINE
                     : DriverState::DEGRADED;
  return st;
}

// ============================================================================
// Internal
// ============================================================================

Status OPT4001::_writeThresholds(Threshold low, Threshold high) {
  const uint16_t lowRaw = _packThreshold(low);
  Status st = _writeRegister16Tracked(cmd::REG_THRESHOLD_L, lowRaw);
  if (!st.ok()) {
    if (writeMayHaveReachedDevice(st.code) &&
        (!_initialized || lowRaw != _packThreshold(_config.lowThreshold))) {
      _markHardwareConfigDirty(st);
    }
    return st;
  }
  st = _writeRegister16Tracked(cmd::REG_THRESHOLD_H, _packThreshold(high));
  if (!st.ok()) {
    _markHardwareConfigDirty(st);
    return st;
  }
  _config.lowThreshold = low;
  _config.highThreshold = high;
  return Status::Ok();
}

Status OPT4001::_applyConfig() {
  return _applyConfig(_config.lowThreshold, _config.highThreshold);
}

Status OPT4001::_applyConfig(const Threshold& low, const Threshold& high) {
  Status st = _writeThresholds(low, high);
  if (!st.ok()) {
    return st;
  }
  st = _writeRegister16Tracked(cmd::REG_INT_CONFIGURATION, _buildIntConfigurationRegister());
  if (!st.ok()) {
    _markHardwareConfigDirty(st);
    return st;
  }
  st = _writeRegister16Tracked(cmd::REG_CONFIGURATION, _buildConfigurationRegister(_config.mode));
  if (!st.ok()) {
    _markHardwareConfigDirty(st);
    return st;
  }

  _finishApplyConfig();
  return Status::Ok();
}

Status OPT4001::_pollReadJob(uint8_t& remainingInstructions) {
  while (true) {
    const uint32_t nowMs = _nowMs();
    if (!_pollReadDeadlineArmed) {
      _pollReadStartMs = nowMs;
      _pollReadDeadlineArmed = true;
    }
    if (elapsedSince(nowMs, _pollReadStartMs) >= _readTimeoutMs()) {
      if (_pendingMode != Mode::POWER_DOWN && !_oneShotUnproven) {
        _endShot(true);
      }
      _startWait();
      return _finishPollJob(Status::Error(Err::TIMEOUT, "Fresh read job timeout"));
    }
    if (remainingInstructions == 0U) {
      return _pollInProgressStatus("Poll instruction budget exhausted");
    }

    if (_pollStep == PollStep::WAIT_READY) {
      if (!_conversionReady) {
        if (!_readinessProbeDue(nowMs)) {
          return _pollInProgressStatus("Waiting for readiness probe");
        }
        const bool unproven = _oneShotUnproven;
        const Status st = _probeReadiness();
        --remainingInstructions;
        if (!st.ok()) {
          return _finishPollJob(st);
        }
        if (unproven && !_conversionStarted) {
          return _finishPollJob(Status::Error(Err::MEASUREMENT_NOT_READY, "No confirmed conversion"));
        }
        if (!_conversionReady) {
          return _pollInProgressStatus("Measurement not ready");
        }
      } else if (_pollJob == PollJob::READ_BURST && _fifoGateApplies() &&
                 !_pollReadGateElapsed(nowMs)) {
        // Cached readiness can describe only one conversion.
        return _pollInProgressStatus("Waiting for FIFO history gate");
      }
      _pollStep = PollStep::READ_BURST_BLOCK;
      continue;  // Check the deadline again before starting the block.
    }

    if (_pollStep == PollStep::READ_BURST_BLOCK) {
      _pollReadStatus = _readBurstBlockTracked(_lastBurst);
      --remainingInstructions;
      if (!_pollReadStatus.ok() && _pollReadStatus.code != Err::CRC_ERROR) {
        return _finishPollJob(_pollReadStatus);
      }
      if (_restartCheckRegister(_lastBurst.newest) != 0U) {
        _pollStep = PollStep::CHECK_RESTART;
        continue;
      }
      return _finishReadJob();
    }

    if (_pollStep == PollStep::CHECK_RESTART) {
      const Status st = _checkRestart(_lastBurst.newest);
      --remainingInstructions;
      return st.ok() ? _finishReadJob() : _finishPollJob(st);
    }
    return _finishPollJob(Status::Error(Err::INVALID_CONFIG, "Invalid poll read state"));
  }
}

Status OPT4001::_finishReadJob() {
  if (_sampleCounterIsDuplicate(_lastBurst.newest)) {
    _clearReadinessEvidence();
    return _finishPollJob(Status::Error(Err::MEASUREMENT_NOT_READY, "Measurement not ready"));
  }
  _lastBurstValid = _pollJob == PollJob::READ_BURST;
  _markFreshSampleConsumed(_lastBurst.newest);
  return _finishPollJob(_pollReadStatus);
}

Status OPT4001::_pollConfigJob(uint8_t& remainingInstructions) {
  const bool resetJob = (_pollJob == PollJob::RESET_AND_REAPPLY);
  const bool attachJob = (_pollJob == PollJob::ATTACH);

  while (remainingInstructions > 0U) {
    Status st = Status::Ok();

    if (_pollStep == PollStep::WRITE_THRESHOLD_L) {
      st = _writeRegister16Tracked(cmd::REG_THRESHOLD_L,
                                   _packThreshold(_pollTargetConfig.lowThreshold));
      --remainingInstructions;
      if (!st.ok()) {
        if ((resetJob && _pollResetApplied) ||
            (attachJob && writeMayHaveReachedDevice(st.code))) {
          _markHardwareConfigDirty(st);
        }
        return _finishPollJob(st);
      }
      ++_pollWritesApplied;
      _pollStep = PollStep::WRITE_THRESHOLD_H;
      continue;
    }

    if (_pollStep == PollStep::WRITE_THRESHOLD_H) {
      st = _writeRegister16Tracked(cmd::REG_THRESHOLD_H,
                                   _packThreshold(_pollTargetConfig.highThreshold));
      --remainingInstructions;
      if (!st.ok()) {
        if (_pollWritesApplied > 0U) {
          _markHardwareConfigDirty(st);
        }
        return _finishPollJob(st);
      }
      ++_pollWritesApplied;
      _pollStep = PollStep::WRITE_INT_CONFIG;
      continue;
    }

    if (_pollStep == PollStep::WRITE_INT_CONFIG) {
      st = _writeRegister16Tracked(cmd::REG_INT_CONFIGURATION,
                                   _buildIntConfigurationRegister(_pollTargetConfig));
      --remainingInstructions;
      if (!st.ok()) {
        if (_pollWritesApplied > 0U) {
          _markHardwareConfigDirty(st);
        }
        return _finishPollJob(st);
      }
      ++_pollWritesApplied;
      _pollStep = PollStep::WRITE_CONFIG;
      continue;
    }

    if (_pollStep == PollStep::WRITE_CONFIG) {
      st = _writeRegister16Tracked(cmd::REG_CONFIGURATION,
                                   _buildConfigurationRegister(_pollTargetConfig,
                                                               _pollTargetConfig.mode));
      --remainingInstructions;
      if (!st.ok()) {
        if (_pollWritesApplied > 0U) {
          _markHardwareConfigDirty(st);
        }
        return _finishPollJob(st);
      }
      ++_pollWritesApplied;
      _config = _pollTargetConfig;
      _finishApplyConfig();
      if (attachJob) {
        _initialized = true;
        _driverState = DriverState::READY;
        _consecutiveFailures = 0;
      }
      return _finishPollJob(Status::Ok());
    }

    return _finishPollJob(Status::Error(Err::INVALID_CONFIG, "Invalid poll config state"));
  }

  return _pollInProgressStatus("Poll instruction budget exhausted");
}

Status OPT4001::_pollResetAndReapplyJob(uint8_t& remainingInstructions) {
  while (remainingInstructions > 0U) {
    if (_pollStep == PollStep::WRITE_RESET) {
      const uint8_t payload[1] = {cmd::GENERAL_CALL_RESET};
      Status st = _i2cWriteTrackedAddr(cmd::GENERAL_CALL_ADDRESS, payload, sizeof(payload));
      --remainingInstructions;
      if (!st.ok()) {
        return _finishPollJob(st);
      }
      _pollResetApplied = true;
      _clearRuntimeState();
      _pollStep = PollStep::WRITE_THRESHOLD_L;
      continue;
    }

    const bool resetApplied = _pollResetApplied;
    const Status st = _pollConfigJob(remainingInstructions);
    if (_pollJob == PollJob::NONE || !st.inProgress()) {
      if (!st.ok() && resetApplied) {
        _markHardwareConfigDirty(st);
        _initialized = false;
        _driverState = DriverState::UNINIT;
      }
      if (st.ok()) {
        _initialized = true;
        _driverState = DriverState::READY;
        _consecutiveFailures = 0;
      }
      return st;
    }
    return st;
  }

  return _pollInProgressStatus("Poll instruction budget exhausted");
}

Status OPT4001::_finishPollJob(const Status& st) {
  _pollJob = PollJob::NONE;
  _pollStep = PollStep::IDLE;
  _pollWritesApplied = 0;
  _pollResetApplied = false;
  _pollExecuting = false;
  _pollReadDeadlineArmed = false;
  _readinessRetryArmed = false;
  _lastPollStatus = st;
  return st;
}

Status OPT4001::_pollInProgressStatus(const char* message) const {
  return Status{Err::IN_PROGRESS, 0, message};
}

bool OPT4001::_timeKnown() const {
  return _config.nowMs != nullptr || _timeBaseValid;
}

bool OPT4001::_fifoGateApplies() const {
  return _config.mode == Mode::CONTINUOUS && _config.intConfig == IntConfig::FIFO_FULL;
}

bool OPT4001::_pollReadGateElapsed(uint32_t nowMs) const {
  if (!_timeKnown()) {
    return true;
  }
  if (_pendingMode != Mode::POWER_DOWN) {
    return elapsedSince(nowMs, _conversionStartMs) >= getOneShotBudgetMs(_pendingMode);
  }
  if (_config.mode != Mode::CONTINUOUS) {
    return true;
  }
  if (_pollJob != PollJob::READ_BURST || !_fifoGateApplies()) {
    return elapsedSince(nowMs, _conversionStartMs) >= getConversionTimeMs();
  }
  // Nothing but time shows that the history holds four new conversions. Whole
  // clock steps cover them, plus one because the first step can be nearly over.
  const uint32_t stepUs = _config.clockStepMs * 1000U;
  const uint32_t steps =
      (getConversionTimeUs() * cmd::SAMPLE_SLOT_COUNT + stepUs - 1U) / stepUs + 1U;
  return elapsedSince(nowMs, _conversionStartMs) >= steps * _config.clockStepMs;
}

uint32_t OPT4001::_readTimeoutMs() const {
  // Includes the slowest forced-auto one-shot and FIFO-full four-conversion gate.
  // The extra second tolerates scheduling and device timing variation.
  return getOneShotBudgetMs(Mode::ONE_SHOT_FORCED_AUTO) * cmd::SAMPLE_SLOT_COUNT + 1000U;
}

bool OPT4001::_readinessRetryElapsed(uint32_t nowMs) const {
  const uint32_t intervalMs = getConversionTimeMs() / 16U;
  return !_readinessRetryArmed || !_timeKnown() ||
         elapsedSince(nowMs, _readinessRetryMs) >= (intervalMs == 0U ? 1U : intervalMs);
}

void OPT4001::_finishApplyConfig() {
  _clearHardwareConfigDirty();
  _clearMeasurementState();

  if (_config.mode == Mode::CONTINUOUS) {
    _conversionStarted = true;
    _startWait();
  }
}

void OPT4001::_markHardwareConfigDirty(const Status& st) {
  if (st.ok() || st.inProgress()) {
    return;
  }
  if (_hardwareConfigDirty) {
    return;
  }
  _hardwareConfigDirty = true;
  _hardwareConfigDirtyError = st;
}

void OPT4001::_loseDeviceState(const Status& cause) {
  _clearRuntimeState();
  _hwBurstEnabled = false;
  _deviceStateLost = true;
  _markHardwareConfigDirty(cause);
}

void OPT4001::_clearHardwareConfigDirty() {
  _hardwareConfigDirty = false;
  _deviceStateLost = false;
  _hardwareConfigDirtyError = Status::Ok();
}

void OPT4001::_clearRuntimeState() {
  _clearMeasurementState();
  _lastFreshCounterValid = false;
  _lastFreshCounter = 0;
  _keptFlags = 0;
}

void OPT4001::_clearMeasurementState() {
  // A mode change can leave both the old result and its ready flag intact.
  // Keep the trusted counter independently of transient evidence and caches.
  _readinessRetryArmed = false;
  _pollReadDeadlineArmed = false;
  _lastSampleValid = false;
  _conversionStarted = false;
  _oneShotUnproven = false;
  _clearReadinessEvidence();
  _conversionStartMs = 0;
  _waitNeedsTime = false;
  _waitExpired = false;
  _staleLooks = 0;
  _lastSampleTimestampMs = 0;
  _lastSample = Sample{};
  _lastBurst = BurstFrame{};
  _lastBurstValid = false;
  _pendingMode = Mode::POWER_DOWN;
}

void OPT4001::_cacheSampleAt(const Sample& sample, uint32_t nowMs) {
  _lastSample = sample;
  _lastSampleValid = true;
  _lastSampleTimestampMs = nowMs;
}

void OPT4001::_markFreshSampleConsumed(const Sample& sample) {
  _cacheSampleAt(sample, _nowMs());
  ++_freshSampleCount;
  if (_sampleCounterIsTrusted(sample)) {
    _lastFreshCounterValid = true;
    _lastFreshCounter = sample.counter;
  }
  _clearReadinessEvidence();
  if (_config.mode == Mode::CONTINUOUS) {
    _conversionStarted = true;
    _startWait();
  } else {
    _conversionStarted = false;
    _pendingMode = Mode::POWER_DOWN;
  }
}

uint16_t OPT4001::_buildConfigurationRegister(Mode mode) const {
  return _buildConfigurationRegister(_config, mode);
}

uint16_t OPT4001::_buildConfigurationRegister(const Config& config, Mode mode) const {
  uint16_t value = 0;
  if (config.quickWake) {
    value |= cmd::MASK_QWAKE;
  }
  value |= (static_cast<uint16_t>(config.range) << cmd::BIT_RANGE) & cmd::MASK_RANGE;
  value |= (static_cast<uint16_t>(config.conversionTime) << cmd::BIT_CONVERSION_TIME) &
           cmd::MASK_CONVERSION_TIME;
  value |= (static_cast<uint16_t>(mode) << cmd::BIT_MODE) & cmd::MASK_MODE;
  value |= (static_cast<uint16_t>(config.interruptLatch) << cmd::BIT_LATCH) & cmd::MASK_LATCH;
  value |= (static_cast<uint16_t>(config.interruptPolarity) << cmd::BIT_INT_POL) &
           cmd::MASK_INT_POL;
  value |= (static_cast<uint16_t>(config.faultCount) << cmd::BIT_FAULT_COUNT) &
           cmd::MASK_FAULT_COUNT;
  return value;
}

uint16_t OPT4001::_buildIntConfigurationRegister() const {
  return _buildIntConfigurationRegister(_config);
}

uint16_t OPT4001::_buildIntConfigurationRegister(const Config& config) const {
  uint16_t value = cmd::INTCFG_FIXED_BITS;
  value |= (static_cast<uint16_t>(config.intDirection) << cmd::BIT_INT_DIR) &
           cmd::MASK_INT_DIR;
  value |= (static_cast<uint16_t>(config.intConfig) << cmd::BIT_INT_CFG) &
           cmd::MASK_INT_CFG;
  if (config.burstMode) {
    value |= cmd::MASK_I2C_BURST;
  }
  return value;
}

uint16_t OPT4001::_packThreshold(const Threshold& threshold) const {
  return static_cast<uint16_t>(
      ((static_cast<uint16_t>(threshold.exponent) << cmd::BIT_THRESHOLD_EXPONENT) &
       cmd::MASK_THRESHOLD_EXPONENT) |
      (threshold.result & cmd::MASK_THRESHOLD_RESULT));
}

bool OPT4001::_thresholdValid(const Threshold& threshold) const {
  return threshold.exponent <= cmd::THRESHOLD_EXPONENT_MAX &&
         threshold.result <= cmd::THRESHOLD_RESULT_MAX;
}

uint8_t OPT4001::_computeCrcNibble(uint8_t exponent, uint32_t mantissa, uint8_t counter) const {
  auto getBit = [](uint32_t value, uint8_t index) -> uint8_t {
    return static_cast<uint8_t>((value >> index) & 0x1U);
  };

  uint8_t crc0 = 0;
  for (uint8_t i = 0; i < 4; ++i) {
    crc0 ^= getBit(exponent, i);
    crc0 ^= getBit(counter, i);
  }
  for (uint8_t i = 0; i < 20; ++i) {
    crc0 ^= getBit(mantissa, i);
  }

  uint8_t crc1 = getBit(counter, 1) ^ getBit(counter, 3) ^
                 getBit(mantissa, 1) ^ getBit(mantissa, 3) ^ getBit(mantissa, 5) ^
                 getBit(mantissa, 7) ^ getBit(mantissa, 9) ^ getBit(mantissa, 11) ^
                 getBit(mantissa, 13) ^ getBit(mantissa, 15) ^ getBit(mantissa, 17) ^
                 getBit(mantissa, 19) ^ getBit(exponent, 1) ^ getBit(exponent, 3);

  uint8_t crc2 = getBit(counter, 3) ^
                 getBit(mantissa, 3) ^ getBit(mantissa, 7) ^ getBit(mantissa, 11) ^
                 getBit(mantissa, 15) ^ getBit(mantissa, 19) ^ getBit(exponent, 3);

  uint8_t crc3 = getBit(mantissa, 3) ^ getBit(mantissa, 11) ^ getBit(mantissa, 19);

  return static_cast<uint8_t>((crc3 << 3) | (crc2 << 2) | (crc1 << 1) | crc0);
}

uint32_t OPT4001::_nowMs() const {
  if (_config.nowMs != nullptr) {
    return _config.nowMs(_config.timeUser);
  }
  return _hostMs;
}

void OPT4001::_observeHostMs(uint32_t nowMs) {
  if (_config.nowMs != nullptr ||
      (_timeBaseValid && nowMs != _hostMs && elapsedSince(nowMs, _hostMs) == 0U)) {
    return;  // The newest time stays if a caller hands over an older one.
  }
  if (!_timeBaseValid) {
    _timeBaseValid = true;
    _readinessRetryArmed = false;
  }
  _hostMs = nowMs;
  if (_retryNeedsTime) {
    _readinessRetryMs = nowMs;
    _retryNeedsTime = false;
  }
  if (_waitNeedsTime) {
    // Moving the start of a wait forward only delays readiness. The cached
    // sample stamp is deliberately NOT moved: an arbitrarily old sample would
    // then report a near-zero sampleAgeMs(). The zero from before the first
    // time keeps the stamp unknown, its age is not a measured interval.
    _conversionStartMs = nowMs;
    _waitNeedsTime = false;
  }
}

void OPT4001::_cooperativeYield() const {
  if (_config.cooperativeYield != nullptr) {
    _config.cooperativeYield(_config.timeUser);
    return;
  }
}

}  // namespace OPT4001
