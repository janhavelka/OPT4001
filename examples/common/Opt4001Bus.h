// The I2C callbacks of the driver on the shared bus of testkit/, for Arduino and ESP-IDF.
#pragma once

#include <OPT4001/Config.h>

#include "testkit/testkit_i2c.h"

namespace opt4001_bus {

inline OPT4001::Status answer(const testkit::I2cResult& r) {
  using OPT4001::Err;
  using OPT4001::Status;
  if (r.ok()) return Status::Ok();
  if (r.cause == testkit::I2cCause::Timeout) return Status::Error(Err::I2C_TIMEOUT, "I2C timeout", r.raw);  // also a lock that was not free
  if (!r.sent) return Status::Error(Err::INVALID_PARAM, "Refused before the bus was used", r.raw);
  if (r.cause == testkit::I2cCause::Nack) return Status::Error(Err::I2C_NACK_ADDR, "Nobody answers at this address", r.raw);  // only from probe()
  return Status::Error(Err::I2C_ERROR, r.maybeNack ? "I2C error, maybe no acknowledge" : "I2C error", r.raw);
}
inline OPT4001::Status write(uint8_t address, const uint8_t* data, size_t size, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->write(address, data, size, limitMs));
}
inline OPT4001::Status writeRead(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->transfer(address, tx, txSize, rx, rxSize, limitMs));
}
inline OPT4001::Status read(uint8_t address, uint8_t* data, size_t size, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->read(address, data, size, limitMs));
}

/// The bus must live as long as the driver uses it.
inline void connect(OPT4001::Config& config, testkit::I2cBus& bus) {
  config.i2cWrite = write;
  config.i2cWriteRead = writeRead;
  config.i2cRead = read;  // only for the SMBus alert response
  config.i2cUser = &bus;
}

}  // namespace opt4001_bus
