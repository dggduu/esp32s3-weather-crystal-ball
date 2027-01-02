#ifndef BOOT_APP_BRIDGE_HPP
#define BOOT_APP_BRIDGE_HPP

// Bridges board events (components/bsp) to the application callbacks
// (app::setup/update/draw/imu) and starts the board frame loop.
// Kept apart from boot.cpp so the bring-up order and the callback glue can be
// read independently.

namespace boot {

// Builds board::App around app::* and calls board::run() (does not return).
void runApp();

}  // namespace boot

#endif  // BOOT_APP_BRIDGE_HPP
