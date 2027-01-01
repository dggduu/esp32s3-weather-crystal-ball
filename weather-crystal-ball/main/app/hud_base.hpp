#ifndef APP_HUD_BASE_HPP
#define APP_HUD_BASE_HPP

// Base class for the mode-specific HUD overlays. It owns the visibility,
// inactivity timer and auto-close behaviour so every mode gets the same
// "close after a while without touch" rule; subclasses only implement drawing
// (and optional show/hide hooks).
//
//   show() / hide() / toggle() / visible()
//   noteActivity()   reset the inactivity timer (touch/key activity)
//   tick(dt)         advance the timer; returns true once when it auto-closed
#include "shapoco/gfx2d/graphics2d.hpp"

namespace app {

class HudBase {
 public:
  virtual ~HudBase() = default;

  // False when the subclass is not initialised yet (show() then does nothing).
  virtual bool canShow() const { return true; }

  void show() {
    if (!canShow() || open_) return;
    open_ = true;
    idle_ = 0.0f;
    autoClosed_ = false;
    onShow();
  }
  void hide() {
    if (!open_) return;
    open_ = false;
    idle_ = 0.0f;
    onHide();
  }
  void toggle() {
    if (open_) hide();
    else show();
  }
  bool visible() const { return open_; }

  // Any touch/key activity keeps the HUD on for another timeout period.
  void noteActivity() { idle_ = 0.0f; }

  // Advance the inactivity timer. Returns true on the frame it auto-closed.
  bool tick(float dt) {
    if (!open_) return false;
    idle_ += dt > 0.0f ? dt : 0.0f;
    if (idle_ >= autoCloseS_) {
      hide();
      autoClosed_ = true;
      return true;
    }
    return false;
  }
  bool takeAutoClosed() {
    const bool v = autoClosed_;
    autoClosed_ = false;
    return v;
  }
  void setAutoCloseSeconds(float seconds) {
    autoCloseS_ = seconds > 0.1f ? seconds : 0.1f;
  }
  float autoCloseSeconds() const { return autoCloseS_; }

  // Draw the overlay for the current strip. Implemented by each mode.
  virtual void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows) = 0;

 protected:
  virtual void onShow() {}
  virtual void onHide() {}
  bool open_ = false;

 private:
  float idle_ = 0.0f;
  float autoCloseS_ = 6.0f;
  bool autoClosed_ = false;
};

}  // namespace app

#endif  // APP_HUD_BASE_HPP
