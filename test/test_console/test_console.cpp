// The shipped console with the driver and a model of the chip, typed by testkit_rig.h.
// After a wanted change: pio test -e native_console -a --write stores the new session and the new list in README.md.
#include <unity.h>

#include <cstring>
#include <fstream>

#include "../FakeOpt4001.h"
#include "../testkit/testkit_rig.h"
#include "common/Opt4001Bus.h"
#include "common/Opt4001Console.h"

using namespace testkit;

void setUp() {}
void tearDown() {}

namespace {

const std::string HERE = folderOf(__FILE__), ROOT = HERE + "../../";
constexpr uint32_t MEASURED_MS = 120;  // after this time a measurement with the default settings has ended
bool isWrite = false;

/// The message shows the end of the text, because there stands the end of the command.
void check(bool good, const std::string& what, const std::string& text = "") {
  if (!good) TEST_FAIL_MESSAGE((what + "\n" + text.substr(text.size() > 1200 ? text.size() - 1200 : 0)).c_str());
}
void checkHas(const std::string& text, const std::string& part, const std::string& what = "") { check(has(text, part), what + " wants: " + part, text); }
/// What stands last behind "key=".
std::string value(const std::string& text, const std::string& key) {
  const size_t at = text.rfind(key + "=");
  return at == std::string::npos ? "" : text.substr(at + key.size() + 1, text.find_first_of(", \n", at) - at - key.size() - 1);
}
Table table() {
  size_t count = 0;
  const Row* rows = Opt4001Console::table(count);
  return {rows, rows + count};
}

/// A new chip on a new board. One at a time, because the rows know only one console.
struct Bench {
  FakeOpt4001 chip;
  uint32_t ms = 1000;
  Rig rig{[this] { return ms; }, [this] { ++ms; }, [this] { console.poll(); }};
  ModelBus bus{chip, rig};
  Opt4001Console console;
  std::string startText;

  /// prepare changes chip and bus before the start.
  explicit Bench(const std::function<void(Bench&)>& prepare = nullptr, uint8_t address = 0x45, int intPin = 4,
                 const char* commit = "3f9d2c41b07e5a6689fe01d2c3b4a5968770e1f2", const char* gitStatus = "clean")
      : console({rig, bus, commit, gitStatus, intPin, intLevel, address}) {
    current = this;
    chip.address = address;
    if (prepare) prepare(*this);
    console.start();
    startText = rig.say("");
  }
  std::string say(const std::string& line, const Lines& during = {}) { return rig.say(line, during); }
  std::string say(const Lines& lines) {
    std::string text;
    for (const std::string& line : lines) text += rig.say(line);
    return text;
  }
  /// Registers 10, 11, 8 and 9, without the mode field of a single measurement.
  std::vector<uint16_t> settings() {
    chip.setTime(uint64_t{ms} * 1000);
    const unsigned mode = chip.reg[10] >> 4 & 3;
    return {static_cast<uint16_t>(mode == 3 ? chip.reg[10] : chip.reg[10] & 0xFFCF), chip.reg[11], chip.reg[8], chip.reg[9]};
  }
  /// Level at INT, now.
  bool level() {
    chip.setTime(uint64_t{ms} * 1000);
    return chip.intLevel();
  }
  /// From now on: so many transfers go well, and then so many end with a timeout.
  void fail(uint32_t after, bool chipHears = false, uint32_t failures = 1) {
    bus.failFrom = bus.transfers + after;
    bus.failures = failures;
    bus.chipHears = chipHears;
  }

