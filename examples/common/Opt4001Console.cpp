#include "Opt4001Console.h"

#include <cmath>
#include <iterator>

#include "Opt4001Bus.h"

using namespace testkit;
namespace opt = ::OPT4001;  // the driver class has the name of its namespace
namespace cmd = ::OPT4001::cmd;
using opt::Err;
using opt::Mode;
using opt::Status;

namespace {

constexpr uint32_t TRANSFER_MS = 50;  // limit of one transfer
constexpr uint32_t END_MS = 4000;     // of a command that waits in the driver. The slowest measurement takes 801 ms

Opt4001Console* app = nullptr;
opt::OPT4001& dev() { return app->sensor; }
uint32_t now() { return app->board.port.now(); }
/// The driver calls this again and again while it waits inside of a call.
void onWait(void*) { app->console.wait(1, END_MS); }

// ---------------------------------------------------------------- names
constexpr const char* RANGES[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "auto"};
constexpr const char* MODES[] = {"power", "forced", "single", "cont"};
constexpr const char* FAULTS[] = {"1", "2", "4", "8"};
constexpr const char* INT_FUNCTIONS[] = {"limits", "sample", "reserved", "fifo"};

template <size_t N, class E>
const char* nameOf(const char* const (&names)[N], E e) {
  return static_cast<size_t>(e) < N ? names[static_cast<size_t>(e)] : "unknown";
}
const char* yesNo(bool yes) { return yes ? "yes" : "no"; }
const char* onOff(bool on) { return on ? "on" : "off"; }

/// BUSY and CANCELLED without DRIVER_ are words of the console and mean its job.
const char* errorOf(Err e) { return e == Err::BUSY ? "DRIVER_BUSY" : e == Err::CANCELLED ? "DRIVER_CANCELLED" : opt::errorName(e); }
Result answer(const Status& s) {
  if (s.ok() || s.inProgress()) return {};
  return {errorOf(s.code), static_cast<int32_t>(s.code), s.detail, s.msg};
}
/// Errors of the console itself, with a number below 0.
Result wrong(const char* name, const char* text, int32_t detail = 0) { return {name, -1, detail, text}; }
Result different(uint16_t found) { return wrong("READBACK_MISMATCH", "The chip has another value", found); }

// ---------------------------------------------------------------- registers
struct Registers {
  uint16_t config = 0, intConfig = 0, low = 0, high = 0;
};
constexpr uint16_t withoutMode(uint16_t config) { return config & static_cast<uint16_t>(~cmd::MASK_MODE); }
constexpr uint16_t packed(const opt::Threshold& t) { return static_cast<uint16_t>(t.exponent << cmd::BIT_THRESHOLD_EXPONENT | t.result); }
constexpr opt::Threshold unpacked(uint16_t word) { return {static_cast<uint8_t>(word >> cmd::BIT_THRESHOLD_EXPONENT), static_cast<uint16_t>(word & cmd::MASK_THRESHOLD_RESULT)}; }

Status readRegisters(Registers& r) {
  Status s = dev().readConfiguration(r.config);
  if (s.ok()) s = dev().readIntConfiguration(r.intConfig);
  if (s.ok()) s = dev().readRegister16(cmd::REG_THRESHOLD_L, r.low);
  if (s.ok()) s = dev().readRegister16(cmd::REG_THRESHOLD_H, r.high);
  return s;
}
/// What the chip holds with the settings that the driver remembers.
Registers remembered() {
  const opt::Config& all = dev().getConfig();
  const auto bits = [](auto value, uint8_t bit) { return static_cast<unsigned>(value) << bit; };
  const unsigned config = bits(all.quickWake, cmd::BIT_QWAKE) | bits(all.range, cmd::BIT_RANGE) | bits(all.conversionTime, cmd::BIT_CONVERSION_TIME) | bits(all.mode, cmd::BIT_MODE) |
                          bits(all.interruptLatch, cmd::BIT_LATCH) | bits(all.interruptPolarity, cmd::BIT_INT_POL) | bits(all.faultCount, cmd::BIT_FAULT_COUNT);
  const unsigned intConfig = cmd::INTCFG_FIXED_BITS | bits(all.intDirection, cmd::BIT_INT_DIR) | bits(all.intConfig, cmd::BIT_INT_CFG) | bits(all.burstMode, cmd::BIT_I2C_BURST);
  return {static_cast<uint16_t>(config), static_cast<uint16_t>(intConfig), packed(all.lowThreshold), packed(all.highThreshold)};
}
/// Reads all settings again and compares them.
Result compared() {
  const Registers wanted = remembered();
  Registers found;
  const Status s = readRegisters(found);
  if (!s.ok()) return answer(s);
  if (found.config != wanted.config) return different(found.config);
  if (found.intConfig != wanted.intConfig) return different(found.intConfig);
  if (found.low != wanted.low) return different(found.low);
  return found.high != wanted.high ? different(found.high) : Result{};
}
Result verified(Call& c, Result r) {
  if (r.ok()) r = compared();
  c.verified(r.ok());
  return r;
}
Result verified(Call& c, const Status& written) { return verified(c, answer(written)); }

/// 0.000001 lx for each step of the result, tenths of it in the numerator.
uint64_t microLux(uint64_t codes) {
  const uint32_t numerator = dev().getPackageVariant() == opt::PackageVariant::PICOSTAR ? cmd::MICRO_LUX_NUMERATOR_PICOSTAR : cmd::MICRO_LUX_NUMERATOR_SOT_5X3;
  return (codes * numerator + 5) / 10;
}
void showLimit(Call& c, const Result& r, const char* key, const char* label, uint16_t word) {
  uint64_t codes = 0;
  (void)dev().thresholdToAdcCodes(unpacked(word), codes);
  c.value(key, r, microLux(codes), named(label, 6, "lx"));
}
/// The values are the arguments of the rows that set them.
void showSettings(Call& c, const Result& r, const Registers& chip) {
  opt::ConfigurationInfo config;
  opt::IntConfigurationInfo line;
  dev().decodeConfiguration(chip.config, config);
  dev().decodeIntConfiguration(chip.intConfig, line);
  c.value("range", r, nameOf(RANGES, config.range));
  c.value("ctime", r, static_cast<unsigned>(config.conversionTime));
  c.value("mode", r, nameOf(MODES, config.mode));
  c.value("quick", r, onOff(config.quickWake));
  c.value("burst", r, onOff(line.burstMode));
  c.value("int_dir", r, line.intDirection == opt::IntDirection::PIN_INPUT ? "in" : "out");
  c.value("int_cfg", r, nameOf(INT_FUNCTIONS, line.intConfig));
  c.value("int_latch", r, onOff(config.interruptLatch == opt::InterruptLatch::LATCHED));
  c.value("int_pol", r, config.interruptPolarity == opt::InterruptPolarity::ACTIVE_HIGH ? "high" : "low");
  c.value("int_faults", r, nameOf(FAULTS, config.faultCount));
  c.value("low", r, chip.low, named("low limit as word"));
  c.value("high", r, chip.high, named("high limit as word"));
  showLimit(c, r, "low_ulx", "low limit", chip.low);
  showLimit(c, r, "high_ulx", "high limit", chip.high);
  c.value("check_crc", onOff(dev().getConfig().verifyCrc));  // only in the driver
}

// ---------------------------------------------------------------- state
Result showState(Call& c) {
  opt::SettingsSnapshot s;
  const Result r = answer(dev().getSettings(s));
  c.value("state", opt::driverStateName(s.state));
  c.value("dirty", yesNo(s.hardwareConfigDirty), named("settings may differ"));
  c.value("dirty_error", errorOf(s.hardwareConfigDirtyError.code));
  c.value("conversion", s.conversionReady ? "ready" : s.pendingMode != Mode::POWER_DOWN ? nameOf(MODES, s.pendingMode) : s.mode == Mode::CONTINUOUS ? "cont" : "none");
  c.value("driver_job", yesNo(dev().pollBusy()));
  return r;
}
Result health(Call& c) {
  opt::OPT4001& d = dev();
  c.value("state", opt::driverStateName(d.driverState()));
  c.value("online", yesNo(d.isOnline()));
  c.value("failures", d.consecutiveFailures(), named("failures in a row"));
  c.value("total_failed", d.totalFailures());
  c.value("total_ok", d.totalSuccess());
  c.value("last_ok_ms", d.lastOkMs(), named("last good transfer at", 0, "ms"));
  c.value("last_error_ms", d.lastErrorMs(), named("last failed transfer at", 0, "ms"));
  c.value("last_error", errorOf(d.lastError().code));
  c.value("last_detail", d.lastError().detail);
  c.value("dirty_error", errorOf(d.hardwareConfigDirtyError().code));
  c.value("dirty_detail", d.hardwareConfigDirtyError().detail);
  return {};
}
const char* packageOf(bool picoStar) { return picoStar ? "pico" : "sot"; }
Result showCheck(Call& c) {
  c.value("check_crc", onOff(dev().getConfig().verifyCrc));
  return {};
}
Result settings(Call& c) {
  const opt::Config& all = dev().getConfig();
  showSettings(c, {}, remembered());
  c.row();
  c.value("package", packageOf(all.packageVariant == opt::PackageVariant::PICOSTAR));
  c.value("int_level", all.gpioRead == nullptr ? "none" : all.gpioRead(all.intPin, all.gpioUser) ? "high" : "low");
  return {};
}
/// A float of the driver in steps of the last place. Without a light it is not finite, and then the result of its row is an error.
int64_t steps(float value, double perUnit) { return std::isfinite(value) ? static_cast<int64_t>(static_cast<double>(value) * perUnit + 0.5) : 0; }
Result timing(Call& c) {
  opt::OPT4001& d = dev();
  c.value("conversion_us", d.getConversionTimeUs(), named("conversion", 3, "ms"));
  c.value("single_us", d.getOneShotBudgetUs(Mode::ONE_SHOT), named("one measurement", 3, "ms"));
  c.value("forced_us", d.getOneShotBudgetUs(Mode::ONE_SHOT_FORCED_AUTO), named("with forced range", 3, "ms"));
  c.value("bits", d.getEffectiveBits(), named("effective bits"));
  c.value("full_mlx", steps(d.getCurrentFullScaleLux(), 1e3), named("full range", 3, "lx"));
  c.value("step_ulx", steps(d.getCurrentResolutionLux(), 1e6), named("one step", 6, "lx"));
  c.value("code_nlx", steps(d.getLuxLsb(), 1e9), named("one code", 9, "lx"));
  return {};
}

// ---------------------------------------------------------------- bus
Result scan(Call& c) {
  c.startJob(60000);
  Result first;
  uint32_t found = 0;
  for (uint8_t address = 0x08; address <= 0x77 && c.keepGoing(); ++address) {
    const I2cResult r = app->bus.probe(address, TRANSFER_MS);
    if (r.ok()) c.hexValue("addr", address, 2, plain()), ++found;
    else if (r.cause != I2cCause::Nack && first.ok()) first = answer(opt4001_bus::answer(r));
  }
  if (first.ok()) c.atEnd("found", found);
  return first;
}
Result showSelected(Call& c) {
  c.hexValue("addr", app->address, 2, named("selected"));
  c.value("package", packageOf(app->picoStar));
  if (dev().isBound()) c.hexValue("used", dev().getConfig().i2cAddress, 2);
  else c.value("used", "none");
  return {};
}
Result selectAddress(Call& c) {
  app->address = static_cast<uint8_t>(c.integer(0));
  return showSelected(c);
}
Result selectPackage(Call& c) {
  app->picoStar = c.choice(0) != 0;
  return showSelected(c);
}
/// Without the driver.
Result readDirect(uint8_t address, uint8_t reg, uint16_t& word) {
  uint8_t rx[2] = {};
  const Result r = answer(opt4001_bus::answer(app->bus.transfer(address, &reg, 1, rx, 2, TRANSFER_MS)));
  word = static_cast<uint16_t>(rx[0] << 8 | rx[1]);
  return r;
}
Result checked(const Result& r, uint16_t id) { return r.ok() && id != cmd::DEVICE_ID_RESET ? wrong("DEVICE_ID_MISMATCH", "This is no OPT4001", id) : r; }
Result showIdentity(Call& c) {
  opt::DeviceIdInfo id;
  const Result r = answer(dev().readDeviceId(id));
  if (r.ok()) c.hexValue("id", id.raw, 4, named("identity"));
  c.value("match", r, yesNo(id.matchesExpected));
  return checked(r, id.raw);
}
/// Works in every state, because the test runner looks with it before it puts settings back. Without the driver it asks the last chip.
Result probe(Call& c) {
  const bool isStarted = dev().isInitialized();
  const uint8_t address = isStarted ? dev().getConfig().i2cAddress : app->answered;
  uint16_t id = cmd::DEVICE_ID_RESET;
  const Result read = isStarted ? answer(dev().probe()) : readDirect(address, cmd::REG_DEVICE_ID, id);
  const Result r = checked(read, id);
  if (r.ok()) c.hexValue("addr", address, 2, named("OPT4001 at"));
  return r;
}
Result probeAddress(Call& c) {
  const uint8_t address = static_cast<uint8_t>(c.integer(0));
  const Result r = answer(opt4001_bus::answer(app->bus.probe(address, TRANSFER_MS)));
  if (r.ok()) c.hexValue("addr", address, 2, named("answers at"));
  return r;
}
Result alert(Call& c) {
  opt::AlertResponse who;
  const Result r = answer(dev().readAlertResponse(who));
  if (!r.ok()) return r;
  c.hexValue("addr", who.address, 2);
  c.value("side", who.aboveHighThreshold ? "high" : "low");
  return r;
}
/// Every OPT4001 on the bus has its reset values then, and the driver of this one waits for init.
Result busReset(Call& c) {
  const uint8_t address = dev().getConfig().i2cAddress;
  uint16_t found = 0;
  Result r = answer(dev().softReset());
  if (r.ok()) r = readDirect(address, cmd::REG_CONFIGURATION, found);
  if (r.ok() && found != cmd::CONFIGURATION_RESET) r = different(found);
  c.verified(r.ok());
  return r;
}
Result busResetApply(Call& c) { return verified(c, dev().resetAndReapply()); }
Result freeBus() {
  const I2cReset r = app->bus.reset();
  if (r.ok()) return {};
  return answer(Status::Error(Err::I2C_BUS, r.lines == I2cLines::SdaLow ? "SDA stays low" : r.lines == I2cLines::SclLow ? "SCL stays low" : "The I2C driver did not start", r.driver));
}
Result busRecover(Call& c) {
  const Result r = freeBus();
  c.effect(r.ok() ? Effect::Changed : Effect::Unknown);
  c.verified(r.ok());
  return r;
}

// ---------------------------------------------------------------- measure
/// The chip may abort a conversion and take it again in another range, so more than one.
uint32_t waitMs() { return 2 * dev().getOneShotBudgetMs(Mode::ONE_SHOT_FORCED_AUTO) + 500; }

/// A measurement shorter than 800 ms has fewer bits and ends with zeros.
bool isSaturated(const opt::Sample& s) { return s.mantissa >= 0x100000u - (1u << (20 - dev().getEffectiveBits())); }
Result showSample(Call& c, Result r, const opt::Sample& s) {
  // The driver has stored it with this error.
  if (r.ok() && !std::isfinite(s.lux)) r = answer(Status::Error(Err::CRC_ERROR, "Sample exponent out of range", s.exponent));
  c.value("ulx", r, microLux(s.adcCodes), named("light", 6, "lx"));
  c.value("codes", r, s.adcCodes);
  c.value("exponent", r, s.exponent, named("range of the value"));
  c.value("counter", r, s.counter);
  c.value("crc", r, s.crcValid ? "ok" : "bad");
  c.value("saturated", r, yesNo(isSaturated(s)));
  return r;
}
constexpr Result STOPPED = {"CANCELLED", -1, 0, ""};  // the console says why

/// Until look() gives something else than "not yet". After a stop it does not look again. The driver ends its jobs itself.
template <class Look>
Result waitFor(const Status& started, Look&& look) {
  if (!started.ok() && !started.inProgress()) return answer(started);
  for (const uint32_t begin = now(); now() - begin < waitMs();) {
    const Status s = look();
    if (!s.inProgress() && !s.is(Err::MEASUREMENT_NOT_READY)) return answer(s);
    if (!app->console.wait(1, END_MS)) return STOPPED;
  }
  return answer(Status::Error(Err::TIMEOUT, "No new sample"));
}
Result newSample(const Status& started, opt::Sample& s) {
  return waitFor(started, [&] {
    (void)dev().poll(now(), 0);  // the time, for a driver without clock
    return dev().readSample(s);
  });
}
/// A new measurement, in continuous mode the next one, or the one that runs already (BUSY).
/// The overload flag belongs to all measurements since FLAGS was read before.
Result readOne(Mode mode, opt::Sample& s, opt::Flags& flags) {
  const Status started = dev().getMode() == Mode::CONTINUOUS ? Status::Ok() : dev().startConversion(mode);
  const Result r = newSample(started.is(Err::BUSY) ? Status::Ok() : started, s);
  return r.ok() ? answer(dev().readFlags(flags)) : r;
}
Result readAs(Call& c, Mode mode) {
  opt::Sample s;
  opt::Flags flags;
  const Result r = readOne(mode, s, flags);
  c.value("overload", showSample(c, r, s), yesNo(flags.overload));
  return r;
}
Result read(Call& c) { return readAs(c, Mode::ONE_SHOT); }
Result readForced(Call& c) { return readAs(c, Mode::ONE_SHOT_FORCED_AUTO); }
bool isWorthAnother(const Result& r) {
  const Err e = static_cast<Err>(r.number);
  return r.ok() || e == Err::CRC_ERROR || e == Err::I2C_ERROR || (e >= Err::I2C_NACK_ADDR && e <= Err::I2C_BUS);
}
/// Gives each new sample to show(result, sample, flags). A lost transfer or a wrong check sum is one failed sample, every other error ends the job.
template <class ShowFunction>
void readMany(Call& c, ShowFunction&& show) {
  const uint32_t count = static_cast<uint32_t>(c.integer(0));
  const uint64_t limit = uint64_t{count} * (waitMs() + 2 * TRANSFER_MS) + 1000;
  c.startSamples(limit < DAY_MS ? static_cast<uint32_t>(limit) : DAY_MS);
  for (uint32_t i = 0; i < count && c.keepGoing(); ++i) {
    opt::Sample s;
    opt::Flags flags;
    const Result r = readOne(Mode::ONE_SHOT, s, flags);
    if (r.number == STOPPED.number) return;
    show(r, s, flags);
    if (!isWorthAnother(r)) return;
  }
}
Result readRows(Call& c) {
  readMany(c, [&](const Result& r, const opt::Sample& s, const opt::Flags& flags) {
    c.sample(r);
    c.value("ulx", r, microLux(s.adcCodes), numbered(6, "lx"));
    c.value("counter", r, s.counter);
    c.value("saturated", r, yesNo(isSaturated(s)));
    c.value("overload", r, yesNo(flags.overload));
  });
  return {};
}
Result stress(Call& c) {
  Samples samples("ulx", 6, "lx");
  uint32_t overload = 0, saturated = 0;
  readMany(c, [&](const Result& r, const opt::Sample& s, const opt::Flags& flags) {
    c.sample(samples, r, static_cast<int64_t>(microLux(s.adcCodes)));
    overload += r.ok() && flags.overload;
    saturated += r.ok() && isSaturated(s);
    if (samples.count() == 100) c.row(samples);
  });
  c.row(samples);
  c.atEnd("overload", overload);
  c.atEnd("saturated", saturated);
  return {};
}
Result start(Call&) { return answer(dev().startConversion()); }
Result startForced(Call&) { return answer(dev().startConversion(Mode::ONE_SHOT_FORCED_AUTO)); }
Result ready(Call& c) {
  bool isReady = false;
  const Result r = answer(dev().conversionReady(isReady));
  c.value("ready", r, yesNo(isReady));
  return r;
}
Result sample(Call& c) {
  opt::Sample s;
  return showSample(c, answer(dev().readSample(s)), s);
}
Result latest(Call& c) {
  opt::Sample s;
  return showSample(c, answer(dev().readLatestSample(s)), s);
}
Result slot(Call& c) {
  opt::Sample s;
  return showSample(c, answer(dev().readSampleSlot(static_cast<uint8_t>(c.integer(0)), s)), s);
}
Result showBurst(Call& c, Result r, const opt::BurstFrame& frame) {
  for (const opt::Sample* s : {&frame.newest, &frame.fifo0, &frame.fifo1, &frame.fifo2}) {
    r = showSample(c, r, *s);
    c.value("older", r, dev().sampleCounterDelta(s->counter, frame.newest.counter), named("measurements before the newest"));
    c.row();
    if (!r.ok()) break;
  }
  return r;
}
Result burst(Call& c) {
  opt::BurstFrame frame;
  return showBurst(c, answer(dev().readBurst(frame)), frame);
}
Result value(Call& c) {
  float lux = 0;
  uint32_t milli = 0;
  uint64_t micro = 0;
  const size_t unit = c.choice(0);
  const Result r = answer(unit == 0 ? dev().readLux(lux) : unit == 1 ? dev().readMilliLux(milli) : dev().readMicroLux(micro));
  if (unit == 0) c.value("mlx", r, steps(lux, 1e3), named("light", 3, "lx"));
  else if (unit == 1) c.value("mlx", r, milli, named("light", 3, "lx"));
  else c.value("ulx", r, micro, named("light", 6, "lx"));
  return r;
}
/// One turn of a loop that never waits. Only the counter of the driver tells that tick() has met an error.
Result tryOnce(Call& c) {
  const uint32_t failed = dev().totalFailures();
  dev().tick(now());
  bool did = false;
  float lux = 0;
  opt::Sample s;
  const bool whole = c.choice(0) == 0;
  const Result r = answer(dev().totalFailures() != failed ? dev().lastError() : whole ? dev().tryReadSample(s, did) : dev().tryReadLux(lux, did));
  c.value("new", r, yesNo(did));
  if (did && whole) showSample(c, r, s);
  else if (did) c.value("mlx", r, steps(lux, 1e3), named("light", 3, "lx"));
  return r;
}
Result last(Call& c) {
  opt::Sample s;
  const Status found = dev().getLastSample(s);
  const Result r = showSample(c, answer(found), s);
  if (!r.ok()) return r;
  c.value("full_mlx", steps(dev().getSampleFullScaleLux(s), 1e3), named("full range", 3, "lx"));
  c.value("step_ulx", steps(dev().getSampleResolutionLux(s), 1e6), named("one step", 6, "lx"));
  c.value("at_ms", dev().sampleTimestampMs(), named("read at", 0, "ms"));
  c.value("age_ms", dev().sampleAgeMs(now()), named("age", 0, "ms"));
  return r;
}
Result lastBurst(Call& c) {
  opt::BurstFrame frame;
  const Status found = dev().getLastBurst(frame);
  return showBurst(c, answer(found), frame);
}
void showFlags(Call& c, const Result& r, const opt::Flags& flags) {
  c.value("overload", r, yesNo(flags.overload));
  c.value("ready", r, yesNo(flags.conversionReady));
  c.value("above_high", r, yesNo(flags.highThreshold));
  c.value("below_low", r, yesNo(flags.lowThreshold));
}
Result flags(Call& c) {
  opt::Flags flags;
  const Result r = answer(dev().readFlags(flags));
  showFlags(c, r, flags);
  return r;
}
Result clearReady(Call&) { return answer(dev().clearConversionReadyFlag()); }
Result clearFlags(Call&) { return answer(dev().clearFlags()); }

// ---------------------------------------------------------------- settings
opt::Config setup() {
  opt::Config config;
  opt4001_bus::connect(config, app->bus);
  config.i2cAddress = app->address;
  config.packageVariant = app->picoStar ? opt::PackageVariant::PICOSTAR : opt::PackageVariant::SOT_5X3;
  config.i2cTimeoutMs = TRANSFER_MS;
  config.nowMs = [](void*) { return now(); };
  config.cooperativeYield = onWait;
  if (!app->picoStar && app->board.intPin >= 0) {
    config.intPin = app->board.intPin;
    config.gpioRead = app->board.readPin;
  }
  return config;
}
Result init(Call& c) { return verified(c, dev().begin(setup())); }
Result startChip(Call& c) {
  const Result r = freeBus();
  return r.ok() ? init(c) : r;
}
Result recover(Call& c) { return verified(c, dev().recover()); }
Result invalidate(Call&) { return answer(dev().invalidateDeviceState()); }
Result powerDown(Call& c) { return verified(c, dev().powerDown()); }
Result end(Call& c) {
  if (!dev().isInitialized()) return answer(Status::Error(Err::NOT_INITIALIZED, "Driver not initialized"));
  const uint8_t address = dev().getConfig().i2cAddress;
  dev().end();
  uint16_t found = 0;
  Result r = readDirect(address, cmd::REG_CONFIGURATION, found);
  if (r.ok() && (found & cmd::MASK_MODE) != 0) r = different(found);
  c.verified(r.ok());
  return r;
}
Result config(Call& c) {
  Registers chip;
  const Result r = answer(readRegisters(chip));
  showSettings(c, r, chip);
  return r;
}
Result setRange(Call& c) { return verified(c, dev().setRange(static_cast<opt::Range>(c.integer(0)))); }
Result setAutoRange(Call& c) { return verified(c, dev().setRange(opt::Range::AUTO)); }
Result setTime(Call& c) { return verified(c, dev().setConversionTime(static_cast<opt::ConversionTime>(c.integer(0)))); }
Mode modeOf(Call& c, size_t place) { return c.choice(place) ? Mode::CONTINUOUS : Mode::POWER_DOWN; }
Result setMode(Call& c) { return verified(c, dev().setMode(modeOf(c, 0))); }
Result setQuick(Call& c) { return verified(c, dev().setQuickWake(c.isOn(0))); }
Result setBurst(Call& c) { return verified(c, dev().setBurstMode(c.isOn(0))); }
Result setCheck(Call& c) { return answer(dev().setVerifyCrc(c.isOn(0))); }
/// Range 12 is auto. The driver refuses 9 to 11.
Result setMeasure(Call& c) {
  return verified(c, dev().configureMeasurement(static_cast<opt::Range>(c.integer(0)), static_cast<opt::ConversionTime>(c.integer(1)), modeOf(c, 2), c.isOn(3)));
}
Result setPackage(Call& c) {
  const Result r = answer(dev().setPackageVariant(c.choice(0) ? opt::PackageVariant::PICOSTAR : opt::PackageVariant::SOT_5X3));
  if (r.ok()) app->picoStar = c.choice(0) != 0;
  return r;
}

// ---------------------------------------------------------------- INT
Result setIntOut(Call& c) { return verified(c, dev().setIntDirection(opt::IntDirection::PIN_OUTPUT)); }
/// One of the registers 8 to 11, with the driver if it is started.
Result put(uint8_t reg, uint16_t word) {
  opt::OPT4001& d = dev();
  if (!d.isInitialized()) {
    const uint8_t tx[] = {reg, static_cast<uint8_t>(word >> 8), static_cast<uint8_t>(word)};
    return answer(opt4001_bus::answer(app->bus.write(app->answered, tx, sizeof tx, TRANSFER_MS)));
  }
  if (reg == cmd::REG_THRESHOLD_L) return answer(d.setThresholds(unpacked(word), d.getConfig().highThreshold));
  if (reg == cmd::REG_THRESHOLD_H) return answer(d.setThresholds(d.getConfig().lowThreshold, unpacked(word)));
  return answer(reg == cmd::REG_CONFIGURATION ? d.writeConfiguration(word) : d.writeIntConfiguration(word));
}
/// Takes the load away from INT and clears the flags, else the next init would show an old alert again.
/// INT is an open drain output. Active low: it lets go, and that comes first. Active high: the pull-up would make that the
/// active level, so the chip holds the line low: limits that no light reaches, a latched alert ends with the flags.
Result takeLoad(bool& isHeld) {
  const bool isStarted = dev().isInitialized();
  const uint8_t address = isStarted ? dev().getConfig().i2cAddress : app->answered;
  Registers all = remembered();
  uint16_t word = cmd::DEVICE_ID_RESET, polarity = all.config;
  Result r;
  if (!isStarted) {
    r = readDirect(address, cmd::REG_DEVICE_ID, word);
    r = checked(r, word);
    if (r.ok()) r = readDirect(address, cmd::REG_INT_CONFIGURATION, all.intConfig);
  }
  if (r.ok() && (!isStarted || dev().hardwareConfigDirty())) r = readDirect(address, cmd::REG_CONFIGURATION, polarity);
  if (!r.ok()) return r;
  isHeld = (polarity & cmd::MASK_INT_POL) != 0;
  if (!isStarted) all.config = withoutMode(polarity);
  const unsigned line = isHeld ? (all.intConfig & ~cmd::MASK_INT_CFG) | cmd::MASK_INT_DIR : all.intConfig & ~cmd::MASK_INT_DIR;
  const struct {
    uint8_t reg;
    uint16_t word;
  } WORDS[] = {{cmd::REG_THRESHOLD_L, cmd::THRESHOLD_L_RESET},
               {cmd::REG_THRESHOLD_H, cmd::THRESHOLD_H_RESET},
               {cmd::REG_CONFIGURATION, static_cast<uint16_t>(all.config | cmd::MASK_INT_POL | cmd::MASK_LATCH)},
               {cmd::REG_INT_CONFIGURATION, static_cast<uint16_t>(line)}};
  const size_t first = isHeld ? 0 : 3;
  const auto clear = [&] { return isStarted ? answer(dev().clearFlags()) : readDirect(address, cmd::REG_FLAGS, word); };
  for (size_t i = first; r.ok() && i < 4; ++i) {
    if (isHeld && i == 3) r = clear();
    if (r.ok()) r = put(WORDS[i].reg, WORDS[i].word);
  }
  if (r.ok() && !isHeld) r = clear();
  for (size_t i = first; r.ok() && i < 4; ++i) {
    r = readDirect(address, WORDS[i].reg, word);
    if (r.ok() && word != WORDS[i].word) r = different(word);
  }
  return r;
}
/// Works in every state, because the test runner ends a load with it.
Result setIntIn(Call& c) {
  bool isHeld = false;
  if (!dev().isInitialized()) c.hexValue("addr", app->answered, 2);
  const Result r = takeLoad(isHeld);
  if (!dev().isInitialized()) dev().unbind();  // own attach would write the old output again
  if (r.ok()) c.atEnd("int_line", isHeld ? "held_low" : "released");
  c.verified(r.ok());
  return r;
}
Result setIntFunction(Call& c) {
  constexpr opt::IntConfig FUNCTIONS[] = {opt::IntConfig::THRESHOLD, opt::IntConfig::EVERY_CONVERSION, opt::IntConfig::FIFO_FULL};
  return verified(c, dev().setIntConfig(FUNCTIONS[c.choice(0)]));
}
Result setIntPolarity(Call& c) { return verified(c, dev().setInterruptPolarity(static_cast<opt::InterruptPolarity>(c.choice(0)))); }
Result setIntLatch(Call& c) { return verified(c, dev().setInterruptLatch(c.isOn(0) ? opt::InterruptLatch::LATCHED : opt::InterruptLatch::TRANSPARENT)); }
Result setIntFaults(Call& c) { return verified(c, dev().setFaultCount(static_cast<opt::FaultCount>(c.choice(0)))); }
Result showLimits(Call& c) {
  opt::Threshold low, high;
  float lowLux = 0, highLux = 0;
  Status s = dev().getThresholds(low, high);
  if (s.ok()) s = dev().getThresholdsLux(lowLux, highLux);
  const Result r = answer(s);
  c.value("low", r, packed(low), named("low limit as word"));
  c.value("high", r, packed(high), named("high limit as word"));
  c.value("low_mlx", r, steps(lowLux, 1e3), named("low limit", 3, "lx"));
  c.value("high_mlx", r, steps(highLux, 1e3), named("high limit", 3, "lx"));
  return r;
}
Result setLimits(Call& c) { return verified(c, dev().setThresholds(unpacked(static_cast<uint16_t>(c.integer(0))), unpacked(static_cast<uint16_t>(c.integer(1))))); }
float luxOf(Call& c, size_t place) { return static_cast<float>(static_cast<double>(c.integer(place)) / 1000); }
Result setLimitsLux(Call& c) { return verified(c, dev().setThresholdsLux(luxOf(c, 0), luxOf(c, 1))); }
Result setLimitsDefault(Call& c) { return verified(c, dev().restoreDefaultThresholds()); }
Result intOnLimits(Call& c) { return verified(c, dev().enableThresholdInterruptLux(luxOf(c, 1), luxOf(c, 2))); }
Result intOnSample(Call& c) { return verified(c, dev().enableConversionReadyInterrupt()); }
Result intOnFifo(Call& c) { return verified(c, dev().enableFifoFullInterrupt()); }
Result showInt(Call& c) {
  bool active = false;
  const Result r = answer(dev().readIntPinAsserted(active));
  c.value("active", r, yesNo(active), named("INT is active"));
  return r;
}
/// What a limit word or a light value means. No transfer.
Result limitWord(Call& c) {
  const uint16_t word = static_cast<uint16_t>(c.integer(0));
  uint64_t codes = 0;
  const Result r = answer(dev().thresholdToAdcCodes(unpacked(word), codes));
  c.value("codes", r, codes);
  c.value("ulx", r, microLux(codes), named("light", 6, "lx"));
  return r;
}
Result limitLux(Call& c) {
  opt::Threshold limit;
  const Result r = answer(dev().luxToThreshold(luxOf(c, 1), limit));
  c.value("word", r, packed(limit));
  c.value("mlx", r, steps(dev().thresholdToLux(limit), 1e3), named("really", 3, "lx"));
  return r;
}

// ---------------------------------------------------------------- registers
Result showRegister(Call& c) {
  uint16_t word = 0;
  const Result r = answer(dev().readRegister16(static_cast<uint8_t>(c.integer(0)), word));
  if (r.ok()) c.hexValue("value", word, 4);
  return r;
}
/// All registers but the identity, in one transfer if burst is on.
Result dump(Call& c) {
  uint8_t bytes[26] = {};
  const Result r = answer(dev().readRegisters(cmd::REG_RESULT, bytes, sizeof bytes));
  if (!r.ok()) return r;
  for (unsigned reg = 0; reg < sizeof bytes / 2; ++reg) {
    c.value("reg", reg);
    c.hexValue("value", static_cast<unsigned>(bytes[2 * reg] << 8 | bytes[2 * reg + 1]), 4);
    c.row();
  }
  return r;
}
/// The mode field of a single measurement goes back to 0 when it ends.
Result sameWord(Call& c, const Status& written, uint8_t reg, uint16_t wanted) {
  uint16_t found = 0;
  Result r = answer(written);
  if (r.ok()) r = answer(dev().readRegister16(reg, found));
  const unsigned mode = (wanted & cmd::MASK_MODE) >> cmd::BIT_MODE;
  if (reg == cmd::REG_CONFIGURATION && (mode == 1 || mode == 2) && found == withoutMode(wanted)) wanted = found;
  if (r.ok() && found != wanted) r = different(found);
  c.verified(r.ok());
  return r;
}
Result writeRegister(Call& c) {
  const uint8_t reg = static_cast<uint8_t>(c.integer(0));
  const uint16_t word = static_cast<uint16_t>(c.integer(1));
  return sameWord(c, dev().writeRegister16(reg, word), reg, word);
}
Result writeConfig(Call& c) {
  const uint16_t word = static_cast<uint16_t>(c.integer(0));
  return sameWord(c, dev().writeConfiguration(word), cmd::REG_CONFIGURATION, word);
}
Result writeIntConfig(Call& c) {
  const uint16_t word = static_cast<uint16_t>(c.integer(0));
  return sameWord(c, dev().writeIntConfiguration(word), cmd::REG_INT_CONFIGURATION, word);
}

// ---------------------------------------------------------------- jobs of the driver
/// Only "own poll" moves this job on, "cancel" ends it.
Result byHand(Call& c, const Status& started) {
  if (!started.inProgress()) return answer(started);
  c.startJob(DAY_MS);
  while (dev().pollBusy() && c.pause(20)) {
  }
  if (!dev().pollBusy()) return answer(dev().lastPollStatus());
  const Result r = answer(dev().cancelPollJob());
  if (dev().hardwareConfigDirty()) c.atEnd("settings", "unknown");
  return r;
}
Result ownState(Call& c) {
  c.value("bound", yesNo(dev().isBound()));
  c.value("initialized", yesNo(dev().isInitialized()));
  c.value("driver_job", yesNo(dev().pollBusy()));
  c.value("last_status", errorOf(dev().lastPollStatus().code));
  c.value("has_sample", yesNo(dev().hasSample()), named("a sample is stored"));
  c.value("new_samples", dev().freshSampleCount(), named("new samples since the start"));
  c.value("clock", yesNo(dev().getConfig().nowMs != nullptr));  // only init gives it. Without it the calls that block end with INVALID_CONFIG
  return {};
}
Result ownBind(Call&) {
  opt::Config config = setup();
  config.nowMs = nullptr;
  config.cooperativeYield = nullptr;
  return answer(dev().bind(config));
}
Result ownUnbind(Call&) {
  dev().unbind();
  return {};
}
Result ownAttach(Call& c) { return verified(c, byHand(c, dev().startAttach())); }
Result ownRead(Call& c) {
  const Result r = byHand(c, dev().startReadSample());
  opt::Sample s;
  if (r.ok()) (void)dev().getLastSample(s);
  return showSample(c, r, s);
}
Result ownBurst(Call& c) {
  const Result r = byHand(c, dev().startReadBurst());
  opt::BurstFrame frame;
  if (r.ok()) (void)dev().getLastBurst(frame);
  return showBurst(c, r, frame);
}
Result ownMeasure(Call& c) {
  return verified(c, byHand(c, dev().startConfigureMeasurement(static_cast<opt::Range>(c.integer(0)), static_cast<opt::ConversionTime>(c.integer(1)), modeOf(c, 2), c.isOn(3))));
}
Result ownReset(Call& c) { return verified(c, byHand(c, dev().startResetAndReapply())); }
Result ownPoll(Call& c) {
  const bool runs = dev().pollBusy();
  const uint32_t before = app->transfers;
  const Status s = dev().poll(now(), static_cast<uint8_t>(c.integer(0)));
  c.value("transfers", app->transfers - before);
  c.value("done", yesNo(!dev().pollBusy()));
  return runs ? answer(s) : Result{};  // without a job it is an old error
}

// ---------------------------------------------------------------- selftest
Result testIdentity(Call&) {
  uint16_t id = 0;
  const Result r = answer(dev().readDeviceId(id));
  return checked(r, id);
}
/// Every setting gets another value than it had. INT is not active meanwhile, also if the chip has to hold it (takeLoad).
Result testSetters(Call&) {
  opt::OPT4001& d = dev();
  const auto next = [](auto value, unsigned count) { return static_cast<decltype(value)>((static_cast<unsigned>(value) + 1) % count); };
  const opt::InterruptPolarity polarity = d.getInterruptPolarity();
  const opt::InterruptLatch latch = d.getInterruptLatch();
  bool isHeld = false;
  if (d.getIntDirection() == opt::IntDirection::PIN_OUTPUT) {
    const Result taken = takeLoad(isHeld);
    if (!taken.ok()) return taken;
  }
  Status s = d.setMode(Mode::POWER_DOWN);
  if (s.ok()) s = d.setRange(d.getRange() == opt::Range::AUTO ? opt::Range::RANGE_3 : opt::Range::AUTO);
  if (s.ok()) s = d.setConversionTime(next(d.getConversionTime(), 12));
  if (s.ok()) s = d.setQuickWake(!d.getQuickWake());
  if (s.ok()) s = d.setBurstMode(!d.getBurstMode());
  if (s.ok()) s = d.setInterruptLatch(next(d.getInterruptLatch(), 2));
  if (s.ok() && !isHeld) s = d.setInterruptPolarity(next(polarity, 2));
  if (s.ok()) s = d.setFaultCount(next(d.getFaultCount(), 4));
  if (s.ok()) s = d.setIntConfig(d.getIntConfig() == opt::IntConfig::FIFO_FULL ? opt::IntConfig::EVERY_CONVERSION : opt::IntConfig::FIFO_FULL);
  if (s.ok()) s = d.setThresholds(unpacked(0x1234), unpacked(0x8765));
  const Result r = s.ok() ? compared() : answer(s);
  if (!r.ok()) return r;
  s = d.setInterruptPolarity(polarity);
  if (s.ok()) s = d.setInterruptLatch(latch);
  if (s.ok()) s = d.restoreDefaultThresholds();  // no light reaches them, so no alert waits for the end
  if (s.ok()) s = d.configureMeasurement(opt::Range::AUTO, opt::ConversionTime::MS_25, Mode::POWER_DOWN);
  if (s.ok()) s = d.setIntConfig(opt::IntConfig::THRESHOLD);  // the other functions delay a burst
  if (s.ok()) s = d.setBurstMode(true);
  return answer(s);
}
Result testSingle(Call&) {
  opt::Sample s;
  for (const Mode mode : {Mode::ONE_SHOT, Mode::ONE_SHOT_FORCED_AUTO}) {
    const Result r = newSample(dev().startConversion(mode), s);
    if (!r.ok()) return r;
  }
  return {};
}
Result testBlocking(Call&) {
  opt::Sample s;
  float lux = 0;
  Status st = dev().readBlocking(s, waitMs());
  if (st.ok()) st = dev().readFreshBlocking(s, waitMs());
  if (st.ok()) st = dev().readBlockingLux(lux, waitMs());
  return answer(st);
}
Result testStaged(Call&) {
  const auto turn = [] { return dev().poll(now()); };
  Result r = waitFor(dev().startConfigureMeasurement(opt::Range::AUTO, opt::ConversionTime::MS_12_7, Mode::CONTINUOUS), turn);
  if (r.ok()) r = waitFor(dev().startReadSample(), turn);
  return r.ok() ? waitFor(dev().startReadBurst(), turn) : r;
}
/// Four measurements one behind the other, seen in their counters.
Result testHistory(Call& c) {
  opt::BurstFrame frame;
  Result r = waitFor(dev().setMode(Mode::CONTINUOUS), [&] { return dev().readBurst(frame); });
  if (r.ok() && !c.pause(6 * dev().getConversionTimeMs())) return STOPPED;
  if (r.ok()) r = waitFor(Status::Ok(), [&] { return dev().readBurst(frame); });
  if (!r.ok()) return r;
  int32_t older = 0;
  for (const opt::Sample* s : {&frame.fifo0, &frame.fifo1, &frame.fifo2}) {
    if (dev().sampleCounterDelta(s->counter, frame.newest.counter) != ++older) return wrong("WRONG_HISTORY", "The stored samples do not follow each other", older);
  }
  return {};
}
constexpr struct {
  const char* name;
  Function run;
} CHECKS[] = {{"identity", testIdentity}, {"setters", testSetters}, {"single", testSingle}, {"blocking", testBlocking}, {"staged", testStaged}, {"history", testHistory}};

/// Works whatever the test has left: a job, a measurement, a write that failed. Before INT may drive again, its level is
/// the old one and the flags are clear. The first error stays visible, also if a later turn works.
void restore(Call& c, const Registers& before) {
  Result first, r;
  for (int turn = 0; turn < 3; ++turn) {
    (void)dev().cancelPollJob();
    Status s = dev().writeConfiguration(before.config);
    if (s.ok()) s = dev().setThresholds(unpacked(before.low), unpacked(before.high));
    if (s.ok()) s = dev().clearFlags();
    if (s.ok()) s = dev().writeIntConfiguration(before.intConfig);
    if (s.ok()) s = dev().recover();
    r = s.ok() ? compared() : answer(s);
    if (first.ok()) first = r;
    if (r.ok()) break;
  }
  c.cleanup(first);
  c.restored(r.ok());
}
Result selftest(Call& c) {
  c.startJob(30000);
  const Registers before = remembered();
  Result r = dev().hardwareConfigDirty() ? wrong("DIRTY", "The settings are not known, use recover first") : compared();
  if (!r.ok()) return r;
  bool wrote = false;
  for (const auto& check : CHECKS) {
    if (!c.keepGoing()) break;
    wrote = wrote || &check != CHECKS;  // a chip with a wrong identity gets no write
    r = check.run(c);
    if (!r.ok()) {
      c.atEnd("at", check.name);
      break;
    }
    c.value("passed", check.name, plain());
  }
  if (wrote) restore(c, before);
  return r;
}

// ---------------------------------------------------------------- table
constexpr const char* INT_EFFECT = "INT may switch what is connected to it";
constexpr const char* RAW_EFFECT = "the register is written without a check. INT may switch what is connected to it";
constexpr const char* RESET_EFFECT = "every device that knows the general call loses its settings";

constexpr Row TABLE[] = {
    HELP, VERSION.alias("ver"), STATUS(showState), RESULT, CANCEL, COLOR,

    Row("read", "", Class::Clears, "light", "New measurement, wait for it, with its flags", read),
    Row("read", "forced", Class::Clears, "light", "The same, the range is searched from the start", readForced),
    Row("read", "<count:1..10000>", Class::Clears, "light", "New measurements, one row for each", readRows).example("read 10"),
    Row("start", "", Class::Read, "light", "Start one measurement and do not wait (mode power)", start),
    Row("start", "forced", Class::Read, "light", "The same, the range is searched from the start", startForced),
    Row("ready", "", Class::Clears, "light", "Has a measurement ended? sample then finds out if it is new", ready),
    Row("sample", "", Class::Clears, "light", "Read it when it is ready", sample),
    Row("value", "<lux|milli|micro>", Class::Clears, "light", "The same, only the light in this unit", value).example("value micro"),
    Row("try", "<sample|lux>", Class::Clears, "light", "One turn of a loop. init and recover make an old sample new again", tryOnce).example("try sample"),
    Row("latest", "", Class::Read, "light", "Read the result registers, ready or not", latest),
    Row("slot", "<slot:0..3>", Class::Clears, "light", "0: as sample, 1 to 3: one of the stored samples", slot).example("slot 1"),
    Row("burst", "", Class::Clears, "light", "The new sample and the three before it", burst),
    Row("last", "", Class::Cached, "light", "The sample that was read last, and its age", last),
    Row("last burst", "", Class::Cached, "light", "The four samples of the last burst", lastBurst),
    Row("flags", "", Class::Clears, "light", "Read the flags, that clears them", flags),
    Row("flags ready", "", Class::Clears, "light", "Clear only the ready flag", clearReady),
    Row("flags clear", "", Class::Clears, "light", "Clear all flags", clearFlags),

    Row("init", "", Class::Setting, "chip", "Start the driver with addr and package, default settings", init).alias("begin"),
    Row("config", "", Class::Read, "chip", "Read all settings from the chip", config).alias("cfg"),
    Row("settings", "", Class::Cached, "chip", "Settings that the driver remembers, level at INT", settings),
    Row("timing", "", Class::Cached, "chip", "Times and steps of the remembered settings", timing),
    Row("range", "<0..8>", Class::Setting, "chip", "Range 0: 459 lx, each next one doubles it (SOT-5X3)", setRange).example("range 3"),
    Row("range", "auto", Class::Setting, "chip", "The chip finds the range", setAutoRange),
    Row("ctime", "<0..11>", Class::Setting, "chip", "Time 0: 0.6, 4: 6.5, 6: 25, 8: 100, 11: 800 ms", setTime).example("ctime 8"),
    Row("mode", "<power|cont>", Class::Setting, "chip", "Sleep between measurements, or measure all the time", setMode).example("mode power"),
    Row("quick", "<on|off>", Class::Setting, "chip", "Sleep less deep, wakes 0.5 ms faster", setQuick).example("quick off"),
    Row("measure", "<range:0..12> <ctime:0..11> <power|cont> <on|off>", Class::Setting, "chip", "Range (12: auto), time, mode, quick", setMeasure).example("measure 12 8 power off"),
    Row("i2c-burst", "<on|off>", Class::Setting, "chip", "Several registers in one transfer", setBurst).example("i2c-burst on"),
    Row("crc", "", Class::Cached, "chip", "Does the driver look at the check sum?", showCheck),
    Row("crc", "<on|off>", Class::Setting, "chip", "Driver ends a read with a wrong check sum as an error", setCheck).example("crc on"),
    Row("powerdown", "", Class::Setting, "chip", "Stop measuring", powerDown),
    Row("recover", "", Class::Setting, "chip", "Write the last wanted settings again", recover),
    Row("invalidate", "", Class::Setting, "chip", "Tell the driver that the chip lost its settings", invalidate),
    Row("end", "", Class::Setting, "chip", "Stop measuring and the driver, init starts it again", end),
    Row("health", "", Class::Cached, "chip", "Counters and last errors of the driver", health).alias("drv"),

    Row("int", "", Class::Cached, "int-pin", "Is INT active? Needs the pin of the board", showInt),
    Row("int dir", "in", Class::Setting, "int-pin", "INT lets go, with int pol high it is held low. Clears the flags", setIntIn).off(),
    Row("int dir", "out", Class::Load, "int-pin", "The chip drives INT", setIntOut).change(INT_EFFECT).example("int dir out confirm"),
    Row("int cfg", "<limits|sample|fifo>", Class::Load, "int-pin", "What INT shows: limits, each or 4 samples", setIntFunction).change(INT_EFFECT).example("int cfg limits confirm"),
    Row("int pol", "<low|high>", Class::Load, "int-pin", "Active level of INT", setIntPolarity).change(INT_EFFECT).example("int pol low confirm"),
    Row("int latch", "<on|off>", Class::Load, "int-pin", "on: INT stays until flags, off: until the light is back", setIntLatch).change(INT_EFFECT).example("int latch on confirm"),
    Row("int faults", "<1|2|4|8>", Class::Load, "int-pin", "So many samples outside of the limits", setIntFaults).change(INT_EFFECT).example("int faults 1 confirm"),
    Row("int th", "", Class::Read, "int-pin", "Read the limits", showLimits),
    Row("int th", "<low:0..65535> <high:0..65535>", Class::Load, "int-pin", "Limits as words", setLimits).change(INT_EFFECT).example("int th 0 0xBFFF confirm"),
    Row("int lux", "<low:0.000..15000000.000> <high:0.000..15000000.000>", Class::Load, "int-pin", "Limits in lx", setLimitsLux).change(INT_EFFECT).example("int lux 10 1000 confirm"),
    Row("int default", "", Class::Load, "int-pin", "Limits that no light reaches", setLimitsDefault).change(INT_EFFECT),
    Row("int on", "limits <low:0.000..15000000.000> <high:0.000..15000000.000>", Class::Load, "int-pin", "Output with limits in lx", intOnLimits).change(INT_EFFECT).example("int on limits 10 1000 confirm"),
    Row("int on", "sample", Class::Load, "int-pin", "Output with a pulse for each sample", intOnSample).change(INT_EFFECT),
    Row("int on", "fifo", Class::Load, "int-pin", "Output with a pulse for four samples", intOnFifo).change(INT_EFFECT),
    Row("limit", "<word:0..65535>", Class::Cached, "int-pin", "What a limit word means", limitWord).example("limit 0xBFFF"),
    Row("limit", "lux <0.000..15000000.000>", Class::Cached, "int-pin", "Word for a light", limitLux).example("limit lux 100"),

    Row("reg", "<reg:0..11>", Class::Read, "registers", "Read a register, 12 is flags and 17 is id", showRegister).example("reg 10"),
    Row("dump", "", Class::Clears, "registers", "Read registers 0 to 12, that clears the flags", dump),
    Row("wreg", "<reg:8..11> <value:0..65535>", Class::Load, "registers", "Raw write, recover puts the settings back", writeRegister).change(RAW_EFFECT).example("wreg 8 0x1234 confirm"),
    Row("config write", "<value:0..65535>", Class::Load, "registers", "Register 10, the driver takes it over", writeConfig).change(RAW_EFFECT).example("config write 0x3208 confirm"),
    Row("intcfg write", "<value:0..65535>", Class::Load, "registers", "Register 11, the driver takes it over", writeIntConfig).change(RAW_EFFECT).example("intcfg write 0x8011 confirm"),

    Row("scan", "", Class::Read, "bus", "Look for devices", scan),
    Row("probe", "", Class::Read, "bus", "Does the chip answer with its identity?", probe),
    Row("probe", "<addr:0x08..0x77>", Class::Read, "bus", "Does a device answer at this address?", probeAddress).example("probe 0x45"),
    Row("id", "", Class::Read, "bus", "Read the identity", showIdentity),
    Row("addr", "", Class::Cached, "bus", "Selected address and package, and the address in use", showSelected),
    Row("addr", "<addr:0x44..0x46>", Class::Cached, "bus", "Select the address for init and own bind", selectAddress).example("addr 0x45"),
    Row("package", "<sot|pico>", Class::Cached, "bus", "Select the package for init and own bind", selectPackage).example("package sot"),
    Row("package use", "<sot|pico>", Class::Setting, "bus", "Change it in the running driver", setPackage).example("package use sot"),
    Row("alert", "", Class::Bus, "bus", "Ask who holds INT (SMBus)", alert).change("the device that answers lets its line go, that can be another one"),
    Row("busreset", "", Class::Bus, "bus", "General call reset, then init", busReset).change(RESET_EFFECT),
    Row("busreset apply", "", Class::Bus, "bus", "General call reset, then the last settings again", busResetApply).change(RESET_EFFECT),
    Row("busrecover", "", Class::Bus, "bus", "Free a stuck bus", busRecover).change("clocks go out that end the transfer of any device"),

    Row("own", "", Class::Cached, "owner", "State of the jobs that own poll moves on", ownState),
    Row("own bind", "", Class::Setting, "owner", "Bind to the address of addr, without clock and transfer", ownBind),
    Row("own attach", "", Class::Setting, "owner", "Check the identity and write the settings", ownAttach),
    Row("own read", "", Class::Clears, "owner", "Read the new sample", ownRead),
    Row("own burst", "", Class::Clears, "owner", "Read the new sample and the three before it", ownBurst),
    Row("own measure", "<range:0..12> <ctime:0..11> <power|cont> <on|off>", Class::Setting, "owner", "As measure", ownMeasure).example("own measure 12 8 cont off"),
    Row("own reset", "", Class::Bus, "owner", "As busreset apply", ownReset).change(RESET_EFFECT),
    Row("own poll", "<transfers:0..255>", Class::Setting, "owner", "Move it on with so many transfers at most", ownPoll)
        .example("own poll 1")
        .step("own attach,own read,own burst,own measure,own reset"),
    Row("own unbind", "", Class::Setting, "owner", "Forget chip and settings, no transfer", ownUnbind),

    Row("stress", "<count:1..100000>", Class::Clears, "tests", "Many measurements, one row for 100", stress).example("stress 1000"),
    Row("selftest", "", Class::Setting, "tests", "All kinds of calls. INT is off meanwhile, the flags are clear then", selftest),
};
static_assert(firstBadRow(TABLE) == -1);

const char* cleanOf(std::string_view gitStatus) { return gitStatus == "clean" ? "yes" : gitStatus == "dirty" ? "no" : "unknown"; }

}  // namespace

