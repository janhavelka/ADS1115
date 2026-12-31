/// @file ADS1115.cpp
/// @brief Implementation of ADS1115 driver

#include "ADS1115/ADS1115.h"

#include <algorithm>

namespace ADS1115 {

namespace {

constexpr uint8_t kMinAddress = 0x48;
constexpr uint8_t kMaxAddress = 0x4B;
constexpr uint32_t kMaxClockStepMs = 100;
constexpr uint16_t kConfigReadbackMask =
    cmd::MASK_MUX | cmd::MASK_PGA | cmd::MASK_MODE | cmd::MASK_DR |
    cmd::MASK_COMP_MODE | cmd::MASK_COMP_POL | cmd::MASK_COMP_LAT |
    cmd::MASK_COMP_QUE;

static_assert(cmd::REG_CONVERSION == 0x00 && cmd::REG_CONFIG == 0x01 &&
                  cmd::REG_LO_THRESH == 0x02 && cmd::REG_HI_THRESH == 0x03,
              "ADS1115 register pointers must match the datasheet");
static_assert(cmd::MASK_OS == (uint16_t{1} << cmd::BIT_OS) &&
                  cmd::MASK_MUX == (uint16_t{7} << cmd::BIT_MUX) &&
                  cmd::MASK_PGA == (uint16_t{7} << cmd::BIT_PGA) &&
                  cmd::MASK_MODE == (uint16_t{1} << cmd::BIT_MODE) &&
                  cmd::MASK_DR == (uint16_t{7} << cmd::BIT_DR) &&
                  cmd::MASK_COMP_MODE == (uint16_t{1} << cmd::BIT_COMP_MODE) &&
                  cmd::MASK_COMP_POL == (uint16_t{1} << cmd::BIT_COMP_POL) &&
                  cmd::MASK_COMP_LAT == (uint16_t{1} << cmd::BIT_COMP_LAT) &&
                  cmd::MASK_COMP_QUE == (uint16_t{3} << cmd::BIT_COMP_QUE),
              "ADS1115 field masks and shifts must agree");
static_assert(cmd::MUX_AIN0_AIN1 == (static_cast<uint16_t>(Mux::AIN0_AIN1) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN0_AIN3 == (static_cast<uint16_t>(Mux::AIN0_AIN3) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN1_AIN3 == (static_cast<uint16_t>(Mux::AIN1_AIN3) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN2_AIN3 == (static_cast<uint16_t>(Mux::AIN2_AIN3) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN0_GND == (static_cast<uint16_t>(Mux::AIN0_GND) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN1_GND == (static_cast<uint16_t>(Mux::AIN1_GND) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN2_GND == (static_cast<uint16_t>(Mux::AIN2_GND) << cmd::BIT_MUX) &&
                  cmd::MUX_AIN3_GND == (static_cast<uint16_t>(Mux::AIN3_GND) << cmd::BIT_MUX),
              "MUX enum encodings must match register constants");
static_assert(cmd::PGA_6_144V == (static_cast<uint16_t>(Gain::FSR_6_144V) << cmd::BIT_PGA) &&
                  cmd::PGA_4_096V == (static_cast<uint16_t>(Gain::FSR_4_096V) << cmd::BIT_PGA) &&
                  cmd::PGA_2_048V == (static_cast<uint16_t>(Gain::FSR_2_048V) << cmd::BIT_PGA) &&
                  cmd::PGA_1_024V == (static_cast<uint16_t>(Gain::FSR_1_024V) << cmd::BIT_PGA) &&
                  cmd::PGA_0_512V == (static_cast<uint16_t>(Gain::FSR_0_512V) << cmd::BIT_PGA) &&
                  cmd::PGA_0_256V == (static_cast<uint16_t>(Gain::FSR_0_256V) << cmd::BIT_PGA) &&
                  cmd::PGA_0_256V_ALT1 == 0x0C00 && cmd::PGA_0_256V_ALT2 == 0x0E00,
              "PGA enum encodings must match register constants");
static_assert(cmd::DR_8SPS == (static_cast<uint16_t>(DataRate::SPS_8) << cmd::BIT_DR) &&
                  cmd::DR_16SPS == (static_cast<uint16_t>(DataRate::SPS_16) << cmd::BIT_DR) &&
                  cmd::DR_32SPS == (static_cast<uint16_t>(DataRate::SPS_32) << cmd::BIT_DR) &&
                  cmd::DR_64SPS == (static_cast<uint16_t>(DataRate::SPS_64) << cmd::BIT_DR) &&
                  cmd::DR_128SPS == (static_cast<uint16_t>(DataRate::SPS_128) << cmd::BIT_DR) &&
                  cmd::DR_250SPS == (static_cast<uint16_t>(DataRate::SPS_250) << cmd::BIT_DR) &&
                  cmd::DR_475SPS == (static_cast<uint16_t>(DataRate::SPS_475) << cmd::BIT_DR) &&
                  cmd::DR_860SPS == (static_cast<uint16_t>(DataRate::SPS_860) << cmd::BIT_DR),
              "data-rate enum encodings must match register constants");
static_assert(cmd::MODE_CONTINUOUS ==
                       (static_cast<uint16_t>(Mode::CONTINUOUS) << cmd::BIT_MODE) &&
                   cmd::MODE_SINGLE_SHOT ==
                       (static_cast<uint16_t>(Mode::SINGLE_SHOT) << cmd::BIT_MODE) &&
                   cmd::COMP_MODE_TRADITIONAL ==
                       (static_cast<uint16_t>(ComparatorMode::TRADITIONAL) << cmd::BIT_COMP_MODE) &&
                   cmd::COMP_MODE_WINDOW ==
                       (static_cast<uint16_t>(ComparatorMode::WINDOW) << cmd::BIT_COMP_MODE) &&
                   cmd::COMP_POL_ACTIVE_LOW ==
                       (static_cast<uint16_t>(ComparatorPolarity::ACTIVE_LOW) << cmd::BIT_COMP_POL) &&
                   cmd::COMP_POL_ACTIVE_HIGH ==
                       (static_cast<uint16_t>(ComparatorPolarity::ACTIVE_HIGH) << cmd::BIT_COMP_POL) &&
                   cmd::COMP_LAT_NON_LATCHING ==
                       (static_cast<uint16_t>(ComparatorLatch::NON_LATCHING) << cmd::BIT_COMP_LAT) &&
                   cmd::COMP_LAT_LATCHING ==
                       (static_cast<uint16_t>(ComparatorLatch::LATCHING) << cmd::BIT_COMP_LAT) &&
                   cmd::COMP_QUE_ASSERT_1 ==
                       (static_cast<uint16_t>(ComparatorQueue::ASSERT_1) << cmd::BIT_COMP_QUE) &&
                  cmd::COMP_QUE_ASSERT_2 ==
                      (static_cast<uint16_t>(ComparatorQueue::ASSERT_2) << cmd::BIT_COMP_QUE) &&
                  cmd::COMP_QUE_ASSERT_4 ==
                      (static_cast<uint16_t>(ComparatorQueue::ASSERT_4) << cmd::BIT_COMP_QUE) &&
                  cmd::COMP_QUE_DISABLE ==
                      (static_cast<uint16_t>(ComparatorQueue::DISABLE) << cmd::BIT_COMP_QUE),
              "mode and comparator encodings must match constants");
static_assert(cmd::OS_BUSY == 0 && cmd::OS_IDLE == cmd::MASK_OS &&
                  cmd::OS_START == cmd::MASK_OS &&
                  cmd::MASK_CONVERSION == 0xFFFF &&
                  cmd::MASK_LO_THRESH == 0xFFFF && cmd::MASK_HI_THRESH == 0xFFFF,
              "ADS1115 full-register and OS constants must remain canonical");

bool isValidMux(Mux mux) {
  return static_cast<uint8_t>(mux) <= static_cast<uint8_t>(Mux::AIN3_GND);
}

bool isValidGain(Gain gain) {
  return static_cast<uint8_t>(gain) <= static_cast<uint8_t>(Gain::FSR_0_256V);
}

Gain decodePgaBits(uint8_t pga) {
  if (pga >= static_cast<uint8_t>(Gain::FSR_0_256V)) {
    return Gain::FSR_0_256V;
  }
  return static_cast<Gain>(pga);
}

bool isValidDataRate(DataRate rate) {
  return static_cast<uint8_t>(rate) <= static_cast<uint8_t>(DataRate::SPS_860);
}

bool isValidMode(Mode mode) {
  return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(Mode::SINGLE_SHOT);
}

bool isValidCompMode(ComparatorMode mode) {
  return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(ComparatorMode::WINDOW);
}

bool isValidCompPolarity(ComparatorPolarity polarity) {
  return static_cast<uint8_t>(polarity) <= static_cast<uint8_t>(ComparatorPolarity::ACTIVE_HIGH);
}

bool isValidCompLatch(ComparatorLatch latch) {
  return static_cast<uint8_t>(latch) <= static_cast<uint8_t>(ComparatorLatch::LATCHING);
}

bool isValidCompQueue(ComparatorQueue queue) {
  return static_cast<uint8_t>(queue) <= static_cast<uint8_t>(ComparatorQueue::DISABLE);
}

bool isAlertRdyModeConfigured(const Config& cfg) {
  return cfg.compThresholdLow >= 0 && cfg.compThresholdHigh < 0 &&
         cfg.compQueue != ComparatorQueue::DISABLE;
}

// TI SBAS444E section 8.1.4: HI must exceed LO for comparator use. The only
// other legal pair is the conversion-ready pattern of section 7.3.8.
bool isReadyThresholdPattern(int16_t low, int16_t high) {
  return low >= 0 && high < 0;
}

bool isUsableThresholdPair(int16_t low, int16_t high) {
  return high > low || isReadyThresholdPattern(low, high);
}

DeviceProfile profileFromConfig(const Config& config) {
  DeviceProfile profile;
  profile.i2cAddress = config.i2cAddress;
  profile.defaultMux = config.mux;
  profile.defaultGain = config.gain;
  profile.dataRate = config.dataRate;
  profile.mode = config.mode;
  profile.comparator.mode = config.compMode;
  profile.comparator.polarity = config.compPolarity;
  profile.comparator.latch = config.compLatch;
  profile.comparator.queue = config.compQueue;
  profile.comparator.lowThreshold = config.compThresholdLow;
  profile.comparator.highThreshold = config.compThresholdHigh;
  if (isAlertRdyModeConfigured(config)) {
    profile.comparator.use = ComparatorUse::CONVERSION_READY;
  } else if (config.compQueue == ComparatorQueue::DISABLE) {
    profile.comparator.use = ComparatorUse::OFF;
  } else {
    profile.comparator.use = ComparatorUse::THRESHOLD;
  }
  return profile;
}

bool isAlertRdyPinConfigured(const Config& cfg) {
  return cfg.alertRdyPin >= 0 && cfg.gpioRead != nullptr;
}

bool useAlertRdyPin(const Config& cfg) {
  return isAlertRdyPinConfigured(cfg) && isAlertRdyModeConfigured(cfg);
}

bool isAlertRdyAsserted(const Config& cfg) {
  if (!useAlertRdyPin(cfg)) {
    return false;
  }
  bool level = cfg.gpioRead(cfg.alertRdyPin, cfg.gpioUser);
  if (cfg.compPolarity == ComparatorPolarity::ACTIVE_HIGH) {
    return level;
  }
  return !level;
}

bool isValidRegister(uint8_t reg) {
  return reg <= cmd::REG_HI_THRESH;
}

bool isWritableRegister(uint8_t reg) {
  return reg >= cmd::REG_CONFIG && reg <= cmd::REG_HI_THRESH;
}

bool isDefiniteAddressAbsence(Err err) {
  return err == Err::I2C_NACK_ADDR;
}

bool isUncertainWriteFailure(Err err) {
  // Only these callback outcomes prove that no register write took effect.
  // Unknown/future transport failures must not restore trusted hardware state.
  return err != Err::OK && err != Err::I2C_NACK_ADDR &&
         err != Err::INVALID_CONFIG && err != Err::INVALID_PARAM;
}

Status terminalTransportStatus(Status status) {
  return status.inProgress()
             ? Status::Error(Err::INDETERMINATE,
                             "Transport callback did not complete synchronously",
                             status.detail)
             : status;
}

// Milliseconds since startMs. Two owner tasks can sample the clock in another
// order than they call, so a reading up to 60 s older than the start counts as
// zero. Every other distance is time that has passed, also past 2^31 ms.
uint32_t elapsedSince(uint32_t nowMs, uint32_t startMs) {
  constexpr uint32_t kOlderReadingMs = 60000U;
  const uint32_t elapsedMs = nowMs - startMs;
  return elapsedMs > UINT32_MAX - kOlderReadingMs ? 0U : elapsedMs;
}

// Whole clock steps that cover the slowest conversion, plus one step because the
// first one can be nearly over when the wait starts.
uint32_t conversionWaitMs(DataRate rate, uint32_t clockStepMs) {
  constexpr uint32_t kFixedGuardUs = 1000U;  // part of worstCaseConversionTimeUs()
  const uint32_t slowPeriodUs = worstCaseConversionTimeUs(rate) - kFixedGuardUs;
  const uint32_t stepUs = clockStepMs * 1000U;
  return ((slowPeriodUs + stepUs - 1U) / stepUs + 1U) * clockStepMs;
}

uint32_t compatibilityProfileBudgetMs(uint32_t transferTimeoutMs, uint32_t clockStepMs) {
  // Probe + idle write/readback + six apply transfers, with room for an OS
  // retry and the slowest idle guard. Saturate before converting to a deadline.
  const uint64_t budget = static_cast<uint64_t>(transferTimeoutMs) * 10ULL +
      2ULL * conversionWaitMs(DataRate::SPS_8, clockStepMs) + 8ULL * clockStepMs;
  return budget > static_cast<uint64_t>(INT32_MAX)
             ? static_cast<uint32_t>(INT32_MAX) : static_cast<uint32_t>(budget);
}

} // namespace

uint16_t dataRateSps(DataRate rate) {
  static constexpr uint16_t kRates[] = {8, 16, 32, 64, 128, 250, 475, 860};
  const uint8_t index = static_cast<uint8_t>(rate);
  return index < (sizeof(kRates) / sizeof(kRates[0])) ? kRates[index] : 0;
}

uint32_t worstCaseConversionTimeUs(DataRate rate) {
  const uint16_t sps = dataRateSps(rate);
  if (sps == 0) {
    return 0;
  }
  // Slow datasheet tolerance is -10%. One millisecond guard covers integer
  // rounding and scheduling at the conversion boundary.
  const uint32_t slowPeriodUs =
      (10000000UL + (9UL * sps) - 1UL) / (9UL * sps);
  return slowPeriodUs + 1000UL;
}

int32_t gainFullScaleMicrovolts(Gain gain) {
  static constexpr int32_t kFullScaleUv[] = {
      6144000, 4096000, 2048000, 1024000, 512000, 256000};
  const uint8_t index = static_cast<uint8_t>(gain);
  return index < (sizeof(kFullScaleUv) / sizeof(kFullScaleUv[0]))
             ? kFullScaleUv[index]
             : 0;
}

Status rawToMicrovolts(int16_t raw, Gain gain, int32_t& out) {
  const int32_t fullScaleUv = gainFullScaleMicrovolts(gain);
  if (fullScaleUv == 0) {
    out = 0;
    return Status::Error(Err::INVALID_PARAM, "Invalid gain");
  }
  int64_t numerator = static_cast<int64_t>(raw) * fullScaleUv;
  numerator += (numerator >= 0) ? 16384 : -16384;
  out = static_cast<int32_t>(numerator / 32768);
  return Status::Ok();
}

bool isSingleEnded(Mux mux) {
  return isValidMux(mux) &&
         static_cast<uint8_t>(mux) >= static_cast<uint8_t>(Mux::AIN0_GND);
}

int8_t positiveInput(Mux mux) {
  static constexpr int8_t kPositive[] = {0, 0, 1, 2, 0, 1, 2, 3};
  const uint8_t index = static_cast<uint8_t>(mux);
  return index < (sizeof(kPositive) / sizeof(kPositive[0])) ? kPositive[index] : -1;
}

int8_t negativeInput(Mux mux) {
  static constexpr int8_t kNegative[] = {1, 3, 3, 3, -1, -1, -1, -1};
  const uint8_t index = static_cast<uint8_t>(mux);
  return index < (sizeof(kNegative) / sizeof(kNegative[0])) ? kNegative[index] : -2;
}

Status validateComparatorProfile(const ComparatorProfile& profile) {
  if (static_cast<uint8_t>(profile.use) >
          static_cast<uint8_t>(ComparatorUse::CONVERSION_READY) ||
      !isValidCompMode(profile.mode) ||
      !isValidCompPolarity(profile.polarity) ||
      !isValidCompLatch(profile.latch) || !isValidCompQueue(profile.queue)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid comparator profile");
  }
  if (profile.use == ComparatorUse::OFF) {
    return profile.queue == ComparatorQueue::DISABLE
               ? Status::Ok()
               : Status::Error(Err::INVALID_CONFIG, "Disabled comparator queue must be disabled");
  }
  if (profile.use == ComparatorUse::CONVERSION_READY) {
    const bool validReadyPattern = profile.lowThreshold >= 0 &&
                                   profile.highThreshold < 0 &&
                                   profile.queue != ComparatorQueue::DISABLE;
    return validReadyPattern
               ? Status::Ok()
               : Status::Error(Err::INVALID_CONFIG, "Invalid conversion-ready profile");
  }
  if (profile.queue == ComparatorQueue::DISABLE ||
      profile.highThreshold <= profile.lowThreshold) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid comparator thresholds");
  }
  return Status::Ok();
}

Status validateDeviceProfile(const DeviceProfile& profile) {
  if (profile.i2cAddress < kMinAddress || profile.i2cAddress > kMaxAddress ||
      !isValidMux(profile.defaultMux) || !isValidGain(profile.defaultGain) ||
      !isValidDataRate(profile.dataRate) || !isValidMode(profile.mode)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid device profile");
  }
  return validateComparatorProfile(profile.comparator);
}

Status validateChannelRequest(const ChannelRequest& request) {
  if (!isValidMux(request.mux) || !isValidGain(request.gain)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid channel request");
  }
  return Status::Ok();
}

uint32_t operationDeadlineMs(uint8_t channelCount, DataRate rate,
                             uint32_t schedulingMarginMs) {
  if (channelCount == 0) {
    return 0;
  }
  const uint32_t conversionUs = worstCaseConversionTimeUs(rate);
  if (conversionUs == 0) {
    return 0;
  }
  const uint64_t conversionMs = (static_cast<uint64_t>(conversionUs) + 999ULL) / 1000ULL;
  const uint64_t total = conversionMs * channelCount + schedulingMarginMs;
  return total > static_cast<uint64_t>(INT32_MAX)
             ? static_cast<uint32_t>(INT32_MAX)
             : static_cast<uint32_t>(total);
}

// ============================================================================
// Lifecycle
// ============================================================================

Status ADS1115::bind(const DriverConfig& driverConfig, const DeviceProfile& profile) {
  if (driverConfig.i2cWrite == nullptr || driverConfig.i2cWriteRead == nullptr ||
      driverConfig.transferTimeoutMs == 0 ||
      driverConfig.transferTimeoutMs > static_cast<uint32_t>(INT32_MAX)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid transport binding");
  }
  if (driverConfig.clockStepMs == 0 || driverConfig.clockStepMs > kMaxClockStepMs) {
    return Status::Error(Err::INVALID_CONFIG, "Clock step must be 1..100 ms");
  }
  Status st = validateDeviceProfile(profile);
  if (!st.ok()) {
    return st;
  }
  if (_jobActive || _terminalResultAvailable) {
    return Status::Error(Err::BUSY, "Finish active binding operation before rebind");
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }

  unbind();
  _desiredProfile = profile;
  _candidateProfile = profile;
  _config.i2cWrite = driverConfig.i2cWrite;
  _config.i2cWriteRead = driverConfig.i2cWriteRead;
  _config.i2cUser = driverConfig.i2cUser;
  _config.i2cTimeoutMs = driverConfig.transferTimeoutMs;
  _config.clockStepMs = driverConfig.clockStepMs;
  _config.i2cRead = driverConfig.i2cRead;
  _config.strictInitVerify = true;
  _loadProfileIntoConfig(profile);
  _bound = true;
  _configurationState = ConfigurationState::UNCONFIGURED;
  return Status::Ok();
}

void ADS1115::unbind() {
  _config = Config{};
  _desiredProfile = DeviceProfile{};
  _appliedProfile = DeviceProfile{};
  _candidateProfile = DeviceProfile{};
  _bound = false;
  _initialized = false;
  _driverState = DriverState::UNINIT;
  _clearHardwareConfigDirty();
  _thresholdsTrusted = false;
  _comparatorMayRun = true;
  _configurationState = ConfigurationState::UNBOUND;
  _configurationStateBeforeOperation = ConfigurationState::UNBOUND;
  _configGeneration = 0;
  _lastOkMs = 0;
  _lastErrorMs = 0;
  _lastError = Status::Ok();
  _consecutiveFailures = 0;
  _totalFailures = 0;
  _totalSuccess = 0;
  _conversionStarted = false;
  _conversionNeedsReconciliation = false;
  _conversionReady = false;
  _conversionStartMs = 0;
  _conversionStartMsValid = false;
  _continuousLeadMs = 0;
  _continuousSettleMs = 0;
  _lastServiceMs = 0;
  _lastRawValue = 0;
  _sampleSequence = 0;
  _terminalResultAvailable = false;
  _terminalResult = OperationResult{};
  _operationKind = OperationKind::NONE;
  _operationState = OperationState::IDLE;
  _operationToken = OperationToken{};
  _operationStartMs = 0;
  _operationLimitMs = 0;
  _pollNowMs = 0;
  _activeTransferTimeoutMs = 0;
  _resetOperationScratch();
}

Status ADS1115::_beginOperation(OperationKind kind, uint32_t nowMs,
                                uint32_t deadlineMs, OperationToken& token) {
  token = OperationToken{};
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  if (_jobActive) {
    return Status::Error(Err::BUSY, "Operation already active");
  }
  if (_terminalResultAvailable) {
    return Status::Error(Err::BUSY, "Take terminal result before starting another operation");
  }
  if (static_cast<int32_t>(deadlineMs - nowMs) <= 0) {
    return Status::Error(Err::INVALID_PARAM, "Deadline must be in the future");
  }

  _resetOperationScratch();
  _operationKind = kind;
  _operationState = OperationState::ACTIVE;
  // Only the distance is kept: a signed compare with the deadline itself would
  // call a poll that comes 24.9 days late "in time".
  _operationStartMs = nowMs;
  _operationLimitMs = deadlineMs - nowMs;
  _activeTransferTimeoutMs = _config.i2cTimeoutMs;
  _operationToken.value = _nextOperationToken++;
  if (_nextOperationToken == 0) {
    _nextOperationToken = 1;
  }
  token = _operationToken;
  _jobActive = true;
  _lastJobStatus = Status{Err::IN_PROGRESS, 0, "Operation started"};
  _configurationStateBeforeOperation = _configurationState;
  return _lastJobStatus;
}

Status ADS1115::startInitialize(uint32_t nowMs, uint32_t deadlineMs,
                                OperationToken& token) {
  if (!_bound) {
    token = OperationToken{};
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  if (_singleShotMayBeActive() && !_conversionNeedsReconciliation) {
    token = OperationToken{};
    return _activeHardwareBusyStatus();
  }
  Status st = _beginOperation(OperationKind::INITIALIZE, nowMs, deadlineMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  _candidateProfile = _desiredProfile;
  _configurationState = ConfigurationState::APPLYING;
  _jobState = JobState::PROBE_CONFIG;
  return st;
}

Status ADS1115::startApplyProfile(const DeviceProfile& profile, uint32_t nowMs,
                                  uint32_t deadlineMs, OperationToken& token) {
  token = OperationToken{};
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  Status st = validateDeviceProfile(profile);
  if (!st.ok()) {
    return st;
  }
  if (profile.i2cAddress != _config.i2cAddress) {
    return Status::Error(Err::INVALID_PARAM, "Address change requires rebind");
  }
  if (_singleShotMayBeActive() && !_conversionNeedsReconciliation) {
    return _activeHardwareBusyStatus();
  }
  st = _beginOperation(OperationKind::APPLY_PROFILE, nowMs, deadlineMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  _candidateProfile = profile;
  _configurationState = ConfigurationState::APPLYING;
  _jobConfigRegister = _buildConfigRegisterFor(profile, profile.defaultMux,
                                                profile.defaultGain);
  _jobState = (_conversionNeedsReconciliation || _config.mode == Mode::CONTINUOUS)
                  ? JobState::PROBE_CONFIG : JobState::APPLY_WRITE_LOW_THRESHOLD;
  return st;
}

Status ADS1115::startRecover(uint32_t nowMs, uint32_t deadlineMs,
                             OperationToken& token) {
  token = OperationToken{};
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  if (_singleShotMayBeActive() && !_conversionNeedsReconciliation) {
    return _activeHardwareBusyStatus();
  }
  Status st = _beginOperation(OperationKind::RECOVER, nowMs, deadlineMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  _candidateProfile = _desiredProfile;
  _configurationState = ConfigurationState::APPLYING;
  _jobState = JobState::PROBE_CONFIG;
  return st;
}

Status ADS1115::startRead(const ChannelRequest& request, uint32_t nowMs,
                          uint32_t deadlineMs, OperationToken& token) {
  token = OperationToken{};
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  Status st = validateChannelRequest(request);
  if (!st.ok()) {
    return st;
  }
  if (_desiredProfile.mode != Mode::SINGLE_SHOT) {
    return Status::Error(Err::UNSUPPORTED_OPERATION,
                         "Owner-safe reads require single-shot mode");
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  if (_configurationState != ConfigurationState::VERIFIED ||
      _hardwareConfigDirty) {
    return Status::Error(Err::CONFIG_UNKNOWN,
                         "Recover verified configuration before typed read");
  }
  st = _beginOperation(OperationKind::READ_SINGLE_SHOT, nowMs, deadlineMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  _channelRequest = request;
  _jobConfigRegister = _buildConfigRegisterFor(_desiredProfile, _channelRequest.mux,
                                              _channelRequest.gain) | cmd::OS_START;
  _jobState = JobState::SINGLE_SHOT_WRITE_CONFIG;
  _configurationState = ConfigurationState::APPLYING;
  return st;
}

Status ADS1115::startShutdown(uint32_t nowMs, uint32_t deadlineMs,
                              OperationToken& token) {
  token = OperationToken{};
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_singleShotMayBeActive() && !_conversionNeedsReconciliation) {
    return _activeHardwareBusyStatus();
  }
  Status st = _beginOperation(OperationKind::SHUTDOWN, nowMs, deadlineMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  _jobConfigRegister = _buildConfigRegisterFor(_desiredProfile,
                                                _config.mux, _config.gain);
  _jobConfigRegister |= cmd::MASK_MODE;
  if (!_checkComparatorUse(_desiredProfile.comparator.queue).ok()) {
    _jobConfigRegister |= cmd::COMP_QUE_DISABLE;
  }
  _jobState = JobState::SHUTDOWN_WRITE_CONFIG;
  _configurationState = ConfigurationState::APPLYING;
  return st;
}

PollResult ADS1115::poll(uint32_t nowMs, uint8_t maxTransactions) {
  if (!_bound) {
    return _pollResult(Status::Error(Err::NOT_INITIALIZED, "Driver not bound"), 0);
  }
  if (!_jobActive) {
    if (_terminalResultAvailable) {
      return _pollResult(_terminalResult.status, 0);
    }
    return _pollResult(Status::Ok(), 0);
  }

  _pollNowMs = nowMs;
  uint8_t budget = _instructionBudget(maxTransactions);
  uint8_t used = 0;

  const uint32_t elapsedMs = elapsedSince(nowMs, _operationStartMs);
  const bool expired = elapsedMs >= _operationLimitMs;
  if (!expired) {
    const uint32_t remaining = _operationLimitMs - elapsedMs;
    if (budget > remaining) {
      budget = static_cast<uint8_t>(remaining);
    }
    const uint32_t perCallbackBudget =
        budget == 0 ? remaining : remaining / budget;
    _activeTransferTimeoutMs = std::min(perCallbackBudget, _config.i2cTimeoutMs);
  }

  if (expired && _jobState != JobState::WAIT_IDLE_AFTER_ABANDON) {
    const Status timeout = Status::Error(Err::TIMEOUT, "Operation deadline reached");
    if (_operationKind == OperationKind::READ_SINGLE_SHOT &&
        _jobStartWriteAttempted) {
      if (!_conversionStarted &&
          _jobState == JobState::SINGLE_SHOT_READ_CONVERSION) {
        _conversionReady = false;
        return _finishOperation(timeout, OperationState::TIMED_OUT, 0);
      }
      _replaceHardwareConfigDirty(timeout);
      return _abandonConversion(timeout, OperationState::TIMED_OUT, 0);
    }
    if (_modeWriteMayStillConvert()) {
      _replaceHardwareConfigDirty(timeout);
      return _abandonConversion(timeout, OperationState::TIMED_OUT, 0);
    }
    if (_jobAnyWriteConfirmed || _jobStartWriteAttempted) {
      _configurationState = ConfigurationState::UNKNOWN;
      _replaceHardwareConfigDirty(timeout);
    } else {
      _configurationState = _configurationStateBeforeOperation;
    }
    return _finishOperation(timeout, OperationState::TIMED_OUT, 0);
  }

  while (true) {
    switch (_jobState) {
      case JobState::PROBE_CONFIG: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        uint16_t configReg = 0;
        Status st = _readRegister16Tracked(cmd::REG_CONFIG, configReg);
        if (isDefiniteAddressAbsence(st.code)) {
          st = Status::Error(Err::DEVICE_NOT_FOUND,
                             "ADS1115 address not acknowledged", st.detail);
        }
        used++;
        if (!st.ok()) {
          _configurationState = _configurationStateBeforeOperation;
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobConfigRegister = _buildConfigRegisterFor(
            _candidateProfile, _candidateProfile.defaultMux,
            _candidateProfile.defaultGain);
        if (_conversionNeedsReconciliation ||
            (configReg & cmd::MASK_MODE) == cmd::MODE_CONTINUOUS ||
            (configReg & cmd::MASK_OS) != cmd::OS_IDLE) {
          // Readback of writable bits alone cannot identify which profile
          // produced an in-flight conversion. Establish idle before replaying
          // either a single-shot or a continuous desired profile. A potentially
          // stale OS-idle level immediately after a start cannot clear retained
          // activity uncertainty.
          _requireConversionReconciliation();
          _resumeApplyAfterIdle = true;
          _jobConfigRegister |= cmd::MODE_SINGLE_SHOT | cmd::COMP_QUE_DISABLE;
          _jobState = JobState::SHUTDOWN_WRITE_CONFIG;
          continue;
        }
        _conversionNeedsReconciliation = false;
        _conversionStarted = false;
        _conversionReady = false;
        _conversionStartMsValid = false;
        _jobState = JobState::APPLY_WRITE_LOW_THRESHOLD;
        continue;
      }

      case JobState::APPLY_WRITE_LOW_THRESHOLD: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        // A comparator that may run must not see one old and one new threshold.
        // Switch it off first, the final CONFIG of the verified profile turns it on.
        const bool disableFirst = _comparatorMayRun;
        Status st = disableFirst
            ? _writeRegister16Tracked(cmd::REG_CONFIG,
                                      static_cast<uint16_t>(_jobConfigRegister |
                                          cmd::MODE_SINGLE_SHOT | cmd::COMP_QUE_DISABLE))
            : _writeRegister16Tracked(cmd::REG_LO_THRESH, static_cast<uint16_t>(
                                          _candidateProfile.comparator.lowThreshold));
        used++;
        if (!st.ok()) {
          if (_jobAnyWriteConfirmed || isUncertainWriteFailure(st.code)) {
            _configurationState = ConfigurationState::UNKNOWN;
            if (_jobAnyWriteConfirmed) {
              _replaceHardwareConfigDirty(st);
            } else {
              _markHardwareConfigDirtyIfClean(st);
            }
          } else {
            _configurationState = _configurationStateBeforeOperation;
          }
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobAnyWriteConfirmed = true;
        if (!disableFirst) {
          _jobState = JobState::APPLY_WRITE_HIGH_THRESHOLD;
        }
        continue;
      }

      case JobState::APPLY_WRITE_HIGH_THRESHOLD: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        Status st = _writeRegister16Tracked(
            cmd::REG_HI_THRESH, static_cast<uint16_t>(_candidateProfile.comparator.highThreshold));
        used++;
        if (!st.ok()) {
          _configurationState = ConfigurationState::UNKNOWN;
          _replaceHardwareConfigDirty(st);
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobAnyWriteConfirmed = true;
        _jobState = JobState::APPLY_VERIFY_LOW_THRESHOLD;
        continue;
      }

      case JobState::APPLY_WRITE_CONFIG: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        Status st = _writeRegister16Tracked(cmd::REG_CONFIG, _jobConfigRegister);
        used++;
        if (!st.ok()) {
          _configurationState = ConfigurationState::UNKNOWN;
          _replaceHardwareConfigDirty(st);
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobAnyWriteConfirmed = true;
        _jobState = JobState::APPLY_VERIFY_CONFIG;
        continue;
      }

      case JobState::APPLY_VERIFY_LOW_THRESHOLD: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        Status st = _verifyJobReadback(
            cmd::REG_LO_THRESH, static_cast<uint16_t>(_candidateProfile.comparator.lowThreshold),
            "Low threshold readback mismatch");
        used++;
        if (!st.ok()) {
          _configurationState = ConfigurationState::UNKNOWN;
          _replaceHardwareConfigDirty(st);
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobState = JobState::APPLY_VERIFY_HIGH_THRESHOLD;
        continue;
      }

      case JobState::APPLY_VERIFY_HIGH_THRESHOLD: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        Status st = _verifyJobReadback(
            cmd::REG_HI_THRESH, static_cast<uint16_t>(_candidateProfile.comparator.highThreshold),
            "High threshold readback mismatch");
        used++;
        if (!st.ok()) {
          _configurationState = ConfigurationState::UNKNOWN;
          _replaceHardwareConfigDirty(st);
          return _finishOperation(st, OperationState::FAILED, used);
        }
        // Both thresholds are proven now, so the comparator may start.
        _jobState = JobState::APPLY_WRITE_CONFIG;
        continue;
      }

      case JobState::APPLY_VERIFY_CONFIG: {
        if (_shutdownWaitForIdle) {
          if (_jobWaitStartPending) {
            // The prior write/read timestamp was sampled before its blocking
            // callback. Arm the wait at this post-callback owner boundary.
            _conversionStartMs = nowMs;
            _conversionStartMsValid = true;
            _jobWaitStartMs = nowMs;
            _jobWaitStartPending = false;
            return _pollResult(_lastJobStatus, used);
          }
          if (elapsedSince(nowMs, _jobWaitStartMs) < _jobWaitDurationMs) {
            return _pollResult(_lastJobStatus, used);
          }
        }
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        uint16_t observedConfig = 0;
        Status st = _verifyJobReadback(cmd::REG_CONFIG, _jobConfigRegister,
                                       "Config readback mismatch", &observedConfig);
        used++;
        if (!st.ok()) {
          _configurationState = ConfigurationState::UNKNOWN;
          _replaceHardwareConfigDirty(st);
          if ((_operationKind == OperationKind::SHUTDOWN || _resumeApplyAfterIdle ||
               _shutdownWaitForIdle) &&
              _jobAnyWriteConfirmed) {
            _requireConversionReconciliation();
            return _abandonConversion(st, OperationState::FAILED, used);
          }
          if (st.code == Err::READBACK_MISMATCH &&
              ((observedConfig & cmd::MASK_MODE) == cmd::MODE_CONTINUOUS ||
               (observedConfig & cmd::MASK_OS) != cmd::OS_IDLE)) {
            // The chip converts although this profile asked for idle. Block a
            // direct start and make the next apply stop it first.
            _requireConversionReconciliation();
          }
          return _finishOperation(st, OperationState::FAILED, used);
        }
        if ((_jobConfigRegister & cmd::MASK_MODE) == cmd::MODE_SINGLE_SHOT &&
            (observedConfig & cmd::MASK_OS) != cmd::OS_IDLE) {
          _conversionStarted = true;
          _conversionReady = false;
          _conversionStartMsValid = false;
          _jobWaitDurationMs =
              (worstCaseConversionTimeUs(_operationGuardDataRate()) + 7999UL) / 8000UL;
          if (_jobWaitDurationMs == 0U) {
            _jobWaitDurationMs = 1U;
          }
          _jobWaitStartPending = true;
          _shutdownWaitForIdle = true;
          return _pollResult(_lastJobStatus, used);
        }
        _conversionNeedsReconciliation = false;
        if (_resumeApplyAfterIdle) {
          _conversionStarted = false;
          _conversionReady = false;
          _conversionStartMsValid = false;
          _shutdownWaitForIdle = false;
          _resumeApplyAfterIdle = false;
          _jobConfigRegister = _buildConfigRegisterFor(
              _candidateProfile, _candidateProfile.defaultMux,
              _candidateProfile.defaultGain);
          _jobState = JobState::APPLY_WRITE_LOW_THRESHOLD;
          continue;
        }
        if (_operationKind == OperationKind::SHUTDOWN) {
          _conversionStarted = false;
          _conversionReady = false;
          _conversionStartMs = 0;
          _conversionStartMsValid = false;
          _shutdownWaitForIdle = false;
          _desiredProfile.mode = Mode::SINGLE_SHOT;
          _config.mode = Mode::SINGLE_SHOT;
          if (_configurationStateBeforeOperation == ConfigurationState::VERIFIED &&
              !_hardwareConfigDirty) {
            // Without this commit the snapshot stays the last verified record.
            _appliedProfile.mode = Mode::SINGLE_SHOT;
            _configurationState = ConfigurationState::VERIFIED;
          } else {
            _configurationState = ConfigurationState::UNKNOWN;
          }
        } else {
          _desiredProfile = _candidateProfile;
          _appliedProfile = _candidateProfile;
          _loadProfileIntoConfig(_candidateProfile);
          _configurationState = ConfigurationState::VERIFIED;
          _clearHardwareConfigDirty();
          _thresholdsTrusted = true;
        }
        _initialized = true;
        _driverState = DriverState::READY;
        if (_configurationState == ConfigurationState::VERIFIED) {
          _configGeneration++;
          if (_configGeneration == 0) {
            _configGeneration = 1;
          }
        }
        _conversionStarted = (_config.mode == Mode::CONTINUOUS);
        _continuousLeadMs = _conversionStarted ? getConversionTimeMs() : 0U;
        _continuousSettleMs = 2U * _continuousLeadMs;
        _conversionReady = false;
        // The CONFIG verification callback can block after nowMs was sampled.
        // Arm continuous settling only from a later readiness/service call.
        _conversionStartMs = 0;
        _conversionStartMsValid = false;
        return _finishOperation(Status::Ok(), OperationState::SUCCEEDED, used);
      }

      case JobState::SINGLE_SHOT_WRITE_CONFIG: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        _jobStartWriteAttempted = true;
        _conversionStartMs = 0;
        _conversionStartMsValid = false;
        Status st = _writeRegister16Tracked(cmd::REG_CONFIG, _jobConfigRegister);
        used++;
        if (!st.ok()) {
          if (isUncertainWriteFailure(st.code)) {
            _markHardwareConfigDirtyIfClean(st);
            return _abandonConversion(st, OperationState::FAILED, used);
          }
          _conversionStartMs = 0;
          _conversionStartMsValid = false;
          _configurationState = _configurationStateBeforeOperation;
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobAnyWriteConfirmed = true;
        _conversionStarted = true;
        _conversionReady = false;
        _jobWaitStartPending = true;
        _jobState = JobState::SINGLE_SHOT_WAIT_CONVERSION;
        return _pollResult(_lastJobStatus, used);
      }

      case JobState::SINGLE_SHOT_WAIT_CONVERSION:
        if (_jobWaitStartPending) {
          // nowMs is sampled after the blocking start callback has returned.
          // Preserve a full guard against observing the pre-start OS=1 level.
          _conversionStartMs = nowMs;
          _conversionStartMsValid = true;
          _jobWaitStartMs = nowMs;
          _jobWaitDurationMs =
              conversionWaitMs(_desiredProfile.dataRate, _config.clockStepMs);
          _jobWaitStartPending = false;
          return _pollResult(_lastJobStatus, used);
        }
        if (elapsedSince(nowMs, _jobWaitStartMs) < _jobWaitDurationMs) {
          return _pollResult(_lastJobStatus, used);
        }
        _jobState = JobState::SINGLE_SHOT_POLL_READY;
        continue;

      case JobState::SINGLE_SHOT_POLL_READY: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        uint16_t configReg = 0;
        Status st = _readRegister16Tracked(cmd::REG_CONFIG, configReg);
        used++;
        if (!st.ok()) {
          return _abandonConversion(st, OperationState::FAILED, used);
        }
        if ((configReg & kConfigReadbackMask) !=
            (_jobConfigRegister & kConfigReadbackMask)) {
          st = Status::Error(Err::READBACK_MISMATCH,
                             "Read profile mismatch", configReg);
          _replaceHardwareConfigDirty(st);
          _requireConversionReconciliation();
          return _abandonConversion(st, OperationState::FAILED, used);
        }
        if ((configReg & cmd::MASK_OS) != cmd::OS_IDLE) {
          const uint32_t retryIntervalMs =
              (worstCaseConversionTimeUs(_desiredProfile.dataRate) + 7999U) / 8000U;
          _jobWaitStartMs = nowMs;
          _jobWaitDurationMs = retryIntervalMs == 0U ? 1U : retryIntervalMs;
          _jobState = JobState::SINGLE_SHOT_WAIT_CONVERSION;
          return _pollResult(_lastJobStatus, used);
        }
        _config.mux = _channelRequest.mux;
        _config.gain = _channelRequest.gain;
        _appliedProfile = _desiredProfile;
        _appliedProfile.defaultMux = _channelRequest.mux;
        _appliedProfile.defaultGain = _channelRequest.gain;
        _configurationState = ConfigurationState::VERIFIED;
        _clearHardwareConfigDirty();
        _configGeneration++;
        if (_configGeneration == 0) {
          _configGeneration = 1;
        }
        _conversionStarted = false;
        _conversionReady = true;
        _conversionStartMsValid = false;
        _jobState = JobState::SINGLE_SHOT_READ_CONVERSION;
        continue;
      }

      case JobState::SINGLE_SHOT_READ_CONVERSION: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        uint16_t rawReg = 0;
        Status st = _readRegister16Tracked(cmd::REG_CONVERSION, rawReg);
        used++;
        if (!st.ok()) {
          _conversionReady = false;
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _lastRawValue = static_cast<int16_t>(rawReg);
        _workingSample = SampleResult{};
        _workingSample.rawCode = _lastRawValue;
        st = rawToMicrovolts(_lastRawValue, _channelRequest.gain,
                             _workingSample.microvolts);
        if (!st.ok()) {
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _workingSample.channelId = _channelRequest.channelId;
        _workingSample.mux = _channelRequest.mux;
        _workingSample.gain = _channelRequest.gain;
        _workingSample.dataRate = _desiredProfile.dataRate;
        _workingSample.flags = static_cast<uint16_t>(SampleFlag::CONFIG_VERIFIED);
        if (_lastRawValue == INT16_MAX) {
          _workingSample.flags |=
              static_cast<uint16_t>(SampleFlag::AT_POSITIVE_CODE_LIMIT);
        }
        if (_lastRawValue == INT16_MIN) {
          _workingSample.flags |=
              static_cast<uint16_t>(SampleFlag::AT_NEGATIVE_CODE_LIMIT);
        }
        _workingSample.configGeneration = _configGeneration;
        _sampleSequence++;
        if (_sampleSequence == 0) {
          _sampleSequence = 1;
        }
        _workingSample.sequence = _sampleSequence;
        _conversionReady = false;
        return _finishOperation(Status::Ok(), OperationState::SUCCEEDED,
                                used, true);
      }

      case JobState::WAIT_IDLE_AFTER_ABANDON: {
        if (expired) {
          _noteLaterStatus(Status::Error(Err::TIMEOUT, "Operation deadline reached"));
        }
        if (_abandonWaitStartPending) {
          // The timestamp supplied to the I2C-start poll was sampled before the
          // blocking callback. Arm the quiet interval only at the next owner
          // poll, which is the first trustworthy post-callback boundary.
          _abandonWaitStartMs = nowMs;
          _abandonWaitDurationMs =
              conversionWaitMs(_operationGuardDataRate(), _config.clockStepMs);
          _abandonWaitStartPending = false;
          return _pollResult(_abandonStatus, used);
        }
        if (elapsedSince(nowMs, _abandonWaitStartMs) < _abandonWaitDurationMs) {
          return _pollResult(_abandonStatus, used);
        }
        _conversionStarted = _conversionNeedsReconciliation;
        _conversionReady = false;
        _conversionStartMsValid = false;
        return _finishOperation(_abandonStatus, _abandonTerminalState, used);
      }

      case JobState::SHUTDOWN_WRITE_CONFIG: {
        if (used >= budget) {
          return _pollResult(_lastJobStatus, used);
        }
        Status st = _writeRegister16Tracked(cmd::REG_CONFIG, _jobConfigRegister);
        used++;
        if (!st.ok()) {
          if (isUncertainWriteFailure(st.code)) {
            _configurationState = ConfigurationState::UNKNOWN;
            _markHardwareConfigDirtyIfClean(st);
          } else {
            _configurationState = _configurationStateBeforeOperation;
          }
          return _finishOperation(st, OperationState::FAILED, used);
        }
        _jobAnyWriteConfirmed = true;
        const bool priorProfileTrusted =
            _configurationStateBeforeOperation == ConfigurationState::VERIFIED &&
            !_hardwareConfigDirty;
        if (_config.mode == Mode::CONTINUOUS || !priorProfileTrusted ||
            _conversionNeedsReconciliation || _resumeApplyAfterIdle) {
          _conversionStarted = true;
          _conversionReady = false;
          _conversionStartMsValid = false;
          _jobWaitDurationMs =
              conversionWaitMs(_operationGuardDataRate(), _config.clockStepMs);
          _jobWaitStartPending = true;
          _shutdownWaitForIdle = true;
          _jobState = JobState::APPLY_VERIFY_CONFIG;
          return _pollResult(_lastJobStatus, used);
        }
        _jobState = JobState::APPLY_VERIFY_CONFIG;
        continue;
      }

      default:
        return _finishOperation(
            Status::Error(Err::INDETERMINATE, "Invalid operation state"),
            OperationState::INDETERMINATE, used);
    }
  }
}

// Give up on a single-shot conversion that may still be running on the device.
// The operation stays active but bus-silent until the worst-case conversion
// interval has elapsed. Known single-shot activity then ends; uncertain CONFIG
// activity remains blocked until an explicit stop and idle verification. The
// abandoned sample is never published, and the original reason is preserved.
PollResult ADS1115::_abandonConversion(const Status& reason, OperationState terminalState,
                                      uint8_t used) {
  _abandonStatus = reason;
  _abandonTerminalState = terminalState;
  _operationState = OperationState::RECONCILING;
  _jobState = JobState::WAIT_IDLE_AFTER_ABANDON;
  _abandonWaitStartPending = true;
  _conversionStarted = true;
  _conversionReady = false;
  _configurationState = ConfigurationState::UNKNOWN;
  return _pollResult(reason, used);
}

CancelDisposition ADS1115::cancelActiveOperation() {
  if (!_jobActive) {
    return CancelDisposition::NO_ACTIVE_OPERATION;
  }
  const Status cancelled = Status::Error(Err::CANCELLED, "Operation cancelled");
  if (_operationState == OperationState::RECONCILING &&
      _jobState == JobState::WAIT_IDLE_AFTER_ABANDON) {
    _noteLaterStatus(cancelled);
    return CancelDisposition::RECONCILIATION_REQUIRED;
  }
  if (_modeWriteMayStillConvert()) {
    _replaceHardwareConfigDirty(cancelled);
    (void)_abandonConversion(cancelled, OperationState::CANCELLED, 0);
    return CancelDisposition::RECONCILIATION_REQUIRED;
  }
  if (_operationKind == OperationKind::READ_SINGLE_SHOT &&
      _jobStartWriteAttempted &&
      _jobState != JobState::SINGLE_SHOT_READ_CONVERSION) {
    _replaceHardwareConfigDirty(cancelled);
    (void)_abandonConversion(cancelled, OperationState::CANCELLED, 0);
    return CancelDisposition::RECONCILIATION_REQUIRED;
  }
  if (_operationKind == OperationKind::READ_SINGLE_SHOT &&
      _jobState == JobState::SINGLE_SHOT_READ_CONVERSION) {
    _conversionReady = false;
    (void)_finishOperation(cancelled, OperationState::CANCELLED, 0);
    return CancelDisposition::CANCELLED_AFTER_EFFECT;
  }
  const bool effectPossible = _jobAnyWriteConfirmed || _jobStartWriteAttempted;
  if (effectPossible) {
    _configurationState = ConfigurationState::UNKNOWN;
    _replaceHardwareConfigDirty(cancelled);
  } else {
    _configurationState = _configurationStateBeforeOperation;
  }
  (void)_finishOperation(cancelled, OperationState::CANCELLED, 0);
  return effectPossible ? CancelDisposition::CANCELLED_AFTER_EFFECT
                        : CancelDisposition::CANCELLED_BEFORE_EFFECT;
}

Status ADS1115::takeResult(OperationToken token, OperationResult& out) {
  if (!_terminalResultAvailable) {
    return Status::Error(Err::RESULT_NOT_AVAILABLE, "No terminal result available");
  }
  if (!token.valid() || token.value != _terminalResult.token.value) {
    return Status::Error(Err::TOKEN_MISMATCH, "Operation token mismatch");
  }
  out = _terminalResult;
  _terminalResultAvailable = false;
  _terminalResult = OperationResult{};
  _operationKind = OperationKind::NONE;
  _operationState = OperationState::IDLE;
  _operationToken = OperationToken{};
  _jobState = JobState::IDLE;
  return Status::Ok();
}

Status ADS1115::getAppliedProfile(AppliedProfileSnapshot& out) const {
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  out.profile = _appliedProfile;
  out.state = _configurationState;
  out.generation = _configGeneration;
  return Status::Ok();
}

Status ADS1115::begin(const Config& config) {
  const Config requestedConfig = config;
  const bool priorConfigDirty = _hardwareConfigDirty;
  const Status priorConfigDirtyError = _hardwareConfigDirtyError;
  const uint8_t priorConfigDirtyAddress = _hardwareConfigDirtyAddress;

  if (requestedConfig.i2cWrite == nullptr || requestedConfig.i2cWriteRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "I2C callbacks required");
  }
  if (requestedConfig.i2cTimeoutMs == 0) {
    return Status::Error(Err::INVALID_CONFIG, "Timeout must be > 0");
  }
  if (requestedConfig.i2cAddress < kMinAddress || requestedConfig.i2cAddress > kMaxAddress) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid I2C address");
  }
  if (!isValidMux(requestedConfig.mux) || !isValidGain(requestedConfig.gain) ||
      !isValidDataRate(requestedConfig.dataRate) || !isValidMode(requestedConfig.mode) ||
      !isValidCompMode(requestedConfig.compMode) ||
      !isValidCompPolarity(requestedConfig.compPolarity) ||
      !isValidCompLatch(requestedConfig.compLatch) ||
      !isValidCompQueue(requestedConfig.compQueue)) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid config enum value");
  }
  if (requestedConfig.alertRdyPin < -1) {
    return Status::Error(Err::INVALID_CONFIG, "Invalid ALERT/RDY pin");
  }
  if (requestedConfig.alertRdyPin >= 0 && requestedConfig.gpioRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "ALERT/RDY gpioRead required");
  }

  const DeviceProfile profile = profileFromConfig(requestedConfig);
  Status st = validateDeviceProfile(profile);
  if (!st.ok()) {
    return st;
  }

  DriverConfig driverConfig;
  driverConfig.i2cWrite = requestedConfig.i2cWrite;
  driverConfig.i2cWriteRead = requestedConfig.i2cWriteRead;
  driverConfig.i2cUser = requestedConfig.i2cUser;
  driverConfig.transferTimeoutMs = requestedConfig.i2cTimeoutMs;
  driverConfig.clockStepMs = requestedConfig.clockStepMs;
  driverConfig.i2cRead = requestedConfig.i2cRead;
  st = bind(driverConfig, profile);
  if (!st.ok()) {
    return st;
  }
  if (priorConfigDirty) {
    _hardwareConfigDirty = true;
    _hardwareConfigDirtyError = priorConfigDirtyError;
    _hardwareConfigDirtyAddress = priorConfigDirtyAddress;
    if (priorConfigDirtyAddress == profile.i2cAddress) {
      _configurationState = ConfigurationState::UNKNOWN;
    }
  }
  _config.nowMs = requestedConfig.nowMs;
  _config.cooperativeYield = requestedConfig.cooperativeYield;
  _config.timeUser = requestedConfig.timeUser;
  _config.alertRdyPin = requestedConfig.alertRdyPin;
  _config.gpioRead = requestedConfig.gpioRead;
  _config.gpioUser = requestedConfig.gpioUser;
  _config.offlineThreshold = requestedConfig.offlineThreshold;

  const uint32_t nowMs = requestedConfig.nowMs != nullptr
                             ? requestedConfig.nowMs(requestedConfig.timeUser)
                             : 0;
  const uint32_t initBudgetMs =
      compatibilityProfileBudgetMs(_config.i2cTimeoutMs, _config.clockStepMs);
  OperationToken token;
  st = startInitialize(nowMs, nowMs + initBudgetMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  return _runCompatibilityOperation(token);
}

void ADS1115::tick(uint32_t nowMs) {
  (void)service(nowMs);
}

Status ADS1115::service(uint32_t nowMs) {
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return poll(nowMs, 1).status;
  }

  if (_conversionStarted && !_conversionReady) {
    _lastServiceMs = nowMs;
    if (!_conversionStartMsValid) {
      _conversionStartMs = nowMs;
      _conversionStartMsValid = true;
      return Status::Ok();
    }
    // _readConversionReadyAt() owns the whole readiness rule, including the
    // continuous settling interval. It returns OK without touching the bus
    // while the interval is still running, so do not duplicate the gate here.
    bool ready = false;
    return _readConversionReadyAt(nowMs, ready);
  }

  return Status::Ok();
}

void ADS1115::end() {
  unbind();
}

Status ADS1115::shutdown() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return Status::Error(Err::BUSY, "Operation already active");
  }
  if (_terminalResultAvailable) {
    return Status::Error(Err::BUSY, "Take terminal result before shutdown");
  }
  if (_singleShotMayBeActive() && !_conversionNeedsReconciliation) {
    return _activeHardwareBusyStatus();
  }
  const bool priorProfileTrusted =
      _configurationState == ConfigurationState::VERIFIED &&
      !_hardwareConfigDirty;
  const bool hasClock = _config.nowMs != nullptr;
  if (!hasClock &&
      (_config.mode == Mode::CONTINUOUS || !priorProfileTrusted)) {
    return Status::Error(
        Err::INVALID_CONFIG,
        "nowMs required when shutdown idle state is not already verified");
  }
  const uint32_t nowMs = hasClock ? _nowMs() : 0U;
  const DataRate shutdownGuardRate =
      priorProfileTrusted
          ? _config.dataRate
          : DataRate::SPS_8;
  const uint32_t conversionMs = conversionWaitMs(shutdownGuardRate, _config.clockStepMs);
  uint32_t retryMs =
      (worstCaseConversionTimeUs(shutdownGuardRate) + 7999U) / 8000U;
  if (retryMs == 0U) {
    retryMs = 1U;
  }
  const uint64_t requestedBudget =
      static_cast<uint64_t>(_config.i2cTimeoutMs) * 3ULL + conversionMs + retryMs +
      2ULL * _config.clockStepMs;
  const uint32_t budgetMs =
      requestedBudget > static_cast<uint64_t>(INT32_MAX)
          ? static_cast<uint32_t>(INT32_MAX)
          : static_cast<uint32_t>(requestedBudget);
  OperationToken token;
  Status st = startShutdown(nowMs, nowMs + budgetMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }

  uint32_t lastObservedMs = nowMs;
  uint32_t sameTickPolls = 0;
  while (_jobActive) {
    const uint32_t loopNowMs = hasClock ? _nowMs() : 0U;
    if (hasClock) {
      if (loopNowMs == lastObservedMs) {
        if (sameTickPolls >= kMaxSameTickPolls * _config.clockStepMs) {
          const Status stalled = Status::Error(Err::CLOCK_STALLED,
                                               "Timebase did not advance",
                                               static_cast<int32_t>(sameTickPolls));
          if (_operationState == OperationState::RECONCILING) {
            // An earlier failure owns the result and the dirty record.
            _noteLaterStatus(stalled);
            return _abandonStatus;
          }
          if (_jobAnyWriteConfirmed && _conversionStarted) {
            _replaceHardwareConfigDirty(stalled);
            (void)_abandonConversion(stalled, OperationState::FAILED, 0);
          } else {
            (void)_finishOperation(stalled, OperationState::FAILED, 0);
          }
          return stalled;
        }
        sameTickPolls++;
      } else {
        lastObservedMs = loopNowMs;
        sameTickPolls = 1;
      }
    }

    const PollResult progress = poll(loopNowMs, 1);
    if (progress.done) {
      OperationResult result;
      st = takeResult(token, result);
      return st.ok() ? result.status : st;
    }
    if (progress.status.code == Err::TIMEOUT) {
      return progress.status;
    }
    if (!hasClock && _shutdownWaitForIdle) {
      const Status missingClock = Status::Error(
          Err::INVALID_CONFIG,
          "nowMs required after shutdown reports conversion busy");
      _replaceHardwareConfigDirty(missingClock);
      if (_jobAnyWriteConfirmed) {
        (void)_abandonConversion(missingClock, OperationState::FAILED, 0);
      } else {
        (void)_finishOperation(missingClock, OperationState::FAILED, 0);
      }
      return missingClock;
    }
    if (!hasClock && _operationState == OperationState::RECONCILING) {
      // A verification failure after the write can require a bus-silent idle
      // guard even when OS did not explicitly report busy. Without a clock the
      // compatibility facade cannot complete that guard; leave it to explicit
      // owner poll(nowMs, ...) calls and return the original failure.
      return progress.status;
    }
    _cooperativeYield();
  }
  return Status::Error(Err::INDETERMINATE, "Shutdown ended without result");
}

// ============================================================================
// Diagnostics
// ============================================================================

Status ADS1115::probe() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  return _probeRaw();
}

Status ADS1115::_probeRaw() {
  uint16_t configReg = 0;
  const Status st = _readRegister16Raw(cmd::REG_CONFIG, configReg);
  if (isDefiniteAddressAbsence(st.code)) {
    return Status::Error(Err::DEVICE_NOT_FOUND, "ADS1115 address not acknowledged", st.detail);
  }
  return st;
}

Status ADS1115::recover() {
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  const uint32_t nowMs = _config.nowMs != nullptr ? _nowMs() : 0;
  const uint32_t budgetMs =
      compatibilityProfileBudgetMs(_config.i2cTimeoutMs, _config.clockStepMs);
  OperationToken token;
  Status st = startRecover(nowMs, nowMs + budgetMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  return _runCompatibilityOperation(token);
}

Status ADS1115::invalidateDeviceState() {
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  _loseDeviceState(
      Status::Error(Err::CONFIG_UNKNOWN, "Device state invalidated by the application"));
  return Status::Ok();
}

void ADS1115::_loseDeviceState(const Status& cause) {
  _replaceHardwareConfigDirty(cause);
  _thresholdsTrusted = false;
  // Nothing proves that the chip is idle. This also drops a waiting value and
  // makes the next recovery stop the chip and wait first.
  _requireConversionReconciliation();
}

Status ADS1115::generalCallReset() {
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  const uint8_t command = cmd::GENERAL_CALL_RESET;
  const Status st = _i2cWriteRaw(&command, 1, true);
  if (!st.ok() && !isUncertainWriteFailure(st.code)) {
    return st;
  }
  // An acknowledge can come from any device, so not even success proves the
  // state of this chip.
  _loseDeviceState(
      st.ok() ? Status::Error(Err::CONFIG_UNKNOWN, "General call reset sent") : st);
  return st;
}

Status ADS1115::readAlertResponse(AlertResponse& out) {
  if (!_bound) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not bound");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  uint8_t answer = 0;
  const Status st = _i2cReadRaw(cmd::ALERT_RESPONSE_ADDRESS, &answer, 1);
  if (st.ok()) {
    out.address = static_cast<uint8_t>(answer >> 1);
    out.aboveHighThreshold = (answer & 1U) != 0U;
  }
  return st;
}

Status ADS1115::getSettings(SettingsSnapshot& out) const {
  out.initialized = _initialized;
  out.bound = _bound;
  out.state = _driverState;
  out.configurationState = _configurationState;
  out.configGeneration = _configGeneration;
  out.operationKind = _operationKind;
  out.operationState = _operationState;
  out.operationToken = _operationToken;
  out.terminalResultAvailable = _terminalResultAvailable;
  out.i2cAddress = _config.i2cAddress;
  out.i2cTimeoutMs = _config.i2cTimeoutMs;
  out.offlineThreshold = _config.offlineThreshold;
  out.strictInitVerify = _config.strictInitVerify;
  out.hasNowMsHook = (_config.nowMs != nullptr);
  out.timebaseAvailable = out.hasNowMsHook;
  out.hasGpioReadHook = (_config.gpioRead != nullptr);
  out.hasCooperativeYieldHook = (_config.cooperativeYield != nullptr);
  out.hardwareConfigDirty = _hardwareConfigDirty;
  out.hardwareConfigDirtyError = _hardwareConfigDirtyError;
  out.hardwareConfigDirtyAddress = _hardwareConfigDirtyAddress;
  out.hardwareConfigUncertain = _hardwareConfigDirty;
  out.lastConfigApplyError = _hardwareConfigDirtyError;
  out.alertRdyPin = _config.alertRdyPin;
  out.alertRdyPinConfigured = isAlertRdyPinConfigured();
  out.conversionReadyModeEnabled = isConversionReadyModeEnabled();
  out.usesAlertRdyPin = usesAlertRdyPinForConversionReady();
  out.mux = _config.mux;
  out.gain = _config.gain;
  out.dataRate = _config.dataRate;
  out.mode = _config.mode;
  out.compMode = _config.compMode;
  out.compPolarity = _config.compPolarity;
  out.compLatch = _config.compLatch;
  out.compQueue = _config.compQueue;
  out.compThresholdHigh = _config.compThresholdHigh;
  out.compThresholdLow = _config.compThresholdLow;
  out.conversionStarted = _conversionStarted;
  out.conversionReady = _conversionReady;
  out.conversionStartMs = _conversionStartMsValid ? _conversionStartMs : 0;
  out.lastRawValue = _lastRawValue;
  return Status::Ok();
}

bool ADS1115::isAlertRdyPinConfigured() const {
  return _config.alertRdyPin >= 0 && _config.gpioRead != nullptr;
}

bool ADS1115::isConversionReadyModeEnabled() const {
  return isAlertRdyModeConfigured(_config);
}

bool ADS1115::usesAlertRdyPinForConversionReady() const {
  return useAlertRdyPin(_config);
}

// ============================================================================
// Conversion API
// ============================================================================

Status ADS1115::startConversion() {
  return startConversion(_config.mux);
}

Status ADS1115::startConversion(Mux mux) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidMux(mux)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid mux");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_config.mode == Mode::CONTINUOUS) {
    return Status::Error(Err::UNSUPPORTED_OPERATION, "Continuous mode active");
  }
  if (_singleShotMayBeActive()) {
    return Status::Error(Err::BUSY, "Conversion already in progress");
  }
  Status st = _checkComparatorUse(_config.compQueue);
  if (!st.ok()) {
    return st;
  }

  Mux prevMux = _config.mux;
  _config.mux = mux;

  uint16_t configReg = _buildConfigRegister() | cmd::OS_START;
  st = _writeRegister16Tracked(cmd::REG_CONFIG, configReg);
  const bool completionMsValid = _config.nowMs != nullptr;
  const uint32_t completionMs = completionMsValid ? _nowMs() : 0;
  if (!st.ok()) {
    _config.mux = prevMux;
    _markHardwareConfigDirtyIfClean(st);
    if (isUncertainWriteFailure(st.code)) {
      _conversionStarted = true;
      _conversionReady = false;
      _conversionStartMs = completionMs;
      _conversionStartMsValid = completionMsValid;
      _configurationState = ConfigurationState::UNKNOWN;
    }
    return st;
  }

  _conversionStarted = true;
  _conversionReady = false;
  _conversionStartMs = completionMs;
  _conversionStartMsValid = completionMsValid;
  if (mux != prevMux) {
    _configurationState = ConfigurationState::UNKNOWN;
  }
  return Status{Err::IN_PROGRESS, 0, "Conversion started"};
}

bool ADS1115::conversionReady() {
  bool ready = false;
  (void)readConversionReady(ready);
  return ready;
}

Status ADS1115::conversionReady(bool& ready) {
  return readConversionReady(ready);
}

Status ADS1115::readConversionReady(bool& ready) {
  ready = false;
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  const uint32_t nowMs = (_config.nowMs != nullptr) ? _nowMs() : _conversionStartMs;
  return _readConversionReadyAt(nowMs, ready);
}

Status ADS1115::_readConversionReadyAt(uint32_t nowMs, bool& ready) {
  ready = false;
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_conversionNeedsReconciliation) {
    return Status::Error(Err::CONFIG_UNKNOWN,
                         "Recover uncertain conversion state before readiness polling");
  }
  if (_conversionReady) {
    ready = true;
    return Status::Ok();
  }
  // Set by a failed conversion read: finished, but only the chip may say so.
  const bool askAgain = !_conversionStarted && _conversionStartMsValid;
  if (!_conversionStarted && !askAgain) {
    if (_config.mode == Mode::CONTINUOUS) {
      // An interrupted replay or shutdown can leave the ADC stopped while
      // the cached mode is still continuous. Elapsed time cannot restart it.
      return Status::Error(Err::CONFIG_UNKNOWN, "Continuous conversion stopped");
    }
    return Status::Ok();
  }

  if (!_conversionStartMsValid) {
    if (_config.mode == Mode::CONTINUOUS && _config.nowMs != nullptr) {
      _conversionStartMs = nowMs;
      _conversionStartMsValid = true;
    }
    return Status::Ok();
  }

  const bool continuous = _config.mode == Mode::CONTINUOUS;
  const uint32_t waitMs = getConversionTimeMs() + (continuous ? _continuousLeadMs : 0U);
  const uint32_t elapsedMs = elapsedSince(nowMs, _conversionStartMs);
  if (elapsedMs < waitMs && !askAgain) {
    return Status::Ok();
  }

  if (continuous || isAlertRdyAsserted(_config)) {
    _conversionStarted = continuous;
    _conversionReady = true;
    _continuousLeadMs = 0;
    _continuousSettleMs = 0;
    ready = true;
    return Status::Ok();
  }

  uint16_t configReg = 0;
  Status st = readRegister16(cmd::REG_CONFIG, configReg);
  if (!st.ok()) {
    _conversionStarted = false;
    _conversionReady = false;
    _conversionStartMs = 0;
    _conversionStartMsValid = false;
    return st;
  }

  if ((configReg & kConfigReadbackMask) !=
      (_buildConfigRegister() & kConfigReadbackMask)) {
    const Status mismatch = Status::Error(Err::READBACK_MISMATCH,
                                          "Config changed during conversion", configReg);
    _replaceHardwareConfigDirty(mismatch);
    _requireConversionReconciliation();
    return mismatch;
  }
  if ((configReg & cmd::MASK_OS) == cmd::OS_IDLE) {
    _conversionStarted = false;
    _conversionReady = true;
    _conversionStartMsValid = false;
    ready = true;
  } else if (elapsedMs >= waitMs + conversionWaitMs(DataRate::SPS_8, _config.clockStepMs)) {
    // Even the slowest rate would be done by now, so this chip never gets ready.
    const Status stuck =
        Status::Error(Err::TIMEOUT, "Conversion stayed busy", configReg);
    _replaceHardwareConfigDirty(stuck);
    _requireConversionReconciliation();
    return stuck;
  }

  return Status::Ok();
}

Status ADS1115::readRaw(int16_t& out) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }

