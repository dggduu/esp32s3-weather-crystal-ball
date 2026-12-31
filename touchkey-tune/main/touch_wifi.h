#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize Wi-Fi impact test module (no RF activity until "wifi on"). */
void touch_wifi_init(void);

/* Register the "wifi" console command (call after console REPL is created). */
void touch_wifi_register_commands(void);

/* Start Wi-Fi (+ default load) when CONFIG_TOUCH_WIFI_AUTO_ON is set. */
void touch_wifi_autostart(void);

#ifdef __cplusplus
}
#endif
