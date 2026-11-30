#pragma once
#include "render_core.hpp"
namespace vita_recomp::render {
// Lower a proven pixel expression and already evaluated vertex positions
// to existing GXM color/texture/tint shaders. Unknown expressions remain
// programmable. No title-specific shader signatures or guessed outputs.
enum class NativeLower : uint8_t { unsupported, supported, invisible };
NativeLower lower_native_draw(const Frame& source,const Draw&,Frame& destination,Draw& lowered);
bool native_needs_depth(const Draw&) noexcept;
bool native_writes_depth(const Draw&) noexcept;
}