  if (!_conversionReady) {
    bool ready = false;
    Status st = readConversionReady(ready);
    if (!st.ok()) {
      return st;
    }
    // A continuous value may be read twice. Only one from before the last start
    // or setting change is refused.
    const bool settled = _config.mode == Mode::CONTINUOUS &&
                         _continuousElapsedMs() >= _continuousSettleMs;
    if (!ready && !settled) {
      return Status::Error(Err::CONVERSION_NOT_READY, "Conversion not ready");
    }
  }

  return readLatestRaw(out);
}

Status ADS1115::readLatestRaw(int16_t& out) {
  uint16_t rawReg = 0;
  Status st = readRegister16(cmd::REG_CONVERSION, rawReg);
  if (!st.ok()) {
    if (_conversionReady && !_jobActive) {
      // Ready must come from the chip or from a new interval, not from before.
      if (_config.mode == Mode::CONTINUOUS) {
        _restartContinuousTiming(0U);
      } else {
        _conversionReady = false;
        _conversionStartMsValid = true;
      }
    }
    return st;
  }

  out = static_cast<int16_t>(rawReg);
  _lastRawValue = out;

  if (_config.mode == Mode::SINGLE_SHOT) {
    _conversionReady = false;
    // A register read alone cannot establish idle. Keep a pending OS poll due.
    if (!_conversionStarted) {
      _conversionStartMsValid = false;
    }
  } else if (_conversionStarted) {
    _restartContinuousTiming(0U);
  }

  return Status::Ok();
}

