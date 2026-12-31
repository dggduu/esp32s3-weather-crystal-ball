#ifndef KEY_TOUCHKEY_HPP
#define KEY_TOUCHKEY_HPP

// TouchKey backend for key::Key: GPIO6 copper-foil pad driven by
// components/touchkey (touch_button_sensor FSM + iot_button).

#include "key.hpp"

namespace key {

Key &touchKey();

}  // namespace key

#endif  // KEY_TOUCHKEY_HPP
