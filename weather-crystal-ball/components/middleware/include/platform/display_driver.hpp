#ifndef PLATFORM_DISPLAY_DRIVER_HPP
#define PLATFORM_DISPLAY_DRIVER_HPP

// Portable display driver interface (base class).
// A chip driver (drivers/display/st77916) implements this; BSP boards select
// and configure the concrete chip driver and install it with setDisplay().

namespace platform {

class DisplayDriver {
 public:
  virtual ~DisplayDriver() = default;

  virtual bool powerUp() = 0;
  // Initialise the panel; returns the native width/height.
  virtual bool init(int &width, int &height) = 0;
  virtual void powerDown() = 0;

  // Backlight brightness 0..100.
  virtual void backlightSetPercent(int percent) = 0;

  // Present an RGB565 swapped rectangle (blocking until transfer completes).
  virtual bool drawBitmap(int x0, int y0, int x1, int y1,
                          const void *pixels) = 0;
};

DisplayDriver *display();
void setDisplay(DisplayDriver *drv);

}  // namespace platform

#endif  // PLATFORM_DISPLAY_DRIVER_HPP
