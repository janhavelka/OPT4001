/// @file Config.h
/// @brief Configuration structure for OPT4001 driver.
#pragma once

#include <cstddef>
#include <cstdint>

#include "OPT4001/Status.h"

namespace OPT4001 {

/// I2C write callback signature.
///
/// I2C callbacks are application-owned blocking operations and must honor
/// `timeoutMs` as their per-transaction bound. They must map platform errors to
/// `OPT4001::Status`, must externally serialize shared-bus access, and must not
/// re-enter public methods on the same driver instance.
/// Return `I2C_*` errors for bus faults. Reserve `I2C_NACK_ADDR` for definite
/// address-phase rejection. Use `I2C_ERROR` if the NACK phase is unknown.
/// `INVALID_PARAM`, `INVALID_CONFIG`, `BUSY` and `OFFLINE` indicate local
/// refusal before transfer and do not affect device health.
using I2cWriteFn = Status (*)(uint8_t addr, const uint8_t* data, size_t len,
                              uint32_t timeoutMs, void* user);

/// I2C write-then-read callback signature. See `I2cWriteFn` for ownership,
/// timeout, serialization, and non-reentrancy requirements.
using I2cWriteReadFn = Status (*)(uint8_t addr, const uint8_t* txData, size_t txLen,
                                  uint8_t* rxData, size_t rxLen, uint32_t timeoutMs,
                                  void* user);

/// Optional I2C read callback without a register pointer, only for
/// readAlertResponse(): start, `addr` with the read bit, data, stop. The driver
/// passes only the address 0x0C. The rules of `I2cWriteFn` apply.
using I2cReadFn = Status (*)(uint8_t addr, uint8_t* rxData, size_t rxLen,
                             uint32_t timeoutMs, void* user);

/// Optional GPIO read callback for the SOT-5X3 INT pin.
///
/// The application owns GPIO configuration, pullups, ISR attachment,
/// ISR-to-task signaling, debouncing, and pin lifetime. The driver only samples
/// this hook from normal task context; public driver APIs are not ISR-safe.
using GpioReadFn = bool (*)(int pin, void* user);

/// Optional monotonic millisecond timestamp callback.
/// This is the authoritative clock when configured; tick()/poll() then ignore
/// their timestamp argument. Otherwise the last tick()/poll() timestamp is used
/// (0 until first observed), and blocking helpers are unavailable. Keep one
/// monotonic unsigned millisecond domain, allowing uint32_t wraparound.
using NowMsFn = uint32_t (*)(void* user);

/// Optional cooperative yield callback. If unset, the driver core does not call
/// scheduler/yield APIs. The application must allow the clock and scheduler to
/// progress; blocking reads diagnose a clock unchanged across 1,000,000
/// consecutive loop iterations as INVALID_CONFIG. This finite fail-safe is not
/// an elapsed-time measurement; adapt the hook if the platform cannot meet it.
using YieldFn = void (*)(void* user);

/// Package variant. This controls lux scaling and address validation.
/// Electrical note: power OPT4001 from the datasheet VDD range (1.6 V to
/// 3.6 V). Digital I/O pins are 5.5 V tolerant, but the device is not a
/// 5 V powered part.
enum class PackageVariant : uint8_t {
  PICOSTAR = 0,  ///< 4-pin PicoStar package, fixed address 0x45.
  SOT_5X3  = 1   ///< 8-pin SOT-5X3 package, address-selectable, exposes INT.
};

/// Full-scale range selection.
enum class Range : uint8_t {
  RANGE_0 = 0,
  RANGE_1 = 1,
  RANGE_2 = 2,
  RANGE_3 = 3,
  RANGE_4 = 4,
  RANGE_5 = 5,
  RANGE_6 = 6,
  RANGE_7 = 7,
  RANGE_8 = 8,
  AUTO    = 12  ///< Automatic full-scale range selection.
};

/// Conversion time selection.
enum class ConversionTime : uint8_t {
  US_600  = 0,
  MS_1    = 1,
  MS_1_8  = 2,
  MS_3_4  = 3,
  MS_6_5  = 4,
  MS_12_7 = 5,
  MS_25   = 6,
  MS_50   = 7,
  MS_100  = 8,
  MS_200  = 9,
  MS_400  = 10,
  MS_800  = 11
};

/// Operating mode field from register 0x0A.
enum class Mode : uint8_t {
  POWER_DOWN           = 0,  ///< Lowest-power standby mode.
  ONE_SHOT_FORCED_AUTO = 1,  ///< One-shot conversion with forced auto-range reset.
  ONE_SHOT             = 2,  ///< One-shot conversion using prior range history.
  CONTINUOUS           = 3   ///< Continuous conversion mode.
};

/// Interrupt latch behavior.
enum class InterruptLatch : uint8_t {
  TRANSPARENT = 0,  ///< Transparent hysteresis behavior.
  LATCHED     = 1   ///< Latched window behavior.
};

/// Interrupt polarity.
enum class InterruptPolarity : uint8_t {
  ACTIVE_LOW  = 0,
  ACTIVE_HIGH = 1
};

/// Number of consecutive faults required before asserting threshold flags.
enum class FaultCount : uint8_t {
  FAULTS_1 = 0,
  FAULTS_2 = 1,
  FAULTS_4 = 2,
  FAULTS_8 = 3
};

/// INT pin direction.
enum class IntDirection : uint8_t {
  PIN_INPUT  = 0,  ///< SOT-5X3 hardware one-shot trigger input; no interrupt output.
  PIN_OUTPUT = 1   ///< SOT-5X3 open-drain interrupt output.
};

/// INT pin output function.
enum class IntConfig : uint8_t {
  THRESHOLD        = 0,  ///< Threshold / SMBus alert behavior.
  EVERY_CONVERSION = 1,  ///< Open-drain ~1 us pulse after each conversion.
  RESERVED         = 2,  ///< Reserved; do not use.
  FIFO_FULL        = 3   ///< Open-drain ~1 us pulse every four conversions.
};

/// Threshold register representation.
struct Threshold {
  /// Register bits [15:12], valid range 0..15.
  uint8_t exponent = 0;
  /// Register bits [11:0], valid range 0..0x0FFF.
  /// Exact linear threshold ADC codes are `result << (8 + exponent)`.
  uint16_t result = 0;

