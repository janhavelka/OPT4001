// An OPT4001 for the console test and for the test of the test plan: registers, measurements, INT and alert response.
// Written from the data sheet SBOS993A with its numbers and not with the constants of the driver, so that a wrong constant shows up.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

#include "testkit_console.h"
#include "testkit_i2c.h"

struct FakeOpt4001 {
  uint8_t address = 0x45;
  std::function<double()> light = [] { return 100.0; };  // lx at the sensor
  double luxPerCode = 437.5e-6;                          // SOT-5X3
  bool isDead = false;                                   // no answer at all
  bool keepsRunning = false;                             // a measurement never ends
  bool losesMeasurements = false;                        // the chip starts none
  bool badCheckSum = false;
  double slowness = 1;                                   // a measurement takes so many times longer than the data sheet says
  uint16_t identity = 0x0121;
  uint16_t readXor[0x12] = {};                           // wrong bits in the answer

  uint16_t reg[0x12] = {};
  bool intActive = false;
  uint32_t measurements = 0;  // since the start of the test
  uint32_t writes = 0;
  uint32_t flagReads = 0;     // these clear register 12
  uint32_t wrongWrite = ~0u;  // in this one a bit arrives wrong

  FakeOpt4001() { reset(); }

  /// Power on or general call reset (8.6).
  void reset() {
    std::memset(reg, 0, sizeof reg);
    reg[0x09] = 0xBFFF;
    reg[0x0A] = 0x3208;
    reg[0x0B] = 0x8011;
    counter_ = high_ = low_ = 0;
    runs_ = intActive = alerts_ = false;
  }

  void setTime(uint64_t us) {
    while (runs_ && !keepsRunning && us >= endUs_) {
      finish();
      if (mode() == 3) endUs_ += conversionUs();
      else runs_ = false, reg[0x0A] &= 0xFFCF;  // Fig. 8-3: the chip clears the mode field
    }
    us_ = us;
  }

  /// False: no acknowledge.
  bool write(uint8_t to, const uint8_t* data, size_t size) {
    if (isDead) return false;
    if (to == 0x00) {
      if (size != 1 || data[0] != 0x06) return false;
      reset();
      return true;
    }
    if (to != address || size == 0) return false;
    pointer_ = data[0];
    for (size_t i = 1; i + 1 < size; i += 2) store(static_cast<uint8_t>(pointer_ + (isBurst() ? i / 2 : 0)), static_cast<uint16_t>(data[i] << 8 | data[i + 1]));
    return true;
  }
  bool read(uint8_t from, uint8_t* data, size_t size) {
    if (isDead) return false;
    if (from == 0x0C) return answerAlert(data, size);
    if (from != address) return false;
    for (size_t i = 0; i < size; ++i) {
      const uint8_t place = static_cast<uint8_t>(pointer_ + (isBurst() ? i / 2 : 0));
      const uint16_t word = load(place);
      data[i] = static_cast<uint8_t>(i % 2 ? word : word >> 8);
      if (place == 0x0C && i % 2) clearFlags();
    }
    return true;
  }
  /// Level at the pin with its pull-up, without the short pulses of the functions "each" and "4 samples". As an input the chip does not hold the line.
  bool intLevel() const { return !(reg[0x0B] & 0x10) || (intActive && !shownElse()) == ((reg[0x0A] & 0x04) != 0); }
  bool isRunning() const { return runs_; }

  static uint16_t checkSum(unsigned e, uint32_t m, unsigned c) {
    const auto bit = [](uint32_t value, int n) { return value >> n & 1u; };
    unsigned x0 = 0, x1 = bit(c, 1) ^ bit(c, 3) ^ bit(e, 1) ^ bit(e, 3), x2 = bit(c, 3) ^ bit(e, 3);
    for (int i = 0; i < 4; ++i) x0 ^= bit(e, i) ^ bit(c, i);
    for (int i = 0; i < 20; ++i) x0 ^= bit(m, i);
    for (int i = 1; i < 20; i += 2) x1 ^= bit(m, i);
    for (int i = 3; i < 20; i += 4) x2 ^= bit(m, i);
    const unsigned x3 = bit(m, 3) ^ bit(m, 11) ^ bit(m, 19);
    return static_cast<uint16_t>(x3 << 3 | x2 << 2 | x1 << 1 | x0);
  }

 private:
  unsigned mode() const { return reg[0x0A] >> 4 & 3; }
  bool isBurst() const { return reg[0x0B] & 1; }
  bool shownElse() const { return reg[0x0B] >> 2 & 3; }
  uint32_t conversionUs() const {
    constexpr uint32_t TIMES[16] = {600, 1000, 1800, 3400, 6500, 12700, 25000, 50000, 100000, 200000, 400000, 800000};
    return static_cast<uint32_t>(TIMES[reg[0x0A] >> 6 & 15] * slowness);
  }
  void store(uint8_t place, uint16_t word) {
    if (writes++ == wrongWrite) word ^= place == 0x0B ? 0x1000 : 0x0400;
    if (place == 0x08 || place == 0x09 || place == 0x0B) reg[place] = word;
    if (place == 0x0C && word) reg[0x0C] &= 0xFFFB;
    if (place != 0x0A) return;
    const unsigned before = mode(), after = word >> 4 & 3;
    const bool isAwake = runs_ || (reg[0x0A] & 0x8000);
    reg[0x0A] = word;
    if (!after) runs_ = false;
    else if (runs_ && after != 3 && before != 3) return;  // 8.4.1: a trigger during a measurement is ignored
    else if (!losesMeasurements) runs_ = true, endUs_ = us_ + conversionUs() + (isAwake ? 0 : 500) + (after == 1 ? 500 : 0);
  }
  uint16_t load(uint8_t place) const {
    if (place == 0x11) return identity ^ readXor[0x11];
    return place < 0x12 ? reg[place] ^ readXor[place] : 0;
  }
  void clearFlags() {
    ++flagReads;
    reg[0x0C] = 0;
    alerts_ = false;
    if (isLatched()) intActive = false;
  }
  bool isLatched() const { return reg[0x0A] & 0x08; }

