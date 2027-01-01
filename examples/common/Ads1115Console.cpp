#include "Ads1115Console.h"

#include <iterator>

#include "Ads1115Bus.h"

using namespace testkit;
namespace ads = ::ADS1115;  // the driver class has the name of its namespace
namespace cmd = ::ADS1115::cmd;
using ads::Err;
using ads::Status;

namespace {

constexpr uint32_t TRANSFER_MS = 50;  // limit of one transfer
constexpr uint32_t WAIT_MS = 2000;    // limit of one call that waits. The slowest wait of the chip is 140 ms, the rest is for commands meanwhile
constexpr uint32_t END_MS = 2500;     // and of the command around it, with time for settled()

Ads1115Console* app = nullptr;
ads::ADS1115& adc() { return app->adc; }
uint32_t now() { return app->board.port.now(); }

// ---------------------------------------------------------------- names
// BUSY and CANCELLED without DRIVER_ are words of the console and mean its job.
constexpr const char* ERRORS[] = {
    "OK", "NOT_INITIALIZED", "INVALID_CONFIG", "I2C_ERROR", "TIMEOUT", "INVALID_PARAM", "DEVICE_NOT_FOUND", "CONVERSION_NOT_READY",
    "DRIVER_BUSY", "IN_PROGRESS", "I2C_NACK_ADDR", "I2C_NACK_DATA", "I2C_TIMEOUT", "I2C_BUS", "OFFLINE", "UNSUPPORTED_OPERATION",
    "READBACK_MISMATCH", "HARDWARE_CONFIG_DIRTY", "CLOCK_STALLED", "DRIVER_CANCELLED", "CONFIG_UNKNOWN", "RESULT_NOT_AVAILABLE", "TOKEN_MISMATCH", "INDETERMINATE"};
static_assert(std::size(ERRORS) == static_cast<size_t>(Err::INDETERMINATE) + 1);
constexpr const char* DRIVER_STATES[] = {"UNINIT", "READY", "DEGRADED", "OFFLINE"};
constexpr const char* CONFIG_STATES[] = {"UNBOUND", "UNCONFIGURED", "APPLYING", "VERIFIED", "UNKNOWN"};
constexpr const char* OPERATIONS[] = {"none", "init", "apply", "recover", "read", "shutdown"};
constexpr const char* OPERATION_STATES[] = {"IDLE", "ACTIVE", "RECONCILING", "SUCCEEDED", "FAILED", "CANCELLED", "TIMED_OUT", "INDETERMINATE"};
constexpr const char* STEPS[] = {
    "IDLE", "WRITE_CONFIG", "WAIT_CONVERSION", "POLL_READY", "READ_CONVERSION", "WRITE_LOW", "WRITE_HIGH", "WRITE_CONFIG", "VERIFY_LOW",
    "VERIFY_HIGH", "VERIFY_CONFIG", "PROBE", "WAIT_IDLE", "WRITE_IDLE", "COMPLETE", "FAILED", "CANCELLED", "TIMED_OUT"};
static_assert(std::size(STEPS) == static_cast<size_t>(ads::JobState::TIMED_OUT) + 1);
constexpr const char* CANCELS[] = {"nothing_ran", "before_effect", "after_effect", "waited_for_idle"};
constexpr const char* INPUTS[] = {"AIN0-AIN1", "AIN0-AIN3", "AIN1-AIN3", "AIN2-AIN3", "AIN0", "AIN1", "AIN2", "AIN3"};
constexpr const char* QUEUES[] = {"1", "2", "4", "disable"};

template <size_t N, class E>
const char* nameOf(const char* const (&names)[N], E e) {
  return static_cast<size_t>(e) < N ? names[static_cast<size_t>(e)] : "unknown";
}
const char* yesNo(bool yes) { return yes ? "yes" : "no"; }

Result answer(const Status& s) {
  if (s.ok() || s.inProgress()) return {};
  return {nameOf(ERRORS, s.code), static_cast<int32_t>(s.code), s.detail, s.msg};
}
Status different(uint16_t found) { return Status::Error(Err::READBACK_MISMATCH, "The chip has another value", found); }

// ---------------------------------------------------------------- regular work and waiting
/// An operation of the "own" rows moves only with "own poll", so it is left alone here.
void work() {
  if (!adc().isInitialized() || adc().jobActive()) return;
  const Result r = answer(adc().service(now()));
  if (app->serviceError.ok()) app->serviceError = r;
}
/// In jobs instead of keepGoing() and pause().
bool goOn(Call& c, uint32_t ms = 0) {
  const bool go = c.pause(ms);
  work();
  return go;
}

/// The driver calls this again and again while it waits inside of a call.
void onWait(void*) { app->console.wait(1, END_MS); }

/// Moves the operation to its end and takes its result. After an error or a cancel the driver waits without the bus until the chip
/// must be idle. The operation of a call ends in WAIT_MS and this wait takes 140 ms, so the limit is only for a clock that stands.
Status finish(ads::OperationResult& result) {
  const ads::OperationToken token = adc().activeOperationToken();
  for (const uint32_t begin = now(); adc().jobActive() && now() - begin < END_MS;) {
    (void)adc().poll(now(), 1);
    onWait(nullptr);
  }
  const Status s = adc().takeResult(token, result);
  return s.ok() ? result.status : s;
}
/// For every driver call that waits. After some errors it leaves its operation open, and then every other call says BUSY.
/// The first error stays the answer.
Status settled(const Status& s) {
  ads::OperationResult rest;
  if (adc().jobActive()) (void)finish(rest);
  return s;
}

// ---------------------------------------------------------------- registers
constexpr unsigned field(uint16_t word, uint16_t mask, uint8_t bit) { return (word & mask) >> bit; }
constexpr uint16_t withoutStart(uint16_t word) { return word & static_cast<uint16_t>(~cmd::MASK_OS); }  // the bit reads as "idle"

struct Registers {
  uint16_t config = 0, low = 0, high = 0;
};
Status readRegisters(Registers& r) {
  Status s = adc().readConfig(r.config);
  if (s.ok()) s = adc().readRegister(cmd::REG_LO_THRESH, r.low);
  if (s.ok()) s = adc().readRegister(cmd::REG_HI_THRESH, r.high);
  r.config = withoutStart(r.config);
  return s;
}
/// What the chip holds with this profile.
Registers registersOf(const ads::DeviceProfile& p) {
  const auto bits = [](auto value, uint8_t bit) { return static_cast<unsigned>(value) << bit; };
  const unsigned word = bits(p.defaultMux, cmd::BIT_MUX) | bits(p.defaultGain, cmd::BIT_PGA) | bits(p.mode, cmd::BIT_MODE) | bits(p.dataRate, cmd::BIT_DR) |
                        bits(p.comparator.mode, cmd::BIT_COMP_MODE) | bits(p.comparator.polarity, cmd::BIT_COMP_POL) |
                        bits(p.comparator.latch, cmd::BIT_COMP_LAT) | bits(p.comparator.queue, cmd::BIT_COMP_QUE);
  return {static_cast<uint16_t>(word), static_cast<uint16_t>(p.comparator.lowThreshold), static_cast<uint16_t>(p.comparator.highThreshold)};
}
bool operator==(const Registers& a, const Registers& b) { return a.config == b.config && a.low == b.low && a.high == b.high; }

/// The values of mux, gain, rate, mode, comp_* are the arguments of the rows that set them.
void showInput(Call& c, const Result& r, uint16_t word) {
  const unsigned mux = field(word, cmd::MASK_MUX, cmd::BIT_MUX), pga = field(word, cmd::MASK_PGA, cmd::BIT_PGA), rate = field(word, cmd::MASK_DR, cmd::BIT_DR);
  const unsigned gain = pga > 5 ? 5 : pga;  // the codes 6 and 7 are the same range
  c.value("mux", r, mux);
  c.value("input", r, INPUTS[mux]);
  c.value("gain", r, gain);
  c.value("range_uv", r, ads::gainFullScaleMicrovolts(static_cast<ads::Gain>(gain)), named("range", 6, "V"));
  c.value("rate", r, rate);
  c.value("sps", r, ads::dataRateSps(static_cast<ads::DataRate>(rate)), named("speed", 0, "SPS"));
  c.value("mode", r, word & cmd::MASK_MODE ? "single" : "cont");
}
void showComparator(Call& c, const Result& r, const Registers& chip) {
  const int16_t low = static_cast<int16_t>(chip.low), high = static_cast<int16_t>(chip.high);
  const unsigned queue = field(chip.config, cmd::MASK_COMP_QUE, cmd::BIT_COMP_QUE);
  c.value("comp_use", r, queue == 3 ? "off" : low >= 0 && high < 0 ? "ready" : "limits");
  c.value("comp_mode", r, chip.config & cmd::MASK_COMP_MODE ? "window" : "trad");
  c.value("comp_pol", r, chip.config & cmd::MASK_COMP_POL ? "high" : "low");
  c.value("comp_latch", r, field(chip.config, cmd::MASK_COMP_LAT, cmd::BIT_COMP_LAT));
  c.value("comp_queue", r, QUEUES[queue]);
  c.value("low", r, low);
  c.value("high", r, high);
}

// ---------------------------------------------------------------- state
Result showState(Call& c) {
  ads::SettingsSnapshot s;
  const Result r = answer(adc().getSettings(s));
  c.value("state", nameOf(DRIVER_STATES, s.state));
  c.value("config_state", nameOf(CONFIG_STATES, s.configurationState), named("settings"));
  c.value("dirty", yesNo(s.hardwareConfigDirty));
  c.value("conversion", s.conversionReady ? "ready" : s.conversionStarted ? "running" : "none");
  c.value("service_error", app->serviceError.ok() ? "none" : app->serviceError.name, named("error of the regular work"));
  return r;
}
Result health(Call& c) {
  ads::ADS1115& d = adc();
  c.value("state", nameOf(DRIVER_STATES, d.driverState()));
  c.value("online", yesNo(d.isOnline()));
  c.value("failures", d.consecutiveFailures(), named("failures in a row"));
  c.value("total_failed", d.totalFailures());
  c.value("total_ok", d.totalSuccess());
  c.value("last_ok_ms", d.lastOkMs(), named("last good transfer at", 0, "ms"));
  c.value("last_error_ms", d.lastErrorMs(), named("last failed transfer at", 0, "ms"));
  c.value("last_error", nameOf(ERRORS, d.lastError().code));
  c.value("last_detail", d.lastError().detail);
  c.value("dirty_error", nameOf(ERRORS, d.hardwareConfigDirtyError().code));
  c.value("dirty_detail", d.hardwareConfigDirtyError().detail);
  return {};
}
/// The settings that the driver remembers. "config" reads them from the chip.
ads::DeviceProfile remembered() {
  const ads::Config& all = adc().getConfig();
  ads::DeviceProfile p;
  p.i2cAddress = all.i2cAddress;
  p.defaultMux = adc().getMux();
  p.defaultGain = adc().getGain();
  p.dataRate = adc().getDataRate();
  p.mode = adc().getMode();
  p.comparator.mode = adc().getComparatorMode();
  p.comparator.polarity = adc().getComparatorPolarity();
  p.comparator.latch = adc().getComparatorLatch();
  p.comparator.queue = adc().getComparatorQueue();
  p.comparator.lowThreshold = all.compThresholdLow;
  p.comparator.highThreshold = all.compThresholdHigh;
  return p;
}
Result settings(Call& c) {
  const ads::Config& all = adc().getConfig();
  const Registers wanted = registersOf(remembered());
  showInput(c, {}, wanted.config);
  showComparator(c, {}, wanted);
  c.value("ready_mode", yesNo(adc().isConversionReadyModeEnabled()));
  c.value("ready_by_pin", yesNo(adc().usesAlertRdyPinForConversionReady()));
  c.value("alert_level", !adc().isAlertRdyPinConfigured() ? "none" : all.gpioRead(all.alertRdyPin, all.gpioUser) ? "high" : "low");
  return {};
}
Result timing(Call& c) {
  const ads::DataRate rate = adc().getDataRate();
  c.value("conversion_ms", adc().getConversionTimeMs(), named("driver waits", 0, "ms"));
  c.value("worst_us", ads::worstCaseConversionTimeUs(rate), named("slowest conversion", 3, "ms"));
  c.value("read_ms", ads::operationDeadlineMs(1, rate, 4 * TRANSFER_MS), named("one read at most", 0, "ms"));
  c.value("lsb_nv", static_cast<int32_t>(adc().getLsbVoltage() * 1e9F + 0.5F), named("one step", 3, "uV"));
  return {};
}

// ---------------------------------------------------------------- bus
Result scan(Call& c) {
  c.startJob(60000);
  Result first;
  uint32_t found = 0;
  for (uint8_t address = 0x08; address <= 0x77 && goOn(c); ++address) {
    const I2cResult r = app->bus.probe(address, TRANSFER_MS);
    if (r.ok()) c.hexValue("addr", address, 2, plain()), ++found;
    else if (r.cause != I2cCause::Nack && first.ok()) first = answer(ads1115_bus::answer(r));
  }
  if (first.ok()) c.atEnd("found", found);
  return first;
}
Result showAddress(Call& c) {
  c.hexValue("addr", app->selected, 2, named("selected"));
  if (adc().isBound()) c.hexValue("used", adc().getConfig().i2cAddress, 2);
  else c.value("used", "none");
  return {};
}
Result selectAddress(Call& c) {
  app->selected = static_cast<uint8_t>(c.integer(0));
  return showAddress(c);
}
Result showPresence(Call& c, const Result& r, uint8_t address) {
  if (!r.ok()) return r;
  c.hexValue("addr", address, 2, named("answers at"));
  c.value("identity", "none");  // the chip has no number of its own
  return r;
}
Result probe(Call& c) { return showPresence(c, answer(adc().probe()), adc().getConfig().i2cAddress); }
Result probeAddress(Call& c) {
  const uint8_t address = static_cast<uint8_t>(c.integer(0));
  return showPresence(c, answer(ads1115_bus::answer(app->bus.probe(address, TRANSFER_MS))), address);
}
Result alert(Call& c) {
  ads::AlertResponse who;
  const Result r = answer(adc().readAlertResponse(who));
  if (!r.ok()) return r;
  c.hexValue("addr", who.address, 2);
  c.value("side", who.aboveHighThreshold ? "high" : "low");
  c.effect(Effect::Changed);  // a read that ends the latched alert
  return r;
}
Result busReset(Call& c) {
  Status s = adc().generalCallReset();
  if (s.ok() && adc().isInitialized()) {
    for (int tick = 0; tick < 2; ++tick) app->board.port.sleep();  // the chip needs 50 us, and one tick can be shorter
    uint16_t word = 0;
    s = adc().readConfig(word);
    if (s.ok() && word != cmd::CONFIG_DEFAULT) s = different(word);
    c.verified(s.ok());
  }
  return answer(s);
}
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
Status readOne(int16_t& code, int32_t& microvolts) {
  const Status s = settled(adc().readBlocking(code, WAIT_MS));
  return s.ok() ? ads::rawToMicrovolts(code, adc().getGain(), microvolts) : s;
}
void showSample(Call& c, const Result& r, int16_t code, int32_t microvolts) {
  c.value("raw", r, code);
  c.value("uv", r, microvolts, named("voltage", 6, "V"));
}
Result read(Call& c) {
  int16_t code = 0;
  int32_t microvolts = 0;
  const Result r = answer(readOne(code, microvolts));
  showSample(c, r, code, microvolts);
  c.value("input", r, nameOf(INPUTS, adc().getMux()));
  c.value("range_uv", r, ads::gainFullScaleMicrovolts(adc().getGain()), named("range", 6, "V"));
  return r;
}
bool isBusError(Err e) { return e == Err::I2C_ERROR || (e >= Err::I2C_NACK_ADDR && e <= Err::I2C_BUS); }
/// Gives each new conversion to show(result, code, microvolts). After a lost transfer recover() writes the settings again. That changes
/// nothing, because the driver only starts a conversion if it has verified them. Every other error ends the job without a write:
/// then the settings are not known, and "recover" could switch ALERT/RDY on.
template <class ShowFunction>
void readMany(Call& c, ShowFunction&& show) {
  const uint32_t count = static_cast<uint32_t>(c.integer(0));
  c.startSamples(count * (adc().getConversionTimeMs() + 2 * TRANSFER_MS) + WAIT_MS);
  Status repaired;
  for (uint32_t i = 0; i < count && goOn(c); ++i) {
    int16_t code = 0;
    int32_t microvolts = 0;
    const Status s = repaired.ok() ? readOne(code, microvolts) : repaired;
    show(answer(s), code, microvolts);
    if (!s.ok() && !isBusError(s.code)) return;
    if (!s.ok()) repaired = settled(adc().recover());
  }
}
Result readRows(Call& c) {
  readMany(c, [&](const Result& r, int16_t code, int32_t microvolts) {
    c.sample(r);
    c.value("raw", r, code, numbered());
    c.value("uv", r, microvolts, named("voltage", 6, "V"));
  });
  return {};
}
Result stress(Call& c) {
  Samples samples("uv", 6, "V");
  readMany(c, [&](const Result& r, int16_t, int32_t microvolts) {
    c.sample(samples, r, microvolts);
    if (samples.count() == 100) c.row(samples);
  });
  c.row(samples);
  return {};
}
/// The code is IN_PROGRESS if it runs.
Status startedAs(const Status& s) {
  if (s.inProgress()) app->serviceError = {};
  return s;
}
Result start(Call&) { return answer(startedAs(adc().startConversion())); }
Result startAt(Call& c) {
  const uint16_t mux = static_cast<uint16_t>(c.integer(0));
  Status s = startedAs(adc().startConversion(static_cast<ads::Mux>(mux)));
  uint16_t word = 0;
  if (s.inProgress()) s = adc().readConfig(word);
  if (s.ok() && field(word, cmd::MASK_MUX, cmd::BIT_MUX) != mux) s = different(word);
  c.verified(s.ok());
  return answer(s);
}
/// The regular work asks the chip too. If its transfer failed, the driver gave the conversion up and would say "no" for ever.
Result ready(Call& c) {
  bool isReady = false;
  const Result r = answer(adc().readConversionReady(isReady));
  const bool lost = !isReady && !app->serviceError.ok();
  c.value("ready", r, lost ? "failed" : yesNo(isReady));
  if (lost) c.value("service_error", app->serviceError.name);
  return r;
}
Result raw(Call& c) {
  int16_t code = 0;
  const Result r = answer(adc().readRaw(code));
  c.value("raw", r, code);
  return r;
}
Result latest(Call& c) {
  int16_t code = 0;
  const Result r = answer(adc().readLatestRaw(code));
  c.value("raw", r, code);
  return r;
}
int32_t toMicrovolts(float volts) { return static_cast<int32_t>(static_cast<double>(volts) * 1e6 + (volts < 0 ? -0.5 : 0.5)); }
Result voltage(Call& c) {
  float volts = 0;
  const Result r = answer(adc().readVoltage(volts));
  showSample(c, r, adc().lastRawValue(), toMicrovolts(volts));
  return r;
}

// ---------------------------------------------------------------- settings
ads::Config setup() {
  ads::Config config;
  ads1115_bus::connect(config, app->bus);
  config.i2cAddress = app->selected;
  config.i2cTimeoutMs = TRANSFER_MS;
  config.nowMs = [](void*) { return now(); };
  config.cooperativeYield = onWait;
  config.alertRdyPin = app->board.alertPin;
  config.gpioRead = app->board.readPin;
  return config;
}
/// The driver has written all settings and has read them again.
Result verified(Call& c, const Status& s) {
  (void)settled(s);
  if (s.ok()) app->serviceError = {};
  c.verified(s.ok());
  return answer(s);
}
/// A setter of the driver only writes. recover() writes all settings again and compares them.
Result applied(Call& c, const Status& written) { return verified(c, written.ok() ? adc().recover() : written); }

Result init(Call& c) { return verified(c, adc().begin(setup())); }
Result startChip(Call& c) {
  const Result r = freeBus();
  return r.ok() ? init(c) : r;
}
Result recover(Call& c) { return verified(c, adc().recover()); }
Result shutdown(Call& c) { return verified(c, adc().shutdown()); }
Result config(Call& c) {
  Registers chip;
  const Result r = answer(readRegisters(chip));
  showInput(c, r, chip.config);
  showComparator(c, r, chip);
  return r;
}
Result setSingleEnded(Call& c) { return applied(c, adc().setMux(static_cast<ads::Mux>(static_cast<int64_t>(ads::Mux::AIN0_GND) + c.integer(0)))); }
Result setDifferential(Call& c) { return applied(c, adc().setMux(static_cast<ads::Mux>(c.integer(0)))); }
Result setGain(Call& c) { return applied(c, adc().setGain(static_cast<ads::Gain>(c.integer(0)))); }
Result setRate(Call& c) { return applied(c, adc().setDataRate(static_cast<ads::DataRate>(c.integer(0)))); }
Result setMode(Call& c) { return applied(c, adc().setMode(c.choice(0) ? ads::Mode::CONTINUOUS : ads::Mode::SINGLE_SHOT)); }

Result comparator(Call& c) {
  Registers chip;
  int16_t low = 0, high = 0;
  Status s = adc().readConfig(chip.config);
  if (s.ok()) s = adc().getThresholds(low, high);
  chip.low = static_cast<uint16_t>(low);
  chip.high = static_cast<uint16_t>(high);
  showComparator(c, answer(s), chip);
  return answer(s);
}
Result setCompMode(Call& c) { return applied(c, adc().setComparatorMode(static_cast<ads::ComparatorMode>(c.choice(0)))); }
Result setCompPolarity(Call& c) { return applied(c, adc().setComparatorPolarity(static_cast<ads::ComparatorPolarity>(c.choice(0)))); }
Result setCompLatch(Call& c) { return applied(c, adc().setComparatorLatch(static_cast<ads::ComparatorLatch>(c.integer(0)))); }
Result setCompQueue(Call& c) { return applied(c, adc().setComparatorQueue(static_cast<ads::ComparatorQueue>(c.choice(0)))); }
Result setCompReady(Call& c) { return verified(c, adc().enableConversionReadyPin()); }
/// Also takes the limits of the ready pin, so that everything "config" shows can be written again.
Result setCompLimits(Call& c) {
  const int16_t low = static_cast<int16_t>(c.integer(0)), high = static_cast<int16_t>(c.integer(1));
  return low == 0 && high == INT16_MIN ? setCompReady(c) : applied(c, adc().setThresholds(low, high));
}
/// Only the queue bits change, so the chip goes on measuring.
Status switchOff(uint8_t address) {
  uint8_t tx[] = {cmd::REG_CONFIG, 0, 0}, rx[] = {0, 0};
  Status s = ads1115_bus::answer(app->bus.transfer(address, tx, 1, tx + 1, 2, TRANSFER_MS));
  if (!s.ok()) return s;
  tx[1] &= static_cast<uint8_t>(~(cmd::MASK_OS >> 8));  // a read 1 means "idle", a written 1 would start a conversion
  tx[2] |= cmd::COMP_QUE_DISABLE;
  s = ads1115_bus::answer(app->bus.transfer(address, tx, 3, nullptr, 0, TRANSFER_MS));
  if (s.ok()) s = ads1115_bus::answer(app->bus.transfer(address, tx, 1, rx, 2, TRANSFER_MS));
  const uint16_t wanted = static_cast<uint16_t>(tx[1] << 8 | tx[2]), found = static_cast<uint16_t>(rx[0] << 8 | rx[1]);
  return s.ok() && withoutStart(found) != wanted ? different(found) : s;
}
/// Works in every state, because the runner uses it to end a load. It never switches ALERT/RDY on: recover() would do that if a raw
/// write or a restart of the chip has switched it off.
Result comparatorOff(Call& c) {
  if (!adc().isInitialized()) {
    c.hexValue("addr", app->answered, 2);
    return verified(c, switchOff(app->answered));
  }
  ads::DeviceProfile off = remembered();
  off.comparator.use = ads::ComparatorUse::OFF;
  off.comparator.queue = ads::ComparatorQueue::DISABLE;
  const auto start = [&] { return adc().startApplyProfile(off, now(), now() + WAIT_MS, app->token); };
  Status s = start();
  if (s.code == Err::BUSY) {
    (void)adc().invalidateDeviceState();  // now the driver waits until a conversion that runs or may run has ended
    s = start();
  }
  ads::OperationResult result;
  return verified(c, s.inProgress() ? finish(result) : s);
}

// ---------------------------------------------------------------- registers
Result sameWord(Call& c, Status s, uint8_t reg, uint16_t wanted) {
  uint16_t found = 0;
  if (s.ok()) s = adc().readRegister16(reg, found);
  if (s.ok() && (reg == cmd::REG_CONFIG ? withoutStart(found ^ wanted) : found ^ wanted) != 0) s = different(found);
  c.verified(s.ok());
  return answer(s);
}
Result showRegister(Call& c) {
  uint16_t word = 0;
  const Result r = answer(adc().readRegister16(static_cast<uint8_t>(c.integer(0)), word));
  if (r.ok()) c.hexValue("value", word, 4);
  return r;
}
Result writeRegister(Call& c) {
  const uint8_t reg = static_cast<uint8_t>(c.integer(0));
  const uint16_t word = static_cast<uint16_t>(c.integer(1));
  return sameWord(c, adc().writeRegister16(reg, word), reg, word);
}
Result writeConfig(Call& c) {
  uint16_t word = static_cast<uint16_t>(c.integer(0));
  const Status s = adc().writeConfig(word);
  if ((word & cmd::MASK_PGA) > cmd::PGA_0_256V) word = static_cast<uint16_t>((word & ~cmd::MASK_PGA) | cmd::PGA_0_256V);  // so does the driver
  return sameWord(c, s, cmd::REG_CONFIG, word);
}
Result invalidate(Call&) { return answer(adc().invalidateDeviceState()); }

// ---------------------------------------------------------------- operations of the owner style
/// Only "own poll" moves this operation on, "cancel" ends it.
Result byHand(Call& c, const Status& started) {
  if (!started.inProgress()) return answer(started);
  c.startJob(DAY_MS);
  while (adc().jobActive() && c.pause(20)) {
  }
  if (adc().jobActive()) c.atEnd("driver", nameOf(CANCELS, adc().cancelActiveOperation()));
  ads::OperationResult result;
  const Result r = answer(finish(result));
  c.verified(r.ok());
  if (result.sampleValid) {
    showSample(c, r, result.sample.rawCode, result.sample.microvolts);
    c.value("input", nameOf(INPUTS, result.sample.mux));
    c.value("range_uv", ads::gainFullScaleMicrovolts(result.sample.gain), named("range", 6, "V"));
    c.value("sequence", result.sample.sequence);
  }
  if (!result.laterStatus.ok()) c.atEnd("later", nameOf(ERRORS, result.laterStatus.code));
  if (result.hardwareStateUncertain) c.atEnd("settings", "unknown");
  return r;
}
Result ownState(Call& c) {
  c.value("bound", yesNo(adc().isBound()));
  c.value("initialized", yesNo(adc().isInitialized()));
  c.value("config_state", nameOf(CONFIG_STATES, adc().configurationState()), named("settings"));
  c.value("generation", adc().configurationGeneration());
  c.value("operation", nameOf(OPERATIONS, adc().operationKind()));
  c.value("operation_state", nameOf(OPERATION_STATES, adc().operationState()));
  c.value("step", nameOf(STEPS, adc().jobState()));
  c.value("last_status", nameOf(ERRORS, adc().lastJobStatus().code));
  c.value("token", adc().activeOperationToken().value);
  c.value("result_waits", yesNo(adc().terminalResultAvailable()));
  c.value("clock", yesNo(adc().getConfig().nowMs != nullptr));  // only init gives it. Without it read ends with INVALID_CONFIG
  return {};
}
/// With the default settings, so a comparator that was on for another chip is off.
Result ownBind(Call&) {
  ads::DriverConfig config;
  ads1115_bus::connect(config, app->bus);
  config.transferTimeoutMs = TRANSFER_MS;
  ads::DeviceProfile profile;
  profile.i2cAddress = app->selected;
  return answer(adc().bind(config, profile));
}
Result ownUnbind(Call&) {
  adc().unbind();
  return {};
}
Result ownInit(Call& c) { return byHand(c, adc().startInitialize(now(), now() + DAY_MS, app->token)); }
Result ownRecover(Call& c) { return byHand(c, adc().startRecover(now(), now() + DAY_MS, app->token)); }
Result ownShutdown(Call& c) { return byHand(c, adc().startShutdown(now(), now() + DAY_MS, app->token)); }
Result ownApply(Call& c) {
  ads::AppliedProfileSnapshot last;
  const Status s = adc().getAppliedProfile(last);
  return byHand(c, s.ok() ? adc().startApplyProfile(last.profile, now(), now() + DAY_MS, app->token) : s);
}
Result ownRead(Call& c) {
  ads::ChannelRequest request;
  request.mux = static_cast<ads::Mux>(static_cast<int64_t>(ads::Mux::AIN0_GND) + c.integer(0));
  request.gain = adc().getGain();
  return byHand(c, adc().startRead(request, now(), now() + DAY_MS, app->token));
}
Result ownPoll(Call& c) {
  const ads::PollResult p = adc().poll(now(), static_cast<uint8_t>(c.integer(0)));
  c.value("transfers", p.instructionsUsed);
  c.value("step", nameOf(STEPS, p.state));
  c.value("done", yesNo(p.done));
  return p.instructionsUsed ? answer(p.status) : Result{};  // without a transfer it is an old error
}

// ---------------------------------------------------------------- selftest
constexpr Result STOPPED = {"CANCELLED", -1, 0, ""};  // the console says why

/// The regular work asks the chip too, so its error ends the wait.
Result waitForReady(Call& c, const Status& started) {
  if (!started.ok() && !started.inProgress()) return answer(started);
  app->serviceError = {};
  bool isReady = false;
  while (!isReady) {
    if (!goOn(c, 1)) return STOPPED;
    const Status s = adc().readConversionReady(isReady);
    if (!app->serviceError.ok()) return app->serviceError;
    if (!s.ok()) return answer(s);
  }
  return {};
}
/// Until the operation of the driver has ended.
template <class Poll>
Result waitForEnd(Call& c, const Status& started, Poll&& poll) {
  if (!started.inProgress()) return answer(started);
  while (!poll().done) {
    if (!goOn(c, 1)) return STOPPED;
  }
  ads::OperationResult result;
  return answer(finish(result));
}

Result testProbe(Call&) {
  const uint32_t before = adc().totalSuccess() + adc().totalFailures();
  const Result r = answer(adc().probe());
  if (r.ok() && adc().totalSuccess() + adc().totalFailures() != before) return answer(Status::Error(Err::INDETERMINATE, "probe() has changed the health counters"));
  return r;
}
/// Every setting gets another value than it had. The comparator stays off, so nothing outside is switched.
Result testSetters(Call&) {
  const auto next = [](auto value, unsigned count) { return static_cast<decltype(value)>((static_cast<unsigned>(value) + 1) % count); };
  Status s = adc().disableComparator();
  if (s.ok()) s = adc().setMode(ads::Mode::SINGLE_SHOT);
  if (s.ok()) s = adc().recover();  // a chip that measured all the time is idle now
  if (s.ok()) s = adc().setMux(next(adc().getMux(), 8));
  if (s.ok()) s = adc().setGain(next(adc().getGain(), 6));
  if (s.ok()) s = adc().setDataRate(next(adc().getDataRate(), 8));
  if (s.ok()) s = adc().setComparatorMode(next(adc().getComparatorMode(), 2));
  if (s.ok()) s = adc().setComparatorPolarity(next(adc().getComparatorPolarity(), 2));
  if (s.ok()) s = adc().setComparatorLatch(next(adc().getComparatorLatch(), 2));
  if (s.ok()) s = adc().setThresholds(-1234, 1234);
  if (s.ok()) s = adc().recover();
  return answer(s);
}
Result testDirect(Call& c) {
  Result r = waitForReady(c, adc().startConversion());
  int16_t code = 0;
  if (r.ok()) r = answer(adc().readRaw(code));
  if (r.ok()) r = waitForReady(c, adc().startConversion());
  float volts = 0;
  if (r.ok()) r = answer(adc().readVoltage(volts));
  if (r.ok() && volts != adc().rawToVoltage(adc().lastRawValue())) return answer(Status::Error(Err::INDETERMINATE, "Voltage and code do not belong together"));
  return r;
}
Result testBlocking(Call&) {
  int16_t code = 0;
  float volts = 0;
  const Status s = adc().readBlocking(code, WAIT_MS);
  return answer(s.ok() ? adc().readBlockingVoltage(volts, WAIT_MS) : s);
}
Result testStaged(Call& c) {
  const Result r = waitForEnd(c, adc().startSingleShot(), [] { return adc().pollSingleShot(now()); });
  return r.ok() ? waitForEnd(c, adc().startApplyConfigJob(), [] { return adc().pollApplyConfig(now()); }) : r;
}
Result testContinuous(Call& c) {
  Result r = waitForReady(c, adc().setMode(ads::Mode::CONTINUOUS));
  int16_t code = 0;
  if (r.ok()) r = answer(adc().readRaw(code));
  if (r.ok()) r = answer(adc().readLatestRaw(code));
  return r.ok() ? answer(adc().shutdown()) : r;
}
constexpr struct {
  const char* name;
  Function run;
} CHECKS[] = {{"probe", testProbe}, {"setters", testSetters}, {"direct", testDirect}, {"blocking", testBlocking}, {"staged", testStaged}, {"continuous", testContinuous}};

/// Works whatever the test has left: a running operation, a conversion, a write that failed.
Status restore(const ads::DeviceProfile& profile) {
  Status s;
  for (int attempt = 0; attempt < 3; ++attempt) {
    ads::OperationResult result;
    (void)finish(result);
    (void)adc().invalidateDeviceState();  // now the driver stops the chip before it writes
    s = adc().startApplyProfile(profile, now(), now() + WAIT_MS, app->token);
    if (!s.inProgress()) return s;
    s = finish(result);
    Registers found;
    if (s.ok()) s = readRegisters(found);
    if (s.ok() && !(found == registersOf(profile))) s = different(found.config);
    if (s.ok()) break;
  }
  return s;
}
Result selftest(Call& c) {
  c.startJob(20000);
  ads::AppliedProfileSnapshot before;
  Registers found;
  Status s = adc().getAppliedProfile(before);
  if (s.ok() && before.state != ads::ConfigurationState::VERIFIED) s = Status::Error(Err::CONFIG_UNKNOWN, "The settings are not known, use recover first");
  if (s.ok()) s = readRegisters(found);
  if (s.ok() && !(found == registersOf(before.profile))) s = Status::Error(Err::READBACK_MISMATCH, "The chip has other settings, use recover first", found.config);
  if (!s.ok()) return answer(s);
  Result r;
  for (const auto& check : CHECKS) {
    if (!goOn(c)) break;
    r = check.run(c);
    if (!r.ok()) {
      c.atEnd("at", check.name);
      break;
    }
    c.value("passed", check.name, plain());
  }
  const Status back = restore(before.profile);
  c.cleanup(answer(back));
  c.restored(back.ok());
  return r;
}

// ---------------------------------------------------------------- table
constexpr const char* ALERT_EFFECT = "ALERT/RDY may switch what is connected to it";
constexpr const char* RAW_EFFECT = "the register is written without a check. It can turn ALERT/RDY on, which may switch what is connected to it";

constexpr Row TABLE[] = {
    HELP, VERSION.alias("ver"), STATUS(showState), RESULT, CANCEL, COLOR,

    Row("read", "", Class::Read, "measure", "New conversion, wait for it (mode single)", read).alias("readv"),
    Row("read", "<count:1..10000>", Class::Read, "measure", "New conversions, one row for each (mode single)", readRows).example("read 10"),
    Row("start", "", Class::Read, "measure", "Start a conversion and do not wait", start),
    Row("start", "<mux:0..7>", Class::Setting, "measure", "Switch the input and start. read and voltage then want recover", startAt).example("start 5"),
    Row("ready", "", Class::Read, "measure", "Is the conversion of start ready? failed: lost by an error", ready).alias("poll"),
    Row("raw", "", Class::Read, "measure", "Read the code when it is ready", raw),
    Row("latest", "", Class::Read, "measure", "Read the data register, ready or not", latest),
    Row("voltage", "", Class::Read, "measure", "Read the voltage when it is ready (mode single)", voltage),

    Row("init", "", Class::Setting, "chip", "Start the driver at the address of addr, default settings", init).alias("begin"),
    Row("config", "", Class::Read, "chip", "Read all settings from the chip", config).alias("cfg"),
    Row("settings", "", Class::Cached, "chip", "Settings that the driver remembers, level at ALERT/RDY", settings),
    Row("timing", "", Class::Cached, "chip", "Times and step of the remembered settings", timing),
    Row("ch", "<ain:0..3>", Class::Setting, "chip", "Input AINx to GND", setSingleEnded).example("ch 0"),
    Row("diff", "<pair:0..3>", Class::Setting, "chip", "Inputs 0: AIN0-AIN1, 1: 0-3, 2: 1-3, 3: 2-3", setDifferential).example("diff 0"),
    Row("gain", "<0..5>", Class::Setting, "chip", "Range 0: 6.144, 1: 4.096, 2: 2.048 to 5: 0.256 V", setGain).example("gain 2"),
    Row("rate", "<0..7>", Class::Setting, "chip", "Speed 0: 8, 1: 16 to 4: 128, 5: 250, 6: 475, 7: 860 SPS", setRate).example("rate 4"),
    Row("mode", "<single|cont>", Class::Setting, "chip", "Single conversions or one after the other", setMode).example("mode single"),
    Row("shutdown", "", Class::Setting, "chip", "Stop measuring, the chip sleeps in mode single", shutdown),
    Row("recover", "", Class::Setting, "chip", "Write the last wanted settings again, can switch ALERT/RDY on", recover),
    Row("invalidate", "", Class::Setting, "chip", "Tell the driver that the chip lost its settings", invalidate),
    Row("health", "", Class::Cached, "chip", "Counters and last errors of the driver", health).alias("drv,state"),

    Row("comp", "", Class::Read, "comparator", "Read the comparator settings from the chip", comparator),
    Row("comp disable", "", Class::Setting, "comparator", "Switch ALERT/RDY off, works in every state", comparatorOff).off(),
    Row("comp queue", "disable", Class::Setting, "comparator", "Switch ALERT/RDY off", comparatorOff).off(),
    Row("comp queue", "<1|2|4>", Class::Load, "comparator", "ALERT/RDY on after so many conversions", setCompQueue).change(ALERT_EFFECT).example("comp queue 1 confirm"),
    Row("comp th", "<low:-32768..32767> <high:-32768..32767>", Class::Load, "comparator", "Limits as codes, low < high", setCompLimits).change(ALERT_EFFECT).example("comp th -100 100 confirm"),
    Row("comp mode", "<trad|window>", Class::Load, "comparator", "Above high until below low, or outside", setCompMode).change(ALERT_EFFECT).example("comp mode window confirm"),
    Row("comp pol", "<low|high>", Class::Load, "comparator", "Active level of ALERT/RDY", setCompPolarity).change(ALERT_EFFECT).example("comp pol low confirm"),
    Row("comp latch", "<0..1>", Class::Load, "comparator", "1: ALERT/RDY stays until data is read", setCompLatch).change(ALERT_EFFECT).example("comp latch 0 confirm"),
    Row("comp rdy", "", Class::Load, "comparator", "ALERT/RDY shows the end of each conversion", setCompReady).change(ALERT_EFFECT),

    Row("reg", "<reg:0..3>", Class::Read, "registers", "Data, config, low limit, high limit", showRegister).example("reg 1"),
    Row("wreg", "<reg:1..3> <value:0..65535>", Class::Load, "registers", "Raw write, after it the driver wants recover", writeRegister).change(RAW_EFFECT).example("wreg 2 0x8000 confirm"),
    Row("config write", "<value:0..65535>", Class::Load, "registers", "Config word that the driver takes over", writeConfig).change(RAW_EFFECT).example("config write 0x0583 confirm"),

    Row("scan", "", Class::Read, "bus", "Look for devices", scan),
    Row("probe", "", Class::Read, "bus", "Does the chip answer? It has no identity", probe),
    Row("probe", "<addr:0x08..0x77>", Class::Read, "bus", "Does a device answer at this address?", probeAddress).example("probe 0x48"),
    Row("addr", "", Class::Cached, "bus", "Selected address and the one in use", showAddress),
    Row("addr", "<addr:0x48..0x4B>", Class::Cached, "bus", "Select the address for init and own bind", selectAddress).example("addr 0x48"),
    Row("alert", "", Class::Bus, "bus", "Ask who holds ALERT (SMBus)", alert).change("the device that answers lets ALERT go, that can be another one"),
    Row("busreset", "", Class::Bus, "bus", "General call reset", busReset).change("every device that knows the general call loses its settings"),
    Row("busrecover", "", Class::Bus, "bus", "Free a stuck bus", busRecover).change("clocks go out that end the transfer of any device"),

    Row("own", "", Class::Cached, "owner", "State of the operations that own poll moves on", ownState),
    Row("own bind", "", Class::Setting, "owner", "Bind to the address of addr, without clock and transfer", ownBind),
    Row("own init", "", Class::Setting, "owner", "Write and compare the settings", ownInit),
    Row("own apply", "", Class::Setting, "owner", "Write the last good settings again, can switch ALERT/RDY on", ownApply),
    Row("own recover", "", Class::Setting, "owner", "Write the last wanted settings again, can switch ALERT/RDY on", ownRecover),
    Row("own shutdown", "", Class::Setting, "owner", "Stop measuring", ownShutdown),
    Row("own read", "<ain:0..3>", Class::Setting, "owner", "Switch to AINx and read once", ownRead).example("own read 0"),
    Row("own poll", "<transfers:0..255>", Class::Setting, "owner", "Move it on, at most 3 at a time", ownPoll)
        .example("own poll 1")
        .step("own init,own apply,own recover,own shutdown,own read"),
    Row("own unbind", "", Class::Setting, "owner", "Forget chip and settings, no transfer", ownUnbind),

    Row("stress", "<count:1..100000>", Class::Read, "tests", "Many reads, one row for 100", stress).example("stress 1000"),
    Row("selftest", "", Class::Setting, "tests", "All kinds of calls, ALERT/RDY off meanwhile", selftest),
};
static_assert(firstBadRow(TABLE) == -1);

const char* cleanOf(std::string_view gitStatus) { return gitStatus == "clean" ? "yes" : gitStatus == "dirty" ? "no" : "unknown"; }

}  // namespace

// ---------------------------------------------------------------- the program around it
I2cResult Ads1115Console::ReportedBus::transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) {
  const I2cResult r = owner_.board.bus.transfer(address, tx, txSize, rx, rxSize, limitMs);
  if (r.ok() && address >= 0x48 && address <= 0x4B) owner_.answered = address;  // no general call and no alert address
  owner_.console.effect(rxSize || r.noEffect() ? Effect::None : r.ok() ? Effect::Changed : Effect::Unknown);
  return r;
}

Ads1115Console::Ads1115Console(const Ads1115Board& mainBoard)
    : board(mainBoard),
      identity{"ADS1115", ads::VERSION, mainBoard.commit, cleanOf(mainBoard.gitStatus), "ADS1115", "config,thresholds"},
      console(mainBoard.port, identity, TABLE),
      bus(*this) {
  app = this;
}
void Ads1115Console::start() { console.start(startChip); }
void Ads1115Console::poll() {
  work();
  console.poll();
}
const Row* Ads1115Console::table(size_t& rows) {
  rows = std::size(TABLE);
  return TABLE;
}