 private:
  static bool intLevel(int, void*) { return current->level(); }
  static inline Bench* current = nullptr;
};

// ---------------------------------------------------------------- documents
void test_the_stored_session_has_every_row() {
  Bench b;
  TEST_ASSERT_EQUAL_STRING("", session(b.rig, b.startText, table(), HERE + "session.txt", isWrite).c_str());
}
void test_the_readme_has_the_list_of_the_console() {
  Bench b;
  TEST_ASSERT_EQUAL_STRING("", commandList(b.rig, ROOT + "README.md", isWrite).c_str());
}
void test_the_console_takes_the_commands_of_the_documents() {
  Bench b;
  TEST_ASSERT_EQUAL_STRING("", documented(b.rig, ROOT).c_str());
}

// ---------------------------------------------------------------- errors and stops
/// A setup that no start would give, so that a lost setting shows up.
const Lines SETUPS[] = {{"measure 3 2 power on", "int lux 10 1000 confirm", "int latch off confirm", "int faults 4 confirm", "int pol high confirm"},
                        {"measure 12 5 cont off", "i2c-burst off", "int cfg sample confirm", "int dir in"}};

uint32_t transfersOf(const Lines& before, const std::string& line, const Lines& during = {}) {
  Bench b;
  b.say(before);
  const uint32_t from = b.bus.transfers;
  const std::string text = b.say(line, during);
  check(!during.empty() || has(text, ": OK (0)"), line, text);
  return b.bus.transfers - from;
}
/// test(bench, n, where) on a new bench for each transfer n of the line, counted from its start.
template <class Test>
void atEveryTransfer(const Lines& before, const std::string& line, Test&& test) {
  const uint32_t count = transfersOf(before, line);
  check(count > 0, line + " does not use the bus");
  for (uint32_t n = 0; n < count; ++n) {
    Bench b;
    b.say(before);
    test(b, n, line + ", transfer " + std::to_string(n));
  }
}
/// The same with an error in this transfer. A write can have reached the chip, and only the answer was lost.
template <class Test>
void withEveryError(const Lines& before, const std::string& line, Test&& test) {
  for (const bool chipHears : {false, true}) {
    atEveryTransfer(before, line, [&](Bench& b, uint32_t n, const std::string& where) {
      b.fail(n, chipHears);
      test(b, where + (chipHears ? ", only the answer is lost" : ""));
    });
  }
}

void test_selftest_puts_everything_back_after_an_error() {
  for (const Lines& setup : SETUPS) {
    size_t red = 0;
    withEveryError(setup, "selftest", [&](Bench& b, const std::string& where) {
      const auto before = b.settings();
      const std::string text = b.say("selftest");
      // An error while the old settings are written may end well, but it stays visible as cleanup.
      check(has(text, "I2C_TIMEOUT") || has(text, "selftest: CONFIG_UNKNOWN"), where + " hides its error", text);
      red += has(text, "I2C_TIMEOUT");
      check(b.settings() == before, where + " leaves other settings", text);
      check(value(text, "restored") == "yes" || has(text, "effect=none"), where + " does not say restored", text);
      checkHas(b.say("status"), "settings may differ: no", where);
    });
    check(red > 20, "too few errors");
  }
}

void test_selftest_says_when_it_cannot_put_the_settings_back() {
  Bench b;
  b.say(SETUPS[0]);
  b.fail(12, false, 100000);
  const std::string text = b.say("selftest");
  checkHas(text, "I2C_TIMEOUT");
  checkHas(text, "restored=no");
  checkHas(text, "cleanup=I2C_TIMEOUT");
  b.bus.failures = 0;
  checkHas(b.say("recover"), "verified=yes");
}

/// Something outside hangs at INT. The light is once dark, once between the limits that the test uses, and once too bright.
void test_selftest_never_switches_int() {
  const Lines setups[] = {{},
                          {"int latch off confirm"},
                          {"int lux 10 1000 confirm"},
                          {"int lux 10 1000 confirm", "int latch off confirm"},
                          {"int cfg fifo confirm"},
                          {"int dir in"},
                          {"int pol high confirm"},
                          {"int pol high confirm", "int latch off confirm"},
                          {"int pol high confirm", "int lux 10 1000 confirm"},
                          {"int pol high confirm", "int cfg sample confirm"},
                          {"int dir in", "int pol high confirm"}};
  const auto run = [](Bench& b, const std::string& where) {
    const bool before = b.level();
    bool isQuiet = true;
    const auto old = b.bus.beforeTransfer;
    b.bus.beforeTransfer = [&, old](uint32_t transfer) {
      if (old) old(transfer);
      isQuiet = isQuiet && b.chip.intLevel() == before;
    };
    const std::string text = b.say("selftest");
    b.bus.beforeTransfer = nullptr;
    check(isQuiet, where + ": another level at INT during the test", text);
    check(b.level() == before, where + ": another level at INT after the test", text);
    return text;
  };
  for (const Lines& setup : setups) {
    for (const double lux : {0.0, 100.0, 200.0, 500000.0}) {
      const std::string where = (setup.empty() ? "default" : setup.front() + ", " + setup.back()) + " at " + std::to_string(lux) + " lx";
      const auto prepare = [&](Bench& b) {
        b.chip.light = [lux] { return lux; };
        b.say(setup);
      };
      // Nobody has measured since the end, so nothing is new.
      for (const char* line : {"sample", "try sample", "burst", "own read"}) {
        Bench b;
        prepare(b);
        checkHas(run(b, where), "restored=yes", where);
        check((b.chip.reg[12] & 15) == 0, where + " leaves flags");
        const std::string text = b.say(line, {"own poll 9", "cancel"});
        check(!has(text, "light: ") || has(text, "light: not read"), where + ": " + line + " shows a sample of the test", text);
      }
      if (lux < 200) continue;
      Bench counter;
      prepare(counter);
      const uint32_t from = counter.bus.transfers;
      counter.say("selftest");
      for (uint32_t n = 0; n < counter.bus.transfers - from; ++n) {
        for (const int kind : {0, 1, 2}) {  // the transfer is lost, its answer is lost, or a stop comes before it
          Bench b;
          prepare(b);
          const uint32_t at = b.bus.transfers + n;
          if (kind < 2) b.fail(n, kind == 1);
          else b.bus.beforeTransfer = [&b, at](uint32_t transfer) { transfer == at ? b.rig.type("cancel\n") : void(); };
          run(b, where + ", transfer " + std::to_string(n) + ", kind " + std::to_string(kind));
        }
      }
    }
  }
}

/// It would put other settings back than the ones it found.
void test_selftest_wants_known_settings() {
  for (const Lines& before : {Lines{"wreg 8 0x1234 confirm"}, Lines{"invalidate"}}) {
    Bench b;
    b.say(before);
    b.rig.wait(MEASURED_MS);
    const auto settings = b.settings();
    const std::string text = b.say("selftest");
    checkHas(text, "effect=none, ", before[0]);
    checkHas(text, "use recover first", before[0]);
    check(b.settings() == settings, before[0]);
    checkHas(b.say(Lines{"recover", "selftest"}), "restored=yes", before[0]);
  }
}

/// The chip at the address is another one: nothing may be written to it.
void test_selftest_writes_nothing_to_another_chip() {
  Bench b;
  b.chip.identity = 0x1234;
  const uint32_t writes = b.chip.writes;
  const std::string text = b.say("selftest");
  checkHas(text, "selftest: DEVICE_ID_MISMATCH (-)");
  checkHas(text, "at=identity");
  check(b.chip.writes == writes, "selftest writes", text);
}

void test_selftest_sees_a_wrong_check_sum() {
  Bench b;
  b.chip.badCheckSum = true;
  const std::string text = b.say("selftest");
  checkHas(text, "selftest: CRC_ERROR");
  checkHas(text, "restored=yes");
}

void test_a_stop_at_any_time_puts_everything_back() {
  for (const Lines& setup : SETUPS) {
    atEveryTransfer(setup, "selftest", [&](Bench& b, uint32_t n, const std::string& where) {
      const auto before = b.settings();
      const uint32_t stopAt = b.bus.transfers + n;
      b.bus.beforeTransfer = [&](uint32_t transfer) {
        if (transfer == stopAt) b.rig.type("cancel\n");
      };
      const std::string text = b.say("selftest");
      check(b.settings() == before, where + " leaves other settings", text);
      check(value(text, "restored") == "yes" || has(text, "effect=none"), where, text);
      checkHas(text, "cancel: OK (0)", where);
      check(count(text.substr(text.find("cancel: OK")), "\n  ") <= 1, where + " goes on with the next check", text);
      checkHas(b.say("status"), "settings may differ: no", where);
    });
  }
}

void test_selftest_survives_a_restart_of_the_chip() {
  atEveryTransfer(SETUPS[0], "selftest", [&](Bench& b, uint32_t n, const std::string& where) {
    const auto before = b.settings();
    const uint32_t restartAt = b.bus.transfers + n;
    b.bus.beforeTransfer = [&](uint32_t transfer) {
      if (transfer == restartAt) b.chip.reset();
    };
    const std::string text = b.say("selftest");
    check(b.settings() == before || has(text, "effect=none") || has(text, "restored=no"), where, text);
  });
}

bool changesSettings(const Row& row) {
  const std::string line = lineOf(row);
  return (row.cls == Class::Setting || row.cls == Class::Load) && line.rfind("own", 0) && line != "selftest" && line != "invalidate" && line != "end" &&
         line.rfind("crc", 0) && line.rfind("package", 0);
}

void test_a_failed_setting_is_told_and_recover_repairs_it() {
  for (const Row& row : table()) {
    if (!changesSettings(row)) continue;
    const std::string line = lineOf(row);
    withEveryError({}, line, [&](Bench& b, const std::string& where) {
      const uint32_t writes = b.chip.writes;
      const std::string text = b.say(line);
      checkHas(text, "I2C_TIMEOUT", where);
      check(b.chip.writes == writes || value(text, "verified") != "yes", where, text);
      checkHas(b.say(line == "init" ? "init" : "recover"), "verified=yes", where);
      checkHas(b.say("status"), "settings may differ: no", where);
    });
  }
}

/// The bus reports nothing, but one bit of one frame arrives wrong.
void test_a_wrong_bit_in_any_write_is_seen() {
  size_t found = 0;
  for (const Row& row : table()) {
    if (!changesSettings(row)) continue;
    const std::string line = lineOf(row);
    const uint32_t writes = [&] {
      Bench b;
      const uint32_t before = b.chip.writes;
      b.say(line);
      return b.chip.writes - before;
    }();
    for (uint32_t n = 0; n < writes; ++n) {
      Bench b;
      b.chip.wrongWrite = b.chip.writes + n;
      const std::string text = b.say(line), where = line + ", write " + std::to_string(n);
      check(value(text, "verified") == "no" && has(text, "[E] "), where, text);
      checkHas(b.say("recover"), "verified=yes", where);
      ++found;
    }
  }
  check(found > 40, "too few writes");
}

/// Every job of the owner style, moved by hand, with an error or a stop at each step.
void test_jobs_by_hand_end_with_the_error_or_the_stop() {
  for (const std::string line : {"own attach", "own read", "own burst", "own measure 12 3 cont on", "own reset confirm"}) {
    const std::string name = line.substr(0, line.find(' ', 4));
    const auto prepare = [&](Bench& b) {
      b.say(line == "own attach" ? "own bind" : "mode cont");
      b.rig.wait(500);
    };
    Bench good;
    prepare(good);
    checkHas(good.say(line, Lines(12, "own poll 1")), name + ": OK (0)", line);
    for (uint32_t n = 0; n < 6; ++n) {
      Bench b;
      prepare(b);
      b.fail(n);
      const std::string failed = b.say(line, Lines(200, "own poll 1"));
      check(!has(failed, "I2C_TIMEOUT") || has(failed, name + ": I2C_TIMEOUT"), line, failed);
      check(n || has(failed, "I2C_TIMEOUT"), line + " hides the first error", failed);

      Bench c;
      prepare(c);
      Lines during(n, "own poll 1");
      during.push_back("cancel");
      const std::string stopped = c.say(line, during);
      check(n > 1 || has(stopped, "CANCELLED (-)"), line, stopped);  // later it may have ended before
      checkHas(c.say("own"), "driver_job: no", line);
      checkHas(c.say("init"), "verified=yes", line + stopped);
      checkHas(c.say("read"), "light: 99.998500 lx", line);
    }
  }
}

void test_one_lost_transfer_never_blocks_the_console() {
  const Lines starts[] = {{}, {"mode cont"}, {"start"}, {"start forced"}, {"invalidate"}, {"wreg 10 0x3238 confirm"}, {"wreg 8 0x1234 confirm"}, {"busreset confirm"}, {"config write 0x3018 confirm"}};
  Lines lines = {"read", "read 3", "stress 3", "start", "sample", "ready", "burst"};
  for (const Row& row : table()) {
    if (row.cls == Class::Setting || row.cls == Class::Load) lines.push_back(lineOf(row));
  }
  size_t errors = 0;
  for (const Lines& start : starts) {
    for (const std::string& line : lines) {
      const Lines during(has(line, "own") ? 12 : 0, "own poll 3");
      const uint32_t count = transfersOf(start, line, during.empty() ? Lines{"status"} : during);
      for (uint32_t i = 0; i < 2 * count; ++i) {
        Bench b;
        b.say(start);
        b.fail(i / 2, i & 1);
        const std::string text = b.say(line, during);
        const std::string where = (start.empty() ? line : start.back() + ", " + line) + " with an error at transfer " + std::to_string(i / 2);
        errors += has(text, "[E]");
        check(!b.console.sensor.pollBusy(), where + " leaves a job open", text);
        checkHas(b.say("int dir in"), "int dir: OK (0), detail=0, effect=changed, verified=yes", where);
        if (!b.console.sensor.isInitialized()) b.say("init");
        checkHas(b.say("recover"), "recover: OK (0)", where);
        checkHas(b.say(Lines{"init", "read"}), "light: 99.998500 lx", where);
      }
    }
  }
  check(errors > 500, "too few errors");
}

/// The mode field never goes back, so the time of the call is over while the measurement runs.
void test_a_chip_that_stays_busy_does_not_block_the_console() {
  for (const std::string line : {"read", "read 3", "read forced", "selftest"}) {
    Bench b;
    b.chip.keepsRunning = true;
    checkHas(b.say(line), ": TIMEOUT", line);
    b.chip.keepsRunning = false;
    checkHas(b.say("recover"), "recover: OK (0)", line);
    checkHas(b.say("read"), "light: 99.998500 lx", line);
  }
}

void test_reading_goes_on_after_an_error() {
  for (const std::string line : {"read 5", "stress 5"}) {
    Bench b;
    b.fail(4);
    const std::string text = b.say(line);
    checkHas(text, ": I2C_TIMEOUT", line);
    checkHas(text, "ok=4, failed=1", line);
  }
  Bench b;
  const uint32_t first = b.chip.measurements;
  b.bus.beforeTransfer = [&](uint32_t) { b.chip.badCheckSum = b.chip.measurements == first + 1; };
  const std::string text = b.say("read 5");
  checkHas(text, "read: CRC_ERROR");
  checkHas(text, "failed=1");
}

void test_reading_never_changes_the_settings() {
  for (const Lines& before : {Lines{"wreg 11 0x8001 confirm"}, Lines{"busreset confirm"}, Lines{"wreg 8 0x1234 confirm"}, Lines{"mode cont"}, Lines{"invalidate"}, SETUPS[0], SETUPS[1]}) {
    for (const Row& row : table()) {
      if (row.cls != Class::Cached && row.cls != Class::Read && row.cls != Class::Clears) continue;
      const std::string line = row.name == std::string_view("stress") ? "stress 3" : lineOf(row);
      Bench b;
      b.say(before);
      const auto settings = b.settings();
      (void)b.say(line, has(line, "own ") ? Lines(3, "own poll 3") : Lines{});
      check(b.settings() == settings, line + " writes after " + before.back());
    }
  }
}

void test_reading_jobs_stop() {
  for (const std::string line : {"read 200", "stress 5000", "scan"}) {
    Bench b;
    const std::string text = b.say(line + "\ncancel");  // typed at once
    checkHas(text, "cancel: OK (0), detail=0, effect=none, stopped=" + line.substr(0, line.find(' ')), line);
    checkHas(text, "CANCELLED (-)", line);
    checkHas(b.say("read"), "light: 99.998500 lx", line);
  }
}

// ---------------------------------------------------------------- a chip that is not there
/// The next transfer after the stop would be seconds later, and the off command may not wait for it.
void test_a_slow_measurement_stops_at_once() {
  for (const std::string line : {"read", "read forced", "read 5", "stress 5"}) {
    Bench b;
    b.say("ctime 11");
    uint32_t transfers = b.bus.transfers, begin = b.ms;
    checkHas(b.say(line, {"cancel"}), "CANCELLED (-)", line);
    check(b.bus.transfers == transfers + 1, line + " goes on after cancel");
    check(b.ms - begin < 300, line + " ends late");
    checkHas(b.say("read"), "light: 99.99", line);

    transfers = b.bus.transfers;
    begin = b.ms;
    bool isOff = false;
    b.bus.beforeTransfer = [&](uint32_t transfer) {
      if (transfer == transfers + 2) isOff = !(b.chip.reg[11] & 0x10);
    };
    checkHas(b.say(line, {"int dir in"}), "stopped by int dir", line);
    check(isOff && b.ms - begin < 300, line + ": INT goes off late");
  }
}

void test_without_a_chip_every_command_ends_and_none_invents_a_value() {
  for (const Row& row : table()) {
    Bench b([](Bench& x) { x.chip.isDead = true; });
    checkHas(b.startText, "[E] init: I2C_ERROR (3), detail=-1, effect=", row.name);
    const std::string line = lineOf(row), text = b.say(line, {"cancel"});
    const Lines withoutBus = {"invalidate", "own bind", "own unbind", "own poll 1", "busrecover confirm", "crc on", "package use sot", "end"};
    if (row.cls != Class::Cached && !std::count(withoutBus.begin(), withoutBus.end(), line)) check(has(text, "[E] "), line + " says nothing about the missing chip", text);
    for (const char* invented : {"light: 0", "light: 9", "codes: ", "value: 0x"}) check(row.cls == Class::Cached || !has(text, invented) || has(text, "not read"), line, text);
  }
  Bench b([](Bench& x) { x.chip.isDead = true; });
  checkHas(b.say("scan"), "scan: I2C_TIMEOUT");
  b.chip.isDead = false;
  checkHas(b.say(Lines{"init", "read"}), "light: 99.998500 lx");
}

void test_a_stuck_bus_is_told_at_the_start() {
  Bench b([](Bench& x) { x.bus.lines = I2cLines::SdaLow; });
  checkHas(b.startText, "init: I2C_BUS");
  checkHas(b.startText, "effect=unknown, verified=no, SDA stays low");
  checkHas(b.say("busrecover confirm"), "I2C_BUS");
  b.bus.lines = I2cLines::Free;
  checkHas(b.say(Lines{"busrecover confirm", "init"}), "init: OK (0)");
}

void test_another_chip_at_the_address_is_told_at_the_start() {
  Bench b([](Bench& x) { x.chip.identity = 0x1234; });
  checkHas(b.startText, "[E] init: DEVICE_ID_MISMATCH");
  check(b.chip.writes == 0, "the start writes to another chip");
}

void test_a_restart_of_the_chip_is_visible_and_recover_repairs_it() {
  Bench b;
  b.say(SETUPS[0]);
  const auto before = b.settings();
  b.chip.reset();
  checkHas(b.say("config"), "range: auto\n  ctime: 8");
  checkHas(b.say("status"), "settings may differ: yes");
  checkHas(b.say("recover"), "verified=yes");
  check(b.settings() == before, "recover forgets settings");
}

// ---------------------------------------------------------------- values
void test_overload_and_saturation_stand_beside_the_light() {
  Bench b;
  b.say("range 0");
  b.chip.light = [] { return 5000.0; };
  for (const char* line : {"read", "read 2"}) {
    const std::string text = b.say(line);
    checkHas(text, "458.748500 lx", line);
    checkHas(text, "saturated: yes", line);
    checkHas(text, "overload: yes", line);
  }
  checkHas(b.say("stress 3"), "overload=3, saturated=3");
  b.chip.light = [] { return 50.0; };
  const std::string text = b.say("read");
  checkHas(text, "saturated: no\n  overload: no");
}

/// A short measurement fills the low bits with zeros, so the full value is not always 0xFFFFF.
void test_saturation_is_seen_with_every_conversion_time() {
  for (int time = 0; time <= 11; ++time) {
    Bench b;
    b.say(Lines{"ctime " + std::to_string(time), "range 0"});
    b.chip.light = [] { return 5000.0; };
    checkHas(b.say("read"), "saturated: yes", std::to_string(time));
    b.chip.light = [] { return 450.0; };
    checkHas(b.say("read"), "saturated: no", std::to_string(time));
  }
}

/// The ranges 9 to 15 do not exist. The check sum is right, the driver stores the sample with an error.
void test_a_sample_without_a_range_has_no_light() {
  for (unsigned e = 9; e <= 15; ++e) {
    for (const char* line : {"sample", "value lux", "value milli", "value micro", "try sample", "try lux", "latest", "slot 0", "burst", "read"}) {
      Bench b;
      b.say("start");
      b.rig.wait(MEASURED_MS);
      const auto spoil = [&b, e] {
        b.chip.reg[0] = static_cast<uint16_t>(e << 12 | (b.chip.reg[0] & 0x0FFF));
        b.chip.reg[1] = static_cast<uint16_t>((b.chip.reg[1] & 0xFFF0) | FakeOpt4001::checkSum(e, (b.chip.reg[0] & 0x0FFFu) << 8 | b.chip.reg[1] >> 8, b.chip.reg[1] >> 4 & 15));
      };
      b.bus.beforeTransfer = [&](uint32_t) { spoil(); };
      const Lines texts = {b.say(line), b.say("last"), b.say("last burst")};
      checkHas(texts[0], ": CRC_ERROR", line);
      for (const std::string& text : texts) check(!has(text, "light: ") || (has(text, "light: not read") && !has(text, " lx")), std::string(line) + " invents a light", text);
      if (!has(line, "burst")) checkHas(texts[1], "last: CRC_ERROR", line);
      check(!has(line, "burst") || has(texts[2], "last burst: CRC_ERROR"), line, texts[2]);
    }
  }
}

/// Neither own bind nor own attach gives the driver a clock.
void test_reading_works_without_a_clock() {
  Bench b;
  b.say("own bind");
  b.say("own attach", Lines(9, "own poll 9"));
  checkHas(b.say("own"), "clock: no");
  checkHas(b.say("read"), "light: 99.998500 lx");
  checkHas(b.say("stress 3"), "ok=3, failed=0");
}

/// tick() has no result of its own.
void test_try_shows_the_error_of_its_turn() {
  for (const char* line : {"try sample", "try lux"}) {
    Bench b;
    b.say("start");
    b.rig.wait(MEASURED_MS);
    b.fail(0);
    const std::string text = b.say(line);
    checkHas(text, "try: I2C_TIMEOUT", line);
    checkHas(text, "new: not read", line);
    b.rig.wait(MEASURED_MS);
    checkHas(b.say(line), "new: yes", line);
  }
}

void test_config_shows_the_chip_and_settings_the_driver() {
  Bench b;
  b.say("wreg 10 0x0008 confirm");
  checkHas(b.say("config"), "range: 0\n  ctime: 0");
  checkHas(b.say("settings"), "range: auto\n  ctime: 8");
}

/// "diag" and "int th" of the old console overwrote the limits that recover writes.
void test_looking_never_changes_what_recover_writes() {
  Bench b;
  b.say("int th 0x1100 0x2200 confirm");
  b.say("wreg 8 0x0123 confirm");
  for (const Row& row : table()) {
    if (row.cls == Class::Cached || row.cls == Class::Read || row.cls == Class::Clears) (void)b.say(lineOf(row), {"cancel"});
  }
  checkHas(b.say("recover"), "verified=yes");
  check(b.chip.reg[8] == 0x1100 && b.chip.reg[9] == 0x2200, "other limits");
}

void test_each_int_command_changes_only_what_it_names() {
  const struct {
    const char* line;
    int reg;
    uint16_t bits;
  } CASES[] = {{"int dir in", 11, 0x0010},
               {"int dir out confirm", 11, 0x0010},
               {"int cfg limits confirm", 11, 0x000C},
               {"int cfg sample confirm", 11, 0x000C},
               {"int cfg fifo confirm", 11, 0x000C},
               {"int pol low confirm", 10, 0x0004},
               {"int pol high confirm", 10, 0x0004},
               {"int latch off confirm", 10, 0x0008},
               {"int latch on confirm", 10, 0x0008},
               {"int faults 8 confirm", 10, 0x0003},
               {"int th 0x1234 0x8765 confirm", 8, 0xFFFF},
               {"int lux 1 2 confirm", 8, 0xFFFF},
               {"int default confirm", 8, 0xFFFF}};
  for (const Lines& setup : SETUPS) {
    for (const auto& c : CASES) {
      if (&setup == SETUPS && !std::strcmp(c.line, "int dir in")) continue;  // active high, see test_int_dir_in_holds_an_active_high_line_low
      Bench b;
      b.say(setup);
      const auto before = b.settings();
      checkHas(b.say(c.line), "verified=yes", c.line);
      const auto after = b.settings();
      const bool isLimits = c.reg == 8;
      check(((before[0] ^ after[0]) & ~(c.reg == 10 ? c.bits : 0)) == 0, std::string(c.line) + " changes register 10");
      check(((before[1] ^ after[1]) & ~(c.reg == 11 ? c.bits : 0)) == 0, std::string(c.line) + " changes register 11");
      check(isLimits || (before[2] == after[2] && before[3] == after[3]), std::string(c.line) + " changes the limits");
    }
  }
}

/// The write was acknowledged, but the chip has another value.
void test_a_wrong_read_back_is_told() {
  for (const char* line : {"wreg 8 0x1234 confirm", "config write 0x3208 confirm", "range 1", "busreset confirm", "init", "int dir in", "end"}) {
    Bench b;
    b.chip.readXor[has(line, "wreg") ? 8 : has(line, "int") ? 11 : 10] = has(line, "end") ? 0x0010 : 0x0400;
    const std::string text = b.say(line);
    checkHas(text, "READBACK_MISMATCH (-)", line);
    checkHas(text, "effect=changed, verified=no", line);
  }
  for (const char* line : {"own attach", "own measure 3 2 power on", "own reset confirm"}) {
    Bench b;
    if (has(line, "attach")) b.say("own bind");
    b.chip.readXor[10] = 0x0400;
    checkHas(b.say(line, Lines(9, "own poll 9")), "READBACK_MISMATCH (-)", line);
  }
  Bench once;  // a single measurement is no continuous one
  once.chip.readXor[10] = 0x0020;
  checkHas(once.say("config write 0x3218 confirm"), "READBACK_MISMATCH (-)");
  Bench unbound;
  unbound.say("own unbind");
  unbound.chip.readXor[11] = 0x1000;
  checkHas(unbound.say("int dir in"), "READBACK_MISMATCH (-)");
}

/// The test runner starts with it after a lost port, also if a case had stopped the driver.
void test_probe_works_in_every_state() {
  for (const Lines& before : {Lines{}, Lines{"own unbind"}, Lines{"own bind"}, Lines{"end"}, Lines{"busreset confirm"}, Lines{"invalidate"}, Lines{"addr 0x44", "init"}}) {
    Bench b;
    b.say(before);
    checkHas(b.say("probe"), "OPT4001 at: 0x45", before.empty() ? "" : before.back());
    b.chip.identity = 0x1234;
    checkHas(b.say("probe"), "DEVICE_ID_MISMATCH");
  }
}

void test_probe_and_config_change_nothing() {
  Bench b;
  b.say(SETUPS[1]);
  const auto before = b.settings();
  const uint32_t writes = b.chip.writes;
  checkHas(b.say("probe"), "OPT4001 at: 0x45");
  checkHas(b.say("probe 0x46"), "I2C_NACK_ADDR");
  checkHas(b.say("id"), "identity: 0x0121");
  b.say("config");
  check(b.settings() == before && b.chip.writes == writes, "looking writes");
  checkHas(b.say("status"), "settings may differ: no");
}

/// Many calls of the driver look at FLAGS, but only as long as it has not seen a sample. That clears them, and lets INT go.
void test_every_read_of_the_flags_is_told() {
  size_t told = 0;
  for (const Lines& before : {Lines{"mode cont"}, Lines{"mode cont", "i2c-burst off"}, Lines{"start"}, Lines{"int on limits 10 50 confirm", "mode cont"}}) {
    for (const Row& row : table()) {
      if (row.cls == Class::Cached || row.cls >= Class::Setting) continue;
      const std::string line = lineOf(row);
      if (has(line, "read 10") || has(line, "stress")) continue;  // as read
      const auto run = [&](uint32_t failAt, std::string& text) {
        Bench b;
        b.say(before);
        b.rig.wait(MEASURED_MS);
        const uint32_t reads = b.chip.flagReads, from = b.bus.transfers;
        if (failAt != ~0u) b.fail(failAt, true);
        text = b.say(line, {"own poll 9", "own poll 9", "cancel"});
        if (b.chip.flagReads != reads) {
          check(!has(text, ", effect=none"), before.back() + ", " + line + " does not tell that it has read the flags", text);
          ++told;
        }
        return b.bus.transfers - from;
      };
      std::string text;
      for (uint32_t n = run(~0u, text); n-- > 0;) (void)run(n, text);
    }
  }
  check(told > 50, "too few reads of the flags");
  Bench b;
  b.say("mode cont");
  b.rig.wait(MEASURED_MS);
  checkHas(b.say("sample"), "sample: OK (0), detail=0, effect=changed");
  b.rig.wait(MEASURED_MS);
  checkHas(b.say("sample"), "sample: OK (0), detail=0, effect=none");  // now it knows the counter
  b.fail(0, true);
  checkHas(b.say("flags"), "flags: I2C_TIMEOUT (14), detail=263, effect=unknown");
}

// ---------------------------------------------------------------- bus and INT
/// addr and package only select. They started the driver and lost a running job.
void test_addr_and_package_change_only_the_next_init() {
  Bench b;
  const uint32_t before = b.bus.transfers;
  checkHas(b.say("addr 0x44"), "selected: 0x44\n  package: sot\n  used: 0x45");
  checkHas(b.say("package pico"), "package: pico");
  checkHas(b.say("settings"), "package: sot");
  check(b.bus.transfers == before, "addr uses the bus");
  checkHas(b.say(Lines{"addr 0x45", "init", "settings"}), "package: pico");
  checkHas(b.say("read"), "light: 71.427500 lx");  // the same codes mean less light
}

/// Only the last word "confirm" lets INT switch something.
void test_what_switches_something_asks_first() {
  for (const Row& row : table()) {
    if (!needsConfirm(row.cls)) continue;
    Bench b;
    const uint32_t before = b.bus.transfers;
    std::string line = lineOf(row);
    line.erase(line.rfind(" confirm"));
    const std::string text = b.say(line);
    checkHas(text, "CONFIRM_MISSING", line);
    checkHas(text, "[W] would change: ", line);
    check(b.bus.transfers == before, line + " uses the bus without confirm");
  }
}

/// "reset aply" sent a reset to every device of the bus.
void test_a_wrong_word_never_resets_the_bus() {
  for (const char* line : {"reset", "reset apply", "reset confirm", "busreset aply confirm", "busreset apply", "busreset app", "busreset 1 confirm", "own reset"}) {
    Bench b;
    b.say("range 3");
    const uint32_t before = b.bus.transfers;
    checkHas(b.say(line), "[E] ", line);
    check(b.bus.transfers == before, std::string(line) + " uses the bus");
  }
}

void test_int_dir_in_never_asks_and_ends_a_job() {
  Bench b;
  for (const std::string job : {"stress 5000", "selftest", "own measure 12 8 cont off", "own reset confirm"}) {
    b.say("init");
    const std::string text = b.say(job, {"int dir in"});
    checkHas(text, "stopped by int dir", job);
    checkHas(text, "int dir: OK (0), detail=0, effect=changed, verified=yes, int_line=released", job);
    check((b.chip.reg[11] & 0x10) == 0, "INT is still an output after " + job);
  }
}

/// Between them are writes that keep INT on. And a second write would come too late if the first one is not for INT.
void test_int_dir_in_switches_off_first() {
  for (const Lines& before : {Lines{"int on limits 10 50 confirm", "start"}, Lines{"mode cont"}, Lines{"int on fifo confirm"}}) {
    Bench b;
    b.say(before);
    b.rig.wait(MEASURED_MS);
    const uint32_t first = b.bus.transfers;
    bool isOff = false;
    b.bus.beforeTransfer = [&](uint32_t transfer) {
      if (transfer == first + 1) isOff = !(b.chip.reg[11] & 0x10);
    };
    const std::string text = b.say("int dir in");
    check(isOff, "int dir in has written something else first after " + before.back(), text);
    checkHas(text, "int_line=released", before.back());
  }
}

/// INT is an open drain output. If active is high, letting go would switch the load on.
void test_int_dir_in_holds_an_active_high_line_low() {
  for (const Lines& before : {Lines{"int on limits 10 50 confirm", "int pol high confirm"}, Lines{"int on limits 10 50 confirm", "int pol high confirm", "int latch off confirm"}, Lines{"int cfg sample confirm", "int pol high confirm"},
                              Lines{"int pol high confirm", "intcfg write 0x8001 confirm"}}) {
    for (const Lines& state : {Lines{}, Lines{"mode cont"}, Lines{"end"}, Lines{"own unbind"}, Lines{"own bind"}}) {
      const std::string where = before.back() + (state.empty() ? "" : ", " + state.back());
      Bench b;
      b.say(before);
      b.say("start");
      b.rig.wait(MEASURED_MS);
      b.say(state);
      const unsigned burst = b.chip.reg[11] & 1;
      const std::string text = b.say("int dir in");
      check(!b.level(), where + ": the pull-up makes INT active", text);
      checkHas(text, "effect=changed, verified=yes, int_line=held_low", where);
      check((b.chip.reg[11] & 1) == burst, where + " changes the burst bit");
      if (state.size() && state[0] != "mode cont") continue;
      b.say("start");
      b.rig.wait(2 * MEASURED_MS);
      check(!b.level(), where + ": the light makes INT active again");
      checkHas(b.say("status"), "settings may differ: no", where);
    }
  }
  Bench raw;  // the driver knows nothing of it
  checkHas(raw.say(Lines{"wreg 10 0x320C confirm", "int dir in"}), "int_line=held_low");
  check(!raw.level(), "after a raw write the pull-up makes INT active");
}

/// A latched alert stays in the chip. The next output would show it without "confirm".
void test_no_old_alert_comes_back_after_int_dir_in() {
  for (const Lines& before : {Lines{}, Lines{"end"}, Lines{"own unbind"}, Lines{"own bind"}, Lines{"invalidate"}}) {
    const auto prepare = [&](Bench& b) {
      b.say(Lines{"int on limits 10 50 confirm", "start"});
      b.rig.wait(MEASURED_MS);
      check(!b.level(), "no alert");
      b.say(before);
      checkHas(b.say("int dir in"), "verified=yes");
      check(b.level(), "INT stays active");
    };
    for (const Lines& next : {Lines{"init"}, Lines{"own bind", "own attach"}, Lines{"own attach"}}) {
      Bench b;
      prepare(b);
      for (const std::string& line : next) {
        const std::string text = b.say(line, Lines(has(line, "attach") ? 9 : 0, "own poll 9"));
        if (next.size() == 1 && line == "own attach") check(!(b.chip.reg[11] & 0x10), "own attach makes INT an output again", text);
        check(b.level(), line + " shows the old alert", text);
      }
    }
    Bench old;
    prepare(old);
    Bench restarted([&](Bench& b) { b.chip = old.chip; });  // only the ESP32
    checkHas(restarted.startText, "init: OK (0)");
    check(restarted.level(), "a restart shows the old alert");
  }
}

/// Without the driver it asks for the identity first.
void test_int_dir_in_writes_nothing_to_another_chip() {
  for (const Lines& before : {Lines{"own unbind"}, Lines{"own bind"}, Lines{"end"}}) {
    for (const uint8_t address : {0x45, 0x44}) {  // 0x44: it stands there, and the OPT4001 is gone
      Bench b;
      b.say(before);
      b.chip.identity = 0x1234;
      b.chip.address = address;
      if (address == 0x44) b.say(Lines{"addr 0x44", "init", "scan"});
      const uint32_t writes = b.chip.writes;
      const std::string text = b.say("int dir in");
      check(b.chip.writes == writes, before.back() + ": int dir in writes to another chip", text);
      checkHas(text, address == 0x45 ? "int dir: DEVICE_ID_MISMATCH" : "int dir: I2C_ERROR");
      checkHas(text, "effect=none");
    }
  }
}

/// The runner ends a load with it. The driver refuses a setting while it is not started.
void test_int_dir_in_works_in_every_state() {
  for (const Lines& before : {Lines{"int on limits 10 1000 confirm"}, Lines{"int on sample confirm"}, Lines{"wreg 11 0x801D confirm"}, Lines{"intcfg write 0x8015 confirm"}, Lines{"invalidate"},
                              Lines{"ctime 11", "start"}, Lines{"mode cont"}, Lines{"powerdown"}, Lines{"wreg 8 0x1234 confirm"}, Lines{"own unbind"}, Lines{"own bind"}, Lines{"end"},
                              Lines{"busreset confirm"}, Lines{"addr 0x44", "init"}, Lines{"addr 0x44", "own bind", "probe 0x45"}}) {
    Bench b;
    b.say(before);
    check(b.chip.reg[11] & 0x10, before.back() + " does not leave INT on");
    checkHas(b.say("int dir in"), "int dir: OK (0), detail=0, effect=changed, verified=yes", before.back());
    check((b.chip.reg[11] & 0x10) == 0, "INT is still an output after " + before.back());
  }
  Bench stopped;
  stopped.say({"int on fifo confirm", "i2c-burst off", "end", "int dir in"});
  check(stopped.chip.reg[11] == 0x800C, "Another bit of register 11 has changed");
}

void test_alert_tells_who_holds_int() {
  Bench b;
  b.say("int on limits 10 50 confirm");
  checkHas(b.say("int"), "INT is active: no");
  checkHas(b.say("alert confirm"), "alert: I2C_ERROR (3), detail=-1, effect=none");  // nobody holds INT
  for (const bool isHigh : {true, false}) {
    b.chip.light = [isHigh] { return isHigh ? 100.0 : 5.0; };
    checkHas(b.say("start"), "start: OK (0)");
    b.rig.wait(MEASURED_MS);
    checkHas(b.say("int"), "INT is active: yes");
    checkHas(b.say("alert confirm"), std::string("addr: 0x45\n  side: ") + (isHigh ? "high" : "low"));
    checkHas(b.say("int"), "INT is active: no");
    checkHas(b.say("sample"), "sample: OK (0)");
    checkHas(b.say("flags"), isHigh ? "above_high: yes\n  below_low: no" : "above_high: no\n  below_low: yes");
  }
  b.say("start");
  b.rig.wait(MEASURED_MS);
  b.fail(0, true);
  checkHas(b.say("alert confirm"), "alert: I2C_TIMEOUT (14), detail=263, effect=unknown");
}

void test_int_says_when_it_has_no_wire() {
  Bench b(nullptr, 0x45, -1);
  checkHas(b.say("int"), "[E] int: ");
  checkHas(b.say("settings"), "int_level: none");
}

void test_the_board_chooses_the_address_of_the_start() {
  Bench b(nullptr, 0x44);
  checkHas(b.startText, "init: OK (0)");
  checkHas(b.say("addr"), "selected: 0x44\n  package: sot\n  used: 0x44");
  checkHas(b.say("read"), "light: 99.998500 lx");
}

/// What scripts/generate_version.py has put into this build. The test runner compares all 40 digits with its checkout.
void test_version_shows_the_whole_commit_of_the_build() {
  Bench b(nullptr, 0x45, 4, OPT4001::GIT_COMMIT, OPT4001::GIT_STATUS);
  const std::string text = b.say("version"), key = "commit: ";
  const size_t at = text.find(key) + key.size();
  const std::string commit = text.substr(at, text.find('\n', at) - at);
  const bool isWhole = commit.size() == 40 && commit.find_first_not_of("0123456789abcdef") == std::string::npos;
  const bool isCheckout = std::ifstream(ROOT + ".git/HEAD").good();
  check(isWhole || (commit == "unknown" && !isCheckout), "the commit is " + commit, text);
}
void test_the_bus_adapter_tells_every_cause() {
  using OPT4001::Err;
  const struct {
    I2cCause cause;
    bool sent;
    Err expected;
  } CASES[] = {{I2cCause::Ok, true, Err::OK},          {I2cCause::Nack, true, Err::I2C_NACK_ADDR},     {I2cCause::Timeout, true, Err::I2C_TIMEOUT},
               {I2cCause::Error, true, Err::I2C_ERROR}, {I2cCause::Timeout, false, Err::I2C_TIMEOUT}, {I2cCause::Error, false, Err::INVALID_PARAM}};
  for (const auto& c : CASES) {
    I2cResult r;
    r.cause = c.cause;
    r.sent = c.sent;
    r.raw = 77;
    const OPT4001::Status s = opt4001_bus::answer(r);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.expected), static_cast<uint8_t>(s.code));
    TEST_ASSERT_EQUAL_INT32(s.ok() ? 0 : 77, s.detail);
  }
}

}  // namespace

