// Diagnostic console of the ADS1115 on ESP-IDF. Its commands are in examples/common/Ads1115Console.cpp.
#include "git_info.h"  // before ADS1115.h, which has "unknown" without it

#include "Ads1115Console.h"
#include "BoardConfig.h"
#include "testkit/testkit_i2c_port.h"
#include "testkit/testkit_port.h"

namespace {
testkit::BoardPort port;
testkit::BoardI2c bus;
Ads1115Console console({port, bus, ADS1115::GIT_COMMIT, ADS1115::GIT_STATUS, board::ALERT_RDY_PIN, board::readPin});
}  // namespace

extern "C" void app_main() {
  port.begin();
  board::beginAlertPin();
  (void)bus.begin(board::I2C_SDA, board::I2C_SCL);  // the console tells an error
  console.start();
  while (true) console.poll();
}
