// Diagnostic console of the ADS1115 on Arduino. Its commands are in examples/common/Ads1115Console.cpp.
#include <Arduino.h>
#include <Wire.h>  // PlatformIO looks for libraries only in this folder

#include "../common/Ads1115Console.h"
#include "../common/BoardConfig.h"
#include "../common/testkit/testkit_i2c_port.h"
#include "../common/testkit/testkit_port.h"

namespace {
testkit::BoardPort port;
testkit::BoardI2c bus;
Ads1115Console console({port, bus, ADS1115::GIT_COMMIT, ADS1115::GIT_STATUS, board::ALERT_RDY_PIN, board::readPin, board::I2C_ADDRESS});
}  // namespace

void setup() {
  port.begin();
  board::beginAlertPin();
  (void)bus.begin(board::I2C_SDA, board::I2C_SCL);  // the console tells an error
  console.start();
}

void loop() { console.poll(); }
