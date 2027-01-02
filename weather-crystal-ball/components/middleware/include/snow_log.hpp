#ifndef MIDDLEWARE_SNOW_LOG_HPP
#define MIDDLEWARE_SNOW_LOG_HPP

// SNOW_LOG(...) is the firmware's debug trace print (previously std::printf).
// Controlled by the Kconfig choice SNOWGLOBE_SERIAL_LOGS in
// main/Kconfig.projbuild:
//   verbose -> std::printf (development / bench logs)
//   quiet   -> compiled out (arguments not evaluated): release builds spend no
//              CPU formatting traces and send nothing over the console UART.
// ESP_LOG output is silenced separately at boot (main/boot/boot.cpp) when the
// quiet option is selected.

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#ifndef CONFIG_SNOWGLOBE_SERIAL_LOGS_QUIET
#define CONFIG_SNOWGLOBE_SERIAL_LOGS_QUIET 0
#endif

#if CONFIG_SNOWGLOBE_SERIAL_LOGS_QUIET
#define SNOW_LOG(...) ((void)0)
#else
#include <cstdio>
#define SNOW_LOG(...) std::printf(__VA_ARGS__)
#endif

#endif  // MIDDLEWARE_SNOW_LOG_HPP
