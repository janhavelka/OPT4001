/// @file test_basic.cpp
/// @brief Native contract tests for OPT4001 lifecycle and measurement behavior.

#include <unity.h>

#include <cmath>
#include <limits>
#include <cstring>
#include <type_traits>
#include <initializer_list>

#include "../examples/common/CliLineBuffer.h"

#define private public
#include "OPT4001/OPT4001.h"
#undef private

using namespace OPT4001;

namespace {

static_assert(std::is_default_constructible<OPT4001::OPT4001>::value,
              "OPT4001 must remain default constructible");
static_assert(!std::is_copy_constructible<OPT4001::OPT4001>::value,
              "OPT4001 copy construction must be disabled");
static_assert(!std::is_copy_assignable<OPT4001::OPT4001>::value,
              "OPT4001 copy assignment must be disabled");
static_assert(!std::is_move_constructible<OPT4001::OPT4001>::value,
              "OPT4001 move construction must be disabled");
static_assert(!std::is_move_assignable<OPT4001::OPT4001>::value,
              "OPT4001 move assignment must be disabled");

struct FakeBus {
  Status writeStatus = Status::Ok();
  Status readStatus = Status::Ok();
  uint16_t registers[0x20]{};
  uint32_t nowMs = 1234;
  uint32_t writeCalls = 0;
  uint32_t readCalls = 0;
  static constexpr uint32_t ADDRESS_CAPACITY = 256U;
  uint8_t readAddresses[ADDRESS_CAPACITY]{};
  uint8_t writeAddresses[ADDRESS_CAPACITY]{};
  uint8_t writeFirstBytes[256]{};
  size_t readLengths[256]{};
  uint8_t readRegs[256]{};
  uint32_t slowClockCalls = 0;
  uint32_t yieldCount = 0;
  bool skipMaxByTwo = false;
  uint32_t shiftOnReadCall = 0;
  uint16_t shiftedLsbCrc = 0;
  uint16_t shiftedResult = 0;
  uint32_t transferMs = 0;
  uint32_t blockStartMs = 0;
  uint32_t timeoutAfterWrite = 0;
  bool ignoreOverlappingTrigger = false;
  bool ignoreStop = false;
  uint32_t failWriteCall = 0;
  Status indexedWriteError = Status::Error(Err::I2C_ERROR, "forced indexed write error", -22);
  bool timeoutAfterLowStore = false;
  uint32_t gpioReads = 0;
  uint32_t oneShotReadyAtMs = UINT32_MAX;
  uint32_t continuousReadyAtMs = UINT32_MAX;
  bool autoCompleteConversions = true;
  bool retainReadyOnConfig = false;
  bool gpioLevel = true;

  FakeBus() {
    resetToDefaults();
  }

  void resetToDefaults() {
    memset(registers, 0, sizeof(registers));
    registers[cmd::REG_THRESHOLD_L] = cmd::THRESHOLD_L_RESET;
    registers[cmd::REG_THRESHOLD_H] = cmd::THRESHOLD_H_RESET;
    registers[cmd::REG_CONFIGURATION] = cmd::CONFIGURATION_RESET;
    registers[cmd::REG_INT_CONFIGURATION] = cmd::INT_CONFIGURATION_RESET;
    registers[cmd::REG_FLAGS] = cmd::FLAGS_RESET;
    registers[cmd::REG_DEVICE_ID] = cmd::DEVICE_ID_RESET;
    oneShotReadyAtMs = UINT32_MAX;
    continuousReadyAtMs = UINT32_MAX;
    autoCompleteConversions = true;
  }
};

uint32_t conversionTimeMsFromRegister(uint16_t configReg) {
  const uint8_t idx =
      static_cast<uint8_t>((configReg & cmd::MASK_CONVERSION_TIME) >> cmd::BIT_CONVERSION_TIME);
  return cmd::CONVERSION_TIME_MS_CEIL[idx];
}

uint32_t oneShotBudgetMsFromRegister(uint16_t configReg, Mode mode) {
  const uint8_t idx = static_cast<uint8_t>(
      (configReg & cmd::MASK_CONVERSION_TIME) >> cmd::BIT_CONVERSION_TIME);
  uint32_t budgetUs = cmd::CONVERSION_TIME_US[idx];
  if ((configReg & cmd::MASK_QWAKE) == 0) {
    budgetUs += cmd::ONE_SHOT_STANDBY_US;
  }
  if (mode == Mode::ONE_SHOT_FORCED_AUTO) {
    budgetUs += cmd::FORCED_AUTO_RANGE_EXTRA_US;
  }
  return (budgetUs + 999U) / 1000U;
}

void maybeCompleteConversion(FakeBus& bus) {
  if (!bus.autoCompleteConversions) {
    return;
  }

  if (bus.oneShotReadyAtMs != UINT32_MAX &&
      static_cast<int32_t>(bus.nowMs - bus.oneShotReadyAtMs) >= 0) {
    bus.registers[cmd::REG_CONFIGURATION] =
        static_cast<uint16_t>(bus.registers[cmd::REG_CONFIGURATION] & ~cmd::MASK_MODE);
    bus.registers[cmd::REG_FLAGS] |= cmd::MASK_CONVERSION_READY_FLAG;
    bus.oneShotReadyAtMs = UINT32_MAX;
  }

  if (bus.continuousReadyAtMs != UINT32_MAX &&
      static_cast<int32_t>(bus.nowMs - bus.continuousReadyAtMs) >= 0) {
    bus.registers[cmd::REG_FLAGS] |= cmd::MASK_CONVERSION_READY_FLAG;
    bus.continuousReadyAtMs = UINT32_MAX;
  }
}

Status fakeWrite(uint8_t addr, const uint8_t* data, size_t len, uint32_t, void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  if (bus->writeCalls < FakeBus::ADDRESS_CAPACITY) {
    bus->writeAddresses[bus->writeCalls] = addr;
    bus->writeFirstBytes[bus->writeCalls] = data != nullptr && len != 0U ? data[0] : 0U;
  }
  bus->writeCalls++;
  bus->nowMs += bus->transferMs;
  if (!bus->writeStatus.ok()) {
    return bus->writeStatus;
  }
  if (bus->failWriteCall != 0U && bus->writeCalls == bus->failWriteCall) {
    bus->failWriteCall = 0;
    return bus->indexedWriteError;
  }
  if (data == nullptr || len == 0) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake write");
  }

  if (len == 1 && data[0] == cmd::GENERAL_CALL_RESET) {
    bus->resetToDefaults();
  }

  if (len >= 3) {
    const uint8_t reg = data[0];
    const uint16_t value = static_cast<uint16_t>((data[1] << 8) | data[2]);
    if (bus->ignoreOverlappingTrigger && reg == 0x0A &&
        ((value & 0x30) == 0x10 || (value & 0x30) == 0x20) &&
        ((bus->registers[0x0A] & 0x30) == 0x10 || (bus->registers[0x0A] & 0x30) == 0x20)) {
      return Status::Ok();
    }
    if (bus->ignoreStop && reg == 0x0A && (value & 0x30) == 0) {
      return Status::Ok();
    }
    if (reg != cmd::REG_FLAGS) {
      bus->registers[reg] = value;
    }
    if (reg == cmd::REG_THRESHOLD_L && bus->timeoutAfterLowStore) {
      bus->timeoutAfterLowStore = false;
      return Status::Error(Err::I2C_TIMEOUT, "timeout after low store", -23);
    }

    if (reg == cmd::REG_CONFIGURATION) {
      const Mode mode =
          static_cast<Mode>((value & cmd::MASK_MODE) >> cmd::BIT_MODE);
      if (!bus->retainReadyOnConfig) {
        bus->registers[cmd::REG_FLAGS] &= static_cast<uint16_t>(~cmd::MASK_CONVERSION_READY_FLAG);
      }
      bus->oneShotReadyAtMs = UINT32_MAX;
      bus->continuousReadyAtMs = UINT32_MAX;
      if (mode == Mode::CONTINUOUS) {
        bus->continuousReadyAtMs = bus->nowMs + conversionTimeMsFromRegister(value);
      } else if (mode == Mode::ONE_SHOT || mode == Mode::ONE_SHOT_FORCED_AUTO) {
        bus->oneShotReadyAtMs = bus->nowMs + oneShotBudgetMsFromRegister(value, mode);
      }
    } else if (reg == cmd::REG_FLAGS && value != 0) {
      bus->registers[cmd::REG_FLAGS] &=
          static_cast<uint16_t>(~cmd::MASK_CONVERSION_READY_FLAG);
    }
  }

  if (bus->writeCalls == bus->timeoutAfterWrite) {
    return Status::Error(Err::I2C_TIMEOUT, "timeout after store", -24);
  }
  return Status::Ok();
}

Status fakeWriteRead(uint8_t addr, const uint8_t* txData, size_t txLen, uint8_t* rxData,
                     size_t rxLen, uint32_t, void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  if (bus->readCalls < FakeBus::ADDRESS_CAPACITY) {
    bus->readAddresses[bus->readCalls] = addr;
    bus->readLengths[bus->readCalls] = rxLen;
    bus->readRegs[bus->readCalls] = txData != nullptr && txLen != 0U ? txData[0] : 0U;
  }
  bus->readCalls++;
  if (rxLen == 16) {
    bus->blockStartMs = bus->nowMs;
  }
  bus->nowMs += bus->transferMs;
  if (!bus->readStatus.ok()) {
    return bus->readStatus;
  }
  if (txData == nullptr || txLen == 0 || (rxLen > 0 && rxData == nullptr)) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake read");
  }

  maybeCompleteConversion(*bus);

  uint8_t reg = txData[0];
  for (size_t i = 0; i < rxLen; ++i) {
    const uint8_t currentReg = static_cast<uint8_t>(reg + (i / 2U));
    const uint16_t value = bus->registers[currentReg];
    rxData[i] = ((i & 1U) == 0U) ? static_cast<uint8_t>(value >> 8)
                                 : static_cast<uint8_t>(value & 0xFF);
  }

  if (bus->shiftOnReadCall == bus->readCalls) {
    if (bus->shiftedResult != 0) {
      bus->registers[0] = bus->shiftedResult;
    }
    bus->registers[cmd::REG_RESULT_LSB_CRC] = bus->shiftedLsbCrc;
  }

  const uint16_t endReg = static_cast<uint16_t>(reg) +
                          static_cast<uint16_t>((rxLen == 0U ? 0U : rxLen - 1U) / 2U);
  if (rxLen > 0U && reg <= cmd::REG_FLAGS && endReg >= cmd::REG_FLAGS) {
    bus->registers[cmd::REG_FLAGS] &=
        static_cast<uint16_t>(~(cmd::MASK_CONVERSION_READY_FLAG |
                                cmd::MASK_FLAG_H |
                                cmd::MASK_FLAG_L));
  }

  return Status::Ok();
}

uint32_t fakeNowMs(void* user) {
  return static_cast<FakeBus*>(user)->nowMs;
}

void fakeYield(void*) {}

void fakeAdvancingYield(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->nowMs++;
}

bool fakeGpioRead(int, void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  ++bus->gpioReads;
  return bus->gpioLevel;
}

Config makeConfig(FakeBus& bus) {
  Config cfg;
  cfg.i2cWrite = fakeWrite;
  cfg.i2cWriteRead = fakeWriteRead;
  cfg.i2cUser = &bus;
  cfg.nowMs = fakeNowMs;
  cfg.timeUser = &bus;
  cfg.cooperativeYield = fakeYield;
  cfg.packageVariant = PackageVariant::SOT_5X3;
  cfg.i2cAddress = cmd::I2C_ADDR_DEFAULT;
  cfg.i2cTimeoutMs = 10;
  cfg.offlineThreshold = 3;
  return cfg;
}

uint8_t bitValue(uint32_t value, uint8_t bit) {
  return static_cast<uint8_t>((value >> bit) & 0x1U);
}

uint8_t xorBitList(uint32_t value, const uint8_t* bits, size_t count) {
  uint8_t parity = 0;
  for (size_t i = 0; i < count; ++i) {
    parity ^= bitValue(value, bits[i]);
  }
  return parity;
}

uint8_t datasheetCrc(uint8_t exponent, uint32_t mantissa, uint8_t counter) {
  uint8_t x0 = 0;
  for (uint8_t i = 0; i < 4; ++i) {
    x0 ^= bitValue(exponent, i);
    x0 ^= bitValue(counter, i);
  }
  for (uint8_t i = 0; i < 20; ++i) {
    x0 ^= bitValue(mantissa, i);
  }

  const uint8_t c1Bits[] = {1, 3};
  const uint8_t r1Bits[] = {1, 3, 5, 7, 9, 11, 13, 15, 17, 19};
  const uint8_t e1Bits[] = {1, 3};
  const uint8_t r2Bits[] = {3, 7, 11, 15, 19};
  const uint8_t r3Bits[] = {3, 11, 19};
  const uint8_t x1 = static_cast<uint8_t>(xorBitList(counter, c1Bits, 2) ^
                                          xorBitList(mantissa, r1Bits, 10) ^
                                          xorBitList(exponent, e1Bits, 2));
  const uint8_t x2 = static_cast<uint8_t>(bitValue(counter, 3) ^
                                          xorBitList(mantissa, r2Bits, 5) ^
                                          bitValue(exponent, 3));
  const uint8_t x3 = xorBitList(mantissa, r3Bits, 3);
  return static_cast<uint8_t>((x3 << 3) | (x2 << 2) | (x1 << 1) | x0);
}

uint16_t sampleResultReg(uint8_t exponent, uint32_t mantissa) {
  return static_cast<uint16_t>(((static_cast<uint16_t>(exponent) << 12) & 0xF000) |
                               ((mantissa >> 8) & 0x0FFF));
}

uint16_t sampleLsbCrcReg(uint32_t mantissa, uint8_t counter, uint8_t crc) {
  return static_cast<uint16_t>(((mantissa & 0xFFU) << 8) |
                               ((counter & 0x0FU) << 4) |
                               (crc & 0x0FU));
}

void seedSample(FakeBus& bus, uint8_t msbReg, uint8_t exponent,
                uint32_t mantissa, uint8_t counter, bool goodCrc = true) {
  uint8_t crc = datasheetCrc(exponent, mantissa, counter);
  if (!goodCrc) {
    crc ^= 0x1U;
  }
  bus.registers[msbReg] = sampleResultReg(exponent, mantissa);
  bus.registers[static_cast<uint8_t>(msbReg + 1U)] =
      sampleLsbCrcReg(mantissa, counter, crc);
}

uint16_t packThresholdForTest(const Threshold& threshold) {
  return static_cast<uint16_t>(
      ((static_cast<uint16_t>(threshold.exponent) << cmd::BIT_THRESHOLD_EXPONENT) &
       cmd::MASK_THRESHOLD_EXPONENT) |
      (threshold.result & cmd::MASK_THRESHOLD_RESULT));
}

void assertStatusSame(const Status& expected, const Status& actual) {
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.code),
                          static_cast<uint8_t>(actual.code));
  TEST_ASSERT_EQUAL_INT32(expected.detail, actual.detail);
  TEST_ASSERT_EQUAL_STRING(expected.msg, actual.msg);
}

void assertHardwareConfigDirty(OPT4001::OPT4001& dev, bool expected) {
  TEST_ASSERT_EQUAL(expected, dev.hardwareConfigDirty());

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_EQUAL(expected, snap.hardwareConfigDirty);
}

void assertHardwareConfigDirtyError(OPT4001::OPT4001& dev,
                                    const Status& expected) {
  assertStatusSame(expected, dev.hardwareConfigDirtyError());
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  assertStatusSame(expected, snap.hardwareConfigDirtyError);
}

void assertSampleFields(const OPT4001::OPT4001& dev, const Sample& sample,
                        uint8_t exponent, uint32_t mantissa, uint8_t counter,
                        bool crcGood) {
  uint8_t expectedCrc = datasheetCrc(exponent, mantissa, counter);
  if (!crcGood) {
    expectedCrc ^= 0x1U;
  }
  const uint32_t adcCodes = mantissa << exponent;

  TEST_ASSERT_EQUAL_UINT16(sampleResultReg(exponent, mantissa), sample.resultReg);
  TEST_ASSERT_EQUAL_UINT16(sampleLsbCrcReg(mantissa, counter, expectedCrc),
                           sample.resultLsbCrcReg);
  TEST_ASSERT_EQUAL_UINT8(exponent, sample.exponent);
  TEST_ASSERT_EQUAL_UINT32(mantissa, sample.mantissa);
  TEST_ASSERT_EQUAL_UINT32(adcCodes, sample.adcCodes);
  TEST_ASSERT_EQUAL_UINT8(counter, sample.counter);
  TEST_ASSERT_EQUAL_UINT8(expectedCrc, sample.crc);
  TEST_ASSERT_EQUAL(crcGood, sample.crcValid);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, dev.adcCodesToLux(adcCodes), sample.lux);
}

void assertBurstFrameFields(const OPT4001::OPT4001& dev, const BurstFrame& frame,
                            bool newestCrcGood, bool fifo0CrcGood,
                            bool fifo1CrcGood, bool fifo2CrcGood) {
  assertSampleFields(dev, frame.newest, 0, 0x11111, 9, newestCrcGood);
  assertSampleFields(dev, frame.fifo0, 1, 0x22222, 8, fifo0CrcGood);
  assertSampleFields(dev, frame.fifo1, 2, 0x33333, 7, fifo1CrcGood);
  assertSampleFields(dev, frame.fifo2, 3, 0x44444, 6, fifo2CrcGood);
}

Status readSeededBurst(bool newestCrcGood, bool fifo0CrcGood,
                       bool fifo1CrcGood, bool fifo2CrcGood,
                       BurstFrame& frame, OPT4001::OPT4001& dev) {
  FakeBus* bus = static_cast<FakeBus*>(dev._config.i2cUser);
  seedSample(*bus, cmd::REG_RESULT, 0, 0x11111, 9, newestCrcGood);
  seedSample(*bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, fifo0CrcGood);
  seedSample(*bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, fifo1CrcGood);
  seedSample(*bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, fifo2CrcGood);
  bus->nowMs += 150;
  dev.tick(bus->nowMs);
  return dev.readBurst(frame);
}

Status makeThresholdPairDirty(OPT4001::OPT4001& dev, FakeBus& bus,
                              const Threshold& low,
                              const Threshold& high) {
  bus.failWriteCall = bus.writeCalls + 2U;
  return dev.setThresholds(low, high);
}

void assertApplyConfigFailureDirtyState(uint8_t relativeWrite) {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  assertHardwareConfigDirty(dev, false);

  const Threshold low{0, static_cast<uint16_t>(0x0010U + relativeWrite)};
  const Threshold high{0, static_cast<uint16_t>(0x0080U + relativeWrite)};
  bus.failWriteCall = bus.writeCalls + relativeWrite;
  Status st = dev.enableThresholdInterrupt(low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-22, st.detail);
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, st);
}

void markConversionReady(FakeBus& bus) {
  bus.registers[cmd::REG_FLAGS] =
      static_cast<uint16_t>(bus.registers[cmd::REG_FLAGS] |
                            cmd::MASK_CONVERSION_READY_FLAG);
}

void forceHardwareMode(FakeBus& bus, Mode mode) {
  bus.registers[cmd::REG_CONFIGURATION] =
      static_cast<uint16_t>(
          (bus.registers[cmd::REG_CONFIGURATION] &
           static_cast<uint16_t>(~cmd::MASK_MODE)) |
          ((static_cast<uint16_t>(mode) << cmd::BIT_MODE) & cmd::MASK_MODE));
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_status_ok() {
  Status st = Status::Ok();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(static_cast<bool>(st));
  TEST_ASSERT_TRUE(st.is(Err::OK));
}

void test_status_error() {
  Status st = Status::Error(Err::I2C_ERROR, "Test", 42);
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
  TEST_ASSERT_EQUAL_INT32(42, st.detail);
}

void test_status_in_progress() {
  Status st{Err::IN_PROGRESS, 0, "In progress"};
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_FALSE(st.ok());
}

void test_cli_line_buffer_trims_backspace_and_dispatches_complete_line() {
  cli_shell::FixedLineBuffer line;
  char output[cli_shell::FixedLineBuffer::CAPACITY]{};
  const char input[] = "  staX\bte  \r";
  cli_shell::LineResult result = cli_shell::LineResult::NONE;
  for (char value : input) {
    if (value == '\0') break;
    result = line.push(value, output, sizeof(output));
  }
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::READY),
                          static_cast<uint8_t>(result));
  TEST_ASSERT_EQUAL_STRING("state", output);
}

void test_cli_line_buffer_discards_entire_overlong_line_then_recovers() {
  cli_shell::FixedLineBuffer line;
  char output[cli_shell::FixedLineBuffer::CAPACITY]{};
  for (size_t i = 0; i < cli_shell::FixedLineBuffer::CAPACITY + 20U; ++i) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::NONE),
                            static_cast<uint8_t>(line.push('x', output, sizeof(output))));
  }
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::TOO_LONG),
                          static_cast<uint8_t>(line.push('\n', output, sizeof(output))));

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::NONE),
                          static_cast<uint8_t>(line.push('i', output, sizeof(output))));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::NONE),
                          static_cast<uint8_t>(line.push('d', output, sizeof(output))));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::READY),
                          static_cast<uint8_t>(line.push('\n', output, sizeof(output))));
  TEST_ASSERT_EQUAL_STRING("id", output);
}

void test_cli_line_buffer_handles_null_and_zero_capacity_without_ub() {
  cli_shell::FixedLineBuffer line;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::NONE),
                          static_cast<uint8_t>(line.push('x', nullptr, 0U)));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(cli_shell::LineResult::OUTPUT_TOO_SMALL),
      static_cast<uint8_t>(line.push('\n', nullptr, 0U)));

  char output[1]{};
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cli_shell::LineResult::NONE),
                          static_cast<uint8_t>(line.push('x', output, sizeof(output))));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(cli_shell::LineResult::OUTPUT_TOO_SMALL),
      static_cast<uint8_t>(line.push('\n', output, sizeof(output))));
}

void test_error_names_are_complete_and_stable() {
  TEST_ASSERT_EQUAL_STRING("OK", errorName(Err::OK));
  TEST_ASSERT_EQUAL_STRING("NOT_INITIALIZED", errorName(Err::NOT_INITIALIZED));
  TEST_ASSERT_EQUAL_STRING("INVALID_CONFIG", errorName(Err::INVALID_CONFIG));
  TEST_ASSERT_EQUAL_STRING("I2C_ERROR", errorName(Err::I2C_ERROR));
  TEST_ASSERT_EQUAL_STRING("TIMEOUT", errorName(Err::TIMEOUT));
  TEST_ASSERT_EQUAL_STRING("INVALID_PARAM", errorName(Err::INVALID_PARAM));
  TEST_ASSERT_EQUAL_STRING("DEVICE_NOT_FOUND", errorName(Err::DEVICE_NOT_FOUND));
  TEST_ASSERT_EQUAL_STRING("DEVICE_ID_MISMATCH", errorName(Err::DEVICE_ID_MISMATCH));
  TEST_ASSERT_EQUAL_STRING("CRC_ERROR", errorName(Err::CRC_ERROR));
  TEST_ASSERT_EQUAL_STRING("MEASUREMENT_NOT_READY",
                           errorName(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_STRING("MEASUREMENT_NOT_READY",
                           errorName(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_EQUAL_STRING("BUSY", errorName(Err::BUSY));
  TEST_ASSERT_EQUAL_STRING("IN_PROGRESS", errorName(Err::IN_PROGRESS));
  TEST_ASSERT_EQUAL_STRING("I2C_NACK_ADDR", errorName(Err::I2C_NACK_ADDR));
  TEST_ASSERT_EQUAL_STRING("I2C_NACK_DATA", errorName(Err::I2C_NACK_DATA));
  TEST_ASSERT_EQUAL_STRING("I2C_TIMEOUT", errorName(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_STRING("I2C_BUS", errorName(Err::I2C_BUS));
  TEST_ASSERT_EQUAL_STRING("OFFLINE", toString(Err::OFFLINE));
  TEST_ASSERT_EQUAL_STRING("NOT_BOUND", errorName(Err::NOT_BOUND));
  TEST_ASSERT_EQUAL_STRING("CONFIG_UNKNOWN", errorName(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_EQUAL_STRING("CANCELLED", toString(Err::CANCELLED));
  TEST_ASSERT_EQUAL_STRING("UNKNOWN", errorName(static_cast<Err>(0xFF)));
  TEST_ASSERT_EQUAL_STRING("UNINIT", driverStateName(DriverState::UNINIT));
  TEST_ASSERT_EQUAL_STRING("READY", driverStateName(DriverState::READY));
  TEST_ASSERT_EQUAL_STRING("DEGRADED", driverStateName(DriverState::DEGRADED));
  TEST_ASSERT_EQUAL_STRING("OFFLINE", toString(DriverState::OFFLINE));
  TEST_ASSERT_EQUAL_STRING("UNKNOWN",
                           driverStateName(static_cast<DriverState>(0xFF)));
}

void test_config_defaults() {
  Config cfg;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PackageVariant::SOT_5X3),
                          static_cast<uint8_t>(cfg.packageVariant));
  TEST_ASSERT_EQUAL_HEX8(0x45, cfg.i2cAddress);
  TEST_ASSERT_TRUE(cfg.verifyCrc);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO), static_cast<uint8_t>(cfg.range));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_100),
                          static_cast<uint8_t>(cfg.conversionTime));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                          static_cast<uint8_t>(cfg.mode));
  TEST_ASSERT_TRUE(cfg.burstMode);
  TEST_ASSERT_EQUAL_UINT8(0x0B, cfg.highThreshold.exponent);
  TEST_ASSERT_EQUAL_UINT16(0x0FFF, cfg.highThreshold.result);
}

void test_settings_snapshot_preserves_legacy_aggregate_member_order() {
  // Complete pre-1.2.0 aggregate shape. New members must remain append-only so
  // this source continues to compile and every positional value keeps meaning.
  SettingsSnapshot legacy{
      true,
      DriverState::DEGRADED,
      PackageVariant::PICOSTAR,
      0x45U,
      37U,
      9U,
      false,
      true,
      false,
      true,
      17,
      true,
      Range::RANGE_3,
      ConversionTime::MS_25,
      Mode::CONTINUOUS,
      Mode::ONE_SHOT,
      InterruptLatch::TRANSPARENT,
      InterruptPolarity::ACTIVE_HIGH,
      FaultCount::FAULTS_4,
      IntDirection::PIN_INPUT,
      IntConfig::FIFO_FULL,
      false,
      Threshold{0x02U, 0x0123U},
      Threshold{0x07U, 0x0ABCU},
      true,
      true,
      true,
      true,
      false,
      1234U,
      1200U,
      14U,
      0x01234567U,
      12.5f,
      true,
      Status{Err::I2C_TIMEOUT, 42, "legacy aggregate"}};

  TEST_ASSERT_TRUE(legacy.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(legacy.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::RANGE_3),
                          static_cast<uint8_t>(legacy.range));
  TEST_ASSERT_EQUAL_UINT16(0x0ABCU, legacy.highThreshold.result);
  TEST_ASSERT_FALSE(legacy.conversionReady);
  TEST_ASSERT_EQUAL_UINT32(0x01234567U, legacy.lastAdcCodes);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 12.5f, legacy.lastLux);
  TEST_ASSERT_TRUE(legacy.hardwareConfigDirty);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(legacy.hardwareConfigDirtyError.code));
  TEST_ASSERT_FALSE(legacy.bound);
}

void test_get_last_sample_before_any_read() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Sample sample;
  Status st = dev.getLastSample(sample);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, dev.sampleTimestampMs());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.sampleAgeMs(5000));
  TEST_ASSERT_FALSE(dev.hasSample());
}

void test_begin_rejects_missing_callbacks() {
  OPT4001::OPT4001 dev;
  Config cfg;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_begin_rejects_one_shot_startup_mode() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::ONE_SHOT;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG), static_cast<uint8_t>(st.code));
}

void test_begin_rejects_invalid_package_address_combo() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.packageVariant = PackageVariant::PICOSTAR;
  cfg.i2cAddress = cmd::I2C_ADDR_GND;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  cfg = makeConfig(bus);
  cfg.packageVariant = PackageVariant::SOT_5X3;
  cfg.i2cAddress = 0x47;
  st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
}

void test_package_address_matrix() {
  struct AddressCase {
    PackageVariant packageVariant;
    uint8_t address;
    bool valid;
  };
  const AddressCase cases[] = {
    {PackageVariant::PICOSTAR, 0x44, false},
    {PackageVariant::PICOSTAR, 0x45, true},
    {PackageVariant::PICOSTAR, 0x46, false},
    {PackageVariant::PICOSTAR, 0x47, false},
    {PackageVariant::SOT_5X3, 0x43, false},
    {PackageVariant::SOT_5X3, 0x44, true},
    {PackageVariant::SOT_5X3, 0x45, true},
    {PackageVariant::SOT_5X3, 0x46, true},
    {PackageVariant::SOT_5X3, 0x47, false},
  };

  for (const AddressCase& c : cases) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.packageVariant = c.packageVariant;
    cfg.i2cAddress = c.address;
    Status st = dev.begin(cfg);
    if (c.valid) {
      TEST_ASSERT_TRUE(st.ok());
      TEST_ASSERT_TRUE(dev.isInitialized());
      TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);
    } else {
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                              static_cast<uint8_t>(st.code));
      TEST_ASSERT_FALSE(dev.isInitialized());
      TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
      TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
    }
  }

  const PackageVariant invalidPackages[] = {
    static_cast<PackageVariant>(2),
    static_cast<PackageVariant>(255),
  };
  for (PackageVariant packageVariant : invalidPackages) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.packageVariant = packageVariant;
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
}

void test_invalid_begin_after_success_resets_default_runtime() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  cfg.mode = Mode::CONTINUOUS;
  cfg.quickWake = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  Config bad = makeConfig(bus);
  bad.i2cTimeoutMs = 0;
  Status st = dev.begin(bad);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastOkMs());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastErrorMs());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  const Config& stored = dev.getConfig();
  TEST_ASSERT_NULL(stored.i2cWrite);
  TEST_ASSERT_NULL(stored.i2cWriteRead);
  TEST_ASSERT_EQUAL_HEX8(cmd::I2C_ADDR_DEFAULT, stored.i2cAddress);
  TEST_ASSERT_EQUAL_UINT32(50u, stored.i2cTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(5u, stored.offlineThreshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                          static_cast<uint8_t>(stored.mode));
  TEST_ASSERT_FALSE(stored.quickWake);

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(snap.state));
  TEST_ASSERT_EQUAL_UINT8(5u, snap.offlineThreshold);
  TEST_ASSERT_FALSE(snap.hasNowMsHook);
  TEST_ASSERT_FALSE(snap.sampleAvailable);
  TEST_ASSERT_FALSE(snap.conversionStarted);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, snap.lastLux);
}

void test_offline_threshold_zero_switches_the_label_off() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 0;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(0u, snap.offlineThreshold);

  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "no answer");
  uint16_t id = 0;
  for (int i = 0; i < 300; ++i) {
    TEST_ASSERT_TRUE(dev.readDeviceId(id).is(Err::I2C_TIMEOUT));
    TEST_ASSERT_TRUE(dev.state() == DriverState::DEGRADED);
  }
  TEST_ASSERT_EQUAL_UINT8(255u, dev.consecutiveFailures());
}

void test_get_settings_is_cache_only_without_bus_io() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.quickWake = true;
  cfg.verifyCrc = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 2, 0x34567, 3, true);
  Sample sample;
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "blocked read", -50);
  bus.writeStatus = Status::Error(Err::I2C_BUS, "blocked write", -51);

  SettingsSnapshot snap;
  Status st = dev.getSettings(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_TRUE(snap.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(snap.state));
  TEST_ASSERT_EQUAL_HEX8(cmd::I2C_ADDR_DEFAULT, snap.i2cAddress);
  TEST_ASSERT_TRUE(snap.quickWake);
  TEST_ASSERT_FALSE(snap.verifyCrc);
  TEST_ASSERT_TRUE(snap.hasSample);
  TEST_ASSERT_TRUE(snap.lastSampleValid);
  TEST_ASSERT_EQUAL_UINT8(sample.counter, snap.lastCounter);
  TEST_ASSERT_EQUAL_UINT32(sample.adcCodes, snap.lastAdcCodes);
  TEST_ASSERT_EQUAL_FLOAT(sample.lux, snap.lastLux);
  TEST_ASSERT_FALSE(snap.hardwareConfigDirty);
  TEST_ASSERT_TRUE(snap.hardwareConfigDirtyError.ok());
}

void test_begin_success_sets_ready_without_health_counts() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Status st = dev.begin(makeConfig(bus));
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_GREATER_THAN_UINT32(0u, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastOkMs());
}

void test_update_health_ignores_in_progress() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.nowMs = 2222u;
  const Status st = dev._updateHealth(Status{Err::IN_PROGRESS, 0, "pending"});
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastOkMs());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastErrorMs());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_probe_accepts_valid_full_device_id() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  dev._config = makeConfig(bus);
  bus.registers[cmd::REG_DEVICE_ID] = cmd::DEVICE_ID_RESET;

  Status st = dev.probe();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
}

void test_probe_rejects_matching_didh_with_nonzero_high_id_bits() {
  const uint16_t badIds[] = {
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x1000U),
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x2000U),
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x4000U),
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x8000U),
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0xF000U),
  };

  for (uint16_t badId : badIds) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    dev._config = makeConfig(bus);
    bus.registers[cmd::REG_DEVICE_ID] = badId;

    Status st = dev.probe();

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(badId), st.detail);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                            static_cast<uint8_t>(dev.state()));
  }
}

void test_begin_rejects_matching_didh_with_nonzero_high_id_bits() {
  const uint16_t badIds[] = {
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x1000U),
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x4000U),
  };

  for (uint16_t badId : badIds) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    bus.registers[cmd::REG_DEVICE_ID] = badId;

    Status st = dev.begin(makeConfig(bus));

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(badId), st.detail);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                            static_cast<uint8_t>(dev.state()));
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
  }
}

void test_recover_rejects_matching_didh_with_nonzero_high_id_bits() {
  const uint16_t badIds[] = {
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x1000U),
      static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x4000U),
  };

  for (uint16_t badId : badIds) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

    bus.nowMs = 2468U;
    bus.registers[cmd::REG_DEVICE_ID] = badId;
    Status st = dev.recover();

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(badId), st.detail);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                            static_cast<uint8_t>(dev.state()));
    TEST_ASSERT_EQUAL_UINT32(1U, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(1U, dev.consecutiveFailures());
    TEST_ASSERT_EQUAL_UINT32(2468U, dev.lastErrorMs());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                            static_cast<uint8_t>(dev.lastError().code));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(badId), dev.lastError().detail);
  }
}

void test_probe_preserves_transport_errors_and_detail() {
  struct ProbeMapCase {
    Err transportErr;
    int32_t detail;
  };

  const ProbeMapCase cases[] = {
      {Err::I2C_NACK_ADDR, -101},
      {Err::I2C_NACK_DATA, -102},
      {Err::I2C_TIMEOUT, -103},
      {Err::I2C_BUS, -104},
      {Err::I2C_ERROR, -105},
  };

  for (const ProbeMapCase& c : cases) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    dev._config = makeConfig(bus);
    bus.readStatus = Status::Error(c.transportErr, "transport error", c.detail);

    Status st = dev.probe();

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.transportErr),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(c.detail, st.detail);
    TEST_ASSERT_EQUAL_STRING("transport error", st.msg);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                            static_cast<uint8_t>(dev.state()));
  }
}

void test_probe_success_and_failure_do_not_update_health_or_state() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 2;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.nowMs = 3000U;
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "tracked timeout", -201);
  Flags flags;
  Status st = dev.readFlags(flags);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  const uint32_t degradedSuccess = dev.totalSuccess();
  const uint32_t degradedFailures = dev.totalFailures();
  const uint8_t degradedConsecutive = dev.consecutiveFailures();
  const uint32_t degradedLastOk = dev.lastOkMs();
  const uint32_t degradedLastError = dev.lastErrorMs();

  bus.readStatus = Status::Ok();
  st = dev.probe();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(degradedSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(degradedFailures, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(degradedConsecutive, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(degradedLastOk, dev.lastOkMs());
  TEST_ASSERT_EQUAL_UINT32(degradedLastError, dev.lastErrorMs());

  bus.readStatus = Status::Error(Err::I2C_BUS, "raw bus error", -202);
  st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-202, st.detail);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(degradedSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(degradedFailures, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(degradedConsecutive, dev.consecutiveFailures());

  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "tracked timeout", -203);
  st = dev.readFlags(flags);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  const uint32_t offlineSuccess = dev.totalSuccess();
  const uint32_t offlineFailures = dev.totalFailures();
  const uint8_t offlineConsecutive = dev.consecutiveFailures();

  bus.readStatus = Status::Ok();
  st = dev.probe();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(offlineSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(offlineFailures, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(offlineConsecutive, dev.consecutiveFailures());
}

void test_probe_failure_does_not_update_health() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t beforeSuccess = dev.totalSuccess();
  const uint32_t beforeFailures = dev.totalFailures();

  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced timeout", -7);
  Status st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-7, st.detail);
  TEST_ASSERT_EQUAL_UINT32(beforeSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(beforeFailures, dev.totalFailures());
}

void test_probe_id_mismatch_does_not_update_health() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t beforeSuccess = dev.totalSuccess();
  const uint32_t beforeFailures = dev.totalFailures();
  bus.registers[cmd::REG_DEVICE_ID] = 0x0000;

  Status st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(beforeFailures, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_recover_failure_updates_health() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced timeout", -9);
  Status st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
}

void test_recover_id_mismatch_updates_health() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.nowMs = 2222;
  bus.registers[cmd::REG_DEVICE_ID] = 0x0000;
  Status st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(2222u, dev.lastErrorMs());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                          static_cast<uint8_t>(dev.lastError().code));
}

void test_recover_success_returns_ready() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced timeout", -9);
  (void)dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));

  bus.readStatus = Status::Ok();
  bus.nowMs = 4321;
  Status st = dev.recover();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(4321u, dev.lastOkMs());
}

