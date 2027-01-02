#ifndef APP_FEATURES_HPP
#define APP_FEATURES_HPP

// Build-time feature switches from main/Kconfig.projbuild
// ("SnowGlobe Application" -> "Feature switches").
//
// Kconfig only defines enabled symbols in sdkconfig.h; normalize every switch
// to 0/1 so both preprocessor tests and C++ expressions work when a feature is
// disabled. Snow-only mode always forces the weather feature off.

#include "sdkconfig.h"

#ifndef CONFIG_SNOWGLOBE_SNOW_ONLY
#define CONFIG_SNOWGLOBE_SNOW_ONLY 0
#endif
#ifndef CONFIG_SNOWGLOBE_FEATURE_WEATHER
#define CONFIG_SNOWGLOBE_FEATURE_WEATHER 0
#endif
#if CONFIG_SNOWGLOBE_SNOW_ONLY
#undef CONFIG_SNOWGLOBE_FEATURE_WEATHER
#define CONFIG_SNOWGLOBE_FEATURE_WEATHER 0
#endif
#ifndef CONFIG_SNOWGLOBE_FEATURE_TIME
#define CONFIG_SNOWGLOBE_FEATURE_TIME 0
#endif
#ifndef CONFIG_SNOWGLOBE_FEATURE_TEXT
#define CONFIG_SNOWGLOBE_FEATURE_TEXT 0
#endif
#ifndef CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
#define CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT 0
#endif
#ifndef CONFIG_SNOWGLOBE_FEATURE_FILES
#define CONFIG_SNOWGLOBE_FEATURE_FILES 0
#endif
#ifndef CONFIG_SNOWGLOBE_FEATURE_PROVISION
#define CONFIG_SNOWGLOBE_FEATURE_PROVISION 0
#endif
// Provisioning only exists to get Wi-Fi for Weather / NTP (Time). When both
// are off (Snow-only / Weather disabled and Time off), force it off so the
// device boots straight into the main scene with no provisioning screen.
#if !CONFIG_SNOWGLOBE_FEATURE_WEATHER && !CONFIG_SNOWGLOBE_FEATURE_TIME
#undef CONFIG_SNOWGLOBE_FEATURE_PROVISION
#define CONFIG_SNOWGLOBE_FEATURE_PROVISION 0
#endif
#ifndef CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY
#define CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY 0
#endif
// Click-to-play only exists with the text overlay mode compiled in.
#if !CONFIG_SNOWGLOBE_FEATURE_TEXT
#undef CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY
#define CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY 0
#endif
#ifndef CONFIG_SNOWGLOBE_TEST_MODE
#define CONFIG_SNOWGLOBE_TEST_MODE 0
#endif
// Test mode only exists to demo weather/time without Wi-Fi, so it is tied to
// both network features: Snow-only, Weather disabled, Weather off and Time
// off all force it off (Kconfig also hides it via "depends on").
#if !CONFIG_SNOWGLOBE_FEATURE_WEATHER || !CONFIG_SNOWGLOBE_FEATURE_TIME
#undef CONFIG_SNOWGLOBE_TEST_MODE
#define CONFIG_SNOWGLOBE_TEST_MODE 0
#endif

// Earth is a separate compile-time display mode selected by the same
// "Display mode / diorama model" choice. Snowglobe-only features are forced
// off so only Earth-related options remain in menuconfig and the firmware.
#ifndef CONFIG_SNOWGLOBE_MODEL_EARTH
#define CONFIG_SNOWGLOBE_MODEL_EARTH 0
#endif
#if CONFIG_SNOWGLOBE_MODEL_EARTH
#undef CONFIG_SNOWGLOBE_FEATURE_WEATHER
#define CONFIG_SNOWGLOBE_FEATURE_WEATHER 0
#undef CONFIG_SNOWGLOBE_FEATURE_TEXT
#define CONFIG_SNOWGLOBE_FEATURE_TEXT 0
#undef CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
#define CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT 0
#undef CONFIG_SNOWGLOBE_FEATURE_FILES
#define CONFIG_SNOWGLOBE_FEATURE_FILES 0
#undef CONFIG_SNOWGLOBE_TEST_MODE
#define CONFIG_SNOWGLOBE_TEST_MODE 0
#endif

#endif  // APP_FEATURES_HPP
