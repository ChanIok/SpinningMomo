#include "features/composition_guides/usecase.hpp"

#include "vendor/std.hpp"

#include "vendor/rfl.hpp"

#include "features/composition_guides/state.hpp"
#include "features/composition_guides/window.hpp"
#include "features/settings/settings.hpp"
#include "utils/logger/logger.hpp"
#include "utils/string/string.hpp"

namespace features::composition_guides {

auto refresh(core::AppState& state) -> void {
  auto settings = features::settings::get_settings(state);
  const auto& options = settings.features.composition_guides;
  if (!options.enabled || !(options.thirds || options.diagonals || options.center ||
                            options.golden_ratio || options.golden_spiral ||
                            options.frame_ratio != "none")) {
    shutdown(state);
    return;
  }
  auto& guides = *state.composition_guides;
  auto current = guides.options.load();
  if (!current || *current != options) {
    guides.options.store(std::make_shared<const Options>(options));
    guides.dpi = 0;
  }
  guides.title = utils::string::FromUtf8(settings.window.target_title);
  window::sync(state);
}

auto toggle(core::AppState& state) -> void {
  const bool enabled = settings::get_settings(state).features.composition_guides.enabled;
  settings::PatchSettingsParams params;
  rfl::Generic::Object guides;
  guides["enabled"] = !enabled;
  rfl::Generic::Object features;
  features["compositionGuides"] = std::move(guides);
  params.patch["features"] = std::move(features);
  if (auto result = settings::patch_settings(state, params); !result) {
    Logger().error("Failed to toggle composition guides: {}", result.error());
  }
}

auto shutdown(core::AppState& state) -> void {
  state.composition_guides->options.store(nullptr);
  window::destroy(state);
}

}  // namespace features::composition_guides