Status ADS1115::readVoltage(float& volts) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.mode == Mode::CONTINUOUS) {
    return Status::Error(Err::UNSUPPORTED_OPERATION,
                         "Scaled read requires single-shot mode");
  }
  if (_configurationState != ConfigurationState::VERIFIED ||
      _hardwareConfigDirty) {
    return Status::Error(Err::CONFIG_UNKNOWN,
                         "Verified single-shot configuration required for scaled read");
  }
  int16_t raw = 0;
  Status st = readRaw(raw);
  if (!st.ok()) {
    return st;
  }
  volts = rawToVoltage(raw);
  return Status::Ok();
}

Status ADS1115::readBlocking(int16_t& out, uint32_t timeoutMs) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.nowMs == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "nowMs required for blocking reads");
  }
  if (timeoutMs == 0 || timeoutMs > static_cast<uint32_t>(INT32_MAX)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid blocking timeout");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_terminalResultAvailable) {
    return Status::Error(Err::BUSY, "Take terminal result before blocking read");
  }
  if (_config.mode != Mode::SINGLE_SHOT) {
    return Status::Error(Err::UNSUPPORTED_OPERATION,
                         "Blocking fresh reads require single-shot mode");
  }
  const uint32_t nowMs = _nowMs();
  const uint32_t deadlineMs = nowMs + timeoutMs;
  ChannelRequest request;
  request.mux = _config.mux;
  request.gain = _config.gain;
  OperationToken token;
  Status st = startRead(request, nowMs, deadlineMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }

  uint32_t lastObservedMs = _nowMs();
  uint32_t sameTickPolls = 0;

  while (_jobActive) {
    uint32_t loopNowMs = _nowMs();
    if (loopNowMs == lastObservedMs) {
      if (sameTickPolls >= kMaxSameTickPolls * _config.clockStepMs) {
        const Status stalled = Status::Error(Err::CLOCK_STALLED,
                                             "Timebase did not advance",
                                             static_cast<int32_t>(sameTickPolls));
        if (_operationState == OperationState::RECONCILING) {
          // An earlier failure owns the result.
          _noteLaterStatus(stalled);
          return _abandonStatus;
        }
        if (_jobStartWriteAttempted) {
          (void)_abandonConversion(stalled, OperationState::FAILED, 0);
        } else {
          (void)_finishOperation(stalled, OperationState::FAILED, 0);
        }
        return stalled;
      }
      sameTickPolls++;
    } else {
      lastObservedMs = loopNowMs;
      sameTickPolls = 1;
    }

    PollResult progress = poll(loopNowMs, 1);
    if (progress.done) {
      OperationResult result;
      st = takeResult(token, result);
      if (!st.ok()) {
        return st;
      }
      if (!result.status.ok()) {
        return result.status;
      }
      if (!result.sampleValid) {
        return Status::Error(Err::RESULT_NOT_AVAILABLE, "Sample missing");
      }
      out = result.sample.rawCode;
      return Status::Ok();
    }
    if (progress.status.code == Err::TIMEOUT) {
      return progress.status;
    }
    _cooperativeYield();
  }
  return Status::Error(Err::INDETERMINATE, "Blocking read ended without result");
}