void test_start_conversion_wraparound_reaches_ready() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  seedSample(bus, cmd::REG_RESULT, 1, 0x12345, 7);

  bus.nowMs = 0xFFFFFFF8u;
  Status st = dev.startConversion();
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_FALSE(dev.conversionReady());

  bus.nowMs = 120u;
  dev.tick(bus.nowMs);
  TEST_ASSERT_TRUE(dev.conversionReady());

  Sample sample;
  st = dev.readSample(sample);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(1u, sample.exponent);
  TEST_ASSERT_EQUAL_UINT32(0x12345u, sample.mantissa);
}

void test_read_blocking_rejects_stalled_clock() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Sample sample;
  Status st = dev.readBlocking(sample, Mode::ONE_SHOT, 5);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG), static_cast<uint8_t>(st.code));
  SettingsSnapshot timedOut;
  TEST_ASSERT_TRUE(dev.getSettings(timedOut).ok());
  TEST_ASSERT_TRUE(timedOut.conversionStarted);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::ONE_SHOT),
                          static_cast<uint8_t>(timedOut.pendingMode));

  FakeBus continuousBus;
  OPT4001::OPT4001 continuousDev;
  Config cfg = makeConfig(continuousBus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(continuousDev.begin(cfg).ok());

  st = continuousDev.readBlocking(sample, 5);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG), static_cast<uint8_t>(st.code));
}

void test_bind_and_unbind_are_bus_silent() {
  FakeBus bus;
  OPT4001::OPT4001 dev;

  Status st = dev.startAttach();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_BOUND),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);

  st = dev.bind(makeConfig(bus));
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isBound());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.bound);
  TEST_ASSERT_FALSE(snap.initialized);

  dev.unbind();
  TEST_ASSERT_FALSE(dev.isBound());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_NULL(dev.getConfig().i2cWrite);
  TEST_ASSERT_NULL(dev.getConfig().i2cWriteRead);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
}

void test_attach_configurable_budget_can_complete_all_five_instructions() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());

  const Status st = dev.poll(bus.nowMs, 5U);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(4U, bus.writeCalls);
}

void test_attach_write_failures_stop_at_exact_phase_and_mark_partial_truth() {
  for (uint32_t writePhase = 1U; writePhase <= 4U; ++writePhase) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
    bus.failWriteCall = writePhase;
    TEST_ASSERT_TRUE(dev.startAttach().inProgress());

    const Status st = dev.poll(bus.nowMs, 8U);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FALSE(dev.pollBusy());
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(writePhase, bus.writeCalls);
    // Even the first generic bus error can follow delivery on a new binding.
    assertHardwareConfigDirty(dev, true);
    assertHardwareConfigDirtyError(dev, st);
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
  }
}

void test_attach_default_budget_uses_exactly_one_callback_per_poll() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());

  for (uint8_t phase = 0; phase < 5U; ++phase) {
    const uint32_t callbacksBefore = bus.readCalls + bus.writeCalls;
    const Status st = dev.poll(bus.nowMs);
    TEST_ASSERT_EQUAL_UINT32(callbacksBefore + 1U,
                             bus.readCalls + bus.writeCalls);
    if (phase < 4U) {
      TEST_ASSERT_TRUE(st.inProgress());
      TEST_ASSERT_TRUE(dev.pollBusy());
      TEST_ASSERT_FALSE(dev.isInitialized());
    } else {
      TEST_ASSERT_TRUE(st.ok());
      TEST_ASSERT_FALSE(dev.pollBusy());
      TEST_ASSERT_TRUE(dev.isInitialized());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                              static_cast<uint8_t>(dev.state()));
    }
  }
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(4U, bus.writeCalls);
}

void test_attach_zero_budget_and_identity_failure_are_bounded() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());

  Status st = dev.poll(bus.nowMs, 0);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);

  bus.registers[cmd::REG_DEVICE_ID] = 0;
  st = dev.poll(bus.nowMs, 8);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_attach_cancel_reports_partial_config_truthfully_without_i2c() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());

  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).inProgress());
  const uint32_t callbacksBeforeCleanCancel = bus.readCalls + bus.writeCalls;
  Status st = dev.cancelPollJob();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(callbacksBeforeCleanCancel,
                           bus.readCalls + bus.writeCalls);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());

  TEST_ASSERT_TRUE(dev.startAttach().inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2).inProgress());
  const uint32_t callbacksBeforeDirtyCancel = bus.readCalls + bus.writeCalls;
  st = dev.cancelPollJob();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(callbacksBeforeDirtyCancel,
                           bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_TRUE(dev.cancelPollJob().ok());
}

void test_cancel_config_and_reset_jobs_preserves_hardware_truth() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::RANGE_2,
                                                  ConversionTime::MS_25,
                                                  Mode::CONTINUOUS).inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).inProgress());
  const uint32_t callbacksBeforeConfigCancel = bus.readCalls + bus.writeCalls;
  Status st = dev.cancelPollJob();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT32(callbacksBeforeConfigCancel,
                           bus.readCalls + bus.writeCalls);

  TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).inProgress());
  const uint32_t callbacksBeforeResetCancel = bus.readCalls + bus.writeCalls;
  st = dev.cancelPollJob();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT32(callbacksBeforeResetCancel,
                           bus.readCalls + bus.writeCalls);
}

void test_power_down_is_error_honest_and_end_keeps_legacy_attempt() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.writeStatus = Status::Error(Err::I2C_BUS, "forced power-down failure", -90);
  const uint32_t failedWriteBefore = bus.writeCalls;
  Status st = dev.powerDown();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(dev.getMode()));
  TEST_ASSERT_EQUAL_UINT32(failedWriteBefore + 1U, bus.writeCalls);

  bus.writeStatus = Status::Ok();
  st = dev.powerDown();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                          static_cast<uint8_t>(dev.getMode()));
  TEST_ASSERT_EQUAL_UINT16(0U,
      static_cast<uint16_t>(bus.registers[cmd::REG_CONFIGURATION] & cmd::MASK_MODE));

  const uint32_t endWriteBefore = bus.writeCalls;
  dev.end();
  TEST_ASSERT_EQUAL_UINT32(endWriteBefore + 1U, bus.writeCalls);
  TEST_ASSERT_TRUE(dev.isBound());
  TEST_ASSERT_FALSE(dev.isInitialized());
}

static void advanceAcrossTimeout(void* user) {
  FakeBus& bus = *static_cast<FakeBus*>(user);
  if (++bus.yieldCount >= 9) {
    TEST_FAIL_MESSAGE("Blocking wait missed the timeout across wrap");
  }
  if (bus.skipMaxByTwo) {
    // The longest step that counts as time passed, see elapsedSince().
    bus.nowMs += bus.yieldCount == 1 ? UINT32_MAX - 60000U : 60001U;
  } else {
    bus.nowMs += 1U << 30;
  }
}

void test_blocking_timeout_expires_when_clock_skips_uint32_max() {
  for (Mode mode : {Mode::CONTINUOUS, Mode::POWER_DOWN}) {
    for (bool skipByTwo : {false, true}) {
      FakeBus bus;
      bus.autoCompleteConversions = false;
      bus.skipMaxByTwo = skipByTwo;
      Config cfg = makeConfig(bus);
      cfg.mode = mode;
      cfg.cooperativeYield = advanceAcrossTimeout;
      OPT4001::OPT4001 dev;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      bus.nowMs += 70000;  // Keep the continuous gate open even at start - 60001 ms.
      const uint32_t reads = bus.readCalls;
      const uint32_t writes = bus.writeCalls;
      const uint32_t start = bus.nowMs;
      Sample sample;
      TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, UINT32_MAX).is(Err::TIMEOUT));
      if (mode == Mode::CONTINUOUS) {
        TEST_ASSERT_EQUAL_UINT32(start, bus.nowMs);
        TEST_ASSERT_EQUAL_UINT32(skipByTwo ? 2 : 4, bus.yieldCount);
        TEST_ASSERT_EQUAL_UINT32(reads + (skipByTwo ? 2 : 4), bus.readCalls);
        TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
      } else {
        // The one-shot itself has a limit, so the wait ends at the first look after it.
        TEST_ASSERT_EQUAL_UINT32(1, bus.yieldCount);
        TEST_ASSERT_EQUAL_UINT32(writes + 1, bus.writeCalls);
        TEST_ASSERT_FALSE(dev._conversionStarted);
      }
      TEST_ASSERT_FALSE(dev.hasSample());
      TEST_ASSERT_EQUAL_UINT32(0, dev.totalFailures());
    }
  }
}

void test_blocking_zero_and_short_timeouts_across_wrap() {
  for (Mode mode : {Mode::CONTINUOUS, Mode::POWER_DOWN}) {
    FakeBus bus;
    bus.nowMs = UINT32_MAX - 1U;
    bus.autoCompleteConversions = false;
    Config cfg = makeConfig(bus);
    cfg.mode = mode;
    cfg.cooperativeYield = fakeAdvancingYield;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    const uint32_t reads = bus.readCalls;
    const uint32_t writes = bus.writeCalls;
    Sample sample;
    TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, 0).is(Err::TIMEOUT));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX - 1U, bus.nowMs);
    TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, 3).is(Err::TIMEOUT));
    TEST_ASSERT_EQUAL_UINT32(1, bus.nowMs);
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(writes + (mode == Mode::POWER_DOWN ? 1 : 0), bus.writeCalls);
    bus.nowMs += 110;
    seedSample(bus, cmd::REG_RESULT, 0, 100, 1);
    if (mode == Mode::POWER_DOWN) forceHardwareMode(bus, Mode::POWER_DOWN);
    markConversionReady(bus);
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  }
}

void test_blocking_reads_accept_full_uint32_timeout_range() {
  FakeBus continuousBus;
  OPT4001::OPT4001 continuousDev;
  Config continuousCfg = makeConfig(continuousBus);
  continuousCfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(continuousDev.begin(continuousCfg).ok());
  seedSample(continuousBus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  continuousBus.nowMs += continuousDev.getConversionTimeMs();
  markConversionReady(continuousBus);

  Sample sample;
  Status st = continuousDev.readFreshBlocking(sample, UINT32_MAX);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x12345U, sample.mantissa);

  FakeBus oneShotBus;
  OPT4001::OPT4001 oneShotDev;
  Config oneShotCfg = makeConfig(oneShotBus);
  oneShotCfg.conversionTime = ConversionTime::US_600;
  oneShotCfg.quickWake = true;
  oneShotCfg.cooperativeYield = fakeAdvancingYield;
  TEST_ASSERT_TRUE(oneShotDev.begin(oneShotCfg).ok());
  seedSample(oneShotBus, cmd::REG_RESULT, 0, 0x23456, 2, true);

  st = oneShotDev.readFreshBlocking(sample, Mode::ONE_SHOT, UINT32_MAX);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x23456U, sample.mantissa);
}

void test_read_sample_decodes_lux_and_crc() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 2, 0x34567, 9, true);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  Sample sample;
  Status st = dev.readSample(sample);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(sample.crcValid);
  TEST_ASSERT_EQUAL_UINT8(2u, sample.exponent);
  TEST_ASSERT_EQUAL_UINT32(0x34567u, sample.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0xD159Cu, sample.adcCodes);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, sample.adcCodes * dev.getLuxLsb(), sample.lux);
  TEST_ASSERT_TRUE(dev.hasSample());
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.sampleTimestampMs());

  Sample cached;
  TEST_ASSERT_TRUE(dev.getLastSample(cached).ok());
  TEST_ASSERT_EQUAL_UINT32(sample.adcCodes, cached.adcCodes);

  bus.nowMs += 250;
  TEST_ASSERT_EQUAL_UINT32(250u, dev.sampleAgeMs(bus.nowMs));
}

void test_raw_lux_vectors_use_64_bit_intermediates() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  struct RawVector {
    uint8_t exponent;
    uint32_t mantissa;
    uint64_t adcCodes;
    float sotLux;
    float picoLux;
  };
  const RawVector vectors[] = {
    {0, 0x00000, 0ULL, 0.0f, 0.0f},
    {0, 0x00001, 1ULL, 0.0004375f, 0.0003125f},
    {2, 0x34567, 857500ULL, 375.15625f, 267.96875f},
    {8, 0x00001, 256ULL, 0.112f, 0.08f},
    {8, 0xFFFFF, 268435200ULL, 117440.4f, 83886.0f},
  };

  for (const RawVector& v : vectors) {
    uint64_t adcCodes = UINT64_MAX;
    float lux = -1.0f;
    const float tolerance = (v.adcCodes > 1000000ULL) ? 0.1f : 0.001f;
    TEST_ASSERT_TRUE(dev.rawToAdcCodes(v.exponent, v.mantissa, adcCodes).ok());
    TEST_ASSERT_EQUAL_UINT64(v.adcCodes, adcCodes);
    TEST_ASSERT_TRUE(dev.rawToLux(v.exponent, v.mantissa, lux).ok());
    TEST_ASSERT_FLOAT_WITHIN(tolerance, v.sotLux, lux);
    TEST_ASSERT_FLOAT_WITHIN(tolerance, v.sotLux,
                             dev.rawToLux(v.exponent, v.mantissa));

    TEST_ASSERT_TRUE(dev.setPackageVariant(PackageVariant::PICOSTAR).ok());
    TEST_ASSERT_TRUE(dev.rawToLux(v.exponent, v.mantissa, lux).ok());
    TEST_ASSERT_FLOAT_WITHIN(tolerance, v.picoLux, lux);
    TEST_ASSERT_TRUE(dev.setPackageVariant(PackageVariant::SOT_5X3).ok());
  }
}

void test_raw_lux_rejects_invalid_result_fields_without_shift_ub() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  struct InvalidRaw {
    uint8_t exponent;
    uint32_t mantissa;
  };
  const InvalidRaw invalid[] = {
    {9, 0x00001},
    {15, 0x00001},
    {31, 0x00001},
    {32, 0x00001},
    {0, 0x100000},
  };

  for (const InvalidRaw& v : invalid) {
    uint64_t adcCodes = UINT64_MAX;
    float lux = 1.0f;
    Status st = dev.rawToAdcCodes(v.exponent, v.mantissa, adcCodes);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT64(0ULL, adcCodes);

    st = dev.rawToLux(v.exponent, v.mantissa, lux);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_TRUE(std::isnan(lux));
    TEST_ASSERT_TRUE(std::isnan(dev.rawToLux(v.exponent, v.mantissa)));
  }
}

void test_decode_invalid_result_exponent_caches_frame_error() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 1, 0x12345, 1, true);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);
  Sample valid;
  TEST_ASSERT_TRUE(dev.readSample(valid).ok());
  TEST_ASSERT_TRUE(dev.hasSample());
  TEST_ASSERT_EQUAL_UINT32(0x12345u, valid.mantissa);

  seedSample(bus, cmd::REG_RESULT, 9, 0x00001, 2, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  Sample invalid;
  Status st = dev.readSample(invalid);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(std::isnan(invalid.lux));

  Sample cached;
  TEST_ASSERT_TRUE(dev.getLastSample(cached).ok());
  // Invalid hardware data now follows the CRC_ERROR data-bearing contract:
  // replace the cache and consume readiness, but retain the trusted baseline.
  TEST_ASSERT_EQUAL_UINT8(invalid.exponent, cached.exponent);
  TEST_ASSERT_EQUAL_UINT32(invalid.mantissa, cached.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0U, cached.adcCodes);
  TEST_ASSERT_TRUE(std::isnan(cached.lux));
  TEST_ASSERT_EQUAL_UINT8(valid.counter, dev._lastFreshCounter);
  TEST_ASSERT_FALSE(dev._conversionReady);
}

void test_crc_vectors_use_datasheet_oracle() {
  OPT4001::OPT4001 dev;

  struct CrcVector {
    uint8_t exponent;
    uint32_t mantissa;
    uint8_t counter;
    uint8_t crc;
    uint16_t resultReg;
    uint16_t lsbCrcReg;
  };
  const CrcVector vectors[] = {
    {0, 0x00000, 0, 0x0, 0x0000, 0x0000},
    {0, 0x00001, 0, 0x1, 0x0000, 0x0101},
    {1, 0x12345, 6, 0x2, 0x1123, 0x4562},
    {2, 0x34567, 9, 0x7, 0x2345, 0x6797},
    {3, 0x44444, 4, 0x2, 0x3444, 0x4442},
    {8, 0xFFFFF, 15, 0xF, 0x8FFF, 0xFFFF},
    {8, 0x80000, 1, 0x9, 0x8800, 0x0019},
    {4, 0x00F0F, 10, 0x5, 0x400F, 0x0FA5},
    {7, 0xABCDE, 5, 0xE, 0x7ABC, 0xDE5E},
  };

  for (const CrcVector& v : vectors) {
    TEST_ASSERT_EQUAL_HEX8(v.crc, datasheetCrc(v.exponent, v.mantissa, v.counter));
    TEST_ASSERT_EQUAL_HEX16(v.resultReg, sampleResultReg(v.exponent, v.mantissa));
    TEST_ASSERT_EQUAL_HEX16(v.lsbCrcReg, sampleLsbCrcReg(v.mantissa, v.counter, v.crc));

    Sample sample;
    Status st = dev._decodeSampleRegisters(v.resultReg, v.lsbCrcReg, sample);
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_TRUE(sample.crcValid);
    TEST_ASSERT_EQUAL_UINT8(v.exponent, sample.exponent);
    TEST_ASSERT_EQUAL_UINT32(v.mantissa, sample.mantissa);
    TEST_ASSERT_EQUAL_UINT8(v.counter, sample.counter);
    TEST_ASSERT_EQUAL_HEX8(v.crc, sample.crc);
  }
}

void test_crc_mismatch_preserves_received_crc_and_decode_fields() {
  OPT4001::OPT4001 dev;
  const uint8_t expectedCrc = datasheetCrc(0, 0x23456, 3);
  const uint8_t receivedCrc = static_cast<uint8_t>(expectedCrc ^ 0x1U);
  const uint16_t resultReg = sampleResultReg(0, 0x23456);
  const uint16_t lsbCrcReg = sampleLsbCrcReg(0x23456, 3, receivedCrc);

  Sample sample;
  Status st = dev._decodeSampleRegisters(resultReg, lsbCrcReg, sample);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(sample.crcValid);
  TEST_ASSERT_EQUAL_UINT8(receivedCrc, sample.crc);
  TEST_ASSERT_EQUAL_UINT8(0u, sample.exponent);
  TEST_ASSERT_EQUAL_UINT32(0x23456u, sample.mantissa);
  TEST_ASSERT_EQUAL_UINT8(3u, sample.counter);

  dev._config.verifyCrc = false;
  st = dev._decodeSampleRegisters(resultReg, lsbCrcReg, sample);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(sample.crcValid);
  TEST_ASSERT_EQUAL_UINT8(receivedCrc, sample.crc);
}

void test_zero_timestamp_sample_age_uses_valid_flag() {
  OPT4001::OPT4001 dev;
  TEST_ASSERT_EQUAL_UINT32(0u, dev.sampleAgeMs(123u));

  dev._lastSampleValid = true;
  dev._lastSampleTimestampMs = 0;
  TEST_ASSERT_EQUAL_UINT32(123u, dev.sampleAgeMs(123u));
}

void test_crc_mismatch_returns_error_when_enabled() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 3, false);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  Sample sample;
  Status st = dev.readSample(sample);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(sample.crcValid);
}

void test_crc_mismatch_allowed_when_verification_disabled() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.verifyCrc = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 3, false);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  Sample sample;
  Status st = dev.readSample(sample);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(sample.crcValid);
}

void test_lux_helpers_preserve_outputs_on_crc_warning() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 1, 0x12345, 6, false);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  const uint32_t adcCodes = 0x12345u << 1U;
  const float expectedLux = dev.adcCodesToLux(adcCodes);
  const uint64_t expectedMicroLux =
      (static_cast<uint64_t>(adcCodes) * cmd::MICRO_LUX_NUMERATOR_SOT_5X3 + 5ULL) / 10ULL;

  float lux = 0.0f;
  Status st = dev.readLux(lux);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, expectedLux, lux);

  seedSample(bus, cmd::REG_RESULT, 1, 0x12345, 7, false);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  uint64_t microLux = 0;
  st = dev.readMicroLux(microLux);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT64(expectedMicroLux, microLux);

  seedSample(bus, cmd::REG_RESULT, 1, 0x12345, 8, false);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  uint32_t milliLux = 0;
  st = dev.readMilliLux(milliLux);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>((expectedMicroLux + 500ULL) / 1000ULL), milliLux);
}

void test_read_burst_decodes_fifo() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 1, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 2, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 3, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 4, true);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  BurstFrame frame;
  Status st = dev.readBurst(frame);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x11111u, frame.newest.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0x22222u, frame.fifo0.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0x33333u, frame.fifo1.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0x44444u, frame.fifo2.mantissa);
}

void test_read_burst_nonburst_path_decodes_fifo() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.burstMode = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 1, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 2, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 3, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 4, true);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  BurstFrame frame;
  Status st = dev.readBurst(frame);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x11111u, frame.newest.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0x22222u, frame.fifo0.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0x33333u, frame.fifo1.mantissa);
  TEST_ASSERT_EQUAL_UINT32(0x44444u, frame.fifo2.mantissa);
}

void test_read_burst_all_four_slots_valid_populates_fields_and_counter_order() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  BurstFrame frame;
  Status st = readSeededBurst(true, true, true, true, frame, dev);
  TEST_ASSERT_TRUE(st.ok());
  assertBurstFrameFields(dev, frame, true, true, true, true);
}

void test_read_burst_newest_crc_error_populates_all_slots() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  BurstFrame frame;
  Status st = readSeededBurst(false, true, true, true, frame, dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  assertBurstFrameFields(dev, frame, false, true, true, true);
}

void test_read_burst_middle_fifo_crc_error_populates_all_slots() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  BurstFrame frame;
  Status st = readSeededBurst(true, true, false, true, frame, dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  assertBurstFrameFields(dev, frame, true, true, false, true);
}

void test_read_burst_last_fifo_crc_error_populates_all_slots() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  BurstFrame frame;
  Status st = readSeededBurst(true, true, true, false, frame, dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  assertBurstFrameFields(dev, frame, true, true, true, false);
}

void test_read_burst_multiple_crc_errors_populates_all_slots() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  BurstFrame frame;
  Status st = readSeededBurst(false, true, false, false, frame, dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  assertBurstFrameFields(dev, frame, false, true, false, false);
}

void test_read_burst_nonburst_path_aggregates_crc_and_populates_all_slots() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.burstMode = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  BurstFrame frame;
  Status st = readSeededBurst(true, false, true, false, frame, dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  assertBurstFrameFields(dev, frame, true, false, true, false);
}

void test_poll_read_burst_status_and_burst_share_budget_two() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  markConversionReady(bus);

  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
  Status st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_TRUE(dev.lastPollStatus().ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);

  BurstFrame frame;
  TEST_ASSERT_TRUE(dev.getLastBurst(frame).ok());
  assertBurstFrameFields(dev, frame, true, true, true, true);

  Sample cached;
  TEST_ASSERT_TRUE(dev.getLastSample(cached).ok());
  TEST_ASSERT_EQUAL_UINT32(frame.newest.mantissa, cached.mantissa);
}

void test_poll_read_sample_uses_burst_primitive_without_publishing_burst() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  markConversionReady(bus);

  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  Status st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);

  Sample sample;
  TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT32(0x11111u, sample.mantissa);

  BurstFrame frame;
  st = dev.getLastBurst(frame);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                          static_cast<uint8_t>(st.code));
}

void test_poll_read_burst_budget_one_splits_status_and_burst() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 1, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 2, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 3, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 4, true);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  markConversionReady(bus);

  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());

  Status st = dev.poll(bus.nowMs, 1);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);

  st = dev.poll(bus.nowMs, 1);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
}

void test_poll_zero_budget_does_not_touch_i2c() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  markConversionReady(bus);

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());

  Status st = dev.poll(bus.nowMs, 0);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
}

void test_poll_read_burst_delay_gate_consumes_no_instruction() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.conversionTime = ConversionTime::MS_100;
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t startMs = bus.nowMs;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());

  Status st = dev.poll(startMs + 99U, 2);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 1, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 2, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 3, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 4, true);
  markConversionReady(bus);
  bus.nowMs = startMs + 100U;
  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
}

static void assertFreshReadsRejected(OPT4001::OPT4001& dev, FakeBus& bus, Err error) {
  const uint32_t reads = bus.readCalls, writes = bus.writeCalls;
  const uint32_t gpio = bus.gpioReads, now = bus.nowMs;
  const uint32_t successes = dev.totalSuccess(), failures = dev.totalFailures();
  const auto job = dev._pollJob;
  const auto step = dev._pollStep;
  SettingsSnapshot before;
  TEST_ASSERT_TRUE(dev.getSettings(before).ok());
  const bool hadSample = dev.hasSample();
  const uint32_t timestamp = dev.sampleTimestampMs();
  Sample sample;
  BurstFrame burst;
  float lux = -1;
  uint32_t milliLux = 0;
  uint64_t microLux = 0;
  bool flag = true;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(error));
  TEST_ASSERT_TRUE(dev.readBurst(burst).is(error));
  TEST_ASSERT_TRUE(dev.readSampleSlot(0, sample).is(error));
  TEST_ASSERT_TRUE(dev.conversionReady(flag).is(error));
  TEST_ASSERT_FALSE(flag);
  TEST_ASSERT_FALSE(dev.conversionReady());
  flag = true;
  TEST_ASSERT_TRUE(dev.tryReadFreshSample(sample, flag).is(error));
  TEST_ASSERT_FALSE(flag);
  flag = true;
  TEST_ASSERT_TRUE(dev.tryReadSample(sample, flag).is(error));
  TEST_ASSERT_FALSE(flag);
  flag = true;
  TEST_ASSERT_TRUE(dev.tryReadLux(lux, flag).is(error));
  TEST_ASSERT_FALSE(flag);
  TEST_ASSERT_TRUE(dev.readLux(lux).is(error));
  TEST_ASSERT_TRUE(dev.readMilliLux(milliLux).is(error));
  TEST_ASSERT_TRUE(dev.readMicroLux(microLux).is(error));
  TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, 2).is(error));
  TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, Mode::ONE_SHOT, 0).is(error));
  TEST_ASSERT_TRUE(dev.readBlocking(sample, 2).is(error));
  TEST_ASSERT_TRUE(dev.readBlocking(sample, Mode::ONE_SHOT, 0).is(error));
  TEST_ASSERT_TRUE(dev.readBlockingLux(lux, 2).is(error));
  TEST_ASSERT_TRUE(dev.readBlockingLux(lux, Mode::ONE_SHOT, 0).is(error));
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(gpio, bus.gpioReads);
  TEST_ASSERT_EQUAL_UINT32(now, bus.nowMs);  // Each yield advances one millisecond.
  TEST_ASSERT_EQUAL_UINT32(successes, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(failures, dev.totalFailures());
  TEST_ASSERT_TRUE(dev._pollJob == job && dev._pollStep == step);
  SettingsSnapshot after;
  TEST_ASSERT_TRUE(dev.getSettings(after).ok());
  TEST_ASSERT_EQUAL(before.conversionReady, after.conversionReady);
  TEST_ASSERT_EQUAL(before.sampleAvailable, after.sampleAvailable);
  TEST_ASSERT_EQUAL(hadSample, dev.hasSample());
  TEST_ASSERT_EQUAL_UINT32(timestamp, dev.sampleTimestampMs());
}

void test_fresh_read_admission_precedes_timing_gpio_and_cached_evidence() {
  enum class Gate { CLOSED, RETRY, OPEN, CACHED, INT_HINT };
  for (Gate gate : {Gate::CLOSED, Gate::RETRY, Gate::OPEN, Gate::CACHED, Gate::INT_HINT}) {
    FakeBus bus;
    bus.autoCompleteConversions = false;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONTINUOUS;
    cfg.cooperativeYield = fakeAdvancingYield;
    cfg.intConfig = IntConfig::EVERY_CONVERSION;
    cfg.intPin = 1;
    cfg.gpioRead = fakeGpioRead;
    cfg.gpioUser = &bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    if (gate != Gate::CLOSED) {
      bus.nowMs += 100;
    }
    if (gate == Gate::CACHED || gate == Gate::INT_HINT) {
      seedSample(bus, cmd::REG_RESULT, 0, 100, 1);
      markConversionReady(bus);
      TEST_ASSERT_TRUE(dev.conversionReady());
      if (gate == Gate::INT_HINT) {
        Sample sample;
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        bus.gpioLevel = false;
      }
    }
    TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
    if (gate == Gate::RETRY) {
      TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).inProgress());
    }
    TEST_ASSERT_EQUAL(gate == Gate::RETRY, dev._readinessRetryArmed);
    assertFreshReadsRejected(dev, bus, Err::BUSY);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSampleSlot(4, sample).is(Err::INVALID_PARAM));
    seedSample(bus, cmd::REG_RESULT, 0, 200, 2);
    markConversionReady(bus);
    bus.nowMs += 100;
    for (int i = 0; i < 2 && dev.pollBusy(); ++i) {
      const uint32_t before = bus.readCalls;
      const Status st = dev.poll(bus.nowMs, 1);
      TEST_ASSERT_TRUE(st.ok() || st.inProgress());
      TEST_ASSERT_EQUAL_UINT32(before + 1, bus.readCalls);
    }
    TEST_ASSERT_FALSE(dev.pollBusy());
    TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(2, sample.counter);
  }
}

void test_fresh_read_admission_during_attach_reset_and_pending_one_shot() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  cfg.cooperativeYield = fakeAdvancingYield;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());
  assertFreshReadsRejected(dev, bus, Err::NOT_INITIALIZED);
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 5).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  assertFreshReadsRejected(dev, bus, Err::BUSY);
  TEST_ASSERT_TRUE(dev.cancelPollJob().is(Err::CANCELLED));
  seedSample(bus, cmd::REG_RESULT, 0, 300, 3);
  const uint32_t writes = bus.writeCalls;
  Sample sample;
  TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, 150).ok());
  TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "no answer");
  Flags flags;
  TEST_ASSERT_TRUE(dev.readFlags(flags).is(Err::I2C_TIMEOUT));
  bus.readStatus = Status::Ok();
  TEST_ASSERT_TRUE(dev.state() == DriverState::OFFLINE);
  TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
  assertFreshReadsRejected(dev, bus, Err::BUSY);
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 5).ok());
}

void test_blocking_read_propagates_refused_one_shot_start() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeAdvancingYield;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t now = bus.nowMs, reads = bus.readCalls, writes = bus.writeCalls;
  bus.writeStatus = Status::Error(Err::BUSY, "adapter busy", 81);
  Sample sample;
  assertStatusSame(bus.writeStatus, dev.readFreshBlocking(sample, 2));
  TEST_ASSERT_EQUAL_UINT32(now, bus.nowMs);
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writes + 1, bus.writeCalls);
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_EQUAL_UINT32(0, dev.totalFailures());
}

void test_poll_busy_blocks_tick_and_synchronous_i2c() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.conversionTime = ConversionTime::MS_100;
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t startMs = bus.nowMs;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());

  bus.nowMs = startMs + 100U;
  dev.tick(bus.nowMs);
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  Flags flags;
  Status st = dev.readFlags(flags);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);

  st = dev.setPackageVariant(PackageVariant::PICOSTAR);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PackageVariant::SOT_5X3),
                          static_cast<uint8_t>(dev.getPackageVariant()));
  st = dev.setVerifyCrc(false);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.getVerifyCrc());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  markConversionReady(bus);
  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
}

void test_poll_read_burst_fifo_full_gate_uses_four_sample_cadence() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.conversionTime = ConversionTime::MS_100;
  cfg.intConfig = IntConfig::FIFO_FULL;
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t startMs = bus.nowMs;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());

  bus.nowMs = startMs + 400U;
  Status st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  markConversionReady(bus);
  bus.nowMs = startMs + 401U;
  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
}

void test_poll_read_burst_one_shot_forced_auto_gate_uses_full_budget() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::POWER_DOWN;
  cfg.conversionTime = ConversionTime::US_600;
  cfg.quickWake = false;
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  Status st = dev.startConversion(Mode::ONE_SHOT_FORCED_AUTO);
  TEST_ASSERT_TRUE(st.inProgress());
  const uint32_t startMs = bus.nowMs;
  const uint32_t readyMs = startMs + dev.getOneShotBudgetMs(Mode::ONE_SHOT_FORCED_AUTO);
  const uint32_t readsBefore = bus.readCalls;

  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
  bus.nowMs = readyMs - 1U;
  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  markConversionReady(bus);
  forceHardwareMode(bus, Mode::POWER_DOWN);
  bus.nowMs = readyMs;
  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
}

void test_poll_config_apply_honors_instruction_budget() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t writesBefore = bus.writeCalls;
  Status st = dev.startConfigureMeasurement(Range::RANGE_2,
                                            ConversionTime::MS_25,
                                            Mode::CONTINUOUS,
                                            true);
  TEST_ASSERT_TRUE(st.inProgress());

  st = dev.poll(bus.nowMs, 2);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 2U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO),
                          static_cast<uint8_t>(dev.getRange()));

  st = dev.poll(bus.nowMs, 1);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 3U, bus.writeCalls);

  st = dev.poll(bus.nowMs, 1);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 4U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::RANGE_2),
                          static_cast<uint8_t>(dev.getRange()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_25),
                          static_cast<uint8_t>(dev.getConversionTime()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(dev.getMode()));
  TEST_ASSERT_TRUE(dev.getQuickWake());
  assertHardwareConfigDirty(dev, false);
}

void test_poll_config_apply_failure_stops_and_reports_status() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t writesBefore = bus.writeCalls;
  bus.failWriteCall = writesBefore + 3U;
  Status st = dev.startConfigureMeasurement(Range::RANGE_3,
                                            ConversionTime::MS_50,
                                            Mode::CONTINUOUS,
                                            true);
  TEST_ASSERT_TRUE(st.inProgress());

  st = dev.poll(bus.nowMs, 4);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-22, st.detail);
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 3U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO),
                          static_cast<uint8_t>(dev.getRange()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                          static_cast<uint8_t>(dev.getMode()));
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, st);
}

void test_poll_reset_and_reapply_failure_after_reset_stops_dirty_uninit() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.setRange(Range::RANGE_4).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 9, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 8, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 7, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 6, true);
  markConversionReady(bus);
  BurstFrame frame;
  TEST_ASSERT_TRUE(dev.readBurst(frame).ok());
  TEST_ASSERT_TRUE(dev.hasSample());
  TEST_ASSERT_TRUE(dev.getLastBurst(frame).ok());

  const uint32_t writesBefore = bus.writeCalls;
  bus.failWriteCall = writesBefore + 2U;
  Status st = dev.startResetAndReapply();
  TEST_ASSERT_TRUE(st.inProgress());

  st = dev.poll(bus.nowMs, 1);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 1U, bus.writeCalls);

  st = dev.poll(bus.nowMs, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  const Status failureStatus = st;
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_FALSE(dev.hasSample());
  st = dev.getLastBurst(frame);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                          static_cast<uint8_t>(st.code));
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, failureStatus);
}

void test_set_thresholds_lux_updates_threshold_registers() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.setThresholdsLux(10.0f, 1000.0f);
  TEST_ASSERT_TRUE(st.ok());

  Threshold low;
  Threshold high;
  TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
  TEST_ASSERT_GREATER_THAN_UINT32(0u, dev.thresholdToAdcCodes(low));
  TEST_ASSERT_TRUE(dev.thresholdToAdcCodes(high) > dev.thresholdToAdcCodes(low));
}

void test_threshold_lux_helpers_roundtrip() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.setThresholdsLux(10.0f, 1000.0f).ok());

  float lowLux = 0.0f;
  float highLux = 0.0f;
  TEST_ASSERT_TRUE(dev.getThresholdsLux(lowLux, highLux).ok());
  TEST_ASSERT_TRUE(lowLux > 0.0f);
  TEST_ASSERT_TRUE(highLux > lowLux);

  Threshold low;
  Threshold high;
  TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
  TEST_ASSERT_FLOAT_WITHIN(0.5f, dev.thresholdToLux(low), lowLux);
  TEST_ASSERT_FLOAT_WITHIN(5.0f, dev.thresholdToLux(high), highLux);
}

