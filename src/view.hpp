#pragma once

#include "domain.hpp"

#include <ftxui/dom/elements.hpp>

#include <string>

namespace speedtest {

[[nodiscard]] ftxui::Element render_tui(const Model& model);
[[nodiscard]] std::string render_cli_progress(const Model& model);

} // namespace speedtest