// ---------------------------------------------------------------- the program around it
I2cResult Opt4001Console::ReportedBus::transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) {
  ++owner_.transfers;
  const I2cResult r = owner_.board.bus.transfer(address, tx, txSize, rx, rxSize, limitMs);
  if (r.ok() && rxSize == 2 && txSize && tx[0] == cmd::REG_DEVICE_ID && (rx[0] << 8 | rx[1]) == cmd::DEVICE_ID_RESET) owner_.answered = address;
  // Two reads change something: FLAGS are clear then, and who answers to an alert lets INT go. Without an alert nobody answers.
  const bool isAlert = address == cmd::ALERT_RESPONSE_ADDRESS;
  const bool changes = !rxSize || isAlert || (txSize && tx[0] <= cmd::REG_FLAGS && tx[0] + rxSize / 2 > cmd::REG_FLAGS);
  const bool isNobody = r.noEffect() || (isAlert && r.maybeNack);
  owner_.console.effect(!changes || isNobody ? Effect::None : r.ok() ? Effect::Changed : Effect::Unknown);
  return r;
}

Opt4001Console::Opt4001Console(const Opt4001Board& mainBoard)
    : board(mainBoard),
      identity{"OPT4001", opt::VERSION, mainBoard.commit, cleanOf(mainBoard.gitStatus), "OPT4001", "config,thresholds,int"},
      console(mainBoard.port, identity, TABLE),
      bus(*this) {
  app = this;
}
void Opt4001Console::start() { console.start(startChip); }
const Row* Opt4001Console::table(size_t& rows) {
  rows = std::size(TABLE);
  return TABLE;
}