void test_threshold_adc_vectors_use_64_bit_and_legacy_saturates() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  struct ThresholdVector {
    Threshold threshold;
    uint64_t adcCodes;
    uint32_t legacyCodes;
    float sotLux;
  };
  const ThresholdVector vectors[] = {
    {{0, 0x000}, 0ULL, 0U, 0.0f},
    {{0, 0x001}, 256ULL, 256U, 0.112f},
    {{0, 0x0FFF}, 1048320ULL, 1048320U, 458.64f},
    {{1, 0x0800}, 1048576ULL, 1048576U, 458.752f},
    {{11, 0x0FFF}, 2146959360ULL, 2146959360U, 939294.72f},
    {{12, 0x0FFF}, 4293918720ULL, 4293918720U, 1878589.44f},
    {{15, 0x0FFF}, 34351349760ULL, UINT32_MAX, 15028715.52f},
  };

  for (const ThresholdVector& v : vectors) {
    uint64_t adcCodes = UINT64_MAX;
    TEST_ASSERT_TRUE(dev.thresholdToAdcCodes(v.threshold, adcCodes).ok());
    TEST_ASSERT_EQUAL_UINT64(v.adcCodes, adcCodes);
    TEST_ASSERT_EQUAL_UINT32(v.legacyCodes, dev.thresholdToAdcCodes(v.threshold));
    TEST_ASSERT_FLOAT_WITHIN(4.0f, v.sotLux, dev.thresholdToLux(v.threshold));
  }

  Threshold invalidExp{16, 0x0001};
  uint64_t adcCodes = UINT64_MAX;
  Status st = dev.thresholdToAdcCodes(invalidExp, adcCodes);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT64(0ULL, adcCodes);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev.thresholdToAdcCodes(invalidExp));
  TEST_ASSERT_TRUE(std::isnan(dev.thresholdToLux(invalidExp)));

  Threshold invalidResult{0, 0x1000};
  st = dev.thresholdToAdcCodes(invalidResult, adcCodes);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
}

void test_threshold_interrupt_ordering_uses_64_bit_codes() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Threshold highMagnitudeLow{13, 0x0800};
  Threshold lowerMagnitudeHigh{12, 0x0FFF};
  Status st = dev.enableThresholdInterrupt(highMagnitudeLow, lowerMagnitudeHigh);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  Threshold low{12, 0x0FFF};
  Threshold high{13, 0x0800};
  st = dev.enableThresholdInterrupt(low, high);
  TEST_ASSERT_TRUE(st.ok());

  Threshold readLow;
  Threshold readHigh;
  TEST_ASSERT_TRUE(dev.getThresholds(readLow, readHigh).ok());
  TEST_ASSERT_EQUAL_UINT8(low.exponent, readLow.exponent);
  TEST_ASSERT_EQUAL_UINT16(low.result, readLow.result);
  TEST_ASSERT_EQUAL_UINT8(high.exponent, readHigh.exponent);
  TEST_ASSERT_EQUAL_UINT16(high.result, readHigh.result);
}

void test_read_flags_parses_and_clears_ready_flag() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.registers[cmd::REG_FLAGS] = static_cast<uint16_t>(cmd::MASK_CONVERSION_READY_FLAG |
                                                        cmd::MASK_FLAG_H);
  Flags flags;
  Status st = dev.readFlags(flags);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(flags.conversionReady);
  TEST_ASSERT_TRUE(flags.highThreshold);
  TEST_ASSERT_EQUAL_UINT16(0u, bus.registers[cmd::REG_FLAGS] & cmd::MASK_CONVERSION_READY_FLAG);
}

void test_clear_conversion_ready_flag_preserves_window_flags() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.registers[cmd::REG_FLAGS] = static_cast<uint16_t>(cmd::MASK_CONVERSION_READY_FLAG |
                                                        cmd::MASK_FLAG_H |
                                                        cmd::MASK_FLAG_L);
  TEST_ASSERT_TRUE(dev.clearConversionReadyFlag().ok());
  TEST_ASSERT_EQUAL_UINT16(0u, bus.registers[cmd::REG_FLAGS] & cmd::MASK_CONVERSION_READY_FLAG);
  TEST_ASSERT_NOT_EQUAL(0u, bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_H);
  TEST_ASSERT_NOT_EQUAL(0u, bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_L);
}

void test_clear_flags_uses_clear_on_read_semantics() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.registers[cmd::REG_FLAGS] = static_cast<uint16_t>(cmd::MASK_CONVERSION_READY_FLAG |
                                                        cmd::MASK_FLAG_H |
                                                        cmd::MASK_FLAG_L);
  TEST_ASSERT_TRUE(dev.clearFlags().ok());
  TEST_ASSERT_EQUAL_UINT16(0u, bus.registers[cmd::REG_FLAGS] &
                                  static_cast<uint16_t>(cmd::MASK_CONVERSION_READY_FLAG |
                                                        cmd::MASK_FLAG_H |
                                                        cmd::MASK_FLAG_L));
}

void test_read_int_pin_asserted_uses_configured_polarity() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.intPin = 7;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;
  cfg.interruptPolarity = InterruptPolarity::ACTIVE_LOW;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bool asserted = true;
  bus.gpioLevel = true;
  TEST_ASSERT_TRUE(dev.readIntPinAsserted(asserted).ok());
  TEST_ASSERT_FALSE(asserted);

  bus.gpioLevel = false;
  TEST_ASSERT_TRUE(dev.readIntPinAsserted(asserted).ok());
  TEST_ASSERT_TRUE(asserted);

  TEST_ASSERT_TRUE(dev.setInterruptPolarity(InterruptPolarity::ACTIVE_HIGH).ok());
  bus.gpioLevel = true;
  TEST_ASSERT_TRUE(dev.readIntPinAsserted(asserted).ok());
  TEST_ASSERT_TRUE(asserted);
}

void test_write_int_configuration_rejects_bad_fixed_pattern() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.writeIntConfiguration(0x0011);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));
}

void test_read_device_id_returns_raw_register_value() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  uint16_t did = 0;
  Status st = dev.readDeviceId(did);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DEVICE_ID_RESET, did);
}

void test_set_verify_crc_updates_cached_setting() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_TRUE(dev.getVerifyCrc());
  TEST_ASSERT_TRUE(dev.setVerifyCrc(false).ok());
  TEST_ASSERT_FALSE(dev.getVerifyCrc());
}

void test_decoded_register_helpers() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_TRUE(dev.setQuickWake(true).ok());
  TEST_ASSERT_TRUE(dev.setRange(Range::RANGE_3).ok());
  TEST_ASSERT_TRUE(dev.setConversionTime(ConversionTime::MS_25).ok());
  TEST_ASSERT_TRUE(dev.setFaultCount(FaultCount::FAULTS_4).ok());
  TEST_ASSERT_TRUE(dev.setIntDirection(IntDirection::PIN_OUTPUT).ok());
  TEST_ASSERT_TRUE(dev.setIntConfig(IntConfig::FIFO_FULL).ok());
  TEST_ASSERT_TRUE(dev.setBurstMode(false).ok());

  DeviceIdInfo did;
  TEST_ASSERT_TRUE(dev.readDeviceId(did).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DEVICE_ID_RESET, did.raw);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIDH_EXPECTED, did.didh);
  TEST_ASSERT_EQUAL_UINT8(cmd::DIDL_EXPECTED, did.didl);
  TEST_ASSERT_TRUE(did.reservedBitsClear);
  TEST_ASSERT_TRUE(did.matchesExpected);

  DeviceIdInfo badDidl;
  dev.decodeDeviceId(static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x1000U), badDidl);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIDH_EXPECTED, badDidl.didh);
  TEST_ASSERT_EQUAL_UINT8(1u, badDidl.didl);
  TEST_ASSERT_TRUE(badDidl.reservedBitsClear);
  TEST_ASSERT_FALSE(badDidl.matchesExpected);

  DeviceIdInfo badReserved;
  dev.decodeDeviceId(static_cast<uint16_t>(cmd::DIDH_EXPECTED | 0x4000U), badReserved);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIDH_EXPECTED, badReserved.didh);
  TEST_ASSERT_EQUAL_UINT8(cmd::DIDL_EXPECTED, badReserved.didl);
  TEST_ASSERT_FALSE(badReserved.reservedBitsClear);
  TEST_ASSERT_FALSE(badReserved.matchesExpected);

  ConfigurationInfo cfgInfo;
  TEST_ASSERT_TRUE(dev.readConfiguration(cfgInfo).ok());
  TEST_ASSERT_TRUE(cfgInfo.valid);
  TEST_ASSERT_TRUE(cfgInfo.quickWake);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::RANGE_3),
                          static_cast<uint8_t>(cfgInfo.range));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_25),
                          static_cast<uint8_t>(cfgInfo.conversionTime));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(FaultCount::FAULTS_4),
                          static_cast<uint8_t>(cfgInfo.faultCount));

  IntConfigurationInfo intInfo;
  TEST_ASSERT_TRUE(dev.readIntConfiguration(intInfo).ok());
  TEST_ASSERT_TRUE(intInfo.valid);
  TEST_ASSERT_TRUE(intInfo.fixedPatternValid);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(IntConfig::FIFO_FULL),
                          static_cast<uint8_t>(intInfo.intConfig));
  TEST_ASSERT_FALSE(intInfo.burstMode);
}

void test_read_register_block_and_sample_slot_helpers() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 1, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 1, 0x22222, 2, true);
  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 3, true);
  seedSample(bus, cmd::REG_FIFO2_MSB, 3, 0x44444, 4, true);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  uint8_t raw[16] = {};
  TEST_ASSERT_TRUE(dev.readRegisters(cmd::REG_RESULT, raw, sizeof(raw)).ok());
  TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(bus.registers[cmd::REG_RESULT] >> 8), raw[0]);
  TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(bus.registers[cmd::REG_FIFO2_LSB_CRC] & 0xFF), raw[15]);

  Sample slot;
  TEST_ASSERT_TRUE(dev.readSampleSlot(2, slot).ok());
  TEST_ASSERT_EQUAL_UINT32(0x33333u, slot.mantissa);
}

void test_picostar_rejects_impossible_int_hook_configuration() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.packageVariant = PackageVariant::PICOSTAR;
  cfg.intPin = 4;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;

  Status st = dev.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
}

void test_runtime_package_switch_rejects_picostar_with_int_hook() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.intPin = 4;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const Status st = dev.setPackageVariant(PackageVariant::PICOSTAR);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PackageVariant::SOT_5X3),
                          static_cast<uint8_t>(dev.getPackageVariant()));
}

void test_generic_raw_flags_access_synchronizes_readiness_without_dirtying_config() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  SettingsSnapshot snap;
  bus.registers[cmd::REG_FLAGS] = cmd::MASK_CONVERSION_READY_FLAG;
  uint16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readRegister16(cmd::REG_FLAGS, raw).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::MASK_CONVERSION_READY_FLAG, raw);
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.sampleAvailable);
  TEST_ASSERT_TRUE(snap.conversionReady);

  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_FLAGS, 0x0001).ok());
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.sampleAvailable);
  TEST_ASSERT_FALSE(snap.conversionReady);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());

  bus.registers[cmd::REG_FLAGS] = cmd::MASK_CONVERSION_READY_FLAG;
  uint8_t bytes[2] = {};
  TEST_ASSERT_TRUE(dev.readRegisters(cmd::REG_FLAGS, bytes, sizeof(bytes)).ok());
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.sampleAvailable);
  TEST_ASSERT_TRUE(snap.conversionReady);

  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_FLAGS, 0x0000).ok());
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.sampleAvailable);
  TEST_ASSERT_TRUE(snap.conversionReady);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_burst_enabled_single_sample_uses_one_coherent_result_transaction() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  seedSample(bus, cmd::REG_RESULT, 2, 0x34567, 3, true);
  const uint32_t readsBefore = bus.readCalls;

  Sample sample;
  Status st = dev.readLatestSample(sample);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x34567u, sample.mantissa);
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
}

void test_nonburst_register_block_uses_bounded_per_register_reads() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.burstMode = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.registers[cmd::REG_RESULT] = 0x1234;
  bus.registers[cmd::REG_RESULT_LSB_CRC] = 0x5678;
  bus.registers[cmd::REG_FIFO0_MSB] = 0x9ABC;
  uint8_t bytes[5] = {};
  const uint32_t readsBefore = bus.readCalls;

  Status st = dev.readRegisters(cmd::REG_RESULT, bytes, sizeof(bytes));

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 3U, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX8(0x12, bytes[0]);
  TEST_ASSERT_EQUAL_HEX8(0x34, bytes[1]);
  TEST_ASSERT_EQUAL_HEX8(0x56, bytes[2]);
  TEST_ASSERT_EQUAL_HEX8(0x78, bytes[3]);
  TEST_ASSERT_EQUAL_HEX8(0x9A, bytes[4]);
}

void test_register_block_rejects_size_t_span_overflow_before_transport() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  uint8_t byte = 0;
  const uint32_t readsBefore = bus.readCalls;
  const size_t wrappedSpanLength = static_cast<size_t>(UINT16_MAX) * 2U + 3U;
  Status st = dev.readRegisters(cmd::REG_RESULT, &byte, wrappedSpanLength);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
}

void test_fifo_shadow_slots_do_not_require_fresh_evidence() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  seedSample(bus, cmd::REG_FIFO1_MSB, 2, 0x33333, 3, true);
  bus.registers[cmd::REG_FLAGS] = cmd::MASK_FLAG_H;
  const uint32_t readsBefore = bus.readCalls;

  Sample slot;
  Status st = dev.readSampleSlot(2, slot);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x33333u, slot.mantissa);
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
  TEST_ASSERT_TRUE((bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_H) != 0U);
}

void test_int_hint_authorises_early_counter_probe_before_gate() {
  // INT may authorise an early counter probe. The counter must still change.
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.intPin = 4;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;
  cfg.intDirection = IntDirection::PIN_OUTPUT;
  cfg.intConfig = IntConfig::EVERY_CONVERSION;
  cfg.interruptPolarity = InterruptPolarity::ACTIVE_LOW;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  // Establish the counter baseline so the hint's left conjunct is satisfied.
  bus.gpioLevel = true;  // INT idle (active low)
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  Sample baseline;
  TEST_ASSERT_TRUE(dev.readSample(baseline).ok());
  TEST_ASSERT_TRUE(dev._lastFreshCounterValid);

  // Gate deliberately NOT elapsed. Asserted INT plus an advanced counter must
  // resolve readiness through the counter probe.
  seedSample(bus, cmd::REG_RESULT, 0, 0x2468A, 2, true);
  bus.gpioLevel = false;  // INT asserted
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT8(2U, sample.counter);

  // Same counter with INT still asserted: the hint alone must NOT publish it.
  bus.gpioLevel = false;
  Sample duplicate;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
      static_cast<uint8_t>(dev.readSample(duplicate).code));
}

void test_crc_invalid_duplicate_counter_is_not_vetoed() {
  // Latch readiness through readFlags() so a duplicate reaches the frame
  // check without first being rejected by the counter probe.
  for (uint8_t method = 0; method < 6U; ++method) {
    for (uint8_t verify = 0; verify < 2U; ++verify) {
      FakeBus bus;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      cfg.mode = Mode::CONTINUOUS;
      cfg.verifyCrc = verify != 0U;
      cfg.burstMode = method != 4U;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());

      seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
      bus.nowMs += dev.getConversionTimeMs();
      markConversionReady(bus);
      Sample sample;
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_TRUE(dev._lastFreshCounterValid);
      TEST_ASSERT_EQUAL_UINT8(1U, dev._lastFreshCounter);

      // FLAGS evidence reaches each decoded-frame veto without the upstream
      // counter probe rejecting this deliberately duplicated corrupt counter.
      markConversionReady(bus);
      Flags flags;
      TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
      TEST_ASSERT_TRUE(flags.conversionReady);
      seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, false);
      Status st;
      BurstFrame burst;
      if (method == 0U) {
        st = dev.readSample(sample);
      } else if (method == 1U) {
        st = dev.readSampleSlot(0U, sample);
      } else if (method == 2U || method == 4U) {
        st = dev.readBurst(burst);
      } else {
        TEST_ASSERT_TRUE((method == 5U ? dev.startReadBurst() : dev.startReadSample()).inProgress());
        st = dev.poll(bus.nowMs, 1U);
      }
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(verify != 0U ? Err::CRC_ERROR : Err::OK),
                              static_cast<uint8_t>(st.code));
      TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
      TEST_ASSERT_FALSE(sample.crcValid);
      TEST_ASSERT_EQUAL_UINT8(1U, dev._lastFreshCounter);
    }
  }
}

void test_int_fresh_evidence_does_not_clear_flags() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.intPin = 4;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;
  cfg.intDirection = IntDirection::PIN_OUTPUT;
  cfg.intConfig = IntConfig::EVERY_CONVERSION;
  cfg.interruptPolarity = InterruptPolarity::ACTIVE_LOW;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.gpioLevel = false;
  seedSample(bus, cmd::REG_RESULT, 0, 0x45678, 4, true);
  bus.registers[cmd::REG_FLAGS] =
      static_cast<uint16_t>(cmd::MASK_FLAG_H | cmd::MASK_FLAG_L);
  const uint32_t readsBefore = bus.readCalls;

  Sample sample;
  Status st = dev.readSample(sample);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_TRUE((bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_H) != 0U);
  TEST_ASSERT_TRUE((bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_L) != 0U);
}

void test_counter_fresh_evidence_does_not_clear_flags() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 4, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  Sample sample;
  Status st = dev.readSample(sample);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(4u, sample.counter);

  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 5, true);
  bus.nowMs += dev.getConversionTimeMs();
  bus.registers[cmd::REG_FLAGS] =
      static_cast<uint16_t>(cmd::MASK_FLAG_H | cmd::MASK_FLAG_L);

  st = dev.readSample(sample);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(5u, sample.counter);
  TEST_ASSERT_EQUAL_UINT32(0x23456u, sample.mantissa);
  TEST_ASSERT_TRUE((bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_H) != 0U);
  TEST_ASSERT_TRUE((bus.registers[cmd::REG_FLAGS] & cmd::MASK_FLAG_L) != 0U);
}

void test_try_read_helpers_report_not_ready_without_error() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  Sample sample;
  bool didRead = true;
  Status st = dev.tryReadSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(didRead);

  float lux = -1.0f;
  didRead = true;
  st = dev.tryReadLux(lux, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(didRead);
  TEST_ASSERT_FLOAT_WITHIN(0.0f, -1.0f, lux);

  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 5, true);
  bus.nowMs += 150;
  dev.tick(bus.nowMs);

  st = dev.tryReadSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT32(0x23456u, sample.mantissa);

  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 6, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  didRead = false;
  lux = 0.0f;
  st = dev.tryReadLux(lux, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_TRUE(lux > 0.0f);
}

void test_fresh_continuous_first_sample_is_fresh() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 1, 0x13579, 2, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample sample;
  bool didRead = false;
  Status st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(2u, sample.counter);
  TEST_ASSERT_EQUAL_UINT32(0x13579u, sample.mantissa);
}

void test_fresh_repeated_same_counter_is_not_fresh() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 1, 0x24680, 3, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample sample;
  bool didRead = false;
  Status st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);

  didRead = true;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(didRead);
}

static void seedUnconsumedReadyFlag(OPT4001::OPT4001& dev, FakeBus& bus) {
  bus.autoCompleteConversions = false;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.intDirection = IntDirection::PIN_INPUT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  for (uint8_t counter = 0; counter < 2; ++counter) {
    bus.nowMs += 100;
    seedSample(bus, cmd::REG_RESULT, 0, 320 + counter, counter);
    markConversionReady(bus);
    const uint32_t firstRead = bus.readCalls;
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(counter, sample.counter);
    TEST_ASSERT_EQUAL_UINT8(counter == 0 ? cmd::REG_FLAGS : cmd::REG_RESULT_LSB_CRC,
                            bus.readRegs[firstRead]);
  }
  TEST_ASSERT_EQUAL_HEX16(0x0004, bus.registers[cmd::REG_FLAGS]);
}

static void assertFrozenResultThenAdvance(OPT4001::OPT4001& dev, FakeBus& bus) {
  const bool hadSample = dev.hasSample();
  const uint32_t timestamp = dev.sampleTimestampMs();
  // Detect destructive FLAGS probes even when CONFIGURATION cleared ready.
  bus.registers[cmd::REG_FLAGS] |= cmd::MASK_FLAG_H;
  const uint16_t flagsBefore = bus.registers[cmd::REG_FLAGS];
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  bus.nowMs += 100;
  bool didRead = true;
  TEST_ASSERT_TRUE(dev.tryReadFreshSample(sample, didRead).ok());
  TEST_ASSERT_FALSE(didRead);
  TEST_ASSERT_EQUAL_HEX16(flagsBefore, bus.registers[cmd::REG_FLAGS]);
  Flags flags;
  TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
  TEST_ASSERT_TRUE(flags.highThreshold);
  TEST_ASSERT_EQUAL((flagsBefore & cmd::MASK_CONVERSION_READY_FLAG) != 0, flags.conversionReady);
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL(hadSample, dev.hasSample());
  TEST_ASSERT_EQUAL_UINT32(timestamp, dev.sampleTimestampMs());
  for (int i = 0; i < 2; ++i) {
    TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(1, sample.counter);
    TEST_ASSERT_EQUAL_UINT32(321, sample.mantissa);
  }
  // Simulate the next conversion (external trigger when in power-down).
  bus.nowMs += 100;
  seedSample(bus, cmd::REG_RESULT, 0, 322, 2);
  markConversionReady(bus);
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT8(2, sample.counter);
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.sampleTimestampMs());
  bus.nowMs += 100;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
}

static void checkSameDeviceReconfiguration(bool retainReady) {
  enum class Change { POWER_DOWN, SET_MODE, CONFIGURE, POLL_CONFIGURE, WRITE_CONFIG };
  for (Change change : {Change::POWER_DOWN, Change::SET_MODE, Change::CONFIGURE,
                        Change::POLL_CONFIGURE, Change::WRITE_CONFIG}) {
    FakeBus bus;
    bus.retainReadyOnConfig = retainReady;
    OPT4001::OPT4001 dev;
    seedUnconsumedReadyFlag(dev, bus);
    const uint32_t writes = bus.writeCalls;
    const uint32_t reads = bus.readCalls;
    const uint32_t successes = dev.totalSuccess();
    switch (change) {
      case Change::POWER_DOWN:
        TEST_ASSERT_TRUE(dev.powerDown().ok());
        TEST_ASSERT_EQUAL_UINT32(writes + 1, bus.writeCalls);
        TEST_ASSERT_EQUAL_UINT32(successes + 1, dev.totalSuccess());
        break;
      case Change::SET_MODE:
        TEST_ASSERT_TRUE(dev.setMode(Mode::POWER_DOWN).ok());
        break;
      case Change::CONFIGURE:
        TEST_ASSERT_TRUE(dev.configureMeasurement(Range::RANGE_2, ConversionTime::MS_100,
                                                  Mode::CONTINUOUS).ok());
        break;
      case Change::POLL_CONFIGURE:
        TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::RANGE_2, ConversionTime::MS_100,
                                                       Mode::POWER_DOWN, false).inProgress());
        for (int i = 1; i <= 4; ++i) {
          const Status st = dev.poll(bus.nowMs, 1);
          TEST_ASSERT_TRUE(i == 4 ? st.ok() : st.inProgress());
          TEST_ASSERT_EQUAL_UINT32(writes + i, bus.writeCalls);
        }
        break;
      case Change::WRITE_CONFIG:
        TEST_ASSERT_TRUE(dev.writeConfiguration(bus.registers[cmd::REG_CONFIGURATION] &
                                                ~cmd::MASK_MODE).ok());
        break;
    }
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    TEST_ASSERT_EQUAL_HEX16(retainReady ? 0x0004 : 0, bus.registers[cmd::REG_FLAGS]);
    TEST_ASSERT_EQUAL(change == Change::WRITE_CONFIG, dev.hasSample());
    if (change != Change::CONFIGURE) {
      TEST_ASSERT_TRUE(dev.getMode() == Mode::POWER_DOWN);
      TEST_ASSERT_TRUE(dev.startReadSample().is(Err::MEASUREMENT_NOT_READY));
    }
    assertFrozenResultThenAdvance(dev, bus);
  }
}

void test_reconfigure_when_ready_clears() {
  checkSameDeviceReconfiguration(false);
}

void test_reconfigure_when_ready_survives() {
  checkSameDeviceReconfiguration(true);
}

void test_one_shot_ownership_survives_stale_flags_after_power_down() {
  for (bool retainReady : {false, true}) {
    FakeBus bus;
    bus.retainReadyOnConfig = retainReady;
    OPT4001::OPT4001 dev;
    seedUnconsumedReadyFlag(dev, bus);
    TEST_ASSERT_TRUE(dev.powerDown().ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    const uint32_t writes = bus.writeCalls;

    Flags flags;
    TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
    TEST_ASSERT_EQUAL(retainReady, flags.conversionReady);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_FALSE(dev.hasSample());
    TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
    TEST_ASSERT_TRUE(dev.readFreshBlocking(sample, 0).is(Err::TIMEOUT));
    TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);

    TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
    const uint32_t reads = bus.readCalls;
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
    seedSample(bus, cmd::REG_RESULT, 0, 322, 2);
    markConversionReady(bus);
    forceHardwareMode(bus, Mode::POWER_DOWN);
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).ok());
    TEST_ASSERT_EQUAL_UINT32(reads + 2, bus.readCalls);
    TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(2, sample.counter);
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  }
}

void test_tick_expires_one_shot_with_unread_retained_flag() {
  FakeBus bus;
  bus.retainReadyOnConfig = true;
  OPT4001::OPT4001 dev;
  seedUnconsumedReadyFlag(dev, bus);
  TEST_ASSERT_TRUE(dev.powerDown().ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  uint16_t flags = 0;
  TEST_ASSERT_TRUE(dev.readFlagsRaw(flags).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::MASK_CONVERSION_READY_FLAG, flags);

  const uint32_t reads = bus.readCalls;
  bus.nowMs += dev._readTimeoutMs() - 1;
  dev.tick(bus.nowMs);
  TEST_ASSERT_TRUE(dev._conversionStarted);
  ++bus.nowMs;
  dev.tick(bus.nowMs);
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_TRUE(dev._pendingMode == Mode::POWER_DOWN);
  TEST_ASSERT_FALSE(dev._conversionReady);
  TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
  TEST_ASSERT_FALSE(dev.hasSample());
}

// Counter 6 was seen but never read. The shot behind it ends without a result.
void test_expired_shot_is_reported_before_an_unread_result() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  Sample sample;
  for (uint8_t counter : {5, 6}) {
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    bus.nowMs += 101;
    seedSample(bus, 0, 0, 0x12345, counter);
    bus.registers[0x0A] &= 0xFFCF;
    if (counter == 5) TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  }
  TEST_ASSERT_TRUE(dev.conversionReady());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 1404;  // 4 * 101 ms + 1000 ms
  dev.tick(0);
  bus.nowMs += 6;
  sample.resultReg = 0xCAFE;
  const uint32_t reads = bus.readCalls;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
  TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());  // The end is reported once.
  TEST_ASSERT_EQUAL_UINT8(6, sample.counter);
}

// SBOS993A 8.4.1: a trigger during a measurement is ignored.
void test_start_after_an_expired_shot_stops_it_first() {
  enum { START, TICK, READ, JOB, WAYS };
  for (uint32_t wait : {1404U, 2160000000U}) {  // The limit, 25 days.
    for (int way = START; way < WAYS; ++way) {
      for (bool typed : {false, true}) {
        FakeBus bus;
        bus.autoCompleteConversions = false;
        bus.ignoreOverlappingTrigger = true;
        OPT4001::OPT4001 dev;
        TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
        TEST_ASSERT_TRUE(dev.startConversion().inProgress());
        Sample sample;
        if (way == JOB) {
          TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
          TEST_ASSERT_TRUE(dev.poll(0).inProgress());
        }
        bus.nowMs += wait;
        if (way == TICK) dev.tick(0);
        if (way == READ) TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
        if (way == JOB) TEST_ASSERT_TRUE(dev.poll(0).is(Err::TIMEOUT));

        const auto start = [&] {
          return typed ? dev.writeConfiguration(0x3218) : dev.startConversion(Mode::ONE_SHOT_FORCED_AUTO);
        };
        const uint32_t writes = bus.writeCalls;
        bus.failWriteCall = writes + 1;
        assertStatusSame(bus.indexedWriteError, start());
        TEST_ASSERT_EQUAL_HEX16(0x3228, bus.registers[0x0A]);
        // No trigger while the sensor shows a running shot.
        bus.ignoreStop = true;
        TEST_ASSERT_TRUE(start().is(Err::BUSY));
        TEST_ASSERT_TRUE(start().is(Err::BUSY));
        TEST_ASSERT_EQUAL_UINT32(writes + 2, bus.writeCalls);
        TEST_ASSERT_EQUAL_HEX16(0x3228, bus.registers[0x0A]);
        bus.ignoreStop = false;
        bus.nowMs += wait;
        TEST_ASSERT_TRUE(start().inProgress());
        TEST_ASSERT_EQUAL_HEX16(0x3218, bus.registers[0x0A]);  // It was not ignored.
        TEST_ASSERT_EQUAL_UINT32(writes + 4, bus.writeCalls);
        TEST_ASSERT_TRUE(start().is(Err::BUSY));
        TEST_ASSERT_EQUAL_UINT32(writes + 4, bus.writeCalls);

        // A shot that ended needs no stop.
        bus.registers[0x0A] &= 0xFFCF;
        bus.nowMs += 101;
        seedSample(bus, 0, 0, 0x12345, 1);
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        TEST_ASSERT_TRUE(start().inProgress());
        TEST_ASSERT_EQUAL_UINT32(writes + 5, bus.writeCalls);

        // Nor does one that a setting has stopped.
        bus.nowMs += wait;
        TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
        TEST_ASSERT_TRUE(dev.powerDown().ok());
        TEST_ASSERT_TRUE(start().inProgress());
        TEST_ASSERT_EQUAL_UINT32(writes + 7, bus.writeCalls);
      }
    }
  }
}

void test_raw_trigger_is_a_running_shot() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  bus.ignoreOverlappingTrigger = true;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.writeRegister16(0x0A, 0x3228).ok());
  const uint32_t writes = bus.writeCalls;
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.writeConfiguration(0x3218).is(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
  bus.nowMs += 101;
  seedSample(bus, 0, 0, 0x12345, 1);
  bus.registers[0x0A] &= 0xFFCF;
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
}

void test_failed_recovery_preserves_trusted_counter() {
  for (uint32_t write = 1; write <= 4; ++write) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    seedUnconsumedReadyFlag(dev, bus);
    const uint32_t writes = bus.writeCalls;
    const uint32_t reads = bus.readCalls;
    const uint32_t timestamp = dev.sampleTimestampMs();
    bus.failWriteCall = writes + write;
    assertStatusSame(bus.indexedWriteError, dev.recover());
    TEST_ASSERT_TRUE(dev.isInitialized() && dev.state() == DriverState::DEGRADED);
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT8(cmd::REG_DEVICE_ID, bus.readRegs[reads]);
    TEST_ASSERT_EQUAL_UINT32(writes + write, bus.writeCalls);
    if (write == 1) {
      TEST_ASSERT_EQUAL_UINT8(cmd::REG_THRESHOLD_L, bus.writeFirstBytes[writes]);
    }
    assertHardwareConfigDirty(dev, write > 1);
    TEST_ASSERT_EQUAL(write != 3, dev._hwBurstEnabled);
    TEST_ASSERT_EQUAL_HEX16(0x0004, bus.registers[cmd::REG_FLAGS]);
    TEST_ASSERT_TRUE(dev.hasSample());
    TEST_ASSERT_EQUAL_UINT32(timestamp, dev.sampleTimestampMs());
    assertFrozenResultThenAdvance(dev, bus);
  }
}

void test_identity_and_power_down_failures_preserve_freshness() {
  for (Err error : {Err::I2C_ERROR, Err::DEVICE_ID_MISMATCH, Err::I2C_TIMEOUT}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    seedUnconsumedReadyFlag(dev, bus);
    if (error == Err::I2C_TIMEOUT) {
      bus.writeStatus = Status::Error(error, "power-down failed");
      TEST_ASSERT_TRUE(dev.powerDown().is(error));
    } else {
      if (error == Err::I2C_ERROR) {
        bus.readStatus = Status::Error(error, "identity failed");
      } else {
        bus.registers[cmd::REG_DEVICE_ID] = 0;
      }
      TEST_ASSERT_TRUE(dev.recover().is(error));
      bus.readStatus = Status::Ok();
    }
    TEST_ASSERT_TRUE(dev.getMode() == Mode::CONTINUOUS);
    TEST_ASSERT_TRUE(dev.hasSample());
    assertFrozenResultThenAdvance(dev, bus);
  }
}

void test_reset_recovery_and_new_binding_accept_same_first_counter() {
  enum class Boundary { RESET, POLL_RESET, EXTERNAL_RESET, BIND };
  for (Boundary boundary : {Boundary::RESET, Boundary::POLL_RESET,
                            Boundary::EXTERNAL_RESET, Boundary::BIND}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    seedUnconsumedReadyFlag(dev, bus);
    switch (boundary) {
      case Boundary::RESET:
        TEST_ASSERT_TRUE(dev.resetAndReapply().ok());
        break;
      case Boundary::POLL_RESET:
        TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
        TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 5).ok());
        break;
      case Boundary::EXTERNAL_RESET:
        bus.resetToDefaults();
        TEST_ASSERT_TRUE(dev.recover().ok());
        break;
      case Boundary::BIND:
        TEST_ASSERT_TRUE(dev.bind(dev.getConfig()).ok());
        TEST_ASSERT_TRUE(dev.startAttach().inProgress());
        TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 5).ok());
        break;
    }
    TEST_ASSERT_FALSE(dev.hasSample());
    bus.autoCompleteConversions = false;
    bus.nowMs += 100;
    seedSample(bus, cmd::REG_RESULT, 0, 999, 1);
    markConversionReady(bus);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(1, sample.counter);
    TEST_ASSERT_EQUAL_UINT32(999, sample.mantissa);
  }
}

void test_fresh_counter_wrap_15_to_0_is_fresh() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 15, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample sample;
  bool didRead = false;
  Status st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(15u, sample.counter);

  seedSample(bus, cmd::REG_RESULT, 0, 0x22222, 0, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  didRead = false;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(0u, sample.counter);
  TEST_ASSERT_EQUAL_UINT32(0x22222u, sample.mantissa);
}

void test_fresh_same_lux_changed_counter_is_fresh() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 2, 0x12345, 4, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample first;
  bool didRead = false;
  Status st = dev.tryReadFreshSample(first, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);

  seedSample(bus, cmd::REG_RESULT, 2, 0x12345, 5, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample second;
  didRead = false;
  st = dev.tryReadFreshSample(second, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(5u, second.counter);
  TEST_ASSERT_EQUAL_UINT32(first.adcCodes, second.adcCodes);
}

void test_fresh_one_shot_elapsed_without_flag_is_not_ready() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.conversionTime = ConversionTime::US_600;
  cfg.quickWake = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x34567, 6, true);
  Status st = dev.startConversion(Mode::ONE_SHOT);
  TEST_ASSERT_TRUE(st.inProgress());

  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  bus.registers[cmd::REG_FLAGS] =
      static_cast<uint16_t>(bus.registers[cmd::REG_FLAGS] &
                            static_cast<uint16_t>(~cmd::MASK_CONVERSION_READY_FLAG));

  Sample sample;
  bool didRead = true;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(didRead);
  // Elapsed time alone is insufficient. Mode clearing is proof even without FLAGS.
  forceHardwareMode(bus, Mode::POWER_DOWN);
  ++bus.nowMs;
  TEST_ASSERT_TRUE(dev.tryReadFreshSample(sample, didRead).ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(6, sample.counter);
}

void test_fresh_one_shot_flag_set_returns_sample() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.conversionTime = ConversionTime::US_600;
  cfg.quickWake = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x45678, 7, true);
  Status st = dev.startConversion(Mode::ONE_SHOT);
  TEST_ASSERT_TRUE(st.inProgress());

  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  forceHardwareMode(bus, Mode::POWER_DOWN);
  markConversionReady(bus);

  Sample sample;
  bool didRead = false;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(7u, sample.counter);
  TEST_ASSERT_EQUAL_UINT32(0x45678u, sample.mantissa);
}

void test_fresh_forced_auto_range_is_not_read_early() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.conversionTime = ConversionTime::US_600;
  cfg.quickWake = true;
  cfg.cooperativeYield = fakeAdvancingYield;
  cfg.timeUser = &bus;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t nominalBudgetMs = dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  const uint32_t forcedAutoBudgetMs = dev.getOneShotBudgetMs(Mode::ONE_SHOT_FORCED_AUTO);
  TEST_ASSERT_TRUE(forcedAutoBudgetMs > nominalBudgetMs);

  seedSample(bus, cmd::REG_RESULT, 0, 0x56789, 8, true);

  Sample sample;
  Status st = dev.readFreshBlocking(sample, Mode::ONE_SHOT_FORCED_AUTO, nominalBudgetMs);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
}

