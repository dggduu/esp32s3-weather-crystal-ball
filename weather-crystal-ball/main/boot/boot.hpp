#ifndef BOOT_HPP
#define BOOT_HPP

// Firmware startup sequence (ESP32-S3).
//
// The entry point only calls boot::start(); the individual stages live in:
//   boot.cpp        ordered bring-up: NVS -> city store -> crypto prewarm ->
//                   board / provider / mode registration -> display memory ->
//                   storage -> network -> hand over to the board frame loop
//   platform.cpp    platform::* services the app asks for (memory, time,
//                   battery, synchronous frame) and crypto GDMA prewarm
//   app_bridge.cpp  board::App callbacks bridging board events to app::*

namespace boot {

// Entry point called by app_main().
void start();

// Allocate the crypto DMA descriptors early while internal RAM is still free
// (no-op on chips without hardware SHA DMA).
void prewarmCryptoGdma();

}  // namespace boot

#endif  // BOOT_HPP
