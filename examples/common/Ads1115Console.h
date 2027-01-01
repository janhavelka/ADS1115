// Diagnostic console of the ADS1115, one source for Arduino, ESP-IDF and the PC test.
#pragma once

#include <ADS1115/ADS1115.h>

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

/// What the main program gives to the console.
struct Ads1115Board {
  testkit::Port& port;
  testkit::I2cBus& bus;
  const char* commit;     // 40 digits or "unknown"
  const char* gitStatus;  // clean, dirty or unknown
  int alertPin = -1;      // GPIO at ALERT/RDY, -1: not connected
  ADS1115::GpioReadFn readPin = nullptr;
  uint8_t address = 0x48;  // of the chip at the start
};

/// One object per program, because the rows of the table reach it through a pointer.
class Ads1115Console {
 public:
  explicit Ads1115Console(const Ads1115Board& mainBoard);

  /// Frees the bus and starts the chip. Port and bus must have begun.
  void start();
  /// One turn of the loop.
  void poll();
  /// For the PC test.
  static const testkit::Row* table(size_t& rows);

  // ---------------------------------------------------------------- for the rows
  /// Tells the console what every write did. Driver and rows use the bus only through it.
  class ReportedBus final : public testkit::I2cBus {
   public:
    explicit ReportedBus(Ads1115Console& owner) : owner_(owner) {}
    testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) override;
    testkit::I2cResult probe(uint8_t address, uint32_t limitMs) override { return owner_.board.bus.probe(address, limitMs); }
    testkit::I2cReset reset(bool nineOnes = false) override { return owner_.board.bus.reset(nineOnes); }

   private:
    Ads1115Console& owner_;
  };

  const Ads1115Board board;
  const testkit::Identity identity;
  testkit::Console console;
  ReportedBus bus;
  ADS1115::ADS1115 adc;
  ADS1115::OperationToken token;
  testkit::Result serviceError;      // first error of the regular work since the last start of a conversion
  uint8_t selected = board.address;  // for the next init
  uint8_t answered = board.address;  // the ADS1115 that has answered last
};