void test_fresh_read_advances_readiness() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 1, 0x6789A, 9, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample sample;
  bool didRead = false;
  Status st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);

  didRead = true;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(didRead);
}

void test_fresh_one_shot_to_continuous_clears_stale_readiness() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.conversionTime = ConversionTime::US_600;
  cfg.quickWake = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x789AB, 10, true);
  Status st = dev.startConversion(Mode::ONE_SHOT);
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  forceHardwareMode(bus, Mode::POWER_DOWN);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Flags flags;
  TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
  TEST_ASSERT_TRUE(flags.conversionReady);

  TEST_ASSERT_TRUE(dev.setMode(Mode::CONTINUOUS).ok());

  Sample sample;
  bool didRead = true;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(didRead);

  seedSample(bus, cmd::REG_RESULT, 0, 0x789AC, 11, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  didRead = false;
  st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_EQUAL_UINT8(11u, sample.counter);
}

void test_fresh_blocking_requires_now_ms() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t writesBefore = bus.writeCalls;
  Sample sample;
  Status st = dev.readFreshBlocking(sample, Mode::ONE_SHOT, 5);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_fresh_crc_error_on_fresh_sample() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 12, false);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);

  Sample sample;
  bool didRead = false;
  Status st = dev.tryReadFreshSample(sample, didRead);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(didRead);
  TEST_ASSERT_FALSE(sample.crcValid);
  TEST_ASSERT_EQUAL_UINT8(12u, sample.counter);
}

void test_try_read_propagates_readiness_i2c_error() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.startConversion();
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced readiness timeout", -31);

  Sample sample;
  bool didRead = true;
  st = dev.tryReadSample(sample, didRead);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(didRead);
}

void test_read_blocking_propagates_readiness_i2c_error() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.conversionTime = ConversionTime::US_600;
  cfg.quickWake = true;
  cfg.cooperativeYield = fakeAdvancingYield;
  cfg.timeUser = &bus;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced readiness timeout", -32);

  Sample sample;
  Status st = dev.readBlocking(sample, Mode::ONE_SHOT, 50);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
}

// OFFLINE is a label: each call still reaches the bus, one good transfer ends it.
void test_offline_refuses_no_call() {
  for (int call = 0; call < 14; ++call) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.offlineThreshold = 5;
    cfg.mode = call < 7 ? Mode::CONTINUOUS : Mode::POWER_DOWN;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.nowMs += 100;

    bus.readStatus = bus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "no answer", -33);
    uint16_t word = 0;
    for (int failures = 1; failures <= 5; ++failures) {
      TEST_ASSERT_TRUE(dev.readDeviceId(word).is(Err::I2C_TIMEOUT));
      TEST_ASSERT_EQUAL_UINT8(failures, dev.consecutiveFailures());
      TEST_ASSERT_TRUE(dev.state() == (failures < 5 ? DriverState::DEGRADED : DriverState::OFFLINE));
    }
    const uint32_t transfers = bus.readCalls + bus.writeCalls;
    Sample sample;
    BurstFrame frame;
    Flags flags;
    Threshold low, high;
    Status st;
    if (call == 0) st = dev.readSample(sample);
    if (call == 1) st = dev.readBurst(frame);
    if (call == 2) st = dev.readLatestSample(sample);
    if (call == 3) st = dev.readFreshBlocking(sample, 10);
    if (call == 4) { dev.tick(bus.nowMs); st = dev.lastError(); }
    if (call == 5) { TEST_ASSERT_TRUE(dev.startReadSample().inProgress()); st = dev.poll(bus.nowMs); }
    if (call == 6) st = dev.readFlags(flags);
    if (call == 7) st = dev.startConversion();
    if (call == 8) st = dev.setRange(Range::RANGE_1);
    if (call == 9) {
      TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::AUTO, ConversionTime::MS_1,
                                                     Mode::CONTINUOUS).inProgress());
      st = dev.poll(bus.nowMs);
    }
    if (call == 10) st = dev.getThresholds(low, high);
    if (call == 11) st = dev.readRegister16(cmd::REG_CONFIGURATION, word);
    if (call == 12) st = dev.writeRegister16(cmd::REG_THRESHOLD_L, 0);
    if (call == 13) { dev.end(); st = bus.writeStatus; }
    TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
    TEST_ASSERT_EQUAL_UINT32(transfers + 1, bus.readCalls + bus.writeCalls);
    if (call == 13) continue;

    TEST_ASSERT_TRUE(dev.state() == DriverState::OFFLINE);
    bus.readStatus = bus.writeStatus = Status::Ok();
    TEST_ASSERT_TRUE(dev.readDeviceId(word).ok());
    TEST_ASSERT_TRUE(dev.state() == DriverState::READY);
    TEST_ASSERT_EQUAL_UINT8(0, dev.consecutiveFailures());
  }
}

void test_failed_recover_counts_like_every_other_call() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 3;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "no answer", -34);
  uint16_t id = 0;
  for (int i = 0; i < 2; ++i) {
    TEST_ASSERT_TRUE(dev.readDeviceId(id).is(Err::I2C_TIMEOUT));
  }
  TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_TIMEOUT));
  TEST_ASSERT_TRUE(dev.state() == DriverState::OFFLINE);

  // The identity read succeeds and ends the series, then the first write fails.
  bus.readStatus = Status::Ok();
  bus.failWriteCall = bus.writeCalls + 1U;
  TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(dev.state() == DriverState::DEGRADED);
  TEST_ASSERT_EQUAL_UINT8(1, dev.consecutiveFailures());
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.state() == DriverState::READY);
}

void test_apply_config_fail_positions_track_partial_hardware_dirty() {
  // Even the first generic I2C error cannot establish non-delivery.
  for (uint8_t write = 1; write <= 4; ++write) {
    assertApplyConfigFailureDirtyState(write);
  }
}

void test_threshold_timeout_after_low_store_preserves_desired_settings() {
  enum class Setter { RAW, INTERRUPT, LUX, INTERRUPT_LUX, RESTORE };
  for (Setter setter : {Setter::RAW, Setter::INTERRUPT, Setter::LUX,
                        Setter::INTERRUPT_LUX, Setter::RESTORE}) {
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.intConfig = IntConfig::EVERY_CONVERSION;
    cfg.lowThreshold.result = setter == Setter::RESTORE ? 1 : 0;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    const uint32_t writes = bus.writeCalls;
    const uint32_t reads = bus.readCalls;
    bus.timeoutAfterLowStore = true;
    Status st;
    uint16_t stored = 1;
    switch (setter) {
      case Setter::RAW: st = dev.setThresholds({0, 1}, {0, 2}); break;
      case Setter::INTERRUPT: st = dev.enableThresholdInterrupt({0, 1}, {0, 2}); break;
      case Setter::LUX: st = dev.setThresholdsLux(1, 2); stored = 9; break;
      case Setter::INTERRUPT_LUX: st = dev.enableThresholdInterruptLux(1, 2); stored = 9; break;
      case Setter::RESTORE: st = dev.restoreDefaultThresholds(); stored = 0; break;
    }
    assertStatusSame(Status::Error(Err::I2C_TIMEOUT, "timeout after low store", -23), st);
    TEST_ASSERT_EQUAL_UINT32(writes + 1, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT16(stored, bus.registers[cmd::REG_THRESHOLD_L]);
    TEST_ASSERT_EQUAL_UINT16(cmd::THRESHOLD_H_RESET, bus.registers[cmd::REG_THRESHOLD_H]);
    TEST_ASSERT_EQUAL_UINT16(cfg.lowThreshold.result, packThresholdForTest(dev.getConfig().lowThreshold));
    TEST_ASSERT_EQUAL_UINT16(cmd::THRESHOLD_H_RESET, packThresholdForTest(dev.getConfig().highThreshold));
    TEST_ASSERT_TRUE(dev.getConfig().intConfig == cfg.intConfig);
    TEST_ASSERT_TRUE(dev.getConfig().intDirection == cfg.intDirection);
    TEST_ASSERT_EQUAL_UINT32(1, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT32(0, dev.totalSuccess());
    assertHardwareConfigDirty(dev, true);
    assertHardwareConfigDirtyError(dev, st);
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    Flags flags;
    TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
    bus.failWriteCall = bus.writeCalls + 2;
    TEST_ASSERT_TRUE(dev.setThresholds({0, 5}, {0, 6}).is(Err::I2C_ERROR));
    assertHardwareConfigDirtyError(dev, st);
    TEST_ASSERT_TRUE(dev.recover().ok());
    TEST_ASSERT_EQUAL_UINT16(cfg.lowThreshold.result, bus.registers[cmd::REG_THRESHOLD_L]);
    assertHardwareConfigDirty(dev, false);
    assertHardwareConfigDirtyError(dev, Status::Ok());
  }
}

void test_threshold_delivery_uncertainty_and_first_cause() {
  for (Err error : {Err::I2C_NACK_ADDR, Err::INVALID_CONFIG, Err::INVALID_PARAM,
                    Err::BUSY, Err::OFFLINE,
                    Err::I2C_ERROR, Err::I2C_BUS, Err::I2C_NACK_DATA, Err::I2C_TIMEOUT}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    const Config cfg = makeConfig(bus);
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.writeStatus = Status::Error(error, "adapter failure", 81);
    const Status st = dev.setThresholds({0, 1}, {0, 2});
    assertStatusSame(bus.writeStatus, st);
    const bool refused = error == Err::INVALID_PARAM || error == Err::INVALID_CONFIG ||
                         error == Err::BUSY || error == Err::OFFLINE;
    const bool uncertain = !refused && error != Err::I2C_NACK_ADDR;
    TEST_ASSERT_EQUAL_UINT32(refused ? 0 : 1, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT32(0, dev.totalSuccess());
    assertHardwareConfigDirty(dev, uncertain);
    const uint32_t calls = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    TEST_ASSERT_EQUAL_UINT32(calls, bus.readCalls + bus.writeCalls);
    assertHardwareConfigDirty(dev, uncertain);
    assertHardwareConfigDirtyError(dev, uncertain ? st : Status::Ok());
    dev.unbind();
    assertHardwareConfigDirty(dev, false);
  }
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  bus.indexedWriteError = Status::Error(Err::I2C_NACK_ADDR, "address NACK", 2);
  bus.failWriteCall = bus.writeCalls + 1;
  TEST_ASSERT_TRUE(dev.enableThresholdInterrupt({0, 1}, {0, 2}).is(Err::I2C_NACK_ADDR));
  assertHardwareConfigDirty(dev, false);
  bus.failWriteCall = bus.writeCalls + 1;
  assertStatusSame(bus.indexedWriteError, dev.writeRegister16(cmd::REG_THRESHOLD_L, 1));
  assertHardwareConfigDirty(dev, false);
  bus.failWriteCall = bus.writeCalls + 2;
  TEST_ASSERT_TRUE(dev.setThresholds({0, 1}, {0, 2}).is(Err::I2C_NACK_ADDR));
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, bus.indexedWriteError);
  TEST_ASSERT_EQUAL_UINT32(3, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(1, dev.totalSuccess());
}

void test_threshold_replay_and_refusals_do_not_create_dirty_state() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 4;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.timeoutAfterLowStore = true;
  TEST_ASSERT_TRUE(dev.setRange(Range::RANGE_1).is(Err::I2C_TIMEOUT));
  assertHardwareConfigDirty(dev, false);
  TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::RANGE_1, ConversionTime::MS_50,
                                                 Mode::CONTINUOUS, false).inProgress());
  TEST_ASSERT_TRUE(dev.setThresholds({0, 1}, {0, 2}).is(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT32(1, dev.totalFailures());
  bus.timeoutAfterLowStore = true;
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1).is(Err::I2C_TIMEOUT));
  assertHardwareConfigDirty(dev, false);
  bus.writeStatus = Status::Error(Err::I2C_ERROR, "replay");
  TEST_ASSERT_TRUE(dev.setThresholds({0, 0}, {0, 2}).is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(dev.enableThresholdInterrupt({0, 0}, {0, 2}).is(Err::I2C_ERROR));
  bus.writeStatus = Status::Error(Err::OFFLINE, "adapter refused");
  TEST_ASSERT_TRUE(dev.enableThresholdInterrupt({0, 1}, {0, 2}).is(Err::OFFLINE));
  TEST_ASSERT_TRUE(dev.setThresholds({0, 1}, {0, 2}).is(Err::OFFLINE));
  const uint32_t writes = bus.writeCalls;
  TEST_ASSERT_TRUE(dev.setThresholds({0, 0x1000}, {0, 2}).is(Err::INVALID_PARAM));
  TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(4, dev.totalFailures());
  assertHardwareConfigDirty(dev, false);
}

void test_threshold_high_failure_marks_dirty_and_preserves_status() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  assertHardwareConfigDirty(dev, false);

  const Threshold low{0, 0x0010};
  const Threshold high{0, 0x0020};
  Status st = makeThresholdPairDirty(dev, bus, low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-22, st.detail);
  TEST_ASSERT_EQUAL_UINT16(packThresholdForTest(low), bus.registers[cmd::REG_THRESHOLD_L]);
  TEST_ASSERT_EQUAL_UINT16(cmd::THRESHOLD_H_RESET, bus.registers[cmd::REG_THRESHOLD_H]);
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, st);
}

void test_dirty_state_survives_unrelated_read_and_preserves_error() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Threshold low{0, 0x0030};
  const Threshold high{0, 0x0040};
  Status dirtySt = makeThresholdPairDirty(dev, bus, low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(dirtySt.code));
  assertHardwareConfigDirty(dev, true);

  uint16_t deviceId = 0;
  TEST_ASSERT_TRUE(dev.readDeviceId(deviceId).ok());
  TEST_ASSERT_EQUAL_UINT16(cmd::DEVICE_ID_RESET, deviceId);
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, dirtySt);
}

void test_successful_recover_clears_hardware_config_dirty_state() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Threshold low{0, 0x0050};
  const Threshold high{0, 0x0060};
  Status dirtySt = makeThresholdPairDirty(dev, bus, low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(dirtySt.code));
  assertHardwareConfigDirty(dev, true);

  Status st = dev.recover();
  TEST_ASSERT_TRUE(st.ok());
  assertHardwareConfigDirty(dev, false);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());
}

void test_failed_recover_leaves_hardware_config_dirty_state_set() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Threshold low{0, 0x0070};
  const Threshold high{0, 0x0080};
  Status dirtySt = makeThresholdPairDirty(dev, bus, low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(dirtySt.code));
  assertHardwareConfigDirty(dev, true);

  bus.failWriteCall = bus.writeCalls + 2U;
  Status st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-22, st.detail);
  assertHardwareConfigDirty(dev, true);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
}

void test_reset_and_reapply_failure_after_reset_marks_dirty() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  assertHardwareConfigDirty(dev, false);

  bus.failWriteCall = bus.writeCalls + 2U;
  Status st = dev.resetAndReapply();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, st);
}

void test_successful_reset_and_reapply_clears_hardware_config_dirty_state() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Threshold low{0, 0x0090};
  const Threshold high{0, 0x00A0};
  Status dirtySt = makeThresholdPairDirty(dev, bus, low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(dirtySt.code));
  assertHardwareConfigDirty(dev, true);

  Status st = dev.resetAndReapply();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isInitialized());
  assertHardwareConfigDirty(dev, false);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());
}

void test_scale_and_counter_helpers() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_FLOAT_WITHIN(0.01f, 459.0f, dev.getRangeFullScaleLux(Range::RANGE_0));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 117441.0f, dev.getCurrentFullScaleLux());
  TEST_ASSERT_EQUAL_UINT8(20u, dev.getEffectiveBits(ConversionTime::MS_800));
  TEST_ASSERT_EQUAL_UINT8(17u, dev.getEffectiveBits());
  TEST_ASSERT_TRUE(dev.getCurrentResolutionLux() > 0.0f);
  TEST_ASSERT_EQUAL_UINT8(2u, dev.sampleCounterDelta(15, 1));
  TEST_ASSERT_TRUE(std::isnan(
      dev.getRangeFullScaleLux(static_cast<Range>(9))));
  TEST_ASSERT_TRUE(std::isnan(
      dev.getRangeResolutionLux(static_cast<Range>(9), ConversionTime::MS_100)));
  TEST_ASSERT_TRUE(std::isnan(
      dev.getRangeResolutionLux(Range::RANGE_0,
                                static_cast<ConversionTime>(12))));
  Sample sample{};
  sample.exponent = 3U;
  TEST_ASSERT_TRUE(dev.getSampleFullScaleLux(sample) > 0.0f);
  TEST_ASSERT_TRUE(dev.getSampleResolutionLux(sample) > 0.0f);
  sample.exponent = 9U;
  TEST_ASSERT_TRUE(std::isnan(dev.getSampleFullScaleLux(sample)));
  TEST_ASSERT_TRUE(std::isnan(dev.getSampleResolutionLux(sample)));
  TEST_ASSERT_EQUAL_UINT32(0U, dev.getOneShotBudgetUs(Mode::POWER_DOWN));
  TEST_ASSERT_EQUAL_UINT32(0U, dev.getOneShotBudgetUs(Mode::CONTINUOUS));
  TEST_ASSERT_EQUAL_UINT32(0U, dev.getOneShotBudgetMs(static_cast<Mode>(0xFF)));

  TEST_ASSERT_TRUE(dev.setPackageVariant(PackageVariant::PICOSTAR).ok());
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 328.0f, dev.getRangeFullScaleLux(Range::RANGE_0));
}

void test_all_conversion_time_vectors_and_invalid_values() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const ConversionTime times[] = {
    ConversionTime::US_600,
    ConversionTime::MS_1,
    ConversionTime::MS_1_8,
    ConversionTime::MS_3_4,
    ConversionTime::MS_6_5,
    ConversionTime::MS_12_7,
    ConversionTime::MS_25,
    ConversionTime::MS_50,
    ConversionTime::MS_100,
    ConversionTime::MS_200,
    ConversionTime::MS_400,
    ConversionTime::MS_800,
  };
  const uint32_t expectedUs[] = {
    600U, 1000U, 1800U, 3400U, 6500U, 12700U,
    25000U, 50000U, 100000U, 200000U, 400000U, 800000U,
  };
  const uint32_t expectedMs[] = {
    1U, 1U, 2U, 4U, 7U, 13U, 25U, 50U, 100U, 200U, 400U, 800U,
  };
  const uint8_t expectedBits[] = {
    9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U, 17U, 18U, 19U, 20U,
  };

  for (size_t i = 0; i < 12; ++i) {
    TEST_ASSERT_TRUE(dev.setConversionTime(times[i]).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(times[i]),
                            static_cast<uint8_t>(dev.getConversionTime()));
    TEST_ASSERT_EQUAL_UINT32(expectedUs[i], dev.getConversionTimeUs());
    TEST_ASSERT_EQUAL_UINT32(expectedMs[i], dev.getConversionTimeMs());
    TEST_ASSERT_EQUAL_UINT8(expectedBits[i], dev.getEffectiveBits());
    TEST_ASSERT_EQUAL_UINT8(expectedBits[i], dev.getEffectiveBits(times[i]));
  }

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_800),
                          static_cast<uint8_t>(dev.getConversionTime()));
  Status st = dev.setConversionTime(static_cast<ConversionTime>(12));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setConversionTime(static_cast<ConversionTime>(255));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_800),
                          static_cast<uint8_t>(dev.getConversionTime()));
}

void test_range_vectors_and_invalid_values() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Range validRanges[] = {
    Range::RANGE_0,
    Range::RANGE_1,
    Range::RANGE_2,
    Range::RANGE_3,
    Range::RANGE_4,
    Range::RANGE_5,
    Range::RANGE_6,
    Range::RANGE_7,
    Range::RANGE_8,
    Range::AUTO,
  };

  for (Range range : validRanges) {
    TEST_ASSERT_TRUE(dev.setRange(range).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(range), static_cast<uint8_t>(dev.getRange()));
    TEST_ASSERT_TRUE(dev.getCurrentFullScaleLux() > 0.0f);
    TEST_ASSERT_TRUE(dev.getCurrentResolutionLux() > 0.0f);
  }

  const uint8_t invalidRanges[] = {9U, 10U, 11U, 13U, 255U};
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO), static_cast<uint8_t>(dev.getRange()));
  for (uint8_t value : invalidRanges) {
    Status st = dev.setRange(static_cast<Range>(value));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO), static_cast<uint8_t>(dev.getRange()));
  }

  Status st = dev.configureMeasurement(static_cast<Range>(9),
                                       ConversionTime::MS_100,
                                       Mode::CONTINUOUS);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.configureMeasurement(Range::RANGE_2,
                                static_cast<ConversionTime>(12),
                                Mode::CONTINUOUS);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO), static_cast<uint8_t>(dev.getRange()));
}

void test_configuration_and_interrupt_convenience_helpers() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.configureMeasurement(Range::RANGE_2,
                                       ConversionTime::MS_25,
                                       Mode::CONTINUOUS,
                                       true);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.getQuickWake());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::RANGE_2),
                          static_cast<uint8_t>(dev.getRange()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_25),
                          static_cast<uint8_t>(dev.getConversionTime()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(dev.getMode()));

  uint16_t cfgReg = 0;
  TEST_ASSERT_TRUE(dev.readConfiguration(cfgReg).ok());
  TEST_ASSERT_NOT_EQUAL(0u, cfgReg & cmd::MASK_QWAKE);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Range::RANGE_2),
                           static_cast<uint16_t>((cfgReg & cmd::MASK_RANGE) >> cmd::BIT_RANGE));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(ConversionTime::MS_25),
                           static_cast<uint16_t>((cfgReg & cmd::MASK_CONVERSION_TIME) >>
                                                 cmd::BIT_CONVERSION_TIME));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Mode::CONTINUOUS),
                           static_cast<uint16_t>((cfgReg & cmd::MASK_MODE) >> cmd::BIT_MODE));

  TEST_ASSERT_TRUE(dev.enableConversionReadyInterrupt().ok());
  uint16_t intCfgReg = 0;
  TEST_ASSERT_TRUE(dev.readIntConfiguration(intCfgReg).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(IntDirection::PIN_OUTPUT),
                           static_cast<uint16_t>((intCfgReg & cmd::MASK_INT_DIR) >>
                                                 cmd::BIT_INT_DIR));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(IntConfig::EVERY_CONVERSION),
                           static_cast<uint16_t>((intCfgReg & cmd::MASK_INT_CFG) >>
                                                 cmd::BIT_INT_CFG));

  TEST_ASSERT_TRUE(dev.enableFifoFullInterrupt().ok());
  TEST_ASSERT_TRUE(dev.readIntConfiguration(intCfgReg).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(IntConfig::FIFO_FULL),
                           static_cast<uint16_t>((intCfgReg & cmd::MASK_INT_CFG) >>
                                                 cmd::BIT_INT_CFG));

  Threshold low{1, 0x0020};
  Threshold high{2, 0x0100};
  TEST_ASSERT_TRUE(dev.enableThresholdInterrupt(low, high).ok());
  TEST_ASSERT_TRUE(dev.readIntConfiguration(intCfgReg).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(IntConfig::THRESHOLD),
                           static_cast<uint16_t>((intCfgReg & cmd::MASK_INT_CFG) >>
                                                 cmd::BIT_INT_CFG));

  Threshold lowRead;
  Threshold highRead;
  TEST_ASSERT_TRUE(dev.getThresholds(lowRead, highRead).ok());
  TEST_ASSERT_EQUAL_UINT8(low.exponent, lowRead.exponent);
  TEST_ASSERT_EQUAL_UINT16(low.result, lowRead.result);
  TEST_ASSERT_EQUAL_UINT8(high.exponent, highRead.exponent);
  TEST_ASSERT_EQUAL_UINT16(high.result, highRead.result);

  st = dev.enableThresholdInterruptLux(5.0f, 50.0f);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.getThresholds(lowRead, highRead).ok());
  TEST_ASSERT_TRUE(dev.thresholdToLux(highRead) > dev.thresholdToLux(lowRead));

  st = dev.enableThresholdInterruptLux(50.0f, 5.0f);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  TEST_ASSERT_TRUE(dev.restoreDefaultThresholds().ok());
  TEST_ASSERT_TRUE(dev.getThresholds(lowRead, highRead).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>((cmd::THRESHOLD_L_RESET & cmd::MASK_THRESHOLD_EXPONENT) >>
                                               cmd::BIT_THRESHOLD_EXPONENT),
                          lowRead.exponent);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cmd::THRESHOLD_L_RESET & cmd::MASK_THRESHOLD_RESULT),
                           lowRead.result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>((cmd::THRESHOLD_H_RESET & cmd::MASK_THRESHOLD_EXPONENT) >>
                                               cmd::BIT_THRESHOLD_EXPONENT),
                          highRead.exponent);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cmd::THRESHOLD_H_RESET & cmd::MASK_THRESHOLD_RESULT),
                           highRead.result);
}

void test_picostar_rejects_int_output_presets_without_bus_io() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.packageVariant = PackageVariant::PICOSTAR;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t writesBefore = bus.writeCalls;

  Status st = dev.enableConversionReadyInterrupt();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  st = dev.enableFifoFullInterrupt();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  st = dev.enableThresholdInterrupt(Threshold{0, 1}, Threshold{0, 2});
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_cached_configuration_rolls_back_after_i2c_failure() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write error", -12);
  Status st = dev.setRange(Range::RANGE_3);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO), static_cast<uint8_t>(dev.getRange()));

  bus.writeStatus = Status::Ok();
  bus.failWriteCall = bus.writeCalls + 2U;
  Threshold low{1, 0x0010};
  Threshold high{1, 0x0020};
  st = dev.setThresholds(low, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR), static_cast<uint8_t>(st.code));

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(dev.driverState()),
                          static_cast<uint8_t>(snap.state));
  TEST_ASSERT_FALSE(snap.hasSample);
  TEST_ASSERT_EQUAL_UINT8(0u, snap.lowThreshold.exponent);
  TEST_ASSERT_EQUAL_UINT16(0u, snap.lowThreshold.result);
  TEST_ASSERT_EQUAL_UINT8(0x0Bu, snap.highThreshold.exponent);
  TEST_ASSERT_EQUAL_UINT16(0x0FFFu, snap.highThreshold.result);

  bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write error", -13);
  st = dev.configureMeasurement(Range::RANGE_2, ConversionTime::MS_25, Mode::CONTINUOUS, true);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Range::AUTO), static_cast<uint8_t>(dev.getRange()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConversionTime::MS_100),
                          static_cast<uint8_t>(dev.getConversionTime()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                          static_cast<uint8_t>(dev.getMode()));
  TEST_ASSERT_FALSE(dev.getQuickWake());
}

void test_successful_raw_config_write_marks_hardware_config_dirty() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  assertHardwareConfigDirty(dev, false);

  Status st = dev.writeRegister16(cmd::REG_RESULT, 0x1234);
  TEST_ASSERT_TRUE(st.ok());
  assertHardwareConfigDirty(dev, false);

  st = dev.writeRegister16(cmd::REG_CONFIGURATION, cmd::CONFIGURATION_RESET);
  TEST_ASSERT_TRUE(st.ok());
  assertHardwareConfigDirty(dev, true);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.hardwareConfigDirty);
  TEST_ASSERT_TRUE(snap.hardwareConfigDirtyError.ok());

  bus.timeoutAfterLowStore = true;
  TEST_ASSERT_TRUE(dev.setThresholds({0, 1}, {0, 2}).is(Err::I2C_TIMEOUT));
  assertHardwareConfigDirty(dev, true);
  assertHardwareConfigDirtyError(dev, Status::Ok());

  st = dev.recover();
  TEST_ASSERT_TRUE(st.ok());
  assertHardwareConfigDirty(dev, false);
}

void test_raw_register_access_rejects_invalid_bounds_without_bus_io() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  uint16_t value = 0;
  Status st = dev.readRegister16(0x0D, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev.writeRegister16(0x0D, 0x1234);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  uint8_t raw[4] = {};
  st = dev.readRegisters(cmd::REG_FLAGS, raw, sizeof(raw));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_raw_register_access_before_begin_is_guarded_without_bus_io() {
  FakeBus bus;
  OPT4001::OPT4001 dev;

  uint16_t value = 0xBEEF;
  Status st = dev.readRegister16(cmd::REG_DEVICE_ID, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_HEX16(0xBEEF, value);

  st = dev.writeRegister16(cmd::REG_CONFIGURATION, cmd::CONFIGURATION_RESET);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));

  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
}

void test_raw_register_access_after_failed_begin_is_guarded_without_bus_io() {
  FakeBus bus;
  OPT4001::OPT4001 dev;

  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced probe timeout", -40);
  Status st = dev.begin(makeConfig(bus));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));

  bus.readStatus = Status::Ok();
  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;

  uint16_t value = 0xCAFE;
  st = dev.readRegister16(cmd::REG_DEVICE_ID, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_HEX16(0xCAFE, value);

  st = dev.writeRegister16(cmd::REG_CONFIGURATION, cmd::CONFIGURATION_RESET);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));

  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
}

void test_raw_register_access_after_end_is_guarded_without_bus_io() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  dev.end();
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;

  uint16_t value = 0x1234;
  Status st = dev.readRegister16(cmd::REG_DEVICE_ID, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_HEX16(0x1234, value);

  st = dev.writeRegister16(cmd::REG_CONFIGURATION, cmd::CONFIGURATION_RESET);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));

  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_probe_without_begin_uses_raw_transport_when_cached_config_present() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  dev._config = makeConfig(bus);

  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));

  Status st = dev.probe();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_lux_to_threshold_rejects_non_finite_inputs() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Threshold threshold;
  Status st = dev.luxToThreshold(std::numeric_limits<float>::quiet_NaN(), threshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev.luxToThreshold(std::numeric_limits<float>::infinity(), threshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev.luxToThreshold(-0.001f, threshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  const Threshold maxThreshold{15, 0x0FFF};
  st = dev.luxToThreshold(dev.thresholdToLux(maxThreshold) + 1000.0f, threshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev.setThresholdsLux(1.0f, std::numeric_limits<float>::infinity());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));
}

void test_lux_to_threshold_rounding_and_out_of_range_policy() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Threshold threshold;
  Status st = dev.luxToThreshold(10.0f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x0059, threshold.result);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 9.968f, dev.thresholdToLux(threshold));

  st = dev.luxToThreshold(100.0f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x037D, threshold.result);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 100.016f, dev.thresholdToLux(threshold));

  st = dev.luxToThreshold(0.060f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x0001, threshold.result);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.112f, dev.thresholdToLux(threshold));

  st = dev.luxToThreshold(0.05589f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x0000, threshold.result);

  // At an exponent boundary, the saturated finer encoding can be closer than
  // the first non-saturated coarser encoding.
  st = dev.luxToThreshold(458.675f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x0FFF, threshold.result);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 458.64f, dev.thresholdToLux(threshold));

  TEST_ASSERT_TRUE(dev.setPackageVariant(PackageVariant::PICOSTAR).ok());
  st = dev.luxToThreshold(10.0f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x007D, threshold.result);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 10.0f, dev.thresholdToLux(threshold));

  st = dev.luxToThreshold(100.0f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, threshold.exponent);
  TEST_ASSERT_EQUAL_HEX16(0x04E2, threshold.result);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 100.0f, dev.thresholdToLux(threshold));

  TEST_ASSERT_TRUE(dev.setPackageVariant(PackageVariant::SOT_5X3).ok());
  const Threshold maxThreshold{15, cmd::THRESHOLD_RESULT_MAX};
  const float maxLux = dev.thresholdToLux(maxThreshold);
  st = dev.luxToThreshold(maxLux - 16.0f, threshold);
  TEST_ASSERT_TRUE(st.ok());
  uint64_t adcCodes = 0;
  TEST_ASSERT_TRUE(dev.thresholdToAdcCodes(threshold, adcCodes).ok());
  TEST_ASSERT_TRUE(adcCodes <= 34351349760ULL);

  st = dev.luxToThreshold(maxLux + 16.0f, threshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  st = dev.luxToThreshold(-0.001f, threshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
}

void test_soft_reset_moves_driver_to_uninit() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_TRUE(dev.softReset().ok());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_reset_and_reapply_restores_ready_and_config() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_TRUE(dev.setQuickWake(true).ok());
  TEST_ASSERT_TRUE(dev.setRange(Range::RANGE_3).ok());
  TEST_ASSERT_TRUE(dev.setFaultCount(FaultCount::FAULTS_4).ok());
  TEST_ASSERT_TRUE(dev.setBurstMode(false).ok());

  Status st = dev.resetAndReapply();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));

  uint16_t cfg = 0;
  uint16_t intCfg = 0;
  TEST_ASSERT_TRUE(dev.readConfiguration(cfg).ok());
  TEST_ASSERT_TRUE((cfg & cmd::MASK_QWAKE) != 0);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Range::RANGE_3),
                           static_cast<uint16_t>((cfg & cmd::MASK_RANGE) >> cmd::BIT_RANGE));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(FaultCount::FAULTS_4),
                           static_cast<uint16_t>(cfg & cmd::MASK_FAULT_COUNT));

  TEST_ASSERT_TRUE(dev.readIntConfiguration(intCfg).ok());
  TEST_ASSERT_EQUAL_UINT16(0u, intCfg & cmd::MASK_I2C_BURST);
}

void test_raw_transport_rejects_invalid_buffers() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  uint8_t byte = 0;
  uint8_t rx = 0;

  Status st = dev._i2cWriteRaw(nullptr, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteRaw(&byte, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(nullptr, 1, &rx, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(&byte, 0, &rx, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(&byte, 1, nullptr, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(&byte, 1, &rx, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));
}

void fakeSlowYield(void* user) {
  FakeBus& bus = *static_cast<FakeBus*>(user);
  if (++bus.slowClockCalls % 500U == 0U) {
    ++bus.nowMs;
  }
}

uint32_t fakeSlowNowMs(void* user) {
  FakeBus& bus = *static_cast<FakeBus*>(user);
  if (++bus.slowClockCalls % 5000U == 0U) {
    ++bus.nowMs;
  }
  return bus.nowMs;
}

void test_blocking_wait_uses_elapsed_time_with_many_spins_per_millisecond() {
  for (uint8_t variant = 0; variant < 2U; ++variant) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.cooperativeYield = variant == 0U ? fakeSlowYield : nullptr;
    if (variant != 0U) {
      cfg.nowMs = fakeSlowNowMs;
    }
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 3, true);
    const uint32_t startedMs = bus.nowMs;
    float lux = 0.0f;
    TEST_ASSERT_TRUE(dev.readBlockingLux(lux, 1500).ok());
    TEST_ASSERT_TRUE(lux > 0.0f);
    TEST_ASSERT_TRUE(bus.nowMs - startedMs >= dev.getOneShotBudgetMs(Mode::ONE_SHOT));
    TEST_ASSERT_TRUE(bus.nowMs - startedMs < 1500U);
  }
}

void test_caller_clock_rebases_startup_and_survives_config_reapply() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.autoCompleteConversions = false;
  const uint32_t readsBefore = bus.readCalls;
  dev.tick(5000U);
  dev.tick(5099U);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(5000U, dev._conversionStartMs);
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  TEST_ASSERT_TRUE(dev.poll(5099U, 2).inProgress());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  markConversionReady(bus);
  TEST_ASSERT_TRUE(dev.poll(5100U, 2).ok());
  TEST_ASSERT_EQUAL_UINT32(5100U, dev.sampleTimestampMs());
  TEST_ASSERT_EQUAL_UINT32(20U, dev.sampleAgeMs(5120U));
  TEST_ASSERT_EQUAL_UINT32(5100U, dev._hostMs);
  TEST_ASSERT_TRUE(dev.configureMeasurement(Range::RANGE_1,
      ConversionTime::MS_50, Mode::CONTINUOUS).ok());
  TEST_ASSERT_EQUAL_UINT32(5100U, dev._conversionStartMs);
  const uint32_t reappliedReads = bus.readCalls;
  dev.tick(5149U);
  TEST_ASSERT_EQUAL_UINT32(reappliedReads, bus.readCalls);
}

void test_hook_clock_is_authoritative_for_poll_and_tick() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t readsBefore = bus.readCalls;
  dev.tick(9999999U);
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  TEST_ASSERT_TRUE(dev.poll(9999999U, 2).inProgress());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  bus.nowMs += dev.getConversionTimeMs();
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  TEST_ASSERT_TRUE(dev.poll(0U, 2).ok());
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.sampleTimestampMs());
}

void test_readiness_gate_and_retry_preserve_threshold_flags() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.conversionTime = ConversionTime::MS_800;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.autoCompleteConversions = false;
  bus.registers[cmd::REG_FLAGS] = cmd::MASK_FLAG_H;
  const uint32_t readsBefore = bus.readCalls;
  bool ready = true;
  for (uint32_t ms = 0; ms < 800U; ++ms) {
    TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
    TEST_ASSERT_FALSE(ready);
    ++bus.nowMs;
  }
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::MASK_FLAG_H, bus.registers[cmd::REG_FLAGS]);
  TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
  for (uint32_t ms = 1; ms < 50U; ++ms) {
    ++bus.nowMs;
    TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
  }
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
}

