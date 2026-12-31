#ifndef APP_CONFIG_HPP
#define APP_CONFIG_HPP

// Snow globe on ESP32-S3 (16 MB flash, 8 MB octal PSRAM) + 360x360 ST77916
// QSPI panel. Values the application asks of the board layer.

namespace app {

// Both cores draw, each with a 2D context of its own (alternate strips).
constexpr int DRAW_CORES = 2;

// Rows per strip: 36 strips of 10 rows for the 360-row panel.
// 360 * 10 * 2 bytes = 7200 bytes per buffer; 4 buffers (2 cores x double
// buffering) = 28.8 KB of internal DMA RAM. The buffers MUST be in internal
// RAM: direct DMA from PSRAM underflows ("DMA TX underflow detected") at
// 40 MHz QSPI while the CPUs are drawing into PSRAM. They are allocated
// before Wi-Fi starts (board::prepareDisplayMemory) and the network task
// runs on a PSRAM stack, keeping internal RAM free for Wi-Fi/TLS.
constexpr int STRIP_ROWS = 10;

// The board pushes strips through esp_lcd_panel_draw_bitmap (no StripQueue
// stream path): app::draw() is called per strip.
constexpr bool STREAM = false;

// Seconds between the application's lines of statistics on the console
// (0 disables them).
constexpr float LOG_SECONDS = 5.0f;

}  // namespace app

#endif  // APP_CONFIG_HPP
