#ifndef ESP32_TOUCH_KEY_HPP
#define ESP32_TOUCH_KEY_HPP

// ESP32-S3 touch-sensor key driver (implements platform::KeyDriver).
// Backend FSM lives in touchkey.c (ESP-IDF touch_sens + iot_button stack).

#include "platform/key_driver.hpp"

namespace drivers {

platform::KeyDriver &esp32TouchKeyDriver();

}  // namespace drivers

#endif  // ESP32_TOUCH_KEY_HPP