void test_poll_counter_evidence_preserves_flags_and_does_not_ping_pong() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  bus.nowMs += dev.getConversionTimeMs();
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 2, true);
  bus.nowMs += dev.getConversionTimeMs();
  bus.registers[cmd::REG_FLAGS] = cmd::MASK_FLAG_H | cmd::MASK_CONVERSION_READY_FLAG;
  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2).ok());
  TEST_ASSERT_EQUAL_UINT8(cmd::REG_RESULT_LSB_CRC, bus.readRegs[readsBefore]);
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::MASK_FLAG_H | cmd::MASK_CONVERSION_READY_FLAG,
                         bus.registers[cmd::REG_FLAGS]);

  bus.nowMs += dev.getConversionTimeMs();
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  const uint32_t staleReads = bus.readCalls;
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 255U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(staleReads + 1U, bus.readCalls);
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 255U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(staleReads + 1U, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::MASK_FLAG_H | cmd::MASK_CONVERSION_READY_FLAG,
                         bus.registers[cmd::REG_FLAGS]);
}

void test_poll_idle_reads_are_rejected_and_stuck_jobs_timeout() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
      static_cast<uint8_t>(dev.startReadSample().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
      static_cast<uint8_t>(dev.startReadBurst().code));
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 255U).inProgress());
  bus.nowMs += dev._readTimeoutMs();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
      static_cast<uint8_t>(dev.poll(bus.nowMs, 255U).code));
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  const uint32_t firstStart = dev._conversionStartMs;
  bus.nowMs += dev._readTimeoutMs();
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev._conversionStartMs != firstStart);
}

void test_poll_deadline_uses_first_caller_time_and_wraps() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
  const uint32_t firstMs = UINT32_MAX - 500U;
  TEST_ASSERT_TRUE(dev.poll(firstMs, 1).inProgress());
  TEST_ASSERT_TRUE(dev.poll(firstMs + dev._readTimeoutMs() - 1U, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
      static_cast<uint8_t>(dev.poll(firstMs + dev._readTimeoutMs(), 0).code));
  TEST_ASSERT_FALSE(dev.pollBusy());
}

void test_asserted_int_hint_cannot_publish_reset_sample_in_poll() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.intPin = 4;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;
  cfg.intConfig = IntConfig::EVERY_CONVERSION;
  bus.gpioLevel = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 255U).inProgress());
  TEST_ASSERT_FALSE(dev.hasSample());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
}

void test_all_raw_flags_reads_capture_set_only_readiness() {
  for (uint8_t method = 0; method < 4U; ++method) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    bus.autoCompleteConversions = false;
    bus.nowMs += 101;
    forceHardwareMode(bus, Mode::POWER_DOWN);
    bus.registers[cmd::REG_FLAGS] = cmd::MASK_CONVERSION_READY_FLAG;
    uint16_t raw = 0;
    uint8_t bytes[4]{};
    Status st;
    if (method == 0U) {
      st = dev.readFlagsRaw(raw);
    } else if (method == 1U) {
      st = dev.readRegister16(cmd::REG_FLAGS, raw);
    } else if (method == 2U) {
      st = dev.readRegisters(cmd::REG_INT_CONFIGURATION, bytes, sizeof(bytes));
    } else {
      TEST_ASSERT_TRUE(dev.setBurstMode(false).ok());
      bus.registers[cmd::REG_FLAGS] = cmd::MASK_CONVERSION_READY_FLAG;
      st = dev.readRegisters(cmd::REG_FLAGS, bytes, 1U);
    }
    TEST_ASSERT_TRUE(st.ok());
    if (method != 3U) {
      // Only the setter in method 3 has already given up the pending shot.
      TEST_ASSERT_FALSE(dev._conversionReady);
      TEST_ASSERT_TRUE(dev._conversionStarted);
      TEST_ASSERT_TRUE(dev.conversionReady());
      TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[bus.readCalls - 1]);
    }
    TEST_ASSERT_TRUE(dev._conversionReady);
    TEST_ASSERT_FALSE(dev._conversionStarted);
    TEST_ASSERT_TRUE(dev.readFlagsRaw(raw).ok());
    TEST_ASSERT_EQUAL_HEX16(0U, raw);
    TEST_ASSERT_TRUE(dev._conversionReady);
    seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  }
}

void test_partial_flags_byte_does_not_invent_ready_evidence() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  bus.registers[cmd::REG_FLAGS] = cmd::MASK_CONVERSION_READY_FLAG;
  uint8_t byte = 0;
  TEST_ASSERT_TRUE(dev.readRegisters(cmd::REG_FLAGS, &byte, 1U).ok());
  TEST_ASSERT_FALSE(dev._conversionReady);
}

void test_crc_invalid_counter_never_advances_freshness_baseline() {
  for (uint8_t method = 0; method < 6U; ++method) {
    for (uint8_t verify = 0; verify < 2U; ++verify) {
      FakeBus bus;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      cfg.mode = Mode::CONTINUOUS;
      cfg.verifyCrc = verify != 0U;
      cfg.burstMode = method != 4U;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
      bus.nowMs += dev.getConversionTimeMs();
      Sample sample;
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 2, false);
      bus.nowMs += dev.getConversionTimeMs();
      Status st;
      BurstFrame burst;
      if (method == 0U) {
        st = dev.readSample(sample);
      } else if (method == 1U) {
        st = dev.readSampleSlot(0U, sample);
      } else if (method == 2U || method == 4U) {
        st = dev.readBurst(burst);
      } else {
        TEST_ASSERT_TRUE((method == 5U ? dev.startReadBurst() : dev.startReadSample()).inProgress());
        st = dev.poll(bus.nowMs, 2U);
      }
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(verify != 0U ? Err::CRC_ERROR : Err::OK),
                              static_cast<uint8_t>(st.code));
      TEST_ASSERT_TRUE(dev._lastFreshCounterValid);
      TEST_ASSERT_EQUAL_UINT8(1U, dev._lastFreshCounter);
      TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
      TEST_ASSERT_FALSE(sample.crcValid);
      seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 2, true);
      bus.nowMs += dev.getConversionTimeMs();
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_EQUAL_UINT8(2U, dev._lastFreshCounter);
    }
  }
}

void test_fifo_crc_warning_keeps_valid_newest_counter_baseline() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 3, true);
  seedSample(bus, cmd::REG_FIFO0_MSB, 0, 0x12344, 2, false);
  bus.nowMs += dev.getConversionTimeMs();
  BurstFrame burst;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
      static_cast<uint8_t>(dev.readBurst(burst).code));
  TEST_ASSERT_TRUE(dev._lastFreshCounterValid);
  TEST_ASSERT_EQUAL_UINT8(3U, dev._lastFreshCounter);
}

void test_write_configuration_restarts_retry_for_new_conversion_time() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.conversionTime = ConversionTime::MS_800;
  cfg.cooperativeYield = fakeAdvancingYield;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.autoCompleteConversions = false;
  bus.nowMs += 800U;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev._readinessRetryArmed);
  const uint16_t fastConfig = static_cast<uint16_t>(
      dev._buildConfigurationRegister(Mode::CONTINUOUS) & ~cmd::MASK_CONVERSION_TIME);
  TEST_ASSERT_TRUE(dev.writeConfiguration(fastConfig).ok());
  bus.autoCompleteConversions = true;
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 2, true);
  Sample sample;
  TEST_ASSERT_TRUE(dev.readBlocking(sample, 10U).ok());
}

void test_readiness_retry_after_long_idle_uses_unsigned_elapsed() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.autoCompleteConversions = false;
  bus.nowMs += dev.getConversionTimeMs();
  bool ready = true;
  TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  bus.nowMs += 0x80000000U;
  markConversionReady(bus);
  TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
}

void test_same_counter_flag_cannot_override_duplicate_veto() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  bus.nowMs += dev.getConversionTimeMs();
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x23456, 2, true);
  bus.nowMs += dev.getConversionTimeMs();
  markConversionReady(bus);
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  // This is still the ready flag from the counter-based read just accepted.
  Flags flags;
  TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
  TEST_ASSERT_TRUE(flags.conversionReady);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
      static_cast<uint8_t>(dev.readSample(sample).code));
  // Modulo-16 alias remains conservatively rejected for the same reason.
  bus.nowMs += 16U * dev.getConversionTimeMs();
  markConversionReady(bus);
  TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
      static_cast<uint8_t>(dev.readSample(sample).code));
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());
}

void test_raw_burst_writes_and_readback_control_transaction_framing() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t burstOff = static_cast<uint16_t>(
      bus.registers[cmd::REG_INT_CONFIGURATION] & ~cmd::MASK_I2C_BURST);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_INT_CONFIGURATION, burstOff).ok());
  TEST_ASSERT_TRUE(dev.getConfig().burstMode);
  uint32_t readsBefore = bus.readCalls;
  Sample sample;
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());
  uint8_t bytes[5]{};
  TEST_ASSERT_TRUE(dev.readRegisters(cmd::REG_RESULT, bytes, sizeof(bytes)).ok());
  for (uint32_t i = readsBefore; i < bus.readCalls; ++i) {
    TEST_ASSERT_EQUAL_UINT32(2U, bus.readLengths[i]);
  }
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
      static_cast<uint8_t>(dev.startReadSample().code));
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev._hwBurstEnabled);
  // An out-of-band writer requires an explicit readback or recovery boundary.
  bus.registers[cmd::REG_INT_CONFIGURATION] = burstOff;
  uint16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readIntConfiguration(raw).ok());
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).is(Err::CONFIG_UNKNOWN));
  readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.readRegisters(cmd::REG_RESULT, bytes, 4U).ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 2U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(2U, bus.readLengths[readsBefore]);
  TEST_ASSERT_EQUAL_UINT32(2U, bus.readLengths[readsBefore + 1U]);
}

void test_failed_burst_write_invalidates_framing_until_reapply() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  bus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "uncertain write");
  TEST_ASSERT_FALSE(dev.writeRegister16(cmd::REG_INT_CONFIGURATION, 0U).ok());
  TEST_ASSERT_FALSE(dev._hwBurstEnabled);
  bus.writeStatus = Status::Ok();
  const uint32_t readsBefore = bus.readCalls;
  Sample sample;
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 3U, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX8(1, bus.readRegs[readsBefore + 2U]);
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev._hwBurstEnabled);
}

void test_nonburst_history_rejects_fifo_shift_without_consuming_counter() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.burstMode = false;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 0, 0x12345, 1, true);
  markConversionReady(bus);
  bus.shiftOnReadCall = bus.readCalls + 5U;
  bus.shiftedLsbCrc = static_cast<uint16_t>(2U << cmd::BIT_COUNTER);
  BurstFrame burst;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
      static_cast<uint8_t>(dev.readBurst(burst).code));
  TEST_ASSERT_FALSE(dev._lastFreshCounterValid);
  TEST_ASSERT_FALSE(dev._lastBurstValid);
}

void test_callback_validation_is_health_neutral_but_bus_fault_is_tracked() {
  for (Err code : {Err::INVALID_PARAM, Err::INVALID_CONFIG, Err::BUSY, Err::OFFLINE}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    bus.readStatus = Status::Error(code, "adapter precondition");
    bus.writeStatus = bus.readStatus;
    uint16_t raw = 0;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(code),
        static_cast<uint8_t>(dev.readDeviceId(raw).code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(code),
        static_cast<uint8_t>(dev.clearConversionReadyFlag().code));
    assertStatusSame(bus.writeStatus, dev.enableThresholdInterrupt({0, 1}, {0, 2}));
    assertStatusSame(bus.writeStatus, dev.writeRegister16(cmd::REG_THRESHOLD_L, 1));
    assertStatusSame(bus.writeStatus, dev.writeRegister16(cmd::REG_INT_CONFIGURATION, 0));
    TEST_ASSERT_TRUE(dev._hwBurstEnabled);
    assertHardwareConfigDirty(dev, false);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(code),
        static_cast<uint8_t>(dev.softReset().code));
    TEST_ASSERT_TRUE(dev._hwBurstEnabled);
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT32(0U, dev.totalSuccess());
    TEST_ASSERT_TRUE(dev.isOnline());
    bus.readStatus = Status::Error(Err::I2C_BUS, "bus fault");
    TEST_ASSERT_FALSE(dev.readDeviceId(raw).ok());
    TEST_ASSERT_EQUAL_UINT32(1U, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
        static_cast<uint8_t>(dev.state()));
  }
}

void test_crc_error_precedes_corrupt_exponent_with_populated_output() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  seedSample(bus, cmd::REG_RESULT, 15U, 0x12345, 3, false);
  Sample sample;
  sample.adcCodes = 123U;
  sample.lux = 12.0f;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
      static_cast<uint8_t>(dev.readLatestSample(sample).code));
  TEST_ASSERT_EQUAL_UINT8(15U, sample.exponent);
  TEST_ASSERT_EQUAL_UINT32(0U, sample.adcCodes);
  TEST_ASSERT_TRUE(std::isnan(sample.lux));
  TEST_ASSERT_TRUE(dev.setVerifyCrc(false).ok());
  // Malformed hardware data remains a frame error when CRC reporting is off.
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
      static_cast<uint8_t>(dev.readLatestSample(sample).code));
}

void test_corrupt_exponents_always_report_frame_error_with_raw_fields() {
  for (uint8_t exponent = 9U; exponent <= 15U; ++exponent) {
    for (uint8_t verify = 0U; verify < 2U; ++verify) {
      for (uint8_t goodCrc = 0U; goodCrc < 2U; ++goodCrc) {
        FakeBus bus;
        OPT4001::OPT4001 dev;
        Config cfg = makeConfig(bus);
        cfg.verifyCrc = verify != 0U;
        TEST_ASSERT_TRUE(dev.begin(cfg).ok());
        seedSample(bus, cmd::REG_RESULT, exponent, 0x34567U, 3U, goodCrc != 0U);
        Sample sample;
        sample.adcCodes = 123U;
        sample.lux = 12.0f;
        const Status st = dev.readLatestSample(sample);
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                                static_cast<uint8_t>(st.code));
        TEST_ASSERT_EQUAL_UINT16(bus.registers[cmd::REG_RESULT], sample.resultReg);
        TEST_ASSERT_EQUAL_UINT16(bus.registers[cmd::REG_RESULT_LSB_CRC], sample.resultLsbCrcReg);
        TEST_ASSERT_EQUAL_UINT8(exponent, sample.exponent);
        TEST_ASSERT_EQUAL_UINT32(0x34567U, sample.mantissa);
        TEST_ASSERT_EQUAL_UINT8(3U, sample.counter);
        TEST_ASSERT_EQUAL_UINT8(bus.registers[cmd::REG_RESULT_LSB_CRC] & cmd::MASK_CRC, sample.crc);
        TEST_ASSERT_EQUAL(goodCrc != 0U, sample.crcValid);
        TEST_ASSERT_EQUAL_UINT32(0U, sample.adcCodes);
        TEST_ASSERT_TRUE(std::isnan(sample.lux));
        TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
      }
    }
  }
}

void test_corrupt_exponent_fresh_reads_consume_readiness() {
  for (uint8_t method = 0U; method < 6U; ++method) {
    for (uint8_t verify = 0U; verify < 2U; ++verify) {
      for (uint8_t frame = 0U; frame < 4U; ++frame) {
        FakeBus bus;
        OPT4001::OPT4001 dev;
        Config cfg = makeConfig(bus);
        cfg.mode = Mode::CONTINUOUS;
        cfg.verifyCrc = verify != 0U;
        cfg.burstMode = method != 4U;
        TEST_ASSERT_TRUE(dev.begin(cfg).ok());
        seedSample(bus, cmd::REG_RESULT, 0U, 0x12345U, 1U, true);
        bus.nowMs += dev.getConversionTimeMs();
        Sample sample;
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        bus.autoCompleteConversions = false;
        bus.nowMs += dev.getConversionTimeMs();
        markConversionReady(bus);
        Flags flags;
        TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
        TEST_ASSERT_TRUE(flags.conversionReady);

        // Corrupt counters may duplicate or differ from the baseline. A later
        // invalid FIFO exponent must not prevent decoding the remaining slots.
        const uint8_t corruptCounter = (frame & 1U) != 0U ? 2U : 1U;
        const bool goodCrc = (frame & 2U) != 0U;
        seedSample(bus, cmd::REG_RESULT, 15U, 0x34567U, corruptCounter, goodCrc);
        seedSample(bus, cmd::REG_FIFO0_MSB, 7U, 0x87654U, 0U, true);
        seedSample(bus, cmd::REG_FIFO1_MSB, 9U, 0x23456U, 15U, true);
        seedSample(bus, cmd::REG_FIFO2_MSB, 8U, 0xFFFFFU, 14U, true);
        if (method == 4U && goodCrc) {
          // A moving window must be rejected even with a malformed exponent.
          bus.shiftOnReadCall = bus.readCalls + 8U;
          bus.shiftedLsbCrc = sampleLsbCrcReg(0x34567U, 3U, 0U);
          BurstFrame moving;
          TEST_ASSERT_TRUE(dev.readBurst(moving).is(Err::MEASUREMENT_NOT_READY));
          TEST_ASSERT_TRUE(dev._conversionReady);
          TEST_ASSERT_EQUAL_UINT8(1U, dev._lastFreshCounter);
          seedSample(bus, 0, 15U, 0x34567U, corruptCounter, goodCrc);
        }
        Status st;
        BurstFrame burst;
        if (method == 0U) {
          st = dev.readSample(sample);
        } else if (method == 1U) {
          st = dev.readSampleSlot(0U, sample);
        } else if (method == 2U || method == 4U) {
          st = dev.readBurst(burst);
        } else {
          TEST_ASSERT_TRUE((method == 5U ? dev.startReadBurst() : dev.startReadSample()).inProgress());
          st = dev.poll(bus.nowMs, 1U);
          TEST_ASSERT_FALSE(dev.pollBusy());
        }
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                                static_cast<uint8_t>(st.code));
        SettingsSnapshot snap;
        TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
        TEST_ASSERT_FALSE(snap.sampleAvailable);
        TEST_ASSERT_FALSE(snap.conversionReady);
        TEST_ASSERT_TRUE(dev._lastFreshCounterValid);
        TEST_ASSERT_EQUAL_UINT8(1U, dev._lastFreshCounter);
        TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
        TEST_ASSERT_EQUAL_UINT8(15U, sample.exponent);
        TEST_ASSERT_EQUAL_UINT32(0x34567U, sample.mantissa);
        TEST_ASSERT_EQUAL(goodCrc, sample.crcValid);
        TEST_ASSERT_EQUAL_UINT32(0U, sample.adcCodes);
        TEST_ASSERT_TRUE(std::isnan(sample.lux));
        TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.sampleTimestampMs());
        if (method == 2U || method == 4U || method == 5U) {
          TEST_ASSERT_TRUE(dev.getLastBurst(burst).ok());
          TEST_ASSERT_EQUAL_UINT32(0x87654U, burst.fifo0.mantissa);
          TEST_ASSERT_EQUAL_UINT8(9U, burst.fifo1.exponent);
          TEST_ASSERT_TRUE(burst.fifo1.crcValid);
          TEST_ASSERT_TRUE(std::isnan(burst.fifo1.lux));
          TEST_ASSERT_EQUAL_UINT32(0xFFFFFU, burst.fifo2.mantissa);
          TEST_ASSERT_EQUAL_UINT32(0xFFFFF00U, burst.fifo2.adcCodes);
          TEST_ASSERT_TRUE(burst.fifo2.crcValid);
        }
        TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
        // Readiness was consumed; it cannot immediately publish this frame again.
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                                static_cast<uint8_t>(dev.readSample(sample).code));
        seedSample(bus, cmd::REG_RESULT, 0U, 0x45678U, 2U, true);
        bus.nowMs += dev.getConversionTimeMs();
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        TEST_ASSERT_EQUAL_UINT8(2U, dev._lastFreshCounter);
      }
    }
  }
}

void test_corrupt_fifo_exponent_keeps_valid_newest_sample() {
  for (uint8_t method = 0U; method < 4U; ++method) {
    for (uint8_t verify = 0U; verify < 2U; ++verify) {
      FakeBus bus;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      cfg.mode = Mode::CONTINUOUS;
      cfg.verifyCrc = verify != 0U;
      cfg.burstMode = method != 1U;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      seedSample(bus, cmd::REG_RESULT, 0U, 0x34567U, 3U, true);
      seedSample(bus, cmd::REG_FIFO0_MSB, 9U, 0x23456U, 2U, true);
      seedSample(bus, cmd::REG_FIFO1_MSB, 0U, 0x12345U, 1U, true);
      seedSample(bus, cmd::REG_FIFO2_MSB, 0U, 0x12344U, 0U, true);
      bus.nowMs += dev.getConversionTimeMs();
      BurstFrame burst;
      Status st;
      if (method < 2U) {
        st = dev.readBurst(burst);
      } else {
        TEST_ASSERT_TRUE((method == 3U ? dev.startReadBurst() : dev.startReadSample()).inProgress());
        st = dev.poll(bus.nowMs, 2U);
        TEST_ASSERT_FALSE(dev.pollBusy());
      }
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
                              static_cast<uint8_t>(st.code));
      TEST_ASSERT_FALSE(dev._conversionReady);
      TEST_ASSERT_EQUAL_UINT8(3U, dev._lastFreshCounter);
      Sample sample;
      TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
      TEST_ASSERT_EQUAL_UINT32(0x34567U, sample.mantissa);
      TEST_ASSERT_TRUE(sample.crcValid);
      TEST_ASSERT_FALSE(std::isnan(sample.lux));
      TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
    }
  }
}

void test_bind_preserves_dirty_evidence_and_accepts_own_config_reference() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.begin(dev.getConfig()).ok());
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_THRESHOLD_L, 0x0123U).ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  const uint32_t callsBefore = bus.readCalls + bus.writeCalls;
  Config invalid = makeConfig(bus);
  invalid.i2cTimeoutMs = 0;
  TEST_ASSERT_FALSE(dev.begin(invalid).ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT32(callsBefore, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_end_cancels_partial_attach_through_dirty_tracking() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2U).inProgress());
  const uint32_t callsBefore = bus.readCalls + bus.writeCalls;
  dev.end();
  TEST_ASSERT_FALSE(dev.pollBusy());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT32(callsBefore, bus.readCalls + bus.writeCalls);
}

void test_transport_addresses_and_all_general_call_reset_paths() {
  for (uint8_t address = 0x44U; address <= 0x46U; ++address) {
    for (uint8_t resetPath = 0; resetPath < 3U; ++resetPath) {
      FakeBus bus;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      cfg.i2cAddress = address;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      Sample sample;
      TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());
      const uint32_t resetWrite = bus.writeCalls;
      if (resetPath == 0U) {
        TEST_ASSERT_TRUE(dev.softReset().ok());
      } else if (resetPath == 1U) {
        TEST_ASSERT_TRUE(dev.resetAndReapply().ok());
      } else {
        TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
        TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 5U).ok());
      }
      // The recorders only capture the first 256 transactions, so the
      // assertions must not walk past that or they read uninitialised storage.
      TEST_ASSERT_TRUE(bus.readCalls <= FakeBus::ADDRESS_CAPACITY);
      TEST_ASSERT_TRUE(bus.writeCalls <= FakeBus::ADDRESS_CAPACITY);
      TEST_ASSERT_EQUAL_UINT8(0x00U, bus.writeAddresses[resetWrite]);
      TEST_ASSERT_EQUAL_UINT8(0x06U, bus.writeFirstBytes[resetWrite]);
      for (uint32_t i = 0; i < bus.readCalls; ++i) {
        TEST_ASSERT_EQUAL_UINT8(address, bus.readAddresses[i]);
      }
      for (uint32_t i = 0; i < bus.writeCalls; ++i) {
        TEST_ASSERT_EQUAL_UINT8(i == resetWrite ? 0x00U : address, bus.writeAddresses[i]);
      }
    }
  }
}

void test_zero_flags_write_preserves_hardware_flags() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t allFlags = cmd::MASK_CONVERSION_READY_FLAG | cmd::MASK_FLAG_H |
                            cmd::MASK_FLAG_L | cmd::MASK_OVERLOAD_FLAG;
  bus.registers[cmd::REG_FLAGS] = allFlags;
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_FLAGS, 0U).ok());
  TEST_ASSERT_EQUAL_HEX16(allFlags, bus.registers[cmd::REG_FLAGS]);
  Flags flags;
  TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
  TEST_ASSERT_TRUE(flags.overload);
  TEST_ASSERT_TRUE(flags.highThreshold);
  TEST_ASSERT_TRUE(flags.lowThreshold);
}

void test_write_configuration_one_shot_and_invalid_fields() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t base = dev._buildConfigurationRegister(Mode::POWER_DOWN);
  const uint16_t invalid[] = {
      static_cast<uint16_t>(base | cmd::MASK_CONFIGURATION_RESERVED),
      static_cast<uint16_t>((base & ~cmd::MASK_RANGE) | (9U << cmd::BIT_RANGE)),
      static_cast<uint16_t>((base & ~cmd::MASK_CONVERSION_TIME) |
                            (12U << cmd::BIT_CONVERSION_TIME))};
  const uint32_t writesBefore = bus.writeCalls;
  for (uint16_t value : invalid) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
        static_cast<uint8_t>(dev.writeConfiguration(value).code));
  }
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, dev.totalFailures());
  for (Mode mode : {Mode::ONE_SHOT, Mode::ONE_SHOT_FORCED_AUTO}) {
    TEST_ASSERT_TRUE(dev.writeConfiguration(dev._buildConfigurationRegister(mode)).inProgress());
    TEST_ASSERT_TRUE(dev._conversionStarted);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(mode), static_cast<uint8_t>(dev._pendingMode));
    bus.nowMs += 101;
    TEST_ASSERT_TRUE(dev.conversionReady());
    TEST_ASSERT_EQUAL_HEX16(0, bus.registers[0x0A] & 0x30);
  }
}

void test_read_blocking_lux_preserves_crc_warning() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeAdvancingYield;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 1U, 0x12345, 2U, false);
  float lux = -1.0f;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CRC_ERROR),
      static_cast<uint8_t>(dev.readBlockingLux(lux, 1000U).code));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, dev.rawToLux(1U, 0x12345), lux);
  TEST_ASSERT_FALSE(dev._lastFreshCounterValid);
}

void test_online_and_interrupt_latch_contracts() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_FALSE(dev.isOnline());
  bool asserted = true;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
      static_cast<uint8_t>(dev.readIntPinAsserted(asserted).code));
  TEST_ASSERT_FALSE(asserted);
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.isOnline());
  TEST_ASSERT_TRUE(dev.setInterruptLatch(InterruptLatch::LATCHED).ok());
  TEST_ASSERT_TRUE((bus.registers[cmd::REG_CONFIGURATION] & cmd::MASK_LATCH) != 0U);
  TEST_ASSERT_TRUE(dev.setInterruptLatch(InterruptLatch::TRANSPARENT).ok());
  TEST_ASSERT_EQUAL_UINT16(0U, bus.registers[cmd::REG_CONFIGURATION] & cmd::MASK_LATCH);
  const uint32_t writesBefore = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
      static_cast<uint8_t>(dev.setInterruptLatch(static_cast<InterruptLatch>(2U)).code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  bus.readStatus = Status::Error(Err::I2C_BUS, "bus fault");
  uint16_t raw = 0;
  TEST_ASSERT_FALSE(dev.readDeviceId(raw).ok());
  TEST_ASSERT_TRUE(dev.isOnline());
  TEST_ASSERT_FALSE(dev.readDeviceId(raw).ok());
  TEST_ASSERT_FALSE(dev.readDeviceId(raw).ok());
  TEST_ASSERT_FALSE(dev.isOnline());
  dev.end();
  TEST_ASSERT_FALSE(dev.isOnline());
}

void test_counter_proven_readiness_releases_one_shot_ownership() {
  // A changed counter may predate the next one-shot.
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  // Establish the counter baseline through a first accepted fresh sample.
  seedSample(bus, cmd::REG_RESULT, 0, 0x11111, 1);
  markConversionReady(bus);
  Sample first;
  TEST_ASSERT_TRUE(dev.readSample(first).ok());
  TEST_ASSERT_TRUE(dev._lastFreshCounterValid);

  // Run a one-shot. The fake clears the mode at completion.
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::IN_PROGRESS),
                          static_cast<uint8_t>(dev.startConversion(Mode::ONE_SHOT).code));
  TEST_ASSERT_TRUE(dev._conversionStarted);
  bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
  seedSample(bus, cmd::REG_RESULT, 0, 0x22222, 2);

  bool ready = false;
  TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);

  // Proven completion permits a new trigger before consuming the frame.
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                          static_cast<uint8_t>(dev._pendingMode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::IN_PROGRESS),
                          static_cast<uint8_t>(dev.startConversion(Mode::ONE_SHOT).code));
  bus.autoCompleteConversions = false;
  bus.nowMs += 101;
  TEST_ASSERT_TRUE(dev.readSample(first).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  bus.nowMs += 49;
  forceHardwareMode(bus, Mode::POWER_DOWN);
  seedSample(bus, 0, 0, 0x33333, 3);
  TEST_ASSERT_TRUE(dev.readSample(first).ok());
  TEST_ASSERT_EQUAL_UINT8(3, first.counter);
}

void test_flags_capture_preserves_continuous_conversion_state() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  markConversionReady(bus);
  Flags flags;
  TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_TRUE(dev._conversionReady);
}

void test_poll_counter_readiness_releases_one_shot_before_frame_read() {
  for (uint8_t burstJob = 0U; burstJob < 2U; ++burstJob) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    seedSample(bus, cmd::REG_RESULT, 0U, 0x11111U, 1U, true);
    markConversionReady(bus);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    TEST_ASSERT_TRUE(dev.startConversion(Mode::ONE_SHOT).inProgress());
    seedSample(bus, cmd::REG_RESULT, 0U, 0x22222U, 2U, true);
    bus.nowMs += dev.getOneShotBudgetMs(Mode::ONE_SHOT);
    TEST_ASSERT_TRUE((burstJob != 0U ? dev.startReadBurst() : dev.startReadSample()).inProgress());
    const uint32_t readsBefore = bus.readCalls;
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
    TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[readsBefore]);
    TEST_ASSERT_TRUE(dev._conversionReady);
    TEST_ASSERT_FALSE(dev._conversionStarted);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::POWER_DOWN),
                            static_cast<uint8_t>(dev._pendingMode));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                            static_cast<uint8_t>(dev.cancelPollJob().code));
    TEST_ASSERT_TRUE(dev.startConversion(Mode::ONE_SHOT).inProgress());
    bus.autoCompleteConversions = false;
    bus.nowMs += 101;
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
    bus.nowMs += 49;
    forceHardwareMode(bus, Mode::POWER_DOWN);
    seedSample(bus, 0, 0, 0x33333, 3);
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(3, sample.counter);
  }
}

void test_poll_fifo_full_cached_readiness_waits_for_history_gate() {
  for (uint8_t evidence = 0U; evidence < 2U; ++evidence) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONTINUOUS;
    cfg.intConfig = IntConfig::FIFO_FULL;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    const uint32_t startedMs = bus.nowMs;
    bus.nowMs += dev.getConversionTimeMs();
    seedSample(bus, cmd::REG_RESULT, 0U, 0x11111U, 1U, true);
    if (evidence == 0U) {
      dev.tick(bus.nowMs);
    } else {
      Flags flags;
      TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
      TEST_ASSERT_TRUE(flags.conversionReady);
    }
    TEST_ASSERT_TRUE(dev._conversionReady);
    TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
    const uint32_t readsBefore = bus.readCalls;
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2U).inProgress());
    bus.nowMs = startedMs + 4U * dev.getConversionTimeMs();
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
    TEST_ASSERT_FALSE(dev.hasSample());
    BurstFrame burst;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                            static_cast<uint8_t>(dev.getLastBurst(burst).code));
    seedSample(bus, cmd::REG_RESULT, 0U, 0x44444U, 4U, true);
    seedSample(bus, cmd::REG_FIFO0_MSB, 0U, 0x33333U, 3U, true);
    seedSample(bus, cmd::REG_FIFO1_MSB, 0U, 0x22222U, 2U, true);
    seedSample(bus, cmd::REG_FIFO2_MSB, 0U, 0x11111U, 1U, true);
    ++bus.nowMs;
    TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1U).ok());
    TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
    TEST_ASSERT_TRUE(dev.getLastBurst(burst).ok());
    TEST_ASSERT_EQUAL_UINT32(0x44444U, burst.newest.mantissa);
    TEST_ASSERT_EQUAL_UINT32(0x11111U, burst.fifo2.mantissa);
  }
}

void test_poll_fifo_full_int_hint_waits_for_history_gate() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.intConfig = IntConfig::FIFO_FULL;
  cfg.intPin = 4;
  cfg.gpioRead = fakeGpioRead;
  cfg.gpioUser = &bus;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 0U, 0x11111U, 1U, true);
  bus.nowMs += dev.getConversionTimeMs();
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_TRUE(dev._lastFreshCounterValid);
  seedSample(bus, cmd::REG_RESULT, 0U, 0x22222U, 2U, true);
  bus.nowMs += dev.getConversionTimeMs();
  bus.gpioLevel = false;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
  const uint32_t readsBefore = bus.readCalls;
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_TRUE(dev.pollBusy());
  TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT8(1U, sample.counter);
}

void test_first_caller_clock_preserves_unknown_sample_and_health_stamps() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  seedSample(bus, cmd::REG_RESULT, 0U, 0x11111U, 1U, true);
  markConversionReady(bus);
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT32(0U, dev.sampleTimestampMs());
  bus.readStatus = Status::Error(Err::I2C_BUS, "pre-clock failure");
  uint16_t deviceId = 0U;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(dev.readDeviceId(deviceId).code));
  TEST_ASSERT_TRUE(dev.totalSuccess() > 0U);
  TEST_ASSERT_EQUAL_UINT32(1U, dev.totalFailures());
  const uint32_t readsBefore = bus.readCalls;
  dev.tick(0xF0000000U);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, dev.sampleTimestampMs());
  TEST_ASSERT_EQUAL_UINT32(0xF0000000U, dev.sampleAgeMs(0xF0000000U));
  TEST_ASSERT_EQUAL_UINT32(0U, dev.lastOkMs());
  TEST_ASSERT_EQUAL_UINT32(0U, dev.lastErrorMs());
}

void test_fake_one_shot_budget_rounds_once_for_all_timings() {
  for (uint8_t time = 0; time < 12U; ++time) {
    for (uint8_t quick = 0; quick < 2U; ++quick) {
      for (Mode mode : {Mode::ONE_SHOT, Mode::ONE_SHOT_FORCED_AUTO}) {
        OPT4001::OPT4001 dev;
        dev._config.conversionTime = static_cast<ConversionTime>(time);
        dev._config.quickWake = quick != 0U;
        TEST_ASSERT_EQUAL_UINT32(dev.getOneShotBudgetMs(mode),
            oneShotBudgetMsFromRegister(dev._buildConfigurationRegister(mode), mode));
      }
    }
  }
}

static void finishShot(FakeBus& bus, uint16_t result, uint16_t lsb) {
  bus.registers[0] = result;
  bus.registers[1] = lsb;
  bus.registers[0x0A] &= 0xFFCF;
  bus.registers[0x0C] |= 4;
}

static Status resetByPath(OPT4001::OPT4001& dev, int path) {
  if (path == 0) return dev.softReset();
  if (path == 1) return dev.resetAndReapply();
  TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
  return dev.poll(0, 8);
}