Status ADS1115::readBlockingVoltage(float& volts, uint32_t timeoutMs) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_config.mode == Mode::CONTINUOUS) {
    return Status::Error(Err::UNSUPPORTED_OPERATION,
                         "Blocking scaled read requires single-shot mode");
  }
  if (_configurationState != ConfigurationState::VERIFIED ||
      _hardwareConfigDirty) {
    return Status::Error(Err::CONFIG_UNKNOWN,
                         "Verified single-shot configuration required for scaled read");
  }
  int16_t raw = 0;
  Status st = readBlocking(raw, timeoutMs);
  if (!st.ok()) {
    return st;
  }
  volts = rawToVoltage(raw);
  return Status::Ok();
}

Status ADS1115::startSingleShot() {
  return startSingleShot(_config.mux);
}

Status ADS1115::startSingleShot(Mux mux) {
  if (_config.nowMs == nullptr) {
    return Status::Error(Err::INVALID_CONFIG,
                         "nowMs required by compatibility staged API");
  }
  ChannelRequest request;
  request.mux = mux;
  request.gain = _config.gain;
  const uint32_t nowMs = _nowMs();
  const uint64_t requestedMs = static_cast<uint64_t>(_config.i2cTimeoutMs) * 3ULL +
      conversionWaitMs(_config.dataRate, _config.clockStepMs) + 4ULL * _config.clockStepMs;
  const uint32_t durationMs = requestedMs > static_cast<uint64_t>(INT32_MAX)
                                  ? static_cast<uint32_t>(INT32_MAX)
                                  : static_cast<uint32_t>(requestedMs);
  OperationToken token;
  return startRead(request, nowMs, nowMs + durationMs, token);
}

