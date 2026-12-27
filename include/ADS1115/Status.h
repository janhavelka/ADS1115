/// @file Status.h
/// @brief Error codes and status handling for ADS1115 driver
#pragma once

#include <cstdint>

namespace ADS1115 {

/// @brief Error codes for all ADS1115 operations.
enum class Err : uint8_t {
  OK = 0,                    ///< Operation successful
  NOT_INITIALIZED,           ///< Required compatibility or owner initialization has not completed
  INVALID_CONFIG,            ///< Invalid configuration parameter
  I2C_ERROR,                 ///< I2C communication failure
  TIMEOUT,                   ///< Operation timed out
  INVALID_PARAM,             ///< Invalid parameter value
  DEVICE_NOT_FOUND,          ///< Device did not acknowledge a probe/read when absence is definite
  CONVERSION_NOT_READY,      ///< Conversion not yet complete
  MEASUREMENT_NOT_READY = CONVERSION_NOT_READY, ///< Alias for cross-library uniformity
  BUSY,                      ///< Active work, possible conversion activity or a pending result blocks the request
  IN_PROGRESS,               ///< Work accepted. Poll the operation or check direct conversion readiness.
  I2C_NACK_ADDR,             ///< I2C address phase was not acknowledged
  I2C_NACK_DATA,             ///< I2C data phase was not acknowledged
  I2C_TIMEOUT,               ///< I2C transaction timed out
  I2C_BUS,                   ///< I2C bus or arbitration error
  OFFLINE,                   ///< Passive health state reached the configured failure threshold
  UNSUPPORTED_OPERATION,     ///< Requested operation is not valid for the current driver/device mode
  READBACK_MISMATCH,         ///< Strict register read-back did not match the expected writable fields
  HARDWARE_CONFIG_DIRTY,     ///< Hardware/cache synchronization is known dirty or stale
  CLOCK_STALLED,             ///< Supplied monotonic timebase did not advance while waiting
  CANCELLED,                 ///< Operation was cancelled by the caller
  CONFIG_UNKNOWN,            ///< Typed result is unsafe because hardware configuration is not verified
  RESULT_NOT_AVAILABLE,      ///< No unconsumed terminal result is available
  TOKEN_MISMATCH,            ///< Requested result token does not match the pending terminal result
  INDETERMINATE              ///< Hardware effect or final state cannot be confirmed
};

/// @brief Status structure returned by all fallible operations.
struct Status {
  Err code = Err::OK;         ///< Stable library error code
  int32_t detail = 0;        ///< Implementation-specific detail such as raw transport code or observed register value
  const char* msg = "";      ///< Static string describing the error

  /// Construct a successful default status.
  constexpr Status() = default;
  /// Construct an explicit status value.
  /// @param codeIn Stable library error code.
  /// @param detailIn Transport/register detail meaningful to the caller.
  /// @param msgIn Pointer to a static-lifetime diagnostic string.
  constexpr Status(Err codeIn, int32_t detailIn, const char* msgIn)
      : code(codeIn), detail(detailIn), msg(msgIn) {}
  
  /// @return true if operation succeeded
  constexpr bool ok() const { return code == Err::OK; }

  /// @return true if the status matches the provided error code
  /// @param err Error code to compare.
  constexpr bool is(Err err) const { return code == err; }
  
  /// @return true if operation in progress (not a failure)
  constexpr bool inProgress() const { return code == Err::IN_PROGRESS; }

  /// @return true if operation succeeded
  explicit constexpr operator bool() const { return ok(); }
  
  /// Create a success status.
  /// @return Status with code OK, detail zero, and a static message.
  static constexpr Status Ok() { return Status{Err::OK, 0, "OK"}; }
  
  /// Create an error status.
  /// @param err Stable library error code.
  /// @param message Pointer to a static-lifetime diagnostic string.
  /// @param detailCode Optional transport/register-specific detail.
  /// @return Status containing the supplied fields.
  static constexpr Status Error(Err err, const char* message, int32_t detailCode = 0) {
    return Status{err, detailCode, message};
  }
};

} // namespace ADS1115
