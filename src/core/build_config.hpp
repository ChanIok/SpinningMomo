#pragma once

#include "vendor/std.hpp"

namespace core::build_config {

constexpr bool is_debug_build() noexcept {
#ifdef NDEBUG
  return false;
#else
  return true;
#endif
}

}  // namespace core::build_config