PollResult ADS1115::pollSingleShot(uint32_t nowMs, uint8_t maxInstructions) {
  if (!_bound) {
    return poll(nowMs, maxInstructions);
  }
  if (_operationKind != OperationKind::READ_SINGLE_SHOT &&
      (_jobActive || _terminalResultAvailable)) {
    return _pollResult(Status::Error(Err::BUSY, "Different operation active"), 0);
  }
  if (_operationKind == OperationKind::NONE) {
    return _pollResult(Status::Error(Err::RESULT_NOT_AVAILABLE,
                                     "No single-shot job available"),
                       0);
  }
  return poll(nowMs, maxInstructions);
}

Status ADS1115::startApplyConfigJob() {
  if (_config.nowMs == nullptr) {
    return Status::Error(Err::INVALID_CONFIG,
                         "nowMs required by compatibility staged API");
  }
  const uint32_t nowMs = _nowMs();
  const uint32_t durationMs = compatibilityProfileBudgetMs(_config.i2cTimeoutMs, _config.clockStepMs);
  OperationToken token;
  return startApplyProfile(profileFromConfig(_config), nowMs, nowMs + durationMs, token);
}

PollResult ADS1115::pollApplyConfig(uint32_t nowMs, uint8_t maxInstructions) {
  if (!_bound) {
    return poll(nowMs, maxInstructions);
  }
  if (_operationKind != OperationKind::APPLY_PROFILE &&
      (_jobActive || _terminalResultAvailable)) {
    return _pollResult(Status::Error(Err::BUSY, "Different operation active"), 0);
  }
  if (_operationKind == OperationKind::NONE) {
    return _pollResult(Status::Error(Err::RESULT_NOT_AVAILABLE,
                                     "No config-apply job available"),
                       0);
  }
  return poll(nowMs, maxInstructions);
}

