/// @file test_basic.cpp
/// @brief Native contract tests for ADS1115 lifecycle and health behavior.

#include <unity.h>
#include <cstring>
#include <type_traits>
#include <Wire.h>

TwoWire Wire;
#define ARDUINO_ARCH_ESP32 1
#include "common/I2cTransport.h"
#undef ARDUINO_ARCH_ESP32

#define private public
#include "ADS1115/ADS1115.h"
#undef private

using namespace ADS1115;

namespace {

struct FakeBus {
  Status writeStatus = Status::Ok();
  Status readStatus = Status::Ok();
  Status failWriteStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -1);
  Status failReadStatus = Status::Error(Err::I2C_ERROR, "forced read failure", -1);
  uint16_t reg[4] = {
    cmd::CONVERSION_DEFAULT,
    cmd::CONFIG_DEFAULT,
    cmd::LO_THRESH_DEFAULT,
    cmd::HI_THRESH_DEFAULT
  };
  uint32_t nowMs = 1234;
  uint32_t writeCalls = 0;
  uint32_t readCalls = 0;
  uint32_t yieldCalls = 0;
  uint32_t failWriteOnCall = 0;
  uint32_t failReadOnCall = 0;
  bool applyFailedWrite = false;
  uint32_t writeAdvanceMs = 0;
  uint32_t readAdvanceMs = 0;
  uint32_t yieldAdvanceAfterCalls = 0;
  uint32_t lastWriteTimeoutMs = 0;
  uint32_t lastReadTimeoutMs = 0;
  uint16_t configReadOrMask = 0;
  uint16_t configReadXorMask = 0;
  uint16_t readOrMask[4] = {0, 0, 0, 0};
  uint16_t readXorMask[4] = {0, 0, 0, 0};
  uint8_t lastWriteReg = 0xFF;
  uint16_t lastWriteValue = 0;
  uint8_t expectedAddress = 0;
  uint8_t lastWriteAddress = 0;
  uint8_t lastReadAddress = 0;
  bool gpioLevel = true;
  bool modelConversionState = false;
  bool modeledConversionActive = false;
  bool modeledStopAfterConversion = false;
  uint32_t modeledConversionCompleteMs = 0;
  int16_t tracedLow[8] = {};
  int16_t tracedHigh[8] = {};
  uint8_t tracedPairs = 0;
  uint32_t generalCalls = 0;
  uint32_t alertReads = 0;
  uint8_t alertAnswer = 0;
  uint32_t lastAlertTimeoutMs = 0;
  uint32_t unusableComparatorStates = 0;  // Queue on with a pair that is not legal.
  uint32_t transfers = 0;
  uint32_t faultOnTransfer = 0;
  uint8_t faultKind = 0;  // See TransferFault.
};

enum TransferFault : uint8_t { NO_FAULT, ADDRESS_NACK, TIMEOUT_LOST, TIMEOUT_APPLIED, WRONG_DATA };

static_assert(!std::is_copy_constructible<ADS1115::ADS1115>::value,
              "ADS1115 driver instances must not be copy constructible");
static_assert(!std::is_copy_assignable<ADS1115::ADS1115>::value,
              "ADS1115 driver instances must not be copy assignable");
static_assert(!std::is_move_constructible<ADS1115::ADS1115>::value,
              "ADS1115 driver instances must not be move constructible");
static_assert(!std::is_move_assignable<ADS1115::ADS1115>::value,
              "ADS1115 driver instances must not be move assignable");
static_assert(std::is_trivially_copyable<SampleResult>::value,
              "Owner-safe samples must be trivially copyable");
static_assert(std::is_trivially_copyable<OperationResult>::value,
              "Owner-safe operation results must be trivially copyable");
static_assert(sizeof(SampleResult) <= 32U,
              "Owner-safe sample must remain fixed and compact");
static_assert(sizeof(OperationResult) <= 128U,
              "Owner-safe terminal result must remain bounded");

void resetIoCounters(FakeBus& bus) {
  bus.writeStatus = Status::Ok();
  bus.readStatus = Status::Ok();
  bus.writeCalls = 0;
  bus.readCalls = 0;
  bus.yieldCalls = 0;
  bus.failWriteOnCall = 0;
  bus.failReadOnCall = 0;
  bus.applyFailedWrite = false;
  bus.writeAdvanceMs = 0;
  bus.readAdvanceMs = 0;
  bus.yieldAdvanceAfterCalls = 0;
  bus.lastWriteTimeoutMs = 0;
  bus.lastReadTimeoutMs = 0;
  bus.configReadOrMask = 0;
  bus.configReadXorMask = 0;
  for (uint8_t reg = 0; reg < 4U; ++reg) {
    bus.readOrMask[reg] = 0;
    bus.readXorMask[reg] = 0;
  }
}

uint32_t fakeConversionTimeMs(uint16_t config) {
  const DataRate rate = static_cast<DataRate>(
      (config & cmd::MASK_DR) >> cmd::BIT_DR);
  return (worstCaseConversionTimeUs(rate) + 999U) / 1000U;
}

void updateFakeConversionState(FakeBus& bus) {
  if (!bus.modelConversionState || !bus.modeledConversionActive ||
      static_cast<int32_t>(bus.nowMs - bus.modeledConversionCompleteMs) < 0) {
    return;
  }
  if (bus.modeledStopAfterConversion ||
      (bus.reg[cmd::REG_CONFIG] & cmd::MASK_MODE) != cmd::MODE_CONTINUOUS) {
    bus.modeledConversionActive = false;
    bus.modeledStopAfterConversion = false;
    bus.reg[cmd::REG_CONFIG] |= cmd::OS_IDLE;
    return;
  }
  bus.modeledConversionCompleteMs =
      bus.nowMs + fakeConversionTimeMs(bus.reg[cmd::REG_CONFIG]);
  bus.reg[cmd::REG_CONFIG] &= static_cast<uint16_t>(~cmd::MASK_OS);
}

void applyFakeConfigWrite(FakeBus& bus, uint16_t value) {
  updateFakeConversionState(bus);
  const bool wasActive = bus.modeledConversionActive;
  bus.reg[cmd::REG_CONFIG] = value;
  if (wasActive) {
    bus.modeledStopAfterConversion =
        (value & cmd::MASK_MODE) == cmd::MODE_SINGLE_SHOT;
    bus.reg[cmd::REG_CONFIG] &= static_cast<uint16_t>(~cmd::MASK_OS);
    return;
  }

  const bool continuous =
      (value & cmd::MASK_MODE) == cmd::MODE_CONTINUOUS;
  const bool startSingleShot =
      !continuous && (value & cmd::MASK_OS) == cmd::OS_START;
  if (continuous || startSingleShot) {
    bus.modeledConversionActive = true;
    bus.modeledStopAfterConversion = !continuous;
    bus.modeledConversionCompleteMs = bus.nowMs + fakeConversionTimeMs(value);
    bus.reg[cmd::REG_CONFIG] &= static_cast<uint16_t>(~cmd::MASK_OS);
  } else {
    bus.modeledConversionActive = false;
    bus.modeledStopAfterConversion = false;
    bus.reg[cmd::REG_CONFIG] |= cmd::OS_IDLE;
  }
}

bool comparatorIsUsable(const FakeBus& bus) {
  const int16_t low = static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]);
  const int16_t high = static_cast<int16_t>(bus.reg[cmd::REG_HI_THRESH]);
  return (bus.reg[cmd::REG_CONFIG] & 0x0003U) == 0x0003U || high > low ||
         (low >= 0 && high < 0);
}

Status fakeWrite(uint8_t address, const uint8_t* data, size_t len, uint32_t timeoutMs,
                 void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->writeCalls++;
  const uint8_t fault =
      ++bus->transfers == bus->faultOnTransfer ? bus->faultKind : uint8_t{NO_FAULT};
  bus->lastWriteAddress = address;
  bus->lastWriteTimeoutMs = timeoutMs;
  bus->nowMs += bus->writeAdvanceMs;
  if (address == 0x00U) {
    if (data == nullptr || len != 1 || data[0] != 0x06U) {
      return Status::Error(Err::INVALID_PARAM, "invalid fake general call");
    }
    bus->generalCalls++;
    if (bus->writeStatus.ok() || bus->applyFailedWrite) {
      bus->reg[cmd::REG_CONVERSION] = 0x0000U;
      bus->reg[cmd::REG_CONFIG] = 0x8583U;
      bus->reg[cmd::REG_LO_THRESH] = 0x8000U;
      bus->reg[cmd::REG_HI_THRESH] = 0x7FFFU;
      bus->modeledConversionActive = false;
    }
    return bus->writeStatus;
  }
  if (data == nullptr || len != 3) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake I2C write");
  }
  if (bus->expectedAddress != 0 && address != bus->expectedAddress) {
    return Status::Error(Err::I2C_NACK_ADDR, "unexpected fake I2C address");
  }
  if (data[0] == cmd::REG_CONVERSION || data[0] > cmd::REG_HI_THRESH) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake writable register");
  }
  const bool failThisWrite =
      bus->failWriteOnCall != 0 && bus->writeCalls == bus->failWriteOnCall;
  if (failThisWrite && !bus->applyFailedWrite) {
    return bus->failWriteStatus;
  }
  if (!bus->writeStatus.ok() && !bus->applyFailedWrite) {
    return bus->writeStatus;
  }
  if (fault == ADDRESS_NACK) {
    return Status::Error(Err::I2C_NACK_ADDR, "no device", -31);
  }
  if (fault == TIMEOUT_LOST) {
    return Status::Error(Err::I2C_TIMEOUT, "lost write", -32);
  }
  if (fault == WRONG_DATA && data[0] != cmd::REG_CONFIG) {
    return Status::Ok();  // Acknowledged, but the register keeps its old value.
  }
  bus->lastWriteReg = data[0];
  bus->lastWriteValue = (static_cast<uint16_t>(data[1]) << 8) | data[2];
  if (bus->modelConversionState && bus->lastWriteReg == cmd::REG_CONFIG) {
    applyFakeConfigWrite(*bus, bus->lastWriteValue);
  } else {
    bus->reg[bus->lastWriteReg] = bus->lastWriteValue;
    if (bus->lastWriteReg == cmd::REG_CONFIG &&
        (bus->lastWriteValue & cmd::MASK_MODE) == cmd::MODE_SINGLE_SHOT &&
        (bus->lastWriteValue & cmd::MASK_OS) == cmd::OS_BUSY) {
      bus->reg[cmd::REG_CONFIG] |= cmd::OS_IDLE;
    }
  }
  if (bus->lastWriteReg != cmd::REG_CONFIG && bus->tracedPairs < 8U) {
    bus->tracedLow[bus->tracedPairs] = static_cast<int16_t>(bus->reg[cmd::REG_LO_THRESH]);
    bus->tracedHigh[bus->tracedPairs] = static_cast<int16_t>(bus->reg[cmd::REG_HI_THRESH]);
    bus->tracedPairs++;
  }
  if (!comparatorIsUsable(*bus)) {
    bus->unusableComparatorStates++;
  }
  if (fault == TIMEOUT_APPLIED) {
    return Status::Error(Err::I2C_TIMEOUT, "applied write", -33);
  }
  return failThisWrite ? bus->failWriteStatus : bus->writeStatus;
}

Status fakeWriteRead(uint8_t address, const uint8_t* txData, size_t txLen, uint8_t* rxData,
                     size_t rxLen, uint32_t timeoutMs, void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->readCalls++;
  const uint8_t fault =
      ++bus->transfers == bus->faultOnTransfer ? bus->faultKind : uint8_t{NO_FAULT};
  bus->lastReadAddress = address;
  bus->lastReadTimeoutMs = timeoutMs;
  bus->nowMs += bus->readAdvanceMs;
  if (bus->expectedAddress != 0 && address != bus->expectedAddress) {
    return Status::Error(Err::I2C_NACK_ADDR, "unexpected fake I2C address");
  }
  if (!bus->readStatus.ok()) {
    return bus->readStatus;
  }
  if (bus->failReadOnCall != 0 && bus->readCalls == bus->failReadOnCall) {
    return bus->failReadStatus;
  }
  if (txData == nullptr || txLen == 0 || (rxLen > 0 && rxData == nullptr)) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake I2C buffers");
  }
  if (txData[0] >= 4) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake register");
  }
  if (fault == ADDRESS_NACK || fault == TIMEOUT_LOST || fault == TIMEOUT_APPLIED) {
    return Status::Error(fault == ADDRESS_NACK ? Err::I2C_NACK_ADDR : Err::I2C_TIMEOUT,
                         "failed read", -34);
  }
  updateFakeConversionState(*bus);
  uint8_t reg = txData[0];
  uint16_t value = bus->reg[reg];
  if (fault == WRONG_DATA) {
    value ^= 0x0020U;
  }
  value = static_cast<uint16_t>((value | bus->readOrMask[reg]) ^ bus->readXorMask[reg]);
  if (txData[0] == cmd::REG_CONFIG) {
    value = static_cast<uint16_t>((value | bus->configReadOrMask) ^ bus->configReadXorMask);
  }
  if (rxLen >= 1) {
    rxData[0] = static_cast<uint8_t>((value >> 8) & 0xFF);
  }
  if (rxLen >= 2) {
    rxData[1] = static_cast<uint8_t>(value & 0xFF);
  }
  for (size_t i = 2; i < rxLen; ++i) {
    rxData[i] = 0;
  }
  return Status::Ok();
}

Status fakeRead(uint8_t address, uint8_t* rxData, size_t rxLen, uint32_t timeoutMs,
                void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->alertReads++;
  bus->lastAlertTimeoutMs = timeoutMs;
  if (address != 0x0CU || rxData == nullptr || rxLen != 1) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake alert read");
  }
  rxData[0] = bus->alertAnswer;
  return bus->readStatus;
}

uint32_t fakeNowMs(void* user) {
  return static_cast<FakeBus*>(user)->nowMs;
}

bool fakeGpioRead(int, void* user) {
  return static_cast<FakeBus*>(user)->gpioLevel;
}

void fakeYield(void*) {}

void fakeYieldAdvanceMs(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->yieldCalls++;
  bus->nowMs++;
}

void fakeYieldAdvanceEveryOtherCall(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->yieldCalls++;
  if ((bus->yieldCalls % 2U) == 0U) {
    bus->nowMs++;
  }
}

void fakeYieldAdvanceAfterThreshold(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->yieldCalls++;
  if (bus->yieldCalls >= bus->yieldAdvanceAfterCalls) {
    bus->nowMs++;
  }
}

Config makeConfig(FakeBus& bus) {
  Config cfg;
  cfg.i2cWrite = fakeWrite;
  cfg.i2cWriteRead = fakeWriteRead;
  cfg.i2cUser = &bus;
  cfg.nowMs = fakeNowMs;
  cfg.timeUser = &bus;
  cfg.gpioUser = &bus;
  cfg.offlineThreshold = 3;
  cfg.i2cTimeoutMs = 10;
  return cfg;
}

DriverConfig makeDriverConfig(FakeBus& bus) {
  DriverConfig cfg;
  cfg.i2cWrite = fakeWrite;
  cfg.i2cWriteRead = fakeWriteRead;
  cfg.i2cUser = &bus;
  cfg.transferTimeoutMs = 10;
  return cfg;
}

DeviceProfile makeDeviceProfile() {
  DeviceProfile profile;
  profile.i2cAddress = 0x48;
  profile.defaultMux = Mux::AIN0_GND;
  profile.defaultGain = Gain::FSR_2_048V;
  profile.dataRate = DataRate::SPS_128;
  profile.mode = Mode::SINGLE_SHOT;
  profile.comparator.use = ComparatorUse::OFF;
  profile.comparator.queue = ComparatorQueue::DISABLE;
  return profile;
}

uint32_t ownerConversionTimeMs(DataRate rate) {
  return (worstCaseConversionTimeUs(rate) + 999U) / 1000U;
}

OperationResult initializeOwnerSafe(ADS1115::ADS1115& dev, FakeBus& bus,
                                    const DeviceProfile& profile,
                                    uint32_t nowMs = 100U) {
  const uint32_t writesBeforeBind = bus.writeCalls;
  const uint32_t readsBeforeBind = bus.readCalls;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), profile).ok());
  TEST_ASSERT_EQUAL_UINT32(writesBeforeBind, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsBeforeBind, bus.readCalls);

  OperationToken token;
  Status st = dev.startInitialize(nowMs, nowMs + 1000U, token);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(token.valid());
  TEST_ASSERT_EQUAL_UINT32(writesBeforeBind, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsBeforeBind, bus.readCalls);

  PollResult poll;
  uint8_t polls = 0;
  do {
    const uint32_t writesBeforePoll = bus.writeCalls;
    const uint32_t readsBeforePoll = bus.readCalls;
    poll = dev.poll(nowMs, 1);
    TEST_ASSERT_TRUE(poll.instructionsUsed <= 1U);
    TEST_ASSERT_EQUAL_UINT32(
        poll.instructionsUsed,
        (bus.writeCalls - writesBeforePoll) + (bus.readCalls - readsBeforePoll));
    polls++;
  } while (!poll.done && polls < 8U);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(7U, polls);
  TEST_ASSERT_EQUAL_UINT32(writesBeforeBind + 3U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsBeforeBind + 4U, bus.readCalls);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::INITIALIZE),
                          static_cast<uint8_t>(result.kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_FALSE(result.sampleValid);
  return result;
}

void assertDirtyDiagnostic(const ADS1115::ADS1115& dev, Err expectedCode,
                           int32_t expectedDetail) {
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expectedCode),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
  TEST_ASSERT_EQUAL_INT32(expectedDetail, dev.hardwareConfigDirtyError().detail);

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.hardwareConfigDirty);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expectedCode),
                          static_cast<uint8_t>(snap.hardwareConfigDirtyError.code));
  TEST_ASSERT_EQUAL_INT32(expectedDetail, snap.hardwareConfigDirtyError.detail);
}

void forceOffline(ADS1115::ADS1115& dev) {
  dev._driverState = DriverState::OFFLINE;
  dev._consecutiveFailures = dev.getConfig().offlineThreshold;
}

void assertBusyStatus(const Status& st) {
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_STRING("Poll job active", st.msg);
}

void assertNoIoSince(const FakeBus& bus, uint32_t writesBefore, uint32_t readsBefore) {
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
}

void assertDeviceProfilesEqual(const DeviceProfile& expected,
                               const DeviceProfile& actual) {
  TEST_ASSERT_EQUAL_HEX8(expected.i2cAddress, actual.i2cAddress);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.defaultMux),
                          static_cast<uint8_t>(actual.defaultMux));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.defaultGain),
                          static_cast<uint8_t>(actual.defaultGain));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.dataRate),
                          static_cast<uint8_t>(actual.dataRate));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.mode),
                          static_cast<uint8_t>(actual.mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.comparator.use),
                          static_cast<uint8_t>(actual.comparator.use));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.comparator.mode),
                          static_cast<uint8_t>(actual.comparator.mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.comparator.polarity),
                          static_cast<uint8_t>(actual.comparator.polarity));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.comparator.latch),
                          static_cast<uint8_t>(actual.comparator.latch));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.comparator.queue),
                          static_cast<uint8_t>(actual.comparator.queue));
  TEST_ASSERT_EQUAL_INT16(expected.comparator.lowThreshold,
                          actual.comparator.lowThreshold);
  TEST_ASSERT_EQUAL_INT16(expected.comparator.highThreshold,
                          actual.comparator.highThreshold);
}

OperationResult finishModeledOwnerOperation(ADS1115::ADS1115& dev, FakeBus& bus,
                                            OperationToken token) {
  PollResult poll;
  for (uint16_t step = 0U; step < 1000U; ++step) {
    updateFakeConversionState(bus);
    const bool activeBefore = bus.modeledConversionActive;
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t readsBefore = bus.readCalls;
    poll = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_TRUE(poll.instructionsUsed <= 1U);
    TEST_ASSERT_EQUAL_UINT32(poll.instructionsUsed,
        bus.writeCalls - writesBefore + bus.readCalls - readsBefore);
    if (bus.writeCalls != writesBefore) {
      if (bus.lastWriteReg != cmd::REG_CONFIG ||
          (bus.lastWriteValue & cmd::MASK_MODE) == cmd::MODE_CONTINUOUS) {
        // Full profile writes must follow quiescing the previous conversion.
        TEST_ASSERT_FALSE(activeBefore);
      }
    }
    if (poll.done) {
      break;
    }
    bus.nowMs++;
  }
  TEST_ASSERT_TRUE(poll.done);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  return result;
}

}  // namespace

void test_example_bus_clear_releases_lines_and_bounds_stuck_clock() {
  const int stuckPins[] = {-1, 8, 9};
  for (int stuckPin : stuckPins) {
    Wire = TwoWire{};
    resetStubPins();
    gMicrosValue = UINT32_MAX - 1000U;
    const uint32_t startedUs = gMicrosValue;
    if (stuckPin >= 0) gStubPins[stuckPin].heldLow = true;
    TEST_ASSERT_EQUAL(stuckPin < 0, transport::initWire(8, 9, 400000, 3));
    TEST_ASSERT_EQUAL_UINT32(stuckPin < 0 ? 1U : 0U, Wire._beginCalls);
    TEST_ASSERT_EQUAL_UINT32(0, gActiveHighWrites);
    TEST_ASSERT_EQUAL_INT(OUTPUT_OPEN_DRAIN, gStubPins[8].mode);
    TEST_ASSERT_EQUAL_INT(OUTPUT_OPEN_DRAIN, gStubPins[9].mode);
    TEST_ASSERT_EQUAL_INT(HIGH, gStubPins[8].level);
    TEST_ASSERT_EQUAL_INT(HIGH, gStubPins[9].level);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(3000U, gMicrosValue - startedUs);
  }
  Wire = TwoWire{};
  resetStubPins();
  gMicrosValue = 0;
  gStubPins[9].lowReadsRemaining = 2;
  TEST_ASSERT_TRUE(transport::initWire(8, 9, 400000, 3));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2000U, gMicrosValue);
  TEST_ASSERT_EQUAL_UINT32(400000, Wire._beginFrequency);
  TEST_ASSERT_EQUAL_UINT32(3U, Wire.getTimeOut());
  TEST_ASSERT_EQUAL_UINT32(0, Wire._clockCalls);
  TEST_ASSERT_EQUAL_UINT32(0, gActiveHighWrites);
  resetStubPins();
  Wire = TwoWire{};
}

void setUp() {}
void tearDown() {}

void test_status_ok() {
  Status st = Status::Ok();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(static_cast<bool>(st));
  TEST_ASSERT_TRUE(st.is(Err::OK));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::OK), static_cast<uint8_t>(st.code));
}

void test_status_error() {
  Status st = Status::Error(Err::I2C_ERROR, "Test error", 42);
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_FALSE(static_cast<bool>(st));
  TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(42, st.detail);
}

void test_status_in_progress() {
  Status st{Err::IN_PROGRESS, 0, "In progress"};
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_FALSE(static_cast<bool>(st));
  TEST_ASSERT_TRUE(st.is(Err::IN_PROGRESS));
  TEST_ASSERT_TRUE(st.inProgress());
}

void test_status_taxonomy_additions_are_append_only() {
  TEST_ASSERT_EQUAL_UINT8(0u, static_cast<uint8_t>(Err::OK));
  TEST_ASSERT_EQUAL_UINT8(1u, static_cast<uint8_t>(Err::NOT_INITIALIZED));
  TEST_ASSERT_EQUAL_UINT8(2u, static_cast<uint8_t>(Err::INVALID_CONFIG));
  TEST_ASSERT_EQUAL_UINT8(3u, static_cast<uint8_t>(Err::I2C_ERROR));
  TEST_ASSERT_EQUAL_UINT8(4u, static_cast<uint8_t>(Err::TIMEOUT));
  TEST_ASSERT_EQUAL_UINT8(5u, static_cast<uint8_t>(Err::INVALID_PARAM));
  TEST_ASSERT_EQUAL_UINT8(6u, static_cast<uint8_t>(Err::DEVICE_NOT_FOUND));
  TEST_ASSERT_EQUAL_UINT8(7u, static_cast<uint8_t>(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_EQUAL_UINT8(7u, static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_UINT8(8u, static_cast<uint8_t>(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT8(9u, static_cast<uint8_t>(Err::IN_PROGRESS));
  TEST_ASSERT_EQUAL_UINT8(10u, static_cast<uint8_t>(Err::I2C_NACK_ADDR));
  TEST_ASSERT_EQUAL_UINT8(11u, static_cast<uint8_t>(Err::I2C_NACK_DATA));
  TEST_ASSERT_EQUAL_UINT8(12u, static_cast<uint8_t>(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_UINT8(13u, static_cast<uint8_t>(Err::I2C_BUS));
  TEST_ASSERT_EQUAL_UINT8(14u, static_cast<uint8_t>(Err::OFFLINE));
  TEST_ASSERT_EQUAL_UINT8(15u, static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION));
  TEST_ASSERT_EQUAL_UINT8(16u, static_cast<uint8_t>(Err::READBACK_MISMATCH));
  TEST_ASSERT_EQUAL_UINT8(17u, static_cast<uint8_t>(Err::HARDWARE_CONFIG_DIRTY));
  TEST_ASSERT_EQUAL_UINT8(18u, static_cast<uint8_t>(Err::CLOCK_STALLED));
  TEST_ASSERT_EQUAL_UINT8(19u, static_cast<uint8_t>(Err::CANCELLED));
  TEST_ASSERT_EQUAL_UINT8(20u, static_cast<uint8_t>(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_EQUAL_UINT8(21u, static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE));
  TEST_ASSERT_EQUAL_UINT8(22u, static_cast<uint8_t>(Err::TOKEN_MISMATCH));
  TEST_ASSERT_EQUAL_UINT8(23u, static_cast<uint8_t>(Err::INDETERMINATE));
}

void test_config_defaults() {
  Config cfg;
  TEST_ASSERT_NULL(cfg.i2cWrite);
  TEST_ASSERT_NULL(cfg.i2cWriteRead);
  TEST_ASSERT_EQUAL_HEX8(0x48, cfg.i2cAddress);
  TEST_ASSERT_EQUAL_UINT16(50, cfg.i2cTimeoutMs);
  TEST_ASSERT_TRUE(cfg.strictInitVerify);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN0_GND), static_cast<uint8_t>(cfg.mux));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_2_048V), static_cast<uint8_t>(cfg.gain));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DataRate::SPS_128), static_cast<uint8_t>(cfg.dataRate));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT), static_cast<uint8_t>(cfg.mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorQueue::DISABLE), static_cast<uint8_t>(cfg.compQueue));
  TEST_ASSERT_EQUAL_INT16(0x7FFF, cfg.compThresholdHigh);
  TEST_ASSERT_EQUAL_INT16(static_cast<int16_t>(0x8000), cfg.compThresholdLow);
  TEST_ASSERT_EQUAL_UINT8(5, cfg.offlineThreshold);
}

void test_get_settings_snapshot() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x4B;
  cfg.mux = Mux::AIN1_GND;
  cfg.gain = Gain::FSR_0_512V;
  cfg.dataRate = DataRate::SPS_475;
  cfg.mode = Mode::CONTINUOUS;
  cfg.compMode = ComparatorMode::WINDOW;
  cfg.compPolarity = ComparatorPolarity::ACTIVE_HIGH;
  cfg.compLatch = ComparatorLatch::LATCHING;
  cfg.compQueue = ComparatorQueue::ASSERT_2;
  cfg.alertRdyPin = 17;
  cfg.gpioRead = fakeGpioRead;
  cfg.cooperativeYield = fakeYield;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  const uint32_t writesBeforeSnapshot = bus.writeCalls;
  const uint32_t readsBeforeSnapshot = bus.readCalls;
  SettingsSnapshot snap;
  Status st = dev.getSettings(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(writesBeforeSnapshot, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsBeforeSnapshot, bus.readCalls);
  TEST_ASSERT_TRUE(snap.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(snap.state));
  TEST_ASSERT_EQUAL_HEX8(0x4B, snap.i2cAddress);
  TEST_ASSERT_EQUAL_UINT32(10u, snap.i2cTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(3u, snap.offlineThreshold);
  TEST_ASSERT_TRUE(snap.strictInitVerify);
  TEST_ASSERT_TRUE(snap.hasNowMsHook);
  TEST_ASSERT_TRUE(snap.timebaseAvailable);
  TEST_ASSERT_TRUE(snap.hasGpioReadHook);
  TEST_ASSERT_TRUE(snap.hasCooperativeYieldHook);
  TEST_ASSERT_FALSE(snap.hardwareConfigDirty);
  TEST_ASSERT_TRUE(snap.hardwareConfigDirtyError.ok());
  TEST_ASSERT_EQUAL_HEX8(0x00, snap.hardwareConfigDirtyAddress);
  TEST_ASSERT_FALSE(snap.hardwareConfigUncertain);
  TEST_ASSERT_TRUE(snap.lastConfigApplyError.ok());
  TEST_ASSERT_FALSE(dev.isHardwareConfigDirty());
  TEST_ASSERT_FALSE(dev.isHardwareConfigUncertain());
  TEST_ASSERT_TRUE(dev.lastConfigApplyError().ok());
  TEST_ASSERT_EQUAL(17, snap.alertRdyPin);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN1_GND),
                          static_cast<uint8_t>(snap.mux));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_0_512V),
                          static_cast<uint8_t>(snap.gain));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DataRate::SPS_475),
                          static_cast<uint8_t>(snap.dataRate));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(snap.mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorMode::WINDOW),
                          static_cast<uint8_t>(snap.compMode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorPolarity::ACTIVE_HIGH),
                          static_cast<uint8_t>(snap.compPolarity));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorLatch::LATCHING),
                          static_cast<uint8_t>(snap.compLatch));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorQueue::ASSERT_2),
                          static_cast<uint8_t>(snap.compQueue));
  TEST_ASSERT_TRUE(snap.conversionStarted);
  TEST_ASSERT_FALSE(snap.conversionReady);
  TEST_ASSERT_FALSE(dev._conversionStartMsValid);
  TEST_ASSERT_EQUAL_UINT32(0U, snap.conversionStartMs);
  TEST_ASSERT_EQUAL_INT16(0, snap.lastRawValue);
}

void test_begin_rejects_missing_callbacks() {
  ADS1115::ADS1115 dev;
  Config cfg;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_begin_rejects_i2c_address_boundaries_without_bus_access() {
  const uint8_t badAddresses[] = {0x00, 0x47, 0x4C, 0x7F};
  for (uint8_t addr : badAddresses) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.i2cAddress = addr;

    Status st = dev.begin(cfg);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
}

void test_begin_rejects_invalid_enum_values_without_bus_access() {
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.mux = static_cast<Mux>(8);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.gain = static_cast<Gain>(6);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.dataRate = static_cast<DataRate>(8);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = static_cast<Mode>(2);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.compMode = static_cast<ComparatorMode>(2);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.compPolarity = static_cast<ComparatorPolarity>(2);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.compLatch = static_cast<ComparatorLatch>(2);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.compQueue = static_cast<ComparatorQueue>(4);
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
}

void test_begin_rejects_invalid_alert_ready_gpio_config_without_bus_access() {
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.alertRdyPin = -2;
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.alertRdyPin = 17;
    cfg.gpioRead = nullptr;
    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
}

void test_invalid_begin_preserves_existing_valid_binding() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config good = makeConfig(bus);
  good.i2cAddress = 0x4B;
  TEST_ASSERT_TRUE(dev.begin(good).ok());
  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t successBefore = dev.totalSuccess();

  Config bad = makeConfig(bus);
  bad.i2cTimeoutMs = 0;
  Status st = dev.begin(bad);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_NOT_NULL(dev.getConfig().i2cWrite);
  TEST_ASSERT_NOT_NULL(dev.getConfig().i2cWriteRead);
  TEST_ASSERT_EQUAL_HEX8(0x4B, dev.getConfig().i2cAddress);
  TEST_ASSERT_EQUAL_UINT8(3u, dev.getConfig().offlineThreshold);
  TEST_ASSERT_EQUAL_UINT32(successBefore, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
  assertNoIoSince(bus, writesBefore, readsBefore);
}

void test_failed_begin_probe_keeps_valid_candidate_binding_for_retry() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x4B;
  cfg.mode = Mode::CONTINUOUS;
  cfg.offlineThreshold = 1;
  bus.readStatus = Status::Error(Err::TIMEOUT, "forced begin timeout", -10);

  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_NOT_NULL(dev.getConfig().i2cWrite);
  TEST_ASSERT_NOT_NULL(dev.getConfig().i2cWriteRead);
  TEST_ASSERT_EQUAL_HEX8(0x4B, dev.getConfig().i2cAddress);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(dev.getConfig().mode));
  TEST_ASSERT_EQUAL_UINT8(1u, dev.getConfig().offlineThreshold);
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.bound);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNCONFIGURED),
                          static_cast<uint8_t>(snap.configurationState));
}

// Group "health" id 03 (D12): limit 0 switches the label off.
void test_vectors_health_limit_zero_never_shows_offline() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 0;

  Status st = dev.begin(cfg);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, cfg.offlineThreshold);
  TEST_ASSERT_EQUAL_UINT8(0u, dev.getConfig().offlineThreshold);
  SettingsSnapshot snapshot;
  TEST_ASSERT_TRUE(dev.getSettings(snapshot).ok());
  TEST_ASSERT_EQUAL_UINT8(0u, snapshot.offlineThreshold);

  bus.readStatus = Status::Error(Err::I2C_ERROR, "transfer", -9);
  uint16_t word = 0;
  for (uint16_t failures = 1; failures <= 300U; ++failures) {
    TEST_ASSERT_TRUE(dev.readConfig(word).is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT8(failures > 255U ? 255U : failures, dev.consecutiveFailures());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                            static_cast<uint8_t>(dev.state()));
  }
  bus.readStatus = Status::Ok();
  TEST_ASSERT_TRUE(dev.readConfig(word).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_begin_success_sets_ready_and_counters() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Status st = dev.begin(makeConfig(bus));
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(dev.state()),
                          static_cast<uint8_t>(dev.driverState()));
  TEST_ASSERT_TRUE(dev.isOnline());
  TEST_ASSERT_EQUAL_UINT32(7u, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.lastOkMs());
}

void test_begin_strict_readback_success_masks_config_os_bit() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  bus.configReadOrMask = cmd::MASK_OS;

  Status st = dev.begin(cfg);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isInitialized());
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.strictInitVerify);
  TEST_ASSERT_FALSE(snap.hardwareConfigDirty);
}

void test_begin_strict_readback_mismatch_fails_without_initializing_and_preserves_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  bus.configReadXorMask = cmd::MASK_DR;

  Status st = dev.begin(cfg);

  const int32_t observed = static_cast<int32_t>(bus.reg[cmd::REG_CONFIG] ^ cmd::MASK_DR);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(observed, st.detail);
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
  TEST_ASSERT_EQUAL_INT32(observed, dev.hardwareConfigDirtyError().detail);
}

void test_begin_strict_low_threshold_readback_mismatch_reports_observed_detail() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  bus.readXorMask[cmd::REG_LO_THRESH] = 0x0001;

  Status st = dev.begin(cfg);

  const int32_t observed = static_cast<int32_t>(bus.reg[cmd::REG_LO_THRESH] ^ 0x0001);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(observed, st.detail);
  TEST_ASSERT_FALSE(dev.isInitialized());
  assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, observed);
}

void test_begin_strict_high_threshold_readback_mismatch_reports_observed_detail() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  bus.readXorMask[cmd::REG_HI_THRESH] = 0x0001;

  Status st = dev.begin(cfg);

  const int32_t observed = static_cast<int32_t>(bus.reg[cmd::REG_HI_THRESH] ^ 0x0001);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(observed, st.detail);
  TEST_ASSERT_FALSE(dev.isInitialized());
  assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, observed);
}

void test_begin_failure_after_first_apply_write_preserves_dirty_diagnostic() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.compThresholdLow = -1234;
  cfg.compThresholdHigh = 2345;
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "second begin write bus", -52);

  Status st = dev.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-52, st.detail);
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cfg.compThresholdLow),
                           bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(cmd::HI_THRESH_DEFAULT, bus.reg[cmd::REG_HI_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(cmd::CONFIG_DEFAULT, bus.reg[cmd::REG_CONFIG]);
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -52);
}

void test_begin_partial_write_failure_preserves_dirty_address() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x4A;
  cfg.compThresholdLow = -1234;
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "second begin write bus", -152);

  Status st = dev.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_HEX8(0x4A, dev.getConfig().i2cAddress);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.hardwareConfigDirty);
  TEST_ASSERT_EQUAL_HEX8(0x4A, snap.hardwareConfigDirtyAddress);
  TEST_ASSERT_EQUAL_HEX8(0x4A, dev._hardwareConfigDirtyAddress);
}

void test_begin_failure_after_second_apply_write_preserves_dirty_diagnostic() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.compThresholdLow = -2222;
  cfg.compThresholdHigh = 2222;
  cfg.dataRate = DataRate::SPS_860;
  bus.failWriteOnCall = 3;
  bus.failWriteStatus = Status::Error(Err::I2C_ERROR, "third begin write failure", -53);

  Status st = dev.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-53, st.detail);
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cfg.compThresholdLow),
                           bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cfg.compThresholdHigh),
                           bus.reg[cmd::REG_HI_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(cmd::CONFIG_DEFAULT, bus.reg[cmd::REG_CONFIG]);
  assertDirtyDiagnostic(dev, Err::I2C_ERROR, -53);
}

void test_begin_failure_on_third_apply_write_preserves_original_status_and_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.compThresholdLow = -3456;
  cfg.compThresholdHigh = 3456;
  cfg.dataRate = DataRate::SPS_860;
  bus.failWriteOnCall = 3;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_DATA, "config write nack", -58);

  Status st = dev.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-58, st.detail);
  TEST_ASSERT_EQUAL_UINT32(3u, bus.writeCalls);
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cfg.compThresholdLow),
                           bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cfg.compThresholdHigh),
                           bus.reg[cmd::REG_HI_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(cmd::CONFIG_DEFAULT, bus.reg[cmd::REG_CONFIG]);
  assertDirtyDiagnostic(dev, Err::I2C_NACK_DATA, -58);
}

void test_begin_strict_readback_transport_failure_after_writes_preserves_dirty_diagnostic() {
  const uint32_t failReadCalls[] = {2, 3, 4};
  for (uint32_t failCall : failReadCalls) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.strictInitVerify = true;
    bus.failReadOnCall = failCall;
    bus.failReadStatus = Status::Error(Err::I2C_TIMEOUT, "strict read timeout", -54);

    Status st = dev.begin(cfg);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-54, st.detail);
    // CONFIG follows only after both thresholds were read back.
    TEST_ASSERT_EQUAL_UINT32(failCall == 4U ? 3u : 2u, bus.writeCalls);
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                            static_cast<uint8_t>(dev.state()));
    assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -54);
  }
}

void test_successful_begin_clears_prior_failed_begin_dirty_diagnostic() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "second begin write bus", -55);

  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -55);

  resetIoCounters(bus);
  st = dev.begin(cfg);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());
}

void test_failed_begin_dirty_survives_later_probe_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "second begin write bus", -56);

  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -56);

  resetIoCounters(bus);
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "retry probe timeout", -57);
  st = dev.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.isInitialized());
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -56);
}

void test_recover_strict_readback_success_clears_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  TEST_ASSERT_FALSE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  bus.configReadOrMask = cmd::MASK_OS;
  Status st = dev.recover();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_recover_success_clears_dirty_address() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x4B;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "recover high timeout", -153);

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_HEX8(0x4B, snap.hardwareConfigDirtyAddress);

  resetIoCounters(bus);
  st = dev.recover();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_HEX8(0x00, snap.hardwareConfigDirtyAddress);
  TEST_ASSERT_EQUAL_HEX8(0x00, dev._hardwareConfigDirtyAddress);
}

void test_recover_strict_readback_mismatch_keeps_dirty_and_preserves_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  TEST_ASSERT_FALSE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  bus.configReadXorMask = cmd::MASK_MODE;
  Status st = dev.recover();

  const int32_t observed = static_cast<int32_t>(bus.reg[cmd::REG_CONFIG] ^ cmd::MASK_MODE);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(observed, st.detail);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
  TEST_ASSERT_EQUAL_INT32(observed, dev.hardwareConfigDirtyError().detail);
}

void test_recover_strict_low_threshold_mismatch_keeps_dirty_and_preserves_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  TEST_ASSERT_FALSE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  bus.readXorMask[cmd::REG_LO_THRESH] = 0x0002;
  Status st = dev.recover();

  const int32_t observed = static_cast<int32_t>(bus.reg[cmd::REG_LO_THRESH] ^ 0x0002);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(observed, st.detail);
  assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, observed);
}

void test_recover_strict_high_threshold_mismatch_keeps_dirty_and_preserves_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  TEST_ASSERT_FALSE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  bus.readXorMask[cmd::REG_HI_THRESH] = 0x0002;
  Status st = dev.recover();

  const int32_t observed = static_cast<int32_t>(bus.reg[cmd::REG_HI_THRESH] ^ 0x0002);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(observed, st.detail);
  assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, observed);
}

void test_recover_strict_readback_transport_failure_keeps_dirty_and_preserves_error() {
  const uint32_t failReadCalls[] = {2, 3, 4};
  for (uint32_t failCall : failReadCalls) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.strictInitVerify = true;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);
    bus.failWriteOnCall = 2;
    TEST_ASSERT_FALSE(dev.recover().ok());
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

    resetIoCounters(bus);
    bus.failReadOnCall = failCall;
    bus.failReadStatus = Status::Error(Err::I2C_TIMEOUT, "strict read timeout", -90);
    Status st = dev.recover();

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-90, st.detail);
    assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -90);
  }
}

void test_probe_failure_does_not_update_health() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t beforeSuccess = dev.totalSuccess();
  const uint32_t beforeFailures = dev.totalFailures();
  const uint8_t beforeConsecutive = dev.consecutiveFailures();
  const DriverState beforeState = dev.state();
  const Status beforeLastError = dev.lastError();

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced probe timeout", -7);
  Status st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(beforeFailures, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(beforeConsecutive, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforeState),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforeLastError.code),
                          static_cast<uint8_t>(dev.lastError().code));
  TEST_ASSERT_EQUAL_INT32(beforeLastError.detail, dev.lastError().detail);
}

void test_probe_before_begin_returns_not_initialized_without_bus_access() {
  ADS1115::ADS1115 dev;

  Status st = dev.probe();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
}

void test_probe_after_end_returns_not_initialized_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  dev.end();
  resetIoCounters(bus);

  Status st = dev.probe();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
}

void test_probe_maps_i2c_nack_addr_to_device_not_found() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.readStatus = Status::Error(Err::I2C_NACK_ADDR, "address nack", -20);
  Status st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_NOT_FOUND),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-20, st.detail);
}

void test_probe_preserves_distinct_i2c_errors() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Err errors[] = {Err::I2C_TIMEOUT, Err::TIMEOUT, Err::I2C_BUS,
                        Err::I2C_NACK_DATA, Err::I2C_ERROR};
  for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
    bus.readStatus = Status::Error(errors[i], "probe failure", static_cast<int32_t>(-30 - i));
    Status st = dev.probe();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(errors[i]), static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(static_cast<int32_t>(-30 - i), st.detail);
  }
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_recover_probe_failure_updates_passive_health_diagnostics() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced recover timeout", -9);
  Status st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(dev.lastError().code));
  TEST_ASSERT_EQUAL_INT32(-9, dev.lastError().detail);
}

void test_recover_success_after_tracked_probe_failure_returns_ready() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced recover timeout", -9);
  (void)dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));

  const uint32_t successBefore = dev.totalSuccess();
  bus.nowMs = 4321;
  bus.readStatus = Status::Ok();
  Status st = dev.recover();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
  TEST_ASSERT_GREATER_THAN_UINT32(successBefore, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(4321u, dev.lastOkMs());
}

void test_tracked_failure_reaches_passive_offline_diagnostic_threshold() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced timeout", -11);
  uint16_t value = 0;
  Status st = dev.readRegister16(cmd::REG_CONFIG, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_FALSE(dev.isOnline());
}

void test_passive_offline_diagnostic_does_not_gate_authorized_read() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced timeout", -11);
  uint16_t value = 0;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(dev.readRegister16(cmd::REG_CONFIG, value).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));

  bus.readStatus = Status::Ok();
  const uint32_t readsBefore = bus.readCalls;
  Status st = dev.readRegister16(cmd::REG_CONFIG, value);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_GREATER_THAN_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_pending_conversion_busy_precedes_passive_offline_diagnostic_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  dev._conversionStarted = true;
  forceOffline(dev);
  resetIoCounters(bus);

  Status st = dev.startConversion();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.startConversion(Mux::AIN1_GND);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
}

void test_passive_offline_diagnostic_allows_cached_readiness_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  dev._conversionReady = true;
  forceOffline(dev);
  resetIoCounters(bus);

  bool ready = true;
  Status st = dev.readConversionReady(ready);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
}

void test_passive_offline_diagnostic_allows_due_conversion_service() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  dev._conversionStarted = true;
  dev._conversionReady = false;
  dev._conversionStartMs = bus.nowMs - dev.getConversionTimeMs();
  dev._conversionStartMsValid = true;
  forceOffline(dev);
  resetIoCounters(bus);

  Status st = dev.service(bus.nowMs);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_partial_recover_success_resets_offline_then_failure_degrades() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 3;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.readStatus = Status::Error(Err::TIMEOUT, "forced timeout", -12);
  uint16_t value = 0;
  for (uint8_t i = 0; i < 3; ++i) {
    Status st = dev.readRegister16(cmd::REG_CONFIG, value);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                            static_cast<uint8_t>(st.code));
  }
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(3u, dev.consecutiveFailures());

  bus.readStatus = Status::Ok();
  bus.failWriteOnCall = bus.writeCalls + 1u;
  Status st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());

  bus.failWriteOnCall = 0;
  const uint32_t readsBefore = bus.readCalls;
  st = dev.readRegister16(cmd::REG_CONFIG, value);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_GREATER_THAN_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

void test_tracked_read_preserves_distinct_i2c_errors_and_updates_health() {
  const Err errors[] = {
    Err::I2C_NACK_ADDR,
    Err::I2C_NACK_DATA,
    Err::I2C_TIMEOUT,
    Err::I2C_BUS,
    Err::I2C_ERROR
  };

  for (Err expected : errors) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.offlineThreshold = 10;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);
    bus.readStatus = Status::Error(expected, "tracked read failure", -101);

    uint16_t value = 0;
    Status st = dev.readRegister16(cmd::REG_CONFIG, value);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-101, st.detail);
    TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(dev.lastError().code));
    TEST_ASSERT_EQUAL_INT32(-101, dev.lastError().detail);
  }
}

void test_tracked_write_preserves_distinct_i2c_errors_and_updates_health() {
  const Err errors[] = {
    Err::I2C_NACK_ADDR,
    Err::I2C_NACK_DATA,
    Err::I2C_TIMEOUT,
    Err::I2C_BUS,
    Err::I2C_ERROR
  };

  for (Err expected : errors) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.offlineThreshold = 10;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    const Gain oldGain = dev.getGain();
    resetIoCounters(bus);
    bus.writeStatus = Status::Error(expected, "tracked write failure", -102);

    Status st = dev.setGain(Gain::FSR_0_512V);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-102, st.detail);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldGain),
                            static_cast<uint8_t>(dev.getGain()));
    TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(dev.lastError().code));
    TEST_ASSERT_EQUAL_INT32(-102, dev.lastError().detail);
  }
}

void test_start_conversion_in_continuous_mode_returns_unsupported_operation() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t writesBefore = bus.writeCalls;

  Status st = dev.startConversion();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  st = dev.startConversion(Mux::AIN1_GND);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_start_conversion_while_single_shot_pending_returns_busy_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  Status st = dev.startConversion();
  TEST_ASSERT_TRUE(st.inProgress());
  const uint32_t writesAfterStart = bus.writeCalls;
  const Mux cachedMux = dev.getMux();

  st = dev.startConversion();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesAfterStart, bus.writeCalls);

  st = dev.startConversion(Mux::AIN2_GND);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesAfterStart, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cachedMux),
                          static_cast<uint8_t>(dev.getMux()));
}

void test_single_shot_timing_wraparound_reaches_ready() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.nowMs = 0xFFFFFFF8u;
  Status st = dev.startConversion();
  TEST_ASSERT_TRUE(st.inProgress());
  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);

  // 13 ms elapsed across wrap (0xFFFFFFF8 -> 0x00000005), which is enough for 128 SPS.
  bus.nowMs = 5u;
  dev.tick(bus.nowMs);
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);

  int16_t raw = 0;
  st = dev.readRaw(raw);
  TEST_ASSERT_TRUE(st.ok());
}

void test_single_shot_raw_read_consumes_ready_before_voltage_read() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x1000;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  Status st = dev.startConversion();
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.getConversionTimeMs();
  dev.tick(bus.nowMs);
  bool ready = false;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);

  int16_t raw = 0;
  st = dev.readRaw(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(0x1000, raw);

  float volts = 0.0f;
  st = dev.readVoltage(volts);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONVERSION_NOT_READY),
                          static_cast<uint8_t>(st.code));
}

void test_read_conversion_ready_propagates_i2c_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced timeout", -2);
  bool ready = true;
  Status st = dev.readConversionReady(ready);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_INT32(-2, st.detail);
}

void test_conversion_ready_convenience_returns_false_on_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced timeout", -3);

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
  TEST_ASSERT_FALSE(dev.conversionReady());
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
}

void test_conversion_ready_status_alias_preserves_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_BUS, "forced bus failure", -64);
  bool ready = true;
  Status st = dev.conversionReady(ready);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-64, st.detail);
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(dev.lastError().code));
}

void test_service_returns_ready_poll_failure_and_updates_health() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "service timeout", -65);
  Status st = dev.service(bus.nowMs);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-65, st.detail);
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(dev.lastError().code));
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.lastErrorMs());
}

void test_tick_discards_status_but_updates_health_on_ready_poll_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "tick timeout", -66);
  dev.tick(bus.nowMs);

  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_INT32(-66, dev.lastError().detail);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
}

void test_no_clock_direct_readiness_waits_for_service_timebase() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bool ready = true;
  Status st = dev.readConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.hasNowMsHook);
  TEST_ASSERT_FALSE(snap.timebaseAvailable);
  TEST_ASSERT_EQUAL_UINT32(0u, snap.conversionStartMs);

  st = dev.service(bus.nowMs);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);

  st = dev.service(bus.nowMs + dev.getConversionTimeMs());
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
}

void test_no_clock_alert_ready_pin_uses_external_service_timebase() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.alertRdyPin = 17;
  cfg.gpioRead = fakeGpioRead;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.enableConversionReadyPin().ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  resetIoCounters(bus);

  bus.gpioLevel = false;  // Default comparator polarity is active-low.
  bus.nowMs += dev.getConversionTimeMs();
  bool ready = true;
  Status st = dev.readConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);

  st = dev.service(bus.nowMs);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);

  st = dev.service(bus.nowMs + dev.getConversionTimeMs());
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_no_clock_health_timestamps_are_marked_unavailable() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "no-clock timeout", -67);
  uint16_t value = 0;
  Status st = dev.readRegister16(cmd::REG_CONFIG, value);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastErrorMs());

  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.timebaseAvailable);
  TEST_ASSERT_FALSE(snap.hasNowMsHook);
}

void test_read_raw_propagates_ready_poll_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "forced timeout", -4);
  int16_t raw = 0;
  Status st = dev.readRaw(raw);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
}

void test_read_raw_reconstructs_signed_conversion_register() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0xFFFE;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  int16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  bus.nowMs += 2U * dev.getConversionTimeMs();
  Status st = dev.readRaw(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(-2, raw);
  TEST_ASSERT_EQUAL_INT16(-2, dev._lastRawValue);
}

void test_single_shot_bypass_preserves_due_poll_for_direct_and_owner_restart() {
  for (uint8_t owner = 0; owner < 2; ++owner) {
    FakeBus bus;
    bus.modelConversionState = true;
    bus.reg[cmd::REG_CONVERSION] = 0x1234;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    resetIoCounters(bus);
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    bus.nowMs += 10U;
    uint16_t config = 0;
    TEST_ASSERT_TRUE(dev.readConfig(config).ok());
    TEST_ASSERT_EQUAL_HEX16(cmd::OS_IDLE, config & cmd::MASK_OS);

    int16_t raw = 0;
    TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
    TEST_ASSERT_EQUAL_INT16(4660, raw);
    assertNoIoSince(bus, 1U, 2U);
    bool ready = false;
    TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
    TEST_ASSERT_TRUE_MESSAGE(ready, "Bypass lost the due single-shot CONFIG poll");
    assertNoIoSince(bus, 1U, 3U);

    if (owner == 0) {
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      assertNoIoSince(bus, 2U, 3U);
    } else {
      OperationToken token;
      TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 100U,
                                     token).inProgress());
      assertNoIoSince(bus, 1U, 3U);
      bus.reg[cmd::REG_CONVERSION] = 0x2345;
      OperationResult result = finishModeledOwnerOperation(dev, bus, token);
      TEST_ASSERT_TRUE(result.status.ok());
      TEST_ASSERT_TRUE(result.sampleValid);
      TEST_ASSERT_EQUAL_INT16(0x2345, result.sample.rawCode);
      TEST_ASSERT_TRUE(dev.takeResult(token, result).is(Err::RESULT_NOT_AVAILABLE));
      assertNoIoSince(bus, 2U, 5U);
    }
  }
}

void test_single_shot_early_bypasses_preserve_busy_and_original_gate_across_wrap() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.reg[cmd::REG_CONVERSION] = 0x1234;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.nowMs = UINT32_MAX;
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.modeledConversionCompleteMs += 2U;  // Still busy at the 10 ms guard.
  int16_t raw = 0;
  bool ready = true;
  OperationToken token;
  bus.nowMs += 1U;
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
  bus.nowMs += 8U;
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 100U,
                                 token).is(Err::BUSY));
  assertNoIoSince(bus, 1U, 2U);

  bus.nowMs++;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 100U,
                                 token).is(Err::BUSY));
  assertNoIoSince(bus, 1U, 3U);
  bus.nowMs += 2U;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  assertNoIoSince(bus, 2U, 5U);
}

void test_single_shot_bypass_keeps_external_service_time_and_detects_drift() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.reg[cmd::REG_CONVERSION] = 0x1234;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
  bus.nowMs += 9U;
  int16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
  TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
  assertNoIoSince(bus, 1U, 1U);
  bus.nowMs++;
  bus.configReadXorMask = cmd::MASK_MUX;
  TEST_ASSERT_TRUE(dev.service(bus.nowMs).is(Err::READBACK_MISMATCH));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_FALSE(ready);
  assertNoIoSince(bus, 1U, 2U);
}

void test_single_shot_failed_bypass_preserves_output_and_timer() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.reg[cmd::REG_CONVERSION] = 0x1234;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 9U;
  bus.failReadOnCall = 1U;
  bus.failReadStatus = Status::Error(Err::I2C_TIMEOUT, "bypass timeout", -314);
  int16_t raw = -1;
  const Status failed = dev.readLatestRaw(raw);
  TEST_ASSERT_TRUE(failed.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_INT32(-314, failed.detail);
  TEST_ASSERT_EQUAL_INT16(-1, raw);
  TEST_ASSERT_EQUAL_UINT32(1U, dev.totalFailures());
  TEST_ASSERT_EQUAL_INT32(-314, dev.lastError().detail);
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  bus.nowMs++;
  bool ready = false;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT8(0U, dev.consecutiveFailures());
  assertNoIoSince(bus, 1U, 2U);
}

static void beginSlowContinuous(ADS1115::ADS1115& dev, FakeBus& bus,
                                NowMsFn clock = fakeNowMs) {
  bus.modelConversionState = true;
  bus.reg[cmd::REG_CONVERSION] = 0x1234;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_8;
  cfg.nowMs = clock;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_EQUAL_UINT32(140U, bus.modeledConversionCompleteMs - bus.nowMs);
  resetIoCounters(bus);
}

static void assertContinuousReadyAt(ADS1115::ADS1115& dev, FakeBus& bus,
                                    uint32_t nowMs, bool expected) {
  bus.nowMs = nowMs;
  updateFakeConversionState(bus);
  const uint32_t writes = bus.writeCalls;
  const uint32_t reads = bus.readCalls;
  bool ready = !expected;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_EQUAL(expected, ready);
  assertNoIoSince(bus, writes, reads);
}

void test_continuous_rate_increase_waits_for_old_and_new_periods() {
  for (uint8_t viaConfig = 0; viaConfig < 2; ++viaConfig) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginSlowContinuous(dev, bus);
    const uint32_t change = bus.nowMs;
    if (viaConfig) {
      const uint16_t config = (bus.reg[cmd::REG_CONFIG] & ~cmd::MASK_DR) | cmd::DR_860SPS;
      TEST_ASSERT_TRUE(dev.writeConfig(config).ok());
    } else {
      TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
    }
    assertNoIoSince(bus, 1U, 0U);
    assertContinuousReadyAt(dev, bus, change + 5U, false);
    assertContinuousReadyAt(dev, bus, change + 6U, false);
    assertContinuousReadyAt(dev, bus, change + 140U, false);
    assertContinuousReadyAt(dev, bus, change + 142U, false);
    assertContinuousReadyAt(dev, bus, change + 143U, true);
    int16_t raw = 0;
    TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
    TEST_ASSERT_EQUAL_INT16(0x1234, raw);
    assertNoIoSince(bus, 1U, 1U);
    assertContinuousReadyAt(dev, bus, change + 145U, false);
    assertContinuousReadyAt(dev, bus, change + 146U, true);
  }
}

void test_continuous_rapid_changes_carry_only_the_old_remainder() {
  for (uint8_t changeMux = 0; changeMux < 2; ++changeMux) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginSlowContinuous(dev, bus);
    const uint32_t change = bus.nowMs;
    TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_475).ok());
    bus.nowMs++;
    if (changeMux) {
      TEST_ASSERT_TRUE(dev.setMux(Mux::AIN2_GND).ok());
    }
    TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
    assertNoIoSince(bus, 2U + changeMux, 0U);
    assertContinuousReadyAt(dev, bus, change + 140U, false);
    assertContinuousReadyAt(dev, bus, change + 142U, false);
    assertContinuousReadyAt(dev, bus, change + 143U, true);
  }
}

void test_continuous_early_reads_keep_settling_and_latest_read_boundaries() {
  for (uint8_t secondReadSucceeds = 0; secondReadSucceeds < 2; ++secondReadSucceeds) {
    FakeBus bus;
    bus.nowMs = UINT32_MAX - 6U;  // First read at wrap, second on the other side.
    ADS1115::ADS1115 dev;
    beginSlowContinuous(dev, bus);
    TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
    const uint32_t change = bus.nowMs;
    bus.nowMs += 6U;
    int16_t raw = 0;
    TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
    assertNoIoSince(bus, 1U, 0U);
    TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
    TEST_ASSERT_EQUAL_INT16(0x1234, raw);
    assertNoIoSince(bus, 1U, 1U);
    assertContinuousReadyAt(dev, bus, change + 12U, false);
    assertContinuousReadyAt(dev, bus, change + 140U, false);
    bus.nowMs++;
    raw = 0;
    if (!secondReadSucceeds) {
      // A failed read at +141 must leave the original +143 deadline intact.
      bus.failReadOnCall = 2U;
      bus.failReadStatus = Status::Error(Err::I2C_TIMEOUT, "latest timeout", -318);
      TEST_ASSERT_TRUE(dev.readLatestRaw(raw).is(Err::I2C_TIMEOUT));
      TEST_ASSERT_EQUAL_INT16(0, raw);
      assertNoIoSince(bus, 1U, 2U);
      assertContinuousReadyAt(dev, bus, change + 142U, false);
      assertContinuousReadyAt(dev, bus, change + 143U, true);
      continue;
    }
    TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
    TEST_ASSERT_EQUAL_INT16(0x1234, raw);
    assertNoIoSince(bus, 1U, 2U);
    assertContinuousReadyAt(dev, bus, change + 143U, false);
    assertContinuousReadyAt(dev, bus, change + 144U, true);
  }
}

void test_continuous_rate_changes_gate_cached_ready_and_asserted_alert() {
  FakeBus bus;
  bus.modelConversionState = true;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_860;
  cfg.alertRdyPin = 17;
  cfg.gpioRead = fakeGpioRead;
  cfg.compThresholdLow = 0;
  cfg.compThresholdHigh = -32768;
  cfg.compQueue = ComparatorQueue::ASSERT_1;
  bus.gpioLevel = false;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.usesAlertRdyPinForConversionReady());
  assertContinuousReadyAt(dev, bus, bus.nowMs, false);
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, false);
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, true);
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, false);
  assertContinuousReadyAt(dev, bus, bus.nowMs + 2U, false);
  assertContinuousReadyAt(dev, bus, bus.nowMs + 1U, true);
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_8).ok());
  const uint32_t slower = bus.nowMs;
  assertContinuousReadyAt(dev, bus, slower + 3U, false);
  assertContinuousReadyAt(dev, bus, slower + 143U, false);
  assertContinuousReadyAt(dev, bus, slower + 279U, false);
  assertContinuousReadyAt(dev, bus, slower + 280U, true);
  // No old settling interval is pending. The typed CONFIG write must
  // capture the previous rate even when a ready indication was cached.
  assertContinuousReadyAt(dev, bus, slower + 283U, true);
  const uint16_t config = (bus.reg[cmd::REG_CONFIG] & ~cmd::MASK_DR) | cmd::DR_860SPS;
  TEST_ASSERT_TRUE(dev.writeConfig(config).ok());
  const uint32_t faster = bus.nowMs;
  assertContinuousReadyAt(dev, bus, faster + 140U, false);
  assertContinuousReadyAt(dev, bus, faster + 142U, false);
  assertContinuousReadyAt(dev, bus, faster + 143U, true);
}

void test_continuous_rate_change_uses_post_write_clock_across_wrap() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  bus.nowMs = UINT32_MAX - 287U;
  beginSlowContinuous(dev, bus);
  assertContinuousReadyAt(dev, bus, bus.nowMs, false);
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, false);
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, true);
  bus.writeAdvanceMs = 7U;
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, bus.nowMs);
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, false);
  assertContinuousReadyAt(dev, bus, 141U, false);
  assertContinuousReadyAt(dev, bus, 142U, true);
}

void test_continuous_clockless_rate_change_arms_on_service() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  beginSlowContinuous(dev, bus, nullptr);
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_475).ok());
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
  assertContinuousReadyAt(dev, bus, bus.modeledConversionCompleteMs, false);
  assertContinuousReadyAt(dev, bus, bus.nowMs + 60U, false);
  const uint32_t armed = bus.nowMs;
  TEST_ASSERT_TRUE(dev.service(armed).ok());
  dev.tick(armed + 142U);
  assertContinuousReadyAt(dev, bus, armed + 142U, false);
  TEST_ASSERT_TRUE(dev.service(armed + 143U).ok());
  assertContinuousReadyAt(dev, bus, armed + 143U, true);
  assertNoIoSince(bus, 2U, 0U);
}

void test_continuous_clockless_rewrite_credits_only_serviced_time() {
  FakeBus bus;
  bus.nowMs = UINT32_MAX - 50U;
  ADS1115::ADS1115 dev;
  beginSlowContinuous(dev, bus, nullptr);
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
  const uint32_t start = bus.nowMs;
  TEST_ASSERT_TRUE(dev.service(start).ok());
  bus.nowMs += 100U;
  dev.tick(bus.nowMs);
  SettingsSnapshot snapshot;
  TEST_ASSERT_TRUE(dev.getSettings(snapshot).ok());
  TEST_ASSERT_EQUAL_UINT32(start, snapshot.conversionStartMs);

  // 40 ms of the slow period remain. The next service call arms the
  // 40 + 3 ms wait. The driver cannot time the gap after the MUX write.
  TEST_ASSERT_TRUE(dev.setMux(Mux::AIN2_GND).ok());
  bus.nowMs += 30U;
  const uint32_t armed = bus.nowMs;
  TEST_ASSERT_TRUE(dev.service(armed).ok());
  assertContinuousReadyAt(dev, bus, start + 140U, false);
  TEST_ASSERT_TRUE(dev.service(armed + 42U).ok());
  assertContinuousReadyAt(dev, bus, armed + 42U, false);
  TEST_ASSERT_TRUE(dev.service(armed + 43U).ok());
  assertContinuousReadyAt(dev, bus, armed + 43U, true);
  assertNoIoSince(bus, 2U, 0U);
}

void test_continuous_config_failure_and_raw_write_keep_recovery_contract() {
  for (uint8_t raw = 0; raw < 2; ++raw) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginSlowContinuous(dev, bus);
    TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
    const uint32_t change = bus.nowMs;
    bus.nowMs += 5U;
    bus.failWriteOnCall = 2U;
    bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "absent", -315);
    TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_8).is(Err::I2C_NACK_ADDR));
    TEST_ASSERT_TRUE(dev.getDataRate() == DataRate::SPS_860);
    bus.failWriteOnCall = 3U;
    TEST_ASSERT_TRUE(dev.setMode(Mode::SINGLE_SHOT).is(Err::I2C_NACK_ADDR));
    TEST_ASSERT_TRUE(dev.getMode() == Mode::CONTINUOUS);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    assertNoIoSince(bus, 3U, 0U);
    assertContinuousReadyAt(dev, bus, change + 140U, false);
    assertContinuousReadyAt(dev, bus, change + 142U, false);
    assertContinuousReadyAt(dev, bus, change + 143U, true);

    resetIoCounters(bus);
    if (raw) {
      TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, bus.reg[cmd::REG_CONFIG]).ok());
    } else {
      bus.applyFailedWrite = true;
      bus.failWriteOnCall = 1U;
      bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "uncertain", -316);
      const Status st = dev.setDataRate(DataRate::SPS_8);
      TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
      TEST_ASSERT_EQUAL_INT32(-316, st.detail);
      assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -316);
    }
    bool ready = true;
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
    TEST_ASSERT_TRUE(dev.readConversionReady(ready).is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_FALSE(ready);
    assertNoIoSince(bus, 1U, 0U);
    resetIoCounters(bus);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    TEST_ASSERT_TRUE(finishModeledOwnerOperation(dev, bus, token).status.ok());
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    TEST_ASSERT_TRUE(dev.getDataRate() == DataRate::SPS_860);
    assertContinuousReadyAt(dev, bus, bus.nowMs, false);
    assertContinuousReadyAt(dev, bus, bus.nowMs + 5U, false);
    assertContinuousReadyAt(dev, bus, bus.nowMs + 1U, true);
  }
}

void test_continuous_stopped_before_failed_replay_or_cancel_cannot_report_fresh() {
  for (uint8_t shutdown = 0; shutdown < 2; ++shutdown) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginSlowContinuous(dev, bus);
    TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
    resetIoCounters(bus);
    OperationToken token;
    if (shutdown) {
      TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
      TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
      TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
      TEST_ASSERT_TRUE(dev.cancelActiveOperation() == CancelDisposition::RECONCILIATION_REQUIRED);
    } else {
      // The stop succeeds, then the first profile write fails.
      bus.failWriteOnCall = 2U;
      bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "replay failed", -317);
      TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    }
    const OperationResult failed = finishModeledOwnerOperation(dev, bus, token);
    TEST_ASSERT_TRUE(failed.status.is(shutdown ? Err::CANCELLED : Err::I2C_NACK_ADDR));
    TEST_ASSERT_TRUE(failed.hardwareStateUncertain);
    TEST_ASSERT_FALSE(bus.modeledConversionActive);

    resetIoCounters(bus);
    bool ready = true;
    TEST_ASSERT_TRUE(dev.readConversionReady(ready).is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_FALSE(ready);
    int16_t raw = 0;
    TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
    bus.nowMs += 300U;
    const Status st = dev.readConversionReady(ready);
    TEST_ASSERT_FALSE_MESSAGE(ready, "Stopped ADC cannot have a fresh continuous result");
    TEST_ASSERT_TRUE(st.is(Err::CONFIG_UNKNOWN));
    assertNoIoSince(bus, 0U, 1U);

    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    TEST_ASSERT_TRUE(finishModeledOwnerOperation(dev, bus, token).status.ok());
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    assertContinuousReadyAt(dev, bus, bus.nowMs, false);
    assertContinuousReadyAt(dev, bus, bus.nowMs + 6U, true);
  }
}

void test_continuous_restart_after_cancelled_stop_discards_old_settling_time() {
  for (uint8_t viaConfig = 0; viaConfig < 2; ++viaConfig) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginSlowContinuous(dev, bus);
    if (!viaConfig) {
      // Stop mid-transition with a fast cached rate and an old slow conversion.
      TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
    }

    OperationToken token;
    TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
    TEST_ASSERT_TRUE(dev.cancelActiveOperation() == CancelDisposition::RECONCILIATION_REQUIRED);
    TEST_ASSERT_TRUE(finishModeledOwnerOperation(dev, bus, token).status.is(Err::CANCELLED));
    TEST_ASSERT_FALSE(bus.modeledConversionActive);

    // Neither the old settling interval nor the cached rate describes a
    // running conversion now. A direct restart needs two new periods.
    resetIoCounters(bus);
    if (viaConfig) {
      const uint16_t config = (bus.reg[cmd::REG_CONFIG] &
          ~(cmd::MASK_DR | cmd::MASK_MODE | cmd::MASK_OS)) | cmd::DR_860SPS;
      TEST_ASSERT_TRUE(dev.writeConfig(config).ok());
    } else {
      TEST_ASSERT_TRUE(dev.setMode(Mode::CONTINUOUS).ok());
    }
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
    const uint32_t restart = bus.nowMs;
    assertContinuousReadyAt(dev, bus, restart + 3U, false);
    assertContinuousReadyAt(dev, bus, restart + 5U, false);
    assertContinuousReadyAt(dev, bus, restart + 6U, true);
    assertNoIoSince(bus, 1U, 0U);
  }
}

void test_continuous_readiness_waits_for_data_rate_interval() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_128;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_FALSE(dev._conversionStartMsValid);

  bool ready = true;
  Status st = dev.readConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev._conversionStartMsValid);
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev._conversionStartMs);

  bus.nowMs += dev.getConversionTimeMs();
  st = dev.readConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);

  bus.nowMs += dev.getConversionTimeMs();
  st = dev.readConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(ready);
}

void test_tick_marks_continuous_ready_without_config_poll_after_interval() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_128;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  dev.tick(bus.nowMs);
  bus.nowMs += 2U * dev.getConversionTimeMs();
  dev.tick(bus.nowMs);

  TEST_ASSERT_TRUE(dev._conversionReady);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_continuous_read_latest_raw_returns_without_fresh_wait() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x1234;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_8;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);

  int16_t raw = 0;
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  assertNoIoSince(bus, 0U, 0U);
  Status st = dev.readLatestRaw(raw);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(0x1234, raw);
}

void test_read_blocking_continuous_is_rejected_without_bus_access() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x4A2B;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_8;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT16(0, raw);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.yieldCalls);
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
}

void test_continuous_blocking_rejection_precedes_diagnostic_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_860;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failReadOnCall = 1;
  bus.failReadStatus = Status::Error(Err::I2C_BUS, "continuous read bus", -96);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());

  st = dev.readLatestRaw(raw);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-96, st.detail);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(dev.lastError().code));
}

void test_single_shot_elapsed_os_busy_remains_not_ready() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  bus.nowMs += dev.getConversionTimeMs();
  bus.readXorMask[cmd::REG_CONFIG] = cmd::MASK_OS;
  bool ready = true;
  Status st = dev.readConversionReady(ready);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
}

void test_alert_ready_pin_path_does_not_poll_config_register() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.alertRdyPin = 17;
  cfg.gpioRead = fakeGpioRead;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.enableConversionReadyPin().ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  const uint32_t readsBefore = bus.readCalls;
  bus.gpioLevel = false;  // Default comparator polarity is active-low.
  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "should not poll config", -5);

  bool ready = false;
  Status st = dev.readConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
}

void test_poll_single_shot_max_one_wait_gate_and_raw_result() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0xFFFE;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  Status st = dev.startSingleShot(Mux::AIN2_GND);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  PollResult poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_WAIT_CONVERSION),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN0_GND),
                          static_cast<uint8_t>(dev.getMux()));

  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  poll = dev.pollSingleShot(bus.nowMs + dev.getConversionTimeMs() - 1u, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_WAIT_CONVERSION),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  bus.nowMs += dev.getConversionTimeMs();
  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_READ_CONVERSION),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);

  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_INT16(-2, dev.lastRawValue());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN2_GND),
                          static_cast<uint8_t>(dev.getMux()));
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(2u, bus.readCalls);
}

void test_poll_single_shot_budget_two_reads_ready_and_conversion() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x1234;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  PollResult poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);

  bus.nowMs += dev.getConversionTimeMs();
  poll = dev.pollSingleShot(bus.nowMs, 2);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_INT16(0x1234, dev.lastRawValue());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(2u, bus.readCalls);
}

void test_poll_single_shot_repeated_zero_budget_does_not_advance_or_touch_bus() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot(Mux::AIN1_GND).inProgress());
  for (uint8_t i = 0; i < 20; ++i) {
    PollResult poll = dev.pollSingleShot(bus.nowMs + i, 0);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_TRUE(poll.status.inProgress());
    TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_WRITE_CONFIG),
                            static_cast<uint8_t>(poll.state));
    TEST_ASSERT_TRUE(dev.jobActive());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN0_GND),
                            static_cast<uint8_t>(dev.getMux()));
  }
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  PollResult poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_WAIT_CONVERSION),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN0_GND),
                          static_cast<uint8_t>(dev.getMux()));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_poll_single_shot_large_budget_is_bounded_and_poll_after_complete_is_stable() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x8001;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  PollResult poll = dev.pollSingleShot(bus.nowMs, 255);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_WAIT_CONVERSION),
                          static_cast<uint8_t>(poll.state));

  poll = dev.pollSingleShot(bus.nowMs, 255);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  bus.nowMs += dev.getConversionTimeMs();
  poll = dev.pollSingleShot(bus.nowMs, 255);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_INT16(static_cast<int16_t>(0x8001), dev.lastRawValue());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(2u, bus.readCalls);

  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  poll = dev.pollSingleShot(bus.nowMs, 255);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  assertNoIoSince(bus, writesBefore, readsBefore);
}

void test_poll_single_shot_ready_transport_failure_propagates() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  PollResult poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);

  bus.nowMs += dev.getConversionTimeMs();
  bus.failReadOnCall = 1;
  bus.failReadStatus = Status::Error(Err::I2C_BUS, "chunk ready bus error", -81);
  poll = dev.pollSingleShot(bus.nowMs, 1);

  // The readiness read failed while the conversion may still be running, so the
  // operation reconciles bus-silently before publishing the preserved error.
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-81, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::WAIT_IDLE_AFTER_ABANDON),
                          static_cast<uint8_t>(poll.state));

  bus.failReadOnCall = 0;
  const uint32_t readsBeforeQuietWait = bus.readCalls;
  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  bus.nowMs += ownerConversionTimeMs(DataRate::SPS_8);
  poll = dev.pollSingleShot(bus.nowMs, 1);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(readsBeforeQuietWait, bus.readCalls);
  TEST_ASSERT_FALSE(dev._conversionStarted);

  // The driver is usable again: recovery is no longer blocked by a conversion
  // the driver could never observe completing.
  OperationResult terminal;
  TEST_ASSERT_TRUE(dev.takeResult(dev.activeOperationToken(), terminal).ok());
  TEST_ASSERT_TRUE(dev.recover().ok());
}

void test_start_apply_config_job_in_continuous_mode_is_supported() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev._conversionStarted);
  resetIoCounters(bus);

  Status st = dev.startApplyConfigJob();

  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_EQUAL_STRING("Operation started", st.msg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::APPLY_PROFILE),
                          static_cast<uint8_t>(dev.operationKind()));
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::PROBE_CONFIG),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_start_apply_config_job_rejects_active_single_shot_conversion() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  resetIoCounters(bus);

  Status st = dev.startApplyConfigJob();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_STRING("Conversion may still be active", st.msg);
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_poll_apply_config_continuous_mode_finishes_with_continuous_timing_state() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_8;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.nowMs += 77u;
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 3);

  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_TRUE(poll.status.inProgress());
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_CONFIG),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);
  TEST_ASSERT_TRUE(bus.modeledConversionActive);

  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  bus.nowMs += ownerConversionTimeMs(DataRate::SPS_8);
  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(3u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_LOW_THRESHOLD),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_FALSE(bus.modeledConversionActive);

  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(3u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_CONFIG),
                          static_cast<uint8_t>(poll.state));

  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
  TEST_ASSERT_FALSE(dev._conversionStartMsValid);
  TEST_ASSERT_EQUAL_UINT32(0U, dev._conversionStartMs);
  TEST_ASSERT_EQUAL_UINT32(4u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(5u, bus.readCalls);
  TEST_ASSERT_TRUE(bus.modeledConversionActive);

  TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
  TEST_ASSERT_TRUE(dev._conversionStartMsValid);
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev._conversionStartMs);
  TEST_ASSERT_EQUAL_UINT32(5u, bus.readCalls);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(poll.token, result).ok());
  TEST_ASSERT_TRUE(result.status.ok());
}

void test_poll_apply_config_budget_and_strict_readback() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 2);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_LOW_THRESHOLD),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(2u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(3u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_CONFIG),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(3u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(2u, bus.readCalls);

  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_poll_apply_config_zero_budget_and_large_budget_clamp() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  for (uint8_t i = 0; i < 20; ++i) {
    PollResult poll = dev.pollApplyConfig(bus.nowMs + i, 0);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_TRUE(poll.status.inProgress());
    TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_WRITE_LOW_THRESHOLD),
                            static_cast<uint8_t>(poll.state));
    TEST_ASSERT_TRUE(dev.jobActive());
  }
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  PollResult poll = dev.pollApplyConfig(bus.nowMs, 255);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(3u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_HIGH_THRESHOLD),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(2u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);

  poll = dev.pollApplyConfig(bus.nowMs, 255);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(3u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(3u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(3u, bus.readCalls);

  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  poll = dev.pollApplyConfig(bus.nowMs, 255);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::COMPLETE),
                          static_cast<uint8_t>(poll.state));
  assertNoIoSince(bus, writesBefore, readsBefore);
}

void test_wrong_job_poller_returns_busy_without_advancing_or_touching_bus() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_WRITE_CONFIG),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  const OperationToken readToken = dev.activeOperationToken();
  dev.cancelJob();
  OperationResult cancelledRead;
  TEST_ASSERT_TRUE(dev.takeResult(readToken, cancelledRead).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(cancelledRead.status.code));
  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  poll = dev.pollSingleShot(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_WRITE_LOW_THRESHOLD),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_cancel_job_publishes_terminal_result_before_restart() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot(Mux::AIN3_GND).inProgress());
  const OperationToken readToken = dev.activeOperationToken();
  dev.cancelJob();
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(dev.lastJobStatus().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::CANCELLED),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN0_GND),
                          static_cast<uint8_t>(dev.getMux()));

  OperationResult cancelledRead;
  TEST_ASSERT_TRUE(dev.takeResult(readToken, cancelledRead).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::CANCELLED),
                          static_cast<uint8_t>(cancelledRead.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(cancelledRead.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::IDLE),
                          static_cast<uint8_t>(dev.jobState()));

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  const OperationToken applyToken = dev.activeOperationToken();
  dev.cancelJob();
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(dev.lastJobStatus().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::CANCELLED),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  OperationResult cancelledApply;
  TEST_ASSERT_TRUE(dev.takeResult(applyToken, cancelledApply).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::CANCELLED),
                          static_cast<uint8_t>(cancelledApply.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(cancelledApply.status.code));

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
}

void test_compatibility_staged_jobs_restart_after_terminal_result_ack() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  TEST_ASSERT_FALSE(dev.pollSingleShot(bus.nowMs, 1).done);
  TEST_ASSERT_FALSE(dev.pollSingleShot(bus.nowMs, 1).done);
  bus.nowMs += dev.getConversionTimeMs();
  PollResult poll = dev.pollSingleShot(bus.nowMs, 2);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_TRUE(poll.token.valid());

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.startApplyConfigJob().code));
  OperationResult terminal;
  TEST_ASSERT_TRUE(dev.takeResult(poll.token, terminal).ok());
  TEST_ASSERT_TRUE(terminal.status.ok());

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  poll = dev.pollApplyConfig(bus.nowMs, 3);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_TRUE(poll.token.valid());

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.startSingleShot().code));
  TEST_ASSERT_TRUE(dev.takeResult(poll.token, terminal).ok());
  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  const OperationToken cancelToken = dev.activeOperationToken();
  dev.cancelJob();
  TEST_ASSERT_TRUE(dev.takeResult(cancelToken, terminal).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(terminal.status.code));
}

void test_active_job_service_advances_one_step_and_other_public_i2c_apis_stay_blocked() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  resetIoCounters(bus);

  bool ready = true;
  int16_t raw = 0;
  float volts = 0.0f;
  uint16_t reg = 0;
  int16_t low = 0;
  int16_t high = 0;

  Status serviceStatus = dev.service(bus.nowMs);
  TEST_ASSERT_TRUE(serviceStatus.inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_WRITE_HIGH_THRESHOLD),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  const uint32_t writesAfterService = bus.writeCalls;
  const uint32_t readsAfterService = bus.readCalls;

  assertBusyStatus(dev.probe());
  Status blocked = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(blocked.code));
  TEST_ASSERT_EQUAL_STRING("Operation already active", blocked.msg);
  blocked = dev.shutdown();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(blocked.code));
  TEST_ASSERT_EQUAL_STRING("Operation already active", blocked.msg);
  assertBusyStatus(dev.startConversion());
  assertBusyStatus(dev.startConversion(Mux::AIN2_GND));
  assertBusyStatus(dev.readConversionReady(ready));
  TEST_ASSERT_FALSE(ready);
  assertBusyStatus(dev.readRaw(raw));
  Status configUnknown = dev.readVoltage(volts);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_UNKNOWN),
                          static_cast<uint8_t>(configUnknown.code));
  assertBusyStatus(dev.readLatestRaw(raw));
  assertBusyStatus(dev.readBlocking(raw, 200));
  configUnknown = dev.readBlockingVoltage(volts, 200);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_UNKNOWN),
                          static_cast<uint8_t>(configUnknown.code));
  assertBusyStatus(dev.setMux(Mux::AIN1_GND));
  assertBusyStatus(dev.setGain(Gain::FSR_0_512V));
  assertBusyStatus(dev.setDataRate(DataRate::SPS_860));
  assertBusyStatus(dev.setMode(Mode::CONTINUOUS));
  assertBusyStatus(dev.readConfig(reg));
  assertBusyStatus(dev.writeConfig(cmd::CONFIG_DEFAULT));
  assertBusyStatus(dev.setThresholds(-10, 10));
  assertBusyStatus(dev.getThresholds(low, high));
  assertBusyStatus(dev.setComparatorMode(ComparatorMode::WINDOW));
  assertBusyStatus(dev.setComparatorPolarity(ComparatorPolarity::ACTIVE_HIGH));
  assertBusyStatus(dev.setComparatorLatch(ComparatorLatch::LATCHING));
  assertBusyStatus(dev.setComparatorQueue(ComparatorQueue::ASSERT_2));
  assertBusyStatus(dev.enableConversionReadyPin());
  assertBusyStatus(dev.disableComparator());
  assertBusyStatus(dev.readRegister16(cmd::REG_CONFIG, reg));
  assertBusyStatus(dev.writeRegister16(cmd::REG_CONFIG, cmd::CONFIG_DEFAULT));

  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_WRITE_HIGH_THRESHOLD),
                          static_cast<uint8_t>(dev.jobState()));
  assertNoIoSince(bus, writesAfterService, readsAfterService);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_active_job_preserves_invalid_param_precedence_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  resetIoCounters(bus);

  int16_t raw = 0;
  uint16_t reg = 0;

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.startConversion(static_cast<Mux>(8)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.readBlocking(raw, 0).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setMux(static_cast<Mux>(8)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setGain(static_cast<Gain>(6)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setDataRate(static_cast<DataRate>(8)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setMode(static_cast<Mode>(2)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setComparatorMode(static_cast<ComparatorMode>(2)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setComparatorPolarity(static_cast<ComparatorPolarity>(2)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setComparatorLatch(static_cast<ComparatorLatch>(2)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.setComparatorQueue(static_cast<ComparatorQueue>(4)).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.readRegister16(4, reg).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(dev.writeRegister16(cmd::REG_CONVERSION, 0).code));

  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_end_while_job_active_clears_job_and_later_poll_is_not_initialized() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  resetIoCounters(bus);

  dev.end();

  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_TRUE(dev.lastJobStatus().ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::IDLE),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  PollResult poll = dev.pollSingleShot(bus.nowMs, 3);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::IDLE),
                          static_cast<uint8_t>(poll.state));
}

void test_start_single_shot_rejects_invalid_mux_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  Status st = dev.startSingleShot(static_cast<Mux>(8));

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::IDLE),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_poll_single_shot_uncertain_write_failure_reconciles_bus_silently() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "single-shot write timeout", -91);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  const OperationToken token = dev.activeOperationToken();
  PollResult poll = dev.pollSingleShot(bus.nowMs, 3);

  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-91, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::WAIT_IDLE_AFTER_ABANDON),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(poll.operationState));
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(dev.lastError().code));
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -91);

  const uint32_t waitStartMs = bus.nowMs;
  poll = dev.pollSingleShot(waitStartMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  poll = dev.pollSingleShot(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 3);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_EQUAL_INT32(-91, result.status.detail);
  TEST_ASSERT_FALSE(result.sampleValid);
}

void test_poll_single_shot_first_write_address_nack_keeps_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "address absent", -94);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  PollResult poll = dev.pollSingleShot(bus.nowMs, 3);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-94, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_FALSE(dev._conversionStartMsValid);
}

void test_poll_single_shot_first_write_timeout_requires_idle_reconciliation() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "single-shot timeout", -95);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  const OperationToken token = dev.activeOperationToken();
  PollResult poll = dev.pollSingleShot(bus.nowMs, 3);

  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-95, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::WAIT_IDLE_AFTER_ABANDON),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(poll.operationState));
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -95);

  const uint32_t waitStartMs = bus.nowMs;
  poll = dev.pollSingleShot(waitStartMs, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  poll = dev.pollSingleShot(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 3);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_EQUAL_INT32(-95, result.status.detail);
}

void test_poll_single_shot_conversion_read_failure_updates_health_without_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  PollResult poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  poll = dev.pollSingleShot(bus.nowMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);

  bus.nowMs += dev.getConversionTimeMs();
  bus.failReadOnCall = 2;
  bus.failReadStatus = Status::Error(Err::I2C_BUS, "conversion read bus", -92);
  poll = dev.pollSingleShot(bus.nowMs, 2);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-92, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(dev.lastError().code));
}

void test_poll_apply_config_first_write_address_nack_keeps_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "address absent", -93);

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 3);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-93, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
}

void test_poll_apply_config_readback_mismatch_keeps_dirty_and_preserves_status() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.strictInitVerify = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.readXorMask[cmd::REG_LO_THRESH] = 0x0001;

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 2);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::APPLY_VERIFY_LOW_THRESHOLD),
                          static_cast<uint8_t>(poll.state));

  poll = dev.pollApplyConfig(bus.nowMs, 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
}

void test_poll_apply_config_partial_failure_marks_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "chunk high write timeout", -82);

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 3);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-82, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(2u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -82);
}

void test_poll_apply_config_first_write_failure_marks_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "chunk low write bus", -83);

  TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
  PollResult poll = dev.pollApplyConfig(bus.nowMs, 1);

  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-83, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(1u, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(poll.state));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -83);
}

void test_config_setters_write_expected_config_bits() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  TEST_ASSERT_TRUE(dev.setMux(Mux::AIN2_AIN3).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Mux::AIN2_AIN3),
                           (bus.reg[cmd::REG_CONFIG] & cmd::MASK_MUX) >> cmd::BIT_MUX);

  TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_0_512V).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Gain::FSR_0_512V),
                           (bus.reg[cmd::REG_CONFIG] & cmd::MASK_PGA) >> cmd::BIT_PGA);

  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(DataRate::SPS_860),
                           (bus.reg[cmd::REG_CONFIG] & cmd::MASK_DR) >> cmd::BIT_DR);

  TEST_ASSERT_TRUE(dev.setMode(Mode::CONTINUOUS).ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Mode::CONTINUOUS),
                           (bus.reg[cmd::REG_CONFIG] & cmd::MASK_MODE) >> cmd::BIT_MODE);
  TEST_ASSERT_TRUE(dev._conversionStarted);
}

void test_public_setters_reject_invalid_enum_values_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  const Config before = dev.getConfig();

  Status st = dev.setMux(static_cast<Mux>(8));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setGain(static_cast<Gain>(6));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setDataRate(static_cast<DataRate>(8));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setMode(static_cast<Mode>(2));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setComparatorMode(static_cast<ComparatorMode>(2));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setComparatorPolarity(static_cast<ComparatorPolarity>(2));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setComparatorLatch(static_cast<ComparatorLatch>(2));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setComparatorQueue(static_cast<ComparatorQueue>(4));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.startConversion(static_cast<Mux>(8));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.mux),
                          static_cast<uint8_t>(dev.getConfig().mux));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.gain),
                          static_cast<uint8_t>(dev.getConfig().gain));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.dataRate),
                          static_cast<uint8_t>(dev.getConfig().dataRate));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.mode),
                          static_cast<uint8_t>(dev.getConfig().mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.compMode),
                          static_cast<uint8_t>(dev.getConfig().compMode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.compPolarity),
                          static_cast<uint8_t>(dev.getConfig().compPolarity));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.compLatch),
                          static_cast<uint8_t>(dev.getConfig().compLatch));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.compQueue),
                          static_cast<uint8_t>(dev.getConfig().compQueue));
}

void test_write_config_normalizes_datasheet_pga_aliases_for_0_256v() {
  const uint16_t aliases[] = {cmd::PGA_0_256V_ALT1, cmd::PGA_0_256V_ALT2};
  // Both aliases are written as the canonical 101b encoding so the typed cache
  // matches hardware bit for bit and masked readbacks cannot report a mismatch
  // the driver produced itself.
  const uint16_t encodedValues[] = {5u, 5u};
  for (size_t i = 0; i < 2; ++i) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

    const uint16_t config = static_cast<uint16_t>(
        (cmd::CONFIG_DEFAULT & ~cmd::MASK_PGA) | aliases[i]);
    Status st = dev.writeConfig(config);

    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_EQUAL_UINT16(
        encodedValues[i], (bus.reg[cmd::REG_CONFIG] & cmd::MASK_PGA) >> cmd::BIT_PGA);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_0_256V),
                            static_cast<uint8_t>(dev.getGain()));
    TEST_ASSERT_TRUE(dev._conversionStarted);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                            static_cast<uint8_t>(dev.configurationState()));
  }
}

void test_threshold_writes_commit_cache_after_both_registers_succeed() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.setThresholds(-100, 250);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(-100), bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(250), bus.reg[cmd::REG_HI_THRESH]);
  TEST_ASSERT_EQUAL_INT16(-100, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(250, dev.getConfig().compThresholdHigh);
}

void test_thresholds_accept_and_reconstruct_int16_boundaries() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.setThresholds(INT16_MIN, INT16_MAX);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(INT16_MIN), bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(INT16_MAX), bus.reg[cmd::REG_HI_THRESH]);

  int16_t low = 0;
  int16_t high = 0;
  st = dev.getThresholds(low, high);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(INT16_MIN, low);
  TEST_ASSERT_EQUAL_INT16(INT16_MAX, high);

  bus.reg[cmd::REG_LO_THRESH] = static_cast<uint16_t>(-1);
  bus.reg[cmd::REG_HI_THRESH] = static_cast<uint16_t>(1);
  st = dev.getThresholds(low, high);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(-1, low);
  TEST_ASSERT_EQUAL_INT16(1, high);
  TEST_ASSERT_EQUAL_INT16(INT16_MIN, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(INT16_MAX, dev.getConfig().compThresholdHigh);
}

void test_lsb_voltage_for_all_gain_ranges() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Gain gains[] = {
    Gain::FSR_6_144V,
    Gain::FSR_4_096V,
    Gain::FSR_2_048V,
    Gain::FSR_1_024V,
    Gain::FSR_0_512V,
    Gain::FSR_0_256V
  };
  const float expected[] = {
    187.5e-6f,
    125.0e-6f,
    62.5e-6f,
    31.25e-6f,
    15.625e-6f,
    7.8125e-6f
  };

  for (size_t i = 0; i < sizeof(gains) / sizeof(gains[0]); ++i) {
    TEST_ASSERT_TRUE(dev.setGain(gains[i]).ok());
    TEST_ASSERT_FLOAT_WITHIN(0.0000001f, expected[i], dev.getLsbVoltage());
  }
}

void test_raw_to_voltage_for_all_gain_ranges_and_representative_codes() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const Gain gains[] = {
    Gain::FSR_6_144V,
    Gain::FSR_4_096V,
    Gain::FSR_2_048V,
    Gain::FSR_1_024V,
    Gain::FSR_0_512V,
    Gain::FSR_0_256V
  };
  const float lsb[] = {
    187.5e-6f,
    125.0e-6f,
    62.5e-6f,
    31.25e-6f,
    15.625e-6f,
    7.8125e-6f
  };
  const int16_t rawValues[] = {0, 1, -1, INT16_MAX, INT16_MIN};

  for (size_t gainIndex = 0; gainIndex < sizeof(gains) / sizeof(gains[0]); ++gainIndex) {
    TEST_ASSERT_TRUE(dev.setGain(gains[gainIndex]).ok());
    for (int16_t raw : rawValues) {
      const float expected = static_cast<float>(raw) * lsb[gainIndex];
      TEST_ASSERT_FLOAT_WITHIN(0.0002f, expected, dev.rawToVoltage(raw));
    }
  }
}

void test_set_gain_does_not_commit_cache_on_write_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Gain oldGain = dev.getGain();

  bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -6);
  Status st = dev.setGain(Gain::FSR_0_256V);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldGain),
                          static_cast<uint8_t>(dev.getGain()));
}

void test_config_only_setters_roll_back_each_cached_field_on_write_failure() {
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const Mux oldValue = dev.getMux();
    bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -60);
    Status st = dev.setMux(Mux::AIN2_GND);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldValue),
                            static_cast<uint8_t>(dev.getMux()));
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const DataRate oldValue = dev.getDataRate();
    bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -61);
    Status st = dev.setDataRate(DataRate::SPS_860);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldValue),
                            static_cast<uint8_t>(dev.getDataRate()));
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const Mode oldMode = dev.getMode();
    bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -62);
    Status st = dev.setMode(Mode::CONTINUOUS);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldMode),
                            static_cast<uint8_t>(dev.getMode()));
    TEST_ASSERT_TRUE(dev._conversionStarted);
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
    const uint32_t writesAfterFailure = bus.writeCalls;
    const uint32_t readsAfterFailure = bus.readCalls;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                            static_cast<uint8_t>(dev.startConversion().code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                            static_cast<uint8_t>(dev.startConversion(Mux::AIN1_GND).code));
    assertNoIoSince(bus, writesAfterFailure, readsAfterFailure);
  }
}

void test_start_conversion_with_mux_rolls_back_cache_but_remains_active_when_ambiguous() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Mux oldMux = dev.getMux();
  resetIoCounters(bus);
  bus.writeStatus = Status::Error(Err::I2C_BUS, "start write failure", -63);

  Status st = dev.startConversion(Mux::AIN2_GND);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldMux),
                          static_cast<uint8_t>(dev.getMux()));
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -63);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);

  bus.writeStatus = Status::Ok();
  st = dev.startConversion(Mux::AIN1_GND);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
}

void test_threshold_diagnostic_read_invalidates_full_profile_trust() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  AppliedProfileSnapshot before;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(before.state));

  int16_t low = 0;
  int16_t high = 0;
  TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
  AppliedProfileSnapshot matching;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(matching).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(matching.state));
  TEST_ASSERT_EQUAL_UINT32(before.generation, matching.generation);

  bus.reg[cmd::REG_LO_THRESH] = static_cast<uint16_t>(-123);
  bus.reg[cmd::REG_HI_THRESH] = static_cast<uint16_t>(456);
  TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
  TEST_ASSERT_EQUAL_INT16(-123, low);
  TEST_ASSERT_EQUAL_INT16(456, high);
  TEST_ASSERT_EQUAL_INT16(before.profile.comparator.lowThreshold,
                          dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(before.profile.comparator.highThreshold,
                          dev.getConfig().compThresholdHigh);

  AppliedProfileSnapshot after;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(after.state));
  TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
  TEST_ASSERT_EQUAL_INT16(before.profile.comparator.lowThreshold,
                          after.profile.comparator.lowThreshold);
  TEST_ASSERT_EQUAL_INT16(before.profile.comparator.highThreshold,
                          after.profile.comparator.highThreshold);
}

void test_set_thresholds_does_not_commit_cache_on_write_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const int16_t oldLow = dev.getConfig().compThresholdLow;
  const int16_t oldHigh = dev.getConfig().compThresholdHigh;

  bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -7);
  Status st = dev.setThresholds(-100, 250);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT16(oldLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(oldHigh, dev.getConfig().compThresholdHigh);
}

void test_set_thresholds_second_write_failure_preserves_cache_and_dirty_reason() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const int16_t oldLow = dev.getConfig().compThresholdLow;
  const int16_t oldHigh = dev.getConfig().compThresholdHigh;
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "high threshold timeout", -64);

  Status st = dev.setThresholds(-321, 654);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-64, st.detail);
  TEST_ASSERT_EQUAL_INT16(oldLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(oldHigh, dev.getConfig().compThresholdHigh);
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -64);
}

void test_comparator_setter_does_not_commit_cache_on_write_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const ComparatorQueue oldQueue = dev.getComparatorQueue();

  bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -8);
  Status st = dev.setComparatorQueue(ComparatorQueue::ASSERT_1);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldQueue),
                          static_cast<uint8_t>(dev.getComparatorQueue()));
}

void test_comparator_setters_roll_back_each_cached_field_on_write_failure() {
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const ComparatorMode oldValue = dev.getComparatorMode();
    bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -65);
    Status st = dev.setComparatorMode(ComparatorMode::WINDOW);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldValue),
                            static_cast<uint8_t>(dev.getComparatorMode()));
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const ComparatorPolarity oldValue = dev.getComparatorPolarity();
    bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -66);
    Status st = dev.setComparatorPolarity(ComparatorPolarity::ACTIVE_HIGH);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldValue),
                            static_cast<uint8_t>(dev.getComparatorPolarity()));
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const ComparatorLatch oldValue = dev.getComparatorLatch();
    bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -67);
    Status st = dev.setComparatorLatch(ComparatorLatch::LATCHING);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldValue),
                            static_cast<uint8_t>(dev.getComparatorLatch()));
  }
}

void test_disable_comparator_rolls_back_queue_on_write_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_4).ok());
  const ComparatorQueue oldValue = dev.getComparatorQueue();
  resetIoCounters(bus);
  bus.writeStatus = Status::Error(Err::I2C_ERROR, "disable comparator write failure", -70);

  Status st = dev.disableComparator();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldValue),
                          static_cast<uint8_t>(dev.getComparatorQueue()));
}

void test_enable_conversion_ready_pin_rolls_back_cache_on_write_failure() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Config oldConfig = dev.getConfig();

  bus.writeStatus = Status::Error(Err::I2C_ERROR, "forced write failure", -9);
  Status st = dev.enableConversionReadyPin();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT16(oldConfig.compThresholdLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(oldConfig.compThresholdHigh, dev.getConfig().compThresholdHigh);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldConfig.compQueue),
                          static_cast<uint8_t>(dev.getConfig().compQueue));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldConfig.compMode),
                          static_cast<uint8_t>(dev.getConfig().compMode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldConfig.compLatch),
                          static_cast<uint8_t>(dev.getConfig().compLatch));
}

void test_enable_conversion_ready_pin_partial_failure_rolls_back_cache_and_dirty_reason() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Config oldConfig = dev.getConfig();
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_DATA, "ready pin partial nack", -68);

  Status st = dev.enableConversionReadyPin();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT16(oldConfig.compThresholdLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(oldConfig.compThresholdHigh, dev.getConfig().compThresholdHigh);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldConfig.compQueue),
                          static_cast<uint8_t>(dev.getConfig().compQueue));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldConfig.compMode),
                          static_cast<uint8_t>(dev.getConfig().compMode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldConfig.compLatch),
                          static_cast<uint8_t>(dev.getConfig().compLatch));
  assertDirtyDiagnostic(dev, Err::I2C_NACK_DATA, -68);
}

void test_apply_config_failure_on_first_write_marks_hardware_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "first write timeout", -41);

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-41, st.detail);
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -41);
}

void test_apply_config_failure_on_second_write_marks_hardware_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "second write bus", -42);

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
  TEST_ASSERT_EQUAL_INT32(-42, dev.hardwareConfigDirtyError().detail);
}

void test_apply_config_failure_on_third_write_marks_hardware_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 3;
  bus.failWriteStatus = Status::Error(Err::I2C_ERROR, "third write failure", -43);

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.hardwareConfigDirty);
  TEST_ASSERT_EQUAL_INT32(-43, snap.hardwareConfigDirtyError.detail);
}

void test_set_thresholds_second_write_failure_marks_hardware_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "high threshold timeout", -44);

  Status st = dev.setThresholds(-123, 456);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(-123), bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_FALSE(bus.reg[cmd::REG_HI_THRESH] == static_cast<uint16_t>(456));
}

void test_set_thresholds_first_write_failure_marks_hardware_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "low threshold bus", -46);

  Status st = dev.setThresholds(-123, 456);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -46);
}

void test_enable_conversion_ready_pin_partial_failure_marks_hardware_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_ERROR, "partial ready pin failure", -45);

  Status st = dev.enableConversionReadyPin();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_INT32(-45, dev.hardwareConfigDirtyError().detail);
}

void test_recover_success_clears_hardware_dirty_after_full_resync() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  TEST_ASSERT_FALSE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  Status st = dev.recover();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());
}

void test_successful_config_only_setter_does_not_clear_prior_dirty() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  TEST_ASSERT_FALSE(dev.setThresholds(-11, 22).ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  Status st = dev.setGain(Gain::FSR_0_512V);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
}

void test_failed_config_only_setter_preserves_prior_dirty_reason() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234).ok());
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);

  resetIoCounters(bus);
  bus.writeStatus = Status::Error(Err::I2C_BUS, "config write bus", -69);
  Status st = dev.setDataRate(DataRate::SPS_860);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
}

void test_failed_config_only_setter_marks_dirty_when_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Mux oldMux = dev.getMux();
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "config write timeout", -76);

  Status st = dev.setMux(Mux::AIN2_GND);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldMux),
                          static_cast<uint8_t>(dev.getMux()));
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -76);
}

void test_failed_config_only_setter_address_nack_keeps_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Mux oldMux = dev.getMux();
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "address nack", -80);

  Status st = dev.setMux(Mux::AIN2_GND);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldMux),
                          static_cast<uint8_t>(dev.getMux()));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_failed_write_config_marks_dirty_when_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Config cached = dev.getConfig();
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_BUS, "writeConfig bus", -77);
  const uint16_t config = static_cast<uint16_t>(cmd::CONFIG_DEFAULT ^ cmd::MASK_DR);

  Status st = dev.writeConfig(config);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cached.dataRate),
                          static_cast<uint8_t>(dev.getDataRate()));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -77);
}

void test_failed_shutdown_marks_dirty_when_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_ERROR, "shutdown write failed", -78);

  Status st = dev.shutdown();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(dev.getMode()));
  assertDirtyDiagnostic(dev, Err::I2C_ERROR, -78);
}

void test_failed_start_conversion_mux_override_marks_dirty_when_clean() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Mux oldMux = dev.getMux();
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_DATA, "start mux write nack", -79);

  Status st = dev.startConversion(Mux::AIN1_GND);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldMux),
                          static_cast<uint8_t>(dev.getMux()));
  assertDirtyDiagnostic(dev, Err::I2C_NACK_DATA, -79);
}

void test_failed_config_and_comparator_setters_preserve_prior_dirty_reason() {
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234).ok());
    resetIoCounters(bus);
    bus.writeStatus = Status::Error(Err::I2C_BUS, "mux write bus", -71);

    Status st = dev.setMux(Mux::AIN2_GND);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                            static_cast<uint8_t>(st.code));
    assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234).ok());
    resetIoCounters(bus);
    bus.writeStatus = Status::Error(Err::I2C_BUS, "gain write bus", -72);

    Status st = dev.setGain(Gain::FSR_0_512V);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                            static_cast<uint8_t>(st.code));
    assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234).ok());
    resetIoCounters(bus);
    bus.writeStatus = Status::Error(Err::I2C_BUS, "mode write bus", -73);

    Status st = dev.setMode(Mode::CONTINUOUS);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                            static_cast<uint8_t>(st.code));
    assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234).ok());
    resetIoCounters(bus);
    bus.writeStatus = Status::Error(Err::I2C_BUS, "comparator write bus", -74);

    Status st = dev.setComparatorMode(ComparatorMode::WINDOW);

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                            static_cast<uint8_t>(st.code));
    assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
  }
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_2).ok());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234).ok());
    resetIoCounters(bus);
    bus.writeStatus = Status::Error(Err::I2C_BUS, "disable comparator bus", -75);

    Status st = dev.disableComparator();

    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                            static_cast<uint8_t>(st.code));
    assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
  }
}

void test_invalid_raw_register_is_rejected_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;

  uint16_t value = 0;
  Status st = dev.readRegister16(4, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.writeRegister16(4, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_write_conversion_register_is_rejected_as_read_only() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint32_t writesBefore = bus.writeCalls;
  const uint16_t conversionBefore = bus.reg[cmd::REG_CONVERSION];

  Status st = dev.writeRegister16(cmd::REG_CONVERSION, 0x1234);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_STRING("Register is read-only", st.msg);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT16(conversionBefore, bus.reg[cmd::REG_CONVERSION]);
}

// Option A contract: raw register writes are diagnostic access. They update
// hardware but leave typed cache unchanged and mark cache/hardware state dirty.
void test_raw_config_write_marks_hardware_config_dirty_without_cache_commit() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const Config cached = dev.getConfig();
  uint16_t rawConfig = cmd::CONFIG_DEFAULT;
  rawConfig &= static_cast<uint16_t>(~cmd::MASK_MUX);
  rawConfig |= (static_cast<uint16_t>(Mux::AIN2_GND) << cmd::BIT_MUX) & cmd::MASK_MUX;
  rawConfig &= static_cast<uint16_t>(~cmd::MASK_DR);
  rawConfig |= (static_cast<uint16_t>(DataRate::SPS_860) << cmd::BIT_DR) & cmd::MASK_DR;

  Status st = dev.writeRegister16(cmd::REG_CONFIG, rawConfig);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(rawConfig, bus.reg[cmd::REG_CONFIG]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cached.mux),
                          static_cast<uint8_t>(dev.getConfig().mux));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cached.dataRate),
                          static_cast<uint8_t>(dev.getConfig().dataRate));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cached.mode),
                          static_cast<uint8_t>(dev.getConfig().mode));
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_CONFIG);
}

void test_raw_low_threshold_write_marks_hardware_config_dirty_without_cache_commit() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const int16_t cachedLow = dev.getConfig().compThresholdLow;
  const int16_t cachedHigh = dev.getConfig().compThresholdHigh;
  const uint16_t rawLow = static_cast<uint16_t>(-321);

  Status st = dev.writeRegister16(cmd::REG_LO_THRESH, rawLow);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(rawLow, bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_INT16(cachedLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(cachedHigh, dev.getConfig().compThresholdHigh);
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_LO_THRESH);
}

void test_raw_high_threshold_write_marks_hardware_config_dirty_without_cache_commit() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const int16_t cachedLow = dev.getConfig().compThresholdLow;
  const int16_t cachedHigh = dev.getConfig().compThresholdHigh;
  const uint16_t rawHigh = static_cast<uint16_t>(1234);

  Status st = dev.writeRegister16(cmd::REG_HI_THRESH, rawHigh);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(rawHigh, bus.reg[cmd::REG_HI_THRESH]);
  TEST_ASSERT_EQUAL_INT16(cachedLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(cachedHigh, dev.getConfig().compThresholdHigh);
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
}

void test_write_register_alias_marks_hardware_config_dirty_without_cache_commit() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const int16_t cachedLow = dev.getConfig().compThresholdLow;
  const uint16_t rawLow = static_cast<uint16_t>(-99);

  Status st = dev.writeRegister(cmd::REG_LO_THRESH, rawLow);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(rawLow, bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_INT16(cachedLow, dev.getConfig().compThresholdLow);
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_LO_THRESH);
}

void test_failed_raw_write_marks_hardware_config_dirty_with_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t configBefore = bus.reg[cmd::REG_CONFIG];
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "raw write timeout", -60);

  Status st = dev.writeRegister16(cmd::REG_CONFIG,
                                  static_cast<uint16_t>(configBefore ^ cmd::MASK_DR));

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-60, st.detail);
  TEST_ASSERT_EQUAL_UINT16(configBefore, bus.reg[cmd::REG_CONFIG]);
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -60);
}

void test_passive_offline_diagnostic_allows_authorized_raw_write() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  forceOffline(dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));

  resetIoCounters(bus);
  const uint32_t writesBefore = bus.writeCalls;
  const uint16_t rawConfig = static_cast<uint16_t>(cmd::CONFIG_DEFAULT ^ cmd::MASK_DR);
  Status st = dev.writeRegister16(cmd::REG_CONFIG, rawConfig);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT16(rawConfig, bus.reg[cmd::REG_CONFIG]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_CONFIG);
}

void test_recover_success_clears_raw_register_dirty_after_full_resync() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint16_t cachedConfig = bus.reg[cmd::REG_CONFIG];
  const uint16_t rawConfig = static_cast<uint16_t>(cachedConfig ^ cmd::MASK_DR);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, rawConfig).ok());
  TEST_ASSERT_EQUAL_UINT16(rawConfig, bus.reg[cmd::REG_CONFIG]);
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_CONFIG);

  resetIoCounters(bus);
  Status st = dev.recover();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT16(cachedConfig, bus.reg[cmd::REG_CONFIG]);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirtyError().ok());
}

void test_recover_raw_dirty_requires_verified_readback_before_clear() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint16_t rawConfig = static_cast<uint16_t>(cmd::CONFIG_DEFAULT ^ cmd::MASK_DR);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, rawConfig).ok());
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_CONFIG);
  resetIoCounters(bus);
  bus.readXorMask[cmd::REG_CONFIG] = cmd::MASK_DR;

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(dev.hardwareConfigDirtyError().code));
}

void test_failed_recover_probe_preserves_raw_register_dirty_reason() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t rawConfig = static_cast<uint16_t>(cmd::CONFIG_DEFAULT ^ cmd::MASK_DR);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, rawConfig).ok());
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_CONFIG);
  resetIoCounters(bus);
  bus.failReadOnCall = 1;
  bus.failReadStatus = Status::Error(Err::I2C_BUS, "recover probe failed", -61);

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-61, st.detail);
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_CONFIG);
}

void test_failed_recover_partial_apply_keeps_raw_register_dirty_visible() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t rawHigh = static_cast<uint16_t>(777);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, rawHigh).ok());
  assertDirtyDiagnostic(dev, Err::HARDWARE_CONFIG_DIRTY, cmd::REG_HI_THRESH);
  resetIoCounters(bus);
  bus.failWriteOnCall = 2;
  bus.failWriteStatus = Status::Error(Err::I2C_ERROR, "recover high threshold failed", -62);

  Status st = dev.recover();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-62, st.detail);
  assertDirtyDiagnostic(dev, Err::I2C_ERROR, -62);
}

void test_read_blocking_stalled_clock_enters_bus_silent_reconciliation() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CLOCK_STALLED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(ADS1115::ADS1115::kMaxSameTickPolls, st.detail);
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev.operationState()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::WAIT_IDLE_AFTER_ABANDON),
                          static_cast<uint8_t>(dev.jobState()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));

  const OperationToken token = dev.activeOperationToken();
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  const uint32_t waitStartMs = bus.nowMs;
  PollResult poll = dev.poll(waitStartMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  assertNoIoSince(bus, writesBefore, readsBefore);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CLOCK_STALLED),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_FALSE(result.sampleValid);
}

void test_read_blocking_rejects_invalid_timeout_without_starting_conversion() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);

  st = dev.readBlocking(raw, UINT32_MAX);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
}

void test_read_blocking_success_uses_cooperative_yield_cadence() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x2222;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(0x2222, raw);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(2u, bus.readCalls);
  TEST_ASSERT_TRUE(bus.yieldCalls >= dev.getConversionTimeMs());
}

void test_read_blocking_tolerates_repeated_same_tick_before_clock_advances() {
  FakeBus bus;
  bus.reg[cmd::REG_CONVERSION] = 0x3333;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.cooperativeYield = fakeYieldAdvanceEveryOtherCall;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT16(0x3333, raw);
  TEST_ASSERT_TRUE(bus.yieldCalls > dev.getConversionTimeMs());
}

void test_read_blocking_rejects_joining_existing_direct_conversion_without_bus_access() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.cooperativeYield = fakeYield;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getConversionTimeMs();
  resetIoCounters(bus);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_TRUE(dev._conversionStarted);
}

void test_read_blocking_times_out_with_advancing_clock_while_os_busy() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.readXorMask[cmd::REG_CONFIG] = cmd::MASK_OS;

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 12);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev.operationState()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_TRUE(bus.readCalls <= 2u);

  const OperationToken token = dev.activeOperationToken();
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  const uint32_t waitStartMs = bus.nowMs;
  PollResult poll = dev.poll(waitStartMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0u, poll.instructionsUsed);
  assertNoIoSince(bus, writesBefore, readsBefore);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(result.status.code));
}

void test_read_blocking_propagates_ready_poll_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SINGLE_SHOT;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.failReadOnCall = 1;
  bus.failReadStatus = Status::Error(Err::I2C_BUS, "blocking poll failed", -68);

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-68, st.detail);
}

void test_read_blocking_requires_now_ms_without_starting_conversion() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t writesBefore = bus.writeCalls;

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
}

void test_read_blocking_voltage_requires_now_ms_without_starting_conversion() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::SINGLE_SHOT;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t writesBefore = bus.writeCalls;

  float volts = 0.0f;
  Status st = dev.readBlockingVoltage(volts, 200);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);
}

void test_raw_transport_rejects_invalid_buffers() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  uint8_t byte = 0;
  uint8_t rx = 0;

  Status st = dev._i2cWriteRaw(nullptr, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteRaw(&byte, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(nullptr, 1, &rx, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(&byte, 0, &rx, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(&byte, 1, nullptr, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));

  st = dev._i2cWriteReadRaw(&byte, 1, &rx, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM), static_cast<uint8_t>(st.code));
}

void test_bus_silent_end_then_register_access_does_not_touch_bus() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t writesAfterBegin = bus.writeCalls;
  const uint32_t readsAfterBegin = bus.readCalls;

  dev.end();
  TEST_ASSERT_EQUAL_UINT32(writesAfterBegin, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  uint16_t value = 0;
  Status st = dev.readRegister16(cmd::REG_CONFIG, value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  st = dev.writeRegister16(cmd::REG_CONFIG, cmd::CONFIG_DEFAULT);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesAfterBegin, bus.writeCalls);
}

void test_shutdown_success_writes_single_shot_mode_and_keeps_initialized() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  Status st = dev.shutdown();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(dev.getMode()));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Mode::SINGLE_SHOT),
                           (bus.reg[cmd::REG_CONFIG] & cmd::MASK_MODE) >> cmd::BIT_MODE);
  TEST_ASSERT_FALSE(dev._conversionStarted);
}

void test_shutdown_returns_original_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "shutdown timeout", -61);

  Status st = dev.shutdown();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-61, st.detail);
  TEST_ASSERT_TRUE(dev.isInitialized());
}

void test_shutdown_proceeds_when_passive_health_is_offline() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  forceOffline(dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  resetIoCounters(bus);

  Status st = dev.shutdown();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls);
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(dev.getMode()));
}

void test_end_ignores_shutdown_write_failure_and_uninitializes() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "end timeout", -63);

  dev.end();

  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_end_while_offline_does_not_touch_bus() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  forceOffline(dev);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));

  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  dev.end();
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_scaled_reads_report_lifecycle_and_continuous_mode_preconditions() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  float volts = 0.0f;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(dev.readVoltage(volts).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::NOT_INITIALIZED),
      static_cast<uint8_t>(dev.readBlockingVoltage(volts, 200).code));

  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
      static_cast<uint8_t>(dev.readVoltage(volts).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
      static_cast<uint8_t>(dev.readBlockingVoltage(volts, 200).code));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
}

void test_owner_safe_pure_helpers_cover_boundaries_and_exact_units() {
  const DataRate rates[] = {
      DataRate::SPS_8, DataRate::SPS_16, DataRate::SPS_32, DataRate::SPS_64,
      DataRate::SPS_128, DataRate::SPS_250, DataRate::SPS_475, DataRate::SPS_860};
  const uint16_t expectedSps[] = {8, 16, 32, 64, 128, 250, 475, 860};
  const uint32_t expectedWorstCaseUs[] = {
      139889, 70445, 35723, 18362, 9681, 5445, 3340, 2292};
  for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
    TEST_ASSERT_EQUAL_UINT16(expectedSps[i], dataRateSps(rates[i]));
    TEST_ASSERT_EQUAL_UINT32(expectedWorstCaseUs[i],
                             worstCaseConversionTimeUs(rates[i]));
  }
  TEST_ASSERT_EQUAL_UINT16(0U, dataRateSps(static_cast<DataRate>(8)));
  TEST_ASSERT_EQUAL_UINT32(0U, worstCaseConversionTimeUs(static_cast<DataRate>(8)));

  const Gain gains[] = {
      Gain::FSR_6_144V, Gain::FSR_4_096V, Gain::FSR_2_048V,
      Gain::FSR_1_024V, Gain::FSR_0_512V, Gain::FSR_0_256V};
  const int32_t fullScaleUv[] = {
      6144000, 4096000, 2048000, 1024000, 512000, 256000};
  const int32_t oneCodeUv[] = {188, 125, 63, 31, 16, 8};
  const int32_t positiveLimitUv[] = {
      6143813, 4095875, 2047938, 1023969, 511984, 255992};
  for (size_t i = 0; i < sizeof(gains) / sizeof(gains[0]); ++i) {
    TEST_ASSERT_EQUAL_INT32(fullScaleUv[i], gainFullScaleMicrovolts(gains[i]));
    int32_t out = 123;
    TEST_ASSERT_TRUE(rawToMicrovolts(0, gains[i], out).ok());
    TEST_ASSERT_EQUAL_INT32(0, out);
    TEST_ASSERT_TRUE(rawToMicrovolts(1, gains[i], out).ok());
    TEST_ASSERT_EQUAL_INT32(oneCodeUv[i], out);
    TEST_ASSERT_TRUE(rawToMicrovolts(-1, gains[i], out).ok());
    TEST_ASSERT_EQUAL_INT32(-oneCodeUv[i], out);
    TEST_ASSERT_TRUE(rawToMicrovolts(INT16_MAX, gains[i], out).ok());
    TEST_ASSERT_EQUAL_INT32(positiveLimitUv[i], out);
    TEST_ASSERT_TRUE(rawToMicrovolts(INT16_MIN, gains[i], out).ok());
    TEST_ASSERT_EQUAL_INT32(-fullScaleUv[i], out);
  }
  int32_t invalidOut = 99;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::INVALID_PARAM),
      static_cast<uint8_t>(rawToMicrovolts(1, static_cast<Gain>(6), invalidOut).code));
  TEST_ASSERT_EQUAL_INT32(0, invalidOut);
  TEST_ASSERT_EQUAL_INT32(0, gainFullScaleMicrovolts(static_cast<Gain>(6)));

  TEST_ASSERT_FALSE(isSingleEnded(Mux::AIN0_AIN1));
  TEST_ASSERT_TRUE(isSingleEnded(Mux::AIN0_GND));
  TEST_ASSERT_EQUAL_INT8(0, positiveInput(Mux::AIN0_AIN3));
  TEST_ASSERT_EQUAL_INT8(3, negativeInput(Mux::AIN0_AIN3));
  TEST_ASSERT_EQUAL_INT8(3, positiveInput(Mux::AIN3_GND));
  TEST_ASSERT_EQUAL_INT8(-1, negativeInput(Mux::AIN3_GND));
  TEST_ASSERT_EQUAL_INT8(-1, positiveInput(static_cast<Mux>(8)));
  TEST_ASSERT_EQUAL_INT8(-2, negativeInput(static_cast<Mux>(8)));

  TEST_ASSERT_EQUAL_UINT32(145U, operationDeadlineMs(1, DataRate::SPS_8, 5));
  TEST_ASSERT_EQUAL_UINT32(570U, operationDeadlineMs(4, DataRate::SPS_8, 10));
  TEST_ASSERT_EQUAL_UINT32(0U, operationDeadlineMs(0, DataRate::SPS_128, 10));
  TEST_ASSERT_EQUAL_UINT32(
      0U, operationDeadlineMs(1, static_cast<DataRate>(8), 10));
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(INT32_MAX),
                           operationDeadlineMs(255, DataRate::SPS_8, UINT32_MAX));
}

void test_owner_safe_profile_validation_boundaries() {
  DeviceProfile profile = makeDeviceProfile();
  TEST_ASSERT_TRUE(validateDeviceProfile(profile).ok());

  profile.i2cAddress = 0x47;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateDeviceProfile(profile).code));
  profile = makeDeviceProfile();
  profile.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(validateDeviceProfile(profile).ok());
  profile.mode = static_cast<Mode>(2);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateDeviceProfile(profile).code));

  ComparatorProfile comparator;
  comparator.use = ComparatorUse::THRESHOLD;
  comparator.queue = ComparatorQueue::ASSERT_1;
  comparator.lowThreshold = 10;
  comparator.highThreshold = 10;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateComparatorProfile(comparator).code));
  comparator.highThreshold = 11;
  TEST_ASSERT_TRUE(validateComparatorProfile(comparator).ok());
  comparator.use = ComparatorUse::CONVERSION_READY;
  comparator.mode = ComparatorMode::TRADITIONAL;
  comparator.latch = ComparatorLatch::NON_LATCHING;
  comparator.queue = ComparatorQueue::ASSERT_1;
  comparator.lowThreshold = 0;
  comparator.highThreshold = INT16_MIN;
  TEST_ASSERT_TRUE(validateComparatorProfile(comparator).ok());
  comparator.highThreshold = INT16_MAX;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateComparatorProfile(comparator).code));

  ChannelRequest request;
  TEST_ASSERT_TRUE(validateChannelRequest(request).ok());
  request.mux = static_cast<Mux>(8);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(validateChannelRequest(request).code));
}

void test_owner_rebind_preserves_address_on_invalid_or_busy_candidate() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  DeviceProfile candidate = makeDeviceProfile();
  const uint8_t invalidAddresses[] = {0x47, 0x4C};
  for (uint8_t address : invalidAddresses) {
    candidate.i2cAddress = address;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
        static_cast<uint8_t>(dev.bind(makeDriverConfig(bus), candidate).code));
    TEST_ASSERT_EQUAL_HEX8(0x48, dev.getConfig().i2cAddress);
    TEST_ASSERT_TRUE(dev.isInitialized());
    assertNoIoSince(bus, 0, 0);
  }
  candidate.i2cAddress = 0x49;
  OperationToken token;
  ChannelRequest request;
  TEST_ASSERT_TRUE(dev.startRead(request, 100, 1000, token).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.bind(makeDriverConfig(bus), candidate).code));
  TEST_ASSERT_EQUAL_HEX8(0x48, dev.getConfig().i2cAddress);
  (void)dev.cancelActiveOperation();
  TEST_ASSERT_TRUE(dev.terminalResultAvailable());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.bind(makeDriverConfig(bus), candidate).code));
  TEST_ASSERT_EQUAL_HEX8(0x48, dev.getConfig().i2cAddress);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), candidate).ok());
  TEST_ASSERT_EQUAL_HEX8(0x49, dev.getConfig().i2cAddress);
  TEST_ASSERT_FALSE(dev.isInitialized());
  assertNoIoSince(bus, 0, 0);
}

void test_owner_safe_bind_and_unbind_are_zero_i2c() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;

  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  assertNoIoSince(bus, writesBefore, readsBefore);
  SettingsSnapshot snap;
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.bound);
  TEST_ASSERT_FALSE(snap.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNCONFIGURED),
                          static_cast<uint8_t>(snap.configurationState));

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(100, 1000, token).inProgress());
  assertNoIoSince(bus, writesBefore, readsBefore);
  dev.unbind();
  assertNoIoSince(bus, writesBefore, readsBefore);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(dev.poll(100, 1).status.code));
}

void test_owner_safe_initialize_uses_one_transfer_polls_and_commits_generation_after_readback() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(100, 1000, token).inProgress());

  for (uint8_t step = 0; step < 6U; ++step) {
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t readsBefore = bus.readCalls;
    PollResult poll = dev.poll(100, 1);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
    TEST_ASSERT_EQUAL_UINT32(
        1U, (bus.writeCalls - writesBefore) + (bus.readCalls - readsBefore));
    AppliedProfileSnapshot applied;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
    TEST_ASSERT_EQUAL_UINT32(0U, applied.generation);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::APPLYING),
                            static_cast<uint8_t>(applied.state));
  }

  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  PollResult poll = dev.poll(100, 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(
      1U, (bus.writeCalls - writesBefore) + (bus.readCalls - readsBefore));
  TEST_ASSERT_EQUAL_UINT32(3U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(4U, bus.readCalls);

  AppliedProfileSnapshot applied;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(applied.state));
  TEST_ASSERT_EQUAL_UINT32(1U, applied.generation);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                          static_cast<uint8_t>(result.state));
}

void test_owner_safe_initialize_readback_failure_keeps_generation_zero_and_unknown() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(100, 1000, token).inProgress());
  bus.readXorMask[cmd::REG_CONFIG] = cmd::MASK_DR;

  PollResult poll;
  for (uint8_t step = 0; step < 7U; ++step) {
    poll = dev.poll(100, 1);
  }
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(poll.status.code));
  AppliedProfileSnapshot applied;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
  TEST_ASSERT_EQUAL_UINT32(0U, applied.generation);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(applied.state));
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.hardwareStateUncertain);
  TEST_ASSERT_FALSE(result.sampleValid);
}

void test_owner_safe_poll_clamps_callback_timeout_to_deadline_remaining() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(100, 103, token).inProgress());
  PollResult poll = dev.poll(101, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(2U, bus.lastReadTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(CancelDisposition::CANCELLED_BEFORE_EFFECT),
      static_cast<uint8_t>(dev.cancelActiveOperation()));
  OperationResult cancelled;
  TEST_ASSERT_TRUE(dev.takeResult(token, cancelled).ok());

  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startInitialize(200, 300, token).inProgress());
  poll = dev.poll(200, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT32(10U, bus.lastReadTimeoutMs);
  (void)dev.cancelActiveOperation();
  TEST_ASSERT_TRUE(dev.takeResult(token, cancelled).ok());
}

void test_owner_safe_multi_callback_poll_partitions_remaining_deadline_budget() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(100U, 109U, token).inProgress());
  PollResult poll = dev.poll(100U, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(3U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(3U, bus.lastReadTimeoutMs);
  TEST_ASSERT_EQUAL_UINT32(3U, bus.lastWriteTimeoutMs);
  (void)dev.cancelActiveOperation();
  OperationResult cancelled;
  TEST_ASSERT_TRUE(dev.takeResult(token, cancelled).ok());

  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startInitialize(200U, 202U, token).inProgress());
  poll = dev.poll(200U, 3);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(2U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.lastReadTimeoutMs);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.lastWriteTimeoutMs);
  (void)dev.cancelActiveOperation();
  TEST_ASSERT_TRUE(dev.takeResult(token, cancelled).ok());
}

void test_owner_safe_reinitialize_and_rebind_reject_active_direct_conversion() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  const uint32_t writesAfterStart = bus.writeCalls;
  const uint32_t readsAfterStart = bus.readCalls;

  OperationToken token;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.startInitialize(200, 1000, token).code));
  TEST_ASSERT_FALSE(token.valid());
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).code));
  TEST_ASSERT_TRUE(dev.isBound());
  TEST_ASSERT_TRUE(dev.isInitialized());
  assertNoIoSince(bus, writesAfterStart, readsAfterStart);
}

void test_owner_safe_initialize_cancel_after_each_pending_stage_is_bus_silent() {
  for (uint8_t completedTransfers = 0; completedTransfers < 7U;
       ++completedTransfers) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startInitialize(100, 1000, token).inProgress());

    for (uint8_t step = 0; step < completedTransfers; ++step) {
      const PollResult poll = dev.poll(100, 1);
      TEST_ASSERT_FALSE(poll.done);
      TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
    }
    const uint32_t writesBeforeCancel = bus.writeCalls;
    const uint32_t readsBeforeCancel = bus.readCalls;
    const bool writeEffectPossible = completedTransfers >= 2U;
    const CancelDisposition disposition = dev.cancelActiveOperation();
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(writeEffectPossible
                                 ? CancelDisposition::CANCELLED_AFTER_EFFECT
                                 : CancelDisposition::CANCELLED_BEFORE_EFFECT),
        static_cast<uint8_t>(disposition));
    assertNoIoSince(bus, writesBeforeCancel, readsBeforeCancel);

    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::CANCELLED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                            static_cast<uint8_t>(result.status.code));
    TEST_ASSERT_EQUAL(writeEffectPossible, result.hardwareStateUncertain);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(writeEffectPossible
                                 ? ConfigurationState::UNKNOWN
                                 : ConfigurationState::UNCONFIGURED),
        static_cast<uint8_t>(dev.configurationState()));
    TEST_ASSERT_EQUAL(writeEffectPossible, dev.hardwareConfigDirty());
  }
}

void test_owner_safe_tokened_read_publishes_atomic_sample_exactly_once() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  bus.reg[cmd::REG_CONVERSION] = static_cast<uint16_t>(-2);

  ChannelRequest request;
  request.channelId = 42;
  request.mux = Mux::AIN2_GND;
  request.gain = Gain::FSR_0_512V;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200, 400, token).inProgress());
  TEST_ASSERT_TRUE(token.valid());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  PollResult poll = dev.poll(200, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
  poll = dev.poll(200, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  const uint32_t readyMs = 200U + ownerConversionTimeMs(DataRate::SPS_128);
  poll = dev.poll(readyMs - 1U, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  poll = dev.poll(readyMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  poll = dev.poll(readyMs, 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT32(2U, bus.readCalls);

  OperationResult result;
  OperationToken wrongToken;
  wrongToken.value = token.value + 1U;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TOKEN_MISMATCH),
                          static_cast<uint8_t>(dev.takeResult(wrongToken, result).code));
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::READ_SINGLE_SHOT),
                          static_cast<uint8_t>(result.kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.sampleValid);
  TEST_ASSERT_EQUAL_INT16(-2, result.sample.rawCode);
  TEST_ASSERT_EQUAL_INT32(-31, result.sample.microvolts);
  TEST_ASSERT_EQUAL_UINT16(42U, result.sample.channelId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN2_GND),
                          static_cast<uint8_t>(result.sample.mux));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_0_512V),
                          static_cast<uint8_t>(result.sample.gain));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DataRate::SPS_128),
                          static_cast<uint8_t>(result.sample.dataRate));
  TEST_ASSERT_TRUE((result.sample.flags &
                    static_cast<uint16_t>(SampleFlag::CONFIG_VERIFIED)) != 0U);
  TEST_ASSERT_EQUAL_UINT32(2U, result.sample.configGeneration);
  TEST_ASSERT_EQUAL_UINT32(1U, result.sample.sequence);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(dev.takeResult(token, result).code));
}

void test_owner_safe_deadline_is_wrap_safe_and_reconciles_without_i2c() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  const uint32_t startMs = 0xFFFFFFF0U;
  initializeOwnerSafe(dev, bus, makeDeviceProfile(), startMs);
  resetIoCounters(bus);
  const uint32_t deadlineMs = 0x00000020U;
  ChannelRequest request;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, startMs, deadlineMs, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(startMs, 1).done);
  TEST_ASSERT_FALSE(dev.poll(startMs, 1).done);
  bus.readXorMask[cmd::REG_CONFIG] = cmd::MASK_OS;

  const uint32_t firstReadyMs = startMs + ownerConversionTimeMs(DataRate::SPS_128);
  PollResult poll = dev.poll(firstReadyMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  const uint32_t writesBeforeTimeout = bus.writeCalls;
  const uint32_t readsBeforeTimeout = bus.readCalls;
  poll = dev.poll(deadlineMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(poll.operationState));
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeTimeout, readsBeforeTimeout);

  poll = dev.poll(deadlineMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeTimeout, readsBeforeTimeout);

  poll = dev.poll(deadlineMs + ownerConversionTimeMs(DataRate::SPS_8), 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::TIMED_OUT),
                          static_cast<uint8_t>(poll.operationState));
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeTimeout, readsBeforeTimeout);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_FALSE(result.sampleValid);
}

void test_owner_safe_cancel_before_io_is_terminal_and_bus_silent() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  ChannelRequest request;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200, 400, token).inProgress());

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(CancelDisposition::CANCELLED_BEFORE_EFFECT),
                          static_cast<uint8_t>(dev.cancelActiveOperation()));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::CANCELLED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_FALSE(result.sampleValid);

  OperationToken restartToken;
  TEST_ASSERT_TRUE(dev.startRead(request, 201, 401, restartToken).inProgress());
  TEST_ASSERT_TRUE(restartToken.valid());
}

void test_owner_safe_cancel_after_confirmed_start_waits_bus_silently_and_blocks_restart() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  ChannelRequest request;
  request.mux = Mux::AIN1_GND;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200, 400, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(200, 1).done);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(CancelDisposition::RECONCILIATION_REQUIRED),
      static_cast<uint8_t>(dev.cancelActiveOperation()));
  const uint32_t writesAfterCancel = bus.writeCalls;
  const uint32_t readsAfterCancel = bus.readCalls;
  OperationToken blockedToken;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.startRead(request, 201, 401, blockedToken).code));

  const uint32_t waitStartMs = 201U;
  PollResult poll = dev.poll(waitStartMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesAfterCancel, readsAfterCancel);
  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8) - 1U, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesAfterCancel, readsAfterCancel);
  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesAfterCancel, readsAfterCancel);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.hardwareStateUncertain);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_UNKNOWN),
                          static_cast<uint8_t>(dev.startRead(request, 220, 420, blockedToken).code));
}

void test_owner_safe_cancel_after_ambiguous_start_preserves_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1;
  bus.applyFailedWrite = true;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "ambiguous start timeout", -201);
  ChannelRequest request;
  request.mux = Mux::AIN3_GND;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200, 400, token).inProgress());

  PollResult poll = dev.poll(200, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-201, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(poll.operationState));
  TEST_ASSERT_EQUAL_UINT16(bus.lastWriteValue, bus.reg[cmd::REG_CONFIG]);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(CancelDisposition::RECONCILIATION_REQUIRED),
      static_cast<uint8_t>(dev.cancelActiveOperation()));

  const uint32_t writesBeforeWait = bus.writeCalls;
  const uint32_t readsBeforeWait = bus.readCalls;
  const uint32_t waitStartMs = 201U;
  poll = dev.poll(waitStartMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeWait, readsBeforeWait);
  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-201, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeWait, readsBeforeWait);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_EQUAL_INT32(-201, result.status.detail);
}

void test_owner_safe_ambiguous_delayed_start_uses_post_callback_quiet_interval() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.dataRate = DataRate::SPS_860;
  initializeOwnerSafe(dev, bus, profile);
  resetIoCounters(bus);
  bus.nowMs = 200U;
  bus.writeAdvanceMs = 9U;
  bus.failWriteOnCall = 1;
  bus.applyFailedWrite = true;
  bus.failWriteStatus =
      Status::Error(Err::I2C_TIMEOUT, "delayed ambiguous start", -202);

  ChannelRequest request;
  request.mux = Mux::AIN2_GND;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200U, 400U, token).inProgress());

  PollResult poll = dev.poll(200U, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT32(209U, bus.nowMs);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(poll.operationState));
  const uint32_t writesBeforeWait = bus.writeCalls;
  const uint32_t readsBeforeWait = bus.readCalls;

  const uint32_t waitStartMs = bus.nowMs;
  poll = dev.poll(waitStartMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8) - 1U, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeWait, readsBeforeWait);

  poll = dev.poll(waitStartMs + ownerConversionTimeMs(DataRate::SPS_8), 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_INT32(-202, poll.status.detail);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  assertNoIoSince(bus, writesBeforeWait, readsBeforeWait);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_FALSE(result.sampleValid);
  TEST_ASSERT_TRUE(result.hardwareStateUncertain);
}

void test_owner_safe_cancel_after_ready_verification_discards_sample_without_dirtying() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  bus.reg[cmd::REG_CONVERSION] = 0x4567;
  ChannelRequest request;
  request.channelId = 19;
  request.mux = Mux::AIN1_GND;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200, 400, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(200, 1).done);
  TEST_ASSERT_FALSE(dev.poll(200, 1).done);
  const uint32_t readyMs = 200U + ownerConversionTimeMs(DataRate::SPS_128);
  PollResult poll = dev.poll(readyMs, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SINGLE_SHOT_READ_CONVERSION),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);

  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(CancelDisposition::CANCELLED_AFTER_EFFECT),
      static_cast<uint8_t>(dev.cancelActiveOperation()));
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::CANCELLED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_FALSE(result.sampleValid);
  TEST_ASSERT_FALSE(result.hardwareStateUncertain);

  OperationToken restartToken;
  TEST_ASSERT_TRUE(dev.startRead(request, readyMs + 1U, readyMs + 201U,
                                 restartToken).inProgress());
}

void test_owner_safe_profile_cancel_after_each_pending_stage_marks_effects_unknown() {
  for (uint8_t completedTransfers = 0; completedTransfers < 6U;
       ++completedTransfers) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    initializeOwnerSafe(dev, bus, makeDeviceProfile());
    resetIoCounters(bus);
    DeviceProfile candidate = makeDeviceProfile();
    candidate.defaultGain = Gain::FSR_0_512V;
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200, 1000, token).inProgress());

    for (uint8_t step = 0; step < completedTransfers; ++step) {
      const PollResult poll = dev.poll(200, 1);
      TEST_ASSERT_FALSE(poll.done);
      TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
    }
    const uint32_t writesBeforeCancel = bus.writeCalls;
    const uint32_t readsBeforeCancel = bus.readCalls;
    const bool writeEffectPossible = completedTransfers >= 1U;
    const CancelDisposition disposition = dev.cancelActiveOperation();
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(writeEffectPossible
                                 ? CancelDisposition::CANCELLED_AFTER_EFFECT
                                 : CancelDisposition::CANCELLED_BEFORE_EFFECT),
        static_cast<uint8_t>(disposition));
    assertNoIoSince(bus, writesBeforeCancel, readsBeforeCancel);

    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::CANCELLED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL(writeEffectPossible, result.hardwareStateUncertain);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(writeEffectPossible
                                 ? ConfigurationState::UNKNOWN
                                 : ConfigurationState::VERIFIED),
        static_cast<uint8_t>(dev.configurationState()));
    TEST_ASSERT_EQUAL(writeEffectPossible, dev.hardwareConfigDirty());
    TEST_ASSERT_EQUAL_UINT32(1U, dev.configurationGeneration());
  }
}

void test_owner_safe_apply_profile_success_commits_candidate_snapshot_and_generation() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  const DeviceProfile original = makeDeviceProfile();
  initializeOwnerSafe(dev, bus, original);
  resetIoCounters(bus);

  DeviceProfile candidate = original;
  candidate.defaultMux = Mux::AIN3_GND;
  candidate.defaultGain = Gain::FSR_0_512V;
  candidate.dataRate = DataRate::SPS_475;
  candidate.comparator.use = ComparatorUse::THRESHOLD;
  candidate.comparator.mode = ComparatorMode::WINDOW;
  candidate.comparator.polarity = ComparatorPolarity::ACTIVE_HIGH;
  candidate.comparator.latch = ComparatorLatch::LATCHING;
  candidate.comparator.queue = ComparatorQueue::ASSERT_4;
  candidate.comparator.lowThreshold = -1234;
  candidate.comparator.highThreshold = 2345;

  OperationToken token;
  const uint32_t writesBeforeStart = bus.writeCalls;
  const uint32_t readsBeforeStart = bus.readCalls;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200U, 1000U, token).inProgress());
  TEST_ASSERT_TRUE(token.valid());
  assertNoIoSince(bus, writesBeforeStart, readsBeforeStart);

  AppliedProfileSnapshot applying;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applying).ok());
  assertDeviceProfilesEqual(original, applying.profile);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::APPLYING),
                          static_cast<uint8_t>(applying.state));
  TEST_ASSERT_EQUAL_UINT32(1U, applying.generation);

  PollResult poll;
  for (uint8_t step = 0; step < 6U; ++step) {
    poll = dev.poll(200U, 1U);
    TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
    TEST_ASSERT_EQUAL(step == 5U, poll.done);
  }
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT32(3U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(3U, bus.readCalls);

  AppliedProfileSnapshot applied;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
  assertDeviceProfilesEqual(candidate, applied.profile);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(applied.state));
  TEST_ASSERT_EQUAL_UINT32(2U, applied.generation);
  TEST_ASSERT_EQUAL_UINT32(2U, dev.configurationGeneration());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT32(token.value, result.token.value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::APPLY_PROFILE),
                          static_cast<uint8_t>(result.kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_FALSE(result.sampleValid);
  TEST_ASSERT_FALSE(result.hardwareStateUncertain);
}

void test_owner_safe_tokened_shutdown_verifies_idle_and_publishes_result() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.mode = Mode::CONTINUOUS;
  initializeOwnerSafe(dev, bus, profile);
  resetIoCounters(bus);

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startShutdown(200U, 400U, token).inProgress());
  TEST_ASSERT_TRUE(token.valid());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  bus.nowMs = 200U;
  bus.modeledConversionCompleteMs =
      200U + ownerConversionTimeMs(DataRate::SPS_128);
  PollResult poll = dev.poll(200U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::OS_BUSY,
                          bus.reg[cmd::REG_CONFIG] & cmd::MASK_OS);
  ChannelRequest blockedRequest;
  OperationToken blockedToken;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::UNSUPPORTED_OPERATION),
      static_cast<uint8_t>(
          dev.startRead(blockedRequest, 201U, 401U, blockedToken).code));
  poll = dev.poll(200U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  const uint32_t idleMs = 200U + ownerConversionTimeMs(DataRate::SPS_128);
  poll = dev.poll(idleMs - 1U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  bus.nowMs = idleMs;
  bus.configReadXorMask = cmd::MASK_OS;
  poll = dev.poll(idleMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);

  poll = dev.poll(idleMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  const uint32_t retryMs =
      (worstCaseConversionTimeUs(DataRate::SPS_128) + 7999U) / 8000U;
  const uint32_t retryIdleMs = idleMs + retryMs;
  poll = dev.poll(retryIdleMs - 1U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);

  bus.configReadXorMask = 0;
  bus.nowMs = retryIdleMs;
  poll = dev.poll(retryIdleMs, 0U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  poll = dev.poll(retryIdleMs, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(2U, bus.readCalls);

  AppliedProfileSnapshot applied;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
  profile.mode = Mode::SINGLE_SHOT;
  assertDeviceProfilesEqual(profile, applied.profile);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(applied.state));
  TEST_ASSERT_EQUAL_UINT32(2U, applied.generation);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(dev.getConfig().mode));
  TEST_ASSERT_TRUE(dev.isInitialized());

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT32(token.value, result.token.value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::SHUTDOWN),
                          static_cast<uint8_t>(result.kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_FALSE(result.sampleValid);
  TEST_ASSERT_FALSE(result.hardwareStateUncertain);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(dev.takeResult(token, result).code));
}

void test_owner_safe_recover_initializes_bound_driver_after_failed_initialize() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  const DeviceProfile profile = makeDeviceProfile();
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), profile).ok());

  bus.failReadOnCall = 1U;
  bus.failReadStatus =
      Status::Error(Err::I2C_NACK_ADDR, "initial owner probe failed", -48);
  OperationToken initializeToken;
  TEST_ASSERT_TRUE(dev.startInitialize(100U, 1000U, initializeToken).inProgress());
  PollResult poll = dev.poll(100U, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_NOT_FOUND),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_TRUE(dev.isBound());
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNCONFIGURED),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_EQUAL_UINT32(0U, dev.configurationGeneration());
  OperationResult initializeResult;
  TEST_ASSERT_TRUE(dev.takeResult(initializeToken, initializeResult).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::INITIALIZE),
                          static_cast<uint8_t>(initializeResult.kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::FAILED),
                          static_cast<uint8_t>(initializeResult.state));

  resetIoCounters(bus);
  OperationToken recoverToken;
  TEST_ASSERT_TRUE(dev.startRecover(200U, 1200U, recoverToken).inProgress());
  TEST_ASSERT_TRUE(recoverToken.valid());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  for (uint8_t step = 0; step < 7U; ++step) {
    poll = dev.poll(200U, 1U);
    TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
    TEST_ASSERT_EQUAL(step == 6U, poll.done);
  }
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT32(3U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(4U, bus.readCalls);
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_EQUAL_UINT32(1U, dev.configurationGeneration());
  AppliedProfileSnapshot applied;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
  assertDeviceProfilesEqual(profile, applied.profile);

  OperationResult recoverResult;
  TEST_ASSERT_TRUE(dev.takeResult(recoverToken, recoverResult).ok());
  TEST_ASSERT_EQUAL_UINT32(recoverToken.value, recoverResult.token.value);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationKind::RECOVER),
                          static_cast<uint8_t>(recoverResult.kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                          static_cast<uint8_t>(recoverResult.state));
  TEST_ASSERT_TRUE(recoverResult.status.ok());
}

void test_owner_safe_sample_result_sets_positive_and_negative_code_limit_flags() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  ChannelRequest request;

  const int16_t rawCodes[] = {INT16_MAX, INT16_MIN};
  const SampleFlag expectedFlags[] = {SampleFlag::AT_POSITIVE_CODE_LIMIT,
                                      SampleFlag::AT_NEGATIVE_CODE_LIMIT};
  const SampleFlag absentFlags[] = {SampleFlag::AT_NEGATIVE_CODE_LIMIT,
                                    SampleFlag::AT_POSITIVE_CODE_LIMIT};
  const int32_t expectedMicrovolts[] = {2047938, -2048000};
  for (uint8_t index = 0; index < 2U; ++index) {
    bus.reg[cmd::REG_CONVERSION] = static_cast<uint16_t>(rawCodes[index]);
    const uint32_t startMs = 200U + static_cast<uint32_t>(index) * 100U;
    OperationToken token;
    TEST_ASSERT_TRUE(
        dev.startRead(request, startMs, startMs + 200U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    const uint32_t readyMs = startMs + ownerConversionTimeMs(DataRate::SPS_128);
    TEST_ASSERT_FALSE(dev.poll(readyMs, 1U).done);
    const PollResult poll = dev.poll(readyMs, 1U);
    TEST_ASSERT_TRUE(poll.done);
    TEST_ASSERT_TRUE(poll.status.ok());

    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.sampleValid);
    TEST_ASSERT_EQUAL_INT16(rawCodes[index], result.sample.rawCode);
    TEST_ASSERT_EQUAL_INT32(expectedMicrovolts[index], result.sample.microvolts);
    TEST_ASSERT_TRUE(
        (result.sample.flags & static_cast<uint16_t>(SampleFlag::CONFIG_VERIFIED)) != 0U);
    TEST_ASSERT_TRUE(
        (result.sample.flags & static_cast<uint16_t>(expectedFlags[index])) != 0U);
    TEST_ASSERT_TRUE(
        (result.sample.flags & static_cast<uint16_t>(absentFlags[index])) == 0U);
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(index) + 1U,
                             result.sample.sequence);
  }
}

void test_owner_safe_dirty_configuration_blocks_typed_read_until_verified_recover() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_LO_THRESH, 0x1234U).ok());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  const uint32_t writesAfterRaw = bus.writeCalls;
  const uint32_t readsAfterRaw = bus.readCalls;
  ChannelRequest request;
  OperationToken token;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_UNKNOWN),
                          static_cast<uint8_t>(dev.startRead(request, 200, 400, token).code));
  assertNoIoSince(bus, writesAfterRaw, readsAfterRaw);

  TEST_ASSERT_TRUE(dev.startRecover(200, 1000, token).inProgress());
  PollResult poll;
  for (uint8_t step = 0; step < 7U; ++step) {
    poll = dev.poll(200, 1);
  }
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  OperationResult recoverResult;
  TEST_ASSERT_TRUE(dev.takeResult(token, recoverResult).ok());
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(dev.startRead(request, 201, 401, token).inProgress());
}

void test_owner_safe_direct_mutations_are_blocked_during_conversion() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  ChannelRequest request;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, 200, 400, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(200, 1).done);
  const uint32_t writesAfterStart = bus.writeCalls;
  const uint32_t readsAfterStart = bus.readCalls;

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.setMux(Mux::AIN1_GND).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.setGain(Gain::FSR_0_512V).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.setDataRate(DataRate::SPS_860).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.setMode(Mode::CONTINUOUS).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.writeConfig(cmd::CONFIG_DEFAULT).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.setThresholds(-1, 1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.setComparatorMode(ComparatorMode::WINDOW).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.setComparatorPolarity(ComparatorPolarity::ACTIVE_HIGH).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.setComparatorLatch(ComparatorLatch::LATCHING).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.setComparatorQueue(ComparatorQueue::ASSERT_1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.enableConversionReadyPin().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.disableComparator().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(dev.shutdown().code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.writeRegister16(cmd::REG_CONFIG, cmd::CONFIG_DEFAULT).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.writeRegister16(cmd::REG_LO_THRESH, 0).code));
  DeviceProfile candidate = makeDeviceProfile();
  OperationToken blockedToken;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.startApplyProfile(candidate, 201, 401, blockedToken).code));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(Err::BUSY),
      static_cast<uint8_t>(dev.startShutdown(201, 401, blockedToken).code));
  assertNoIoSince(bus, writesAfterStart, readsAfterStart);
}

void test_owner_safe_health_is_passive_and_recovery_transport_is_not_offline_gated() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  dev._config.offlineThreshold = 1;
  resetIoCounters(bus);
  DeviceProfile candidate = makeDeviceProfile();
  candidate.defaultGain = Gain::FSR_0_512V;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200, 1000, token).inProgress());
  bus.failWriteOnCall = 1;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "owner apply timeout", -202);
  PollResult poll = dev.poll(200, 1);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(200U, dev.lastErrorMs());
  OperationResult failed;
  TEST_ASSERT_TRUE(dev.takeResult(token, failed).ok());

  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startRecover(201, 1000, token).inProgress());
  poll = dev.poll(201, 1);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  for (uint8_t step = 1; step < 7U; ++step) {
    poll = dev.poll(201, 1);
  }
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT32(201U, dev.lastOkMs());
  OperationResult recovered;
  TEST_ASSERT_TRUE(dev.takeResult(token, recovered).ok());
}

void test_threshold_observer_does_not_poison_cached_recovery_profile() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const int16_t cachedLow = dev.getConfig().compThresholdLow;
  const int16_t cachedHigh = dev.getConfig().compThresholdHigh;

  bus.reg[cmd::REG_LO_THRESH] = static_cast<uint16_t>(-123);
  bus.reg[cmd::REG_HI_THRESH] = static_cast<uint16_t>(456);
  int16_t observedLow = 0;
  int16_t observedHigh = 0;
  TEST_ASSERT_TRUE(dev.getThresholds(observedLow, observedHigh).ok());
  TEST_ASSERT_EQUAL_INT16(-123, observedLow);
  TEST_ASSERT_EQUAL_INT16(456, observedHigh);
  TEST_ASSERT_EQUAL_INT16(cachedLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(cachedHigh, dev.getConfig().compThresholdHigh);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));

  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cachedLow),
                           bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(cachedHigh),
                           bus.reg[cmd::REG_HI_THRESH]);
}

void test_owner_ready_poll_retry_is_data_rate_bounded() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.dataRate = DataRate::SPS_8;
  const uint32_t startMs = UINT32_MAX - 100U;
  initializeOwnerSafe(dev, bus, profile, startMs);
  resetIoCounters(bus);

  ChannelRequest request;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, startMs, startMs + 500U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
  const uint32_t firstReadyMs = startMs + ownerConversionTimeMs(DataRate::SPS_8);
  bus.configReadXorMask = cmd::MASK_OS;
  PollResult poll = dev.poll(firstReadyMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);

  const uint32_t retryMs =
      (worstCaseConversionTimeUs(DataRate::SPS_8) + 7999U) / 8000U;
  poll = dev.poll(firstReadyMs + retryMs - 1U, 2U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);

  bus.configReadXorMask = 0;
  poll = dev.poll(firstReadyMs + retryMs, 2U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(2U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(3U, bus.readCalls);
}

void test_owner_initialize_nack_maps_result_but_tracks_transport_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  bus.failReadOnCall = 1U;
  bus.failReadStatus = Status::Error(Err::I2C_NACK_ADDR, "missing device", -48);

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(77U, 200U, token).inProgress());
  PollResult poll = dev.poll(77U, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_NOT_FOUND),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(dev.lastError().code));
  TEST_ASSERT_EQUAL_UINT32(1U, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(77U, dev.lastErrorMs());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_conversion_ready_accepts_all_datasheet_valid_encodings() {
  ComparatorProfile comparator;
  comparator.use = ComparatorUse::CONVERSION_READY;
  comparator.mode = ComparatorMode::WINDOW;
  comparator.polarity = ComparatorPolarity::ACTIVE_HIGH;
  comparator.latch = ComparatorLatch::LATCHING;
  comparator.queue = ComparatorQueue::ASSERT_4;
  comparator.lowThreshold = INT16_MAX;
  comparator.highThreshold = -1;
  TEST_ASSERT_TRUE(validateComparatorProfile(comparator).ok());
  comparator.queue = ComparatorQueue::DISABLE;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateComparatorProfile(comparator).code));
  comparator.queue = ComparatorQueue::ASSERT_2;
  comparator.lowThreshold = -1;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateComparatorProfile(comparator).code));
  comparator.lowThreshold = 1;
  comparator.highThreshold = 1;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(validateComparatorProfile(comparator).code));

  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.alertRdyPin = 4;
  cfg.gpioRead = fakeGpioRead;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.enableConversionReadyPin().ok());
  const int16_t readyLow = dev.getConfig().compThresholdLow;
  const int16_t readyHigh = dev.getConfig().compThresholdHigh;
  TEST_ASSERT_TRUE(dev.disableComparator().ok());
  TEST_ASSERT_EQUAL_INT16(readyLow, dev.getConfig().compThresholdLow);
  TEST_ASSERT_EQUAL_INT16(readyHigh, dev.getConfig().compThresholdHigh);
  TEST_ASSERT_TRUE(dev.setComparatorMode(ComparatorMode::WINDOW).ok());
  TEST_ASSERT_TRUE(dev.setComparatorLatch(ComparatorLatch::LATCHING).ok());
  TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_2).ok());
  TEST_ASSERT_TRUE(dev.usesAlertRdyPinForConversionReady());
  TEST_ASSERT_TRUE(dev.recover().ok());
}

void test_legacy_idle_poll_facades_report_no_result_without_i2c() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  PollResult poll = dev.pollSingleShot(1U, 1U);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);

  poll = dev.pollSingleShot(bus.nowMs, 3U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(poll.status.code));
  PollResult apply = dev.pollApplyConfig(bus.nowMs, 3U);
  TEST_ASSERT_TRUE(apply.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(apply.status.code));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
}

void test_get_applied_profile_leaves_output_unchanged_when_unbound() {
  ADS1115::ADS1115 dev;
  AppliedProfileSnapshot out;
  out.profile.i2cAddress = 0x4B;
  out.state = ConfigurationState::UNKNOWN;
  out.generation = 123U;
  Status st = dev.getAppliedProfile(out);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_HEX8(0x4B, out.profile.i2cAddress);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(out.state));
  TEST_ASSERT_EQUAL_UINT32(123U, out.generation);
}

void test_conversion_timestamp_accepts_uint32_max_as_real_time() {
  FakeBus bus;
  bus.nowMs = UINT32_MAX;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev._conversionStartMsValid);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev._conversionStartMs);

  bus.nowMs += dev.getConversionTimeMs();
  bool ready = false;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
}

void test_no_clock_continuous_service_arms_uint32_max_without_sentinel_collision() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_FALSE(dev._conversionStartMsValid);

  TEST_ASSERT_TRUE(dev.service(UINT32_MAX).ok());
  TEST_ASSERT_TRUE(dev._conversionStartMsValid);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev._conversionStartMs);
  SettingsSnapshot snapshot;
  TEST_ASSERT_TRUE(dev.getSettings(snapshot).ok());
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, snapshot.conversionStartMs);

  const uint32_t wrappedReadyMs = UINT32_MAX + 2U * dev.getConversionTimeMs();
  TEST_ASSERT_TRUE(dev.service(wrappedReadyMs).ok());
  TEST_ASSERT_TRUE(dev._conversionReady);
}

void test_blocking_read_allows_more_than_1024_same_tick_polls() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeYieldAdvanceAfterThreshold;
  bus.yieldAdvanceAfterCalls = 2048U;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  bus.yieldAdvanceAfterCalls = 2048U;

  int16_t raw = 0;
  Status st = dev.readBlocking(raw, 200U);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(bus.yieldCalls > 1024U);
  TEST_ASSERT_TRUE(bus.yieldCalls < 100000U);
}

void test_shutdown_tracks_applying_and_commits_desired_single_shot_mode() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.mode = Mode::CONTINUOUS;
  initializeOwnerSafe(dev, bus, profile);
  resetIoCounters(bus);

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startShutdown(200U, 400U, token).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::APPLYING),
                          static_cast<uint8_t>(dev.configurationState()));
  bus.nowMs = 200U;
  bus.modeledConversionCompleteMs =
      200U + ownerConversionTimeMs(DataRate::SPS_128);
  PollResult poll = dev.poll(200U, 2U);
  TEST_ASSERT_FALSE(poll.done);
  poll = dev.poll(200U, 2U);
  TEST_ASSERT_FALSE(poll.done);
  bus.nowMs = 200U + ownerConversionTimeMs(DataRate::SPS_128);
  poll = dev.poll(bus.nowMs, 2U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(dev._desiredProfile.mode));
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());

  ChannelRequest request;
  OperationToken readToken;
  TEST_ASSERT_TRUE(dev.startRead(request, bus.nowMs + 1U,
                                 bus.nowMs + 201U, readToken).inProgress());
  TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(CancelDisposition::CANCELLED_BEFORE_EFFECT),
                          static_cast<uint8_t>(dev.cancelActiveOperation()));
  TEST_ASSERT_TRUE(dev.takeResult(readToken, result).ok());

  OperationToken recoverToken;
  TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs + 2U,
                                    bus.nowMs + 302U, recoverToken).inProgress());
  poll = dev.poll(bus.nowMs + 2U, 3U);
  TEST_ASSERT_FALSE(poll.done);
  poll = dev.poll(bus.nowMs + 2U, 3U);
  TEST_ASSERT_FALSE(poll.done);
  poll = dev.poll(bus.nowMs + 2U, 3U);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_TRUE(dev.takeResult(recoverToken, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(dev._desiredProfile.mode));
  TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(Mode::SINGLE_SHOT),
                           (bus.reg[cmd::REG_CONFIG] & cmd::MASK_MODE) >> cmd::BIT_MODE);
}

void test_shutdown_definite_prewrite_failure_restores_verified_state() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.mode = Mode::CONTINUOUS;
  initializeOwnerSafe(dev, bus, profile);
  resetIoCounters(bus);
  bus.failWriteOnCall = 1U;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "shutdown absent", -49);

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startShutdown(200U, 400U, token).inProgress());
  PollResult poll = dev.poll(200U, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONTINUOUS),
                          static_cast<uint8_t>(dev._desiredProfile.mode));
}

void test_fake_transport_checks_address_and_models_read_time() {
  FakeBus bus;
  bus.expectedAddress = 0x4B;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x4B;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_EQUAL_HEX8(0x4B, bus.lastWriteAddress);
  TEST_ASSERT_EQUAL_HEX8(0x4B, bus.lastReadAddress);

  resetIoCounters(bus);
  bus.readAdvanceMs = 3U;
  const uint32_t before = bus.nowMs;
  TEST_ASSERT_TRUE(dev.probe().ok());
  TEST_ASSERT_EQUAL_UINT32(before + 3U, bus.nowMs);
}

void test_continuous_deasserted_alert_pin_falls_back_to_elapsed_readiness() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.alertRdyPin = 17;
  cfg.gpioRead = fakeGpioRead;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.enableConversionReadyPin().ok());
  resetIoCounters(bus);
  bus.gpioLevel = true;  // Active-low ALERT/RDY remains deasserted.

  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  bus.nowMs += 2U * dev.getConversionTimeMs();
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
}

void test_direct_start_timing_uses_post_callback_timestamp() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  const uint32_t conversionMs = dev.getConversionTimeMs();
  const uint32_t beforeWrite = bus.nowMs;
  bus.writeAdvanceMs = conversionMs + 3U;

  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWrite + conversionMs + 3U,
                           dev._conversionStartMs);
  resetIoCounters(bus);
  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  bus.nowMs += conversionMs;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
}

void test_owner_start_wait_uses_post_callback_boundary_across_wrap() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  const uint32_t startMs = UINT32_MAX - 5U;
  initializeOwnerSafe(dev, bus, makeDeviceProfile(), startMs);
  resetIoCounters(bus);
  const uint32_t conversionMs = ownerConversionTimeMs(DataRate::SPS_128);
  bus.nowMs = startMs;
  bus.writeAdvanceMs = 8U;
  ChannelRequest request;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(request, startMs, startMs + 100U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  const uint32_t postCallbackMs = bus.nowMs;
  PollResult poll = dev.poll(postCallbackMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(postCallbackMs, dev._conversionStartMs);
  poll = dev.poll(postCallbackMs + conversionMs - 1U, 2U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

  bus.nowMs = postCallbackMs + conversionMs;
  poll = dev.poll(bus.nowMs, 2U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_TRUE(poll.status.ok());
  TEST_ASSERT_EQUAL_UINT32(2U, bus.readCalls);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.sampleValid);
}

void test_direct_ready_failure_releases_latch_and_allows_recover() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getConversionTimeMs();
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "ready timeout", -301);

  bool ready = true;
  const Status failed = dev.readConversionReady(ready);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(failed.code));
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_FALSE(dev._conversionStarted);
  TEST_ASSERT_FALSE(dev._conversionReady);

  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.recover().ok());
}

void test_direct_ready_mismatch_retains_uncertainty_until_verified_recover() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += dev.getConversionTimeMs();
  bus.configReadXorMask = cmd::MASK_MUX;

  bool ready = true;
  const Status mismatch = dev.readConversionReady(ready);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                          static_cast<uint8_t>(mismatch.code));
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev._conversionStarted);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());

  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.recover().ok());
}

void test_reset_io_counters_clears_sticky_fault_controls() {
  FakeBus bus;
  bus.writeStatus = Status::Error(Err::I2C_BUS, "sticky write");
  bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "sticky read");
  bus.configReadOrMask = cmd::MASK_COMP_MODE;
  bus.configReadXorMask = cmd::MASK_DR;
  bus.readOrMask[cmd::REG_LO_THRESH] = 1U;
  bus.readXorMask[cmd::REG_HI_THRESH] = 1U;

  resetIoCounters(bus);
  TEST_ASSERT_TRUE(bus.writeStatus.ok());
  TEST_ASSERT_TRUE(bus.readStatus.ok());
  TEST_ASSERT_EQUAL_HEX16(0U, bus.configReadOrMask);
  TEST_ASSERT_EQUAL_HEX16(0U, bus.configReadXorMask);
  TEST_ASSERT_EQUAL_HEX16(0U, bus.readOrMask[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_HEX16(0U, bus.readXorMask[cmd::REG_HI_THRESH]);

  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
}

void test_slow_read_callback_cannot_cross_owner_deadline_into_writes() {
  FakeBus bus;
  bus.nowMs = 100U;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  bus.readAdvanceMs = 5U;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(100U, 102U, token).inProgress());

  PollResult poll = dev.poll(100U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
  poll = dev.poll(bus.nowMs, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
}

void test_shutdown_without_clock_handles_only_provably_idle_profile() {
  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);

    TEST_ASSERT_TRUE(dev.shutdown().ok());
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  }

  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    cfg.mode = Mode::CONTINUOUS;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);

    const Status st = dev.shutdown();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
  }

  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);
    bus.configReadXorMask = cmd::MASK_OS;

    const Status st = dev.shutdown();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_TRUE(dev.jobActive());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                            static_cast<uint8_t>(dev.operationState()));
    const OperationToken token = dev.activeOperationToken();
    TEST_ASSERT_FALSE(dev.poll(100U, 0U).done);
    PollResult poll = dev.poll(
        100U + ownerConversionTimeMs(DataRate::SPS_8), 0U);
    TEST_ASSERT_TRUE(poll.done);
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  }

  {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);
    bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "shutdown read");

    const Status st = dev.shutdown();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_TRUE(dev.jobActive());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                            static_cast<uint8_t>(dev.operationState()));
    const OperationToken token = dev.activeOperationToken();
    TEST_ASSERT_FALSE(dev.poll(200U, 0U).done);
    PollResult poll = dev.poll(
        200U + ownerConversionTimeMs(DataRate::SPS_8), 0U);
    TEST_ASSERT_TRUE(poll.done);
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(result.status.code));
  }
}

void test_shutdown_uses_slowest_idle_guard_when_configuration_is_untrusted() {
  const uint32_t fastMs = ownerConversionTimeMs(DataRate::SPS_860);
  const uint32_t slowMs = ownerConversionTimeMs(DataRate::SPS_8);

  {
    FakeBus bus;
    bus.modelConversionState = true;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.dataRate = DataRate::SPS_860;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());

    uint16_t slowContinuous = static_cast<uint16_t>(
        bus.reg[cmd::REG_CONFIG] &
        static_cast<uint16_t>(~(cmd::MASK_OS | cmd::MASK_MODE | cmd::MASK_DR)));
    slowContinuous |= cmd::MODE_CONTINUOUS | cmd::DR_8SPS;
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, slowContinuous).ok());
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                            static_cast<uint8_t>(dev.getMode()));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DataRate::SPS_860),
                            static_cast<uint8_t>(dev.getDataRate()));
    resetIoCounters(bus);

    const uint32_t startMs = bus.nowMs;
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startShutdown(startMs, startMs + 500U, token).inProgress());
    PollResult poll = dev.poll(startMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT32(slowMs, dev._jobWaitDurationMs);
    poll = dev.poll(startMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
    poll = dev.poll(startMs + fastMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
    poll = dev.poll(startMs + slowMs - 1U, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);

    bus.nowMs = startMs + slowMs;
    bus.readStatus = Status::Error(Err::I2C_TIMEOUT, "shutdown verify timeout", -401);
    poll = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(poll.status.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                            static_cast<uint8_t>(poll.operationState));
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    poll = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
    poll = dev.poll(bus.nowMs + slowMs - 1U, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    poll = dev.poll(bus.nowMs + slowMs, 1U);
    TEST_ASSERT_TRUE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(poll.status.code));
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  }

  {
    FakeBus bus;
    bus.modelConversionState = true;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.dataRate = DataRate::SPS_860;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    uint16_t slowContinuous = static_cast<uint16_t>(
        bus.reg[cmd::REG_CONFIG] &
        static_cast<uint16_t>(~(cmd::MASK_OS | cmd::MASK_MODE | cmd::MASK_DR)));
    slowContinuous |= cmd::MODE_CONTINUOUS | cmd::DR_8SPS;
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, slowContinuous).ok());
    resetIoCounters(bus);

    const uint32_t startMs = bus.nowMs;
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startShutdown(startMs, startMs + 500U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(CancelDisposition::RECONCILIATION_REQUIRED),
        static_cast<uint8_t>(dev.cancelActiveOperation()));
    PollResult poll = dev.poll(startMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
    poll = dev.poll(startMs + fastMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    poll = dev.poll(startMs + slowMs - 1U, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
    poll = dev.poll(startMs + slowMs, 1U);
    TEST_ASSERT_TRUE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                            static_cast<uint8_t>(poll.status.code));
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  }
}

void test_owner_shutdown_persistent_busy_times_out_then_reconciles_bus_silently() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.mode = Mode::CONTINUOUS;
  initializeOwnerSafe(dev, bus, profile);
  resetIoCounters(bus);

  const uint32_t startMs = 200U;
  const uint32_t deadlineMs = 220U;
  bus.nowMs = startMs;
  bus.modeledConversionCompleteMs =
      startMs + ownerConversionTimeMs(DataRate::SPS_128);
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startShutdown(startMs, deadlineMs, token).inProgress());
  PollResult poll = dev.poll(startMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  poll = dev.poll(startMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);

  const uint32_t firstReadyMs =
      startMs + ownerConversionTimeMs(DataRate::SPS_128);
  bus.nowMs = firstReadyMs;
  bus.configReadXorMask = cmd::MASK_OS;
  poll = dev.poll(firstReadyMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);

  const uint32_t writesBeforeReconcile = bus.writeCalls;
  const uint32_t readsBeforeReconcile = bus.readCalls;
  poll = dev.poll(deadlineMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(poll.operationState));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  assertNoIoSince(bus, writesBeforeReconcile, readsBeforeReconcile);

  poll = dev.poll(deadlineMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  const uint32_t cleanupMs = ownerConversionTimeMs(DataRate::SPS_8);
  poll = dev.poll(deadlineMs + cleanupMs - 1U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  assertNoIoSince(bus, writesBeforeReconcile, readsBeforeReconcile);
  poll = dev.poll(deadlineMs + cleanupMs, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::TIMED_OUT),
                          static_cast<uint8_t>(poll.operationState));
  assertNoIoSince(bus, writesBeforeReconcile, readsBeforeReconcile);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::TIMED_OUT),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.hardwareStateUncertain);
}

void test_synchronous_shutdown_stalled_clock_requires_owner_reconciliation() {
  FakeBus bus;
  bus.modelConversionState = true;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.cooperativeYield = fakeYield;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  resetIoCounters(bus);

  const uint32_t stalledMs = bus.nowMs;
  const Status st = dev.shutdown();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CLOCK_STALLED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev.operationState()));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  const OperationToken token = dev.activeOperationToken();
  TEST_ASSERT_TRUE(token.valid());
  const uint32_t writesBeforeReconcile = bus.writeCalls;
  const uint32_t readsBeforeReconcile = bus.readCalls;

  PollResult poll = dev.poll(stalledMs, 1U);
  TEST_ASSERT_FALSE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(0U, poll.instructionsUsed);
  const uint32_t cleanupMs = ownerConversionTimeMs(DataRate::SPS_8);
  poll = dev.poll(stalledMs + cleanupMs - 1U, 1U);
  TEST_ASSERT_FALSE(poll.done);
  assertNoIoSince(bus, writesBeforeReconcile, readsBeforeReconcile);
  poll = dev.poll(stalledMs + cleanupMs, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CLOCK_STALLED),
                          static_cast<uint8_t>(poll.status.code));
  assertNoIoSince(bus, writesBeforeReconcile, readsBeforeReconcile);

  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::FAILED),
                          static_cast<uint8_t>(result.state));
}

void test_raw_write_address_nack_does_not_dirty_clean_state() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.writeStatus = Status::Error(Err::I2C_NACK_ADDR, "raw target absent", -48);

  Status st = dev.writeRegister16(cmd::REG_HI_THRESH, 0x1234);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(dev.configurationState()));
}

void test_owner_apply_deadline_reports_timed_out_job_state() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeOwnerSafe(dev, bus, makeDeviceProfile());
  DeviceProfile candidate = makeDeviceProfile();
  candidate.defaultGain = Gain::FSR_1_024V;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 100U, 101U, token).inProgress());
  PollResult poll = dev.poll(101U, 1U);
  TEST_ASSERT_TRUE(poll.done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::TIMEOUT),
                          static_cast<uint8_t>(poll.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::TIMED_OUT),
                          static_cast<uint8_t>(poll.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::TIMED_OUT),
                          static_cast<uint8_t>(poll.operationState));
}

void test_all_legal_addresses_route_compatibility_and_owner_transport() {
  const uint8_t addresses[] = {0x48U, 0x49U, 0x4AU, 0x4BU};
  for (uint8_t address : addresses) {
    FakeBus bus;
    bus.expectedAddress = address;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.i2cAddress = address;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_EQUAL_HEX8(address, bus.lastReadAddress);
    TEST_ASSERT_EQUAL_HEX8(address, bus.lastWriteAddress);
    resetIoCounters(bus);
    TEST_ASSERT_TRUE(dev.probe().ok());
    TEST_ASSERT_EQUAL_HEX8(address, bus.lastReadAddress);
    TEST_ASSERT_TRUE(dev.setMux(Mux::AIN2_GND).ok());
    TEST_ASSERT_EQUAL_HEX8(address, bus.lastWriteAddress);
    uint16_t observed = 0;
    TEST_ASSERT_TRUE(dev.readRegister16(cmd::REG_CONFIG, observed).ok());
    TEST_ASSERT_EQUAL_HEX16(cmd::MUX_AIN2_GND, observed & cmd::MASK_MUX);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(2U, bus.readCalls);

    dev.unbind();
    DeviceProfile profile = makeDeviceProfile();
    profile.i2cAddress = address;
    initializeOwnerSafe(dev, bus, profile);
    TEST_ASSERT_EQUAL_HEX8(address, bus.lastReadAddress);
    TEST_ASSERT_EQUAL_HEX8(address, bus.lastWriteAddress);
    AppliedProfileSnapshot applied;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
    TEST_ASSERT_EQUAL_HEX8(address, applied.profile.i2cAddress);
  }
}

void test_unclassified_write_failures_preserve_error_health_and_uncertainty() {
  // A transport may return an unfamiliar status after bytes reached hardware.
  // Only the callback contract's explicit pre-write failures prove no effect.
  const Err errors[] = {
      Err::NOT_INITIALIZED, Err::I2C_ERROR, Err::TIMEOUT,
      Err::DEVICE_NOT_FOUND, Err::CONVERSION_NOT_READY, Err::BUSY,
      Err::IN_PROGRESS, Err::I2C_NACK_DATA, Err::I2C_TIMEOUT, Err::I2C_BUS,
      Err::OFFLINE, Err::UNSUPPORTED_OPERATION, Err::READBACK_MISMATCH,
      Err::HARDWARE_CONFIG_DIRTY, Err::CLOCK_STALLED, Err::CANCELLED,
      Err::CONFIG_UNKNOWN, Err::RESULT_NOT_AVAILABLE, Err::TOKEN_MISMATCH,
      Err::INDETERMINATE, static_cast<Err>(255U)};
  for (Err error : errors) {
    const Err expected = error == Err::IN_PROGRESS ? Err::INDETERMINATE : error;
    for (uint8_t surface = 0U; surface < 4U; ++surface) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
      resetIoCounters(bus);
      const uint32_t successesBefore = dev.totalSuccess();
      bus.writeStatus = Status::Error(error, "write effect uncertain", -711);
      bus.applyFailedWrite = true;
      Status st;
      OperationToken token;
      if (surface == 0U) {
        st = dev.setMux(Mux::AIN2_GND);
        TEST_ASSERT_EQUAL_HEX16(cmd::MUX_AIN2_GND,
                                bus.reg[cmd::REG_CONFIG] & cmd::MASK_MUX);
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mux::AIN0_GND),
                                static_cast<uint8_t>(dev.getMux()));
      } else if (surface == 1U) {
        st = dev.writeRegister16(cmd::REG_LO_THRESH, 0x1234U);
        TEST_ASSERT_EQUAL_HEX16(0x1234U, bus.reg[cmd::REG_LO_THRESH]);
      } else if (surface == 2U) {
        DeviceProfile candidate = makeDeviceProfile();
        candidate.comparator.lowThreshold = -123;
        TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, bus.nowMs,
                                               bus.nowMs + 1000U, token).inProgress());
        const PollResult poll = dev.poll(bus.nowMs, 1U);
        st = poll.status;
        TEST_ASSERT_TRUE(poll.done);
        TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
        TEST_ASSERT_EQUAL_INT16(-123, bus.reg[cmd::REG_LO_THRESH]);
      } else {
        ChannelRequest request;
        request.mux = Mux::AIN3_GND;
        TEST_ASSERT_TRUE(dev.startRead(request, bus.nowMs,
                                       bus.nowMs + 1000U, token).inProgress());
        const PollResult poll = dev.poll(bus.nowMs, 1U);
        st = poll.status;
        TEST_ASSERT_FALSE(poll.done);
        TEST_ASSERT_EQUAL_UINT8(1U, poll.instructionsUsed);
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                                static_cast<uint8_t>(poll.operationState));
        TEST_ASSERT_TRUE(dev._conversionStarted);
        TEST_ASSERT_EQUAL_HEX16(cmd::MUX_AIN3_GND,
                                bus.reg[cmd::REG_CONFIG] & cmd::MASK_MUX);
      }
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                              static_cast<uint8_t>(st.code));
      TEST_ASSERT_EQUAL_INT32(-711, st.detail);
      if (error != Err::IN_PROGRESS) {
        TEST_ASSERT_EQUAL_STRING("write effect uncertain", st.msg);
      }
      TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
      TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls);
      TEST_ASSERT_EQUAL_UINT32(successesBefore, dev.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(1U, dev.totalFailures());
      TEST_ASSERT_EQUAL_UINT32(1U, dev.consecutiveFailures());
      TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.lastErrorMs());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                              static_cast<uint8_t>(dev.lastError().code));
      TEST_ASSERT_EQUAL_INT32(-711, dev.lastError().detail);
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                              static_cast<uint8_t>(dev.state()));
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                              static_cast<uint8_t>(dev.configurationState()));
      assertDirtyDiagnostic(dev, expected, -711);
    }
  }
}

void test_write_config_recovery_replays_the_successfully_committed_profile() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.compThresholdLow = -321;
  cfg.compThresholdHigh = 654;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint16_t requested = cmd::MUX_AIN3_GND | cmd::PGA_0_512V |
      cmd::MODE_SINGLE_SHOT | cmd::DR_475SPS | cmd::COMP_MODE_WINDOW |
      cmd::COMP_POL_ACTIVE_HIGH | cmd::COMP_LAT_LATCHING | cmd::COMP_QUE_ASSERT_4;
  TEST_ASSERT_TRUE(dev.writeConfig(requested).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_EQUAL_HEX16(requested, bus.reg[cmd::REG_CONFIG] & ~cmd::MASK_OS);

  // Simulate register drift before a full recovery; successful writeConfig is
  // the desired profile even though its transport-only success was unverified.
  bus.reg[cmd::REG_CONFIG] = cmd::CONFIG_DEFAULT;
  bus.reg[cmd::REG_LO_THRESH] = 0U;
  bus.reg[cmd::REG_HI_THRESH] = 1U;
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_HEX16(requested, bus.reg[cmd::REG_CONFIG] & ~cmd::MASK_OS);
  TEST_ASSERT_EQUAL_INT16(-321, bus.reg[cmd::REG_LO_THRESH]);
  TEST_ASSERT_EQUAL_INT16(654, bus.reg[cmd::REG_HI_THRESH]);
  AppliedProfileSnapshot applied;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
  DeviceProfile expected = makeDeviceProfile();
  expected.defaultMux = Mux::AIN3_GND;
  expected.defaultGain = Gain::FSR_0_512V;
  expected.dataRate = DataRate::SPS_475;
  expected.comparator.use = ComparatorUse::THRESHOLD;
  expected.comparator.mode = ComparatorMode::WINDOW;
  expected.comparator.polarity = ComparatorPolarity::ACTIVE_HIGH;
  expected.comparator.latch = ComparatorLatch::LATCHING;
  expected.comparator.queue = ComparatorQueue::ASSERT_4;
  expected.comparator.lowThreshold = -321;
  expected.comparator.highThreshold = 654;
  assertDeviceProfilesEqual(expected, applied.profile);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_wrong_poll_facade_reports_completed_pending_job_without_consuming_result() {
  for (uint8_t operation = 0U; operation < 2U; ++operation) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    if (operation == 0U) {
      TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
    } else {
      TEST_ASSERT_TRUE(dev.startApplyConfigJob().inProgress());
    }
    const OperationToken token = dev.activeOperationToken();
    PollResult completed;
    for (uint8_t step = 0U; step < 8U; ++step) {
      completed = dev.poll(bus.nowMs, 1U);
      if (completed.done) {
        break;
      }
      bus.nowMs += dev.getConversionTimeMs();
    }
    TEST_ASSERT_TRUE(completed.done);
    TEST_ASSERT_TRUE(completed.status.ok());
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t readsBefore = bus.readCalls;
    const PollResult wrong = operation == 0U
        ? dev.pollApplyConfig(bus.nowMs, 3U)
        : dev.pollSingleShot(bus.nowMs, 3U);
    TEST_ASSERT_TRUE(wrong.done);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                            static_cast<uint8_t>(wrong.status.code));
    TEST_ASSERT_EQUAL_UINT8(0U, wrong.instructionsUsed);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::SUCCEEDED),
                            static_cast<uint8_t>(wrong.operationState));
    TEST_ASSERT_FALSE(dev.jobActive());
    assertNoIoSince(bus, writesBefore, readsBefore);
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                            static_cast<uint8_t>(dev.takeResult(token, result).code));
    assertNoIoSince(bus, writesBefore, readsBefore);
  }
}

void test_recovery_quiesces_raw_and_ambiguous_config_starts_before_profile_replay() {
  for (uint8_t cachedMode = 0U; cachedMode < 2U; ++cachedMode) {
    for (uint8_t surface = 0U; surface < 3U; ++surface) {
      FakeBus bus;
      bus.modelConversionState = true;
      bus.nowMs = 100U;
      ADS1115::ADS1115 dev;
      Config cfg = makeConfig(bus);
      cfg.mode = cachedMode == 0U ? Mode::SINGLE_SHOT : Mode::CONTINUOUS;
      cfg.dataRate = cachedMode == 0U ? DataRate::SPS_860 : DataRate::SPS_8;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      AppliedProfileSnapshot before;
      TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
      const uint16_t rawStart = cmd::OS_START | cmd::MUX_AIN1_GND |
          cmd::PGA_2_048V | cmd::MODE_SINGLE_SHOT | cmd::DR_8SPS |
          cmd::COMP_QUE_DISABLE;
      if (surface != 0U) {
        bus.writeStatus = Status::Error(Err::I2C_TIMEOUT,
                                        "CONFIG may have reached hardware", -721);
        bus.applyFailedWrite = true;
      }
      const Status write = surface == 2U ? dev.writeConfig(rawStart)
          : dev.writeRegister16(cmd::REG_CONFIG, rawStart);
      const Err expectedWrite = surface == 0U ? Err::OK : Err::I2C_TIMEOUT;
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expectedWrite),
                              static_cast<uint8_t>(write.code));
      TEST_ASSERT_TRUE(bus.modeledConversionActive);
      TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cfg.mode),
                              static_cast<uint8_t>(dev.getMode()));
      resetIoCounters(bus);
      OperationToken token;
      TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U,
                                        token).inProgress());
      assertNoIoSince(bus, 0U, 0U);
      const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
      TEST_ASSERT_TRUE(recovered.status.ok());
      TEST_ASSERT_FALSE(recovered.hardwareStateUncertain);
      TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                              static_cast<uint8_t>(dev.configurationState()));
      AppliedProfileSnapshot after;
      TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
      assertDeviceProfilesEqual(before.profile, after.profile);
      TEST_ASSERT_EQUAL_UINT32(before.generation + 1U, after.generation);
      TEST_ASSERT_EQUAL(cachedMode != 0U, bus.modeledConversionActive);
      TEST_ASSERT_GREATER_OR_EQUAL_UINT32(100U + ownerConversionTimeMs(DataRate::SPS_8),
                                         bus.nowMs);
    }
  }
}

void test_readback_rate_and_mode_drift_requires_slowest_abandon_and_idle_recovery() {
  for (uint8_t driftMode = 0U; driftMode < 2U; ++driftMode) {
    FakeBus bus;
    bus.modelConversionState = true;
    bus.nowMs = 100U;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.dataRate = DataRate::SPS_860;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.nowMs = 200U;
    OperationToken token;
    ChannelRequest request;
    TEST_ASSERT_TRUE(dev.startRead(request, bus.nowMs, 1000U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
    TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
    bus.nowMs += ownerConversionTimeMs(DataRate::SPS_860);
    // Another actor starts a slow conversion just before readiness readback.
    // In continuous mode, elapsed time alone can never establish idle.
    const uint16_t drift = cmd::MUX_AIN0_GND | cmd::PGA_2_048V |
        cmd::DR_8SPS | cmd::COMP_QUE_DISABLE |
        (driftMode == 0U ? cmd::MODE_SINGLE_SHOT | cmd::OS_START
                         : cmd::MODE_CONTINUOUS);
    applyFakeConfigWrite(bus, drift);
    PollResult poll = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_FALSE(poll.done);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                            static_cast<uint8_t>(poll.status.code));
    const uint32_t abandonMs = bus.nowMs;
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t readsBefore = bus.readCalls;
    TEST_ASSERT_FALSE(dev.poll(abandonMs, 1U).done);
    poll = dev.poll(abandonMs + ownerConversionTimeMs(DataRate::SPS_860), 1U);
    TEST_ASSERT_FALSE(poll.done);
    const uint32_t cleanupMs = ownerConversionTimeMs(DataRate::SPS_8);
    TEST_ASSERT_FALSE(dev.poll(abandonMs + cleanupMs - 1U, 1U).done);
    bus.nowMs = abandonMs + cleanupMs;
    poll = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_TRUE(poll.done);
    assertNoIoSince(bus, writesBefore, readsBefore);
    OperationResult abandoned;
    TEST_ASSERT_TRUE(dev.takeResult(token, abandoned).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                            static_cast<uint8_t>(abandoned.status.code));
    TEST_ASSERT_TRUE(abandoned.hardwareStateUncertain);
    TEST_ASSERT_FALSE(abandoned.sampleValid);
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
    updateFakeConversionState(bus);
    TEST_ASSERT_EQUAL(driftMode != 0U, bus.modeledConversionActive);
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U,
                                      token).inProgress());
    assertNoIoSince(bus, writesBefore, readsBefore);
    const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
    TEST_ASSERT_TRUE(recovered.status.ok());
    TEST_ASSERT_FALSE(bus.modeledConversionActive);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    TEST_ASSERT_EQUAL_HEX16(cmd::DR_860SPS,
                            bus.reg[cmd::REG_CONFIG] & cmd::MASK_DR);
  }
}

void test_recovery_idle_preflight_failures_never_commit_and_remain_recoverable() {
  for (uint8_t fault = 0U; fault < 4U; ++fault) {
    FakeBus bus;
    bus.modelConversionState = true;
    bus.nowMs = 100U;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    AppliedProfileSnapshot before;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
    const uint16_t continuous = cmd::MUX_AIN2_GND | cmd::PGA_2_048V |
        cmd::MODE_CONTINUOUS | cmd::DR_8SPS | cmd::COMP_QUE_DISABLE;
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, continuous).ok());
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    resetIoCounters(bus);
    const uint32_t deadlineMs = bus.nowMs + (fault == 3U ? 50U : 1000U);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, deadlineMs, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);  // Probe observes continuous.
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
    if (fault == 0U) {
      bus.failWriteOnCall = 1U;
      bus.failWriteStatus = Status::Error(Err::I2C_BUS, "idle stop uncertain", -731);
      bus.applyFailedWrite = true;
    }
    const PollResult stop = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_CONFIG, bus.lastWriteReg);
    TEST_ASSERT_EQUAL_HEX16(cmd::MODE_SINGLE_SHOT,
                            bus.lastWriteValue & (cmd::MASK_MODE | cmd::MASK_OS));
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    if (fault == 1U) {
      bus.failReadOnCall = bus.readCalls + 1U;
      bus.failReadStatus = Status::Error(Err::I2C_TIMEOUT, "idle verify failed", -732);
    } else if (fault == 2U) {
      TEST_ASSERT_FALSE(stop.done);
      const uint32_t readsBefore = bus.readCalls;
      const uint32_t writesBefore = bus.writeCalls;
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(CancelDisposition::RECONCILIATION_REQUIRED),
                              static_cast<uint8_t>(dev.cancelActiveOperation()));
      assertNoIoSince(bus, writesBefore, readsBefore);
    }
    const OperationResult failed = finishModeledOwnerOperation(dev, bus, token);
    const Err expected[] = {Err::I2C_BUS, Err::I2C_TIMEOUT, Err::CANCELLED, Err::TIMEOUT};
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected[fault]),
                            static_cast<uint8_t>(failed.status.code));
    if (fault < 2U) {
      TEST_ASSERT_EQUAL_INT32(fault == 0U ? -731 : -732, failed.status.detail);
    }
    TEST_ASSERT_TRUE(failed.hardwareStateUncertain);
    TEST_ASSERT_FALSE(failed.sampleValid);
    TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    AppliedProfileSnapshot after;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
    TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
    assertDeviceProfilesEqual(before.profile, after.profile);

    resetIoCounters(bus);
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U,
                                      token).inProgress());
    const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
    TEST_ASSERT_TRUE(recovered.status.ok());
    TEST_ASSERT_FALSE(bus.modeledConversionActive);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  }
}

void test_recovery_idle_preflight_frozen_owner_clock_cannot_publish_success() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.nowMs = 100U;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t continuous = cmd::MUX_AIN2_GND | cmd::PGA_2_048V |
      cmd::MODE_CONTINUOUS | cmd::DR_8SPS | cmd::COMP_QUE_DISABLE;
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, continuous).ok());
  resetIoCounters(bus);
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);  // Probe.
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);  // Stop after current conversion.
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);  // Arm post-callback wait.
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  for (uint16_t step = 0U; step < 1000U; ++step) {
    const PollResult waiting = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_FALSE(waiting.done);
    TEST_ASSERT_EQUAL_UINT8(0U, waiting.instructionsUsed);
  }
  assertNoIoSince(bus, writesBefore, readsBefore);
  TEST_ASSERT_TRUE(bus.modeledConversionActive);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  OperationResult unavailable;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(dev.takeResult(token, unavailable).code));
  const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
  TEST_ASSERT_TRUE(recovered.status.ok());
  TEST_ASSERT_FALSE(bus.modeledConversionActive);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_synchronous_recovery_without_clock_leaves_owner_continuation_available() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.nowMs = 0U;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint16_t continuous = cmd::MUX_AIN2_GND | cmd::PGA_2_048V |
      cmd::MODE_CONTINUOUS | cmd::DR_8SPS | cmd::COMP_QUE_DISABLE;
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, continuous).ok());
  resetIoCounters(bus);
  const Status synchronous = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(synchronous.code));
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(bus.modeledConversionActive);
  const OperationToken token = dev.activeOperationToken();
  TEST_ASSERT_TRUE(token.valid());
  OperationResult pending;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(dev.takeResult(token, pending).code));
  const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
  TEST_ASSERT_TRUE(recovered.status.ok());
  TEST_ASSERT_FALSE(bus.modeledConversionActive);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_synchronous_recovery_stalled_clock_keeps_uncertainty_until_owner_cleanup() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.nowMs = 100U;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.cooperativeYield = fakeYield;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint16_t continuous = cmd::MUX_AIN2_GND | cmd::PGA_2_048V |
      cmd::MODE_CONTINUOUS | cmd::DR_8SPS | cmd::COMP_QUE_DISABLE;
  TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, continuous).ok());
  resetIoCounters(bus);
  const Status synchronous = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CLOCK_STALLED),
                          static_cast<uint8_t>(synchronous.code));
  TEST_ASSERT_EQUAL_UINT32(100U, bus.nowMs);
  TEST_ASSERT_TRUE(dev.jobActive());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev.operationState()));
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(bus.modeledConversionActive);
  const OperationToken token = dev.activeOperationToken();
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t readsBefore = bus.readCalls;
  const OperationResult cleaned = finishModeledOwnerOperation(dev, bus, token);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CLOCK_STALLED),
                          static_cast<uint8_t>(cleaned.status.code));
  TEST_ASSERT_TRUE(cleaned.hardwareStateUncertain);
  TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
  assertNoIoSince(bus, writesBefore, readsBefore);
  OperationToken retry;
  TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, retry).inProgress());
  const OperationResult recovered = finishModeledOwnerOperation(dev, bus, retry);
  TEST_ASSERT_TRUE(recovered.status.ok());
  TEST_ASSERT_FALSE(bus.modeledConversionActive);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

void test_initialize_and_apply_quiesce_existing_continuous_conversion_before_full_profile() {
  for (uint8_t operation = 0U; operation < 3U; ++operation) {
    FakeBus bus;
    bus.modelConversionState = true;
    bus.nowMs = 100U;
    ADS1115::ADS1115 dev;
    DeviceProfile desired = makeDeviceProfile();
    desired.defaultGain = Gain::FSR_0_512V;
    desired.dataRate = DataRate::SPS_475;
    desired.mode = operation == 2U ? Mode::CONTINUOUS : Mode::SINGLE_SHOT;
    if (operation == 0U) {
      const uint16_t continuous = cmd::MUX_AIN2_GND | cmd::PGA_2_048V |
          cmd::MODE_CONTINUOUS | cmd::DR_8SPS | cmd::COMP_QUE_DISABLE;
      applyFakeConfigWrite(bus, continuous);
      TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), desired).ok());
    } else {
      Config cfg = makeConfig(bus);
      cfg.mode = Mode::CONTINUOUS;
      cfg.dataRate = DataRate::SPS_8;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    }
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    resetIoCounters(bus);
    OperationToken token;
    const Status started = operation == 0U
        ? dev.startInitialize(bus.nowMs, bus.nowMs + 1000U, token)
        : dev.startApplyProfile(desired, bus.nowMs, bus.nowMs + 1000U, token);
    TEST_ASSERT_TRUE(started.inProgress());
    assertNoIoSince(bus, 0U, 0U);
    const OperationResult result = finishModeledOwnerOperation(dev, bus, token);
    TEST_ASSERT_TRUE(result.status.ok());
    AppliedProfileSnapshot applied;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(applied).ok());
    assertDeviceProfilesEqual(desired, applied.profile);
    TEST_ASSERT_EQUAL(operation == 2U, bus.modeledConversionActive);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  }
}

void test_recovery_does_not_trust_stale_idle_immediately_after_uncertain_start() {
  for (uint8_t surface = 0U; surface < 2U; ++surface) {
    FakeBus bus;
    bus.modelConversionState = true;
    bus.nowMs = 100U;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    const uint16_t start = cmd::OS_START | cmd::MUX_AIN1_GND | cmd::PGA_2_048V |
        cmd::MODE_SINGLE_SHOT | cmd::DR_8SPS | cmd::COMP_QUE_DISABLE;
    if (surface == 0U) {
      TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, start).ok());
    } else {
      bus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "start completion uncertain", -741);
      bus.applyFailedWrite = true;
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                              static_cast<uint8_t>(dev.writeConfig(start).code));
    }
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    resetIoCounters(bus);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    // OS can still expose the pre-start idle level before a fresh conversion
    // is visible. This read cannot erase a just-recorded uncertain start.
    bus.configReadOrMask = cmd::OS_IDLE;
    const PollResult probe = dev.poll(bus.nowMs, 1U);
    TEST_ASSERT_FALSE(probe.done);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
    bus.configReadOrMask = 0U;
    const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
    TEST_ASSERT_TRUE(recovered.status.ok());
    TEST_ASSERT_FALSE(bus.modeledConversionActive);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  }
}

void test_direct_busy_readback_drift_requires_idle_recovery_before_further_conversions() {
  for (uint8_t driftMode = 0U; driftMode < 2U; ++driftMode) {
    FakeBus bus;
    bus.modelConversionState = true;
    bus.nowMs = 100U;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.dataRate = DataRate::SPS_860;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    bus.nowMs += ownerConversionTimeMs(DataRate::SPS_860);
    const uint16_t drift = cmd::MUX_AIN0_GND | cmd::PGA_2_048V |
        cmd::DR_8SPS | cmd::COMP_QUE_DISABLE |
        (driftMode == 0U ? cmd::MODE_SINGLE_SHOT | cmd::OS_START
                         : cmd::MODE_CONTINUOUS);
    applyFakeConfigWrite(bus, drift);
    const uint16_t observed = bus.reg[cmd::REG_CONFIG];
    TEST_ASSERT_EQUAL_HEX16(cmd::OS_BUSY, observed & cmd::MASK_OS);
    bool ready = true;
    const Status mismatch = dev.readConversionReady(ready);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::READBACK_MISMATCH),
                            static_cast<uint8_t>(mismatch.code));
    TEST_ASSERT_EQUAL_INT32(observed, mismatch.detail);
    TEST_ASSERT_FALSE(ready);
    TEST_ASSERT_TRUE(dev._conversionStarted);
    TEST_ASSERT_TRUE(bus.modeledConversionActive);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                            static_cast<uint8_t>(dev.configurationState()));
    assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, observed);
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t readsBefore = bus.readCalls;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                            static_cast<uint8_t>(dev.startConversion().code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                            static_cast<uint8_t>(dev.setMux(Mux::AIN1_GND).code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_UNKNOWN),
                            static_cast<uint8_t>(dev.readConversionReady(ready).code));
    TEST_ASSERT_FALSE(ready);
    assertNoIoSince(bus, writesBefore, readsBefore);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U,
                                      token).inProgress());
    assertNoIoSince(bus, writesBefore, readsBefore);
    const OperationResult recovered = finishModeledOwnerOperation(dev, bus, token);
    TEST_ASSERT_TRUE(recovered.status.ok());
    TEST_ASSERT_FALSE(bus.modeledConversionActive);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    TEST_ASSERT_EQUAL_HEX16(cmd::DR_860SPS,
                            bus.reg[cmd::REG_CONFIG] & cmd::MASK_DR);
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  }
}

// M1#1: the low word alone already proves drift when the high read fails.
void test_threshold_drift_counts_when_the_second_read_fails() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint32_t generation = dev.configurationGeneration();
  bus.reg[cmd::REG_LO_THRESH] = static_cast<uint16_t>(-123);
  resetIoCounters(bus);
  bus.failReadOnCall = 2U;
  bus.failReadStatus = Status::Error(Err::I2C_TIMEOUT, "high read", -211);

  int16_t low = 7;
  int16_t high = 8;
  const Status st = dev.getThresholds(low, high);
  TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_INT32(-211, st.detail);
  TEST_ASSERT_EQUAL_INT16(7, low);
  TEST_ASSERT_EQUAL_INT16(8, high);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_EQUAL_UINT32(generation, dev.configurationGeneration());
  assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, 0xFF85);

  OperationToken token;
  const Status refused = dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 500U, token);
  TEST_ASSERT_TRUE(refused.is(Err::CONFIG_UNKNOWN));
  assertNoIoSince(bus, 0U, 2U);

  resetIoCounters(bus);
  bus.modelConversionState = true;
  dev._config.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(dev.configurationState()));
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
}

// M1#7: observed drift must also reach the dirty diagnostic, per register.
void test_threshold_drift_sets_the_dirty_diagnostic_for_each_register() {
  const uint8_t regs[] = {cmd::REG_LO_THRESH, cmd::REG_HI_THRESH};
  const uint16_t words[] = {0xFF85U, 0x01C8U};
  for (uint8_t i = 0; i < 2U; ++i) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    AppliedProfileSnapshot before;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
    int16_t low = 0;
    int16_t high = 0;
    TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                            static_cast<uint8_t>(dev.configurationState()));

    bus.reg[regs[i]] = words[i];
    TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
    TEST_ASSERT_EQUAL_INT16(static_cast<int16_t>(words[i]), i == 0U ? low : high);
    assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, words[i]);
    SettingsSnapshot snapshot;
    TEST_ASSERT_TRUE(dev.getSettings(snapshot).ok());
    TEST_ASSERT_EQUAL_HEX8(0x48, snapshot.hardwareConfigDirtyAddress);
    TEST_ASSERT_TRUE(dev.isHardwareConfigUncertain());
    AppliedProfileSnapshot after;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                            static_cast<uint8_t>(after.state));
    TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
    assertDeviceProfilesEqual(before.profile, after.profile);
    assertDeviceProfilesEqual(before.profile, dev._desiredProfile);

    // The first evidence stays when the other register drifts later.
    bus.reg[regs[1U - i]] = words[1U - i];
    TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
    assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, words[i]);
  }
}

static void beginWithThresholds(ADS1115::ADS1115& dev, FakeBus& bus, int16_t low,
                                int16_t high, ComparatorQueue queue) {
  Config cfg = makeConfig(bus);
  cfg.compThresholdLow = low;
  cfg.compThresholdHigh = high;
  cfg.compQueue = queue;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                          static_cast<uint8_t>(dev.configurationState()));
  resetIoCounters(bus);
  bus.tracedPairs = 0U;
}

// M1#2: enabling the queue must not turn a harmless disabled pair into an invalid
// comparator setup that recover() would verify later.
void test_queue_enable_refuses_unusable_retained_thresholds() {
  const int16_t invalid[][2] = {{10, 10}, {20, 10}, {5, 0}, {-10, -20}, {-5, -10}};
  for (const auto& pair : invalid) {
    for (uint8_t path = 0; path < 2U; ++path) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      beginWithThresholds(dev, bus, pair[0], pair[1], ComparatorQueue::DISABLE);
      const uint32_t generation = dev.configurationGeneration();
      const DeviceProfile desired = dev._desiredProfile;
      const Status st = path == 0U ? dev.setComparatorQueue(ComparatorQueue::ASSERT_1)
                                   : dev.writeConfig(0x4580U);
      TEST_ASSERT_TRUE(st.is(Err::INVALID_CONFIG));
      assertNoIoSince(bus, 0U, 0U);
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorQueue::DISABLE),
                              static_cast<uint8_t>(dev.getComparatorQueue()));
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::VERIFIED),
                              static_cast<uint8_t>(dev.configurationState()));
      TEST_ASSERT_EQUAL_UINT32(generation, dev.configurationGeneration());
      assertDeviceProfilesEqual(desired, dev._desiredProfile);
      TEST_ASSERT_EQUAL_UINT8(0U, dev.consecutiveFailures());

      // Disabling stays possible with any pair.
      TEST_ASSERT_TRUE((path == 0U ? dev.setComparatorQueue(ComparatorQueue::DISABLE)
                                   : dev.writeConfig(0x4583U)).ok());
      TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    }
  }
}

void test_queue_enable_accepts_ordered_and_ready_thresholds() {
  const int16_t valid[][2] = {{0, -32768}, {32767, -1}, {-5, 5}, {9, 10}, {-20, -10},
                              {-32768, 32767}, {-1, 0}};
  for (const auto& pair : valid) {
    for (uint8_t path = 0; path < 2U; ++path) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      beginWithThresholds(dev, bus, pair[0], pair[1], ComparatorQueue::DISABLE);
      TEST_ASSERT_TRUE((path == 0U ? dev.setComparatorQueue(ComparatorQueue::ASSERT_4)
                                   : dev.writeConfig(0x4582U)).ok());
      TEST_ASSERT_EQUAL_HEX16(0x0002U, bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ComparatorQueue::ASSERT_4),
                              static_cast<uint8_t>(dev.getComparatorQueue()));
    }
  }
}

// M1#3: with the comparator running, the pair between the two writes must keep
// HI above LO. Only a pair that leaves the ready pattern may stay in it.
void test_threshold_update_order_never_exposes_an_unusable_pair() {
  struct Case { int16_t oldLow, oldHigh, low, high; };
  const Case cases[] = {
      {-100, 100, 200, 300},     {-100, 100, 100, 200},   {-100, 100, 99, 200},
      {200, 300, -100, 100},     {200, 300, 100, 200},    {200, 300, 250, 260},
      {-200, -100, 100, 200},    {-200, -100, -100, 5},   {-200, -100, 0, 1},
      {-300, -200, -400, -350},  {-32768, 32767, 1, 2},   {1, 2, -32768, 32767},
      {0, -32768, 10, 20},       {0, -32768, -200, 100},  {0, -32768, -200, -100},
      {32767, -1, 0, 20},        {32767, -1, -100, 100},  {32767, -1, -100, -50}};
  for (const Case& c : cases) {
    const bool leavesReady = c.oldLow >= 0 && c.oldHigh < 0;
    for (uint8_t failedWrite = 0; failedWrite <= 2U; ++failedWrite) {
      for (uint8_t applied = 0; applied < 2U; ++applied) {
        if (failedWrite == 0U && applied != 0U) {
          continue;
        }
        FakeBus bus;
        ADS1115::ADS1115 dev;
        beginWithThresholds(dev, bus, c.oldLow, c.oldHigh, ComparatorQueue::ASSERT_1);
        bus.failWriteOnCall = failedWrite;
        bus.applyFailedWrite = applied != 0U;
        bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "threshold", -77);
        const Status st = dev.setThresholds(c.low, c.high);
        for (uint8_t i = 0; i < bus.tracedPairs; ++i) {
          const bool ordered = bus.tracedHigh[i] > bus.tracedLow[i];
          const bool ready = bus.tracedLow[i] >= 0 && bus.tracedHigh[i] < 0;
          TEST_ASSERT_TRUE(ordered || (leavesReady && ready));
        }
        if (failedWrite == 0U) {
          TEST_ASSERT_TRUE(st.ok());
          TEST_ASSERT_EQUAL_UINT8(2U, bus.tracedPairs);
          TEST_ASSERT_EQUAL_INT16(c.low, bus.tracedLow[1]);
          TEST_ASSERT_EQUAL_INT16(c.high, bus.tracedHigh[1]);
          TEST_ASSERT_EQUAL_INT16(c.low, dev.getConfig().compThresholdLow);
          TEST_ASSERT_EQUAL_INT16(c.high, dev.getConfig().compThresholdHigh);
        } else {
          TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
          TEST_ASSERT_EQUAL_UINT32(failedWrite, bus.writeCalls);
          TEST_ASSERT_EQUAL_INT16(c.oldLow, dev.getConfig().compThresholdLow);
          TEST_ASSERT_EQUAL_INT16(c.oldHigh, dev.getConfig().compThresholdHigh);
          assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -77);
        }
      }
    }
  }
}

// M1#6: a shutdown without a verified commit must not edit the last record.
void test_untrusted_shutdown_keeps_the_last_verified_record() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.nowMs = 100U;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  AppliedProfileSnapshot before;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
  TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());

  OperationToken token;
  TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
  OperationResult result = finishModeledOwnerOperation(dev, bus, token);
  TEST_ASSERT_TRUE(result.status.ok());
  AppliedProfileSnapshot after;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
  assertDeviceProfilesEqual(before.profile, after.profile);
  TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(after.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(dev.getMode()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_1_024V),
                          static_cast<uint8_t>(dev.getGain()));

  TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
  result = finishModeledOwnerOperation(dev, bus, token);
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                          static_cast<uint8_t>(after.profile.mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_1_024V),
                          static_cast<uint8_t>(after.profile.defaultGain));
  TEST_ASSERT_EQUAL_UINT32(before.generation + 1U, after.generation);
}

// M1#4: the stalled clock is a second fault. It must not replace the first one.
void test_blocking_read_stall_keeps_the_ambiguous_start_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1U;
  bus.applyFailedWrite = true;
  bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "ambiguous start", -201);
  int16_t raw = 77;
  TEST_ASSERT_TRUE(dev.readBlocking(raw, 500U).is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_INT16(77, raw);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev.operationState()));
  assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -201);

  const OperationToken token = dev.activeOperationToken();
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs + 139U, 3U).done);
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs + 140U, 3U).done);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::FAILED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.status.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_INT32(-201, result.status.detail);
  TEST_ASSERT_TRUE(result.laterStatus.is(Err::CLOCK_STALLED));
  TEST_ASSERT_TRUE(result.hardwareStateUncertain);
  TEST_ASSERT_FALSE(result.sampleValid);
  assertNoIoSince(bus, 1U, 0U);
}

// M1#5: the same for a failed shutdown verification.
void test_shutdown_stall_keeps_the_verification_error() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  bus.failReadOnCall = 1U;
  bus.failReadStatus = Status::Error(Err::I2C_BUS, "verify", -202);
  TEST_ASSERT_TRUE(dev.shutdown().is(Err::I2C_BUS));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev.operationState()));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -202);

  const OperationToken token = dev.activeOperationToken();
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 3U).done);
  TEST_ASSERT_TRUE(dev.poll(bus.nowMs + 140U, 3U).done);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::FAILED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.status.is(Err::I2C_BUS));
  TEST_ASSERT_EQUAL_INT32(-202, result.status.detail);
  TEST_ASSERT_TRUE(result.laterStatus.is(Err::CLOCK_STALLED));
  TEST_ASSERT_TRUE(result.hardwareStateUncertain);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));
  assertDirtyDiagnostic(dev, Err::I2C_BUS, -202);
  assertNoIoSince(bus, 1U, 1U);
}

// M2#1: between the CONFIG write of a continuous profile and its readback the
// ADC may convert. Cancel and deadline must pass the quiet interval first.
void test_unverified_continuous_apply_reconciles_after_cancel_and_deadline() {
  const OperationKind kinds[] = {OperationKind::INITIALIZE, OperationKind::APPLY_PROFILE,
                                 OperationKind::RECOVER};
  const JobState pending[] = {JobState::APPLY_VERIFY_LOW_THRESHOLD,
                              JobState::APPLY_VERIFY_HIGH_THRESHOLD,
                              JobState::APPLY_WRITE_CONFIG,
                              JobState::APPLY_VERIFY_CONFIG};
  DeviceProfile continuous = makeDeviceProfile();
  continuous.mode = Mode::CONTINUOUS;
  for (const OperationKind kind : kinds) {
    for (const JobState stop : pending) {
      for (uint8_t cancel = 0; cancel < 2U; ++cancel) {
        FakeBus bus;
        ADS1115::ADS1115 dev;
        OperationToken token;
        if (kind == OperationKind::APPLY_PROFILE) {
          (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
          TEST_ASSERT_TRUE(dev.startApplyProfile(continuous, 200U, 700U, token).inProgress());
        } else {
          TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), continuous).ok());
          TEST_ASSERT_TRUE((kind == OperationKind::INITIALIZE
                                ? dev.startInitialize(200U, 700U, token)
                                : dev.startRecover(200U, 700U, token)).inProgress());
        }
        while (dev.jobState() != stop) {
          TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
        }
        const uint32_t writes = bus.writeCalls;
        const uint32_t reads = bus.readCalls;
        const Err reason = cancel != 0U ? Err::CANCELLED : Err::TIMEOUT;
        if (stop != JobState::APPLY_VERIFY_CONFIG) {
          // Before that write the ADC is still idle, so the end comes at once.
          if (cancel != 0U) {
            TEST_ASSERT_EQUAL_UINT8(
                static_cast<uint8_t>(CancelDisposition::CANCELLED_AFTER_EFFECT),
                static_cast<uint8_t>(dev.cancelActiveOperation()));
          }
          TEST_ASSERT_TRUE(dev.poll(700U, 3U).done);
          OperationResult early;
          TEST_ASSERT_TRUE(dev.takeResult(token, early).ok());
          TEST_ASSERT_TRUE(early.status.is(reason));
          TEST_ASSERT_TRUE(early.hardwareStateUncertain);
          assertDirtyDiagnostic(dev, reason, 0);
          assertNoIoSince(bus, writes, reads);
          TEST_ASSERT_EQUAL_HEX16(cmd::MODE_SINGLE_SHOT,
                                  bus.reg[cmd::REG_CONFIG] & cmd::MASK_MODE);
          continue;
        }
        if (cancel != 0U) {
          TEST_ASSERT_EQUAL_UINT8(
              static_cast<uint8_t>(CancelDisposition::RECONCILIATION_REQUIRED),
              static_cast<uint8_t>(dev.cancelActiveOperation()));
        } else {
          const PollResult late = dev.poll(700U, 3U);
          TEST_ASSERT_FALSE(late.done);
          TEST_ASSERT_TRUE(late.status.is(Err::TIMEOUT));
        }
        OperationResult result;
        TEST_ASSERT_TRUE(dev.takeResult(token, result).is(Err::RESULT_NOT_AVAILABLE));
        assertDirtyDiagnostic(dev, reason, 0);
        TEST_ASSERT_FALSE(dev.poll(710U, 3U).done);
        TEST_ASSERT_FALSE(dev.poll(849U, 3U).done);
        TEST_ASSERT_TRUE(dev.poll(850U, 3U).done);
        TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
        TEST_ASSERT_TRUE(result.status.is(reason));
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<uint8_t>(cancel != 0U ? OperationState::CANCELLED
                                              : OperationState::TIMED_OUT),
            static_cast<uint8_t>(result.state));
        TEST_ASSERT_TRUE(result.hardwareStateUncertain);
        TEST_ASSERT_FALSE(result.sampleValid);
        assertNoIoSince(bus, writes, reads);

        // Waiting cannot stop a continuous ADC, so ordinary use stays closed.
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                                static_cast<uint8_t>(dev.configurationState()));
        TEST_ASSERT_TRUE(dev.startRecover(900U, 1900U, token).inProgress());
        TEST_ASSERT_FALSE(dev.poll(900U, 2U).done);
        TEST_ASSERT_EQUAL_UINT32(writes + 1U, bus.writeCalls);
        TEST_ASSERT_EQUAL_HEX16(cmd::MODE_SINGLE_SHOT,
                                bus.lastWriteValue & cmd::MASK_MODE);
      }
    }
  }
}

// M2#2: CONFIG read back as converting after an ordinary apply of idle settings.
void test_apply_readback_that_shows_conversion_blocks_a_direct_start() {
  struct Case { uint16_t xorMask; bool converting; };
  const Case cases[] = {{cmd::MASK_MODE, true},
                        {static_cast<uint16_t>(cmd::MASK_OS | cmd::MASK_DR), true},
                        {cmd::MASK_DR, false}};
  for (const Case& c : cases) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
    resetIoCounters(bus);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startApplyProfile(makeDeviceProfile(), 200U, 1200U, token).inProgress());
    bus.configReadXorMask = c.xorMask;
    TEST_ASSERT_FALSE(dev.poll(200U, 3U).done);
    const PollResult failed = dev.poll(200U, 3U);
    TEST_ASSERT_TRUE(failed.done);
    TEST_ASSERT_TRUE(failed.status.is(Err::READBACK_MISMATCH));
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::FAILED),
                            static_cast<uint8_t>(result.state));
    bus.configReadXorMask = 0;
    resetIoCounters(bus);
    if (c.converting) {
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
      assertNoIoSince(bus, 0U, 0U);
    }
    TEST_ASSERT_TRUE(dev.startApplyProfile(makeDeviceProfile(), 300U, 1300U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(300U, 3U).done);
    if (!c.converting) {
      assertNoIoSince(bus, 2U, 1U);
      TEST_ASSERT_TRUE(dev.poll(300U, 3U).done);
      continue;
    }
    // Probe, stop, 140 ms quiet, then the profile.
    assertNoIoSince(bus, 1U, 1U);
    TEST_ASSERT_EQUAL_UINT8(cmd::REG_CONFIG, bus.lastWriteReg);
    TEST_ASSERT_EQUAL_HEX16(cmd::MODE_SINGLE_SHOT, bus.lastWriteValue & cmd::MASK_MODE);
    TEST_ASSERT_FALSE(dev.poll(301U, 3U).done);
    TEST_ASSERT_FALSE(dev.poll(440U, 3U).done);
    assertNoIoSince(bus, 1U, 1U);
    TEST_ASSERT_FALSE(dev.poll(441U, 3U).done);
    TEST_ASSERT_FALSE(dev.poll(441U, 3U).done);
    TEST_ASSERT_TRUE(dev.poll(441U, 3U).done);
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.ok());
    TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  }
}

// A failed final read carries no CONFIG word, so it proves no conversion.
void test_apply_readback_transport_failure_is_no_conversion_evidence() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
  resetIoCounters(bus);
  bus.failReadOnCall = 3U;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startApplyProfile(makeDeviceProfile(), 200U, 1200U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(200U, 3U).done);
  TEST_ASSERT_TRUE(dev.poll(200U, 3U).status.is(Err::I2C_ERROR));
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  assertNoIoSince(bus, 3U, 3U);
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startApplyProfile(makeDeviceProfile(), 300U, 1300U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(300U, 3U).done);
  assertNoIoSince(bus, 2U, 1U);
}

// M1#10: Wire result 2 does not prove the address phase.
void test_example_wire_result_two_is_a_general_error() {
  const Err expected[] = {Err::OK, Err::INVALID_PARAM, Err::I2C_ERROR, Err::I2C_NACK_DATA,
                          Err::I2C_BUS, Err::I2C_TIMEOUT, Err::I2C_ERROR};
  const uint8_t data[] = {cmd::REG_CONFIG, 0x05U, 0x83U};
  for (uint8_t code = 0; code < 7U; ++code) {
    TwoWire wire;
    wire._endResult = code;
    const Status st = transport::wireWrite(0x48, data, sizeof(data), 10U, &wire);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected[code]),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(code, st.detail);
  }
}

// Old uncertainty alone is no effect of the new job: it may end at once.
void test_recover_before_its_first_write_ends_without_a_quiet_interval() {
  for (uint8_t cancel = 0; cancel < 2U; ++cancel) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, 0x0583U).ok());
    resetIoCounters(bus);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRecover(200U, 700U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
    if (cancel != 0U) {
      TEST_ASSERT_EQUAL_UINT8(
          static_cast<uint8_t>(CancelDisposition::CANCELLED_BEFORE_EFFECT),
          static_cast<uint8_t>(dev.cancelActiveOperation()));
    } else {
      TEST_ASSERT_TRUE(dev.poll(700U, 1U).done);
    }
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.is(cancel != 0U ? Err::CANCELLED : Err::TIMEOUT));
    TEST_ASSERT_TRUE(result.hardwareStateUncertain);
    assertNoIoSince(bus, 0U, 1U);
  }
}

// Fleet driver rules v1, group "deadline" (D01). Zero budget polls only, so the
// time limit is all that can end the job. Vector 11 has no 32-bit answer.
void test_vectors_deadline_counts_from_the_start() {
  struct Poll { uint32_t nowMs; bool expired; };
  struct Vector { uint32_t startMs; uint32_t limitMs; uint8_t count; Poll polls[6]; };
  const Vector vectors[] = {
      {1000U, 500U, 4, {{1000U, false}, {1499U, false}, {1500U, true}, {1501U, true}}},
      {4294967096U, 500U, 6, {{4294967096U, false}, {4294967295U, false}, {0U, false},
                              {299U, false}, {300U, true}, {5000U, true}}},
      {4294966796U, 500U, 3, {{4294967295U, false}, {0U, true}, {1U, true}}},
      {0U, 1U, 2, {{0U, false}, {1U, true}}},
      {7U, 100U, 2, {{106U, false}, {107U, true}}},
      {1000U, 500U, 1, {{2142721000U, true}}},
      {1000U, 500U, 1, {{2151361000U, true}}},
      {1000U, 500U, 1, {{2147485148U, true}}},
      {1000U, 500U, 1, {{4294081000U, true}}},
      {1000U, 500U, 1, {{4294908295U, true}}},
      {1000U, 500U, 5, {{1500U, true}, {2151361500U, true}, {4294081500U, true},
                        {1000U, true}, {1499U, true}}},
      {4294962296U, 60000U, 2, {{4294963296U, false}, {2151356000U, true}}},
      {1000U, 500U, 4, {{991U, false}, {1000U, false}, {1499U, false}, {1500U, true}}},
      {5U, 20U, 4, {{4294967292U, false}, {5U, false}, {24U, false}, {25U, true}}},
      {100000U, 500U, 3, {{40000U, false}, {100499U, false}, {100500U, true}}}};
  for (const Vector& v : vectors) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startInitialize(v.startMs, v.startMs + v.limitMs, token).inProgress());
    for (uint8_t i = 0; i < v.count; ++i) {
      // Once expired, even a poll with a budget must not start new work.
      const PollResult poll = dev.poll(v.polls[i].nowMs, v.polls[i].expired ? 3U : 0U);
      TEST_ASSERT_EQUAL(v.polls[i].expired, poll.done);
      TEST_ASSERT_TRUE(poll.status.is(v.polls[i].expired ? Err::TIMEOUT : Err::IN_PROGRESS));
    }
    assertNoIoSince(bus, 0U, 0U);
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.is(Err::TIMEOUT));
    TEST_ASSERT_TRUE(result.laterStatus.ok());
  }
}

// Group "absolute_deadline" (D01).
void test_vectors_absolute_deadline_becomes_a_limit() {
  struct Vector { uint32_t nowMs; uint32_t deadlineMs; bool maySend; uint32_t limitMs; };
  const Vector vectors[] = {
      {1000U, 1500U, true, 500U},           {4294967096U, 300U, true, 500U},
      {4294967295U, 0U, true, 1U},          {1000U, 1000U, false, 0U},
      {1000U, 999U, false, 0U},             {0U, 2147483647U, true, 2147483647U},
      {0U, 2147483648U, false, 0U},         {5U, 2147483652U, true, 2147483647U},
      {5U, 2147483653U, false, 0U},         {4294967286U, 4294967285U, false, 0U}};
  for (const Vector& v : vectors) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    OperationToken token;
    token.value = 9U;
    const Status st = dev.startInitialize(v.nowMs, v.deadlineMs, token);
    TEST_ASSERT_TRUE(st.is(v.maySend ? Err::IN_PROGRESS : Err::INVALID_PARAM));
    TEST_ASSERT_EQUAL(v.maySend, token.valid());
    if (v.maySend) {
      TEST_ASSERT_FALSE(dev.poll(v.nowMs + v.limitMs - 1U, 0U).done);
      TEST_ASSERT_TRUE(dev.poll(v.nowMs + v.limitMs, 0U).done);
    }
    assertNoIoSince(bus, 0U, 0U);
  }
}

// Group "job_end" (D06): the first failure owns the result, the first later one
// stands beside it.
void test_vectors_job_end_keeps_first_and_first_later_error() {
  enum Event : uint8_t { NONE, LIMIT, CANCEL };
  struct Case { bool transferFails; Event first; Event second; Err status; Err later; };
  const Case cases[] = {
      {true, NONE, NONE, Err::I2C_TIMEOUT, Err::OK},
      {true, LIMIT, NONE, Err::I2C_TIMEOUT, Err::TIMEOUT},
      {true, CANCEL, NONE, Err::I2C_TIMEOUT, Err::CANCELLED},
      {true, LIMIT, CANCEL, Err::I2C_TIMEOUT, Err::TIMEOUT},
      {true, CANCEL, LIMIT, Err::I2C_TIMEOUT, Err::CANCELLED},
      {false, LIMIT, NONE, Err::TIMEOUT, Err::OK},
      {false, LIMIT, CANCEL, Err::TIMEOUT, Err::CANCELLED},
      {false, CANCEL, CANCEL, Err::CANCELLED, Err::OK},
      {false, CANCEL, LIMIT, Err::CANCELLED, Err::TIMEOUT}};
  for (const Case& c : cases) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
    resetIoCounters(bus);
    bus.failWriteOnCall = c.transferFails ? 1U : 0U;
    bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "start", -5);
    // The quiet interval ends at 340 ms. A limit of 100 ms falls into it.
    const bool late = c.first == LIMIT || c.second == LIMIT;
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 200U, late ? 300U : 900U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
    const Event events[] = {c.first, c.second};
    for (const Event event : events) {
      if (event == LIMIT) {
        TEST_ASSERT_FALSE(dev.poll(300U, 1U).done);
      } else if (event == CANCEL) {
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<uint8_t>(CancelDisposition::RECONCILIATION_REQUIRED),
            static_cast<uint8_t>(dev.cancelActiveOperation()));
      }
    }
    const uint32_t armMs = late ? 300U : 200U;
    TEST_ASSERT_FALSE(dev.poll(armMs, 1U).done);
    TEST_ASSERT_TRUE(dev.poll(armMs + 140U, 1U).done);
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.status),
                            static_cast<uint8_t>(result.status.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.later),
                            static_cast<uint8_t>(result.laterStatus.code));
    assertNoIoSince(bus, 1U, 0U);

    // The next operation starts without the old note.
    TEST_ASSERT_TRUE(dev.startRecover(1000U, 2000U, token).inProgress());
    (void)dev.cancelActiveOperation();
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.laterStatus.ok());
  }

  // job_end-06: done in time, taken after the limit.
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(0U, 100U, token).inProgress());
  while (!dev.poll(0U, 3U).done) {
  }
  TEST_ASSERT_TRUE(dev.poll(5000U, 3U).status.ok());
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_TRUE(result.laterStatus.ok());
}

// Group "wait" (D02) with the slowest period of each rate, TI SBAS444E 5.5:
// nominal rate minus 10 percent.
void test_vectors_wait_covers_clock_steps_plus_one() {
  struct Vector { DataRate rate; uint32_t step1, step10, step16, step100; };
  const Vector vectors[] = {{DataRate::SPS_8, 140U, 150U, 160U, 300U},
                            {DataRate::SPS_16, 71U, 80U, 96U, 200U},
                            {DataRate::SPS_32, 36U, 50U, 64U, 200U},
                            {DataRate::SPS_64, 19U, 30U, 48U, 200U},
                            {DataRate::SPS_128, 10U, 20U, 32U, 200U},
                            {DataRate::SPS_250, 6U, 20U, 32U, 200U},
                            {DataRate::SPS_475, 4U, 20U, 32U, 200U},
                            {DataRate::SPS_860, 3U, 20U, 32U, 200U}};
  for (const Vector& v : vectors) {
    const uint32_t steps[] = {1U, 10U, 16U, 100U};
    const uint32_t waits[] = {v.step1, v.step10, v.step16, v.step100};
    for (uint8_t i = 0; i < 4U; ++i) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      DriverConfig cfg = makeDriverConfig(bus);
      cfg.clockStepMs = steps[i];
      DeviceProfile profile = makeDeviceProfile();
      profile.dataRate = v.rate;
      TEST_ASSERT_TRUE(dev.bind(cfg, profile).ok());
      TEST_ASSERT_EQUAL_UINT32(waits[i], dev.getConversionTimeMs());
      // wait_anchor: the start transfer runs from 4294967200 to 4294967290.
      const uint32_t startMs = 4294967200U;
      const uint32_t anchorMs = 4294967290U;
      OperationToken token;
      TEST_ASSERT_TRUE(dev.startInitialize(startMs, startMs + 1000U, token).inProgress());
      while (!dev.poll(startMs, 3U).done) {
      }
      OperationResult result;
      TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
      TEST_ASSERT_TRUE(result.status.ok());

      resetIoCounters(bus);
      TEST_ASSERT_TRUE(
          dev.startRead(ChannelRequest{}, startMs, startMs + 5000U, token).inProgress());
      TEST_ASSERT_FALSE(dev.poll(startMs, 3U).done);
      TEST_ASSERT_FALSE(dev.poll(anchorMs, 3U).done);
      TEST_ASSERT_FALSE(dev.poll(startMs, 3U).done);
      TEST_ASSERT_FALSE(dev.poll(anchorMs + waits[i] - 1U, 3U).done);
      assertNoIoSince(bus, 1U, 0U);
      TEST_ASSERT_TRUE(dev.poll(anchorMs + waits[i], 3U).done);
      TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
      TEST_ASSERT_TRUE(result.sampleValid);
    }
  }
}

void test_clock_step_is_validated_and_reaches_every_quiet_interval() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  const uint32_t refused[] = {0U, 101U, UINT32_MAX};
  for (const uint32_t step : refused) {
    DriverConfig cfg = makeDriverConfig(bus);
    cfg.clockStepMs = step;
    TEST_ASSERT_TRUE(dev.bind(cfg, makeDeviceProfile()).is(Err::INVALID_CONFIG));
    Config compat = makeConfig(bus);
    compat.clockStepMs = step;
    TEST_ASSERT_TRUE(dev.begin(compat).is(Err::INVALID_CONFIG));
    TEST_ASSERT_FALSE(dev.isBound());
  }
  assertNoIoSince(bus, 0U, 0U);

  DriverConfig cfg = makeDriverConfig(bus);
  cfg.clockStepMs = 10U;
  bus.reg[cmd::REG_CONFIG] = 0x0583U;
  TEST_ASSERT_TRUE(dev.bind(cfg, makeDeviceProfile()).ok());
  OperationToken token;
  // Idle preflight: probe, stop, then 150 instead of 140 ms.
  TEST_ASSERT_TRUE(dev.startInitialize(0U, 5000U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(0U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(10U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(0U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(150U, 3U).done);
  assertNoIoSince(bus, 1U, 1U);
  while (!dev.poll(160U, 3U).done) {
  }
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.status.ok());

  // Abandoned read.
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 200U, 5000U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
  (void)dev.cancelActiveOperation();
  TEST_ASSERT_FALSE(dev.poll(210U, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(350U, 1U).done);
  TEST_ASSERT_TRUE(dev.poll(360U, 1U).done);
}

void fakeYieldAdvance16Ms(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  if ((++bus->yieldCalls % 3U) == 0U) {
    bus->nowMs += 16U;
  }
}

// The internal limits of the synchronous calls must leave room for coarse steps.
void test_synchronous_calls_finish_with_a_coarse_clock() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.nowMs = 1600U;
  applyFakeConfigWrite(bus, 0x0403U);
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.clockStepMs = 16U;
  cfg.i2cTimeoutMs = 1U;
  cfg.cooperativeYield = fakeYieldAdvance16Ms;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  int16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readBlocking(raw, 200U).ok());
  TEST_ASSERT_TRUE(dev.setMode(Mode::CONTINUOUS).ok());
  TEST_ASSERT_TRUE(dev.shutdown().ok());
  TEST_ASSERT_TRUE(dev.recover().ok());
}

void fakeYieldAdvance100Ms(void* user) {
  static_cast<FakeBus*>(user)->nowMs += 100U;
}

// The largest step with the shortest transfer time leaves no hidden reserve.
void test_synchronous_calls_finish_with_the_largest_clock_step() {
  FakeBus bus;
  bus.modelConversionState = true;
  bus.nowMs = 0U;
  applyFakeConfigWrite(bus, 0x0403U);
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.clockStepMs = 100U;
  cfg.i2cTimeoutMs = 1U;
  cfg.cooperativeYield = fakeYieldAdvance100Ms;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.setMode(Mode::CONTINUOUS).ok());
  TEST_ASSERT_TRUE(dev.shutdown().ok());
  TEST_ASSERT_TRUE(dev.recover().ok());

  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
  const OperationToken token = dev.activeOperationToken();
  while (!dev.poll(bus.nowMs, 1U).done) {
    bus.nowMs += 100U;
  }
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.status.ok());

  // The longest transfer time must not overflow the limit of the staged read.
  cfg.i2cTimeoutMs = static_cast<uint32_t>(INT32_MAX);
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startSingleShot().inProgress());
}

// A frozen clock is reported after as many polls as the step allows.
void test_stalled_clock_count_follows_the_clock_step() {
  for (uint8_t call = 0; call < 3U; ++call) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.clockStepMs = 2U;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    int16_t raw = 0;
    if (call != 0U) {
      TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());
      TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
    }
    const Status stalled = call == 0U   ? dev.readBlocking(raw, 200U)
                           : call == 1U ? dev.shutdown()
                                        : dev.recover();
    TEST_ASSERT_TRUE(stalled.is(Err::CLOCK_STALLED));
    TEST_ASSERT_EQUAL_INT32(200000, stalled.detail);
  }
}

// A quiet interval that is over stays over, however late the next poll comes.
void test_quiet_waits_end_after_a_gap_past_the_half_range() {
  const uint32_t gaps[] = {140U, 2147483648U, 2151360000U, 4294907295U};
  for (const uint32_t gap : gaps) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 200U, 900U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
    (void)dev.cancelActiveOperation();
    TEST_ASSERT_FALSE(dev.poll(201U, 1U).done);
    TEST_ASSERT_TRUE(dev.poll(201U + gap, 1U).done);
  }
}

// Direct readiness: an older clock reading must not end the wait.
void test_direct_wait_ignores_an_older_reading() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  bus.nowMs = 5U;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bool ready = true;
  const uint32_t tooEarly[] = {0U, 4294967290U, 5U, 14U};
  for (const uint32_t nowMs : tooEarly) {
    bus.nowMs = nowMs;
    TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
    TEST_ASSERT_FALSE(ready);
  }
  assertNoIoSince(bus, 1U, 0U);
  bus.nowMs = 15U;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);

  // The same for the settling time carried over a change in continuous mode.
  FakeBus running;
  running.nowMs = 1000U;
  ADS1115::ADS1115 continuous;
  Config cfg = makeConfig(running);
  cfg.mode = Mode::CONTINUOUS;
  cfg.dataRate = DataRate::SPS_8;
  TEST_ASSERT_TRUE(continuous.begin(cfg).ok());
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  running.nowMs = 990U;
  TEST_ASSERT_TRUE(continuous.setDataRate(DataRate::SPS_860).ok());
  running.nowMs = 985U;
  TEST_ASSERT_TRUE(continuous.setMux(Mux::AIN1_GND).ok());
  running.nowMs = 985U + 142U;
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  running.nowMs = 985U + 143U;
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
}

// Group "sample" ids 02 and 03 (D09): after a failed read only the chip decides.
void test_vectors_sample_ready_again_only_from_the_chip() {
  for (uint8_t clock = 0; clock < 2U; ++clock) {
    for (uint8_t busy = 0; busy < 3U; ++busy) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      Config cfg = makeConfig(bus);
      cfg.nowMs = clock != 0U ? fakeNowMs : nullptr;
      const uint32_t startMs = bus.nowMs;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      bus.reg[cmd::REG_CONVERSION] = 0x0123U;
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
      bus.nowMs += 10U;
      TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
      bool ready = false;
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_TRUE(ready);
      resetIoCounters(bus);
      bus.failReadOnCall = 1U;
      int16_t raw = 55;
      TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::I2C_ERROR));
      TEST_ASSERT_EQUAL_INT16(55, raw);
      SettingsSnapshot snapshot;
      TEST_ASSERT_TRUE(dev.getSettings(snapshot).ok());
      TEST_ASSERT_FALSE(snapshot.conversionReady);
      if (busy != 0U) {
        bus.configReadXorMask = cmd::MASK_OS;
        TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
        TEST_ASSERT_EQUAL_UINT32(2U, bus.readCalls);
        // Busy proves a running conversion again: no second start, and the limit
        // of 10 + 140 ms from the first start ends the wait.
        TEST_ASSERT_TRUE(dev.startConversion(Mux::AIN1_GND).is(Err::BUSY));
        assertNoIoSince(bus, 0U, 2U);
        bus.nowMs = startMs + 149U;
        TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
        TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
        bus.nowMs = startMs + 150U;
        const Status stuck = busy == 1U || clock == 0U ? dev.service(bus.nowMs)
                                                       : dev.readConversionReady(ready);
        TEST_ASSERT_TRUE(stuck.is(Err::TIMEOUT));
        assertDirtyDiagnostic(dev, Err::TIMEOUT, 0x4583);
        TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
        TEST_ASSERT_EQUAL_UINT32(0U, bus.writeCalls);
        bus.configReadXorMask = 0U;
        OperationToken token;
        TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
        while (!dev.poll(bus.nowMs, 1U).done) {
          bus.nowMs += 10U;
        }
        OperationResult result;
        TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
        TEST_ASSERT_TRUE(result.status.ok());
        TEST_ASSERT_TRUE(dev.startConversion().inProgress());
        continue;
      }
      TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
      TEST_ASSERT_EQUAL_INT16(0x0123, raw);
      TEST_ASSERT_EQUAL_UINT32(3U, bus.readCalls);
      TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
      TEST_ASSERT_EQUAL_UINT32(3U, bus.readCalls);
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    }
  }
}

void test_failed_read_allows_a_new_start_and_a_new_continuous_wait() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 10U;
  bool ready = false;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  resetIoCounters(bus);
  bus.failReadOnCall = 1U;
  int16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());

  FakeBus running;
  ADS1115::ADS1115 continuous;
  Config cfg = makeConfig(running);
  cfg.mode = Mode::CONTINUOUS;
  TEST_ASSERT_TRUE(continuous.begin(cfg).ok());
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  running.nowMs += 20U;
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  resetIoCounters(running);
  running.failReadOnCall = 1U;
  TEST_ASSERT_TRUE(continuous.readLatestRaw(raw).is(Err::I2C_ERROR));
  running.nowMs += 9U;
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  running.nowMs += 1U;
  TEST_ASSERT_TRUE(continuous.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);

  // Without a clock hook the new interval starts at the next service time.
  FakeBus silent;
  ADS1115::ADS1115 clockless;
  cfg = makeConfig(silent);
  cfg.mode = Mode::CONTINUOUS;
  cfg.nowMs = nullptr;
  TEST_ASSERT_TRUE(clockless.begin(cfg).ok());
  TEST_ASSERT_TRUE(clockless.service(1000U).ok());
  TEST_ASSERT_TRUE(clockless.service(1020U).ok());
  TEST_ASSERT_TRUE(clockless.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  resetIoCounters(silent);
  silent.failReadOnCall = 1U;
  TEST_ASSERT_TRUE(clockless.readLatestRaw(raw).is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(clockless.service(1021U).ok());
  TEST_ASSERT_TRUE(clockless.service(1030U).ok());
  TEST_ASSERT_TRUE(clockless.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(clockless.service(1031U).ok());
  TEST_ASSERT_TRUE(clockless.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
}

// D10, sample id 06: a device that stays busy ends the direct wait.
void test_direct_wait_for_a_stuck_busy_device_ends_with_timeout() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.configReadXorMask = cmd::MASK_OS;
  bus.nowMs += 149U;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  bus.nowMs += 1U;
  int16_t raw = 5;
  const Status st = dev.readRaw(raw);
  TEST_ASSERT_TRUE(st.is(Err::TIMEOUT));
  TEST_ASSERT_EQUAL_HEX32(0x4583, st.detail);
  TEST_ASSERT_EQUAL_INT16(5, raw);
  assertDirtyDiagnostic(dev, Err::TIMEOUT, 0x4583);
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  assertNoIoSince(bus, 0U, 0U);
  dev._config.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
}

// The limit also covers coarse clock steps.
void test_direct_busy_limit_follows_the_clock_step() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.clockStepMs = 10U;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.configReadXorMask = cmd::MASK_OS;
  bus.nowMs += 160U;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  bus.nowMs += 10U;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).is(Err::TIMEOUT));
  TEST_ASSERT_FALSE(ready);
}

// D11, group "unknown_effect" id 06: the application reports a chip restart.
void test_invalidate_device_state_blocks_use_until_recovery() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.invalidateDeviceState().is(Err::NOT_INITIALIZED));
  DeviceProfile profile = makeDeviceProfile();
  profile.defaultGain = Gain::FSR_0_512V;
  (void)initializeOwnerSafe(dev, bus, profile);
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  TEST_ASSERT_TRUE(dev.service(200U).ok());
  TEST_ASSERT_TRUE(dev.service(210U).ok());
  bool ready = false;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);

  // The chip restarts with its reset values.
  bus.reg[cmd::REG_CONFIG] = cmd::CONFIG_DEFAULT;
  resetIoCounters(bus);
  const uint32_t successes = dev.totalSuccess();
  const uint32_t generation = dev.configurationGeneration();
  TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
  assertNoIoSince(bus, 0U, 0U);
  TEST_ASSERT_EQUAL_UINT32(successes, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(generation, dev.configurationGeneration());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConfigurationState::UNKNOWN),
                          static_cast<uint8_t>(dev.configurationState()));
  assertDirtyDiagnostic(dev, Err::CONFIG_UNKNOWN, 0);
  int16_t raw = 3;
  float volts = 4.0f;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_TRUE(dev.readVoltage(volts).is(Err::CONFIG_UNKNOWN));
  TEST_ASSERT_FALSE(dev.startRead(ChannelRequest{}, 300U, 900U, token).inProgress());
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  TEST_ASSERT_EQUAL_INT16(3, raw);
  assertNoIoSince(bus, 0U, 0U);

  // Recovery stops the chip and waits, then writes the wanted settings again.
  TEST_ASSERT_TRUE(dev.startRecover(300U, 1300U, token).inProgress());
  TEST_ASSERT_TRUE(dev.invalidateDeviceState().is(Err::BUSY));
  TEST_ASSERT_FALSE(dev.poll(300U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(301U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(440U, 3U).done);
  assertNoIoSince(bus, 1U, 1U);
  while (!dev.poll(441U, 3U).done) {
  }
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_EQUAL_HEX16(0x4983U, bus.lastWriteValue);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 500U, 900U, token).inProgress());
}

// D21: a refused call changes nothing but its documented outputs.
void test_refused_calls_leave_the_whole_driver_state_unchanged() {
  unsigned char before[sizeof(ADS1115::ADS1115)];
  enum Setup : uint8_t { UNBOUND, BOUND, CONVERTING, JOB, RESULT, UNKNOWN_STATE, SETUPS };
  for (uint8_t setup = 0; setup < SETUPS; ++setup) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    OperationToken token;
    if (setup == BOUND) {
      TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    } else if (setup != UNBOUND) {
      TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    }
    if (setup == CONVERTING) {
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    } else if (setup == JOB || setup == RESULT) {
      // A value waits, so a refused read could wrongly drop it.
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      bus.nowMs += 10U;
      bool ready = false;
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_TRUE(ready);
      TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 100U, token).inProgress());
      while (setup == RESULT && !dev.poll(bus.nowMs, 3U).done) {
      }
    } else if (setup == UNKNOWN_STATE) {
      TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
    }
    resetIoCounters(bus);
    std::memcpy(before, static_cast<const void*>(&dev), sizeof(before));

    int refused = 0;
    const auto check = [&](const Status& st) {
      if (st.ok() || st.inProgress()) {
        return;
      }
      refused++;
      TEST_ASSERT_EQUAL_MEMORY(before, static_cast<const void*>(&dev), sizeof(before));
    };
    Config badConfig = makeConfig(bus);
    badConfig.i2cAddress = 0x4CU;
    DeviceProfile badProfile = makeDeviceProfile();
    badProfile.i2cAddress = 0x47U;
    ChannelRequest badRequest;
    badRequest.mux = static_cast<Mux>(8);
    OperationToken out;
    OperationResult result;
    result.sampleValid = true;
    int16_t low = 11;
    int16_t high = 12;
    uint16_t word = 13;
    float volts = 14.0f;
    check(dev.begin(badConfig));
    check(dev.bind(DriverConfig{}, makeDeviceProfile()));
    check(dev.bind(makeDriverConfig(bus), badProfile));
    check(dev.startInitialize(5U, 5U, out));
    TEST_ASSERT_FALSE(out.valid());
    check(dev.startApplyProfile(badProfile, 5U, 105U, out));
    check(dev.startRecover(5U, 4U, out));
    check(dev.startRead(badRequest, 5U, 105U, out));
    check(dev.startShutdown(5U, 5U, out));
    OperationToken wrong;
    wrong.value = 777U;
    check(dev.takeResult(wrong, result));
    check(dev.setMux(static_cast<Mux>(8)));
    check(dev.setGain(static_cast<Gain>(6)));
    check(dev.setDataRate(static_cast<DataRate>(8)));
    check(dev.setMode(static_cast<Mode>(2)));
    check(dev.setThresholds(5, 5));
    AlertResponse alert;
    check(dev.readAlertResponse(alert));
    check(dev.setComparatorMode(static_cast<ComparatorMode>(2)));
    check(dev.setComparatorPolarity(static_cast<ComparatorPolarity>(2)));
    check(dev.setComparatorLatch(static_cast<ComparatorLatch>(2)));
    check(dev.setComparatorQueue(static_cast<ComparatorQueue>(4)));
    check(dev.startConversion(static_cast<Mux>(8)));
    check(dev.readRegister16(4U, word));
    check(dev.writeRegister16(0U, 1U));
    check(dev.readBlocking(low, 0U));
    check(dev.readBlockingVoltage(volts, 0U));
    TEST_ASSERT_TRUE(refused >= 23);
    if (setup == UNBOUND || setup == JOB) {
      check(dev.probe());
      check(dev.invalidateDeviceState());
      check(dev.shutdown());
      check(dev.getThresholds(low, high));
      check(dev.writeConfig(0x0583U));
      check(dev.readRaw(low));
      check(dev.readLatestRaw(low));
      check(dev.readVoltage(volts));
      bool ready = true;
      check(dev.readConversionReady(ready));
      TEST_ASSERT_FALSE(ready);
      check(dev.enableConversionReadyPin());
      check(dev.startSingleShot());
      check(dev.startApplyConfigJob());
      TEST_ASSERT_TRUE(refused >= 35);
    }
    TEST_ASSERT_EQUAL_INT16(11, low);
    TEST_ASSERT_EQUAL_INT16(12, high);
    TEST_ASSERT_EQUAL_UINT16(13U, word);
    TEST_ASSERT_TRUE(volts == 14.0f);
    TEST_ASSERT_TRUE(result.sampleValid);
    assertNoIoSince(bus, 0U, 0U);
  }
}

// Literal copy of TI SBAS444E. tools/check_driver_tables.py finds a constant
// that has no row here.
void test_command_table_matches_the_data_sheet() {
  struct Row { const char* name; uint16_t value; uint16_t literal; const char* place; };
#define CONSTANT(name, literal, place) {#name, cmd::name, literal, "SBAS444E " place}
  const Row rows[] = {
      CONSTANT(REG_CONVERSION, 0x00U, "8.1.1 Table 8-1"),
      CONSTANT(REG_CONFIG, 0x01U, "8.1.1 Table 8-1"),
      CONSTANT(REG_LO_THRESH, 0x02U, "8.1.1 Table 8-1"),
      CONSTANT(REG_HI_THRESH, 0x03U, "8.1.1 Table 8-1"),
      CONSTANT(GENERAL_CALL_ADDRESS, 0x00U, "7.5.1.2"),
      CONSTANT(GENERAL_CALL_RESET, 0x06U, "7.5.1.2"),
      CONSTANT(ALERT_RESPONSE_ADDRESS, 0x0CU, "7.3.9 and Figure 7-11"),
      CONSTANT(CONVERSION_DEFAULT, 0x0000U, "8.1.2"),
      CONSTANT(CONFIG_DEFAULT, 0x8583U, "8.1.3"),
      CONSTANT(LO_THRESH_DEFAULT, 0x8000U, "8.1.4"),
      CONSTANT(HI_THRESH_DEFAULT, 0x7FFFU, "8.1.4"),
      CONSTANT(MASK_CONVERSION, 0xFFFFU, "8.1.2 Table 8-2"),
      CONSTANT(MASK_LO_THRESH, 0xFFFFU, "8.1.4 Table 8-5"),
      CONSTANT(MASK_HI_THRESH, 0xFFFFU, "8.1.4 Table 8-5"),
      CONSTANT(MASK_OS, 0x8000U, "Table 8-3 bits 15"),
      CONSTANT(MASK_MUX, 0x7000U, "Table 8-3 bits 14:12"),
      CONSTANT(MASK_PGA, 0x0E00U, "Table 8-3 bits 11:9"),
      CONSTANT(MASK_MODE, 0x0100U, "Table 8-3 bits 8"),
      CONSTANT(MASK_DR, 0x00E0U, "Table 8-3 bits 7:5"),
      CONSTANT(MASK_COMP_MODE, 0x0010U, "Table 8-3 bits 4"),
      CONSTANT(MASK_COMP_POL, 0x0008U, "Table 8-3 bits 3"),
      CONSTANT(MASK_COMP_LAT, 0x0004U, "Table 8-3 bits 2"),
      CONSTANT(MASK_COMP_QUE, 0x0003U, "Table 8-3 bits 1:0"),
      CONSTANT(BIT_OS, 15U, "Table 8-3 bits 15"),
      CONSTANT(BIT_MUX, 12U, "Table 8-3 bits 14:12"),
      CONSTANT(BIT_PGA, 9U, "Table 8-3 bits 11:9"),
      CONSTANT(BIT_MODE, 8U, "Table 8-3 bits 8"),
      CONSTANT(BIT_DR, 5U, "Table 8-3 bits 7:5"),
      CONSTANT(BIT_COMP_MODE, 4U, "Table 8-3 bits 4"),
      CONSTANT(BIT_COMP_POL, 3U, "Table 8-3 bits 3"),
      CONSTANT(BIT_COMP_LAT, 2U, "Table 8-3 bits 2"),
      CONSTANT(BIT_COMP_QUE, 0U, "Table 8-3 bits 1:0"),
      CONSTANT(OS_BUSY, 0x0000U, "Table 8-3 bits 15"),
      CONSTANT(OS_IDLE, 0x8000U, "Table 8-3 bits 15"),
      CONSTANT(OS_START, 0x8000U, "Table 8-3 bits 15"),
      CONSTANT(MUX_AIN0_AIN1, 0x0000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN0_AIN3, 0x1000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN1_AIN3, 0x2000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN2_AIN3, 0x3000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN0_GND, 0x4000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN1_GND, 0x5000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN2_GND, 0x6000U, "Table 8-3 bits 14:12"),
      CONSTANT(MUX_AIN3_GND, 0x7000U, "Table 8-3 bits 14:12"),
      CONSTANT(PGA_6_144V, 0x0000U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_4_096V, 0x0200U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_2_048V, 0x0400U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_1_024V, 0x0600U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_0_512V, 0x0800U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_0_256V, 0x0A00U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_0_256V_ALT1, 0x0C00U, "Table 8-3 bits 11:9"),
      CONSTANT(PGA_0_256V_ALT2, 0x0E00U, "Table 8-3 bits 11:9"),
      CONSTANT(MODE_CONTINUOUS, 0x0000U, "Table 8-3 bits 8"),
      CONSTANT(MODE_SINGLE_SHOT, 0x0100U, "Table 8-3 bits 8"),
      CONSTANT(DR_8SPS, 0x0000U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_16SPS, 0x0020U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_32SPS, 0x0040U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_64SPS, 0x0060U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_128SPS, 0x0080U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_250SPS, 0x00A0U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_475SPS, 0x00C0U, "Table 8-3 bits 7:5"),
      CONSTANT(DR_860SPS, 0x00E0U, "Table 8-3 bits 7:5"),
      CONSTANT(COMP_MODE_TRADITIONAL, 0x0000U, "Table 8-3 bits 4"),
      CONSTANT(COMP_MODE_WINDOW, 0x0010U, "Table 8-3 bits 4"),
      CONSTANT(COMP_POL_ACTIVE_LOW, 0x0000U, "Table 8-3 bits 3"),
      CONSTANT(COMP_POL_ACTIVE_HIGH, 0x0008U, "Table 8-3 bits 3"),
      CONSTANT(COMP_LAT_NON_LATCHING, 0x0000U, "Table 8-3 bits 2"),
      CONSTANT(COMP_LAT_LATCHING, 0x0004U, "Table 8-3 bits 2"),
      CONSTANT(COMP_QUE_ASSERT_1, 0x0000U, "Table 8-3 bits 1:0"),
      CONSTANT(COMP_QUE_ASSERT_2, 0x0001U, "Table 8-3 bits 1:0"),
      CONSTANT(COMP_QUE_ASSERT_4, 0x0002U, "Table 8-3 bits 1:0"),
      CONSTANT(COMP_QUE_DISABLE, 0x0003U, "Table 8-3 bits 1:0")
  };
#undef CONSTANT
  for (const Row& row : rows) {
    TEST_ASSERT_EQUAL_HEX16_MESSAGE(row.literal, row.value, row.name);
    TEST_ASSERT_NOT_NULL(row.place);
  }
}

// Every documented value of each field is accepted, the next one is refused.
void test_every_field_value_reaches_config_and_the_next_one_is_refused() {
  const uint16_t idle = 0x4583U;  // AIN0-GND, 2.048 V, single shot, 128 SPS, comparator off
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.compThresholdLow = -5;
  cfg.compThresholdHigh = 5;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  struct Field { uint8_t values; uint8_t shift; uint16_t mask; Status (*set)(ADS1115::ADS1115&, uint8_t); };
  const Field fields[] = {
      {8U, 12U, 0x7000U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setMux(static_cast<Mux>(v)); }},
      {6U, 9U, 0x0E00U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setGain(static_cast<Gain>(v)); }},
      {8U, 5U, 0x00E0U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setDataRate(static_cast<DataRate>(v)); }},
      {2U, 4U, 0x0010U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setComparatorMode(static_cast<ComparatorMode>(v)); }},
      {2U, 3U, 0x0008U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setComparatorPolarity(static_cast<ComparatorPolarity>(v)); }},
      {2U, 2U, 0x0004U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setComparatorLatch(static_cast<ComparatorLatch>(v)); }},
      {4U, 0U, 0x0003U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setComparatorQueue(static_cast<ComparatorQueue>(v)); }},
      {2U, 8U, 0x0100U, [](ADS1115::ADS1115& d, uint8_t v) { return d.setMode(static_cast<Mode>(v)); }}};
  for (const Field& field : fields) {
    // The mode field ends in single shot, so it needs no wait before the next one.
    for (uint8_t value = 0; value < field.values; ++value) {
      TEST_ASSERT_TRUE(field.set(dev, value).ok());
      TEST_ASSERT_EQUAL_HEX16((idle & ~field.mask) | (value << field.shift), bus.lastWriteValue);
    }
    const uint32_t writes = bus.writeCalls;
    TEST_ASSERT_TRUE(field.set(dev, field.values).is(Err::INVALID_PARAM));
    TEST_ASSERT_TRUE(field.set(dev, 255U).is(Err::INVALID_PARAM));
    TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
    if (field.mask != 0x0100U) {
      TEST_ASSERT_TRUE(field.set(dev, static_cast<uint8_t>((idle & field.mask) >> field.shift)).ok());
    }
  }

  const uint8_t addresses[] = {0x47U, 0x48U, 0x4BU, 0x4CU};
  for (const uint8_t address : addresses) {
    DeviceProfile profile = makeDeviceProfile();
    profile.i2cAddress = address;
    TEST_ASSERT_EQUAL(address == 0x48U || address == 0x4BU, validateDeviceProfile(profile).ok());
  }
}

static void assertTrust(const ADS1115::ADS1115& dev, ConfigurationState expected) {
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                          static_cast<uint8_t>(dev.configurationState()));
}

// Polls once with budget 0 and once with budget 1 until the operation ends, and
// collects the states that waited for a transfer.
static uint32_t pollZeroThenOne(ADS1115::ADS1115& dev, FakeBus& bus, uint32_t& nowMs) {
  uint32_t seen = 0;
  for (uint16_t step = 0; step < 400U; ++step) {
    const uint32_t writes = bus.writeCalls;
    const uint32_t reads = bus.readCalls;
    const PollResult silent = dev.poll(nowMs, 0U);
    TEST_ASSERT_FALSE(silent.done);
    TEST_ASSERT_EQUAL_UINT8(0U, silent.instructionsUsed);
    assertNoIoSince(bus, writes, reads);
    const uint32_t state = static_cast<uint32_t>(dev.jobState());
    const PollResult one = dev.poll(nowMs, 1U);
    const uint32_t transfers = bus.writeCalls + bus.readCalls - writes - reads;
    TEST_ASSERT_EQUAL_UINT32(one.instructionsUsed, transfers);
    TEST_ASSERT_TRUE(transfers <= 1U);
    if (transfers == 1U) {
      seen |= 1UL << state;
    } else {
      nowMs++;
    }
    if (one.done) {
      TEST_ASSERT_TRUE(one.status.ok());
      OperationResult result;
      TEST_ASSERT_TRUE(dev.takeResult(one.token, result).ok());
      return seen;
    }
  }
  TEST_FAIL_MESSAGE("operation did not end");
  return 0;
}

// M2#7 (D14): every state that can transfer stays silent without a budget.
void test_zero_budget_is_silent_at_all_eleven_transfer_states() {
  FakeBus bus;
  bus.reg[cmd::REG_CONFIG] = 0x0583U;  // chip converts, so the idle stop is needed
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
  uint32_t nowMs = 100U;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(nowMs, nowMs + 5000U, token).inProgress());
  uint32_t seen = pollZeroThenOne(dev, bus, nowMs);
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, nowMs, nowMs + 5000U, token).inProgress());
  seen |= pollZeroThenOne(dev, bus, nowMs);
  TEST_ASSERT_TRUE(dev.startShutdown(nowMs, nowMs + 5000U, token).inProgress());
  seen |= pollZeroThenOne(dev, bus, nowMs);
  const JobState transferStates[] = {
      JobState::PROBE_CONFIG,               JobState::SHUTDOWN_WRITE_CONFIG,
      JobState::APPLY_WRITE_LOW_THRESHOLD,  JobState::APPLY_WRITE_HIGH_THRESHOLD,
      JobState::APPLY_WRITE_CONFIG,         JobState::APPLY_VERIFY_LOW_THRESHOLD,
      JobState::APPLY_VERIFY_HIGH_THRESHOLD, JobState::APPLY_VERIFY_CONFIG,
      JobState::SINGLE_SHOT_WRITE_CONFIG,   JobState::SINGLE_SHOT_POLL_READY,
      JobState::SINGLE_SHOT_READ_CONVERSION};
  uint32_t expected = 0;
  for (const JobState state : transferStates) {
    expected |= 1UL << static_cast<uint32_t>(state);
  }
  TEST_ASSERT_EQUAL_HEX32(expected, seen);
}

// D14: never more transfers than asked for, and never more than three.
void test_poll_never_exceeds_the_transfer_budget() {
  const uint8_t budgets[] = {0U, 1U, 2U, 3U, 4U, 255U};
  for (const uint8_t budget : budgets) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startInitialize(0U, 1000U, token).inProgress());
    const PollResult poll = dev.poll(0U, budget);
    const uint32_t expected = budget < 3U ? budget : 3U;
    TEST_ASSERT_EQUAL_UINT32(expected, bus.writeCalls + bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(expected, poll.instructionsUsed);
  }
}

// M2#8: counters stop at their maximum.
void test_health_counters_saturate() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  uint16_t word = 0;
  dev._totalSuccess = UINT32_MAX - 1U;
  TEST_ASSERT_TRUE(dev.readConfig(word).ok());
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev.totalSuccess());
  TEST_ASSERT_TRUE(dev.readConfig(word).ok());
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev.totalSuccess());

  bus.readStatus = Status::Error(Err::I2C_BUS, "bus", -1);
  dev._totalFailures = UINT32_MAX - 1U;
  dev._consecutiveFailures = 254U;
  for (uint8_t i = 0; i < 2U; ++i) {
    TEST_ASSERT_TRUE(dev.readConfig(word).is(Err::I2C_BUS));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(255U, dev.consecutiveFailures());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                            static_cast<uint8_t>(dev.state()));
  }
  bus.readStatus = Status::Ok();
  TEST_ASSERT_TRUE(dev.readConfig(word).ok());
  TEST_ASSERT_EQUAL_UINT8(0U, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, dev.totalFailures());
}

// M2#8 and group "health" ids 01 and 02 (D12): OFFLINE is a label. Refusals and
// probes neither count nor clear.
void test_vectors_health_counts_only_transfers() {
  enum Event : uint8_t { FAIL, TIMEOUT, GOOD, LIBRARY_REFUSES, ADAPTER_CONFIG, ADAPTER_PARAM,
                         ADAPTER_REFUSES_WRITE, PROBE_FAILS, PROBE_GOOD };
  struct Step { Event event; uint8_t failures; bool offline; };
  const Step steps[] = {
      {FAIL, 1U, false}, {FAIL, 2U, false}, {FAIL, 3U, false}, {FAIL, 4U, false},
      {GOOD, 0U, false}, {FAIL, 1U, false}, {FAIL, 2U, false}, {FAIL, 3U, false},
      {FAIL, 4U, false}, {TIMEOUT, 5U, true}, {FAIL, 6U, true}, {GOOD, 0U, false},
      {FAIL, 1U, false}, {FAIL, 2U, false}, {FAIL, 3U, false}, {FAIL, 4U, false},
      {LIBRARY_REFUSES, 4U, false}, {ADAPTER_CONFIG, 4U, false}, {ADAPTER_PARAM, 4U, false},
      {ADAPTER_REFUSES_WRITE, 4U, false}, {PROBE_FAILS, 4U, false}, {PROBE_GOOD, 4U, false},
      {FAIL, 5U, true}};
  FakeBus bus;
  ADS1115::ADS1115 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 5U;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  for (const Step& step : steps) {
    bus.nowMs += 7U;
    resetIoCounters(bus);
    const uint32_t good = dev.totalSuccess();
    const uint32_t bad = dev.totalFailures();
    const uint32_t lastOk = dev.lastOkMs();
    const uint32_t lastError = dev.lastErrorMs();
    const Err lastCode = dev.lastError().code;
    uint16_t word = 0;
    bool counts = false;
    bool sends = true;
    switch (step.event) {
      case FAIL:
      case TIMEOUT:
        bus.readStatus = Status::Error(step.event == FAIL ? Err::I2C_ERROR : Err::I2C_TIMEOUT,
                                       "transfer", -9);
        TEST_ASSERT_FALSE(dev.readConfig(word).ok());
        counts = true;
        break;
      case GOOD:
        TEST_ASSERT_TRUE(dev.readConfig(word).ok());
        counts = true;
        break;
      case LIBRARY_REFUSES:
        TEST_ASSERT_TRUE(dev.readRegister16(4U, word).is(Err::INVALID_PARAM));
        sends = false;
        break;
      case ADAPTER_CONFIG:
        bus.readStatus = Status::Error(Err::INVALID_CONFIG, "adapter", -10);
        TEST_ASSERT_TRUE(dev.readConfig(word).is(Err::INVALID_CONFIG));
        break;
      case ADAPTER_PARAM:
        bus.readStatus = Status::Error(Err::INVALID_PARAM, "adapter", -11);
        TEST_ASSERT_TRUE(dev.readConfig(word).is(Err::INVALID_PARAM));
        break;
      case ADAPTER_REFUSES_WRITE:
        for (uint8_t i = 0; i < 2U; ++i) {
          const Err code = i == 0U ? Err::INVALID_CONFIG : Err::INVALID_PARAM;
          bus.writeStatus = Status::Error(code, "adapter", -12);
          const Status st = dev.setGain(Gain::FSR_1_024V);
          TEST_ASSERT_TRUE(st.is(code));
          TEST_ASSERT_EQUAL_INT32(-12, st.detail);
        }
        TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
        break;
      case PROBE_FAILS:
        bus.readStatus = Status::Error(Err::I2C_NACK_ADDR, "probe", -13);
        TEST_ASSERT_TRUE(dev.probe().is(Err::DEVICE_NOT_FOUND));
        break;
      case PROBE_GOOD:
        TEST_ASSERT_TRUE(dev.probe().ok());
        break;
    }
    TEST_ASSERT_EQUAL(sends, bus.readCalls + bus.writeCalls != 0U);
    TEST_ASSERT_EQUAL_UINT8(step.failures, dev.consecutiveFailures());
    TEST_ASSERT_EQUAL(step.offline, dev.state() == DriverState::OFFLINE);
    if (!counts) {
      TEST_ASSERT_EQUAL_UINT32(good, dev.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(bad, dev.totalFailures());
      TEST_ASSERT_EQUAL_UINT32(lastOk, dev.lastOkMs());
      TEST_ASSERT_EQUAL_UINT32(lastError, dev.lastErrorMs());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(lastCode),
                              static_cast<uint8_t>(dev.lastError().code));
    }
  }
}

// M2#9: a direct setter gives up VERIFIED until a verified replay.
void test_typed_setters_drop_trust_until_a_verified_replay() {
  for (uint8_t call = 0; call < 3U; ++call) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    AppliedProfileSnapshot before;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
    const Status st = call == 0U   ? dev.setGain(Gain::FSR_1_024V)
                      : call == 1U ? dev.setThresholds(-10, 20)
                                   : dev.writeConfig(0x5583U);
    TEST_ASSERT_TRUE(st.ok());
    AppliedProfileSnapshot after;
    TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
    assertTrust(dev, ConfigurationState::UNKNOWN);
    TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
    assertDeviceProfilesEqual(before.profile, after.profile);
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    resetIoCounters(bus);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 100U, token)
                         .is(Err::CONFIG_UNKNOWN));
    assertNoIoSince(bus, 0U, 0U);
    TEST_ASSERT_TRUE(dev.recover().ok());
    assertTrust(dev, ConfigurationState::VERIFIED);
    TEST_ASSERT_TRUE(
        dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 100U, token).inProgress());
  }
}

// M2#9: probe() observes only.
void test_probe_changes_neither_trust_nor_dirty_state() {
  unsigned char before[sizeof(ADS1115::ADS1115)];
  for (uint8_t dirty = 0; dirty < 2U; ++dirty) {
    for (uint8_t fails = 0; fails < 2U; ++fails) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
      if (dirty != 0U) {
        TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_HI_THRESH, 0x1111U).ok());
      }
      bus.readStatus = fails != 0U ? Status::Error(Err::I2C_TIMEOUT, "probe", -4) : Status::Ok();
      std::memcpy(before, static_cast<const void*>(&dev), sizeof(before));
      TEST_ASSERT_EQUAL(fails == 0U, dev.probe().ok());
      TEST_ASSERT_EQUAL_MEMORY(before, static_cast<const void*>(&dev), sizeof(before));
    }
  }
}

// M2#10: a proven NACK of the first write leaves the verified state as it was.
void test_first_write_nack_keeps_trust() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
  AppliedProfileSnapshot before;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
  resetIoCounters(bus);
  bus.failWriteOnCall = 1U;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "nack", -31);
  DeviceProfile candidate = makeDeviceProfile();
  candidate.defaultGain = Gain::FSR_4_096V;
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200U, 900U, token).inProgress());
  TEST_ASSERT_TRUE(dev.poll(200U, 3U).done);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.status.is(Err::I2C_NACK_ADDR));
  TEST_ASSERT_EQUAL_INT32(-31, result.status.detail);
  TEST_ASSERT_FALSE(result.hardwareStateUncertain);
  TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  AppliedProfileSnapshot after;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
  assertTrust(dev, ConfigurationState::VERIFIED);
  TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
  assertDeviceProfilesEqual(before.profile, after.profile);
  assertNoIoSince(bus, 1U, 0U);
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 300U, 900U, token).inProgress());
}

// M2#10: the limit after one, two and three good writes of an apply. Both
// threshold readbacks come before the third one.
void test_apply_deadline_after_each_write_leaves_unknown_state() {
  for (uint8_t good = 1; good <= 3U; ++good) {
    const uint8_t reads = good == 3U ? 2U : 0U;
    FakeBus bus;
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
    const uint32_t generation = dev.configurationGeneration();
    resetIoCounters(bus);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startApplyProfile(makeDeviceProfile(), 200U, 300U, token).inProgress());
    for (uint8_t i = 0; i < good + reads; ++i) {
      TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
    }
    const PollResult late = dev.poll(300U, 3U);
    TEST_ASSERT_TRUE(late.done);
    TEST_ASSERT_TRUE(late.status.is(Err::TIMEOUT));
    assertNoIoSince(bus, good, reads);
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::TIMED_OUT),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_TRUE(result.hardwareStateUncertain);
    assertTrust(dev, ConfigurationState::UNKNOWN);
    assertDirtyDiagnostic(dev, Err::TIMEOUT, 0);
    TEST_ASSERT_EQUAL_UINT32(generation, dev.configurationGeneration());
  }
}

// M2#11: a continuous profile that was written but not verified.
void test_failed_verification_of_a_continuous_apply_needs_an_idle_preflight() {
  for (uint8_t read = 1; read <= 3U; ++read) {
    for (uint8_t mismatch = 0; mismatch < 2U; ++mismatch) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
      AppliedProfileSnapshot before;
      TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
      DeviceProfile candidate = makeDeviceProfile();
      candidate.mode = Mode::CONTINUOUS;
      resetIoCounters(bus);
      const uint8_t regs[] = {cmd::REG_LO_THRESH, cmd::REG_HI_THRESH, cmd::REG_CONFIG};
      if (mismatch != 0U) {
        bus.readXorMask[regs[read - 1U]] = 0x0020U;
      } else {
        bus.failReadOnCall = read;
        bus.failReadStatus = Status::Error(Err::I2C_BUS, "verify", -41);
      }
      OperationToken token;
      TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200U, 900U, token).inProgress());
      while (!dev.poll(200U, 1U).done) {
      }
      assertNoIoSince(bus, read == 3U ? 3U : 2U, read);
      OperationResult result;
      TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
      TEST_ASSERT_TRUE(result.status.is(mismatch != 0U ? Err::READBACK_MISMATCH : Err::I2C_BUS));
      TEST_ASSERT_FALSE(result.sampleValid);
      TEST_ASSERT_TRUE(result.hardwareStateUncertain);
      assertDirtyDiagnostic(dev, result.status.code, result.status.detail);
      AppliedProfileSnapshot after;
      TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
      TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
      assertDeviceProfilesEqual(before.profile, after.profile);

      resetIoCounters(bus);
      if (read < 3U) {
        // The continuous CONFIG was never sent, so the ADC is still idle.
        TEST_ASSERT_EQUAL_HEX16(0xC583U, bus.reg[cmd::REG_CONFIG]);
        TEST_ASSERT_TRUE(dev.startRecover(300U, 1300U, token).inProgress());
        while (!dev.poll(300U, 3U).done) {
        }
        assertNoIoSince(bus, 3U, 4U);
        continue;
      }
      // Even a chip that now looks idle is stopped and given its 140 ms.
      bus.reg[cmd::REG_CONFIG] = 0x8583U;
      TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
      TEST_ASSERT_TRUE(dev.startRecover(300U, 1300U, token).inProgress());
      TEST_ASSERT_FALSE(dev.poll(300U, 3U).done);
      TEST_ASSERT_FALSE(dev.poll(301U, 3U).done);
      TEST_ASSERT_FALSE(dev.poll(440U, 3U).done);
      assertNoIoSince(bus, 1U, 1U);
      while (!dev.poll(441U, 3U).done) {
      }
      TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
      TEST_ASSERT_TRUE(result.status.ok());
    }
  }
}

// M2#12: each wait on its own over the 32-bit wrap: armed at 0xFFFFFFFA, polled
// before the wrap, one tick early and in time.
static void assertWaitAcrossWrap(ADS1115::ADS1115& dev, FakeBus& bus, uint32_t waitMs) {
  const uint32_t armMs = 0xFFFFFFFAU;
  const uint32_t writes = bus.writeCalls;
  const uint32_t reads = bus.readCalls;
  TEST_ASSERT_FALSE(dev.poll(armMs, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(armMs + 1U, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(armMs + waitMs - 1U, 1U).done);
  assertNoIoSince(bus, writes, reads);
  const PollResult due = dev.poll(armMs + waitMs, 1U);
  TEST_ASSERT_TRUE(due.done || bus.readCalls == reads + 1U);
}

void test_every_wait_works_across_the_clock_wrap() {
  const uint32_t startMs = 0xFFFFFF00U;
  const uint32_t deadlineMs = startMs + 5000U;
  OperationToken token;
  {
    FakeBus bus;  // conversion wait of a read
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile(), startMs - 1000U);
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, startMs, deadlineMs, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    assertWaitAcrossWrap(dev, bus, 10U);
  }
  {
    FakeBus bus;  // readiness retry of a read
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile(), startMs - 1000U);
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, startMs, deadlineMs, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    bus.configReadXorMask = cmd::MASK_OS;
    TEST_ASSERT_FALSE(dev.poll(0xFFFFFFFAU, 1U).done);
    const uint32_t reads = bus.readCalls;
    TEST_ASSERT_FALSE(dev.poll(0xFFFFFFFBU, 1U).done);
    TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
    TEST_ASSERT_FALSE(dev.poll(0xFFFFFFFCU, 1U).done);
    TEST_ASSERT_EQUAL_UINT32(reads + 1U, bus.readCalls);
    TEST_ASSERT_FALSE(dev.poll(0xFFFFFFFFU, 1U).done);
    TEST_ASSERT_EQUAL_UINT32(reads + 2U, bus.readCalls);
    TEST_ASSERT_FALSE(dev.poll(0U, 1U).done);
    TEST_ASSERT_EQUAL_UINT32(reads + 2U, bus.readCalls);
    TEST_ASSERT_FALSE(dev.poll(1U, 1U).done);
    TEST_ASSERT_EQUAL_UINT32(reads + 3U, bus.readCalls);
  }
  {
    FakeBus bus;  // quiet interval after a cancel
    ADS1115::ADS1115 dev;
    (void)initializeOwnerSafe(dev, bus, makeDeviceProfile(), startMs - 1000U);
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, startMs, deadlineMs, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    (void)dev.cancelActiveOperation();
    assertWaitAcrossWrap(dev, bus, 140U);
  }
  for (uint8_t busyRetry = 0; busyRetry < 2U; ++busyRetry) {
    FakeBus bus;  // idle preflight, and its retry of 18 ms while OS stays busy
    bus.reg[cmd::REG_CONFIG] = 0x0483U;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    TEST_ASSERT_TRUE(dev.startInitialize(startMs, deadlineMs, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    if (busyRetry != 0U) {
      bus.configReadXorMask = cmd::MASK_OS;
      TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
      TEST_ASSERT_FALSE(dev.poll(startMs + 140U, 1U).done);
    }
    assertWaitAcrossWrap(dev, bus, busyRetry != 0U ? 18U : 140U);
  }
  {
    FakeBus bus;  // shutdown of a verified continuous profile, own rate
    ADS1115::ADS1115 dev;
    DeviceProfile profile = makeDeviceProfile();
    profile.mode = Mode::CONTINUOUS;
    (void)initializeOwnerSafe(dev, bus, profile, startMs - 1000U);
    TEST_ASSERT_TRUE(dev.startShutdown(startMs, deadlineMs, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(startMs, 1U).done);
    assertWaitAcrossWrap(dev, bus, 10U);
  }
}

// M2#12: token, generation (both commit paths) and sample sequence skip zero.
void test_identities_skip_zero_at_rollover() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
  dev._nextOperationToken = UINT32_MAX;
  dev._configGeneration = UINT32_MAX;
  dev._sampleSequence = UINT32_MAX;
  OperationToken token;
  uint32_t nowMs = 1000U;
  for (uint8_t pass = 0; pass < 2U; ++pass) {
    dev._configGeneration = UINT32_MAX;
    TEST_ASSERT_TRUE((pass == 0U ? dev.startRead(ChannelRequest{}, nowMs, nowMs + 900U, token)
                                 : dev.startApplyProfile(makeDeviceProfile(), nowMs, nowMs + 900U,
                                                         token)).inProgress());
    TEST_ASSERT_EQUAL_UINT32(pass == 0U ? UINT32_MAX : 1U, token.value);
    while (!dev.poll(nowMs, 3U).done) {
      nowMs++;
    }
    TEST_ASSERT_EQUAL_UINT32(1U, dev.configurationGeneration());
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(OperationToken{}, result).is(Err::TOKEN_MISMATCH));
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.ok());
    if (pass == 0U) {
      TEST_ASSERT_EQUAL_UINT32(1U, result.sample.sequence);
      TEST_ASSERT_EQUAL_UINT32(1U, result.sample.configGeneration);
    }
    TEST_ASSERT_TRUE(dev.takeResult(token, result).is(Err::RESULT_NOT_AVAILABLE));
  }
}

// M2#13: a chip found converting at initialize, by either bit alone.
void test_initialize_stops_a_converting_chip_first() {
  struct Case { uint16_t config; bool preflight; };
  const Case cases[] = {{0x0583U, true}, {0x8483U, true}, {0x0483U, true}, {0x8583U, false}};
  for (const Case& c : cases) {
    FakeBus bus;
    bus.reg[cmd::REG_CONFIG] = c.config;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), makeDeviceProfile()).ok());
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startInitialize(0U, 1000U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(0U, 2U).done);
    assertNoIoSince(bus, 1U, 1U);
    if (!c.preflight) {
      TEST_ASSERT_EQUAL_UINT8(cmd::REG_LO_THRESH, bus.lastWriteReg);
      continue;
    }
    TEST_ASSERT_EQUAL_UINT8(cmd::REG_CONFIG, bus.lastWriteReg);
    TEST_ASSERT_EQUAL_HEX16(0x4583U, bus.lastWriteValue);  // single shot, no start
    TEST_ASSERT_FALSE(dev.poll(5U, 3U).done);
    TEST_ASSERT_FALSE(dev.poll(144U, 3U).done);
    assertNoIoSince(bus, 1U, 1U);
    TEST_ASSERT_FALSE(dev.poll(145U, 1U).done);
    assertNoIoSince(bus, 1U, 2U);
    TEST_ASSERT_FALSE(dev.poll(145U, 1U).done);
    TEST_ASSERT_EQUAL_UINT8(cmd::REG_LO_THRESH, bus.lastWriteReg);
  }
}

// M2#14: an address change needs a new bind.
void test_apply_refuses_another_legal_address() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
  AppliedProfileSnapshot before;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(before).ok());
  resetIoCounters(bus);
  DeviceProfile candidate = makeDeviceProfile();
  candidate.i2cAddress = 0x49U;
  OperationToken token;
  token.value = 55U;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200U, 900U, token).is(Err::INVALID_PARAM));
  TEST_ASSERT_FALSE(token.valid());
  candidate.i2cAddress = 0x4CU;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200U, 900U, token).is(Err::INVALID_CONFIG));
  TEST_ASSERT_FALSE(dev.jobActive());
  TEST_ASSERT_FALSE(dev.terminalResultAvailable());
  AppliedProfileSnapshot after;
  TEST_ASSERT_TRUE(dev.getAppliedProfile(after).ok());
  assertDeviceProfilesEqual(before.profile, after.profile);
  assertDeviceProfilesEqual(before.profile, dev._desiredProfile);
  TEST_ASSERT_EQUAL_UINT32(before.generation, after.generation);
  assertTrust(dev, ConfigurationState::VERIFIED);
  assertNoIoSince(bus, 0U, 0U);
  candidate.i2cAddress = 0x48U;
  TEST_ASSERT_TRUE(dev.startApplyProfile(candidate, 200U, 900U, token).inProgress());
}

// M2#15: purpose, queue, order and sign bits on their own.
void test_comparator_profile_matrix() {
  struct Case { uint8_t use; ComparatorQueue queue; int16_t low; int16_t high; bool valid; };
  const ComparatorQueue on = ComparatorQueue::ASSERT_1;
  const ComparatorQueue off = ComparatorQueue::DISABLE;
  const Case cases[] = {
      {0U, off, -32768, 32767, true}, {0U, off, 10, 10, true},     {0U, on, -5, 5, false},
      {0U, ComparatorQueue::ASSERT_4, -5, 5, false},
      {1U, on, -5, 5, true},          {1U, on, -10, -5, true},     {1U, on, 9, 10, true},
      {1U, off, -5, 5, false},        {1U, on, 5, 5, false},       {1U, on, 5, -5, false},
      {1U, on, 0, -32768, false},     {1U, on, -5, -10, false},    {1U, on, 20, 10, false},
      {2U, on, 0, -32768, true},      {2U, on, 32767, -1, true},   {2U, off, 0, -32768, false},
      {2U, on, -1, -32768, false},    {2U, on, 0, 0, false},       {2U, on, 0, 32767, false},
      {3U, on, -5, 5, false},         {255U, off, -5, 5, false}};
  for (const Case& c : cases) {
    ComparatorProfile profile;
    profile.use = static_cast<ComparatorUse>(c.use);
    profile.queue = c.queue;
    profile.lowThreshold = c.low;
    profile.highThreshold = c.high;
    TEST_ASSERT_TRUE(
        validateComparatorProfile(profile).is(c.valid ? Err::OK : Err::INVALID_CONFIG));
  }
}

// M2#15: refused direct thresholds change nothing. The valid controls keep the
// ready pattern apart from ordered pairs.
void test_set_thresholds_refuses_unordered_pairs() {
  unsigned char before[sizeof(ADS1115::ADS1115)];
  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  resetIoCounters(bus);
  std::memcpy(before, static_cast<const void*>(&dev), sizeof(before));
  const int16_t refused[][2] = {{0, 0}, {5, 5}, {5, 4}, {-4, -5}, {0, -1}, {0, -32768},
                                {32767, -32768}, {-32768, -32768}, {32767, 32767}};
  for (const auto& pair : refused) {
    TEST_ASSERT_TRUE(dev.setThresholds(pair[0], pair[1]).is(Err::INVALID_PARAM));
    TEST_ASSERT_EQUAL_MEMORY(before, static_cast<const void*>(&dev), sizeof(before));
  }
  assertNoIoSince(bus, 0U, 0U);
  TEST_ASSERT_TRUE(dev.setThresholds(-1, 0).ok());
  TEST_ASSERT_FALSE(dev.isConversionReadyModeEnabled());
  TEST_ASSERT_TRUE(dev.setThresholds(-32768, 32767).ok());
}

// D-005: all eight inputs, AIN1-AIN3 included, through the owner read.
void test_owner_read_uses_every_multiplexer_code() {
  const uint16_t words[] = {0x8583U, 0x9583U, 0xA583U, 0xB583U,
                            0xC583U, 0xD583U, 0xE583U, 0xF583U};
  FakeBus bus;
  ADS1115::ADS1115 dev;
  (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
  uint32_t nowMs = 1000U;
  for (uint8_t code = 0; code < 8U; ++code) {
    ChannelRequest request;
    request.channelId = static_cast<uint16_t>(700U + code);
    request.mux = static_cast<Mux>(code);
    bus.reg[cmd::REG_CONVERSION] = static_cast<uint16_t>(0x0100U + code);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startRead(request, nowMs, nowMs + 100U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(nowMs, 1U).done);
    TEST_ASSERT_EQUAL_HEX16(words[code], bus.lastWriteValue);
    while (!dev.poll(nowMs, 3U).done) {
      nowMs++;
    }
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.sampleValid);
    TEST_ASSERT_EQUAL_UINT8(code, static_cast<uint8_t>(result.sample.mux));
    TEST_ASSERT_EQUAL_UINT16(700U + code, result.sample.channelId);
    TEST_ASSERT_EQUAL_INT16(0x0100 + code, result.sample.rawCode);
  }
  TEST_ASSERT_EQUAL_UINT8(2U, static_cast<uint8_t>(Mux::AIN1_AIN3));
  TEST_ASSERT_EQUAL_INT8(1, positiveInput(Mux::AIN1_AIN3));
  TEST_ASSERT_EQUAL_INT8(3, negativeInput(Mux::AIN1_AIN3));
}

struct SharedFakeBus {
  FakeBus chip[2];
  uint8_t wrongAddress = 0;
};

static FakeBus& chipAt(SharedFakeBus& bus, uint8_t address) {
  if (address != 0x48U && address != 0x49U) {
    bus.wrongAddress++;
  }
  return bus.chip[address & 1U];
}

Status sharedWrite(uint8_t address, const uint8_t* data, size_t len, uint32_t timeoutMs,
                   void* user) {
  if (address == 0x00U) {
    (void)fakeWrite(address, data, len, timeoutMs, &static_cast<SharedFakeBus*>(user)->chip[1]);
    return fakeWrite(address, data, len, timeoutMs, &static_cast<SharedFakeBus*>(user)->chip[0]);
  }
  return fakeWrite(address, data, len, timeoutMs, &chipAt(*static_cast<SharedFakeBus*>(user), address));
}

Status sharedWriteRead(uint8_t address, const uint8_t* tx, size_t txLen, uint8_t* rx,
                       size_t rxLen, uint32_t timeoutMs, void* user) {
  return fakeWriteRead(address, tx, txLen, rx, rxLen, timeoutMs,
                       &chipAt(*static_cast<SharedFakeBus*>(user), address));
}

// M1#11 = M2#16 (D15): two live drivers on one bus, one of them in trouble.
void test_two_live_drivers_on_one_bus_stay_independent() {
  SharedFakeBus bus;
  bus.chip[0].reg[cmd::REG_CONVERSION] = 0x1111U;
  bus.chip[1].reg[cmd::REG_CONVERSION] = 0x7222U;
  ADS1115::ADS1115 dev[2];
  OperationToken token[2];
  OperationResult result;
  for (uint8_t i = 0; i < 2U; ++i) {
    DriverConfig cfg;
    cfg.i2cWrite = sharedWrite;
    cfg.i2cWriteRead = sharedWriteRead;
    cfg.i2cUser = &bus;
    cfg.transferTimeoutMs = 10U + i;
    DeviceProfile profile = makeDeviceProfile();
    profile.i2cAddress = static_cast<uint8_t>(0x48U + i);
    profile.defaultGain = i == 0U ? Gain::FSR_4_096V : Gain::FSR_0_256V;
    profile.dataRate = i == 0U ? DataRate::SPS_860 : DataRate::SPS_8;
    TEST_ASSERT_TRUE(dev[i].bind(cfg, profile).ok());
    TEST_ASSERT_TRUE(dev[i].startInitialize(i * 1000000U, i * 1000000U + 500U, token[i]).inProgress());
  }
  for (uint8_t step = 0; step < 7U; ++step) {
    TEST_ASSERT_EQUAL(step == 6U, dev[0].poll(0U, 1U).done);
    TEST_ASSERT_EQUAL(step == 6U, dev[1].poll(1000000U, 1U).done);
  }
  // Token numbers belong to one object, so equal numbers are fine.
  TEST_ASSERT_TRUE(dev[0].takeResult(token[0], result).ok());
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_TRUE(dev[1].terminalResultAvailable());
  TEST_ASSERT_TRUE(dev[1].takeResult(token[1], result).ok());
  TEST_ASSERT_EQUAL_HEX16(0x43E3U, bus.chip[0].lastWriteValue);
  TEST_ASSERT_EQUAL_HEX16(0x4B03U, bus.chip[1].lastWriteValue);

  // Device 1 fails with an unknown effect while device 0 converts.
  ChannelRequest request[2];
  request[0].channelId = 1U;
  request[0].mux = Mux::AIN1_GND;
  request[0].gain = Gain::FSR_4_096V;
  request[1].channelId = 2U;
  request[1].mux = Mux::AIN2_AIN3;
  request[1].gain = Gain::FSR_0_256V;
  bus.chip[1].failWriteOnCall = bus.chip[1].writeCalls + 1U;
  bus.chip[1].applyFailedWrite = true;
  bus.chip[1].failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "chip 1", -61);
  TEST_ASSERT_TRUE(dev[0].startRead(request[0], 600U, 700U, token[0]).inProgress());
  TEST_ASSERT_TRUE(dev[1].startRead(request[1], 1000600U, 1001600U, token[1]).inProgress());
  TEST_ASSERT_FALSE(dev[0].poll(600U, 1U).done);
  TEST_ASSERT_TRUE(dev[1].poll(1000600U, 1U).status.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_FALSE(dev[0].poll(601U, 1U).done);
  TEST_ASSERT_FALSE(dev[1].poll(1000601U, 1U).done);
  TEST_ASSERT_TRUE(dev[0].poll(604U, 3U).done);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev[1].operationState()));
  TEST_ASSERT_TRUE(dev[1].poll(1000741U, 1U).done);
  assertTrust(dev[0], ConfigurationState::VERIFIED);
  assertTrust(dev[1], ConfigurationState::UNKNOWN);
  TEST_ASSERT_FALSE(dev[0].hardwareConfigDirty());
  assertDirtyDiagnostic(dev[1], Err::I2C_TIMEOUT, -61);
  TEST_ASSERT_EQUAL_UINT32(0U, dev[0].totalFailures());
  TEST_ASSERT_EQUAL_UINT32(1U, dev[1].totalFailures());
  TEST_ASSERT_TRUE(dev[0].lastError().ok());
  TEST_ASSERT_TRUE(dev[0].takeResult(token[0], result).ok());
  TEST_ASSERT_TRUE(result.sampleValid);
  TEST_ASSERT_EQUAL_INT16(0x1111, result.sample.rawCode);
  TEST_ASSERT_EQUAL_UINT16(1U, result.sample.channelId);
  TEST_ASSERT_TRUE(dev[1].takeResult(token[1], result).ok());
  TEST_ASSERT_FALSE(result.sampleValid);

  // Device 1 recovers alone, device 0 keeps reading and is cancelled later.
  const uint32_t chip0Writes = bus.chip[0].writeCalls;
  TEST_ASSERT_TRUE(dev[1].startRecover(1000800U, 1002800U, token[1]).inProgress());
  uint32_t nowMs = 1000800U;
  while (!dev[1].poll(nowMs, 1U).done) {
    nowMs++;
  }
  TEST_ASSERT_TRUE(dev[1].takeResult(token[1], result).ok());
  TEST_ASSERT_TRUE(result.status.ok());
  TEST_ASSERT_EQUAL_UINT32(chip0Writes, bus.chip[0].writeCalls);
  TEST_ASSERT_EQUAL_UINT32(2U, dev[0].configurationGeneration());
  TEST_ASSERT_EQUAL_UINT32(2U, dev[1].configurationGeneration());
  TEST_ASSERT_TRUE(dev[0].startRead(request[0], 800U, 900U, token[0]).inProgress());
  TEST_ASSERT_TRUE(dev[1].startRead(request[1], 1001000U, 1002000U, token[1]).inProgress());
  TEST_ASSERT_FALSE(dev[0].poll(800U, 1U).done);
  TEST_ASSERT_FALSE(dev[1].poll(1001000U, 1U).done);
  (void)dev[0].cancelActiveOperation();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::ACTIVE),
                          static_cast<uint8_t>(dev[1].operationState()));
  TEST_ASSERT_FALSE(dev[1].poll(1001001U, 3U).done);
  TEST_ASSERT_TRUE(dev[1].poll(1001141U, 3U).done);
  TEST_ASSERT_TRUE(dev[1].takeResult(token[1], result).ok());
  TEST_ASSERT_TRUE(result.sampleValid);
  TEST_ASSERT_EQUAL_INT16(0x7222, result.sample.rawCode);
  TEST_ASSERT_EQUAL_UINT32(1U, result.sample.sequence);
  TEST_ASSERT_EQUAL_HEX16(0xBB03U, bus.chip[1].lastWriteValue);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                          static_cast<uint8_t>(dev[0].operationState()));
  TEST_ASSERT_EQUAL_UINT8(0x48U, bus.chip[0].lastWriteAddress);
  TEST_ASSERT_EQUAL_UINT8(0x49U, bus.chip[1].lastWriteAddress);
  TEST_ASSERT_EQUAL_UINT8(0U, bus.wrongAddress);
  TEST_ASSERT_TRUE(bus.chip[0].lastWriteTimeoutMs <= 10U);
  TEST_ASSERT_EQUAL_UINT32(11U, bus.chip[1].lastWriteTimeoutMs);
}

// Group "unknown_effect" ids 01 to 03, 05, 07, 08 and 09 (D07). This driver proves
// the state by a verified replay, so recover() stands for the readback.
void test_vectors_unknown_effect_of_a_setting() {
  struct Case { Err code; bool applied; bool unknown; bool setAgain; };
  const Case cases[] = {{Err::I2C_TIMEOUT, true, true, false},
                        {Err::I2C_TIMEOUT, false, true, false},
                        {Err::I2C_ERROR, true, true, false},
                        {Err::I2C_NACK_DATA, false, true, false},
                        {Err::I2C_TIMEOUT, true, true, true},
                        {Err::INVALID_PARAM, false, false, false},
                        {Err::I2C_NACK_ADDR, false, false, false}};
  for (const Case& c : cases) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.cooperativeYield = fakeYieldAdvanceMs;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);
    bus.failWriteOnCall = 1U;
    bus.applyFailedWrite = c.applied;
    bus.failWriteStatus = Status::Error(c.code, "set B", -71);
    TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_0_512V).is(c.code));
    TEST_ASSERT_EQUAL_UINT32(1U, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Gain::FSR_2_048V),
                            static_cast<uint8_t>(dev.getGain()));
    TEST_ASSERT_EQUAL(c.unknown, dev.hardwareConfigDirty());
    int16_t code = 0;
    float volts = 9.0f;
    if (!c.unknown) {
      TEST_ASSERT_TRUE(dev.readBlocking(code, 200U).ok());
      TEST_ASSERT_EQUAL_HEX16(0xC583U, bus.lastWriteValue);
      continue;
    }
    TEST_ASSERT_FALSE(dev.readBlocking(code, 200U).ok());
    TEST_ASSERT_TRUE(dev.readVoltage(volts).is(Err::CONFIG_UNKNOWN));
    assertNoIoSince(bus, 1U, 0U);
    uint16_t word = 0;
    TEST_ASSERT_TRUE(dev.readRegister16(cmd::REG_CONFIG, word).ok());
    assertTrust(dev, ConfigurationState::UNKNOWN);
    if (c.setAgain) {
      DeviceProfile wanted = makeDeviceProfile();
      wanted.defaultGain = Gain::FSR_0_512V;
      OperationToken token;
      TEST_ASSERT_TRUE(
          dev.startApplyProfile(wanted, bus.nowMs, bus.nowMs + 1000U, token).inProgress());
      while (!dev.poll(bus.nowMs, 1U).done) {
        bus.nowMs++;
      }
      OperationResult result;
      TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
      TEST_ASSERT_TRUE(result.status.ok());
    } else {
      // Id 03: a proof that fails leaves the state unknown.
      bus.failReadOnCall = bus.readCalls + 1U;
      TEST_ASSERT_FALSE(dev.recover().ok());
      TEST_ASSERT_TRUE(dev.readVoltage(volts).is(Err::CONFIG_UNKNOWN));
      TEST_ASSERT_TRUE(dev.recover().ok());
    }
    const uint16_t gainBits = c.setAgain ? 0x0800U : 0x0400U;
    TEST_ASSERT_EQUAL_HEX16(gainBits, bus.lastWriteValue & cmd::MASK_PGA);
    TEST_ASSERT_TRUE(dev.readBlocking(code, 200U).ok());
    TEST_ASSERT_EQUAL_HEX16(gainBits, bus.lastWriteValue & cmd::MASK_PGA);
  }
}

// Group "wire_short_read" (D04): the received count, and no data.
void test_vectors_wire_short_read() {
  struct Vector { uint8_t asked; uint8_t received; bool ok; };
  const Vector vectors[] = {{6U, 6U, true}, {6U, 5U, false}, {6U, 0U, false}, {1U, 0U, false},
                            {2U, 1U, false}};
  const uint8_t reg = cmd::REG_CONVERSION;
  for (const Vector& v : vectors) {
    TwoWire wire;
    wire._maxReceived = v.received;
    uint8_t rx[6];
    std::memset(rx, 0xA5, sizeof(rx));
    const Status st = transport::wireWriteRead(0x48, &reg, 1U, rx, v.asked, 10U, &wire);
    TEST_ASSERT_EQUAL(v.ok, st.ok());
    if (!v.ok) {
      TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
      TEST_ASSERT_EQUAL_INT32(v.received, st.detail);
      TEST_ASSERT_EQUAL_HEX8(0xA5, rx[0]);
    }
  }
}

// Group "sample" id 01 (D08): each conversion comes once. In continuous mode
// readRaw() may repeat the latest value, there the ready flag tells it.
void test_vectors_each_conversion_is_read_once() {
  for (uint8_t mode = 0; mode < 2U; ++mode) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = mode == 0U ? Mode::SINGLE_SHOT : Mode::CONTINUOUS;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    int16_t raw = 77;
    bool ready = true;
    for (int16_t conversion = 1; conversion <= 2; ++conversion) {
      const int16_t before = raw;
      if (mode == 0U) {
        TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
        TEST_ASSERT_TRUE(dev.startConversion().inProgress());
        TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
      }
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_FALSE(ready);
      TEST_ASSERT_EQUAL_INT16(before, raw);
      bus.reg[cmd::REG_CONVERSION] = static_cast<uint16_t>(conversion);
      bus.nowMs += 20U;
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_TRUE(ready);
      TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
      TEST_ASSERT_EQUAL_INT16(conversion, raw);
    }
  }
}

// D15: two drivers in the same kind of wait at the same time. Each one ends at
// its own time, with its own reason.
void test_two_live_drivers_keep_their_own_waits_and_reasons() {
  SharedFakeBus bus;
  ADS1115::ADS1115 dev[2];
  OperationToken token[2];
  OperationResult result;
  for (uint8_t i = 0; i < 2U; ++i) {
    DriverConfig cfg;
    cfg.i2cWrite = sharedWrite;
    cfg.i2cWriteRead = sharedWriteRead;
    cfg.i2cUser = &bus;
    cfg.transferTimeoutMs = 10U;
    DeviceProfile profile = makeDeviceProfile();
    profile.i2cAddress = static_cast<uint8_t>(0x48U + i);
    profile.dataRate = i == 0U ? DataRate::SPS_128 : DataRate::SPS_8;
    TEST_ASSERT_TRUE(dev[i].bind(cfg, profile).ok());
    TEST_ASSERT_TRUE(dev[i].startInitialize(0U, 500U, token[i]).inProgress());
    while (!dev[i].poll(1U, 3U).done) {
    }
    TEST_ASSERT_TRUE(dev[i].takeResult(token[i], result).ok());
  }
  // Conversion waits: 10 ms from 101 and 140 ms from 104.
  TEST_ASSERT_TRUE(dev[0].startRead(ChannelRequest{}, 100U, 200U, token[0]).inProgress());
  TEST_ASSERT_FALSE(dev[0].poll(100U, 1U).done);
  TEST_ASSERT_FALSE(dev[0].poll(101U, 1U).done);
  TEST_ASSERT_TRUE(dev[1].startRead(ChannelRequest{}, 103U, 1000U, token[1]).inProgress());
  TEST_ASSERT_FALSE(dev[1].poll(103U, 1U).done);
  TEST_ASSERT_FALSE(dev[1].poll(104U, 1U).done);
  TEST_ASSERT_FALSE(dev[0].poll(110U, 3U).done);
  TEST_ASSERT_TRUE(dev[0].poll(111U, 3U).done);
  TEST_ASSERT_TRUE(dev[0].takeResult(token[0], result).ok());
  TEST_ASSERT_TRUE(result.sampleValid);

  // Abandon waits: device 1 is cancelled first, device 0 runs into its limit.
  TEST_ASSERT_TRUE(dev[0].startRead(ChannelRequest{}, 200U, 205U, token[0]).inProgress());
  TEST_ASSERT_FALSE(dev[0].poll(200U, 1U).done);
  (void)dev[1].cancelActiveOperation();
  TEST_ASSERT_TRUE(dev[1].poll(203U, 1U).status.is(Err::CANCELLED));
  TEST_ASSERT_TRUE(dev[0].poll(205U, 1U).status.is(Err::TIMEOUT));
  TEST_ASSERT_TRUE(dev[0].poll(206U, 1U).status.is(Err::TIMEOUT));
  TEST_ASSERT_FALSE(dev[1].poll(342U, 1U).done);
  TEST_ASSERT_TRUE(dev[1].poll(343U, 1U).done);
  TEST_ASSERT_FALSE(dev[0].poll(345U, 1U).done);
  TEST_ASSERT_TRUE(dev[0].poll(346U, 1U).done);
  TEST_ASSERT_TRUE(dev[0].takeResult(token[0], result).ok());
  TEST_ASSERT_TRUE(result.status.is(Err::TIMEOUT));
  TEST_ASSERT_TRUE(dev[1].takeResult(token[1], result).ok());
  TEST_ASSERT_TRUE(result.status.is(Err::CANCELLED));
}

// M2#11: the readiness poll finds another profile. The conversion may be of any
// kind, so a chip that looks idle later still gets the stop and the full wait.
void test_drift_seen_by_the_readiness_poll_needs_an_idle_preflight() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  (void)initializeOwnerSafe(dev, bus, makeDeviceProfile());
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 200U, 900U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(200U, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(201U, 1U).done);
  bus.configReadXorMask = cmd::MASK_DR;
  TEST_ASSERT_TRUE(dev.poll(211U, 1U).status.is(Err::READBACK_MISMATCH));
  bus.configReadXorMask = 0U;
  TEST_ASSERT_FALSE(dev.poll(212U, 1U).done);
  TEST_ASSERT_TRUE(dev.poll(352U, 1U).done);
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(dev.startConversion().is(Err::BUSY));
  resetIoCounters(bus);
  TEST_ASSERT_TRUE(dev.startRecover(400U, 1400U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(400U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(401U, 3U).done);
  TEST_ASSERT_FALSE(dev.poll(540U, 3U).done);
  assertNoIoSince(bus, 1U, 1U);
  TEST_ASSERT_FALSE(dev.poll(541U, 1U).done);
  assertNoIoSince(bus, 1U, 2U);
}

// Group "sample" ids 04, 05 and 09 (D08): a changed setting or another device
// drops a waiting value. In continuous mode the running conversion still has the
// old setting, so the value after it counts first.
void test_vectors_changed_setting_drops_the_waiting_value() {
  for (uint8_t mode = 0; mode < 2U; ++mode) {
    for (uint8_t valueWaits = 0; valueWaits < 2U; ++valueWaits) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      Config cfg = makeConfig(bus);
      cfg.mode = mode == 0U ? Mode::SINGLE_SHOT : Mode::CONTINUOUS;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      if (mode == 0U) {
        TEST_ASSERT_TRUE(dev.startConversion().inProgress());
      }
      bool ready = false;
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      bus.nowMs += 20U;
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_TRUE(ready);
      int16_t raw = 0;
      if (valueWaits == 0U) {
        TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
      }
      TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_0_512V).ok());
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_FALSE(ready);
      raw = 77;
      TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
      if (mode == 0U) {
        continue;
      }
      bus.nowMs += 19U;  // the old conversion has ended, the new one not surely
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_FALSE(ready);
      TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
      TEST_ASSERT_EQUAL_INT16(77, raw);
      bus.nowMs += 1U;
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_TRUE(ready);
    }
  }

  FakeBus bus;
  ADS1115::ADS1115 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.startConversion().inProgress());
  bus.nowMs += 10U;
  bool ready = false;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  Config other = makeConfig(bus);
  other.i2cAddress = 0x49U;
  TEST_ASSERT_TRUE(dev.begin(other).ok());
  int16_t raw = 5;
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_EQUAL_INT16(5, raw);
}

void test_general_call_reset_needs_a_verified_replay() {
  for (uint8_t mode = 0; mode < 2U; ++mode) {
    FakeBus bus;
    bus.modelConversionState = true;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.generalCallReset().is(Err::NOT_INITIALIZED));
    DeviceProfile profile = makeDeviceProfile();
    profile.mode = mode == 0U ? Mode::SINGLE_SHOT : Mode::CONTINUOUS;
    profile.defaultGain = Gain::FSR_0_512V;
    profile.comparator.use = ComparatorUse::THRESHOLD;
    profile.comparator.queue = ComparatorQueue::ASSERT_2;
    profile.comparator.lowThreshold = -7;
    profile.comparator.highThreshold = 9;
    (void)initializeOwnerSafe(dev, bus, profile);
    if (mode == 0U) {
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    }
    resetIoCounters(bus);
    const uint32_t successes = dev.totalSuccess();
    const uint32_t generation = dev.configurationGeneration();
    TEST_ASSERT_TRUE(dev.generalCallReset().ok());
    TEST_ASSERT_EQUAL_UINT32(1U, bus.generalCalls);
    TEST_ASSERT_EQUAL_UINT8(0x00U, bus.lastWriteAddress);
    TEST_ASSERT_EQUAL_UINT32(10U, bus.lastWriteTimeoutMs);
    assertNoIoSince(bus, 1U, 0U);
    TEST_ASSERT_EQUAL_UINT32(successes, dev.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(generation, dev.configurationGeneration());
    assertTrust(dev, ConfigurationState::UNKNOWN);
    assertDirtyDiagnostic(dev, Err::CONFIG_UNKNOWN, 0);
    bool ready = true;
    OperationToken token;
    TEST_ASSERT_TRUE(dev.readConversionReady(ready).is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_TRUE(dev.startConversion()
                         .is(mode == 0U ? Err::BUSY : Err::UNSUPPORTED_OPERATION));
    TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 300U, 900U, token)
                         .is(mode == 0U ? Err::BUSY : Err::UNSUPPORTED_OPERATION));
    assertNoIoSince(bus, 1U, 0U);

    TEST_ASSERT_TRUE(dev.startRecover(300U, 1300U, token).inProgress());
    TEST_ASSERT_TRUE(dev.generalCallReset().is(Err::BUSY));
    TEST_ASSERT_EQUAL_UINT32(1U, bus.generalCalls);
    bus.nowMs = 300U;
    while (!dev.poll(bus.nowMs, 1U).done) {
      bus.nowMs++;
    }
    OperationResult result;
    TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.ok());
    TEST_ASSERT_EQUAL_HEX16(mode == 0U ? 0x4981U : 0x4881U, bus.lastWriteValue);
    TEST_ASSERT_EQUAL_HEX16(0xFFF9U, bus.reg[cmd::REG_LO_THRESH]);
    TEST_ASSERT_EQUAL_HEX16(0x0009U, bus.reg[cmd::REG_HI_THRESH]);
    assertTrust(dev, ConfigurationState::VERIFIED);
  }
}

// Only a transfer that surely did not happen leaves the state as it was (D07).
void test_general_call_reset_failure_classes() {
  struct Case { Err code; Err reported; bool unknown; };
  const Case cases[] = {{Err::I2C_NACK_ADDR, Err::I2C_NACK_ADDR, false},
                        {Err::INVALID_CONFIG, Err::INVALID_CONFIG, false},
                        {Err::INVALID_PARAM, Err::INVALID_PARAM, false},
                        {Err::I2C_NACK_DATA, Err::I2C_NACK_DATA, true},
                        {Err::I2C_TIMEOUT, Err::I2C_TIMEOUT, true},
                        {Err::I2C_ERROR, Err::I2C_ERROR, true},
                        {Err::IN_PROGRESS, Err::INDETERMINATE, true}};
  unsigned char before[sizeof(ADS1115::ADS1115)];
  for (const Case& c : cases) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    bus.writeStatus = Status{c.code, -81, "general call"};
    const uint32_t failures = dev.totalFailures();
    std::memcpy(before, static_cast<const void*>(&dev), sizeof(before));
    const Status st = dev.generalCallReset();
    TEST_ASSERT_TRUE(st.is(c.reported));
    TEST_ASSERT_EQUAL_INT32(-81, st.detail);
    TEST_ASSERT_EQUAL_UINT32(failures, dev.totalFailures());
    if (c.unknown) {
      assertTrust(dev, ConfigurationState::UNKNOWN);
      assertDirtyDiagnostic(dev, c.reported, -81);
    } else {
      TEST_ASSERT_EQUAL_MEMORY(before, static_cast<const void*>(&dev), sizeof(before));
    }
  }
}

// One reset hits both chips. The driver that did not send it must be told.
void test_general_call_reset_concerns_every_driver_on_the_bus() {
  SharedFakeBus bus;
  ADS1115::ADS1115 dev[2];
  OperationToken token;
  OperationResult result;
  for (uint8_t i = 0; i < 2U; ++i) {
    DriverConfig cfg;
    cfg.i2cWrite = sharedWrite;
    cfg.i2cWriteRead = sharedWriteRead;
    cfg.i2cUser = &bus;
    DeviceProfile profile = makeDeviceProfile();
    profile.i2cAddress = static_cast<uint8_t>(0x48U + i);
    profile.defaultGain = Gain::FSR_1_024V;
    TEST_ASSERT_TRUE(dev[i].bind(cfg, profile).ok());
    TEST_ASSERT_TRUE(dev[i].startInitialize(0U, 500U, token).inProgress());
    while (!dev[i].poll(1U, 3U).done) {
    }
    TEST_ASSERT_TRUE(dev[i].takeResult(token, result).ok());
  }
  TEST_ASSERT_TRUE(dev[0].generalCallReset().ok());
  TEST_ASSERT_EQUAL_HEX16(0x8583U, bus.chip[0].reg[cmd::REG_CONFIG]);
  TEST_ASSERT_EQUAL_HEX16(0x8583U, bus.chip[1].reg[cmd::REG_CONFIG]);
  assertTrust(dev[0], ConfigurationState::UNKNOWN);
  assertTrust(dev[1], ConfigurationState::VERIFIED);
  TEST_ASSERT_TRUE(dev[1].invalidateDeviceState().ok());
  for (uint8_t i = 0; i < 2U; ++i) {
    TEST_ASSERT_TRUE(dev[i].startRecover(1000U, 2000U, token).inProgress());
    uint32_t nowMs = 1000U;
    while (!dev[i].poll(nowMs, 3U).done) {
      nowMs++;
    }
    TEST_ASSERT_TRUE(dev[i].takeResult(token, result).ok());
    TEST_ASSERT_TRUE(result.status.ok());
    TEST_ASSERT_EQUAL_HEX16(0xC783U, bus.chip[i].reg[cmd::REG_CONFIG]);
  }
}

void test_alert_response_decodes_the_answer() {
  struct Case { uint8_t answer; uint8_t address; bool above; };
  const Case cases[] = {{0x90U, 0x48U, false}, {0x91U, 0x48U, true}, {0x92U, 0x49U, false},
                        {0x95U, 0x4AU, true},  {0x96U, 0x4BU, false}, {0x97U, 0x4BU, true},
                        {0x5AU, 0x2DU, false}};
  unsigned char before[sizeof(ADS1115::ADS1115)];
  for (uint8_t owner = 0; owner < 2U; ++owner) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    AlertResponse out;
    out.address = 0x7FU;
    out.aboveHighThreshold = true;
    TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::NOT_INITIALIZED));
    if (owner == 0U) {
      Config cfg = makeConfig(bus);
      cfg.compQueue = ComparatorQueue::ASSERT_1;
      cfg.compLatch = ComparatorLatch::LATCHING;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::UNSUPPORTED_OPERATION));
      cfg.i2cRead = fakeRead;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    } else {
      DriverConfig cfg = makeDriverConfig(bus);
      cfg.i2cRead = fakeRead;
      TEST_ASSERT_TRUE(dev.bind(cfg, makeDeviceProfile()).ok());
    }
    resetIoCounters(bus);
    std::memcpy(before, static_cast<const void*>(&dev), sizeof(before));
    bus.readStatus = Status{Err::I2C_NACK_ADDR, -91, "no alert"};
    const Status none = dev.readAlertResponse(out);
    TEST_ASSERT_TRUE(none.is(Err::I2C_NACK_ADDR));
    TEST_ASSERT_EQUAL_INT32(-91, none.detail);
    bus.readStatus = Status{Err::IN_PROGRESS, -92, "not synchronous"};
    TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::INDETERMINATE));
    TEST_ASSERT_EQUAL_UINT8(0x7FU, out.address);
    TEST_ASSERT_TRUE(out.aboveHighThreshold);
    bus.readStatus = Status::Ok();
    for (const Case& c : cases) {
      bus.alertAnswer = c.answer;
      TEST_ASSERT_TRUE(dev.readAlertResponse(out).ok());
      TEST_ASSERT_EQUAL_UINT8(c.address, out.address);
      TEST_ASSERT_EQUAL(c.above, out.aboveHighThreshold);
    }
    TEST_ASSERT_EQUAL_UINT32(9U, bus.alertReads);
    TEST_ASSERT_EQUAL_UINT32(10U, bus.lastAlertTimeoutMs);
    TEST_ASSERT_EQUAL_MEMORY(before, static_cast<const void*>(&dev), sizeof(before));
    assertNoIoSince(bus, 0U, 0U);

    OperationToken token;
    TEST_ASSERT_TRUE(dev.startInitialize(bus.nowMs, bus.nowMs + 100U, token).inProgress());
    TEST_ASSERT_TRUE(dev.readAlertResponse(out).is(Err::BUSY));
    TEST_ASSERT_EQUAL_UINT32(9U, bus.alertReads);
  }
}

static void beginContinuous(ADS1115::ADS1115& dev, FakeBus& bus, NowMsFn clock = fakeNowMs) {
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONTINUOUS;
  cfg.nowMs = clock;
  cfg.cooperativeYield = fakeYieldAdvanceMs;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
}

// Refused without a transfer until waitMs has passed, then given at any time.
static void assertRawOnlyAfter(ADS1115::ADS1115& dev, FakeBus& bus, uint32_t waitMs) {
  bus.reg[cmd::REG_CONVERSION] = 0x0A0AU;
  resetIoCounters(bus);
  int16_t raw = 77;
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  bus.nowMs += waitMs - 1U;
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_EQUAL_INT16(77, raw);
  assertNoIoSince(bus, 0U, 0U);
  bus.nowMs += 1U;
  for (uint8_t again = 0; again < 3U; ++again) {
    raw = 77;
    TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
    TEST_ASSERT_EQUAL_INT16(0x0A0A, raw);
    assertNoIoSince(bus, 0U, 1U + again);
  }
}

// D08: no value from before the last start or setting change. 128 SPS needs
// 10 ms, one for the conversion that may still run and one for the new one.
void test_continuous_read_raw_waits_for_the_present_settings() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  beginContinuous(dev, bus);
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.recover().ok());
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.setMux(Mux::AIN1_AIN3).ok());
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
  assertRawOnlyAfter(dev, bus, 13U);
  TEST_ASSERT_TRUE(dev.writeConfig(0x0483U).ok());
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.setComparatorPolarity(ComparatorPolarity::ACTIVE_HIGH).ok());
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.enableConversionReadyPin().ok());
  assertRawOnlyAfter(dev, bus, 20U);

  DeviceProfile profile = makeDeviceProfile();
  profile.mode = Mode::CONTINUOUS;
  profile.dataRate = DataRate::SPS_860;
  OperationToken token;
  TEST_ASSERT_TRUE(
      dev.startApplyProfile(profile, bus.nowMs, bus.nowMs + 1000U, token).inProgress());
  int16_t raw = 77;
  assertBusyStatus(dev.readRaw(raw));
  while (!dev.poll(bus.nowMs, 1U).done) {
    bus.nowMs++;
  }
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  TEST_ASSERT_TRUE(result.status.ok());
  assertRawOnlyAfter(dev, bus, 6U);

  ADS1115::ADS1115 other;
  FakeBus otherBus;
  TEST_ASSERT_TRUE(other.begin(makeConfig(otherBus)).ok());
  TEST_ASSERT_TRUE(other.setMode(Mode::CONTINUOUS).ok());
  assertRawOnlyAfter(other, otherBus, 20U);
}

// Reading the register early must not push the end of the settling away.
void test_continuous_read_raw_is_not_starved_by_latest_reads() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  beginContinuous(dev, bus);
  assertRawOnlyAfter(dev, bus, 20U);
  TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());
  int16_t raw = 0;
  for (uint8_t ms = 0; ms < 20U; ++ms) {
    TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
    TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
    bus.nowMs++;
  }
  bool ready = true;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev.readRaw(raw).ok());

  // A failed read asks for a new ready flag, but the settings stay settled.
  bus.nowMs += 10U;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  bus.failReadOnCall = bus.readCalls + 1U;
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(dev.readRaw(raw).ok());

  // Settled stays settled, also when the clock has gone round since then.
  bus.nowMs += 10U;
  const uint32_t startMs = bus.nowMs;
  TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_2_048V).ok());
  bus.nowMs += 20U;
  TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  bus.nowMs = startMs + 3U;
  TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
  TEST_ASSERT_TRUE(dev.readRaw(raw).ok());

  // Time before the first call is not known to belong to the present settings.
  TEST_ASSERT_TRUE(dev.recover().ok());
  bus.nowMs += 1000U;
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
  assertRawOnlyAfter(dev, bus, 20U);
}

void test_continuous_read_raw_refuses_an_uncertain_state() {
  for (uint8_t reason = 0; reason < 5U; ++reason) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginContinuous(dev, bus);
    assertRawOnlyAfter(dev, bus, 20U);
    if (reason == 0U) {
      TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
    } else if (reason == 1U) {
      TEST_ASSERT_TRUE(dev.generalCallReset().ok());
    } else if (reason == 2U) {
      TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, 0x0283U).ok());
    } else if (reason == 3U) {
      bus.failWriteOnCall = bus.writeCalls + 1U;
      bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "gain", -21);
      TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).is(Err::I2C_TIMEOUT));
    } else {
      // Stopped and idle, but the final readback of the recovery failed.
      bus.failWriteOnCall = bus.writeCalls + 2U;
      bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "low", -22);
      TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_NACK_ADDR));
    }
    resetIoCounters(bus);
    bus.nowMs += 1000U;
    int16_t raw = 77;
    TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_EQUAL_INT16(77, raw);
    assertNoIoSince(bus, 0U, 0U);
    TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
    TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONFIG_UNKNOWN));
    TEST_ASSERT_TRUE(dev.recover().ok());
    assertRawOnlyAfter(dev, bus, 20U);
  }
}

// Without a clock hook only service() brings the time. A latest read does not stop
// the settling: 20 ms after the first service() the value counts as settled, also
// when it was read before. An earlier version counted again from the next service().
void test_continuous_read_raw_without_a_clock_hook() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  beginContinuous(dev, bus, nullptr);
  int16_t raw = 0;
  for (uint16_t i = 0; i < 1000U; ++i) {
    TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  }
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));

  TEST_ASSERT_TRUE(dev.service(100U).ok());
  TEST_ASSERT_TRUE(dev.service(115U).ok());
  TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());  // 5 ms of the settling are left
  TEST_ASSERT_TRUE(dev.service(116U).ok());
  TEST_ASSERT_TRUE(dev.service(119U).ok());
  TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_TRUE(dev.service(120U).ok());
  TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
  TEST_ASSERT_TRUE(dev.readRaw(raw).ok());
}

struct ComparatorCase { int16_t low, high; ComparatorQueue queue; };

static DeviceProfile comparatorProfile(const ComparatorCase& c, Mode mode = Mode::SINGLE_SHOT) {
  DeviceProfile profile = makeDeviceProfile();
  profile.mode = mode;
  profile.comparator.lowThreshold = c.low;
  profile.comparator.highThreshold = c.high;
  profile.comparator.queue = c.queue;
  profile.comparator.use = c.queue == ComparatorQueue::DISABLE ? ComparatorUse::OFF
                           : c.high < 0 && c.low >= 0          ? ComparatorUse::CONVERSION_READY
                                                               : ComparatorUse::THRESHOLD;
  return profile;
}

static OperationResult finishOwner(ADS1115::ADS1115& dev, FakeBus& bus, OperationToken token) {
  while (!dev.poll(bus.nowMs, 1U).done) {
    bus.nowMs += 10U;
  }
  OperationResult result;
  TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
  return result;
}

static void initializeComparator(ADS1115::ADS1115& dev, FakeBus& bus, const ComparatorCase& c,
                                 Mode mode = Mode::SINGLE_SHOT) {
  bus.modelConversionState = true;
  TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), comparatorProfile(c, mode)).ok());
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startInitialize(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
  TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
  resetIoCounters(bus);
}

// Datasheet 8.1.4: the comparator needs HI above LO. One old and one new
// threshold can break that, so a running comparator goes off before the first.
void test_apply_switches_a_running_comparator_off_before_the_thresholds() {
  const ComparatorCase on1 = {0, 100, ComparatorQueue::ASSERT_1};
  const ComparatorCase on2 = {200, 300, ComparatorQueue::ASSERT_1};
  const ComparatorCase off = {0, 100, ComparatorQueue::DISABLE};
  const ComparatorCase* const pairs[][2] = {{&on1, &on2}, {&on2, &on1}, {&on1, &off},
                                            {&off, &on2}, {&off, &off}};
  for (const auto& pair : pairs) {
    const bool wasOn = pair[0]->queue != ComparatorQueue::DISABLE;
    FakeBus bus;
    ADS1115::ADS1115 dev;
    initializeComparator(dev, bus, *pair[0]);
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startApplyProfile(comparatorProfile(*pair[1]), bus.nowMs,
                                           bus.nowMs + 100U, token).inProgress());
    TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
    TEST_ASSERT_EQUAL_UINT8(wasOn ? cmd::REG_CONFIG : cmd::REG_LO_THRESH, bus.lastWriteReg);
    if (wasOn) {
      TEST_ASSERT_EQUAL_HEX16(0xC583U, bus.reg[cmd::REG_CONFIG]);
    }
    TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
    TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
    // One more transfer, and only when the output was on.
    assertNoIoSince(bus, wasOn ? 4U : 3U, 3U);
    TEST_ASSERT_EQUAL_INT16(pair[1]->low, static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]));
    TEST_ASSERT_EQUAL_INT16(pair[1]->high, static_cast<int16_t>(bus.reg[cmd::REG_HI_THRESH]));
    TEST_ASSERT_EQUAL_HEX16(static_cast<uint16_t>(pair[1]->queue),
                            bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
    assertTrust(dev, ConfigurationState::VERIFIED);
  }
}

// That first word must not start the continuous mode of the new profile either.
void test_switching_the_comparator_off_does_not_start_conversions() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeComparator(dev, bus, {0, 100, ComparatorQueue::ASSERT_1});
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startApplyProfile(
      comparatorProfile({200, 300, ComparatorQueue::ASSERT_1}, Mode::CONTINUOUS), bus.nowMs,
      bus.nowMs + 100U, token).inProgress());
  for (uint8_t transfer = 1U; transfer <= 5U; ++transfer) {
    TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
    TEST_ASSERT_FALSE(bus.modeledConversionActive);
  }
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
  TEST_ASSERT_TRUE(bus.modeledConversionActive);
}

// The stop word of the idle preflight must not turn the new comparator on.
void test_idle_preflight_keeps_the_comparator_off() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  initializeComparator(dev, bus, {20, 10, ComparatorQueue::DISABLE}, Mode::CONTINUOUS);
  const DeviceProfile next =
      comparatorProfile({1, 2, ComparatorQueue::ASSERT_1}, Mode::CONTINUOUS);
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startApplyProfile(next, bus.nowMs, bus.nowMs + 500U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 2U).done);
  assertNoIoSince(bus, 1U, 1U);
  TEST_ASSERT_EQUAL_HEX16(0x0003U, bus.lastWriteValue & cmd::MASK_COMP_QUE);
  (void)dev.cancelActiveOperation();
  TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.is(Err::CANCELLED));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);

  TEST_ASSERT_TRUE(dev.startApplyProfile(next, bus.nowMs, bus.nowMs + 500U, token).inProgress());
  TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
  TEST_ASSERT_EQUAL_HEX16(0x0000U, bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
}

// The comparator starts only after both thresholds were read back.
void test_apply_with_a_wrong_threshold_readback_leaves_the_comparator_off() {
  for (uint32_t lost = 1U; lost <= 2U; ++lost) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    initializeComparator(dev, bus, {400, 500, ComparatorQueue::DISABLE});
    bus.faultKind = WRONG_DATA;
    bus.faultOnTransfer = bus.transfers + lost;
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startApplyProfile(
        comparatorProfile({450, 460, ComparatorQueue::ASSERT_1}), bus.nowMs, bus.nowMs + 100U,
        token).inProgress());
    TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.is(Err::READBACK_MISMATCH));
    assertNoIoSince(bus, 2U, lost);
    TEST_ASSERT_EQUAL_HEX16(0x0003U, bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
  }
}

// After an ambiguous threshold write the cached pair cannot give a safe order.
void test_threshold_update_after_an_ambiguous_one_needs_a_known_pair() {
  for (uint8_t applied = 0; applied < 2U; ++applied) {
    for (uint32_t failed = 1U; failed <= 2U; ++failed) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      beginWithThresholds(dev, bus, 0, 100, ComparatorQueue::ASSERT_1);
      bus.failWriteOnCall = failed;
      bus.applyFailedWrite = applied != 0U;
      bus.failWriteStatus = Status::Error(Err::I2C_TIMEOUT, "threshold", -77);
      TEST_ASSERT_TRUE(dev.setThresholds(0, 20).is(Err::I2C_TIMEOUT));
      const uint32_t writes = bus.writeCalls;
      TEST_ASSERT_TRUE(dev.setThresholds(50, 60).is(Err::CONFIG_UNKNOWN));
      assertNoIoSince(bus, writes, 0U);
      TEST_ASSERT_EQUAL_INT16(0, dev.getConfig().compThresholdLow);
      TEST_ASSERT_EQUAL_INT16(100, dev.getConfig().compThresholdHigh);
      assertDirtyDiagnostic(dev, Err::I2C_TIMEOUT, -77);

      if (failed == 1U) {
        // Disabling always works, and with the output off the order is free.
        TEST_ASSERT_TRUE(dev.disableComparator().ok());
        TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_1).is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_TRUE(dev.setThresholds(50, 60).ok());
        TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_1).ok());
      } else {
        TEST_ASSERT_TRUE(dev.recover().ok());
        TEST_ASSERT_TRUE(dev.setThresholds(50, 60).ok());
      }
      TEST_ASSERT_EQUAL_INT16(50, static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]));
      TEST_ASSERT_EQUAL_INT16(60, static_cast<int16_t>(bus.reg[cmd::REG_HI_THRESH]));
      TEST_ASSERT_EQUAL_HEX16(0x0000U, bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
      TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
    }
  }
}

// An address NACK changed nothing, so the pair stays known.
void test_threshold_update_after_an_address_nack_is_possible() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  beginWithThresholds(dev, bus, 0, 100, ComparatorQueue::ASSERT_1);
  bus.failWriteOnCall = 1U;
  bus.failWriteStatus = Status::Error(Err::I2C_NACK_ADDR, "threshold", -78);
  TEST_ASSERT_TRUE(dev.setThresholds(0, 20).is(Err::I2C_NACK_ADDR));
  TEST_ASSERT_TRUE(dev.setThresholds(50, 60).ok());
  TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
}

// From the conversion-ready pattern some pairs have no safe write order.
void test_threshold_update_without_a_safe_order_is_refused_while_running() {
  const int16_t cases[][4] = {{0, -32768, -5, 0}, {32767, -32768, -100, 100},
                              {100, -50, -20, 100}};
  for (const auto& c : cases) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    beginWithThresholds(dev, bus, c[0], c[1], ComparatorQueue::ASSERT_1);
    TEST_ASSERT_TRUE(dev.setThresholds(c[2], c[3]).is(Err::INVALID_CONFIG));
    assertNoIoSince(bus, 0U, 0U);
    assertTrust(dev, ConfigurationState::VERIFIED);
    TEST_ASSERT_TRUE(dev.disableComparator().ok());
    TEST_ASSERT_TRUE(dev.setThresholds(c[2], c[3]).ok());
    TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_1).ok());
    TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
  }
}

// A cancelled replay leaves one new threshold: 200/100 with the cache at 0/100.
void test_partly_applied_thresholds_refuse_every_comparator_start() {
  for (uint8_t wasOn = 0; wasOn < 2U; ++wasOn) {
    for (uint8_t call = 0; call < 9U; ++call) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      const ComparatorQueue oldQueue =
          wasOn != 0U ? ComparatorQueue::ASSERT_2 : ComparatorQueue::DISABLE;
      initializeComparator(dev, bus, {0, 100, oldQueue});
      OperationToken token;
      TEST_ASSERT_TRUE(dev.startApplyProfile(
          comparatorProfile({200, 300, ComparatorQueue::ASSERT_1}), bus.nowMs, bus.nowMs + 100U,
          token).inProgress());
      while (bus.lastWriteReg != cmd::REG_LO_THRESH) {
        TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
      }
      (void)dev.cancelActiveOperation();
      (void)finishOwner(dev, bus, token);
      TEST_ASSERT_EQUAL_INT16(200, static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]));
      const uint32_t writes = bus.writeCalls;

      Status st = Status::Ok();
      bool starts = wasOn != 0U;  // These keep the cached queue.
      switch (call) {
        case 0: st = dev.setComparatorQueue(ComparatorQueue::ASSERT_1); starts = true; break;
        case 1: st = dev.writeConfig(0x4480U); starts = true; break;
        case 2: st = dev.setGain(Gain::FSR_1_024V); break;
        case 3: st = dev.setMux(Mux::AIN1_GND); break;
        case 4: st = dev.setDataRate(DataRate::SPS_8); break;
        case 5: st = dev.setMode(Mode::CONTINUOUS); break;
        case 6: st = dev.setComparatorLatch(ComparatorLatch::LATCHING); break;
        case 7: st = dev.startConversion(Mux::AIN1_GND); break;
        default: st = dev.writeRegister16(cmd::REG_HI_THRESH, 201U); starts = false; break;
      }
      if (starts) {
        TEST_ASSERT_TRUE(st.is(Err::CONFIG_UNKNOWN));
        assertNoIoSince(bus, writes, 0U);
      } else {
        TEST_ASSERT_TRUE(st.ok() || st.inProgress());
        assertNoIoSince(bus, writes + 1U, 0U);
      }
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(oldQueue),
                              static_cast<uint8_t>(dev.getComparatorQueue()));
      TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
      TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);

      if (call == 0U) {
        TEST_ASSERT_TRUE(dev.disableComparator().ok());
        TEST_ASSERT_TRUE(dev.startApplyProfile(
            comparatorProfile({200, 300, ComparatorQueue::ASSERT_1}), bus.nowMs,
            bus.nowMs + 100U, token).inProgress());
        TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
        TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());
        TEST_ASSERT_TRUE(dev.setComparatorQueue(ComparatorQueue::ASSERT_4).ok());
      }
    }
  }
}

// Shutdown keeps a proven comparator and switches an unproven one off.
void test_shutdown_keeps_only_a_proven_comparator() {
  for (uint8_t unproven = 0; unproven < 4U; ++unproven) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    initializeComparator(dev, bus, {-20, 20, ComparatorQueue::ASSERT_1});
    if (unproven == 1U) {
      TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_LO_THRESH, 30U).ok());
      bus.unusableComparatorStates = 0U;  // Raw access may do that.
    } else if (unproven == 2U) {
      TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
    } else if (unproven == 3U) {
      int16_t low = 0;
      int16_t high = 0;
      bus.reg[cmd::REG_LO_THRESH] = 30U;
      TEST_ASSERT_TRUE(dev.getThresholds(low, high).ok());
    }
    OperationToken token;
    TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
    TEST_ASSERT_EQUAL_HEX16(unproven == 0U ? 0x0000U : 0x0003U,
                            bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
    TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
    assertTrust(dev, unproven == 0U ? ConfigurationState::VERIFIED : ConfigurationState::UNKNOWN);

    // The desired profile still has the comparator.
    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
    TEST_ASSERT_EQUAL_HEX16(0x0000U, bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
    TEST_ASSERT_EQUAL_INT16(-20, static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]));
  }
}

static bool cacheMatchesChip(const ADS1115::ADS1115& dev, const FakeBus& bus) {
  const uint16_t writable = 0x7FFFU;
  return ((dev._buildConfigRegister() ^ bus.reg[cmd::REG_CONFIG]) & writable) == 0U &&
         static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]) == dev.getConfig().compThresholdLow &&
         static_cast<int16_t>(bus.reg[cmd::REG_HI_THRESH]) == dev.getConfig().compThresholdHigh;
}

static void assertSweepInvariants(const ADS1115::ADS1115& dev, const FakeBus& bus) {
  TEST_ASSERT_EQUAL_UINT32(0U, bus.unusableComparatorStates);
  if (dev.configurationState() == ConfigurationState::VERIFIED) {
    TEST_ASSERT_TRUE(cacheMatchesChip(dev, bus));
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
  }
}

// Every job, ended after each possible number of transfers by a cancel, by the
// deadline or by each kind of failed transfer. No step may show an enabled
// comparator with an unusable pair, and VERIFIED needs a cache equal to the chip.
void test_no_end_of_any_job_leaves_an_unusable_comparator() {
  const ComparatorCase olds[] = {{20, 10, ComparatorQueue::DISABLE},
                                 {0, 100, ComparatorQueue::DISABLE},
                                 {0, 100, ComparatorQueue::ASSERT_1},
                                 {0, -32768, ComparatorQueue::ASSERT_1}};
  const ComparatorCase news[] = {{30, 5, ComparatorQueue::DISABLE},
                                 {200, 300, ComparatorQueue::ASSERT_4},
                                 {-50, -40, ComparatorQueue::ASSERT_1},
                                 {7, -7, ComparatorQueue::ASSERT_1}};
  const OperationKind kinds[] = {OperationKind::INITIALIZE, OperationKind::APPLY_PROFILE,
                                 OperationKind::RECOVER, OperationKind::READ_SINGLE_SHOT,
                                 OperationKind::SHUTDOWN};
  enum : uint8_t { BY_CANCEL = WRONG_DATA + 1U, BY_DEADLINE, ENDS };
  uint32_t ended = 0;
  for (const ComparatorCase& before : olds) {
    for (const ComparatorCase& next : news) {
      for (uint8_t modes = 0; modes < 4U; ++modes) {
        const Mode oldMode = (modes & 1U) != 0U ? Mode::CONTINUOUS : Mode::SINGLE_SHOT;
        const Mode newMode = (modes & 2U) != 0U ? Mode::CONTINUOUS : Mode::SINGLE_SHOT;
        for (const OperationKind kind : kinds) {
          if (kind == OperationKind::READ_SINGLE_SHOT && oldMode == Mode::CONTINUOUS) {
            continue;
          }
          for (uint8_t end = ADDRESS_NACK; end < ENDS; ++end) {
            bool finished = false;
            for (uint32_t stopAfter = 0; !finished; ++stopAfter) {
              FakeBus bus;
              ADS1115::ADS1115 first;
              ADS1115::ADS1115 restarted;
              initializeComparator(first, bus, before, oldMode);
              ADS1115::ADS1115& dev =
                  kind == OperationKind::INITIALIZE || kind == OperationKind::RECOVER ? restarted
                                                                                      : first;
              const DeviceProfile profile = comparatorProfile(next, newMode);
              const uint32_t startMs = bus.nowMs;
              const uint32_t limitMs = startMs + 100000U;
              OperationToken token;
              if (kind == OperationKind::INITIALIZE) {
                TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), profile).ok());
                TEST_ASSERT_TRUE(dev.startInitialize(startMs, limitMs, token).inProgress());
              } else if (kind == OperationKind::RECOVER) {
                TEST_ASSERT_TRUE(dev.bind(makeDriverConfig(bus), profile).ok());
                TEST_ASSERT_TRUE(dev.startRecover(startMs, limitMs, token).inProgress());
              } else if (kind == OperationKind::APPLY_PROFILE) {
                TEST_ASSERT_TRUE(
                    dev.startApplyProfile(profile, startMs, limitMs, token).inProgress());
              } else if (kind == OperationKind::READ_SINGLE_SHOT) {
                TEST_ASSERT_TRUE(
                    dev.startRead(ChannelRequest{}, startMs, limitMs, token).inProgress());
              } else {
                TEST_ASSERT_TRUE(dev.startShutdown(startMs, limitMs, token).inProgress());
              }

              const uint32_t base = bus.transfers;
              if (end <= WRONG_DATA) {
                bus.faultKind = end;
                bus.faultOnTransfer = base + stopAfter + 1U;
              }
              while (dev.jobActive() && bus.transfers - base <= stopAfter) {
                if (bus.transfers - base == stopAfter && end == BY_CANCEL) {
                  (void)dev.cancelActiveOperation();
                  break;
                }
                if (bus.transfers - base == stopAfter && end == BY_DEADLINE) {
                  bus.nowMs = limitMs;
                }
                (void)dev.poll(bus.nowMs, 1U);
                assertSweepInvariants(dev, bus);
                if (bus.nowMs == limitMs) {
                  break;
                }
                bus.nowMs += 10U;
              }
              finished = bus.transfers - base < stopAfter;
              bus.faultOnTransfer = 0U;
              (void)finishOwner(dev, bus, token);
              assertSweepInvariants(dev, bus);
              ended++;

              // Whatever the end left behind, ordinary calls keep the rule too.
              for (uint8_t round = 0; round < 2U && dev.isInitialized(); ++round) {
                (void)dev.setThresholds(110, 150);
                (void)dev.setGain(Gain::FSR_1_024V);
                assertSweepInvariants(dev, bus);
                (void)dev.setComparatorQueue(ComparatorQueue::ASSERT_1);
                (void)dev.setThresholds(-150, -110);
                (void)dev.writeConfig(0x4580U);
                (void)dev.setThresholds(-5, 0);
                assertSweepInvariants(dev, bus);
                (void)dev.startConversion();
                (void)dev.setMode(Mode::SINGLE_SHOT);
                assertSweepInvariants(dev, bus);
                if (dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress()) {
                  (void)finishOwner(dev, bus, token);
                }
                assertSweepInvariants(dev, bus);
              }
              bus.nowMs += 200U;
              bool ready = false;
              (void)dev.service(bus.nowMs);
              bus.nowMs += 200U;
              (void)dev.service(bus.nowMs);
              (void)dev.readConversionReady(ready);
              TEST_ASSERT_TRUE(
                  dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
              TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
              assertSweepInvariants(dev, bus);
              assertTrust(dev, ConfigurationState::VERIFIED);
            }
          }
        }
      }
    }
  }
  TEST_ASSERT_TRUE(ended > 10000U);
}

static void fakeYieldUntilFirstRead(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->nowMs += bus->readCalls == 0U ? 1U : 0U;
}

// The failed check of a confirmed start keeps its own reason, also when the clock
// stops afterwards or is the only fault.
void test_unverified_start_records_its_reason() {
  for (uint8_t fault = 0; fault < 4U; ++fault) {
    FakeBus bus;
    ADS1115::ADS1115 dev;
    const bool stallOnly = fault == 3U;
    Config cfg = makeConfig(bus);
    cfg.cooperativeYield = stallOnly ? fakeYield : fakeYieldUntilFirstRead;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetIoCounters(bus);
    bus.failReadStatus = Status::Error(Err::I2C_BUS, "ready", -81);
    bus.failReadOnCall = stallOnly ? 0U : 1U;
    OperationToken token;
    if (fault < 2U) {
      ChannelRequest request;
      request.mux = Mux::AIN3_GND;
      TEST_ASSERT_TRUE(
          dev.startRead(request, bus.nowMs, bus.nowMs + 500U, token).inProgress());
      TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
      TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
      bus.nowMs += 10U;
      TEST_ASSERT_TRUE(dev.poll(bus.nowMs, 1U).status.is(Err::I2C_BUS));
      if (fault == 1U) {
        (void)dev.cancelActiveOperation();
      }
    } else {
      int16_t raw = 77;
      TEST_ASSERT_TRUE(
          dev.readBlocking(raw, 500U).is(stallOnly ? Err::CLOCK_STALLED : Err::I2C_BUS));
      TEST_ASSERT_EQUAL_INT16(77, raw);
      token = dev.activeOperationToken();
    }
    const Err reason = stallOnly ? Err::CLOCK_STALLED : Err::I2C_BUS;
    const int32_t detail = stallOnly ? 100000 : -81;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(OperationState::RECONCILING),
                            static_cast<uint8_t>(dev.operationState()));
    assertDirtyDiagnostic(dev, reason, detail);
    TEST_ASSERT_EQUAL_HEX8(0x48U, dev._hardwareConfigDirtyAddress);

    const OperationResult result = finishOwner(dev, bus, token);
    TEST_ASSERT_TRUE(result.status.is(reason));
    TEST_ASSERT_TRUE(result.hardwareStateUncertain);
    TEST_ASSERT_TRUE(result.laterStatus.is(fault == 0U   ? Err::OK
                                           : fault == 1U ? Err::CANCELLED
                                           : fault == 2U ? Err::CLOCK_STALLED
                                                         : Err::OK));
    assertDirtyDiagnostic(dev, reason, detail);
    assertTrust(dev, ConfigurationState::UNKNOWN);

    TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
    TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());

    // After the check only the value is lost, not the trust.
    TEST_ASSERT_TRUE(
        dev.startRead(ChannelRequest{}, bus.nowMs, bus.nowMs + 500U, token).inProgress());
    bus.failReadOnCall = bus.readCalls + 2U;
    TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.is(Err::I2C_BUS));
    TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
    assertTrust(dev, ConfigurationState::VERIFIED);
  }
}

// The callback at t = 0 can block. A reading from before it is no proof that the
// wait may start, whatever task hands it over. 8 SPS and 10 ms steps need 150 ms.
void test_older_reading_starts_no_wait() {
  enum Wait : uint8_t { CONVERSION, ABANDONED, STOP, NEXT_OPERATION, LATE_FIRST_POLL, WAITS };
  const uint32_t starts[] = {4U, 1004U, 4294967294U};
  // Newest reading after the callback: same tick, later, after a long gap.
  const uint32_t firsts[] = {0U, 7U, 2147483700U};
  for (uint8_t wait = 0; wait < WAITS; ++wait) {
    for (const uint32_t startMs : starts) {
      for (const uint32_t firstMs : firsts) {
        const uint32_t limitMs = 2147483647U;
        if (firstMs > limitMs && wait != ABANDONED) {
          continue;  // The deadline comes first.
        }
        FakeBus bus;
        bus.modelConversionState = true;
        bus.nowMs = startMs;
        ADS1115::ADS1115 dev;
        DriverConfig cfg = makeDriverConfig(bus);
        cfg.clockStepMs = 10U;
        DeviceProfile profile = makeDeviceProfile();
        profile.dataRate = DataRate::SPS_8;
        profile.mode = wait == STOP ? Mode::CONTINUOUS : Mode::SINGLE_SHOT;
        TEST_ASSERT_TRUE(dev.bind(cfg, profile).ok());
        OperationToken token;
        const uint32_t initMs = wait == LATE_FIRST_POLL ? startMs - 500U : startMs;
        TEST_ASSERT_TRUE(dev.startInitialize(initMs, initMs + limitMs, token).inProgress());
        while (!dev.poll(initMs, 1U).done) {
        }
        OperationResult result;
        TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
        TEST_ASSERT_TRUE(result.status.ok());
        resetIoCounters(bus);

        // This start reading is itself older than the last poll.
        const uint32_t beginMs = wait == NEXT_OPERATION ? startMs - 30U : startMs;
        TEST_ASSERT_TRUE((wait == STOP ? dev.startShutdown(beginMs, beginMs + limitMs, token)
                                       : dev.startRead(ChannelRequest{}, beginMs,
                                                       beginMs + limitMs, token)).inProgress());
        TEST_ASSERT_FALSE(
            dev.poll(wait == LATE_FIRST_POLL ? startMs - 30U : beginMs, 1U).done);
        assertNoIoSince(bus, 1U, 0U);
        if (wait == ABANDONED) {
          (void)dev.cancelActiveOperation();
        }
        TEST_ASSERT_FALSE(dev.poll(startMs - 20U, 1U).done);
        TEST_ASSERT_FALSE(dev.poll(startMs - 1U, 1U).done);

        const uint32_t armedMs = startMs + firstMs;
        TEST_ASSERT_FALSE(dev.poll(armedMs, 1U).done);
        TEST_ASSERT_FALSE(dev.poll(armedMs - 20U, 1U).done);
        TEST_ASSERT_FALSE(dev.poll(armedMs + 149U, 1U).done);
        assertNoIoSince(bus, 1U, 0U);
        bus.nowMs = armedMs + 150U;
        const PollResult poll = dev.poll(bus.nowMs, 1U);
        if (wait == ABANDONED) {
          TEST_ASSERT_TRUE(poll.done);
        } else {
          assertNoIoSince(bus, 1U, 1U);
        }
      }
    }
  }
}

// The same for the retry after a busy answer and for service() without a clock.
void test_older_reading_moves_no_running_wait() {
  FakeBus bus;
  ADS1115::ADS1115 dev;
  DeviceProfile profile = makeDeviceProfile();
  profile.dataRate = DataRate::SPS_8;
  (void)initializeOwnerSafe(dev, bus, profile, 0U);
  resetIoCounters(bus);
  OperationToken token;
  TEST_ASSERT_TRUE(dev.startRead(ChannelRequest{}, 1000U, 9000U, token).inProgress());
  TEST_ASSERT_FALSE(dev.poll(1000U, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(1001U, 1U).done);
  TEST_ASSERT_FALSE(dev.poll(1141U, 0U).done);
  bus.configReadXorMask = cmd::MASK_OS;
  TEST_ASSERT_FALSE(dev.poll(1100U, 1U).done);  // Busy: the next question is due at 1159.
  TEST_ASSERT_FALSE(dev.poll(1158U, 1U).done);
  TEST_ASSERT_EQUAL_UINT32(1U, bus.readCalls);
  TEST_ASSERT_FALSE(dev.poll(1159U, 1U).done);
  TEST_ASSERT_EQUAL_UINT32(2U, bus.readCalls);

  FakeBus running;
  ADS1115::ADS1115 clockless;
  beginContinuous(clockless, running, nullptr);
  int16_t raw = 0;
  TEST_ASSERT_TRUE(clockless.service(1000U).ok());
  TEST_ASSERT_TRUE(clockless.setGain(Gain::FSR_1_024V).ok());
  TEST_ASSERT_TRUE(clockless.service(985U).ok());
  TEST_ASSERT_TRUE(clockless.service(1005U).ok());
  TEST_ASSERT_TRUE(clockless.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_TRUE(clockless.service(1024U).ok());
  TEST_ASSERT_TRUE(clockless.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_TRUE(clockless.service(1025U).ok());
  TEST_ASSERT_TRUE(clockless.readRaw(raw).ok());

  // An idle poll() hands over a reading too, so the older one starts no settling.
  TEST_ASSERT_TRUE(clockless.poll(6000U).done);
  TEST_ASSERT_TRUE(clockless.setGain(Gain::FSR_2_048V).ok());
  TEST_ASSERT_TRUE(clockless.service(5975U).ok());
  TEST_ASSERT_TRUE(clockless.service(6000U).ok());
  TEST_ASSERT_TRUE(clockless.readRaw(raw).is(Err::CONVERSION_NOT_READY));
  TEST_ASSERT_TRUE(clockless.service(6020U).ok());
  TEST_ASSERT_TRUE(clockless.readRaw(raw).ok());

  // A synchronous call without a clock forgets no reading and adds none.
  FakeBus idle;
  ADS1115::ADS1115 single;
  Config cfg = makeConfig(idle);
  cfg.nowMs = nullptr;
  bool ready = false;
  TEST_ASSERT_TRUE(single.begin(cfg).ok());
  TEST_ASSERT_TRUE(single.shutdown().ok());
  TEST_ASSERT_TRUE(single.startConversion().inProgress());
  TEST_ASSERT_TRUE(single.service(4294967280U).ok());
  TEST_ASSERT_TRUE(single.service(4294967290U).ok());
  TEST_ASSERT_TRUE(single.readConversionReady(ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_TRUE(single.recover().ok());
  TEST_ASSERT_TRUE(single.startConversion().inProgress());
  TEST_ASSERT_TRUE(single.service(4294967285U).ok());
  TEST_ASSERT_TRUE(single.service(4294967295U).ok());
  TEST_ASSERT_TRUE(single.readConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
}

// A replay that finds other settings than the verified ones cannot fall back to
// the old trust when it ends early. Only the OS bit may differ: a busy one is no
// drift, but the replay then has to stop the chip first.
void test_early_end_after_seen_drift_never_restores_the_trust() {
  enum : uint8_t { BY_CANCEL = WRONG_DATA + 1U, BY_DEADLINE, ENDS };
  enum : uint8_t { PLAIN, CHANNEL_READ, CONTINUOUS, INITIALIZE, SETUPS };
  enum : uint8_t { OS_BUSY = cmd::BIT_OS, RESET, MATCHING, DRIFTS };
  for (uint8_t drift = 0; drift < DRIFTS; ++drift) {
    const bool drifted = drift != OS_BUSY && drift != MATCHING;
    for (uint8_t setup = 0; setup < SETUPS; ++setup) {
      for (uint8_t end = ADDRESS_NACK; end < ENDS; ++end) {
        for (uint32_t stopAfter = 1U;; ++stopAfter) {
          FakeBus bus;
          ADS1115::ADS1115 dev;
          initializeComparator(dev, bus, {-7, 9, ComparatorQueue::ASSERT_1},
                               setup == CONTINUOUS ? Mode::CONTINUOUS : Mode::SINGLE_SHOT);
          bus.modelConversionState = false;
          OperationToken token;
          ChannelRequest request;
          if (setup == CHANNEL_READ) {  // Its MUX and PGA are the verified ones then.
            request.mux = Mux::AIN3_GND;
            request.gain = Gain::FSR_0_512V;
            TEST_ASSERT_TRUE(
                dev.startRead(request, bus.nowMs, bus.nowMs + 500U, token).inProgress());
            TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
          }
          const uint32_t generation = dev.configurationGeneration();
          if (drift == RESET) {  // Nobody reported it.
            bus.reg[cmd::REG_CONFIG] = 0x8583U;
            bus.reg[cmd::REG_LO_THRESH] = 0x8000U;
            bus.reg[cmd::REG_HI_THRESH] = 0x7FFFU;
          } else if (drift != MATCHING) {
            bus.reg[cmd::REG_CONFIG] ^= static_cast<uint16_t>(1U << drift);
          }
          const uint16_t seen = bus.reg[cmd::REG_CONFIG];
          TEST_ASSERT_TRUE(dev.probe().ok());  // The public probe judges nothing.
          assertTrust(dev, ConfigurationState::VERIFIED);

          const uint32_t limitMs = bus.nowMs + 100000U;
          TEST_ASSERT_TRUE((setup == INITIALIZE
                                ? dev.startInitialize(bus.nowMs, limitMs, token)
                                : dev.startRecover(bus.nowMs, limitMs, token)).inProgress());
          const uint32_t base = bus.transfers;
          if (end <= WRONG_DATA) {
            bus.faultKind = end;
            bus.faultOnTransfer = base + stopAfter + 1U;
          }
          while (dev.jobActive() && bus.transfers - base < stopAfter) {
            (void)dev.poll(bus.nowMs, 1U);
            bus.nowMs += 10U;
          }
          if (stopAfter == 1U) {
            assertTrust(dev, ConfigurationState::APPLYING);
          }
          if (end == BY_CANCEL) {
            (void)dev.cancelActiveOperation();
          } else if (end == BY_DEADLINE) {
            bus.nowMs = limitMs;
          }
          const OperationResult result = finishOwner(dev, bus, token);
          bus.faultOnTransfer = 0U;
          if (dev.configurationState() == ConfigurationState::VERIFIED) {
            TEST_ASSERT_TRUE(cacheMatchesChip(dev, bus));
          }
          if (result.status.ok()) {
            break;
          }
          const bool beforeWrites =
              stopAfter == 1U && (end == ADDRESS_NACK || end == BY_CANCEL || end == BY_DEADLINE);
          if (beforeWrites && !drifted) {
            const bool idle = drift == MATCHING && setup != CONTINUOUS;
            assertTrust(dev, idle ? ConfigurationState::VERIFIED : ConfigurationState::UNKNOWN);
            TEST_ASSERT_FALSE(dev.hardwareConfigDirty());
            continue;
          }
          if (beforeWrites) {
            assertDirtyDiagnostic(dev, Err::READBACK_MISMATCH, seen);
          }
          assertTrust(dev, ConfigurationState::UNKNOWN);
          TEST_ASSERT_TRUE(result.hardwareStateUncertain);
          TEST_ASSERT_TRUE(dev.hardwareConfigDirty());
          TEST_ASSERT_EQUAL_UINT32(generation, dev.configurationGeneration());
          const uint32_t transfers = bus.transfers;
          if (drifted) {  // The thresholds are in doubt too.
            TEST_ASSERT_FALSE(dev.setComparatorQueue(ComparatorQueue::ASSERT_2).ok());
          }
          TEST_ASSERT_FALSE(
              dev.startRead(request, bus.nowMs, bus.nowMs + 500U, token).inProgress());
          TEST_ASSERT_EQUAL_UINT32(transfers, bus.transfers);

          TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
          TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
          assertTrust(dev, ConfigurationState::VERIFIED);
          TEST_ASSERT_TRUE(cacheMatchesChip(dev, bus));
        }
      }
    }
  }
}

// Whatever reads another CONFIG word than the known one: the chip may have
// restarted, so its thresholds count as lost until a replay. These are the four
// places that compare CONFIG.
void test_seen_config_mismatch_ends_the_threshold_trust() {
  enum Seen : uint8_t { BY_PROBE, BY_SHUTDOWN, BY_READ, BY_READINESS, PLACES };
  const ComparatorCase pairs[] = {{-20, 20, ComparatorQueue::ASSERT_1},
                                  {0, -32768, ComparatorQueue::ASSERT_1}};
  for (uint8_t place = 0; place < PLACES; ++place) {
    for (const ComparatorCase& pair : pairs) {
      for (uint8_t restarted = 0; restarted < 2U; ++restarted) {
        FakeBus bus;
        ADS1115::ADS1115 dev;
        initializeComparator(dev, bus, pair);
        bus.modelConversionState = false;
        OperationToken token;
        const uint32_t limitMs = bus.nowMs + 1000U;
        if (place == BY_PROBE) {
          TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());  // UNKNOWN, not VERIFIED.
          TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, limitMs, token).inProgress());
        } else if (place == BY_SHUTDOWN) {
          TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, limitMs, token).inProgress());
          TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
        } else if (place == BY_READ) {
          TEST_ASSERT_TRUE(
              dev.startRead(ChannelRequest{}, bus.nowMs, limitMs, token).inProgress());
          TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
        } else {
          TEST_ASSERT_TRUE(dev.startConversion().inProgress());
          TEST_ASSERT_TRUE(dev.service(bus.nowMs).ok());
          bus.nowMs += 200U;
        }
        if (restarted != 0U) {
          bus.reg[cmd::REG_CONFIG] = 0x8583U;
          bus.reg[cmd::REG_LO_THRESH] = 0x8000U;
          bus.reg[cmd::REG_HI_THRESH] = 0x7FFFU;
        }
        const Err expected = restarted != 0U ? Err::READBACK_MISMATCH : Err::OK;
        if (place == BY_READINESS) {
          TEST_ASSERT_TRUE(dev.service(bus.nowMs).is(expected));
        } else {
          if (place == BY_PROBE) {
            TEST_ASSERT_FALSE(dev.poll(bus.nowMs, 1U).done);
            (void)dev.cancelActiveOperation();
          }
          TEST_ASSERT_TRUE(
              finishOwner(dev, bus, token).status.is(place == BY_PROBE ? Err::CANCELLED : expected));
        }
        const uint32_t transfers = bus.transfers;
        if (place == BY_PROBE) {
          TEST_ASSERT_TRUE(dev.startConversion().is(restarted != 0U ? Err::CONFIG_UNKNOWN
                                                                    : Err::IN_PROGRESS));
          TEST_ASSERT_EQUAL_UINT32(transfers + (restarted != 0U ? 0U : 1U), bus.transfers);
          continue;
        }
        TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
        TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
        TEST_ASSERT_EQUAL_HEX16(restarted != 0U ? 0x0003U : 0x0000U,
                                bus.reg[cmd::REG_CONFIG] & cmd::MASK_COMP_QUE);
        TEST_ASSERT_TRUE(dev.startConversion().is(restarted != 0U ? Err::CONFIG_UNKNOWN
                                                                  : Err::IN_PROGRESS));
      }
    }
  }
}

// A shutdown proves an idle chip, not its thresholds. After a reset or a reported
// loss only a verified replay allows the next direct start.
void test_shutdown_does_not_replace_the_replay_after_a_lost_state() {
  enum Loss : uint8_t { NOTHING, RESET, AMBIGUOUS_RESET, INVALIDATED, LOSSES };
  const ComparatorQueue queues[] = {ComparatorQueue::DISABLE, ComparatorQueue::ASSERT_1};
  for (uint8_t loss = 0; loss < LOSSES; ++loss) {
    for (const ComparatorQueue queue : queues) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      initializeComparator(dev, bus, {-20, 20, queue});
      if (loss == RESET) {
        TEST_ASSERT_TRUE(dev.generalCallReset().ok());
      } else if (loss == AMBIGUOUS_RESET) {
        bus.writeStatus = Status::Error(Err::I2C_TIMEOUT, "reset", -9);
        bus.applyFailedWrite = true;
        TEST_ASSERT_TRUE(dev.generalCallReset().is(Err::I2C_TIMEOUT));
        bus.writeStatus = Status::Ok();
      } else if (loss == INVALIDATED) {
        TEST_ASSERT_TRUE(dev.invalidateDeviceState().ok());
      }
      OperationToken token;
      TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
      TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
      if (loss == NOTHING) {
        TEST_ASSERT_TRUE(dev.startConversion(Mux::AIN1_GND).inProgress());
        continue;
      }

      for (uint8_t failedReplay = 0; failedReplay < 3U; ++failedReplay) {
        if (failedReplay != 0U) {
          bus.faultKind = ADDRESS_NACK;
          bus.faultOnTransfer = bus.transfers + (failedReplay == 1U ? 1U : 4U);
          TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
          TEST_ASSERT_FALSE(finishOwner(dev, bus, token).status.ok());
          TEST_ASSERT_TRUE(dev.startShutdown(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
          TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
        }
        const uint32_t transfers = bus.transfers;
        TEST_ASSERT_TRUE(dev.startConversion().is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_TRUE(dev.startConversion(Mux::AIN1_GND).is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_TRUE(dev.setMode(Mode::CONTINUOUS).is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_TRUE(dev.writeConfig(0xC583U).is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_TRUE(dev.writeConfig(0x0483U).is(Err::CONFIG_UNKNOWN));
        TEST_ASSERT_EQUAL_UINT32(transfers, bus.transfers);
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::SINGLE_SHOT),
                                static_cast<uint8_t>(dev.getMode()));
        assertTrust(dev, ConfigurationState::UNKNOWN);
      }
      if (queue == ComparatorQueue::DISABLE) {
        TEST_ASSERT_TRUE(dev.setGain(Gain::FSR_1_024V).ok());  // This starts nothing.
      }
      TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, 0x8583U).ok());

      TEST_ASSERT_TRUE(dev.startRecover(bus.nowMs, bus.nowMs + 1000U, token).inProgress());
      TEST_ASSERT_TRUE(finishOwner(dev, bus, token).status.ok());
      TEST_ASSERT_TRUE(cacheMatchesChip(dev, bus));
      TEST_ASSERT_TRUE(dev.startConversion().inProgress());
    }
  }
}

// Latest reads in every millisecond must not push the end of the settling away,
// and they must not make an old value count as fresh.
void test_clockless_latest_reads_do_not_stop_the_settling() {
  const uint32_t starts[] = {100U, 100000U, 4294967290U};
  for (const uint32_t startMs : starts) {
    for (uint8_t change = 0; change < 3U; ++change) {
      FakeBus bus;
      ADS1115::ADS1115 dev;
      Config cfg = makeConfig(bus);
      cfg.nowMs = nullptr;
      cfg.mode = Mode::CONTINUOUS;
      cfg.dataRate = change == 0U ? DataRate::SPS_128 : DataRate::SPS_8;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      uint32_t settleMs = 20U;
      if (change != 0U) {
        // One 8 SPS conversion can still run, then one with 860 SPS: 140 + 3 ms.
        if (change == 2U) {
          TEST_ASSERT_TRUE(dev.service(startMs - 5000U).ok());
          TEST_ASSERT_TRUE(dev.service(startMs - 1000U).ok());
          TEST_ASSERT_TRUE(dev.service(startMs - 500U).ok());
        }
        TEST_ASSERT_TRUE(dev.setDataRate(DataRate::SPS_860).ok());
        settleMs = 143U;
      }
      resetIoCounters(bus);
      int16_t raw = 0;
      bool ready = true;
      TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
      for (uint32_t ms = 0; ms < settleMs; ++ms) {
        TEST_ASSERT_TRUE(dev.service(startMs + ms).ok());
        TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
        TEST_ASSERT_TRUE(dev.readLatestRaw(raw).ok());
        if (ms == 3U) {
          // A failed recovery has no reading of its own.
          bus.failReadOnCall = bus.readCalls + 1U;
          TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_ERROR));
        }
      }
      TEST_ASSERT_TRUE(dev.service(startMs + settleMs).ok());
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_FALSE(ready);
      TEST_ASSERT_TRUE(dev.readRaw(raw).ok());

      // A fresh value still needs a full period after the last read.
      const uint32_t periodMs = dev.getConversionTimeMs();
      const uint32_t readMs = startMs + settleMs + 1U;
      TEST_ASSERT_TRUE(dev.service(readMs).ok());
      TEST_ASSERT_TRUE(dev.service(readMs + periodMs - 1U).ok());
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_FALSE(ready);
      TEST_ASSERT_TRUE(dev.service(readMs + periodMs).ok());
      TEST_ASSERT_TRUE(dev.readConversionReady(ready).ok());
      TEST_ASSERT_TRUE(ready);

      // After a replay the settling starts again, with the next service() call.
      OperationToken token;
      uint32_t pollMs = readMs + 1000U;
      TEST_ASSERT_TRUE(dev.startRecover(pollMs, pollMs + 1000U, token).inProgress());
      while (!dev.poll(pollMs, 1U).done) {
        pollMs += 10U;
      }
      OperationResult result;
      TEST_ASSERT_TRUE(dev.takeResult(token, result).ok());
      TEST_ASSERT_TRUE(result.status.ok());
      TEST_ASSERT_TRUE(dev.readRaw(raw).is(Err::CONVERSION_NOT_READY));
    }
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_example_bus_clear_releases_lines_and_bounds_stuck_clock);
  RUN_TEST(test_status_ok);
  RUN_TEST(test_status_error);
  RUN_TEST(test_status_in_progress);
  RUN_TEST(test_status_taxonomy_additions_are_append_only);
  RUN_TEST(test_all_legal_addresses_route_compatibility_and_owner_transport);
  RUN_TEST(test_unclassified_write_failures_preserve_error_health_and_uncertainty);
  RUN_TEST(test_write_config_recovery_replays_the_successfully_committed_profile);
  RUN_TEST(test_wrong_poll_facade_reports_completed_pending_job_without_consuming_result);
  RUN_TEST(test_recovery_quiesces_raw_and_ambiguous_config_starts_before_profile_replay);
  RUN_TEST(test_readback_rate_and_mode_drift_requires_slowest_abandon_and_idle_recovery);
  RUN_TEST(test_recovery_idle_preflight_failures_never_commit_and_remain_recoverable);
  RUN_TEST(test_recovery_idle_preflight_frozen_owner_clock_cannot_publish_success);
  RUN_TEST(test_synchronous_recovery_without_clock_leaves_owner_continuation_available);
  RUN_TEST(test_synchronous_recovery_stalled_clock_keeps_uncertainty_until_owner_cleanup);
  RUN_TEST(test_initialize_and_apply_quiesce_existing_continuous_conversion_before_full_profile);
  RUN_TEST(test_recovery_does_not_trust_stale_idle_immediately_after_uncertain_start);
  RUN_TEST(test_direct_busy_readback_drift_requires_idle_recovery_before_further_conversions);
  RUN_TEST(test_config_defaults);
  RUN_TEST(test_get_settings_snapshot);
  RUN_TEST(test_begin_rejects_missing_callbacks);
  RUN_TEST(test_begin_rejects_i2c_address_boundaries_without_bus_access);
  RUN_TEST(test_begin_rejects_invalid_enum_values_without_bus_access);
  RUN_TEST(test_begin_rejects_invalid_alert_ready_gpio_config_without_bus_access);
  RUN_TEST(test_invalid_begin_preserves_existing_valid_binding);
  RUN_TEST(test_failed_begin_probe_keeps_valid_candidate_binding_for_retry);
  RUN_TEST(test_vectors_health_limit_zero_never_shows_offline);
  RUN_TEST(test_begin_success_sets_ready_and_counters);
  RUN_TEST(test_begin_strict_readback_success_masks_config_os_bit);
  RUN_TEST(test_begin_strict_readback_mismatch_fails_without_initializing_and_preserves_dirty);
  RUN_TEST(test_begin_strict_low_threshold_readback_mismatch_reports_observed_detail);
  RUN_TEST(test_begin_strict_high_threshold_readback_mismatch_reports_observed_detail);
  RUN_TEST(test_begin_failure_after_first_apply_write_preserves_dirty_diagnostic);
  RUN_TEST(test_begin_partial_write_failure_preserves_dirty_address);
  RUN_TEST(test_begin_failure_after_second_apply_write_preserves_dirty_diagnostic);
  RUN_TEST(test_begin_failure_on_third_apply_write_preserves_original_status_and_dirty);
  RUN_TEST(test_begin_strict_readback_transport_failure_after_writes_preserves_dirty_diagnostic);
  RUN_TEST(test_successful_begin_clears_prior_failed_begin_dirty_diagnostic);
  RUN_TEST(test_failed_begin_dirty_survives_later_probe_failure);
  RUN_TEST(test_recover_strict_readback_success_clears_dirty);
  RUN_TEST(test_recover_success_clears_dirty_address);
  RUN_TEST(test_recover_strict_readback_mismatch_keeps_dirty_and_preserves_error);
  RUN_TEST(test_recover_strict_low_threshold_mismatch_keeps_dirty_and_preserves_error);
  RUN_TEST(test_recover_strict_high_threshold_mismatch_keeps_dirty_and_preserves_error);
  RUN_TEST(test_recover_strict_readback_transport_failure_keeps_dirty_and_preserves_error);
  RUN_TEST(test_probe_failure_does_not_update_health);
  RUN_TEST(test_probe_before_begin_returns_not_initialized_without_bus_access);
  RUN_TEST(test_probe_after_end_returns_not_initialized_without_bus_access);
  RUN_TEST(test_probe_maps_i2c_nack_addr_to_device_not_found);
  RUN_TEST(test_probe_preserves_distinct_i2c_errors);
  RUN_TEST(test_recover_probe_failure_updates_passive_health_diagnostics);
  RUN_TEST(test_recover_success_after_tracked_probe_failure_returns_ready);
  RUN_TEST(test_tracked_failure_reaches_passive_offline_diagnostic_threshold);
  RUN_TEST(test_passive_offline_diagnostic_does_not_gate_authorized_read);
  RUN_TEST(test_pending_conversion_busy_precedes_passive_offline_diagnostic_without_bus_access);
  RUN_TEST(test_passive_offline_diagnostic_allows_cached_readiness_without_bus_access);
  RUN_TEST(test_passive_offline_diagnostic_allows_due_conversion_service);
  RUN_TEST(test_partial_recover_success_resets_offline_then_failure_degrades);
  RUN_TEST(test_tracked_read_preserves_distinct_i2c_errors_and_updates_health);
  RUN_TEST(test_tracked_write_preserves_distinct_i2c_errors_and_updates_health);
  RUN_TEST(test_start_conversion_in_continuous_mode_returns_unsupported_operation);
  RUN_TEST(test_start_conversion_while_single_shot_pending_returns_busy_without_bus_access);
  RUN_TEST(test_single_shot_timing_wraparound_reaches_ready);
  RUN_TEST(test_single_shot_raw_read_consumes_ready_before_voltage_read);
  RUN_TEST(test_read_conversion_ready_propagates_i2c_failure);
  RUN_TEST(test_conversion_ready_convenience_returns_false_on_failure);
  RUN_TEST(test_conversion_ready_status_alias_preserves_transport_error);
  RUN_TEST(test_service_returns_ready_poll_failure_and_updates_health);
  RUN_TEST(test_tick_discards_status_but_updates_health_on_ready_poll_failure);
  RUN_TEST(test_no_clock_direct_readiness_waits_for_service_timebase);
  RUN_TEST(test_no_clock_alert_ready_pin_uses_external_service_timebase);
  RUN_TEST(test_no_clock_health_timestamps_are_marked_unavailable);
  RUN_TEST(test_read_raw_propagates_ready_poll_failure);
  RUN_TEST(test_read_raw_reconstructs_signed_conversion_register);
  RUN_TEST(test_single_shot_bypass_preserves_due_poll_for_direct_and_owner_restart);
  RUN_TEST(test_single_shot_early_bypasses_preserve_busy_and_original_gate_across_wrap);
  RUN_TEST(test_single_shot_bypass_keeps_external_service_time_and_detects_drift);
  RUN_TEST(test_single_shot_failed_bypass_preserves_output_and_timer);
  RUN_TEST(test_continuous_rate_increase_waits_for_old_and_new_periods);
  RUN_TEST(test_continuous_rapid_changes_carry_only_the_old_remainder);
  RUN_TEST(test_continuous_early_reads_keep_settling_and_latest_read_boundaries);
  RUN_TEST(test_continuous_rate_changes_gate_cached_ready_and_asserted_alert);
  RUN_TEST(test_continuous_rate_change_uses_post_write_clock_across_wrap);
  RUN_TEST(test_continuous_clockless_rate_change_arms_on_service);
  RUN_TEST(test_continuous_clockless_rewrite_credits_only_serviced_time);
  RUN_TEST(test_continuous_config_failure_and_raw_write_keep_recovery_contract);
  RUN_TEST(test_continuous_stopped_before_failed_replay_or_cancel_cannot_report_fresh);
  RUN_TEST(test_continuous_restart_after_cancelled_stop_discards_old_settling_time);
  RUN_TEST(test_continuous_readiness_waits_for_data_rate_interval);
  RUN_TEST(test_tick_marks_continuous_ready_without_config_poll_after_interval);
  RUN_TEST(test_continuous_read_latest_raw_returns_without_fresh_wait);
  RUN_TEST(test_read_blocking_continuous_is_rejected_without_bus_access);
  RUN_TEST(test_continuous_blocking_rejection_precedes_diagnostic_transport_error);
  RUN_TEST(test_single_shot_elapsed_os_busy_remains_not_ready);
  RUN_TEST(test_alert_ready_pin_path_does_not_poll_config_register);
  RUN_TEST(test_poll_single_shot_max_one_wait_gate_and_raw_result);
  RUN_TEST(test_poll_single_shot_budget_two_reads_ready_and_conversion);
  RUN_TEST(test_poll_single_shot_repeated_zero_budget_does_not_advance_or_touch_bus);
  RUN_TEST(test_poll_single_shot_large_budget_is_bounded_and_poll_after_complete_is_stable);
  RUN_TEST(test_poll_single_shot_ready_transport_failure_propagates);
  RUN_TEST(test_start_apply_config_job_in_continuous_mode_is_supported);
  RUN_TEST(test_start_apply_config_job_rejects_active_single_shot_conversion);
  RUN_TEST(test_poll_apply_config_continuous_mode_finishes_with_continuous_timing_state);
  RUN_TEST(test_poll_apply_config_budget_and_strict_readback);
  RUN_TEST(test_poll_apply_config_zero_budget_and_large_budget_clamp);
  RUN_TEST(test_compatibility_staged_jobs_restart_after_terminal_result_ack);
  RUN_TEST(test_wrong_job_poller_returns_busy_without_advancing_or_touching_bus);
  RUN_TEST(test_cancel_job_publishes_terminal_result_before_restart);
  RUN_TEST(test_active_job_service_advances_one_step_and_other_public_i2c_apis_stay_blocked);
  RUN_TEST(test_active_job_preserves_invalid_param_precedence_without_bus_access);
  RUN_TEST(test_end_while_job_active_clears_job_and_later_poll_is_not_initialized);
  RUN_TEST(test_start_single_shot_rejects_invalid_mux_without_bus_access);
  RUN_TEST(test_poll_single_shot_uncertain_write_failure_reconciles_bus_silently);
  RUN_TEST(test_poll_single_shot_first_write_address_nack_keeps_clean);
  RUN_TEST(test_poll_single_shot_first_write_timeout_requires_idle_reconciliation);
  RUN_TEST(test_poll_single_shot_conversion_read_failure_updates_health_without_dirty);
  RUN_TEST(test_poll_apply_config_first_write_address_nack_keeps_clean);
  RUN_TEST(test_poll_apply_config_readback_mismatch_keeps_dirty_and_preserves_status);
  RUN_TEST(test_poll_apply_config_partial_failure_marks_dirty);
  RUN_TEST(test_poll_apply_config_first_write_failure_marks_dirty);
  RUN_TEST(test_config_setters_write_expected_config_bits);
  RUN_TEST(test_public_setters_reject_invalid_enum_values_without_bus_access);
  RUN_TEST(test_write_config_normalizes_datasheet_pga_aliases_for_0_256v);
  RUN_TEST(test_threshold_writes_commit_cache_after_both_registers_succeed);
  RUN_TEST(test_thresholds_accept_and_reconstruct_int16_boundaries);
  RUN_TEST(test_threshold_diagnostic_read_invalidates_full_profile_trust);
  RUN_TEST(test_lsb_voltage_for_all_gain_ranges);
  RUN_TEST(test_raw_to_voltage_for_all_gain_ranges_and_representative_codes);
  RUN_TEST(test_set_gain_does_not_commit_cache_on_write_failure);
  RUN_TEST(test_config_only_setters_roll_back_each_cached_field_on_write_failure);
  RUN_TEST(test_start_conversion_with_mux_rolls_back_cache_but_remains_active_when_ambiguous);
  RUN_TEST(test_set_thresholds_does_not_commit_cache_on_write_failure);
  RUN_TEST(test_set_thresholds_second_write_failure_preserves_cache_and_dirty_reason);
  RUN_TEST(test_comparator_setter_does_not_commit_cache_on_write_failure);
  RUN_TEST(test_comparator_setters_roll_back_each_cached_field_on_write_failure);
  RUN_TEST(test_disable_comparator_rolls_back_queue_on_write_failure);
  RUN_TEST(test_enable_conversion_ready_pin_rolls_back_cache_on_write_failure);
  RUN_TEST(test_enable_conversion_ready_pin_partial_failure_rolls_back_cache_and_dirty_reason);
  RUN_TEST(test_apply_config_failure_on_first_write_marks_hardware_dirty);
  RUN_TEST(test_apply_config_failure_on_second_write_marks_hardware_dirty);
  RUN_TEST(test_apply_config_failure_on_third_write_marks_hardware_dirty);
  RUN_TEST(test_set_thresholds_second_write_failure_marks_hardware_dirty);
  RUN_TEST(test_set_thresholds_first_write_failure_marks_hardware_dirty);
  RUN_TEST(test_enable_conversion_ready_pin_partial_failure_marks_hardware_dirty);
  RUN_TEST(test_recover_success_clears_hardware_dirty_after_full_resync);
  RUN_TEST(test_successful_config_only_setter_does_not_clear_prior_dirty);
  RUN_TEST(test_failed_config_only_setter_preserves_prior_dirty_reason);
  RUN_TEST(test_failed_config_only_setter_marks_dirty_when_clean);
  RUN_TEST(test_failed_config_only_setter_address_nack_keeps_clean);
  RUN_TEST(test_failed_write_config_marks_dirty_when_clean);
  RUN_TEST(test_failed_shutdown_marks_dirty_when_clean);
  RUN_TEST(test_failed_start_conversion_mux_override_marks_dirty_when_clean);
  RUN_TEST(test_failed_config_and_comparator_setters_preserve_prior_dirty_reason);
  RUN_TEST(test_invalid_raw_register_is_rejected_without_bus_access);
  RUN_TEST(test_write_conversion_register_is_rejected_as_read_only);
  RUN_TEST(test_raw_config_write_marks_hardware_config_dirty_without_cache_commit);
  RUN_TEST(test_raw_low_threshold_write_marks_hardware_config_dirty_without_cache_commit);
  RUN_TEST(test_raw_high_threshold_write_marks_hardware_config_dirty_without_cache_commit);
  RUN_TEST(test_write_register_alias_marks_hardware_config_dirty_without_cache_commit);
  RUN_TEST(test_failed_raw_write_marks_hardware_config_dirty_with_transport_error);
  RUN_TEST(test_passive_offline_diagnostic_allows_authorized_raw_write);
  RUN_TEST(test_recover_success_clears_raw_register_dirty_after_full_resync);
  RUN_TEST(test_recover_raw_dirty_requires_verified_readback_before_clear);
  RUN_TEST(test_failed_recover_probe_preserves_raw_register_dirty_reason);
  RUN_TEST(test_failed_recover_partial_apply_keeps_raw_register_dirty_visible);
  RUN_TEST(test_read_blocking_stalled_clock_enters_bus_silent_reconciliation);
  RUN_TEST(test_read_blocking_rejects_invalid_timeout_without_starting_conversion);
  RUN_TEST(test_read_blocking_success_uses_cooperative_yield_cadence);
  RUN_TEST(test_read_blocking_tolerates_repeated_same_tick_before_clock_advances);
  RUN_TEST(test_read_blocking_rejects_joining_existing_direct_conversion_without_bus_access);
  RUN_TEST(test_read_blocking_times_out_with_advancing_clock_while_os_busy);
  RUN_TEST(test_read_blocking_propagates_ready_poll_transport_error);
  RUN_TEST(test_read_blocking_requires_now_ms_without_starting_conversion);
  RUN_TEST(test_read_blocking_voltage_requires_now_ms_without_starting_conversion);
  RUN_TEST(test_scaled_reads_report_lifecycle_and_continuous_mode_preconditions);
  RUN_TEST(test_raw_transport_rejects_invalid_buffers);
  RUN_TEST(test_bus_silent_end_then_register_access_does_not_touch_bus);
  RUN_TEST(test_shutdown_success_writes_single_shot_mode_and_keeps_initialized);
  RUN_TEST(test_shutdown_returns_original_transport_error);
  RUN_TEST(test_shutdown_proceeds_when_passive_health_is_offline);
  RUN_TEST(test_end_ignores_shutdown_write_failure_and_uninitializes);
  RUN_TEST(test_end_while_offline_does_not_touch_bus);
  RUN_TEST(test_owner_safe_pure_helpers_cover_boundaries_and_exact_units);
  RUN_TEST(test_owner_safe_profile_validation_boundaries);
  RUN_TEST(test_owner_rebind_preserves_address_on_invalid_or_busy_candidate);
  RUN_TEST(test_owner_safe_bind_and_unbind_are_zero_i2c);
  RUN_TEST(test_owner_safe_initialize_uses_one_transfer_polls_and_commits_generation_after_readback);
  RUN_TEST(test_owner_safe_initialize_readback_failure_keeps_generation_zero_and_unknown);
  RUN_TEST(test_owner_safe_poll_clamps_callback_timeout_to_deadline_remaining);
  RUN_TEST(test_owner_safe_multi_callback_poll_partitions_remaining_deadline_budget);
  RUN_TEST(test_owner_safe_reinitialize_and_rebind_reject_active_direct_conversion);
  RUN_TEST(test_owner_safe_initialize_cancel_after_each_pending_stage_is_bus_silent);
  RUN_TEST(test_owner_safe_tokened_read_publishes_atomic_sample_exactly_once);
  RUN_TEST(test_owner_safe_deadline_is_wrap_safe_and_reconciles_without_i2c);
  RUN_TEST(test_owner_safe_cancel_before_io_is_terminal_and_bus_silent);
  RUN_TEST(test_owner_safe_cancel_after_confirmed_start_waits_bus_silently_and_blocks_restart);
  RUN_TEST(test_owner_safe_cancel_after_ambiguous_start_preserves_transport_error);
  RUN_TEST(test_owner_safe_ambiguous_delayed_start_uses_post_callback_quiet_interval);
  RUN_TEST(test_owner_safe_cancel_after_ready_verification_discards_sample_without_dirtying);
  RUN_TEST(test_owner_safe_profile_cancel_after_each_pending_stage_marks_effects_unknown);
  RUN_TEST(test_owner_safe_apply_profile_success_commits_candidate_snapshot_and_generation);
  RUN_TEST(test_owner_safe_tokened_shutdown_verifies_idle_and_publishes_result);
  RUN_TEST(test_owner_safe_recover_initializes_bound_driver_after_failed_initialize);
  RUN_TEST(test_owner_safe_sample_result_sets_positive_and_negative_code_limit_flags);
  RUN_TEST(test_owner_safe_dirty_configuration_blocks_typed_read_until_verified_recover);
  RUN_TEST(test_owner_safe_direct_mutations_are_blocked_during_conversion);
  RUN_TEST(test_owner_safe_health_is_passive_and_recovery_transport_is_not_offline_gated);
  RUN_TEST(test_threshold_observer_does_not_poison_cached_recovery_profile);
  RUN_TEST(test_owner_ready_poll_retry_is_data_rate_bounded);
  RUN_TEST(test_owner_initialize_nack_maps_result_but_tracks_transport_error);
  RUN_TEST(test_conversion_ready_accepts_all_datasheet_valid_encodings);
  RUN_TEST(test_legacy_idle_poll_facades_report_no_result_without_i2c);
  RUN_TEST(test_get_applied_profile_leaves_output_unchanged_when_unbound);
  RUN_TEST(test_conversion_timestamp_accepts_uint32_max_as_real_time);
  RUN_TEST(test_no_clock_continuous_service_arms_uint32_max_without_sentinel_collision);
  RUN_TEST(test_blocking_read_allows_more_than_1024_same_tick_polls);
  RUN_TEST(test_shutdown_tracks_applying_and_commits_desired_single_shot_mode);
  RUN_TEST(test_shutdown_definite_prewrite_failure_restores_verified_state);
  RUN_TEST(test_fake_transport_checks_address_and_models_read_time);
  RUN_TEST(test_continuous_deasserted_alert_pin_falls_back_to_elapsed_readiness);
  RUN_TEST(test_direct_start_timing_uses_post_callback_timestamp);
  RUN_TEST(test_owner_start_wait_uses_post_callback_boundary_across_wrap);
  RUN_TEST(test_direct_ready_failure_releases_latch_and_allows_recover);
  RUN_TEST(test_direct_ready_mismatch_retains_uncertainty_until_verified_recover);
  RUN_TEST(test_reset_io_counters_clears_sticky_fault_controls);
  RUN_TEST(test_slow_read_callback_cannot_cross_owner_deadline_into_writes);
  RUN_TEST(test_shutdown_without_clock_handles_only_provably_idle_profile);
  RUN_TEST(test_shutdown_uses_slowest_idle_guard_when_configuration_is_untrusted);
  RUN_TEST(test_owner_shutdown_persistent_busy_times_out_then_reconciles_bus_silently);
  RUN_TEST(test_synchronous_shutdown_stalled_clock_requires_owner_reconciliation);
  RUN_TEST(test_raw_write_address_nack_does_not_dirty_clean_state);
  RUN_TEST(test_owner_apply_deadline_reports_timed_out_job_state);
  RUN_TEST(test_threshold_drift_counts_when_the_second_read_fails);
  RUN_TEST(test_threshold_drift_sets_the_dirty_diagnostic_for_each_register);
  RUN_TEST(test_queue_enable_refuses_unusable_retained_thresholds);
  RUN_TEST(test_queue_enable_accepts_ordered_and_ready_thresholds);
  RUN_TEST(test_threshold_update_order_never_exposes_an_unusable_pair);
  RUN_TEST(test_untrusted_shutdown_keeps_the_last_verified_record);
  RUN_TEST(test_blocking_read_stall_keeps_the_ambiguous_start_error);
  RUN_TEST(test_shutdown_stall_keeps_the_verification_error);
  RUN_TEST(test_unverified_continuous_apply_reconciles_after_cancel_and_deadline);
  RUN_TEST(test_apply_readback_that_shows_conversion_blocks_a_direct_start);
  RUN_TEST(test_apply_readback_transport_failure_is_no_conversion_evidence);
  RUN_TEST(test_example_wire_result_two_is_a_general_error);
  RUN_TEST(test_recover_before_its_first_write_ends_without_a_quiet_interval);
  RUN_TEST(test_vectors_deadline_counts_from_the_start);
  RUN_TEST(test_vectors_absolute_deadline_becomes_a_limit);
  RUN_TEST(test_vectors_job_end_keeps_first_and_first_later_error);
  RUN_TEST(test_vectors_wait_covers_clock_steps_plus_one);
  RUN_TEST(test_clock_step_is_validated_and_reaches_every_quiet_interval);
  RUN_TEST(test_synchronous_calls_finish_with_a_coarse_clock);
  RUN_TEST(test_quiet_waits_end_after_a_gap_past_the_half_range);
  RUN_TEST(test_direct_wait_ignores_an_older_reading);
  RUN_TEST(test_vectors_sample_ready_again_only_from_the_chip);
  RUN_TEST(test_failed_read_allows_a_new_start_and_a_new_continuous_wait);
  RUN_TEST(test_direct_wait_for_a_stuck_busy_device_ends_with_timeout);
  RUN_TEST(test_invalidate_device_state_blocks_use_until_recovery);
  RUN_TEST(test_refused_calls_leave_the_whole_driver_state_unchanged);
  RUN_TEST(test_command_table_matches_the_data_sheet);
  RUN_TEST(test_every_field_value_reaches_config_and_the_next_one_is_refused);
  RUN_TEST(test_synchronous_calls_finish_with_the_largest_clock_step);
  RUN_TEST(test_stalled_clock_count_follows_the_clock_step);
  RUN_TEST(test_direct_busy_limit_follows_the_clock_step);
  RUN_TEST(test_zero_budget_is_silent_at_all_eleven_transfer_states);
  RUN_TEST(test_poll_never_exceeds_the_transfer_budget);
  RUN_TEST(test_health_counters_saturate);
  RUN_TEST(test_vectors_health_counts_only_transfers);
  RUN_TEST(test_typed_setters_drop_trust_until_a_verified_replay);
  RUN_TEST(test_probe_changes_neither_trust_nor_dirty_state);
  RUN_TEST(test_first_write_nack_keeps_trust);
  RUN_TEST(test_apply_deadline_after_each_write_leaves_unknown_state);
  RUN_TEST(test_failed_verification_of_a_continuous_apply_needs_an_idle_preflight);
  RUN_TEST(test_every_wait_works_across_the_clock_wrap);
  RUN_TEST(test_identities_skip_zero_at_rollover);
  RUN_TEST(test_initialize_stops_a_converting_chip_first);
  RUN_TEST(test_apply_refuses_another_legal_address);
  RUN_TEST(test_comparator_profile_matrix);
  RUN_TEST(test_set_thresholds_refuses_unordered_pairs);
  RUN_TEST(test_owner_read_uses_every_multiplexer_code);
  RUN_TEST(test_two_live_drivers_on_one_bus_stay_independent);
  RUN_TEST(test_vectors_unknown_effect_of_a_setting);
  RUN_TEST(test_vectors_wire_short_read);
  RUN_TEST(test_vectors_each_conversion_is_read_once);
  RUN_TEST(test_two_live_drivers_keep_their_own_waits_and_reasons);
  RUN_TEST(test_drift_seen_by_the_readiness_poll_needs_an_idle_preflight);
  RUN_TEST(test_vectors_changed_setting_drops_the_waiting_value);
  RUN_TEST(test_general_call_reset_needs_a_verified_replay);
  RUN_TEST(test_general_call_reset_failure_classes);
  RUN_TEST(test_general_call_reset_concerns_every_driver_on_the_bus);
  RUN_TEST(test_alert_response_decodes_the_answer);
  RUN_TEST(test_continuous_read_raw_waits_for_the_present_settings);
  RUN_TEST(test_continuous_read_raw_is_not_starved_by_latest_reads);
  RUN_TEST(test_continuous_read_raw_refuses_an_uncertain_state);
  RUN_TEST(test_continuous_read_raw_without_a_clock_hook);
  RUN_TEST(test_apply_switches_a_running_comparator_off_before_the_thresholds);
  RUN_TEST(test_switching_the_comparator_off_does_not_start_conversions);
  RUN_TEST(test_idle_preflight_keeps_the_comparator_off);
  RUN_TEST(test_apply_with_a_wrong_threshold_readback_leaves_the_comparator_off);
  RUN_TEST(test_threshold_update_after_an_ambiguous_one_needs_a_known_pair);
  RUN_TEST(test_threshold_update_after_an_address_nack_is_possible);
  RUN_TEST(test_threshold_update_without_a_safe_order_is_refused_while_running);
  RUN_TEST(test_partly_applied_thresholds_refuse_every_comparator_start);
  RUN_TEST(test_shutdown_keeps_only_a_proven_comparator);
  RUN_TEST(test_no_end_of_any_job_leaves_an_unusable_comparator);
  RUN_TEST(test_unverified_start_records_its_reason);
  RUN_TEST(test_older_reading_starts_no_wait);
  RUN_TEST(test_older_reading_moves_no_running_wait);
  RUN_TEST(test_early_end_after_seen_drift_never_restores_the_trust);
  RUN_TEST(test_seen_config_mismatch_ends_the_threshold_trust);
  RUN_TEST(test_shutdown_does_not_replace_the_replay_after_a_lost_state);
  RUN_TEST(test_clockless_latest_reads_do_not_stop_the_settling);
  return UNITY_END();
}