  void finish() {
    // 8.4.6: a short measurement has fewer bits, the others are 0
    constexpr uint8_t BITS[16] = {9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    const double wanted = light() / luxPerCode;
    const uint64_t codes = wanted > 268435455.0 * 2 ? 268435455ull * 2 : static_cast<uint64_t>(wanted);
    unsigned e = reg[0x0A] >> 10 & 15;
    if (e == 12) for (e = 0; e < 8 && codes >> e > 0xFFFFF;) ++e;
    uint64_t m = codes >> e;
    if (m > 0xFFFFF) m = 0xFFFFF, reg[0x0C] |= 0x08;
    m &= ~((uint64_t{1} << (20 - BITS[reg[0x0A] >> 6 & 15])) - 1);
    ++measurements;
    counter_ = (counter_ + 1) & 15;
    std::memmove(reg + 2, reg, 6 * sizeof reg[0]);
    reg[0] = static_cast<uint16_t>(e << 12 | m >> 8);
    reg[1] = static_cast<uint16_t>((m & 0xFF) << 8 | counter_ << 4 | (checkSum(e, static_cast<uint32_t>(m), counter_) ^ (badCheckSum ? 1 : 0)));
    reg[0x0C] |= 0x04;
    compare(m << e);
  }
  /// Table 8-1.
  void compare(uint64_t codes) {
    const auto limit = [&](uint8_t place) { return static_cast<uint64_t>(reg[place] & 0x0FFF) << (8 + (reg[place] >> 12)); };
    const unsigned needed = 1u << (reg[0x0A] & 3);
    high_ = codes > limit(0x09) ? high_ + 1 : 0;
    low_ = codes < limit(0x08) ? low_ + 1 : 0;
    if (high_ < needed && low_ < needed) return;
    const bool isHigh = high_ >= needed;
    if (isLatched()) reg[0x0C] |= isHigh ? 2 : 1;
    else reg[0x0C] = static_cast<uint16_t>((reg[0x0C] & 0xFFFC) | (isHigh ? 2 : 1));
    intActive = isLatched() || isHigh;
    alerts_ = isLatched() && !shownElse();
  }
  /// 8.5.2.4: only in the latched mode, and the flags stay.
  bool answerAlert(uint8_t* data, size_t size) {
    if (!alerts_ || !size) return false;
    data[0] = static_cast<uint8_t>(address << 1 | (reg[0x0C] >> 1 & 1));
    alerts_ = intActive = false;
    return true;
  }

  uint64_t us_ = 0, endUs_ = 0;
  uint8_t pointer_ = 0, counter_ = 0;
  unsigned high_ = 0, low_ = 0;
  bool runs_ = false, alerts_ = false;
};

/// The bus of a console with this chip on it. Time is the time of the port.
class ModelBus final : public testkit::I2cBus {
 public:
  ModelBus(FakeOpt4001& chip, testkit::Port& port) : chip_(chip), port_(port) {}

  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t) override {
    chip_.setTime(uint64_t{port_.now()} * 1000);
    if (beforeTransfer) beforeTransfer(transfers);
    const bool fails = transfers - failFrom < failures;
    ++transfers;
    if (fails && !chipHears) return result(testkit::I2cCause::Timeout);
    if ((txSize && !chip_.write(address, tx, txSize)) || (rxSize && !chip_.read(address, rx, rxSize))) return result(testkit::I2cCause::Error);
    return result(fails ? testkit::I2cCause::Timeout : testkit::I2cCause::Ok);
  }
  testkit::I2cResult probe(uint8_t address, uint32_t) override {
    const bool isThere = address == chip_.address || std::find(others.begin(), others.end(), address) != others.end();
    return result(chip_.isDead ? testkit::I2cCause::Timeout : isThere ? testkit::I2cCause::Ok : testkit::I2cCause::Nack);
  }
  testkit::I2cReset reset(bool) override { return {lines, 0}; }

  uint32_t transfers = 0;
  uint32_t failFrom = 0, failures = 0;  // these transfers end with a timeout
  bool chipHears = false;               // but the chip has taken them
  testkit::I2cLines lines = testkit::I2cLines::Free;
  std::function<void(uint32_t)> beforeTransfer;
  std::vector<uint8_t> others;  // addresses of other devices, they only answer a probe

 private:
  static testkit::I2cResult result(testkit::I2cCause cause) {
    testkit::I2cResult r;
    r.cause = cause;
    r.sent = true;
    r.maybeNack = cause == testkit::I2cCause::Error;
    r.raw = cause == testkit::I2cCause::Ok ? 0 : cause == testkit::I2cCause::Timeout ? 263 : -1;
    return r;
  }
  FakeOpt4001& chip_;
  testkit::Port& port_;
};