void ADS1115::cancelJob() {
  (void)cancelActiveOperation();
}

// ============================================================================
// Configuration
// ============================================================================

Status ADS1115::setMux(Mux mux) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidMux(mux)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid mux");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const Mux oldMux = _config.mux;
  _config.mux = mux;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.mux = oldMux;
  }
  return st;
}

Status ADS1115::setGain(Gain gain) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidGain(gain)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid gain");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const Gain oldGain = _config.gain;
  _config.gain = gain;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.gain = oldGain;
  }
  return st;
}

Status ADS1115::setDataRate(DataRate rate) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidDataRate(rate)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid data rate");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const DataRate oldDataRate = _config.dataRate;
  const uint32_t previousPeriodMs = getConversionTimeMs();
  _config.dataRate = rate;
  Status st = _writeConfigOnly(previousPeriodMs);
  if (!st.ok()) {
    _config.dataRate = oldDataRate;
  }
  return st;
}

Status ADS1115::setMode(Mode mode) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidMode(mode)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid mode");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const Mode oldMode = _config.mode;
  _config.mode = mode;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.mode = oldMode;
  }
  return st;
}

Status ADS1115::readConfig(uint16_t& config) {
  return readRegister16(cmd::REG_CONFIG, config);
}

Status ADS1115::writeConfig(uint16_t config) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }

  // No range check is needed: every CONFIG field occupies its full encoding
  // space, so all 65536 bit patterns are legal register values on this part.
  // The queue also depends on the thresholds, which this call does not write.
  const Status usable = _checkComparatorUse(
      static_cast<ComparatorQueue>((config & cmd::MASK_COMP_QUE) >> cmd::BIT_COMP_QUE));
  if (!usable.ok()) {
    return usable;
  }

  // PGA 110b/111b are datasheet aliases of 101b. Write the canonical encoding so
  // the typed cache matches hardware bit for bit and later masked readbacks do
  // not report a mismatch the driver caused itself.
  const Gain requestedGain =
      decodePgaBits(static_cast<uint8_t>((config & cmd::MASK_PGA) >> cmd::BIT_PGA));
  config = static_cast<uint16_t>(
      (config & ~cmd::MASK_PGA) |
      ((static_cast<uint16_t>(requestedGain) << cmd::BIT_PGA) & cmd::MASK_PGA));

  const Mode previousMode = _config.mode;
  const uint32_t previousPeriodMs = previousMode == Mode::CONTINUOUS ? getConversionTimeMs() : 0U;
  Status st = _writeRegister16Tracked(cmd::REG_CONFIG, config);
  if (!st.ok()) {
    _markHardwareConfigDirtyIfClean(st);
    return st;
  }

  _config.mux = static_cast<Mux>((config & cmd::MASK_MUX) >> cmd::BIT_MUX);
  _config.gain = requestedGain;
  _config.mode = static_cast<Mode>((config & cmd::MASK_MODE) >> cmd::BIT_MODE);
  _config.dataRate = static_cast<DataRate>((config & cmd::MASK_DR) >> cmd::BIT_DR);
  _config.compMode = static_cast<ComparatorMode>((config & cmd::MASK_COMP_MODE) >> cmd::BIT_COMP_MODE);
  _config.compPolarity = static_cast<ComparatorPolarity>((config & cmd::MASK_COMP_POL) >> cmd::BIT_COMP_POL);
  _config.compLatch = static_cast<ComparatorLatch>((config & cmd::MASK_COMP_LAT) >> cmd::BIT_COMP_LAT);
  _config.compQueue = static_cast<ComparatorQueue>((config & cmd::MASK_COMP_QUE) >> cmd::BIT_COMP_QUE);

  if (_config.mode == Mode::SINGLE_SHOT && ((config & cmd::MASK_OS) == cmd::OS_START)) {
    _conversionStarted = true;
    _conversionReady = false;
    _conversionStartMs = (_config.nowMs != nullptr) ? _nowMs() : 0;
    _conversionStartMsValid = _config.nowMs != nullptr;
  } else if (_config.mode == Mode::CONTINUOUS) {
    _restartContinuousTiming(std::max(previousPeriodMs, getConversionTimeMs()));
  } else {
    _conversionStarted = false;
    _conversionReady = false;
    _conversionStartMsValid = false;
  }

  if (previousMode == Mode::CONTINUOUS && _config.mode == Mode::SINGLE_SHOT) {
    _requireConversionReconciliation();
  }

  _desiredProfile = profileFromConfig(_config);

  _configurationState = ConfigurationState::UNKNOWN;

  return Status::Ok();
}

// ============================================================================
// Comparator
// ============================================================================

