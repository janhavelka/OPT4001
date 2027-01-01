/// @file Status.h
/// @brief Error codes and status handling for OPT4001 driver.
#pragma once

#include <cstdint>

namespace OPT4001 {

/// Error codes for all OPT4001 operations.
enum class Err : uint8_t {
  OK = 0,                ///< Operation successful.
  NOT_INITIALIZED,       ///< Driver has no active initialized device.
  INVALID_CONFIG,        ///< Invalid configuration parameter.
  I2C_ERROR,             ///< I2C communication failure.
  TIMEOUT,               ///< Operation timed out.
  INVALID_PARAM,         ///< Invalid parameter value.
  DEVICE_NOT_FOUND,      ///< OPT4001 did not respond on the bus.
  DEVICE_ID_MISMATCH,    ///< Device ID register did not match OPT4001.
  CRC_ERROR,             ///< Enabled CRC check failed or sample exponent is invalid.
  MEASUREMENT_NOT_READY, ///< No fresh measurement is ready yet.
  CONVERSION_NOT_READY = MEASUREMENT_NOT_READY, ///< Cross-library alias.
  BUSY,                  ///< Conversion, job or adapter currently prevents this operation.
  IN_PROGRESS,           ///< Operation started or pending. Service it with tick() or poll().
  I2C_NACK_ADDR,         ///< I2C address phase was not acknowledged.
  I2C_NACK_DATA,         ///< I2C data phase was not acknowledged.
  I2C_TIMEOUT,           ///< I2C transaction timed out.
  I2C_BUS,               ///< I2C bus or arbitration error.
  OFFLINE,               ///< The adapter refused access. The driver itself never returns it.
  NOT_BOUND,             ///< No validated transport/configuration is bound.
  CANCELLED,             ///< Poll-chunked operation was cancelled by the caller.
  CONFIG_UNKNOWN         ///< The sensor may have lost its settings. Call recover().
};

/// Return a stable library-owned name for an error code.
/// @param err Error code to describe.
/// @return Static storage; invalid enum values return `"UNKNOWN"`.
constexpr const char* errorName(Err err) {
  switch (err) {
    case Err::OK: return "OK";
    case Err::NOT_INITIALIZED: return "NOT_INITIALIZED";
    case Err::INVALID_CONFIG: return "INVALID_CONFIG";
    case Err::I2C_ERROR: return "I2C_ERROR";
    case Err::TIMEOUT: return "TIMEOUT";
    case Err::INVALID_PARAM: return "INVALID_PARAM";
    case Err::DEVICE_NOT_FOUND: return "DEVICE_NOT_FOUND";
    case Err::DEVICE_ID_MISMATCH: return "DEVICE_ID_MISMATCH";
    case Err::CRC_ERROR: return "CRC_ERROR";
    case Err::MEASUREMENT_NOT_READY: return "MEASUREMENT_NOT_READY";
    case Err::BUSY: return "BUSY";
    case Err::IN_PROGRESS: return "IN_PROGRESS";
    case Err::I2C_NACK_ADDR: return "I2C_NACK_ADDR";
    case Err::I2C_NACK_DATA: return "I2C_NACK_DATA";
    case Err::I2C_TIMEOUT: return "I2C_TIMEOUT";
    case Err::I2C_BUS: return "I2C_BUS";
    case Err::OFFLINE: return "OFFLINE";
    case Err::NOT_BOUND: return "NOT_BOUND";
    case Err::CANCELLED: return "CANCELLED";
    case Err::CONFIG_UNKNOWN: return "CONFIG_UNKNOWN";
  }
  return "UNKNOWN";
}

/// Cross-library alias for `errorName()`.
/// @param err Error code to describe.
/// @return Static storage; invalid enum values return `"UNKNOWN"`.
constexpr const char* toString(Err err) { return errorName(err); }

/// Operation result with a stable error code and optional diagnostic detail.
struct Status {
  Err code = Err::OK;
  int32_t detail = 0;    ///< Implementation-specific detail code.
  const char* msg = "";  ///< Static string only.

  constexpr Status() = default;
  constexpr Status(Err codeIn, int32_t detailIn, const char* msgIn)
      : code(codeIn), detail(detailIn), msg(msgIn) {}

  /// @return true if operation succeeded.
  constexpr bool ok() const { return code == Err::OK; }

  /// @return true if status matches the supplied error code.
  constexpr bool is(Err err) const { return code == err; }

  /// @return true if the operation is still in progress.
  constexpr bool inProgress() const { return code == Err::IN_PROGRESS; }

  /// @return true if operation succeeded.
  explicit constexpr operator bool() const { return ok(); }

  /// Create a success status.
  static constexpr Status Ok() { return Status{Err::OK, 0, "OK"}; }

  /// Create an error status.
  static constexpr Status Error(Err err, const char* message, int32_t detailCode = 0) {
    return Status{err, detailCode, message};
  }
};

}  // namespace OPT4001
