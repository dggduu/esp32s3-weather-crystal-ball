// Firmware entry point (ESP32-S3).
//
// The startup sequence is split across main/boot/ so this file stays a thin
// entry: boot::start() runs the ordered bring-up (NVS, crypto prewarm, board /
// provider / mode registration, display memory, storage, network) and then
// enters the board frame loop (see main/boot/boot.cpp).

#include "boot.hpp"

extern "C" void app_main(void) { boot::start(); }