void test_drv001_uncertain_reset_discards_measurement_state() {
  for (int path : {0, 1, 2}) {
    for (Mode mode : {Mode::CONTINUOUS, Mode::POWER_DOWN}) {
      for (Err fault : {Err::I2C_TIMEOUT, Err::I2C_NACK_ADDR, Err::BUSY}) {
        FakeBus bus;
        OPT4001::OPT4001 dev;
        Config cfg = makeConfig(bus);
        cfg.mode = mode;
        cfg.range = Range::RANGE_1;
        TEST_ASSERT_TRUE(dev.begin(cfg).ok());
        bus.autoCompleteConversions = false;
        if (mode == Mode::POWER_DOWN) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
        bus.nowMs += 101;
        finishShot(bus, 0x0010, 0x0010);
        if (mode == Mode::CONTINUOUS) bus.registers[0x0A] |= 0x30;
        Sample sample;
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        TEST_ASSERT_EQUAL_UINT8(1, sample.counter);
        if (mode == Mode::POWER_DOWN) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
        const uint32_t writes = bus.writeCalls;
        if (fault == Err::I2C_TIMEOUT) bus.timeoutAfterWrite = writes + 1;
        else bus.writeStatus = Status::Error(fault, "not sent", -9);
        const Status st = resetByPath(dev, path);
        TEST_ASSERT_TRUE(st.is(fault));
        TEST_ASSERT_EQUAL_UINT32(writes + 1, bus.writeCalls);
        TEST_ASSERT_EQUAL_UINT8(0, bus.writeAddresses[writes]);
        TEST_ASSERT_EQUAL_UINT8(6, bus.writeFirstBytes[writes]);
        TEST_ASSERT_TRUE(dev.getConfig().mode == mode && dev.getConfig().range == Range::RANGE_1);
        bus.nowMs += 150;
        if (fault != Err::I2C_TIMEOUT) {
          assertHardwareConfigDirty(dev, false);
          TEST_ASSERT_TRUE(dev._hwBurstEnabled && dev._lastFreshCounterValid && dev.hasSample());
          TEST_ASSERT_TRUE(dev._conversionStarted);
          TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
          continue;
        }
        TEST_ASSERT_EQUAL_INT32(-24, st.detail);
        TEST_ASSERT_EQUAL_HEX16(0, bus.registers[1]);
        TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::CONFIG_UNKNOWN));
        assertHardwareConfigDirty(dev, true);
        assertHardwareConfigDirtyError(dev, st);
        TEST_ASSERT_FALSE(dev._lastFreshCounterValid || dev._conversionReady ||
                          dev._conversionStarted || dev._hwBurstEnabled);
        TEST_ASSERT_FALSE(dev.hasSample());
        // Even a framing readback and a captured flag cannot restore trust.
        uint16_t raw = 0;
        TEST_ASSERT_TRUE(dev.readIntConfiguration(raw).ok());
        bus.registers[0x0C] = 4;
        TEST_ASSERT_TRUE(dev.readFlagsRaw(raw).ok());
        TEST_ASSERT_EQUAL_HEX16(4, raw);
        TEST_ASSERT_FALSE(dev.conversionReady());
        BurstFrame frame;
        TEST_ASSERT_TRUE(dev.readBurst(frame).is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_TRUE(dev.startReadSample().is(Err::CONFIG_UNKNOWN));
        assertHardwareConfigDirtyError(dev, st);
        TEST_ASSERT_TRUE(dev.recover().ok());
        assertHardwareConfigDirty(dev, false);
        if (mode == Mode::POWER_DOWN) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
        bus.nowMs += 101;
        bus.registers[0] = 0x0010;
        bus.registers[1] = 0x0010;
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        TEST_ASSERT_EQUAL_UINT8(1, sample.counter);
      }
    }
  }
}

void test_drv001_uncertain_reset_offline_and_cached_ready() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  finishShot(bus, 0x0010, 0x0010);
  TEST_ASSERT_TRUE(dev.conversionReady());
  bus.timeoutAfterWrite = bus.writeCalls + 1;
  TEST_ASSERT_TRUE(dev.softReset().is(Err::I2C_TIMEOUT));
  TEST_ASSERT_TRUE(dev.state() == DriverState::OFFLINE);
  TEST_ASSERT_FALSE(dev._conversionReady);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  const uint32_t reads = bus.readCalls;
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  TEST_ASSERT_TRUE(dev.recover().ok());
}

static void yieldUntilRetake(void* user) {
  FakeBus& bus = *static_cast<FakeBus*>(user);
  ++bus.nowMs;
  if (++bus.yieldCount == 150) finishShot(bus, 0x2200, 0x0073);
}

enum class ShotRead { SAMPLE, BURST, BLOCKING, POLL_SAMPLE, POLL_BURST };

static void checkDelayedShot(PackageVariant package, bool retain, bool burst,
                             ShotRead path, uint8_t budget) {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  bus.retainReadyOnConfig = retain;
  OPT4001::OPT4001 dev;
  Config cfg = makeConfig(bus);
  cfg.range = Range::RANGE_1;
  cfg.packageVariant = package;
  cfg.burstMode = burst;
  cfg.cooperativeYield = yieldUntilRetake;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 101;
  finishShot(bus, 0x1100, 0x0050);
  Sample sample;
  BurstFrame frame;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT8(5, sample.counter);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 101;
  finishShot(bus, 0x1200, 0x0060);
  TEST_ASSERT_TRUE(dev.setRange(Range::AUTO).ok());
  TEST_ASSERT_EQUAL_HEX16(retain ? 4 : 0, bus.registers[0x0C]);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  const uint32_t start = bus.nowMs, reads = bus.readCalls, writes = bus.writeCalls;
  const bool job = path == ShotRead::POLL_SAMPLE || path == ShotRead::POLL_BURST;
  if (path == ShotRead::BLOCKING) {
    TEST_ASSERT_TRUE(dev.readBlocking(sample, 200).ok());
    TEST_ASSERT_TRUE(bus.nowMs >= start + 150);
  } else {
    if (job) {
      const Status st = path == ShotRead::POLL_BURST ? dev.startReadBurst() : dev.startReadSample();
      TEST_ASSERT_EQUAL(!burst, st.is(Err::INVALID_CONFIG));
      if (!burst) {
        TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
        return;
      }
      TEST_ASSERT_TRUE(st.inProgress());
      TEST_ASSERT_TRUE(dev.poll(0, budget).inProgress());
    }
    bus.nowMs = start + 101;
    if (job) TEST_ASSERT_TRUE(dev.poll(0, budget).inProgress());
    else if (path == ShotRead::SAMPLE) TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    else TEST_ASSERT_TRUE(dev.readBurst(frame).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    TEST_ASSERT_TRUE(dev._conversionStarted && !dev._conversionReady);
    TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
    TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
    bus.nowMs = start + 150;
    finishShot(bus, 0x2200, 0x0073);
    if (job) {
      if (budget == 1) TEST_ASSERT_TRUE(dev.poll(0, 1).inProgress());
      TEST_ASSERT_TRUE(dev.poll(0, budget).ok());
      TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
      if (path == ShotRead::POLL_BURST) {
        TEST_ASSERT_TRUE(dev.getLastBurst(frame).ok());
        TEST_ASSERT_EQUAL_UINT8(7, frame.newest.counter);
      }
    } else if (path == ShotRead::SAMPLE) {
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    } else {
      TEST_ASSERT_TRUE(dev.readBurst(frame).ok());
      sample = frame.newest;
    }
  }
  TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
  TEST_ASSERT_EQUAL_HEX16(0x2200, sample.resultReg);
  TEST_ASSERT_EQUAL_HEX16(0x0073, sample.resultLsbCrcReg);
  TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
}

void test_drv002_delayed_retake_never_returns_unread_result() {
  for (PackageVariant package : {PackageVariant::PICOSTAR, PackageVariant::SOT_5X3}) {
    for (bool retain : {false, true}) {
      for (bool burst : {false, true}) {
        for (ShotRead path : {ShotRead::SAMPLE, ShotRead::BURST, ShotRead::BLOCKING}) {
          checkDelayedShot(package, retain, burst, path, 1);
        }
        for (uint8_t budget : {1, 2}) {
          checkDelayedShot(package, retain, burst, ShotRead::POLL_SAMPLE, budget);
          checkDelayedShot(package, retain, burst, ShotRead::POLL_BURST, budget);
        }
      }
    }
  }
}

void test_drv002_mode_probe_error_no_clock_and_consumed_control() {
  for (bool clock : {false, true}) {
    for (bool consume : {false, true}) {
      FakeBus bus;
      bus.autoCompleteConversions = false;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      if (!clock) cfg.nowMs = nullptr;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      Sample sample;
      finishShot(bus, 0x1100, 0x0050);
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      finishShot(bus, 0x1200, 0x0060);
      TEST_ASSERT_TRUE(dev.conversionReady());
      if (consume) TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      bus.readStatus = Status::Error(Err::I2C_BUS, "mode read", -8);
      bool ready = true;
      assertStatusSame(bus.readStatus, dev.conversionReady(ready));
      TEST_ASSERT_FALSE(ready);
      TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[bus.readCalls - 1]);
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
      bus.readStatus = Status::Ok();
      if (!consume) {
        TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
        bus.nowMs += 49;
      }
      finishShot(bus, 0x2200, 0x0073);
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_EQUAL_UINT8(7, sample.counter);
    }
  }
}

void test_drv002_mode_completion_survives_counter_wrap() {
  for (int path : {0, 1, 2}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    bus.autoCompleteConversions = false;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    Sample sample;
    finishShot(bus, 0x1100, 0x0050);
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    const uint16_t unread[] = {0x0062, 0x0073, 0x0087, 0x0096, 0x00A4, 0x00B5,
                               0x00C6, 0x00D7, 0x00E5, 0x00F4, 0x0000, 0x0011,
                               0x0023, 0x0032, 0x0041, 0x0050};
    for (uint16_t lsb : unread) {
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      finishShot(bus, 0x1100, lsb);
      bus.registers[0x0C] = 0;
      if (lsb != 0x0050) TEST_ASSERT_TRUE(dev.conversionReady());
    }
    if (path == 2) {
      // Leave all sixteen results unread and trigger C after the full wrap.
      TEST_ASSERT_TRUE(dev.conversionReady());
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
      bus.nowMs += 49;
      finishShot(bus, 0x2200, 0x0073);
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_EQUAL_UINT8(7, sample.counter);
      continue;
    }
    if (path == 1) {
      TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
      TEST_ASSERT_TRUE(dev.poll(0, 2).ok());
      TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
    } else {
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    }
    TEST_ASSERT_EQUAL_UINT8(5, sample.counter);
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  }
}

void test_drv003_typed_triggers_cannot_overlap() {
  for (uint16_t first : {0x3228, 0x3218}) {
    FakeBus bus;
    bus.ignoreOverlappingTrigger = true;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const uint16_t second = first == 0x3228 ? 0x3218 : 0x3228;
    TEST_ASSERT_TRUE(dev.writeConfiguration(first).inProgress());
    const uint32_t start = bus.nowMs, writes = bus.writeCalls;
    ++bus.nowMs;
    TEST_ASSERT_TRUE(dev.writeConfiguration(second).is(Err::BUSY));
    TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
    TEST_ASSERT_EQUAL_HEX16(first, bus.registers[0x0A]);
    SettingsSnapshot snap;
    TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
    TEST_ASSERT_EQUAL_UINT32(start, snap.conversionStartMs);
    TEST_ASSERT_EQUAL_UINT8((first >> 4) & 3, static_cast<uint8_t>(snap.pendingMode));
    bus.nowMs = start + 101;
    TEST_ASSERT_TRUE(dev.conversionReady());
    TEST_ASSERT_TRUE(dev.writeConfiguration(second).inProgress());
    TEST_ASSERT_EQUAL_HEX16(second, bus.registers[0x0A]);
  }
}

void test_drv004_split_pair_rejects_crc_valid_mix_before_publication() {
  for (bool history : {false, true}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.burstMode = false;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    finishShot(bus, 0x1100, 0x0050);
    BurstFrame frame;
    Sample sample;
    TEST_ASSERT_TRUE(dev.readBurst(frame).ok());
    const uint32_t timestamp = dev.sampleTimestampMs();
    ++bus.nowMs;
    finishShot(bus, 0x0010, 0x0010);
    TEST_ASSERT_TRUE(dev.conversionReady());
    const uint32_t before = bus.readCalls;
    bus.shiftOnReadCall = before + 1;
    bus.shiftedResult = 0x0510;
    bus.shiftedLsbCrc = 0xA026;
    sample.resultReg = frame.newest.resultReg = frame.fifo0.resultReg = 0xCAFE;
    const auto read = [&]() { return history ? dev.readBurst(frame) : dev.readSample(sample); };
    TEST_ASSERT_TRUE(read().is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
    TEST_ASSERT_EQUAL_HEX16(0xCAFE, frame.newest.resultReg);
    TEST_ASSERT_EQUAL_HEX16(0xCAFE, frame.fifo0.resultReg);
    TEST_ASSERT_TRUE(dev._conversionReady);
    TEST_ASSERT_EQUAL_UINT8(5, dev._lastFreshCounter);
    TEST_ASSERT_EQUAL_UINT32(timestamp, dev.sampleTimestampMs());
    TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
    TEST_ASSERT_EQUAL_HEX16(0x1100, sample.resultReg);
    TEST_ASSERT_TRUE(dev.getLastBurst(frame).ok());
    TEST_ASSERT_EQUAL_UINT8(5, frame.newest.counter);
    const uint8_t expected[] = {1, 0, 2, 3, 4, 5, 6, 7, 1};
    const uint8_t pair[] = {1, 0, 1};
    TEST_ASSERT_EQUAL_UINT32(before + (history ? 9 : 3), bus.readCalls);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(history ? expected : pair, bus.readRegs + before, history ? 9 : 3);
    TEST_ASSERT_TRUE(read().ok());
    const Sample& result = history ? frame.newest : sample;
    TEST_ASSERT_EQUAL_HEX16(0x0510, result.resultReg);
    TEST_ASSERT_EQUAL_HEX16(0xA026, result.resultLsbCrcReg);
    TEST_ASSERT_EQUAL_UINT8(2, dev._lastFreshCounter);
    TEST_ASSERT_TRUE(read().is(Err::MEASUREMENT_NOT_READY));
    bus.nowMs += 6;
    finishShot(bus, 0x0010, 0x0011);
    TEST_ASSERT_TRUE(read().is(Err::CRC_ERROR));
    TEST_ASSERT_FALSE(result.crcValid);
  }
}

void test_drv004_guard_compares_entire_word_and_direct_fifo_pairs() {
  for (int path : {0, 1, 2}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.burstMode = false;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    finishShot(bus, 0x0010, 0x0010);
    TEST_ASSERT_TRUE(dev.conversionReady());
    Sample sample;
    BurstFrame frame;
    bus.shiftOnReadCall = bus.readCalls + 1;
    bus.shiftedLsbCrc = 0x0110;
    const Status st = path == 0 ? dev.readLatestSample(sample) :
                      path == 1 ? dev.readBurst(frame) : dev.readSample(sample);
    TEST_ASSERT_TRUE(st.is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_FALSE(dev.hasSample());
    TEST_ASSERT_TRUE(dev._conversionReady);
    const uint32_t before = bus.readCalls;
    TEST_ASSERT_TRUE(dev.readSampleSlot(1, sample).ok());
    const uint8_t pair[] = {3, 2, 3};
    TEST_ASSERT_EQUAL_UINT32(before + 3, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pair, bus.readRegs + before, 3);
  }
}

void test_drv005_fifo_gate_starts_after_staged_write() {
  for (int path : {0, 1, 2}) {
    for (uint8_t budget : {1, 8}) {
      for (bool cached : {false, true}) {
        FakeBus bus;
        bus.transferMs = 1;
        OPT4001::OPT4001 dev;
        Config cfg = makeConfig(bus);
        cfg.mode = Mode::CONTINUOUS;
        cfg.intConfig = IntConfig::FIFO_FULL;
        cfg.conversionTime = ConversionTime::MS_1;
        cfg.intPin = 4;
        cfg.gpioRead = fakeGpioRead;
        cfg.gpioUser = &bus;
        bus.gpioLevel = false;
        if (path == 0) {
          TEST_ASSERT_TRUE(dev.bind(cfg).ok());
          TEST_ASSERT_TRUE(dev.startAttach().inProgress());
        } else {
          TEST_ASSERT_TRUE(dev.begin(cfg).ok());
          TEST_ASSERT_TRUE((path == 1 ? dev.startConfigureMeasurement(Range::RANGE_1,
              ConversionTime::MS_1, Mode::CONTINUOUS) : dev.startResetAndReapply()).inProgress());
        }
        for (int i = 0; i < 5 && dev.pollBusy(); ++i) dev.poll(0, budget);
        TEST_ASSERT_TRUE(dev.lastPollStatus().ok());
        const uint32_t written = bus.nowMs;
        seedSample(bus, 0, 0, 0x12345, 1);
        TEST_ASSERT_EQUAL_HEX8(0x0A, bus.writeFirstBytes[bus.writeCalls - 1]);
        if (cached) {
          Flags flags;
          TEST_ASSERT_TRUE(dev.readFlags(flags).ok() && flags.conversionReady);
        }
        TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
        const uint32_t before = bus.readCalls;
        bus.nowMs = written + 4;
        TEST_ASSERT_TRUE(dev.poll(0, budget).inProgress());
        TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls);
        TEST_ASSERT_EQUAL_UINT32(written, dev._conversionStartMs);
        bus.nowMs = written + 5;
        if (!cached && budget == 1) TEST_ASSERT_TRUE(dev.poll(0, 1).inProgress());
        TEST_ASSERT_TRUE(dev.poll(0, budget).ok());
        TEST_ASSERT_TRUE(bus.blockStartMs >= written + 5);
        TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.sampleTimestampMs());
        TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev._conversionStartMs);
      }
    }
  }
}

void test_drv005_retry_and_sample_times_follow_transfers() {
  for (bool job : {false, true}) {
    FakeBus bus;
    bus.autoCompleteConversions = false;
    bus.transferMs = 3;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev._conversionStartMs);
    if (job) TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
    bus.nowMs += 101;
    Sample sample;
    const auto read = [&]() { return job ? dev.poll(0, 2) : dev.readSample(sample); };
    TEST_ASSERT_TRUE(read().is(job ? Err::IN_PROGRESS : Err::MEASUREMENT_NOT_READY));
    const uint32_t reads = bus.readCalls;
    bus.nowMs += 5;
    finishShot(bus, 0x2200, 0x0073);
    TEST_ASSERT_TRUE(read().is(job ? Err::IN_PROGRESS : Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    ++bus.nowMs;
    TEST_ASSERT_TRUE(read().ok());
    TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.sampleTimestampMs());
  }
}

void test_drv006_deadline_between_readiness_and_block() {
  for (bool burst : {false, true}) {
    for (uint8_t budget : {2, 1}) {
      for (bool wrap : {false, true}) {
        for (int probe : {0, 1, 2, 3}) {
          FakeBus bus;
          bus.autoCompleteConversions = false;
          OPT4001::OPT4001 dev;
          Config cfg = makeConfig(bus);
          cfg.mode = probe == 2 ? Mode::POWER_DOWN : Mode::CONTINUOUS;
          if (wrap) bus.nowMs = UINT32_MAX - 1100;
          TEST_ASSERT_TRUE(dev.begin(cfg).ok());
          if (probe == 1) {
            bus.nowMs += 100;
            bus.registers[0x0C] = 4;
            bus.registers[0] = 0x0010;
            bus.registers[1] = 0x0010;
            Sample sample;
            TEST_ASSERT_TRUE(dev.readSample(sample).ok());
          }
          if (probe == 2) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
          const uint32_t start = bus.nowMs;
          TEST_ASSERT_TRUE((burst ? dev.startReadBurst() : dev.startReadSample()).inProgress());
          TEST_ASSERT_TRUE(dev.poll(0, 0).inProgress());
          bus.registers[0x0C] = 4;
          bus.registers[0] = 0x0510;
          bus.registers[1] = 0xA026;
          if (probe == 2) bus.registers[0x0A] &= 0xFFCF;
          if (probe == 3) {
            bus.nowMs += 100;
            TEST_ASSERT_TRUE(dev.poll(0, 1).inProgress());
          }
          const uint32_t reads = bus.readCalls;
          bus.transferMs = 2;
          bus.nowMs = start + 1403;
          Status st = dev.poll(0, budget);
          if (probe == 3) {
            TEST_ASSERT_TRUE(st.ok());
            TEST_ASSERT_EQUAL_UINT32(start + 1403, bus.blockStartMs);
            TEST_ASSERT_EQUAL_UINT32(start + 1405, dev.sampleTimestampMs());
          } else {
            if (budget == 1 && st.inProgress()) st = dev.poll(0, 1);
            TEST_ASSERT_TRUE(st.is(Err::TIMEOUT));
            TEST_ASSERT_EQUAL_UINT32(0, bus.blockStartMs);
            TEST_ASSERT_EQUAL_HEX8(probe == 0 ? 0x0C : probe == 1 ? 1 : 0x0A, bus.readRegs[reads]);
          }
          TEST_ASSERT_FALSE(dev.pollBusy());
          TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
        }
      }
    }
  }
}

static void checkUncertainTypedWrite(int path) {
  for (Err fault : {Err::I2C_TIMEOUT, Err::I2C_NACK_ADDR, Err::BUSY}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    if (path == 2) cfg.mode = Mode::CONTINUOUS;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    const uint8_t reg = path == 1 ? 0x0B : 0x0A;
    const uint16_t oldWord = bus.registers[reg];
    const uint16_t word = path == 0 ? 0x0238 : path == 1 ? 0x8001 : 0x3208;
    TEST_ASSERT_NOT_EQUAL(oldWord, word);
    if (fault == Err::I2C_TIMEOUT) bus.timeoutAfterWrite = bus.writeCalls + 1;
    else bus.writeStatus = Status::Error(fault, "not sent", -9);
    const Status st = path == 0 ? dev.writeConfiguration(word) :
                      path == 1 ? dev.writeIntConfiguration(word) : dev.powerDown();
    TEST_ASSERT_TRUE(st.is(fault));
    TEST_ASSERT_TRUE(dev.getConfig().mode == cfg.mode && dev.getConfig().range == cfg.range);
    TEST_ASSERT_TRUE(dev.getConfig().intDirection == cfg.intDirection && dev.getConfig().burstMode);
    TEST_ASSERT_EQUAL(path == 2, dev._conversionStarted);
    if (fault != Err::I2C_TIMEOUT) {
      TEST_ASSERT_EQUAL_HEX16(oldWord, bus.registers[reg]);
      assertHardwareConfigDirty(dev, false);
      TEST_ASSERT_TRUE(dev._hwBurstEnabled);
      continue;
    }
    TEST_ASSERT_EQUAL_HEX16(word, bus.registers[reg]);
    TEST_ASSERT_EQUAL_INT32(-24, st.detail);
    assertHardwareConfigDirty(dev, true);
    assertHardwareConfigDirtyError(dev, st);
    uint16_t id = 0;
    TEST_ASSERT_TRUE(dev.readDeviceId(id).ok());
    bus.writeStatus = Status::Error(Err::I2C_BUS, "later error", -25);
    TEST_ASSERT_TRUE(dev.powerDown().is(Err::I2C_BUS));
    assertHardwareConfigDirty(dev, true);
    assertHardwareConfigDirtyError(dev, st);
    bus.writeStatus = Status::Ok();
    TEST_ASSERT_TRUE(dev.recover().ok());
    TEST_ASSERT_EQUAL_HEX16(oldWord, bus.registers[reg]);
    assertHardwareConfigDirty(dev, false);
    assertHardwareConfigDirtyError(dev, Status::Ok());
  }
}

void test_drv007_typed_writes_keep_first_failure() {
  checkUncertainTypedWrite(0);
  checkUncertainTypedWrite(1);
}

void test_drv008_power_down_keeps_first_failure() {
  checkUncertainTypedWrite(2);
}

void test_drv009_uncertain_trigger_reconciles_before_retrigger() {
  for (bool typed : {false, true}) {
    for (bool typedRetry : {false, true}) {
      for (int delivery : {0, 1, 2, 3}) {
        FakeBus bus;
        bus.ignoreOverlappingTrigger = true;
        bus.autoCompleteConversions = false;
        OPT4001::OPT4001 dev;
        TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
        const Err fault = delivery < 2 ? Err::I2C_TIMEOUT :
                          delivery == 2 ? Err::I2C_NACK_ADDR : Err::BUSY;
        if (delivery == 0) bus.timeoutAfterWrite = bus.writeCalls + 1;
        else bus.writeStatus = Status::Error(fault, "not stored");
        const uint32_t start = bus.nowMs;
        TEST_ASSERT_TRUE((typed ? dev.writeConfiguration(0x3228) : dev.startConversion()).is(fault));
        bus.writeStatus = Status::Ok();
        ++bus.nowMs;
        const uint32_t reads = bus.readCalls, writes = bus.writeCalls;
        const Status st = typedRetry ? dev.writeConfiguration(0x3218) :
                                      dev.startConversion(Mode::ONE_SHOT_FORCED_AUTO);
        TEST_ASSERT_EQUAL_UINT32(reads + (delivery < 2 ? 1 : 0), bus.readCalls);
        if (delivery < 2) TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
        if (delivery != 0) {
          TEST_ASSERT_TRUE(st.inProgress());
          TEST_ASSERT_EQUAL_UINT32(writes + 1, bus.writeCalls);
          TEST_ASSERT_EQUAL_HEX16(0x3218, bus.registers[0x0A]);
          continue;
        }
        TEST_ASSERT_TRUE(st.is(Err::BUSY));
        TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
        TEST_ASSERT_EQUAL_UINT32(start, dev._conversionStartMs);
        TEST_ASSERT_TRUE(dev._pendingMode == Mode::ONE_SHOT);
        TEST_ASSERT_FALSE(dev.conversionReady());
        TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
        bus.nowMs = start + 101;
        finishShot(bus, 0x2200, 0x0073);
        Sample sample;
        TEST_ASSERT_TRUE(dev.readSample(sample).ok());
        TEST_ASSERT_EQUAL_UINT8(7, sample.counter);
      }
    }
  }
}

void test_drv009_unproven_mode_probe_and_read_jobs() {
  for (int path : {0, 1, 2}) {
    for (bool stored : {false, true}) {
      FakeBus bus;
      bus.autoCompleteConversions = false;
      OPT4001::OPT4001 dev;
      TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
      if (stored) bus.timeoutAfterWrite = bus.writeCalls + 1;
      else bus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "not stored");
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::I2C_TIMEOUT));
      bus.writeStatus = Status::Ok();
      bus.readStatus = Status::Error(Err::I2C_BUS, "mode unavailable", -14);
      assertStatusSame(bus.readStatus, dev.writeConfiguration(0x3218));
      TEST_ASSERT_TRUE(dev._conversionStarted);
      bus.readStatus = Status::Ok();
      const uint32_t reads = bus.readCalls;
      bool ready = true;
      if (path == 0) {
        TEST_ASSERT_TRUE(dev.conversionReady(ready).ok());
        TEST_ASSERT_FALSE(ready);
      } else {
        TEST_ASSERT_TRUE((path == 1 ? dev.startReadSample() : dev.startReadBurst()).inProgress());
        TEST_ASSERT_TRUE(dev.poll(0, 2).is(stored ? Err::IN_PROGRESS : Err::MEASUREMENT_NOT_READY));
        TEST_ASSERT_EQUAL(stored, dev.pollBusy());
      }
      TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
      TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
      TEST_ASSERT_EQUAL(stored, dev._conversionStarted);
      TEST_ASSERT_FALSE(dev.hasSample());
      if (!stored) continue;
      bus.nowMs += 101;
      finishShot(bus, 0x2200, 0x0073);
      Sample sample;
      if (path == 0) TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      else TEST_ASSERT_TRUE(dev.poll(0, 2).ok());
      TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
      TEST_ASSERT_EQUAL_UINT8(7, sample.counter);
    }
  }
}

void test_drv009_possible_configuration_change_is_not_completion() {
  for (int path : {0, 1, 2, 3, 4}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    bus.autoCompleteConversions = false;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    if (path < 4) bus.timeoutAfterWrite = bus.writeCalls + (path == 1 ? 4 : 1);
    const Status st = path == 0 ? dev.powerDown() : path == 1 ? dev.setRange(Range::RANGE_1) :
                      path == 2 ? dev.writeConfiguration(0x3208) : dev.writeRegister16(0x0A, 0x3208);
    TEST_ASSERT_TRUE(st.is(path == 4 ? Err::OK : Err::I2C_TIMEOUT));
    TEST_ASSERT_EQUAL_HEX16(0, bus.registers[0x0A] & 0x30);
    const uint32_t reads = bus.readCalls;
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
    TEST_ASSERT_FALSE(dev._conversionStarted || dev._conversionReady || dev.hasSample());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  }
}

void test_drv010_initial_low_write_has_no_replay_baseline() {
  for (bool attach : {false, true}) {
    for (bool delivered : {true, false}) {
      FakeBus bus;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      cfg.lowThreshold = Threshold{0, 1};
      cfg.highThreshold = Threshold{0, 2};
      bus.timeoutAfterLowStore = delivered;
      if (!delivered) bus.writeStatus = Status::Error(Err::I2C_NACK_ADDR, "address rejected");
      Status st;
      if (attach) {
        TEST_ASSERT_TRUE(dev.bind(cfg).ok());
        TEST_ASSERT_TRUE(dev.startAttach().inProgress());
        st = dev.poll(0, 8);
      } else {
        st = dev.begin(cfg);
      }
      TEST_ASSERT_TRUE(st.is(delivered ? Err::I2C_TIMEOUT : Err::I2C_NACK_ADDR));
      TEST_ASSERT_TRUE(dev.state() == DriverState::UNINIT);
      TEST_ASSERT_EQUAL_HEX16(delivered ? 1 : 0, bus.registers[8]);
      TEST_ASSERT_EQUAL_HEX16(0xBFFF, bus.registers[9]);
      TEST_ASSERT_EQUAL_UINT16(1, dev.getConfig().lowThreshold.result);
      TEST_ASSERT_EQUAL_UINT16(2, dev.getConfig().highThreshold.result);
      assertHardwareConfigDirty(dev, delivered);
      if (delivered) assertHardwareConfigDirtyError(dev, st);
      bus.writeStatus = Status::Ok();
      TEST_ASSERT_TRUE(dev.startAttach().inProgress());
      TEST_ASSERT_TRUE(dev.poll(0, 8).ok());
      TEST_ASSERT_EQUAL_HEX16(2, bus.registers[9]);
      assertHardwareConfigDirty(dev, false);
      bus.timeoutAfterLowStore = true;
      TEST_ASSERT_TRUE(dev.setRange(Range::RANGE_1).is(Err::I2C_TIMEOUT));
      assertHardwareConfigDirty(dev, false);
    }
  }
}

void test_drv011_threshold_exact_float_boundary() {
  for (PackageVariant package : {PackageVariant::SOT_5X3, PackageVariant::PICOSTAR}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.packageVariant = package;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    const float maxLux = dev.thresholdToLux(Threshold{15, 4095});
    TEST_ASSERT_TRUE(maxLux == (package == PackageVariant::SOT_5X3 ? 15028716.0f : 10734797.0f));
    Threshold out;
    TEST_ASSERT_TRUE(dev.luxToThreshold(maxLux, out).ok());
    TEST_ASSERT_EQUAL_UINT8(15, out.exponent);
    TEST_ASSERT_EQUAL_UINT16(4095, out.result);
    TEST_ASSERT_TRUE(dev.luxToThreshold(std::nextafter(maxLux,
        std::numeric_limits<float>::infinity()), out).is(Err::INVALID_PARAM));
  }
}

void test_drv012_old_flags_never_complete_a_pending_shot() {
  for (int path : {0, 1, 2, 3}) {
    for (bool retain : {true, false}) {
      FakeBus bus;
      bus.retainReadyOnConfig = retain;
      OPT4001::OPT4001 dev;
      Config cfg = makeConfig(bus);
      cfg.mode = Mode::CONTINUOUS;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      bus.registers[0] = 0x1200;
      bus.registers[1] = 0x0060;
      bus.nowMs += 100;
      maybeCompleteConversion(bus);
      TEST_ASSERT_EQUAL_HEX16(4, bus.registers[0x0C]);
      bus.autoCompleteConversions = false;
      TEST_ASSERT_TRUE(dev.powerDown().ok());
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      ++bus.nowMs;
      uint16_t raw = 0;
      if (path == 0) {
        Flags flags;
        TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
        raw = flags.raw;
      } else if (path == 1) {
        TEST_ASSERT_TRUE(dev.readFlagsRaw(raw).ok());
      } else if (path == 2) {
        TEST_ASSERT_TRUE(dev.readRegister16(0x0C, raw).ok());
      } else {
        uint8_t bytes[4]{};
        TEST_ASSERT_TRUE(dev.readRegisters(0x0B, bytes, 4).ok());
        raw = bytes[3];
      }
      TEST_ASSERT_EQUAL_HEX16(retain ? 4 : 0, raw);
      TEST_ASSERT_EQUAL_HEX16(0, bus.registers[0x0C]);
      const uint32_t reads = bus.readCalls;
      Sample sample;
      TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
      TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
      bus.nowMs += 100;
      dev.tick(0);
      TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
      TEST_ASSERT_TRUE(dev._conversionStarted && !dev._conversionReady);
      bus.nowMs += 49;
      finishShot(bus, 0x2200, 0x0073);
      dev.tick(0);
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
      TEST_ASSERT_EQUAL_UINT8(7, sample.counter);
    }
  }
}

static void checkRejectedStart(OPT4001::OPT4001& dev, Status st, Err error) {
  TEST_ASSERT_TRUE(st.is(error));
  TEST_ASSERT_FALSE(dev.pollBusy());
  assertStatusSame(st, dev.lastPollStatus());
  assertStatusSame(st, dev.poll(0));
}

void test_drv013_rejected_starts_and_competing_busy() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  checkRejectedStart(dev, dev.startAttach(), Err::NOT_BOUND);
  checkRejectedStart(dev, dev.startResetAndReapply(), Err::NOT_INITIALIZED);
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  checkRejectedStart(dev, dev.startAttach(), Err::BUSY);
  checkRejectedStart(dev, dev.startReadSample(), Err::MEASUREMENT_NOT_READY);
  checkRejectedStart(dev, dev.startConfigureMeasurement(Range::AUTO, ConversionTime::MS_100,
                     Mode::ONE_SHOT), Err::INVALID_PARAM);
  checkRejectedStart(dev, dev.startReadBurst(), Err::MEASUREMENT_NOT_READY);
  TEST_ASSERT_TRUE(dev.powerDown().ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  const Status active = dev.startReadSample();
  TEST_ASSERT_TRUE(active.inProgress());
  TEST_ASSERT_TRUE(dev.startReadBurst().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startResetAndReapply().is(Err::BUSY));
  assertStatusSame(active, dev.lastPollStatus());
  TEST_ASSERT_TRUE(dev.cancelPollJob().is(Err::CANCELLED));
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  const Status attaching = dev.startAttach();
  TEST_ASSERT_TRUE(attaching.inProgress());
  TEST_ASSERT_TRUE(dev.startReadSample().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startReadBurst().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startResetAndReapply().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::AUTO, ConversionTime::MS_100,
                   Mode::CONTINUOUS).is(Err::BUSY));
  assertStatusSame(attaching, dev.lastPollStatus());
}

void test_drv002_int_hint_probes_only_mode() {
  for (int path : {0, 1, 2}) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    Config cfg = makeConfig(bus);
    cfg.intPin = 4;
    cfg.gpioRead = fakeGpioRead;
    cfg.gpioUser = &bus;
    cfg.intConfig = IntConfig::EVERY_CONVERSION;
    bus.gpioLevel = false;
    bus.autoCompleteConversions = false;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    const uint32_t reads = bus.readCalls;
    ++bus.nowMs;
    bus.registers[0x0C] = 4;
    if (path == 0) dev.tick(0);
    if (path == 1) TEST_ASSERT_FALSE(dev.conversionReady());
    if (path == 2) {
      TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
      TEST_ASSERT_TRUE(dev.poll(0, 2).inProgress());
    }
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
    TEST_ASSERT_EQUAL_HEX16(4, bus.registers[0x0C]);
    TEST_ASSERT_TRUE(dev._conversionStarted && !dev._conversionReady);
  }
}

void test_drv009_reconcile_mode_reported_by_sensor() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  bus.autoCompleteConversions = false;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.timeoutAfterWrite = bus.writeCalls + 1;
  TEST_ASSERT_TRUE(dev.writeRegister16(0x0A, 0x3218).is(Err::I2C_TIMEOUT));
  const uint32_t reads = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX8(0x0A, bus.readRegs[reads]);
  TEST_ASSERT_TRUE(dev._pendingMode == Mode::ONE_SHOT_FORCED_AUTO);
  bus.nowMs += 101;
  finishShot(bus, 0x2200, 0x0073);
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT8(7, sample.counter);
}

// ===== Driver rules: time, waits, flags, outputs, constants =====

static constexpr uint32_t DAY_MS = 86400000U;

// A reading up to 60 s older than the start is no time passed. Everything else is.
void test_wait_limits_hold_for_clock_steps_back_and_for_49_days() {
  enum { SHOT, SHOT_JOB, CONTINUOUS, CONTINUOUS_RETRY, FIFO_JOB, KINDS };
  for (int kind = SHOT; kind < KINDS; ++kind) {
    for (uint32_t step : {0U - 1U, 0U - 60000U, 25U * DAY_MS, 35U * DAY_MS, 0U - 60201U}) {
      const bool job = kind == SHOT_JOB || kind == FIFO_JOB;
      const bool shot = kind == SHOT || kind == SHOT_JOB;
      FakeBus bus;
      bus.autoCompleteConversions = false;
      Config cfg = makeConfig(bus);
      if (!shot) cfg.mode = Mode::CONTINUOUS;
      if (kind == FIFO_JOB) cfg.intConfig = IntConfig::FIFO_FULL;
      OPT4001::OPT4001 dev;
      bus.nowMs = 5000000;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      Sample sample;
      if (shot) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      if (job) {
        TEST_ASSERT_TRUE((shot ? dev.startReadSample() : dev.startReadBurst()).inProgress());
        TEST_ASSERT_TRUE(dev.poll(0, 0).inProgress());
      }
      if (kind == CONTINUOUS_RETRY) {
        bus.nowMs += 200;
        TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
      }
      bus.nowMs += step;
      const uint32_t reads = bus.readCalls;
      const Status st = job ? dev.poll(0) : dev.readSample(sample);
      if (step >= 0U - 60000U) {
        TEST_ASSERT_TRUE(st.is(job ? Err::IN_PROGRESS : Err::MEASUREMENT_NOT_READY));
        TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
      } else if (shot || job) {
        TEST_ASSERT_TRUE(st.is(Err::TIMEOUT));
      } else {  // Continuous mode looks again and needs 16 looks for a timeout.
        TEST_ASSERT_TRUE(st.is(Err::MEASUREMENT_NOT_READY));
        TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
      }
    }
  }
}

