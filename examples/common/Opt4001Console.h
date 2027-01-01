// Diagnostic console of the OPT4001, one source for Arduino, ESP-IDF and the PC test.
#pragma once

#include <OPT4001/OPT4001.h>

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

/// What the main program gives to the console.
struct Opt4001Board {
  testkit::Port& port;
  testkit::I2cBus& bus;
  const char* commit;     // 40 digits or "unknown"
  const char* gitStatus;  // clean, dirty or unknown
  int intPin = -1;        // GPIO at INT, -1: not connected
  OPT4001::GpioReadFn readPin = nullptr;
  uint8_t address = 0x45;  // of the chip at the start
  bool picoStar = false;   // its package, else SOT-5X3
};

/// One object per program, because the rows of the table reach it through a pointer.
class Opt4001Console {
 public:
  explicit Opt4001Console(const Opt4001Board& mainBoard);

  /// Frees the bus and starts the chip. Port and bus must have begun.
  void start();
  /// One turn of the loop.
  void poll() { console.poll(); }
  /// For the PC test.
  static const testkit::Row* table(size_t& rows);

  // ---------------------------------------------------------------- for the rows
  /// Tells the console what every transfer did. Driver and rows use the bus only through it.
  class ReportedBus final : public testkit::I2cBus {
   public:
    explicit ReportedBus(Opt4001Console& owner) : owner_(owner) {}
    testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) override;
    testkit::I2cResult probe(uint8_t address, uint32_t limitMs) override { return owner_.board.bus.probe(address, limitMs); }
    testkit::I2cReset reset(bool nineOnes = false) override { return owner_.board.bus.reset(nineOnes); }

   private:
    Opt4001Console& owner_;
  };

  const Opt4001Board board;
  const testkit::Identity identity;
  testkit::Console console;
  ReportedBus bus;
  OPT4001::OPT4001 sensor;
  uint32_t transfers = 0;             // of the bus, for "own poll"
  uint8_t address = board.address;    // for the next init
  uint8_t answered = board.address;   // where the last identity was right
  bool picoStar = board.picoStar;     // for the next init
};
