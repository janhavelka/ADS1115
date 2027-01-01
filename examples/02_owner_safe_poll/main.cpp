/// @file main.cpp
/// @brief Externally serialized, transaction-budgeted ADS1115 owner loop.
///
/// This example intentionally keeps the bus, mutex, pins, timeout policy, and
/// scheduling in application code. Each loop pass advances at most one I2C
/// callback and consumes terminal results by operation token.

#include <Arduino.h>
#include <Wire.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "ADS1115/ADS1115.h"

#include "../common/Ads1115Bus.h"
#include "../common/BoardConfig.h"
#include "../common/testkit/testkit_i2c_port.h"

namespace {

constexpr uint32_t TRANSFER_TIMEOUT_MS = 20;
constexpr uint32_t OWNER_SCHEDULING_MARGIN_MS = 5;
// Start write, initial OS read, one bounded OS retry, and conversion read.
constexpr uint32_t READ_CALLBACK_COUNT = 4;
constexpr uint32_t SAMPLE_INTERVAL_MS = 1000;
// 140-ms idle guard + ten 20-ms callbacks + one 18-ms idle retry leaves
// 142 ms for owner scheduling. Rebudget when changing the transport/cadence.
constexpr uint32_t PROFILE_DEADLINE_MS = 500;
constexpr uint8_t MAX_RECOVERY_ATTEMPTS = 2;

/// The bus of all tasks of the application. The wait for the lock counts into the limit of the transfer.
class SharedBus final : public testkit::I2cBus {
 public:
  bool begin() {
    mutex_ = xSemaphoreCreateMutexStatic(&storage_);
    return bus_.begin(board::I2C_SDA, board::I2C_SCL) == 0 && bus_.reset().ok();
  }
  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize,
                              uint32_t limitMs) override {
    return locked(limitMs, [&](uint32_t leftMs) { return bus_.transfer(address, tx, txSize, rx, rxSize, leftMs); });
  }
  testkit::I2cResult probe(uint8_t address, uint32_t limitMs) override {
    return locked(limitMs, [&](uint32_t leftMs) { return bus_.probe(address, leftMs); });
  }
  testkit::I2cReset reset(bool nineOnes = false) override {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const testkit::I2cReset result = bus_.reset(nineOnes);
    xSemaphoreGive(mutex_);
    return result;
  }

 private:
  template <class Action>
  testkit::I2cResult locked(uint32_t limitMs, Action&& action) {
    testkit::I2cResult result;
    result.cause = testkit::I2cCause::Timeout;
    const uint32_t startedAtMs = millis();
    if (xSemaphoreTake(mutex_, testkit::i2cTicks(limitMs, configTICK_RATE_HZ)) != pdTRUE) return result;
    const uint32_t waitedMs = millis() - startedAtMs;
    if (waitedMs < limitMs) result = action(limitMs - waitedMs);
    xSemaphoreGive(mutex_);
    return result;
  }

  testkit::BoardI2c bus_;
  StaticSemaphore_t storage_;
  SemaphoreHandle_t mutex_ = nullptr;
};

SharedBus bus;
ADS1115::ADS1115 adc;
ADS1115::DeviceProfile profile;
ADS1115::OperationToken activeToken;
uint32_t nextSampleAtMs = 0;
uint8_t recoveryAttempts = 0;
bool failed = false;

void fail(const ADS1115::Status& status) {
  Serial.printf("ADS1115 error code=%u detail=%ld: %s\n",
                static_cast<unsigned>(status.code),
                static_cast<long>(status.detail), status.msg);
  failed = true;
}

void startRecovery(uint32_t nowMs, const ADS1115::Status& cause) {
  Serial.printf("ADS1115 operation failed code=%u detail=%ld: %s\n",
                static_cast<unsigned>(cause.code),
                static_cast<long>(cause.detail), cause.msg);
  if (recoveryAttempts >= MAX_RECOVERY_ATTEMPTS) {
    fail(ADS1115::Status::Error(ADS1115::Err::OFFLINE,
                                "Bounded recovery attempts exhausted",
                                recoveryAttempts));
    return;
  }

  recoveryAttempts++;
  ADS1115::Status status = adc.startRecover(
      nowMs, nowMs + PROFILE_DEADLINE_MS, activeToken);
  if (!status.inProgress()) {
    fail(status);
  }
}

