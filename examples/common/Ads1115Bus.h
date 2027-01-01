// The I2C callbacks of the driver on the shared bus of testkit/, for Arduino and ESP-IDF.
#pragma once

#include <ADS1115/Config.h>

#include "testkit/testkit_i2c.h"

namespace ads1115_bus {

inline ADS1115::Status answer(const testkit::I2cResult& r) {
  using ADS1115::Err;
  if (r.ok()) return ADS1115::Status::Ok();
  if (r.cause == testkit::I2cCause::Timeout) return ADS1115::Status::Error(Err::I2C_TIMEOUT, "I2C timeout", r.raw);  // also a lock that was not free
  if (!r.sent) return ADS1115::Status::Error(Err::INVALID_PARAM, "Refused before the bus was used", r.raw);
  if (r.cause == testkit::I2cCause::Nack) return ADS1115::Status::Error(Err::I2C_NACK_ADDR, "Nobody answers at this address", r.raw);  // only from probe()
  return ADS1115::Status::Error(Err::I2C_ERROR, r.maybeNack ? "I2C error, maybe no acknowledge" : "I2C error", r.raw);
}
inline ADS1115::Status write(uint8_t address, const uint8_t* data, size_t size, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->write(address, data, size, limitMs));
}
inline ADS1115::Status writeRead(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->transfer(address, tx, txSize, rx, rxSize, limitMs));
}
inline ADS1115::Status read(uint8_t address, uint8_t* data, size_t size, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->read(address, data, size, limitMs));
}

/// For ADS1115::Config and ADS1115::DriverConfig. The bus must live as long as the driver uses it.
template <class DriverSetup>
void connect(DriverSetup& setup, testkit::I2cBus& bus) {
  setup.i2cWrite = write;
  setup.i2cWriteRead = writeRead;
  setup.i2cRead = read;  // only for the SMBus alert response
  setup.i2cUser = &bus;
}

}  // namespace ads1115_bus
