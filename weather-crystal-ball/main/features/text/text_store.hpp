#ifndef APP_TEXT_STORE_HPP
#define APP_TEXT_STORE_HPP

// Text script persistence: NVS-backed override of the compile-time script in
// text_script.hpp. Used by the text scene, the web text module and the CLI.

#include <cstdint>

#include "text_types.hpp"

namespace app {
namespace text {

// Fill `out` with the built-in compile-time script (text_script.hpp).
void defaultScript(TextScript &out);

// Effective script: the NVS-saved one when present and valid, else default.
void effectiveScript(TextScript &out);

bool loadSaved(TextScript &out);
bool save(const TextScript &script);
bool clearSaved();
bool hasSaved();

// Monotonic revision counter, bumped whenever save()/clearSaved() succeeds.
uint32_t revision();
void bumpRevision();

}  // namespace text
}  // namespace app

#endif  // APP_TEXT_STORE_HPP