  constexpr Threshold() = default;
  constexpr Threshold(uint8_t exponentIn, uint16_t resultIn)
      : exponent(exponentIn), result(resultIn) {}
};

/// Configuration for OPT4001 driver.
struct Config {
  // === I2C Transport (required) ===
  /// Required application-owned write callback. The driver never configures,
  /// owns, or locks the bus.
  I2cWriteFn i2cWrite = nullptr;
  /// Required application-owned write/read callback. On shared buses, the
  /// application lock must cover driver calls and the callback transaction.
  I2cWriteReadFn i2cWriteRead = nullptr;
  void* i2cUser = nullptr;

  // === Timing Hooks (optional) ===
  /// Optional monotonic millisecond source. Without this hook, call tick()/poll()
  /// with current time before synchronous readiness checks, and keep that clock
  /// progressing. Until its first observation, conversion/retry timing gates
  /// are disabled: repeated checks may repeatedly read clear-on-read FLAGS.
  NowMsFn nowMs = nullptr;
  YieldFn cooperativeYield = nullptr;  ///< Optional cooperative scheduler hint.
  void* timeUser = nullptr;

  // === Device Settings ===
  PackageVariant packageVariant = PackageVariant::SOT_5X3;
  uint8_t i2cAddress = 0x45;  ///< 0x45 fixed for PicoStar, 0x44-0x46 for SOT-5X3.
  uint32_t i2cTimeoutMs = 50;
  /// Report CRC mismatches. Invalid decoded exponents always return CRC_ERROR,
  /// even when mismatch reporting is disabled; raw fields remain available.
  bool verifyCrc = true;

  // === Measurement Settings ===
  bool quickWake = false;
  Range range = Range::AUTO;
  ConversionTime conversionTime = ConversionTime::MS_100;
  Mode mode = Mode::POWER_DOWN;  ///< Only POWER_DOWN or CONTINUOUS are valid for begin().

  // === Interrupt / Threshold Settings ===
  InterruptLatch interruptLatch = InterruptLatch::LATCHED;
  InterruptPolarity interruptPolarity = InterruptPolarity::ACTIVE_LOW;
  FaultCount faultCount = FaultCount::FAULTS_1;
  IntDirection intDirection = IntDirection::PIN_OUTPUT;
  IntConfig intConfig = IntConfig::THRESHOLD;
  bool burstMode = true;
  Threshold lowThreshold{};
  Threshold highThreshold{0x0B, 0x0FFF};

  // === Optional INT Pin Hook ===
  /// Optional SOT-5X3 INT pin number meaningful to the application GPIO hook.
  /// PicoStar has no INT pin; leave this disabled for that package.
  int intPin = -1;
  /// Optional task-context INT sampler. The core never configures GPIO, attaches
  /// ISRs, owns the pin, or calls platform GPIO APIs directly.
  GpioReadFn gpioRead = nullptr;
  void* gpioUser = nullptr;

  // === Health Tracking ===
  /// Consecutive tracked I2C failures after which state() shows OFFLINE. This
  /// is a label and refuses no call. 0 = never OFFLINE.
  uint8_t offlineThreshold = 5;

  /// Step of the millisecond clock in 1..100 ms, for example 10 for a 100 Hz
  /// tick. The wait for four new history slots lasts whole steps plus one.
  uint32_t clockStepMs = 1;
  I2cReadFn i2cRead = nullptr;  ///< Optional, only for readAlertResponse().
};

}  // namespace OPT4001
