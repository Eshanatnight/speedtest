#ifndef VIEW_HPP
#define VIEW_HPP

#include "domain.hpp"

#include <ftxui/dom/elements.hpp>

#include <string>

namespace speedtest {

[[nodiscard]] auto render_tui(const Model& model) -> ftxui::Element;
[[nodiscard]] auto render_cli_progress(const Model& model) -> std::string;

} // namespace speedtest

#endif // VIEW_HPP