void test_sample_age_of_an_older_time_is_zero() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  seedSample(bus, 0, 0, 0x12345, 1);
  Sample sample;
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());
  const uint32_t stamp = dev.sampleTimestampMs();
  TEST_ASSERT_EQUAL_UINT32(0, dev.sampleAgeMs(stamp - 1));
  TEST_ASSERT_EQUAL_UINT32(0, dev.sampleAgeMs(stamp - 60000));
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX - 60000U, dev.sampleAgeMs(stamp - 60001));
}

static void stepBackOnce(void* user) {
  FakeBus& bus = *static_cast<FakeBus*>(user);
  bus.nowMs += ++bus.yieldCount == 5 ? 0U - 30U : 1U;
}

void test_blocking_wait_survives_a_clock_step_back() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = stepBackOnce;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  Sample sample;
  TEST_ASSERT_TRUE(dev.readBlocking(sample, 50).is(Err::TIMEOUT));
  TEST_ASSERT_EQUAL_UINT32(81, bus.yieldCount);  // 50 ms, the step and the 30 ms again.
}

static Config makeFifoConfig(FakeBus& bus) {
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.intConfig = IntConfig::FIFO_FULL;
  cfg.conversionTime = ConversionTime::MS_1;
  return cfg;
}

// Four conversions of 1 ms: whole clock steps that cover 4 ms, plus one step.
void test_fifo_gate_lasts_whole_clock_steps_plus_one() {
  const uint32_t cases[][2] = {{1, 5}, {3, 9}, {4, 8}, {10, 20}, {100, 200}};
  for (const auto& c : cases) {
    FakeBus bus;
    bus.nowMs = UINT32_MAX - 3U;
    Config cfg = makeFifoConfig(bus);
    cfg.clockStepMs = c[0];
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
    const uint32_t reads = bus.readCalls;
    bus.nowMs += c[1] - 1U;
    TEST_ASSERT_TRUE(dev.poll(0, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    ++bus.nowMs;
    TEST_ASSERT_TRUE(dev.poll(0, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
  }
  for (uint32_t step : {0U, 101U}) {
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.clockStepMs = step;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.bind(cfg).is(Err::INVALID_CONFIG));
  }
}

// Without a clock hook the time of the poll that wrote is older than the write.
void test_fifo_gate_starts_after_a_direct_int_write() {
  for (bool clock : {false, true}) {
    for (bool cached : {false, true}) {
      FakeBus bus;
      bus.transferMs = 1;
      Config cfg = makeFifoConfig(bus);
      cfg.intConfig = IntConfig::THRESHOLD;
      if (!clock) cfg.nowMs = nullptr;
      OPT4001::OPT4001 dev;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      bus.nowMs += 10;
      dev.tick(bus.nowMs);
      TEST_ASSERT_TRUE(dev.writeIntConfiguration(0x801D).ok());
      const uint32_t written = bus.nowMs;
      bus.registers[0x0C] = 0x0004;
      seedSample(bus, 0, 0, 0x12345, 1);
      if (cached) {
        Flags flags;
        TEST_ASSERT_TRUE(dev.readFlags(flags).ok() && flags.conversionReady);
      }
      TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
      const uint32_t reads = bus.readCalls;
      for (uint32_t ms = cached ? 1 : 0; ms < 5; ++ms) {
        bus.nowMs = written + ms;
        TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2).inProgress());
        TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
      }
      bus.nowMs = written + 6;  // One step later: without a hook the wait starts with the first time.
      TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 2).ok());
    }
  }
}

void test_fifo_gate_without_clock_hook_starts_with_the_next_time() {
  FakeBus bus;
  Config cfg = makeFifoConfig(bus);
  cfg.nowMs = nullptr;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::AUTO, ConversionTime::MS_1,
                                                 Mode::CONTINUOUS).inProgress());
  TEST_ASSERT_TRUE(dev.poll(1000, 4).ok());
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
  const uint32_t reads = bus.readCalls;
  for (uint32_t now : {1012U, 1016U, 900U}) {  // The last one is an older reading.
    TEST_ASSERT_TRUE(dev.poll(now, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  }
  TEST_ASSERT_TRUE(dev.poll(1017, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
}

void test_older_caller_time_starts_no_wait() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  dev.tick(100000);
  dev.tick(99000);  // A second task hands over an older reading.
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  const uint32_t reads = bus.readCalls;
  dev.tick(100100);
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  dev.tick(100101);
  TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
}

void test_one_shot_that_never_ends_reports_timeout_once() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  Sample sample;
  sample.resultReg = 0xCAFE;
  bus.nowMs += 1403;  // 4 * 101 ms + 1000 ms - 1 ms
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  ++bus.nowMs;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
  bus.registers[0x0A] &= 0xFFCF;
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
}

// The task rests for minutes inside the look that still finds a running one-shot.
void test_result_behind_a_slow_look_is_no_timeout() {
  for (bool tick : {false, true}) {
    FakeBus bus;
    bus.autoCompleteConversions = false;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    bus.nowMs += 101;
    bus.transferMs = 100000;
    Sample sample;
    if (tick) dev.tick(0);
    else TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    bus.transferMs = 0;
    seedSample(bus, 0, 0, 0x12345, 1);
    bus.registers[0x0A] &= 0xFFCF;
    bus.nowMs += 10;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  }
}

void test_continuous_mode_without_new_samples_reports_timeout() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.autoCompleteConversions = false;
  Sample sample;
  for (uint8_t counter : {1, 2}) {
    bus.nowMs += 100;
    seedSample(bus, 0, 0, 0x12345, counter);
    bus.registers[0x0C] = 4;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT32(counter, dev.freshSampleCount());
  }
  // One look after a long time can hit the same counter by chance.
  bus.nowMs += 160000;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  seedSample(bus, 0, 0, 0x12345, 3);
  bus.nowMs += 100;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  // No more conversions: 16 looks and the time limit.
  for (int round = 0; round < 2; ++round) {
    for (int look = 1; look < 16; ++look) {
      bus.nowMs += 100;
      TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    }
    bus.nowMs += 100;
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
  }
  seedSample(bus, 0, 0, 0x12345, 4);
  bus.nowMs += 100;
  TEST_ASSERT_TRUE(dev.readSample(sample).ok());
  TEST_ASSERT_EQUAL_UINT32(4, dev.freshSampleCount());

  // Hundreds of looks within the limit. 4 * 2 ms + 1000 ms at 0.6 ms a conversion.
  bus.nowMs += 1000;
  TEST_ASSERT_TRUE(dev.setConversionTime(ConversionTime::US_600).ok());
  bus.nowMs += 240;
  for (int ms = 240; ms < 1008; ++ms, ++bus.nowMs) {
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
  }
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  TEST_ASSERT_EQUAL_UINT32(0, dev.freshSampleCount());
}

void test_tick_waits_after_a_failed_transfer() {
  enum { CONTINUOUS, SHOT, UNPROVEN_SHOT, KINDS };
  for (int kind = CONTINUOUS; kind < KINDS; ++kind) {
    FakeBus bus;
    bus.autoCompleteConversions = false;
    Config cfg = makeConfig(bus);
    if (kind == CONTINUOUS) cfg.mode = Mode::CONTINUOUS;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    if (kind == SHOT) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    if (kind == UNPROVEN_SHOT) {
      bus.timeoutAfterWrite = bus.writeCalls + 1;
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::I2C_TIMEOUT));
    }
    bus.nowMs += 101;
    bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "no answer");
    const uint32_t reads = bus.readCalls;
    for (int i = 0; i < 12; ++i) {  // 100 ms / 16 = 6 ms between two tries.
      dev.tick(0);
      TEST_ASSERT_EQUAL_UINT32(reads + 1 + i / 6, bus.readCalls);
      ++bus.nowMs;
    }
  }
}

// The time that the caller gives is older than the failed transfer.
void test_tick_pause_starts_with_the_next_caller_time() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::CONTINUOUS;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  dev.tick(0);
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "no answer after 10 ms");
  const uint32_t reads = bus.readCalls;
  const struct { uint32_t nowMs, reads; } ticks[] = {{100, 1}, {110, 1}, {115, 1}, {116, 2}, {126, 2}, {132, 3}};
  for (const auto& t : ticks) {
    dev.tick(t.nowMs);
    TEST_ASSERT_EQUAL_UINT32(reads + t.reads, bus.readCalls);
  }
}

void test_read_job_timeout_starts_a_new_wait() {
  FakeBus bus;
  bus.autoCompleteConversions = false;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
  const uint32_t reads = bus.readCalls;
  for (int ms = 0; ms < 260; ms += 10, bus.nowMs += 10) TEST_ASSERT_TRUE(dev.poll(0).inProgress());
  TEST_ASSERT_EQUAL_UINT32(reads + 16, bus.readCalls);  // From 100 ms on.
  bus.nowMs += 1404 - 260;
  TEST_ASSERT_TRUE(dev.poll(0).is(Err::TIMEOUT));
  Sample sample;
  TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
}

// The first readiness check of continuous mode reads FLAGS and so clears it.
void test_flags_cleared_by_a_readiness_check_are_still_reported() {
  enum { NOTHING, RESET, RECOVER, WAYS };
  for (int way = NOTHING; way < WAYS; ++way) {
    const bool reset = way == RESET;
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONTINUOUS;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.nowMs += 100;
    bus.registers[0x0C] = 0x000E;
    seedSample(bus, 0, 0, 0x12345, 1);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    bus.registers[0x0C] = 0x0001;
    uint16_t raw = 0;
    TEST_ASSERT_TRUE(dev.readRegister16(0x0C, raw).ok());
    TEST_ASSERT_EQUAL_HEX16(0x0001, raw);
    if (way == RESET) TEST_ASSERT_TRUE(dev.resetAndReapply().ok());
    if (way == RECOVER) TEST_ASSERT_TRUE(dev.recover().ok());
    Flags flags;
    TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
    TEST_ASSERT_EQUAL_HEX16(reset ? 0x0000 : 0x000A, flags.raw);
    TEST_ASSERT_EQUAL(!reset, flags.overload);
    TEST_ASSERT_EQUAL(!reset, flags.highThreshold);
    TEST_ASSERT_FALSE(flags.lowThreshold || flags.conversionReady);
    TEST_ASSERT_TRUE(dev.readFlagsRaw(raw).ok());
    TEST_ASSERT_EQUAL_HEX16(0, raw);
  }
}

static Status failingReadAfterSomeBytes(uint8_t addr, const uint8_t* tx, size_t txLen, uint8_t* rx,
                                        size_t rxLen, uint32_t timeoutMs, void* user) {
  const Status st = fakeWriteRead(addr, tx, txLen, rx, rxLen, timeoutMs, user);
  if (!st.ok()) memset(rx, 0xEE, rxLen - 1);
  return st;
}

void test_outputs_stay_unchanged_when_a_read_gives_nothing() {
  for (bool burst : {false, true}) {
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONTINUOUS;
    cfg.burstMode = burst;
    cfg.i2cWriteRead = failingReadAfterSomeBytes;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    seedSample(bus, 0, 0, 0x12345, 1);
    bus.nowMs += 100;
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    bus.autoCompleteConversions = false;

    // The ready flag is still set, but the frame is the one that was read already.
    BurstFrame frame;
    sample.resultReg = frame.newest.resultReg = frame.fifo2.resultReg = 0xCAFE;
    Flags flags;
    bus.registers[0x0C] = 4;
    TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    bus.registers[0x0C] = 4;
    TEST_ASSERT_TRUE(dev.readFlags(flags).ok());
    TEST_ASSERT_TRUE(dev.readBurst(frame).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
    TEST_ASSERT_EQUAL_HEX16(0xCAFE, frame.newest.resultReg);
    TEST_ASSERT_EQUAL_HEX16(0xCAFE, frame.fifo2.resultReg);

    uint8_t block[26];
    memset(block, 0xA5, sizeof(block));
    bus.readStatus = Status::Error(Err::I2C_BUS, "broken block");
    TEST_ASSERT_TRUE(dev.readRegisters(0, block, 26).is(Err::I2C_BUS));
    TEST_ASSERT_EACH_EQUAL_HEX8(0xA5, block, sizeof(block));
    bus.readStatus = Status::Ok();
    TEST_ASSERT_TRUE(dev.readRegisters(8, block, 5).ok());
    const uint8_t expected[] = {0x00, 0x00, 0xBF, 0xFF, 0x32, 0xA5};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, block, 6);
  }
}

static uint32_t g_failReadCall = 0;
static Status failOneRead(uint8_t addr, const uint8_t* tx, size_t txLen, uint8_t* rx,
                          size_t rxLen, uint32_t timeoutMs, void* user) {
  const Status st = fakeWriteRead(addr, tx, txLen, rx, rxLen, timeoutMs, user);
  return static_cast<FakeBus*>(user)->readCalls == g_failReadCall
             ? Status::Error(Err::I2C_BUS, "one broken read") : st;
}

void test_half_read_register_block_leaves_the_buffer_alone() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.burstMode = false;
  cfg.i2cWriteRead = failOneRead;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  uint8_t block[4] = {0xA5, 0xA5, 0xA5, 0xA5};
  g_failReadCall = bus.readCalls + 2;
  TEST_ASSERT_TRUE(dev.readRegisters(9, block, 4).is(Err::I2C_BUS));
  TEST_ASSERT_EACH_EQUAL_HEX8(0xA5, block, 4);
  Threshold low{1, 2}, high{3, 4};
  g_failReadCall = bus.readCalls + 2;
  TEST_ASSERT_TRUE(dev.getThresholds(low, high).is(Err::I2C_BUS));
  TEST_ASSERT_EQUAL_UINT16(2, low.result);
  TEST_ASSERT_EQUAL_UINT16(4, high.result);
}

void test_transfer_error_ends_a_read_job() {
  for (uint32_t transfer : {1U, 2U}) {
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.i2cWriteRead = failOneRead;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
    bus.nowMs += 101;
    g_failReadCall = bus.readCalls + transfer;
    TEST_ASSERT_TRUE(dev.poll(0, 255).is(Err::I2C_BUS));
    TEST_ASSERT_FALSE(dev.pollBusy());
    TEST_ASSERT_TRUE(dev.startReadSample().inProgress());  // The result still waits.
  }
}

void test_get_thresholds_does_not_replace_the_desired_ones() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.lowThreshold = Threshold{1, 0x111};
  cfg.highThreshold = Threshold{2, 0x222};
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.registers[8] = 0x0000;  // The sensor lost them.
  bus.registers[9] = 0xBFFF;
  Threshold low, high;
  TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
  TEST_ASSERT_EQUAL_UINT16(0x000, low.result);
  TEST_ASSERT_EQUAL_UINT16(0xFFF, high.result);
  TEST_ASSERT_EQUAL_UINT8(11, high.exponent);
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_HEX16(0x1111, bus.registers[8]);
  TEST_ASSERT_EQUAL_HEX16(0x2222, bus.registers[9]);
}

void test_failed_setters_keep_the_old_settings() {
  for (int setter = 0; setter < 12; ++setter) {
    FakeBus bus;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    SettingsSnapshot before, after;
    TEST_ASSERT_TRUE(dev.getSettings(before).ok());
    bus.writeStatus = Status::Error(Err::I2C_NACK_ADDR, "absent");
    Status st;
    if (setter == 0) st = dev.setRange(Range::RANGE_3);
    if (setter == 1) st = dev.setConversionTime(ConversionTime::MS_25);
    if (setter == 2) st = dev.setMode(Mode::CONTINUOUS);
    if (setter == 3) st = dev.setQuickWake(true);
    if (setter == 4) st = dev.setInterruptLatch(InterruptLatch::TRANSPARENT);
    if (setter == 5) st = dev.setInterruptPolarity(InterruptPolarity::ACTIVE_HIGH);
    if (setter == 6) st = dev.setFaultCount(FaultCount::FAULTS_4);
    if (setter == 7) st = dev.setIntDirection(IntDirection::PIN_INPUT);
    if (setter == 8) st = dev.setIntConfig(IntConfig::FIFO_FULL);
    if (setter == 9) st = dev.setBurstMode(false);
    if (setter == 10) st = dev.setThresholds(Threshold{1, 2}, Threshold{3, 4});
    if (setter == 11) {
      st = dev.configureMeasurement(Range::RANGE_3, ConversionTime::MS_25, Mode::CONTINUOUS, true);
    }
    TEST_ASSERT_TRUE(st.is(Err::I2C_NACK_ADDR));
    TEST_ASSERT_TRUE(dev.getSettings(after).ok());
    TEST_ASSERT_TRUE(before.range == after.range && before.mode == after.mode);
    TEST_ASSERT_TRUE(before.conversionTime == after.conversionTime);
    TEST_ASSERT_TRUE(before.quickWake == after.quickWake && before.burstMode == after.burstMode);
    TEST_ASSERT_TRUE(before.interruptLatch == after.interruptLatch);
    TEST_ASSERT_TRUE(before.interruptPolarity == after.interruptPolarity);
    TEST_ASSERT_TRUE(before.faultCount == after.faultCount);
    TEST_ASSERT_TRUE(before.intDirection == after.intDirection);
    TEST_ASSERT_TRUE(before.intConfig == after.intConfig);
    TEST_ASSERT_TRUE(before.lowThreshold.result == after.lowThreshold.result &&
                     before.highThreshold.result == after.highThreshold.result);
  }
}

void test_two_sensors_do_not_influence_each_other() {
  FakeBus deadBus, goodBus;
  Config deadCfg = makeConfig(deadBus), goodCfg = makeConfig(goodBus);
  deadCfg.range = Range::RANGE_2;
  goodCfg.mode = Mode::CONTINUOUS;
  OPT4001::OPT4001 dead, good;
  TEST_ASSERT_TRUE(dead.begin(deadCfg).ok());
  TEST_ASSERT_TRUE(good.begin(goodCfg).ok());
  deadBus.readStatus = deadBus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "dead");
  Sample sample;
  for (uint8_t i = 1; i <= 5; ++i) {
    TEST_ASSERT_TRUE(dead.startConversion().is(Err::I2C_TIMEOUT));
    goodBus.nowMs += 100;
    seedSample(goodBus, 0, 0, 0x12345, i);
    TEST_ASSERT_TRUE(good.readSample(sample).ok());
    TEST_ASSERT_EQUAL_UINT8(i, sample.counter);
  }
  TEST_ASSERT_TRUE(dead.state() == DriverState::OFFLINE && good.state() == DriverState::READY);
  TEST_ASSERT_EQUAL_UINT32(0, good.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(5, good.freshSampleCount());
  TEST_ASSERT_EQUAL_UINT32(0, dead.freshSampleCount());
  TEST_ASSERT_FALSE(dead.hasSample());
  TEST_ASSERT_TRUE(dead.getRange() == Range::RANGE_2 && good.getRange() == Range::AUTO);
}

void test_lux_units_have_literal_values() {
  // Mantissa 1000000, exponent 4: 16000000 codes. 7.2 and 8.6.1: 437.5 and 312.5 ulx a code.
  for (PackageVariant package : {PackageVariant::SOT_5X3, PackageVariant::PICOSTAR}) {
    const bool sot = package == PackageVariant::SOT_5X3;
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.packageVariant = package;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    uint64_t microLux = 0;
    uint32_t milliLux = 0;
    float lux = 0;
    const uint32_t mantissa[] = {1000000, 1000000, 1000000, 0x1235, 0x1235};
    const uint8_t exponent[] = {4, 4, 4, 0, 0};
    for (uint8_t i = 0; i < 5; ++i) {
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      seedSample(bus, 0, exponent[i], mantissa[i], static_cast<uint8_t>(i + 1));
      if (i == 0) TEST_ASSERT_TRUE(dev.readMicroLux(microLux).ok());
      if (i == 1) TEST_ASSERT_TRUE(dev.readMilliLux(milliLux).ok());
      if (i == 2) TEST_ASSERT_TRUE(dev.readLux(lux).ok());
      if (i == 2) {
        TEST_ASSERT_TRUE(microLux == (sot ? 7000000000ULL : 5000000000ULL));
        TEST_ASSERT_EQUAL_UINT32(sot ? 7000000U : 5000000U, milliLux);
        TEST_ASSERT_EQUAL_FLOAT(sot ? 7000.0f : 5000.0f, lux);
      }
      if (i == 3) TEST_ASSERT_TRUE(dev.readMilliLux(milliLux).ok());
      if (i == 4) TEST_ASSERT_TRUE(dev.readMicroLux(microLux).ok());
    }
    // 4661 codes: 2039187.5 ulx and 1456562.5 ulx, rounded to the next unit.
    TEST_ASSERT_TRUE(microLux == (sot ? 2039188ULL : 1456563ULL));
    TEST_ASSERT_EQUAL_UINT32(sot ? 2039U : 1457U, milliLux);
  }
}

#define CONSTANT(name, value, place) TEST_ASSERT_EQUAL_HEX32_MESSAGE(value, cmd::name, #name " " place)

// Literal numbers of TI SBOS993A, not taken from the driver.
void test_command_table_matches_the_data_sheet() {
  CONSTANT(I2C_ADDR_GND, 0x44U, "8.5.1.1");
  CONSTANT(I2C_ADDR_DEFAULT, 0x45U, "8.5.1.1");
  CONSTANT(I2C_ADDR_SDA, 0x46U, "8.5.1.1");
  CONSTANT(REG_RESULT, 0x00U, "8.6.1.1");
  CONSTANT(REG_RESULT_LSB_CRC, 0x01U, "8.6.1.2");
  CONSTANT(REG_FIFO0_MSB, 0x02U, "8.6.1.3");
  CONSTANT(REG_FIFO0_LSB_CRC, 0x03U, "8.6.1.4");
  CONSTANT(REG_FIFO1_MSB, 0x04U, "8.6.1.5");
  CONSTANT(REG_FIFO1_LSB_CRC, 0x05U, "8.6.1.6");
  CONSTANT(REG_FIFO2_MSB, 0x06U, "8.6.1.7");
  CONSTANT(REG_FIFO2_LSB_CRC, 0x07U, "8.6.1.8");
  CONSTANT(REG_THRESHOLD_L, 0x08U, "8.6.1.9");
  CONSTANT(REG_THRESHOLD_H, 0x09U, "8.6.1.10");
  CONSTANT(REG_CONFIGURATION, 0x0AU, "8.6.1.11");
  CONSTANT(REG_INT_CONFIGURATION, 0x0BU, "8.6.1.12");
  CONSTANT(REG_FLAGS, 0x0CU, "8.6.1.13");
  CONSTANT(REG_DEVICE_ID, 0x11U, "8.6.1.14");
  CONSTANT(RESULT_RESET, 0x0000U, "8.6.1.1");
  CONSTANT(RESULT_LSB_CRC_RESET, 0x0000U, "8.6.1.2");
  CONSTANT(THRESHOLD_L_RESET, 0x0000U, "8.6.1.9");
  CONSTANT(THRESHOLD_H_RESET, 0xBFFFU, "8.6.1.10");
  CONSTANT(CONFIGURATION_RESET, 0x3208U, "8.6.1.11");
  CONSTANT(INT_CONFIGURATION_RESET, 0x8011U, "8.6.1.12");
  CONSTANT(FLAGS_RESET, 0x0000U, "8.6.1.13");
  CONSTANT(DEVICE_ID_RESET, 0x0121U, "8.6.1.14");
  CONSTANT(MASK_EXPONENT, 0xF000U, "8.6.1.1");
  CONSTANT(MASK_RESULT_MSB, 0x0FFFU, "8.6.1.1");
  CONSTANT(MASK_RESULT_LSB, 0xFF00U, "8.6.1.2");
  CONSTANT(MASK_COUNTER, 0x00F0U, "8.6.1.2");
  CONSTANT(MASK_CRC, 0x000FU, "8.6.1.2");
  CONSTANT(BIT_EXPONENT, 12U, "8.6.1.1");
  CONSTANT(BIT_RESULT_LSB, 8U, "8.6.1.2");
  CONSTANT(BIT_COUNTER, 4U, "8.6.1.2");
  CONSTANT(BIT_CRC, 0U, "8.6.1.2");
  CONSTANT(MASK_THRESHOLD_EXPONENT, 0xF000U, "8.6.1.9");
  CONSTANT(MASK_THRESHOLD_RESULT, 0x0FFFU, "8.6.1.9");
  CONSTANT(BIT_THRESHOLD_EXPONENT, 12U, "8.6.1.9");
  CONSTANT(THRESHOLD_EXPONENT_MAX, 15U, "8.6.1.9");
  CONSTANT(THRESHOLD_RESULT_MAX, 4095U, "8.6.1.9");
  CONSTANT(MASK_QWAKE, 0x8000U, "8.6.1.11");
  CONSTANT(MASK_CONFIGURATION_RESERVED, 0x4000U, "8.6.1.11");
  CONSTANT(MASK_RANGE, 0x3C00U, "8.6.1.11");
  CONSTANT(MASK_CONVERSION_TIME, 0x03C0U, "8.6.1.11");
  CONSTANT(MASK_MODE, 0x0030U, "8.6.1.11");
  CONSTANT(MASK_LATCH, 0x0008U, "8.6.1.11");
  CONSTANT(MASK_INT_POL, 0x0004U, "8.6.1.11");
  CONSTANT(MASK_FAULT_COUNT, 0x0003U, "8.6.1.11");
  CONSTANT(BIT_QWAKE, 15U, "8.6.1.11");
  CONSTANT(BIT_RANGE, 10U, "8.6.1.11");
  CONSTANT(BIT_CONVERSION_TIME, 6U, "8.6.1.11");
  CONSTANT(BIT_MODE, 4U, "8.6.1.11");
  CONSTANT(BIT_LATCH, 3U, "8.6.1.11");
  CONSTANT(BIT_INT_POL, 2U, "8.6.1.11");
  CONSTANT(BIT_FAULT_COUNT, 0U, "8.6.1.11");
  CONSTANT(MASK_INTCFG_FIXED, 0xFFE0U, "8.6.1.12");
  CONSTANT(INTCFG_FIXED_BITS, 0x8000U, "8.6.1.12");
  CONSTANT(MASK_INT_DIR, 0x0010U, "8.6.1.12");
  CONSTANT(MASK_INT_CFG, 0x000CU, "8.6.1.12");
  CONSTANT(MASK_INTCFG_RESERVED, 0x0002U, "8.6.1.12");
  CONSTANT(MASK_I2C_BURST, 0x0001U, "8.6.1.12");
  CONSTANT(BIT_INT_DIR, 4U, "8.6.1.12");
  CONSTANT(BIT_INT_CFG, 2U, "8.6.1.12");
  CONSTANT(BIT_I2C_BURST, 0U, "8.6.1.12");
  CONSTANT(MASK_FLAGS_RESERVED, 0xFFF0U, "8.6.1.13");
  CONSTANT(MASK_OVERLOAD_FLAG, 0x0008U, "8.6.1.13");
  CONSTANT(MASK_CONVERSION_READY_FLAG, 0x0004U, "8.6.1.13");
  CONSTANT(MASK_FLAG_H, 0x0002U, "8.6.1.13");
  CONSTANT(MASK_FLAG_L, 0x0001U, "8.6.1.13");
  CONSTANT(MASK_DEVICE_ID_RESERVED, 0xC000U, "8.6.1.14");
  CONSTANT(MASK_DIDL, 0x3000U, "8.6.1.14");
  CONSTANT(MASK_DIDH, 0x0FFFU, "8.6.1.14");
  CONSTANT(BIT_DIDL, 12U, "8.6.1.14");
  CONSTANT(DIDL_EXPECTED, 0U, "8.6.1.14");
  CONSTANT(DIDH_EXPECTED, 0x121U, "8.6.1.14");
  CONSTANT(ONE_SHOT_STANDBY_US, 500U, "8.4.1");
  CONSTANT(FORCED_AUTO_RANGE_EXTRA_US, 500U, "8.4.1");
  CONSTANT(MICRO_LUX_NUMERATOR_PICOSTAR, 3125U, "8.4.5");
  CONSTANT(MICRO_LUX_NUMERATOR_SOT_5X3, 4375U, "8.4.5");
  CONSTANT(GENERAL_CALL_ADDRESS, 0x00U, "8.5.2.3");
  CONSTANT(GENERAL_CALL_RESET, 0x06U, "8.5.2.3");
  CONSTANT(ALERT_RESPONSE_ADDRESS, 0x0CU, "8.5.2.4");
  CONSTANT(SAMPLE_COUNT_MODULO, 16U, "8.3.3.1");
  CONSTANT(SAMPLE_SLOT_COUNT, 4U, "8.3.4");
  CONSTANT(BUS_TIMEOUT_MS, 28U, "8.5.1");

  TEST_ASSERT_TRUE(cmd::LUX_LSB_PICOSTAR == 0.0003125f && cmd::LUX_LSB_SOT_5X3 == 0.0004375f);
  // Table 8-4: conversion time of each code. Tables 8-5 and 8-6: effective bits. Table 8-3: ranges.
  const uint32_t timeUs[] = {600, 1000, 1800, 3400, 6500, 12700,
                             25000, 50000, 100000, 200000, 400000, 800000};
  const uint32_t timeMs[] = {1, 1, 2, 4, 7, 13, 25, 50, 100, 200, 400, 800};
  TEST_ASSERT_EQUAL_UINT32_ARRAY(timeUs, cmd::CONVERSION_TIME_US, 12);
  TEST_ASSERT_EQUAL_UINT32_ARRAY(timeMs, cmd::CONVERSION_TIME_MS_CEIL, 12);
  for (uint8_t i = 0; i < 12; ++i) TEST_ASSERT_EQUAL_UINT8(9 + i, cmd::CONVERSION_EFFECTIVE_BITS[i]);
  const float pico[] = {328, 655, 1311, 2621, 5243, 10486, 20972, 41943, 83886};
  const float sot[] = {459, 918, 1835, 3670, 7340, 14680, 29360, 58720, 117441};
  TEST_ASSERT_EQUAL_FLOAT_ARRAY(pico, cmd::RANGE_FULL_SCALE_LUX_PICOSTAR, 9);
  TEST_ASSERT_EQUAL_FLOAT_ARRAY(sot, cmd::RANGE_FULL_SCALE_LUX_SOT_5X3, 9);
  TEST_ASSERT_EQUAL_UINT8(2, static_cast<uint8_t>(FaultCount::FAULTS_4));
  TEST_ASSERT_EQUAL_UINT8(3, static_cast<uint8_t>(FaultCount::FAULTS_8));
  TEST_ASSERT_EQUAL_UINT8(3, static_cast<uint8_t>(IntConfig::FIFO_FULL));
  TEST_ASSERT_EQUAL_UINT8(12, static_cast<uint8_t>(Range::AUTO));
}

// ===== Lost sensor state, restart check, SMBus alert response =====

enum class ReadPath { SAMPLE, LATEST, SLOT, BURST, SAMPLE_JOB, BURST_JOB, COUNT };

static Status readByPath(OPT4001::OPT4001& dev, ReadPath path, Sample& out) {
  BurstFrame frame;
  Status st;
  switch (path) {
    case ReadPath::SAMPLE: return dev.readSample(out);
    case ReadPath::LATEST: return dev.readLatestSample(out);
    case ReadPath::SLOT: return dev.readSampleSlot(0, out);
    case ReadPath::BURST:
      st = dev.readBurst(frame);
      if (st.ok()) out = frame.newest;
      return st;
    default: break;
  }
  st = path == ReadPath::SAMPLE_JOB ? dev.startReadSample() : dev.startReadBurst();
  if (st.inProgress()) st = dev.poll(0, 255);
  if (!st.ok()) return st;
  if (path == ReadPath::SAMPLE_JOB) return dev.getLastSample(out);
  st = dev.getLastBurst(frame);
  out = frame.newest;
  return st;
}

// Every call that needs the settings is refused without a transfer.
static void checkStateIsLost(OPT4001::OPT4001& dev, FakeBus& bus) {
  const uint32_t transfers = bus.readCalls + bus.writeCalls;
  Sample sample;
  sample.resultReg = 0xCAFE;
  for (int path = 0; path < static_cast<int>(ReadPath::COUNT); ++path) {
    TEST_ASSERT_TRUE(readByPath(dev, static_cast<ReadPath>(path), sample).is(Err::CONFIG_UNKNOWN));
  }
  TEST_ASSERT_TRUE(dev.readSampleSlot(3, sample).is(Err::CONFIG_UNKNOWN));
  for (uint32_t timeoutMs : {0, 10}) {
    TEST_ASSERT_TRUE(dev.readBlocking(sample, timeoutMs).is(Err::CONFIG_UNKNOWN));
  }
  TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
  bool ready = true;
  TEST_ASSERT_TRUE(dev.conversionReady(ready).is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_TRUE(dev.writeConfiguration(0x3228).is(Err::CONFIG_UNKNOWN));
  dev.tick(bus.nowMs);
  TEST_ASSERT_EQUAL_UINT32(transfers, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_FALSE(dev.hasSample());
}

void test_invalidate_device_state_refuses_until_a_full_apply() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.invalidateDeviceState().is(Err::NOT_INITIALIZED));
  for (Mode mode : {Mode::POWER_DOWN, Mode::CONTINUOUS}) {
    for (int way = 0; way < 6; ++way) {
      bus = FakeBus();
      Config cfg = makeConfig(bus);
      cfg.mode = mode;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      if (mode == Mode::POWER_DOWN) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      seedSample(bus, 0, 0, 0x12345, 5);
      TEST_ASSERT_TRUE(dev.startReadSample().inProgress());
      TEST_ASSERT_TRUE(dev.invalidateDeviceState().is(Err::BUSY));
      TEST_ASSERT_TRUE(dev.poll(0, 255).ok());
      assertHardwareConfigDirty(dev, false);

      const uint32_t transfers = bus.readCalls + bus.writeCalls;
      TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
      TEST_ASSERT_EQUAL_UINT32(transfers, bus.readCalls + bus.writeCalls);
      TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().is(Err::CONFIG_UNKNOWN));
      TEST_ASSERT_TRUE(dev.getMode() == mode);
      checkStateIsLost(dev, bus);

      // These prove nothing about the other registers and stay open.
      const Threshold low{1, 2}, high{3, 4};
      TEST_ASSERT_TRUE(dev.setThresholds(low, high).ok());
      TEST_ASSERT_TRUE(dev.writeConfiguration(mode == Mode::CONTINUOUS ? 0x3238 : 0x3208).ok());
      uint16_t raw = 0;
      // Without trust in the burst bit every register has its own transfer.
      const uint32_t reads = bus.readCalls;
      uint8_t block[4];
      TEST_ASSERT_TRUE(dev.readRegisters(0x08, block, 4).ok());
      TEST_ASSERT_EQUAL_UINT32(reads + 2, bus.readCalls);
      TEST_ASSERT_TRUE(dev.probe().ok() && dev.readIntConfiguration(raw).ok());
      bus.registers[0x0C] = 4;
      TEST_ASSERT_TRUE(dev.readFlagsRaw(raw).ok());
      SettingsSnapshot snapshot;
      TEST_ASSERT_TRUE(dev.getSettings(snapshot).ok());
      TEST_ASSERT_FALSE(snapshot.conversionReady);
      bus.nowMs += 101;
      checkStateIsLost(dev, bus);

      Status st;
      if (way == 0) st = dev.recover();
      if (way == 1) st = dev.resetAndReapply();
      if (way == 2) st = dev.setMode(mode);
      if (way == 3) st = dev.configureMeasurement(Range::AUTO, ConversionTime::MS_100, mode);
      if (way == 4) {
        TEST_ASSERT_TRUE(dev.startConfigureMeasurement(Range::AUTO, ConversionTime::MS_100, mode)
                             .inProgress());
        st = dev.poll(0, 255);
      }
      if (way == 5) {
        TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
        st = dev.poll(0, 255);
      }
      TEST_ASSERT_TRUE(st.ok());
      assertHardwareConfigDirty(dev, false);
      TEST_ASSERT_EQUAL_HEX16(0x1002, bus.registers[8]);
      // The sensor can have restarted: the old counter value counts as new.
      if (mode == Mode::POWER_DOWN) TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 101;
      seedSample(bus, 0, 0, 0x12345, 5);
      Sample sample;
      TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    }
  }
  TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
  TEST_ASSERT_TRUE(dev.powerDown().ok());
  checkStateIsLost(dev, bus);
}

