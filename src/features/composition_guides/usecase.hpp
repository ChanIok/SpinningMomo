#pragma once

#include "vendor/std.hpp"

#include "core/state/app_state.hpp"

namespace features::composition_guides {

auto refresh(core::AppState& state) -> void;
auto toggle(core::AppState& state) -> void;
auto shutdown(core::AppState& state) -> void;

}  // namespace features::composition_guides