Status ADS1115::setThresholds(int16_t low, int16_t high) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  if (high <= low) {
    return Status::Error(Err::INVALID_PARAM, "High threshold must exceed low threshold");
  }

  // A running comparator sees the pair between the two writes. Choose the order
  // that keeps HI above LO, and stay in the ready pattern when leaving it.
  const bool lowFirst =
      low < _config.compThresholdHigh ||
      (low >= 0 && isReadyThresholdPattern(_config.compThresholdLow,
                                           _config.compThresholdHigh));
  if (_comparatorMayRun) {
    if (!_thresholdsTrusted) {
      return Status::Error(Err::CONFIG_UNKNOWN,
                           "Recover or disable the comparator before new thresholds");
    }
    if (!lowFirst && !isUsableThresholdPair(_config.compThresholdLow, high)) {
      return Status::Error(Err::INVALID_CONFIG,
                           "Disable the comparator before this threshold change");
    }
  }
  const uint8_t firstReg = lowFirst ? cmd::REG_LO_THRESH : cmd::REG_HI_THRESH;
  const uint8_t secondReg = lowFirst ? cmd::REG_HI_THRESH : cmd::REG_LO_THRESH;
  Status st = _writeRegister16Tracked(firstReg, static_cast<uint16_t>(lowFirst ? low : high));
  if (!st.ok()) {
    _markHardwareConfigDirtyIfClean(st);
    return st;
  }
  st = _writeRegister16Tracked(secondReg, static_cast<uint16_t>(lowFirst ? high : low));
  if (!st.ok()) {
    _replaceHardwareConfigDirty(st);
    return st;
  }

  _config.compThresholdLow = low;
  _config.compThresholdHigh = high;
  _thresholdsTrusted = true;
  _desiredProfile = profileFromConfig(_config);
  _configurationState = ConfigurationState::UNKNOWN;
  return Status::Ok();
}

Status ADS1115::getThresholds(int16_t& low, int16_t& high) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }

  uint16_t lowReg = 0;
  uint16_t highReg = 0;
  Status st = readRegister16(cmd::REG_LO_THRESH, lowReg);
  if (!st.ok()) {
    return st;
  }
  // Judge each word at once: a failed second read must not hide drift that the
  // first read has already proven.
  _noteObservedThreshold(lowReg, _config.compThresholdLow);
  st = readRegister16(cmd::REG_HI_THRESH, highReg);
  if (!st.ok()) {
    return st;
  }
  _noteObservedThreshold(highReg, _config.compThresholdHigh);

  low = static_cast<int16_t>(lowReg);
  high = static_cast<int16_t>(highReg);
  return Status::Ok();
}

Status ADS1115::setComparatorMode(ComparatorMode mode) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidCompMode(mode)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid comparator mode");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const ComparatorMode oldMode = _config.compMode;
  _config.compMode = mode;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.compMode = oldMode;
  }
  return st;
}

Status ADS1115::setComparatorPolarity(ComparatorPolarity polarity) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidCompPolarity(polarity)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid comparator polarity");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const ComparatorPolarity oldPolarity = _config.compPolarity;
  _config.compPolarity = polarity;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.compPolarity = oldPolarity;
  }
  return st;
}

Status ADS1115::setComparatorLatch(ComparatorLatch latch) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidCompLatch(latch)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid comparator latch");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const ComparatorLatch oldLatch = _config.compLatch;
  _config.compLatch = latch;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.compLatch = oldLatch;
  }
  return st;
}

Status ADS1115::setComparatorQueue(ComparatorQueue queue) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidCompQueue(queue)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid comparator queue");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  const ComparatorQueue oldQueue = _config.compQueue;
  _config.compQueue = queue;
  Status st = _writeConfigOnly();
  if (!st.ok()) {
    _config.compQueue = oldQueue;
  }
  return st;
}

Status ADS1115::enableConversionReadyPin() {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }

  const int16_t oldLow = _config.compThresholdLow;
  const int16_t oldHigh = _config.compThresholdHigh;
  const ComparatorQueue oldQueue = _config.compQueue;
  const ComparatorMode oldMode = _config.compMode;
  const ComparatorLatch oldLatch = _config.compLatch;

  _config.compThresholdLow = 0;
  _config.compThresholdHigh = -32768;  // 0x8000 as int16_t
  _config.compQueue = ComparatorQueue::ASSERT_1;
  _config.compMode = ComparatorMode::TRADITIONAL;
  _config.compLatch = ComparatorLatch::NON_LATCHING;

  Status st = _applyCachedConfigSynchronously();
  if (!st.ok()) {
    _config.compThresholdLow = oldLow;
    _config.compThresholdHigh = oldHigh;
    _config.compQueue = oldQueue;
    _config.compMode = oldMode;
    _config.compLatch = oldLatch;
  }
  return st;
}

Status ADS1115::_applyCachedConfigSynchronously() {
  const uint32_t nowMs = _config.nowMs != nullptr ? _nowMs() : 0;
  const uint32_t budgetMs =
      compatibilityProfileBudgetMs(_config.i2cTimeoutMs, _config.clockStepMs);
  OperationToken token;
  Status st = startApplyProfile(profileFromConfig(_config), nowMs, nowMs + budgetMs, token);
  if (st.code != Err::IN_PROGRESS) {
    return st;
  }
  return _runCompatibilityOperation(token);
}

Status ADS1115::_runCompatibilityOperation(OperationToken token) {
  const bool hasClock = _config.nowMs != nullptr;
  uint32_t lastNowMs = hasClock ? _nowMs() : 0U;
  uint32_t sameTickPolls = 0;
  while (_jobActive) {
    const uint32_t nowMs = hasClock ? _nowMs() : 0U;
    if (nowMs == lastNowMs) {
      if (++sameTickPolls >= kMaxSameTickPolls * _config.clockStepMs) {
        const Status stalled = Status::Error(Err::CLOCK_STALLED,
                                             "Timebase did not advance",
                                             static_cast<int32_t>(sameTickPolls));
        if (_operationState != OperationState::RECONCILING) {
          if (_jobAnyWriteConfirmed || _conversionNeedsReconciliation) {
            _replaceHardwareConfigDirty(stalled);
            _requireConversionReconciliation();
            (void)_abandonConversion(stalled, OperationState::FAILED, 0);
          } else {
            _configurationState = _configurationStateBeforeOperation;
            (void)_finishOperation(stalled, OperationState::FAILED, 0);
          }
        }
        return stalled;
      }
    } else {
      lastNowMs = nowMs;
      sameTickPolls = 1;
    }
    const PollResult progress = poll(nowMs, kMaxJobInstructions);
    if (progress.done) {
      OperationResult result;
      const Status st = takeResult(token, result);
      return st.ok() ? result.status : st;
    }
    if (_operationState == OperationState::RECONCILING) {
      // Preserve the original failure and leave its bus-silent cleanup to the
      // owner. Consuming/overwriting it here would hide uncertain hardware.
      return progress.status;
    }
    if (!hasClock && _shutdownWaitForIdle) {
      return Status::Error(Err::INVALID_CONFIG,
                           "nowMs required for idle verification; continue owner poll");
    }
    _cooperativeYield();
  }
  return Status::Error(Err::INDETERMINATE, "Operation ended without a result");
}

Status ADS1115::disableComparator() {
  return setComparatorQueue(ComparatorQueue::DISABLE);
}

// ============================================================================
// Utility
// ============================================================================

float ADS1115::rawToVoltage(int16_t raw) const {
  return raw * getLsbVoltage();
}

float ADS1115::getLsbVoltage() const {
  static constexpr float lsbTable[] = {
    187.5e-6f,
    125.0e-6f,
    62.5e-6f,
    31.25e-6f,
    15.625e-6f,
    7.8125e-6f
  };

  uint8_t index = static_cast<uint8_t>(_config.gain);
  if (index >= (sizeof(lsbTable) / sizeof(lsbTable[0]))) {
    index = static_cast<uint8_t>(Gain::FSR_2_048V);
  }
  return lsbTable[index];
}

uint32_t ADS1115::getConversionTimeMs() const {
  return conversionWaitMs(_config.dataRate, _config.clockStepMs);
}

Status ADS1115::_jobBusyStatus() const {
  return Status::Error(Err::BUSY, "Poll job active");
}

uint8_t ADS1115::_instructionBudget(uint8_t maxInstructions) const {
  return (maxInstructions > kMaxJobInstructions) ? kMaxJobInstructions : maxInstructions;
}

PollResult ADS1115::_pollResult(Status status, uint8_t instructionsUsed) const {
  PollResult result;
  result.status = status;
  result.instructionsUsed = instructionsUsed;
  result.done = !_jobActive;
  result.state = _jobState;
  result.token = _operationToken;
  result.kind = _operationKind;
  result.operationState = _operationState;
  return result;
}

PollResult ADS1115::_finishOperation(const Status& status, OperationState state,
                                     uint8_t transactionsUsed, bool sampleValid) {
  if (_conversionNeedsReconciliation) {
    _configurationState = ConfigurationState::UNKNOWN;
  }
  _jobActive = false;
  _operationState = state;
  _lastJobStatus = status;
  if (state == OperationState::SUCCEEDED) {
    _jobState = JobState::COMPLETE;
  } else if (state == OperationState::CANCELLED) {
    _jobState = JobState::CANCELLED;
  } else if (state == OperationState::TIMED_OUT) {
    _jobState = JobState::TIMED_OUT;
  } else {
    _jobState = JobState::FAILED;
  }
  _terminalResult = OperationResult{};
  _terminalResult.token = _operationToken;
  _terminalResult.kind = _operationKind;
  _terminalResult.state = state;
  _terminalResult.status = status;
  _terminalResult.laterStatus = _laterStatus;
  _terminalResult.sampleValid = sampleValid;
  _terminalResult.hardwareStateUncertain =
      _configurationState == ConfigurationState::UNKNOWN || _hardwareConfigDirty;
  if (sampleValid) {
    _terminalResult.sample = _workingSample;
  }
  _terminalResultAvailable = true;
  return _pollResult(status, transactionsUsed);
}

void ADS1115::_noteLaterStatus(const Status& later) {
  if (_laterStatus.ok() && later.code != _abandonStatus.code) {
    _laterStatus = later;
  }
}

bool ADS1115::_singleShotMayBeActive() const {
  return _conversionNeedsReconciliation ||
         (_config.mode == Mode::SINGLE_SHOT && _conversionStarted) ||
         (_operationKind == OperationKind::READ_SINGLE_SHOT &&
          (_jobStartWriteAttempted || _jobActive));
}

// True after a mode change was written and before idle or the new continuous
// profile is verified. Ending the job here needs the quiet interval first.
bool ADS1115::_modeWriteMayStillConvert() const {
  return _jobAnyWriteConfirmed &&
         (_shutdownWaitForIdle || _conversionNeedsReconciliation);
}

DataRate ADS1115::_operationGuardDataRate() const {
  if (_conversionNeedsReconciliation || _hardwareConfigDirty ||
      _configurationState == ConfigurationState::UNKNOWN ||
      ((_operationKind == OperationKind::SHUTDOWN || _resumeApplyAfterIdle) &&
       _configurationStateBeforeOperation != ConfigurationState::VERIFIED)) {
    return DataRate::SPS_8;
  }
  return _desiredProfile.dataRate;
}

Status ADS1115::_activeHardwareBusyStatus() const {
  return Status::Error(Err::BUSY, "Conversion may still be active");
}

void ADS1115::_resetOperationScratch() {
  _jobActive = false;
  _jobState = JobState::IDLE;
  _lastJobStatus = Status::Ok();
  _jobConfigRegister = 0;
  _channelRequest = ChannelRequest{};
  _jobStartWriteAttempted = false;
  _jobAnyWriteConfirmed = false;
  _jobWaitStartMs = 0;
  _jobWaitDurationMs = 0;
  _jobWaitStartPending = false;
  _shutdownWaitForIdle = false;
  _resumeApplyAfterIdle = false;
  _abandonStatus = Status::Ok();
  _laterStatus = Status::Ok();
  _abandonTerminalState = OperationState::FAILED;
  _abandonWaitStartPending = false;
  _abandonWaitStartMs = 0;
  _abandonWaitDurationMs = 0;
  _workingSample = SampleResult{};
}

void ADS1115::_loadProfileIntoConfig(const DeviceProfile& profile) {
  _config.i2cAddress = profile.i2cAddress;
  _config.mux = profile.defaultMux;
  _config.gain = profile.defaultGain;
  _config.dataRate = profile.dataRate;
  _config.mode = profile.mode;
  _config.compMode = profile.comparator.mode;
  _config.compPolarity = profile.comparator.polarity;
  _config.compLatch = profile.comparator.latch;
  _config.compQueue = profile.comparator.queue;
  _config.compThresholdLow = profile.comparator.lowThreshold;
  _config.compThresholdHigh = profile.comparator.highThreshold;
}

uint16_t ADS1115::_buildConfigRegisterFor(const DeviceProfile& profile, Mux mux,
                                           Gain gain) const {
  uint16_t config = 0;
  config |= (static_cast<uint16_t>(mux) << cmd::BIT_MUX) & cmd::MASK_MUX;
  config |= (static_cast<uint16_t>(gain) << cmd::BIT_PGA) & cmd::MASK_PGA;
  config |= (static_cast<uint16_t>(profile.mode) << cmd::BIT_MODE) & cmd::MASK_MODE;
  config |= (static_cast<uint16_t>(profile.dataRate) << cmd::BIT_DR) & cmd::MASK_DR;
  config |= (static_cast<uint16_t>(profile.comparator.mode) << cmd::BIT_COMP_MODE) &
            cmd::MASK_COMP_MODE;
  config |= (static_cast<uint16_t>(profile.comparator.polarity) << cmd::BIT_COMP_POL) &
            cmd::MASK_COMP_POL;
  config |= (static_cast<uint16_t>(profile.comparator.latch) << cmd::BIT_COMP_LAT) &
            cmd::MASK_COMP_LAT;
  config |= (static_cast<uint16_t>(profile.comparator.queue) << cmd::BIT_COMP_QUE) &
            cmd::MASK_COMP_QUE;
  return config;
}

