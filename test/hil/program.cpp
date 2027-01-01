// The shipped console with a model of the chip, as a program on stdin and stdout in real time. tools/test_opt4001_hil.py builds it.
// Use: program [settings file [word ...]]. The file gets a line with all settings at the start and after each change.
// Words: 0x44 another address, pico the other package, full both other addresses answer too, cover a person covers the sensor,
// used somebody has worked with the board before, quick only quick wake is on, slow a measurement takes a third longer, bright more light.
#include <cstdio>
#include <fstream>
#include <string>

#include "../FakeOpt4001.h"
#include "common/Opt4001Console.h"
#include "testkit_program.h"

namespace {

constexpr int INT_PIN = 4;  // as in docs/hil/bench.example.json
constexpr double ROOM_LUX = 300.0, BRIGHT_LUX = 600.0, COVERED_LUX = 3.0;

FakeOpt4001 chip;
testkit::ProgramPort port;
ModelBus bus(chip, port);

bool readIntPin(int, void*) {
  chip.setTime(uint64_t{port.now()} * 1000);
  return chip.intLevel();
}

/// Registers of the chip without the mode field of a single measurement, the level at INT, and what only the driver knows.
std::string settings(const OPT4001::OPT4001& driver) {
  const OPT4001::Config& all = driver.getConfig();
  const bool isSingle = (chip.reg[10] & 0x0030) != 0x0030;
  char line[160];
  std::snprintf(line, sizeof line, "config=%04x int=%04x low=%04x high=%04x level=%d started=%d dirty=%d addr=%02x pico=%d crc=%d clock=%d",
                chip.reg[10] & (isSingle ? 0xFFCFu : 0xFFFFu), chip.reg[11], chip.reg[8], chip.reg[9], chip.intLevel(), driver.isInitialized(), driver.hardwareConfigDirty(), all.i2cAddress,
                all.packageVariant == OPT4001::PackageVariant::PICOSTAR, all.verifyCrc, all.nowMs != nullptr);
  return line;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string name = argc > 1 ? argv[1] : "";
  bool hasPerson = false, isPico = false, isUsed = false, isQuick = false;
  double room = ROOM_LUX;
  for (int i = 2; i < argc; ++i) {
    const std::string word = argv[i];
    if (word == "0x44") chip.address = 0x44;
    if (word == "pico") isPico = true, chip.luxPerCode = 312.5e-6;
    if (word == "full") bus.others = {0x44, 0x45, 0x46};
    if (word == "cover") hasPerson = true;
    if (word == "used") isUsed = true;
    if (word == "quick") isQuick = true;
    if (word == "slow") chip.slowness = 4.0 / 3;
    if (word == "bright") room = BRIGHT_LUX;
  }
  // The person of the plan "cover" covers the sensor behind the first three measurements, and opens it three later.
  chip.light = [&] { return hasPerson && chip.measurements / 3 == 1 ? COVERED_LUX : room; };

  Opt4001Console console({port, bus, "3f9d2c41b07e5a6689fe01d2c3b4a5968770e1f2", "clean", isPico ? -1 : INT_PIN, readIntPin, chip.address, isPico});
  console.start();
  if (isUsed) {
    (void)console.sensor.configureMeasurement(OPT4001::Range::RANGE_2, OPT4001::ConversionTime::MS_50, OPT4001::Mode::CONTINUOUS, true);
    (void)console.sensor.setBurstMode(false);
    (void)console.sensor.setVerifyCrc(false);
    (void)console.sensor.setThresholds({0, 1}, {0, 2});
    (void)console.sensor.setIntDirection(OPT4001::IntDirection::PIN_INPUT);
  }
  if (isQuick) (void)console.sensor.setQuickWake(true);
  std::string last;
  port.run([&] {
    console.poll();
    if (name.empty()) return;
    const std::string line = settings(console.sensor);
    if (line == last) return;
    last = line;
    std::ofstream(name, std::ios::app) << line << "\n";
  });
}
