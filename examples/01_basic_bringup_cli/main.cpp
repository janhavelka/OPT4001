// Diagnostic console of the OPT4001 on Arduino. Its commands are in examples/common/Opt4001Console.cpp.
#include <Arduino.h>
#include <Wire.h>  // PlatformIO looks for libraries only in this folder

#include "../common/BoardConfig.h"
#include "../common/Opt4001Console.h"
#include "../common/testkit/testkit_i2c_port.h"
#include "../common/testkit/testkit_port.h"

namespace {
testkit::BoardPort port;
testkit::BoardI2c bus;
Opt4001Console console({port, bus, OPT4001::GIT_COMMIT, OPT4001::GIT_STATUS, board::INT_PIN, board::readPin, board::I2C_ADDRESS, board::PICOSTAR});
}  // namespace

void setup() {
  port.begin();
  board::beginIntPin();
  (void)bus.begin(board::I2C_SDA, board::I2C_SCL);  // the console tells an error
  console.start();
}

void loop() { console.poll(); }