// The sensor never got the trigger and goes on measuring.
void test_lost_one_shot_write_leaves_continuous_mode_readable() {
  for (ReadPath path : {ReadPath::SAMPLE, ReadPath::SAMPLE_JOB}) {
    FakeBus bus;
    bus.autoCompleteConversions = false;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONTINUOUS;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "not delivered");
    TEST_ASSERT_TRUE(dev.writeConfiguration(0x3228).is(Err::I2C_TIMEOUT));
    bus.writeStatus = Status::Ok();
    Sample sample;
    for (uint8_t counter : {1, 2, 3}) {
      bus.nowMs += 100;
      seedSample(bus, 0, 0, 0x12345, counter);
      bus.registers[0x0C] = 4;
      Status st = readByPath(dev, path, sample);
      if (counter == 1) {  // This look finds out which mode the sensor is in.
        TEST_ASSERT_TRUE(st.is(Err::MEASUREMENT_NOT_READY) || st.inProgress());
        bus.nowMs += 6;
        st = path == ReadPath::SAMPLE ? dev.readSample(sample) : dev.poll(0, 255);
        if (path == ReadPath::SAMPLE_JOB) TEST_ASSERT_TRUE(dev.getLastSample(sample).ok());
      }
      TEST_ASSERT_TRUE(st.ok());
      TEST_ASSERT_EQUAL_UINT8(counter, sample.counter);
    }
    // No more samples: the limit still works.
    for (int look = 1; look < 16; ++look) {
      bus.nowMs += 100;
      TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::MEASUREMENT_NOT_READY));
    }
    bus.nowMs += 100;
    TEST_ASSERT_TRUE(dev.readSample(sample).is(Err::TIMEOUT));
  }
}

void test_invalidate_during_an_attach_is_busy() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.bind(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startAttach().inProgress());
  AlertResponse answer;
  TEST_ASSERT_TRUE(dev.invalidateDeviceState().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.readAlertResponse(answer).is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.lastPollStatus().inProgress());
  TEST_ASSERT_EQUAL_UINT32(0, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.poll(0, 255).ok());
}

// One setting that differs ends the trust in all of them (D11).
void test_readback_that_differs_ends_the_trust() {
  const struct { uint8_t reg; uint16_t own, other; } rows[] = {
      {0x08, 0x0000, 0x0001}, {0x09, 0xBFFF, 0xBFFE}, {0x0A, 0x3208, 0x3209},
      {0x0A, 0x3208, 0x3238}, {0x0B, 0x8011, 0x8010}, {0x0B, 0x8011, 0x8001}};
  for (const auto& row : rows) {
    for (int path = 0; path < 3; ++path) {
      FakeBus bus;
      OPT4001::OPT4001 dev;
      TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
      for (bool changed : {false, true}) {
        TEST_ASSERT_EQUAL_HEX16(row.own, bus.registers[row.reg]);
        if (changed) bus.registers[row.reg] = row.other;
        const uint16_t expected = changed ? row.other : row.own;
        uint16_t value = 0;
        if (path == 0) TEST_ASSERT_TRUE(dev.readRegister16(row.reg, value).ok());
        if (path == 1) {
          if (row.reg == 0x0A) TEST_ASSERT_TRUE(dev.readConfiguration(value).ok());
          if (row.reg == 0x0B) TEST_ASSERT_TRUE(dev.readIntConfiguration(value).ok());
          Threshold low, high;
          if (row.reg < 0x0A) {
            TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
            value = packThresholdForTest(row.reg == 8 ? low : high);
          }
        }
        if (path == 2) {
          uint8_t block[26] = {};
          TEST_ASSERT_TRUE(dev.readRegisters(0, block, sizeof(block)).ok());
          value = static_cast<uint16_t>((block[2 * row.reg] << 8) | block[2 * row.reg + 1]);
        }
        TEST_ASSERT_EQUAL_HEX16(expected, value);
        assertHardwareConfigDirty(dev, changed);
      }
      TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().is(Err::CONFIG_UNKNOWN));
      TEST_ASSERT_EQUAL_INT32(row.reg, dev.hardwareConfigDirtyError().detail);
      checkStateIsLost(dev, bus);
      TEST_ASSERT_TRUE(dev.recover().ok());
      TEST_ASSERT_EQUAL_HEX16(row.own, bus.registers[row.reg]);
      assertHardwareConfigDirty(dev, false);
    }
  }
}

void test_running_one_shot_and_raw_writes_are_no_restart() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  uint16_t value = 0;
  for (Mode mode : {Mode::ONE_SHOT, Mode::ONE_SHOT_FORCED_AUTO}) {
    TEST_ASSERT_TRUE(dev.startConversion(mode).inProgress());
    TEST_ASSERT_TRUE(dev.readConfiguration(value).ok());
    TEST_ASSERT_EQUAL_HEX16(mode == Mode::ONE_SHOT ? 0x3228 : 0x3218, value);
    assertHardwareConfigDirty(dev, false);
    bus.nowMs += 102;
    TEST_ASSERT_TRUE(dev.conversionReady());
  }
  // The application changed the register itself: reads go on.
  TEST_ASSERT_TRUE(dev.writeRegister16(0x08, 0x1234).ok());
  TEST_ASSERT_TRUE(dev.readRegister16(0x08, value).ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());
  Sample sample;
  TEST_ASSERT_TRUE(dev.readLatestSample(sample).ok());

  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.readConfiguration(value).ok());
  assertHardwareConfigDirty(dev, false);
  bus.registers[0x0A] = 0x3208;  // Back in power-down.
  TEST_ASSERT_TRUE(dev.readConfiguration(value).ok());
  checkStateIsLost(dev, bus);
}

// Two zero words come from darkness or from a restarted sensor.
void test_zero_result_is_checked_for_a_restart() {
  for (int path = 0; path < static_cast<int>(ReadPath::COUNT); ++path) {
    for (bool burst : {false, true}) {
      if (!burst && path >= static_cast<int>(ReadPath::SAMPLE_JOB)) continue;
      // The setting that differs from its reset value, as the register that shows it. 0: none.
      for (uint8_t reg : {0x08, 0x09, 0x0A, 0x0B, 0x00}) {
        if (!burst && (reg == 0x0B || reg == 0x00)) continue;
        for (bool restart : {false, true}) {
          FakeBus bus;
          Config cfg = makeConfig(bus);
          cfg.burstMode = burst;
          cfg.i2cWriteRead = failOneRead;
          g_failReadCall = 0;
          if (reg == 0x08) cfg.lowThreshold = Threshold{1, 2};
          if (reg == 0x09) cfg.highThreshold = Threshold{1, 2};
          if (reg == 0x0A) cfg.range = Range::RANGE_1;
          if (reg == 0x0B) cfg.intConfig = IntConfig::EVERY_CONVERSION;
          OPT4001::OPT4001 dev;
          TEST_ASSERT_TRUE(dev.begin(cfg).ok());
          TEST_ASSERT_TRUE(dev.startConversion().inProgress());
          bus.nowMs += 101;
          TEST_ASSERT_TRUE(dev.conversionReady());
          if (restart) {
            const uint32_t now = bus.nowMs;
            bus.resetToDefaults();
            bus.nowMs = now;
          }
          const uint32_t reads = bus.readCalls;
          const uint32_t frame = burst ? 1 : path == static_cast<int>(ReadPath::BURST) ? 9 : 3;
          Sample sample;
          sample.resultReg = 0xCAFE;
          if (reg != 0) {  // A broken check gives nothing away and can be repeated.
            g_failReadCall = reads + frame + 1;
            TEST_ASSERT_TRUE(readByPath(dev, static_cast<ReadPath>(path), sample).is(Err::I2C_BUS));
            TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
            TEST_ASSERT_EQUAL_UINT32(reads + frame + 1, bus.readCalls);
            TEST_ASSERT_EQUAL_HEX8(reg, bus.readRegs[reads + frame]);
          }
          const Status st = readByPath(dev, static_cast<ReadPath>(path), sample);
          if (reg == 0) {  // Nothing can show it, and no transfer is wasted.
            TEST_ASSERT_TRUE(st.ok());
            TEST_ASSERT_EQUAL_UINT32(reads + frame, bus.readCalls);
          } else if (restart) {
            TEST_ASSERT_TRUE(st.is(Err::CONFIG_UNKNOWN));
            TEST_ASSERT_EQUAL_HEX16(0xCAFE, sample.resultReg);
            checkStateIsLost(dev, bus);
          } else {
            TEST_ASSERT_TRUE(st.ok());
            TEST_ASSERT_EQUAL_UINT32(0, sample.adcCodes);
            assertHardwareConfigDirty(dev, false);
          }
        }
      }
    }
  }
}

void test_read_job_counts_the_restart_check() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.range = Range::RANGE_1;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  // One word that is not zero needs no check.
  Sample sample;
  for (uint8_t reg : {0, 1}) {
    bus.registers[reg] = 0x0100;
    const uint32_t reads = bus.readCalls;
    (void)dev.readLatestSample(sample);
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    bus.registers[reg] = 0;
  }
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 101;
  TEST_ASSERT_TRUE(dev.startReadBurst().inProgress());
  const uint8_t regs[] = {0x0A, 0x00, 0x0A};
  for (uint8_t i = 0; i < 3; ++i) {
    const uint32_t reads = bus.readCalls;
    TEST_ASSERT_TRUE(dev.poll(0, 0).inProgress());
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    BurstFrame frame;
    TEST_ASSERT_TRUE(dev.getLastBurst(frame).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_TRUE(dev.poll(0, 1).is(i < 2 ? Err::IN_PROGRESS : Err::OK));
    TEST_ASSERT_EQUAL_UINT32(reads + 1, bus.readCalls);
    TEST_ASSERT_EQUAL_HEX8(regs[i], bus.readRegs[reads]);
  }
  BurstFrame frame;
  TEST_ASSERT_TRUE(dev.getLastBurst(frame).ok());
}

void test_restart_in_continuous_mode_is_found() {
  for (uint8_t counter : {7, 0}) {
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONTINUOUS;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.nowMs += 101;
    seedSample(bus, 0, 0, 0x12345, counter);
    Sample sample;
    TEST_ASSERT_TRUE(dev.readSample(sample).ok());
    const uint32_t now = bus.nowMs;
    bus.resetToDefaults();
    bus.nowMs = now;
    // Counter 0 after the restart looks new, or like the last sample. Then no new one comes.
    Status st = Status::Error(Err::MEASUREMENT_NOT_READY, "");
    int looks = 0;
    for (; st.is(Err::MEASUREMENT_NOT_READY) && looks < 100; ++looks) {
      bus.nowMs += 100;
      st = dev.readSample(sample);
    }
    TEST_ASSERT_TRUE(st.is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_EQUAL_INT(counter == 0 ? 16 : 1, looks);
    TEST_ASSERT_EQUAL_UINT32(0x12345, sample.mantissa);
    checkStateIsLost(dev, bus);
    TEST_ASSERT_TRUE(dev.recover().ok());
    TEST_ASSERT_EQUAL_HEX16(0x3238, bus.registers[0x0A]);
  }
}

void test_restart_during_a_one_shot_is_found_by_the_mode_check() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  cfg.range = Range::RANGE_1;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 101;
  bus.resetToDefaults();
  bool ready = true;
  TEST_ASSERT_TRUE(dev.conversionReady(ready).is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_FALSE(ready);
  checkStateIsLost(dev, bus);
}

static uint8_t g_deafReg = 0;
static Status deafWrite(uint8_t addr, const uint8_t* data, size_t len, uint32_t timeoutMs,
                        void* user) {
  return data[0] == g_deafReg && len == 3 ? Status::Ok()
                                          : fakeWrite(addr, data, len, timeoutMs, user);
}

void test_recover_reads_the_settings_back() {
  for (uint8_t reg = 0x08; reg <= 0x0B; ++reg) {
    FakeBus bus;
    Config cfg = makeConfig(bus);
    cfg.i2cWrite = deafWrite;
    cfg.i2cWriteRead = failOneRead;
    cfg.mode = Mode::CONTINUOUS;
    cfg.lowThreshold = Threshold{1, 2};
    cfg.highThreshold = Threshold{3, 4};
    cfg.intConfig = IntConfig::EVERY_CONVERSION;
    g_deafReg = 0;
    g_failReadCall = 0;
    OPT4001::OPT4001 dev;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    uint32_t reads = bus.readCalls, writes = bus.writeCalls;
    TEST_ASSERT_TRUE(dev.recover().ok());
    TEST_ASSERT_EQUAL_UINT32(reads + 5, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(writes + 4, bus.writeCalls);

    bus.resetToDefaults();
    g_deafReg = reg;
    TEST_ASSERT_TRUE(dev.recover().is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_EQUAL_INT32(reg, dev.hardwareConfigDirtyError().detail);
    checkStateIsLost(dev, bus);
    g_deafReg = 0;
    g_failReadCall = bus.readCalls + 1 + (reg - 0x07);
    TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_BUS));
    checkStateIsLost(dev, bus);
    TEST_ASSERT_TRUE(dev.recover().ok());
    assertHardwareConfigDirty(dev, false);
  }
}

static uint8_t g_alertAnswer = 0;
static uint32_t g_alertCalls = 0;
static Status g_alertStatus = Status::Ok();
static Status alertRead(uint8_t addr, uint8_t* rx, size_t len, uint32_t timeoutMs, void*) {
  ++g_alertCalls;
  TEST_ASSERT_EQUAL_HEX8(0x0C, addr);
  TEST_ASSERT_EQUAL_UINT32(1, len);
  TEST_ASSERT_EQUAL_UINT32(10, timeoutMs);
  rx[0] = g_alertAnswer;
  return g_alertStatus;
}

// Each value of the data sheet is accepted and stands in its field, others are refused.
void test_every_documented_setting_value() {
  FakeBus bus;
  OPT4001::OPT4001 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const auto check = [&](uint8_t reg, uint8_t shift, uint16_t accepted, auto setter) {
    for (uint8_t value = 0; value < 17; ++value) {
      const uint16_t before = bus.registers[reg];
      const Status st = setter(value);
      if (((accepted >> value) & 1U) == 0U || value > 15U) {
        TEST_ASSERT_TRUE(st.is(Err::INVALID_PARAM));
        TEST_ASSERT_EQUAL_HEX16(before, bus.registers[reg]);
      } else {
        TEST_ASSERT_TRUE(st.ok());
        const uint16_t mask = accepted == 0x3U ? 1U : accepted <= 0xFU ? 3U : 15U;
        TEST_ASSERT_EQUAL_HEX16((before & ~(mask << shift)) | (value << shift), bus.registers[reg]);
      }
    }
  };
  check(0x0A, 0, 0x000F, [&](uint8_t v) { return dev.setFaultCount(static_cast<FaultCount>(v)); });
  check(0x0A, 2, 0x0003,
        [&](uint8_t v) { return dev.setInterruptPolarity(static_cast<InterruptPolarity>(v)); });
  check(0x0A, 3, 0x0003, [&](uint8_t v) { return dev.setInterruptLatch(static_cast<InterruptLatch>(v)); });
  check(0x0A, 4, 0x0009, [&](uint8_t v) { return dev.setMode(static_cast<Mode>(v)); });
  check(0x0A, 6, 0x0FFF,
        [&](uint8_t v) { return dev.setConversionTime(static_cast<ConversionTime>(v)); });
  check(0x0A, 10, 0x11FF, [&](uint8_t v) { return dev.setRange(static_cast<Range>(v)); });
  check(0x0B, 2, 0x000B, [&](uint8_t v) { return dev.setIntConfig(static_cast<IntConfig>(v)); });
  check(0x0B, 4, 0x0003, [&](uint8_t v) { return dev.setIntDirection(static_cast<IntDirection>(v)); });
  check(0x08, 12, 0xFFFF, [&](uint8_t v) { return dev.setThresholds(Threshold{v, 0}, Threshold{}); });
  check(0x09, 12, 0xFFFF, [&](uint8_t v) { return dev.setThresholds(Threshold{}, Threshold{v, 0}); });
  TEST_ASSERT_TRUE(dev.setThresholds(Threshold{0, 0x0FFF}, Threshold{15, 0x0FFF}).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0FFF, bus.registers[8]);
  TEST_ASSERT_EQUAL_HEX16(0xFFFF, bus.registers[9]);
  TEST_ASSERT_TRUE(dev.setThresholds(Threshold{0, 0x1000}, Threshold{}).is(Err::INVALID_PARAM));
  TEST_ASSERT_TRUE(dev.setThresholds(Threshold{}, Threshold{0, 0x1000}).is(Err::INVALID_PARAM));
}

void test_alert_response() {
  FakeBus bus;
  Config cfg = makeConfig(bus);
  OPT4001::OPT4001 dev;
  AlertResponse out;
  out.address = 0x7F;
  g_alertCalls = 0;
  TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::NOT_INITIALIZED));
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::INVALID_CONFIG));
  cfg.i2cRead = alertRead;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startResetAndReapply().inProgress());
  TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.poll(0, 255).ok());
  TEST_ASSERT_EQUAL_UINT32(0, g_alertCalls);

  const uint32_t transfers = bus.readCalls + bus.writeCalls;
  const uint32_t good = dev.totalSuccess();
  g_alertStatus = Status::Error(Err::I2C_ERROR, "no answer", 7);
  g_alertAnswer = 0x89;
  TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(out.address == 0x7F && !out.aboveHighThreshold);
  g_alertStatus = Status::Ok();
  TEST_ASSERT_TRUE(dev.readAlertResponse(out).ok());
  TEST_ASSERT_TRUE(out.address == 0x44 && out.aboveHighThreshold);
  g_alertAnswer = 0x8A;
  TEST_ASSERT_TRUE(dev.readAlertResponse(out).ok());
  TEST_ASSERT_TRUE(out.address == 0x45 && !out.aboveHighThreshold);
  TEST_ASSERT_EQUAL_UINT32(transfers, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.state() == DriverState::READY && dev.totalFailures() == 0);
  TEST_ASSERT_EQUAL_UINT32(good, dev.totalSuccess());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_drv001_uncertain_reset_discards_measurement_state);
  RUN_TEST(test_drv001_uncertain_reset_offline_and_cached_ready);
  RUN_TEST(test_drv002_int_hint_probes_only_mode);
  RUN_TEST(test_drv002_delayed_retake_never_returns_unread_result);
  RUN_TEST(test_drv002_mode_probe_error_no_clock_and_consumed_control);
  RUN_TEST(test_drv002_mode_completion_survives_counter_wrap);
  RUN_TEST(test_drv003_typed_triggers_cannot_overlap);
  RUN_TEST(test_drv004_split_pair_rejects_crc_valid_mix_before_publication);
  RUN_TEST(test_drv004_guard_compares_entire_word_and_direct_fifo_pairs);
  RUN_TEST(test_drv005_fifo_gate_starts_after_staged_write);
  RUN_TEST(test_drv005_retry_and_sample_times_follow_transfers);
  RUN_TEST(test_drv006_deadline_between_readiness_and_block);
  RUN_TEST(test_drv007_typed_writes_keep_first_failure);
  RUN_TEST(test_drv008_power_down_keeps_first_failure);
  RUN_TEST(test_drv009_reconcile_mode_reported_by_sensor);
  RUN_TEST(test_drv009_uncertain_trigger_reconciles_before_retrigger);
  RUN_TEST(test_drv009_unproven_mode_probe_and_read_jobs);
  RUN_TEST(test_drv009_possible_configuration_change_is_not_completion);
  RUN_TEST(test_drv010_initial_low_write_has_no_replay_baseline);
  RUN_TEST(test_drv011_threshold_exact_float_boundary);
  RUN_TEST(test_drv012_old_flags_never_complete_a_pending_shot);
  RUN_TEST(test_drv013_rejected_starts_and_competing_busy);
  RUN_TEST(test_blocking_wait_uses_elapsed_time_with_many_spins_per_millisecond);
  RUN_TEST(test_caller_clock_rebases_startup_and_survives_config_reapply);
  RUN_TEST(test_hook_clock_is_authoritative_for_poll_and_tick);
  RUN_TEST(test_readiness_gate_and_retry_preserve_threshold_flags);
  RUN_TEST(test_poll_counter_evidence_preserves_flags_and_does_not_ping_pong);
  RUN_TEST(test_poll_idle_reads_are_rejected_and_stuck_jobs_timeout);
  RUN_TEST(test_poll_deadline_uses_first_caller_time_and_wraps);
  RUN_TEST(test_asserted_int_hint_cannot_publish_reset_sample_in_poll);
  RUN_TEST(test_all_raw_flags_reads_capture_set_only_readiness);
  RUN_TEST(test_partial_flags_byte_does_not_invent_ready_evidence);
  RUN_TEST(test_crc_invalid_counter_never_advances_freshness_baseline);
  RUN_TEST(test_fifo_crc_warning_keeps_valid_newest_counter_baseline);
  RUN_TEST(test_write_configuration_restarts_retry_for_new_conversion_time);
  RUN_TEST(test_readiness_retry_after_long_idle_uses_unsigned_elapsed);
  RUN_TEST(test_same_counter_flag_cannot_override_duplicate_veto);
  RUN_TEST(test_raw_burst_writes_and_readback_control_transaction_framing);
  RUN_TEST(test_failed_burst_write_invalidates_framing_until_reapply);
  RUN_TEST(test_nonburst_history_rejects_fifo_shift_without_consuming_counter);
  RUN_TEST(test_callback_validation_is_health_neutral_but_bus_fault_is_tracked);
  RUN_TEST(test_crc_error_precedes_corrupt_exponent_with_populated_output);
  RUN_TEST(test_corrupt_exponents_always_report_frame_error_with_raw_fields);
  RUN_TEST(test_corrupt_exponent_fresh_reads_consume_readiness);
  RUN_TEST(test_corrupt_fifo_exponent_keeps_valid_newest_sample);
  RUN_TEST(test_bind_preserves_dirty_evidence_and_accepts_own_config_reference);
  RUN_TEST(test_end_cancels_partial_attach_through_dirty_tracking);
  RUN_TEST(test_transport_addresses_and_all_general_call_reset_paths);
  RUN_TEST(test_zero_flags_write_preserves_hardware_flags);
  RUN_TEST(test_write_configuration_one_shot_and_invalid_fields);
  RUN_TEST(test_read_blocking_lux_preserves_crc_warning);
  RUN_TEST(test_online_and_interrupt_latch_contracts);
  RUN_TEST(test_counter_proven_readiness_releases_one_shot_ownership);
  RUN_TEST(test_poll_counter_readiness_releases_one_shot_before_frame_read);
  RUN_TEST(test_poll_fifo_full_cached_readiness_waits_for_history_gate);
  RUN_TEST(test_poll_fifo_full_int_hint_waits_for_history_gate);
  RUN_TEST(test_first_caller_clock_preserves_unknown_sample_and_health_stamps);
  RUN_TEST(test_flags_capture_preserves_continuous_conversion_state);
  RUN_TEST(test_fake_one_shot_budget_rounds_once_for_all_timings);

  RUN_TEST(test_status_ok);
  RUN_TEST(test_status_error);
  RUN_TEST(test_status_in_progress);
  RUN_TEST(test_cli_line_buffer_trims_backspace_and_dispatches_complete_line);
  RUN_TEST(test_cli_line_buffer_discards_entire_overlong_line_then_recovers);
  RUN_TEST(test_cli_line_buffer_handles_null_and_zero_capacity_without_ub);
  RUN_TEST(test_error_names_are_complete_and_stable);
  RUN_TEST(test_config_defaults);
  RUN_TEST(test_settings_snapshot_preserves_legacy_aggregate_member_order);
  RUN_TEST(test_get_last_sample_before_any_read);
  RUN_TEST(test_begin_rejects_missing_callbacks);
  RUN_TEST(test_bind_and_unbind_are_bus_silent);
  RUN_TEST(test_attach_configurable_budget_can_complete_all_five_instructions);
  RUN_TEST(test_attach_write_failures_stop_at_exact_phase_and_mark_partial_truth);
  RUN_TEST(test_attach_default_budget_uses_exactly_one_callback_per_poll);
  RUN_TEST(test_attach_zero_budget_and_identity_failure_are_bounded);
  RUN_TEST(test_attach_cancel_reports_partial_config_truthfully_without_i2c);
  RUN_TEST(test_cancel_config_and_reset_jobs_preserves_hardware_truth);
  RUN_TEST(test_power_down_is_error_honest_and_end_keeps_legacy_attempt);
  RUN_TEST(test_begin_rejects_one_shot_startup_mode);
  RUN_TEST(test_begin_rejects_invalid_package_address_combo);
  RUN_TEST(test_picostar_rejects_impossible_int_hook_configuration);
  RUN_TEST(test_runtime_package_switch_rejects_picostar_with_int_hook);
  RUN_TEST(test_package_address_matrix);
  RUN_TEST(test_invalid_begin_after_success_resets_default_runtime);
  RUN_TEST(test_offline_threshold_zero_switches_the_label_off);
  RUN_TEST(test_get_settings_is_cache_only_without_bus_io);
  RUN_TEST(test_begin_success_sets_ready_without_health_counts);
  RUN_TEST(test_update_health_ignores_in_progress);
  RUN_TEST(test_probe_accepts_valid_full_device_id);
  RUN_TEST(test_probe_rejects_matching_didh_with_nonzero_high_id_bits);
  RUN_TEST(test_begin_rejects_matching_didh_with_nonzero_high_id_bits);
  RUN_TEST(test_recover_rejects_matching_didh_with_nonzero_high_id_bits);
  RUN_TEST(test_probe_preserves_transport_errors_and_detail);
  RUN_TEST(test_probe_success_and_failure_do_not_update_health_or_state);
  RUN_TEST(test_probe_failure_does_not_update_health);
  RUN_TEST(test_probe_id_mismatch_does_not_update_health);
  RUN_TEST(test_recover_failure_updates_health);
  RUN_TEST(test_recover_id_mismatch_updates_health);
  RUN_TEST(test_recover_success_returns_ready);
  RUN_TEST(test_start_conversion_wraparound_reaches_ready);
  RUN_TEST(test_read_blocking_rejects_stalled_clock);
  RUN_TEST(test_blocking_reads_accept_full_uint32_timeout_range);
  RUN_TEST(test_blocking_timeout_expires_when_clock_skips_uint32_max);
  RUN_TEST(test_blocking_zero_and_short_timeouts_across_wrap);
  RUN_TEST(test_read_sample_decodes_lux_and_crc);
  RUN_TEST(test_raw_lux_vectors_use_64_bit_intermediates);
  RUN_TEST(test_raw_lux_rejects_invalid_result_fields_without_shift_ub);
  RUN_TEST(test_decode_invalid_result_exponent_caches_frame_error);
  RUN_TEST(test_crc_vectors_use_datasheet_oracle);
  RUN_TEST(test_crc_mismatch_preserves_received_crc_and_decode_fields);
  RUN_TEST(test_zero_timestamp_sample_age_uses_valid_flag);
  RUN_TEST(test_crc_mismatch_returns_error_when_enabled);
  RUN_TEST(test_crc_mismatch_allowed_when_verification_disabled);
  RUN_TEST(test_lux_helpers_preserve_outputs_on_crc_warning);
  RUN_TEST(test_read_burst_decodes_fifo);
  RUN_TEST(test_read_burst_nonburst_path_decodes_fifo);
  RUN_TEST(test_read_burst_all_four_slots_valid_populates_fields_and_counter_order);
  RUN_TEST(test_read_burst_newest_crc_error_populates_all_slots);
  RUN_TEST(test_read_burst_middle_fifo_crc_error_populates_all_slots);
  RUN_TEST(test_read_burst_last_fifo_crc_error_populates_all_slots);
  RUN_TEST(test_read_burst_multiple_crc_errors_populates_all_slots);
  RUN_TEST(test_read_burst_nonburst_path_aggregates_crc_and_populates_all_slots);
  RUN_TEST(test_poll_read_burst_status_and_burst_share_budget_two);
  RUN_TEST(test_poll_read_sample_uses_burst_primitive_without_publishing_burst);
  RUN_TEST(test_poll_read_burst_budget_one_splits_status_and_burst);
  RUN_TEST(test_poll_zero_budget_does_not_touch_i2c);
  RUN_TEST(test_poll_read_burst_delay_gate_consumes_no_instruction);
  RUN_TEST(test_fresh_read_admission_precedes_timing_gpio_and_cached_evidence);
  RUN_TEST(test_fresh_read_admission_during_attach_reset_and_pending_one_shot);
  RUN_TEST(test_blocking_read_propagates_refused_one_shot_start);
  RUN_TEST(test_poll_busy_blocks_tick_and_synchronous_i2c);
  RUN_TEST(test_poll_read_burst_fifo_full_gate_uses_four_sample_cadence);
  RUN_TEST(test_poll_read_burst_one_shot_forced_auto_gate_uses_full_budget);
  RUN_TEST(test_poll_config_apply_honors_instruction_budget);
  RUN_TEST(test_poll_config_apply_failure_stops_and_reports_status);
  RUN_TEST(test_poll_reset_and_reapply_failure_after_reset_stops_dirty_uninit);
  RUN_TEST(test_set_thresholds_lux_updates_threshold_registers);
  RUN_TEST(test_threshold_lux_helpers_roundtrip);
  RUN_TEST(test_threshold_adc_vectors_use_64_bit_and_legacy_saturates);
  RUN_TEST(test_threshold_interrupt_ordering_uses_64_bit_codes);
  RUN_TEST(test_read_flags_parses_and_clears_ready_flag);
  RUN_TEST(test_clear_conversion_ready_flag_preserves_window_flags);
  RUN_TEST(test_clear_flags_uses_clear_on_read_semantics);
  RUN_TEST(test_generic_raw_flags_access_synchronizes_readiness_without_dirtying_config);
  RUN_TEST(test_read_int_pin_asserted_uses_configured_polarity);
  RUN_TEST(test_write_int_configuration_rejects_bad_fixed_pattern);
  RUN_TEST(test_read_device_id_returns_raw_register_value);
  RUN_TEST(test_set_verify_crc_updates_cached_setting);
  RUN_TEST(test_decoded_register_helpers);
  RUN_TEST(test_read_register_block_and_sample_slot_helpers);
  RUN_TEST(test_burst_enabled_single_sample_uses_one_coherent_result_transaction);
  RUN_TEST(test_nonburst_register_block_uses_bounded_per_register_reads);
  RUN_TEST(test_register_block_rejects_size_t_span_overflow_before_transport);
  RUN_TEST(test_fifo_shadow_slots_do_not_require_fresh_evidence);
  RUN_TEST(test_int_hint_authorises_early_counter_probe_before_gate);
  RUN_TEST(test_crc_invalid_duplicate_counter_is_not_vetoed);
  RUN_TEST(test_int_fresh_evidence_does_not_clear_flags);
  RUN_TEST(test_counter_fresh_evidence_does_not_clear_flags);
  RUN_TEST(test_try_read_helpers_report_not_ready_without_error);
  RUN_TEST(test_fresh_continuous_first_sample_is_fresh);
  RUN_TEST(test_fresh_repeated_same_counter_is_not_fresh);
  RUN_TEST(test_fresh_counter_wrap_15_to_0_is_fresh);
  RUN_TEST(test_reconfigure_when_ready_clears);
  RUN_TEST(test_reconfigure_when_ready_survives);
  RUN_TEST(test_one_shot_ownership_survives_stale_flags_after_power_down);
  RUN_TEST(test_tick_expires_one_shot_with_unread_retained_flag);
  RUN_TEST(test_expired_shot_is_reported_before_an_unread_result);
  RUN_TEST(test_start_after_an_expired_shot_stops_it_first);
  RUN_TEST(test_raw_trigger_is_a_running_shot);
  RUN_TEST(test_lost_one_shot_write_leaves_continuous_mode_readable);
  RUN_TEST(test_failed_recovery_preserves_trusted_counter);
  RUN_TEST(test_identity_and_power_down_failures_preserve_freshness);
  RUN_TEST(test_reset_recovery_and_new_binding_accept_same_first_counter);
  RUN_TEST(test_fresh_same_lux_changed_counter_is_fresh);
  RUN_TEST(test_fresh_one_shot_elapsed_without_flag_is_not_ready);
  RUN_TEST(test_fresh_one_shot_flag_set_returns_sample);
  RUN_TEST(test_fresh_forced_auto_range_is_not_read_early);
  RUN_TEST(test_fresh_read_advances_readiness);
  RUN_TEST(test_fresh_one_shot_to_continuous_clears_stale_readiness);
  RUN_TEST(test_fresh_blocking_requires_now_ms);
  RUN_TEST(test_fresh_crc_error_on_fresh_sample);
  RUN_TEST(test_try_read_propagates_readiness_i2c_error);
  RUN_TEST(test_read_blocking_propagates_readiness_i2c_error);
  RUN_TEST(test_offline_refuses_no_call);
  RUN_TEST(test_failed_recover_counts_like_every_other_call);
  RUN_TEST(test_apply_config_fail_positions_track_partial_hardware_dirty);
  RUN_TEST(test_threshold_timeout_after_low_store_preserves_desired_settings);
  RUN_TEST(test_threshold_delivery_uncertainty_and_first_cause);
  RUN_TEST(test_threshold_replay_and_refusals_do_not_create_dirty_state);
  RUN_TEST(test_threshold_high_failure_marks_dirty_and_preserves_status);
  RUN_TEST(test_dirty_state_survives_unrelated_read_and_preserves_error);
  RUN_TEST(test_successful_recover_clears_hardware_config_dirty_state);
  RUN_TEST(test_failed_recover_leaves_hardware_config_dirty_state_set);
  RUN_TEST(test_reset_and_reapply_failure_after_reset_marks_dirty);
  RUN_TEST(test_successful_reset_and_reapply_clears_hardware_config_dirty_state);
  RUN_TEST(test_scale_and_counter_helpers);
  RUN_TEST(test_all_conversion_time_vectors_and_invalid_values);
  RUN_TEST(test_range_vectors_and_invalid_values);
  RUN_TEST(test_configuration_and_interrupt_convenience_helpers);
  RUN_TEST(test_picostar_rejects_int_output_presets_without_bus_io);
  RUN_TEST(test_cached_configuration_rolls_back_after_i2c_failure);
  RUN_TEST(test_successful_raw_config_write_marks_hardware_config_dirty);
  RUN_TEST(test_raw_register_access_rejects_invalid_bounds_without_bus_io);
  RUN_TEST(test_raw_register_access_before_begin_is_guarded_without_bus_io);
  RUN_TEST(test_raw_register_access_after_failed_begin_is_guarded_without_bus_io);
  RUN_TEST(test_raw_register_access_after_end_is_guarded_without_bus_io);
  RUN_TEST(test_probe_without_begin_uses_raw_transport_when_cached_config_present);
  RUN_TEST(test_lux_to_threshold_rejects_non_finite_inputs);
  RUN_TEST(test_lux_to_threshold_rounding_and_out_of_range_policy);
  RUN_TEST(test_soft_reset_moves_driver_to_uninit);
  RUN_TEST(test_reset_and_reapply_restores_ready_and_config);
  RUN_TEST(test_raw_transport_rejects_invalid_buffers);
  RUN_TEST(test_wait_limits_hold_for_clock_steps_back_and_for_49_days);
  RUN_TEST(test_sample_age_of_an_older_time_is_zero);
  RUN_TEST(test_blocking_wait_survives_a_clock_step_back);
  RUN_TEST(test_fifo_gate_lasts_whole_clock_steps_plus_one);
  RUN_TEST(test_fifo_gate_starts_after_a_direct_int_write);
  RUN_TEST(test_fifo_gate_without_clock_hook_starts_with_the_next_time);
  RUN_TEST(test_older_caller_time_starts_no_wait);
  RUN_TEST(test_one_shot_that_never_ends_reports_timeout_once);
  RUN_TEST(test_result_behind_a_slow_look_is_no_timeout);
  RUN_TEST(test_continuous_mode_without_new_samples_reports_timeout);
  RUN_TEST(test_tick_waits_after_a_failed_transfer);
  RUN_TEST(test_tick_pause_starts_with_the_next_caller_time);
  RUN_TEST(test_read_job_timeout_starts_a_new_wait);
  RUN_TEST(test_flags_cleared_by_a_readiness_check_are_still_reported);
  RUN_TEST(test_outputs_stay_unchanged_when_a_read_gives_nothing);
  RUN_TEST(test_half_read_register_block_leaves_the_buffer_alone);
  RUN_TEST(test_transfer_error_ends_a_read_job);
  RUN_TEST(test_get_thresholds_does_not_replace_the_desired_ones);
  RUN_TEST(test_failed_setters_keep_the_old_settings);
  RUN_TEST(test_two_sensors_do_not_influence_each_other);
  RUN_TEST(test_lux_units_have_literal_values);
  RUN_TEST(test_command_table_matches_the_data_sheet);
  RUN_TEST(test_invalidate_device_state_refuses_until_a_full_apply);
  RUN_TEST(test_invalidate_during_an_attach_is_busy);
  RUN_TEST(test_readback_that_differs_ends_the_trust);
  RUN_TEST(test_running_one_shot_and_raw_writes_are_no_restart);
  RUN_TEST(test_zero_result_is_checked_for_a_restart);
  RUN_TEST(test_read_job_counts_the_restart_check);
  RUN_TEST(test_restart_in_continuous_mode_is_found);
  RUN_TEST(test_restart_during_a_one_shot_is_found_by_the_mode_check);
  RUN_TEST(test_recover_reads_the_settings_back);
  RUN_TEST(test_every_documented_setting_value);
  RUN_TEST(test_alert_response);
  return UNITY_END();
}
