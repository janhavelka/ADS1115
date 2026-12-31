/// @file Wire.h
/// @brief Minimal Wire stub for native testing
#pragma once

#include <cstdint>
#include <cstddef>

#ifndef I2C_BUFFER_LENGTH
#define I2C_BUFFER_LENGTH 128
#endif

class TwoWire {
public:
  uint32_t _beginCalls = 0;
  uint32_t _beginFrequency = 0;
  uint32_t _clockCalls = 0;
  uint8_t _endResult = 0;
  size_t _maxReceived = SIZE_MAX;
  bool begin(int, int, uint32_t frequency = 0) {
    ++_beginCalls;
    _beginFrequency = frequency;
    return true;
  }
  bool setClock(uint32_t) {
    ++_clockCalls;
    return true;
  }
  void setTimeOut(uint32_t timeoutMs) { _timeoutMs = timeoutMs; }
  uint32_t getTimeOut() const { return _timeoutMs; }

  void beginTransmission(uint8_t addr) {
    (void)addr;
    _txLen = 0;
  }
  size_t write(const uint8_t* data, size_t len) {
    (void)data;
    const size_t available = _txLen < I2C_BUFFER_LENGTH
        ? I2C_BUFFER_LENGTH - _txLen
        : 0;
    const size_t accepted = (len < available) ? len : available;
    _txLen += accepted;
    return accepted;
  }
  uint8_t endTransmission(bool = true) { return _endResult; }

  size_t requestFrom(uint8_t, size_t len) {
    _rxLen = len < _maxReceived ? len : _maxReceived;
    _rxIdx = 0;
    return _rxLen;
  }

  int available() { return _rxLen - _rxIdx; }
  int read() {
    if (_rxIdx < _rxLen) {
      ++_rxIdx;
      return 0;
    }
    return -1;
  }

private:
  size_t _txLen = 0;
  size_t _rxLen = 0;
  size_t _rxIdx = 0;
  uint32_t _timeoutMs = 0;
};

extern TwoWire Wire;
