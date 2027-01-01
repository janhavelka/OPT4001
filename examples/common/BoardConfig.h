// Pins and chip of the examples, for Arduino and ESP-IDF. Change them for your board.
#pragma once

#include <driver/gpio.h>

// The chip that the examples use. Also as build defines.
#ifndef OPT4001_PICOSTAR
#define OPT4001_PICOSTAR 0  // 0: SOT-5X3, 1: PicoStar. The package decides what one step of the result means.
#endif
#ifndef OPT4001_I2C_ADDRESS
#define OPT4001_I2C_ADDRESS 0x45  // SOT-5X3 by its ADDR pin: 0x44 GND, 0x45 VDD, 0x46 SDA. PicoStar: always 0x45
#endif
#ifndef OPT4001_INT_PIN
#define OPT4001_INT_PIN -1  // input at INT of the SOT-5X3, -1: not connected
#endif

namespace board {

constexpr int I2C_SDA = 8;
constexpr int I2C_SCL = 9;
constexpr bool PICOSTAR = OPT4001_PICOSTAR != 0;
constexpr unsigned char I2C_ADDRESS = OPT4001_I2C_ADDRESS;
static_assert(OPT4001_I2C_ADDRESS == 0x45 || (!PICOSTAR && (OPT4001_I2C_ADDRESS == 0x44 || OPT4001_I2C_ADDRESS == 0x46)), "No OPT4001 has this address");
constexpr int INT_PIN = OPT4001_INT_PIN;
static_assert(INT_PIN == -1 || (INT_PIN >= 0 && INT_PIN < GPIO_NUM_MAX && GPIO_IS_VALID_GPIO(INT_PIN)), "This chip has no such GPIO, -1 means no wire at INT");

inline void beginIntPin() {
  if (INT_PIN == -1) return;
  gpio_set_direction(static_cast<gpio_num_t>(INT_PIN), GPIO_MODE_INPUT);
  gpio_pullup_en(static_cast<gpio_num_t>(INT_PIN));  // INT is an open drain output
}
inline bool readPin(int pin, void*) { return gpio_get_level(static_cast<gpio_num_t>(pin)) != 0; }

}  // namespace board
