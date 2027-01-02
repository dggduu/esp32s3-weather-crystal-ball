#ifndef APP_FEATURES_REGISTRY_HPP
#define APP_FEATURES_REGISTRY_HPP

// Registration hub for every Kconfig-selected mode and feature.
//
// Each unit owns its registration function next to its sources/HTML in
// main/CMakeLists.txt. The lists are turned into generated .inc files, so
// adding or removing a mode/feature never edits boot or any central list.

namespace app {
namespace features {

// Register web pages, API routes and resource panels of compiled units.
// Call before web::start() (i.e. before net::init()).
void registerWebModules();

// Register compiled display modes (model descriptor, overlay hooks) before
// app::setup().
void registerModes();

}  // namespace features
}  // namespace app

#endif  // APP_FEATURES_REGISTRY_HPP
