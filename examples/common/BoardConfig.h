// Pins of the examples, for Arduino and ESP-IDF. Change them for your board.
#pragma once

#include <driver/gpio.h>

namespace board {

constexpr int I2C_SDA = 8;
constexpr int I2C_SCL = 9;
constexpr int ALERT_RDY_PIN = -1;  // input at ALERT/RDY, -1: not connected

inline void beginAlertPin() {
  if (ALERT_RDY_PIN < 0) return;
  gpio_set_direction(static_cast<gpio_num_t>(ALERT_RDY_PIN), GPIO_MODE_INPUT);
  gpio_pullup_en(static_cast<gpio_num_t>(ALERT_RDY_PIN));  // ALERT/RDY is an open drain output
}
inline bool readPin(int pin, void*) { return gpio_get_level(static_cast<gpio_num_t>(pin)) != 0; }

}  // namespace board
