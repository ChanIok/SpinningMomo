#pragma once

#include "vendor/std.hpp"

#include "core/state/app_state.hpp"

namespace features::composition_guides::window {

auto sync(core::AppState& state) -> void;
auto destroy(core::AppState& state) -> void;

}  // namespace features::composition_guides::window
