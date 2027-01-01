// Registers, conversion times and faults of an ADS1115, behind the I2C callbacks of the driver.
// Used by the driver tests and by the console test.
#pragma once

#include "ADS1115/ADS1115.h"

using namespace ADS1115;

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
  uint16_t modeledConfig = 0;                    // Settings of the conversion that runs now.
  void (*convert)(FakeBus& bus) = nullptr;       // Puts the result of modeledConfig into reg[0].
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

inline uint32_t fakeConversionTimeMs(uint16_t config) {
  const DataRate rate = static_cast<DataRate>(
      (config & cmd::MASK_DR) >> cmd::BIT_DR);
  return (worstCaseConversionTimeUs(rate) + 999U) / 1000U;
}

inline void updateFakeConversionState(FakeBus& bus) {
  if (!bus.modelConversionState || !bus.modeledConversionActive ||
      static_cast<int32_t>(bus.nowMs - bus.modeledConversionCompleteMs) < 0) {
    return;
  }
  const bool stops = bus.modeledStopAfterConversion ||
                     (bus.reg[cmd::REG_CONFIG] & cmd::MASK_MODE) != cmd::MODE_CONTINUOUS;
  if (!stops && bus.nowMs - bus.modeledConversionCompleteMs >=
                    fakeConversionTimeMs(bus.reg[cmd::REG_CONFIG])) {
    bus.modeledConfig = bus.reg[cmd::REG_CONFIG];  // Nobody looked for more than one conversion.
  }
  if (bus.convert != nullptr) {
    bus.convert(bus);
  }
  bus.modeledConfig = bus.reg[cmd::REG_CONFIG];
  if (stops) {
    bus.modeledConversionActive = false;
    bus.modeledStopAfterConversion = false;
    bus.reg[cmd::REG_CONFIG] |= cmd::OS_IDLE;
    return;
  }
  bus.modeledConversionCompleteMs =
      bus.nowMs + fakeConversionTimeMs(bus.reg[cmd::REG_CONFIG]);
  bus.reg[cmd::REG_CONFIG] &= static_cast<uint16_t>(~cmd::MASK_OS);
}

inline void applyFakeConfigWrite(FakeBus& bus, uint16_t value) {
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
    bus.modeledConfig = value;
    bus.reg[cmd::REG_CONFIG] &= static_cast<uint16_t>(~cmd::MASK_OS);
  } else {
    bus.modeledConversionActive = false;
    bus.modeledStopAfterConversion = false;
    bus.reg[cmd::REG_CONFIG] |= cmd::OS_IDLE;
  }
}

inline bool comparatorIsUsable(const FakeBus& bus) {
  const int16_t low = static_cast<int16_t>(bus.reg[cmd::REG_LO_THRESH]);
  const int16_t high = static_cast<int16_t>(bus.reg[cmd::REG_HI_THRESH]);
  return (bus.reg[cmd::REG_CONFIG] & 0x0003U) == 0x0003U || high > low ||
         (low >= 0 && high < 0);
}

inline Status fakeWrite(uint8_t address, const uint8_t* data, size_t len, uint32_t timeoutMs,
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

inline Status fakeWriteRead(uint8_t address, const uint8_t* txData, size_t txLen,
                            uint8_t* rxData, size_t rxLen, uint32_t timeoutMs, void* user) {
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
  if (reg == cmd::REG_CONVERSION && bus->convert != nullptr) {
    bus->alertAnswer = 0;  // Reading the data ends a latched alert.
  }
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

inline Status fakeRead(uint8_t address, uint8_t* rxData, size_t rxLen, uint32_t timeoutMs,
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