// ============================================================================
// Transport Wrappers
// ============================================================================

Status ADS1115::_i2cWriteReadRaw(const uint8_t* txBuf, size_t txLen,
                                 uint8_t* rxBuf, size_t rxLen) {
  if (_config.i2cWriteRead == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "I2C read callback missing");
  }
  if (txBuf == nullptr || txLen == 0 || rxBuf == nullptr || rxLen == 0) {
    return Status::Error(Err::INVALID_PARAM, "Invalid I2C read parameters");
  }
  const uint32_t timeoutMs = (_jobActive && _activeTransferTimeoutMs != 0)
                                 ? _activeTransferTimeoutMs
                                 : _config.i2cTimeoutMs;
  return terminalTransportStatus(_config.i2cWriteRead(_config.i2cAddress, txBuf, txLen,
                              rxBuf, rxLen, timeoutMs,
                              _config.i2cUser));
}

Status ADS1115::_i2cWriteRaw(const uint8_t* buf, size_t len, bool generalCall) {
  if (_config.i2cWrite == nullptr) {
    return Status::Error(Err::INVALID_CONFIG, "I2C write callback missing");
  }
  if (buf == nullptr || len == 0) {
    return Status::Error(Err::INVALID_PARAM, "Invalid I2C write parameters");
  }
  const uint32_t timeoutMs = (_jobActive && _activeTransferTimeoutMs != 0)
                                 ? _activeTransferTimeoutMs
                                 : _config.i2cTimeoutMs;
  const uint8_t address = generalCall ? cmd::GENERAL_CALL_ADDRESS : _config.i2cAddress;
  return terminalTransportStatus(_config.i2cWrite(address, buf, len,
                          timeoutMs, _config.i2cUser));
}

Status ADS1115::_i2cReadRaw(uint8_t address, uint8_t* rxBuf, size_t rxLen) {
  if (_config.i2cRead == nullptr) {
    return Status::Error(Err::UNSUPPORTED_OPERATION, "I2C read callback missing");
  }
  return terminalTransportStatus(_config.i2cRead(address, rxBuf, rxLen,
                          _config.i2cTimeoutMs, _config.i2cUser));
}

Status ADS1115::_i2cWriteReadTracked(const uint8_t* txBuf, size_t txLen,
                                     uint8_t* rxBuf, size_t rxLen) {
  Status st = _i2cWriteReadRaw(txBuf, txLen, rxBuf, rxLen);
  if (st.code == Err::INVALID_CONFIG || st.code == Err::INVALID_PARAM) {
    return st;
  }
  return _updateHealth(st);
}

Status ADS1115::_i2cWriteTracked(const uint8_t* buf, size_t len) {
  Status st = _i2cWriteRaw(buf, len);
  if (st.code == Err::INVALID_CONFIG || st.code == Err::INVALID_PARAM) {
    return st;
  }
  return _updateHealth(st);
}

// ============================================================================
// Register Access
// ============================================================================

Status ADS1115::readRegister16(uint8_t reg, uint16_t& value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  return _readRegister16Tracked(reg, value);
}

Status ADS1115::writeRegister16(uint8_t reg, uint16_t value) {
  if (!_initialized) {
    return Status::Error(Err::NOT_INITIALIZED, "Driver not initialized");
  }
  if (!isValidRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register");
  }
  if (!isWritableRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Register is read-only");
  }
  if (_jobActive) {
    return _jobBusyStatus();
  }
  if (_singleShotMayBeActive()) {
    return _activeHardwareBusyStatus();
  }
  Status st = _writeRegister16Tracked(reg, value);
  if (!st.ok()) {
    _markHardwareConfigDirtyIfClean(st);
    return st;
  }
  _replaceHardwareConfigDirty(
      Status::Error(Err::HARDWARE_CONFIG_DIRTY,
                    "Raw register write changed hardware config", reg));
  if (reg == cmd::REG_CONFIG) {
    _requireConversionReconciliation();
  }
  return Status::Ok();
}

Status ADS1115::_readRegister16Tracked(uint8_t reg, uint16_t& value) {
  if (!isValidRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register");
  }
  uint8_t rx[2] = {0, 0};
  Status st = _i2cWriteReadTracked(&reg, 1, rx, sizeof(rx));
  if (!st.ok()) {
    return st;
  }
  value = (static_cast<uint16_t>(rx[0]) << 8) | rx[1];
  if (reg == cmd::REG_CONFIG) {
    _comparatorMayRun = (value & cmd::MASK_COMP_QUE) != cmd::COMP_QUE_DISABLE;
  }
  return Status::Ok();
}

Status ADS1115::_writeRegister16Tracked(uint8_t reg, uint16_t value) {
  if (!isValidRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register");
  }
  if (!isWritableRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Register is read-only");
  }
  uint8_t tx[3] = {
    reg,
    static_cast<uint8_t>((value >> 8) & 0xFF),
    static_cast<uint8_t>(value & 0xFF)
  };
  Status st = _i2cWriteTracked(tx, sizeof(tx));
  if (st.ok() || isUncertainWriteFailure(st.code)) {
    if (reg == cmd::REG_CONFIG) {
      _comparatorMayRun =
          !st.ok() || (value & cmd::MASK_COMP_QUE) != cmd::COMP_QUE_DISABLE;
    } else {
      // The caller proves the pair again when both registers hold it.
      _thresholdsTrusted = false;
    }
  }
  if (reg == cmd::REG_CONFIG && isUncertainWriteFailure(st.code)) {
    _requireConversionReconciliation();
  } else if (st.ok() && reg == cmd::REG_CONFIG && _jobActive &&
             _jobState == JobState::APPLY_WRITE_CONFIG &&
             (value & cmd::MASK_MODE) == cmd::MODE_CONTINUOUS) {
    // A failed later verification must not forget the continuous conversion
    // this apply already started. Full successful verification clears it.
    _requireConversionReconciliation();
  }
  return st;
}

Status ADS1115::_readRegister16Raw(uint8_t reg, uint16_t& value) {
  if (!isValidRegister(reg)) {
    return Status::Error(Err::INVALID_PARAM, "Invalid register");
  }
  uint8_t rx[2] = {0, 0};
  Status st = _i2cWriteReadRaw(&reg, 1, rx, sizeof(rx));
  if (!st.ok()) {
    return st;
  }
  value = (static_cast<uint16_t>(rx[0]) << 8) | rx[1];
  return Status::Ok();
}

// ============================================================================
// Health Tracking
// ============================================================================

Status ADS1115::_updateHealth(const Status& st) {
  const uint32_t nowMs = _jobActive ? _pollNowMs : _nowMs();

  if (st.ok()) {
    _lastOkMs = nowMs;
    _consecutiveFailures = 0;
    if (_totalSuccess < UINT32_MAX) {
      _totalSuccess++;
    }

    if (_initialized) {
      _driverState = DriverState::READY;
    }
  } else {
    _lastErrorMs = nowMs;
    _lastError = st;

    if (_consecutiveFailures < UINT8_MAX) {
      _consecutiveFailures++;
    }
    if (_totalFailures < UINT32_MAX) {
      _totalFailures++;
    }

    if (_initialized) {
      if (_config.offlineThreshold != 0 &&
          _consecutiveFailures >= _config.offlineThreshold) {
        _driverState = DriverState::OFFLINE;
      } else {
        _driverState = DriverState::DEGRADED;
      }
    }
  }

  return st;
}

// ============================================================================
// Internal
// ============================================================================

uint32_t ADS1115::_continuousElapsedMs() const {
  // Without a hook, credit only time already observed by service().
  const uint32_t observedMs = _config.nowMs != nullptr ? _nowMs() : _lastServiceMs;
  return _conversionStartMsValid ? elapsedSince(observedMs, _conversionStartMs) : 0U;
}

void ADS1115::_restartContinuousTiming(uint32_t minimumLeadMs) {
  // TI SBAS444E section 7.4.2.2: an in-flight conversion keeps its old
  // settings. Carry only its remaining time, never the whole settling wait.
  // A latest read adds no lead, but still requires one period after the read.
  const uint32_t elapsedMs = _continuousElapsedMs();
  if (!_conversionStarted) {
    // A stopped ADC has no old conversion, even if the cached mode is continuous.
    _continuousLeadMs = getConversionTimeMs();
  } else {
    const uint32_t remainingMs = _continuousLeadMs - std::min(_continuousLeadMs, elapsedMs);
    _continuousLeadMs = std::max(remainingMs, minimumLeadMs);
  }
  // A read moves the start of the timing, but not the end of the settling.
  _continuousSettleMs = minimumLeadMs != 0U
                            ? _continuousLeadMs + getConversionTimeMs()
                            : _continuousSettleMs - std::min(_continuousSettleMs, elapsedMs);
  _conversionStarted = true;
  _conversionReady = false;
  _conversionStartMs = _nowMs();
  _conversionStartMsValid = _config.nowMs != nullptr;
}

// The comparator may run only with a usable pair that the chip surely holds.
Status ADS1115::_checkComparatorUse(ComparatorQueue queue) const {
  if (queue == ComparatorQueue::DISABLE) {
    return Status::Ok();
  }
  if (!_thresholdsTrusted) {
    return Status::Error(Err::CONFIG_UNKNOWN,
                         "Recover the thresholds before comparator use");
  }
  return isUsableThresholdPair(_config.compThresholdLow, _config.compThresholdHigh)
             ? Status::Ok()
             : Status::Error(Err::INVALID_CONFIG,
                             "Retained thresholds do not allow an enabled comparator");
}

Status ADS1115::_writeConfigOnly(uint32_t previousPeriodMs) {
  Status st = _checkComparatorUse(_config.compQueue);
  if (!st.ok()) {
    return st;
  }
  const bool wasConverting = _conversionStarted;
  st = _writeRegister16Tracked(cmd::REG_CONFIG, _buildConfigRegister());
  if (!st.ok()) {
    _markHardwareConfigDirtyIfClean(st);
    return st;
  }

  if (_config.mode == Mode::CONTINUOUS) {
    _restartContinuousTiming(std::max(previousPeriodMs, getConversionTimeMs()));
  } else {
    _conversionStarted = false;
    _conversionReady = false;
    _conversionStartMs = 0;
    _conversionStartMsValid = false;
    if (wasConverting) {
      // MODE=single stops continuous conversion only after its current cycle.
      _requireConversionReconciliation();
    }
  }
  // The operator's mutation is the new desired profile, so a later
  // recover()/startRecover() replays what was set instead of silently
  // reverting to the profile captured at bind()/begin().
  _desiredProfile = profileFromConfig(_config);
  _configurationState = ConfigurationState::UNKNOWN;
  return Status::Ok();
}

void ADS1115::_requireConversionReconciliation() {
  _conversionNeedsReconciliation = true;
  _continuousLeadMs = 0;
  _conversionStarted = true;
  _conversionReady = false;
  _conversionStartMsValid = false;
}

Status ADS1115::_verifyJobReadback(uint8_t reg, uint16_t expected, const char* message,
                                   uint16_t* observedOut) {
  uint16_t observed = 0;
  Status st = _readRegister16Tracked(reg, observed);
  if (!st.ok()) {
    return st;
  }
  if (observedOut != nullptr) {
    *observedOut = observed;
  }

  uint16_t expectedComparable = expected;
  uint16_t observedComparable = observed;
  if (reg == cmd::REG_CONFIG) {
    expectedComparable &= kConfigReadbackMask;
    observedComparable &= kConfigReadbackMask;
  }
  if (observedComparable != expectedComparable) {
    return Status::Error(Err::READBACK_MISMATCH, message,
                         static_cast<int32_t>(observed));
  }
  return Status::Ok();
}

void ADS1115::_replaceHardwareConfigDirty(const Status& st) {
  _hardwareConfigDirty = true;
  _hardwareConfigDirtyError = st;
  _hardwareConfigDirtyAddress = _config.i2cAddress;
  if (_bound) {
    _configurationState = ConfigurationState::UNKNOWN;
  }
}

void ADS1115::_markHardwareConfigDirtyIfClean(const Status& st) {
  if (_hardwareConfigDirty || !isUncertainWriteFailure(st.code)) {
    return;
  }
  _replaceHardwareConfigDirty(st);
}

void ADS1115::_noteObservedThreshold(uint16_t observed, int16_t expected) {
  if (static_cast<int16_t>(observed) != expected) {
    _thresholdsTrusted = false;
    _markHardwareConfigDirtyIfClean(
        Status::Error(Err::READBACK_MISMATCH, "Threshold drift observed", observed));
  }
}

void ADS1115::_clearHardwareConfigDirty() {
  _hardwareConfigDirty = false;
  _hardwareConfigDirtyError = Status::Ok();
  _hardwareConfigDirtyAddress = kInvalidDirtyAddress;
}

uint16_t ADS1115::_buildConfigRegister() const {
  return _buildConfigRegisterFor(profileFromConfig(_config), _config.mux, _config.gain);
}

uint32_t ADS1115::_nowMs() const {
  if (_config.nowMs != nullptr) {
    return _config.nowMs(_config.timeUser);
  }
  return 0;
}

void ADS1115::_cooperativeYield() const {
  if (_config.cooperativeYield != nullptr) {
    _config.cooperativeYield(_config.timeUser);
  }
}

} // namespace ADS1115
