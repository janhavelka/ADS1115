// The shipped console with a model of the chip as a program on stdin and stdout, in real time. test/hil/run.py runs the plan against it.
#include <algorithm>
#include <cmath>

#include "../test_console/ModelBoard.h"
#include "common/testkit/testkit_program.h"

namespace {

/// The voltages of docs/hil/bench.example.json. AIN3 is above the range of 2.048 V.
constexpr double INPUT_UV[] = {500000, 1200000, 2000000, 3000000};

/// The end of a conversion: the code of the input, and the comparator that holds ALERT until the data is read.
void convert(FakeBus& chip) {
  const unsigned mux = (chip.modeledConfig & cmd::MASK_MUX) >> cmd::BIT_MUX, gain = (chip.modeledConfig & cmd::MASK_PGA) >> cmd::BIT_PGA;
  const double plus = INPUT_UV[mux < 4 ? (mux < 2 ? 0 : mux - 1) : mux - 4], minus = mux == 0 ? INPUT_UV[1] : mux < 4 ? INPUT_UV[3] : 0;
  const double code = std::round((plus - minus) * 32768 / gainFullScaleMicrovolts(static_cast<Gain>(gain)));
  chip.reg[cmd::REG_CONVERSION] = static_cast<uint16_t>(static_cast<int16_t>(std::clamp(code, -32768.0, 32767.0)));
  const auto as = [&](uint8_t reg) { return static_cast<int16_t>(chip.reg[reg]); };
  const bool isHigh = as(cmd::REG_CONVERSION) > as(cmd::REG_HI_THRESH), isLow = as(cmd::REG_CONVERSION) < as(cmd::REG_LO_THRESH);
  const bool isOn = (chip.modeledConfig & cmd::MASK_COMP_QUE) != cmd::MASK_COMP_QUE && as(cmd::REG_LO_THRESH) < as(cmd::REG_HI_THRESH);
  const bool holds = chip.modeledConfig & cmd::MASK_COMP_LAT, isWindow = chip.modeledConfig & cmd::MASK_COMP_MODE;
  if (isOn && holds && (isHigh || (isWindow && isLow))) chip.alertAnswer = static_cast<uint8_t>(chip.expectedAddress << 1 | isHigh);
}

}  // namespace

int main() {
  testkit::ProgramPort port;
  FakeBus chip;
  chip.modelConversionState = true;
  chip.expectedAddress = 0x48;
  chip.convert = convert;
  ModelBus bus(chip);
  bus.beforeTransfer = [&](uint32_t) { chip.nowMs = port.now(); };
  Ads1115Console console({port, bus, "0123456789abcdef0123456789abcdef01234567", "clean", -1, nullptr});
  console.start();
  port.run([&] { console.poll(); });
}