void startInitialization(uint32_t nowMs) {
  ADS1115::Status status = adc.startInitialize(
      nowMs, nowMs + PROFILE_DEADLINE_MS, activeToken);
  if (!status.inProgress()) {
    fail(status);
  }
}

void startSample(uint32_t nowMs) {
  ADS1115::ChannelRequest request;
  request.channelId = 1;
  request.mux = ADS1115::Mux::AIN0_GND;
  request.gain = ADS1115::Gain::FSR_2_048V;

  const uint32_t readyRetryMs =
      (ADS1115::worstCaseConversionTimeUs(profile.dataRate) + 7999U) / 8000U;
  const uint32_t durationMs = ADS1115::operationDeadlineMs(
      1, profile.dataRate,
      READ_CALLBACK_COUNT * TRANSFER_TIMEOUT_MS + readyRetryMs +
          OWNER_SCHEDULING_MARGIN_MS);
  ADS1115::Status status = adc.startRead(
      request, nowMs, nowMs + durationMs, activeToken);
  if (!status.inProgress()) {
    startRecovery(nowMs, status);
  }
}

void consumeTerminalResult(uint32_t nowMs) {
  ADS1115::OperationResult result;
  ADS1115::Status status = adc.takeResult(activeToken, result);
  activeToken = ADS1115::OperationToken{};
  if (!status.ok()) {
    fail(status);
    return;
  }
  if (!result.status.ok()) {
    startRecovery(nowMs, result.status);
    return;
  }

  if (result.kind == ADS1115::OperationKind::INITIALIZE ||
      result.kind == ADS1115::OperationKind::RECOVER) {
    recoveryAttempts = 0;
    nextSampleAtMs = nowMs;
    return;
  }
  if (result.kind == ADS1115::OperationKind::READ_SINGLE_SHOT &&
      result.sampleValid) {
    Serial.printf("channel=%u raw=%d uV=%ld cfg=%lu seq=%lu\n",
                  result.sample.channelId, result.sample.rawCode,
                  static_cast<long>(result.sample.microvolts),
                  static_cast<unsigned long>(result.sample.configGeneration),
                  static_cast<unsigned long>(result.sample.sequence));
    recoveryAttempts = 0;
    nextSampleAtMs = nowMs + SAMPLE_INTERVAL_MS;
    return;
  }

  fail(ADS1115::Status::Error(ADS1115::Err::INDETERMINATE,
                              "Unexpected terminal result"));
}

}  // namespace

void setup() {
  Serial.begin(115200);
  if (!bus.begin()) {
    fail(ADS1115::Status::Error(ADS1115::Err::I2C_BUS, "I2C bus did not start"));
    return;
  }

  ADS1115::DriverConfig driverConfig;
  ads1115_bus::connect(driverConfig, bus);
  driverConfig.transferTimeoutMs = TRANSFER_TIMEOUT_MS;

  profile.i2cAddress = board::I2C_ADDRESS;
  profile.defaultMux = ADS1115::Mux::AIN0_GND;
  profile.defaultGain = ADS1115::Gain::FSR_2_048V;
  profile.dataRate = ADS1115::DataRate::SPS_128;
  profile.mode = ADS1115::Mode::SINGLE_SHOT;
  profile.comparator.use = ADS1115::ComparatorUse::OFF;

  const ADS1115::Status status = adc.bind(driverConfig, profile);
  if (!status.ok()) {
    fail(status);
    return;
  }
  startInitialization(millis());
}

void loop() {
  const uint32_t nowMs = millis();
  if (failed) {
    return;
  }

  if (activeToken.valid()) {
    const ADS1115::PollResult progress = adc.poll(nowMs, 1);
    if (progress.done) {
      consumeTerminalResult(nowMs);
    }
    return;
  }

  if (static_cast<int32_t>(nowMs - nextSampleAtMs) >= 0) {
    startSample(nowMs);
  }
}