int main(int argc, char** argv) {
  isWrite = argc > 1 && std::string(argv[1]) == "--write";
  UNITY_BEGIN();
  RUN_TEST(test_the_stored_session_has_every_row);
  RUN_TEST(test_the_readme_has_the_list_of_the_console);
  RUN_TEST(test_the_console_takes_the_commands_of_the_documents);
  RUN_TEST(test_selftest_puts_everything_back_after_an_error);
  RUN_TEST(test_selftest_says_when_it_cannot_put_the_settings_back);
  RUN_TEST(test_selftest_never_switches_int);
  RUN_TEST(test_selftest_wants_known_settings);
  RUN_TEST(test_selftest_writes_nothing_to_another_chip);
  RUN_TEST(test_selftest_sees_a_wrong_check_sum);
  RUN_TEST(test_a_stop_at_any_time_puts_everything_back);
  RUN_TEST(test_selftest_survives_a_restart_of_the_chip);
  RUN_TEST(test_a_failed_setting_is_told_and_recover_repairs_it);
  RUN_TEST(test_a_wrong_bit_in_any_write_is_seen);
  RUN_TEST(test_jobs_by_hand_end_with_the_error_or_the_stop);
  RUN_TEST(test_one_lost_transfer_never_blocks_the_console);
  RUN_TEST(test_a_chip_that_stays_busy_does_not_block_the_console);
  RUN_TEST(test_reading_goes_on_after_an_error);
  RUN_TEST(test_reading_never_changes_the_settings);
  RUN_TEST(test_reading_jobs_stop);
  RUN_TEST(test_a_slow_measurement_stops_at_once);
  RUN_TEST(test_without_a_chip_every_command_ends_and_none_invents_a_value);
  RUN_TEST(test_a_stuck_bus_is_told_at_the_start);
  RUN_TEST(test_another_chip_at_the_address_is_told_at_the_start);
  RUN_TEST(test_a_restart_of_the_chip_is_visible_and_recover_repairs_it);
  RUN_TEST(test_overload_and_saturation_stand_beside_the_light);
  RUN_TEST(test_saturation_is_seen_with_every_conversion_time);
  RUN_TEST(test_a_sample_without_a_range_has_no_light);
  RUN_TEST(test_reading_works_without_a_clock);
  RUN_TEST(test_try_shows_the_error_of_its_turn);
  RUN_TEST(test_config_shows_the_chip_and_settings_the_driver);
  RUN_TEST(test_looking_never_changes_what_recover_writes);
  RUN_TEST(test_each_int_command_changes_only_what_it_names);
  RUN_TEST(test_a_wrong_read_back_is_told);
  RUN_TEST(test_probe_works_in_every_state);
  RUN_TEST(test_probe_and_config_change_nothing);
  RUN_TEST(test_every_read_of_the_flags_is_told);
  RUN_TEST(test_addr_and_package_change_only_the_next_init);
  RUN_TEST(test_what_switches_something_asks_first);
  RUN_TEST(test_a_wrong_word_never_resets_the_bus);
  RUN_TEST(test_int_dir_in_never_asks_and_ends_a_job);
  RUN_TEST(test_int_dir_in_works_in_every_state);
  RUN_TEST(test_int_dir_in_switches_off_first);
  RUN_TEST(test_int_dir_in_holds_an_active_high_line_low);
  RUN_TEST(test_no_old_alert_comes_back_after_int_dir_in);
  RUN_TEST(test_int_dir_in_writes_nothing_to_another_chip);
  RUN_TEST(test_alert_tells_who_holds_int);
  RUN_TEST(test_int_says_when_it_has_no_wire);
  RUN_TEST(test_the_board_chooses_the_address_of_the_start);
  RUN_TEST(test_version_shows_the_whole_commit_of_the_build);
  RUN_TEST(test_the_bus_adapter_tells_every_cause);
  return UNITY_END();
}
