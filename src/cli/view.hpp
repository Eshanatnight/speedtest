#ifndef VIEW_HPP
#define VIEW_HPP

#include "core/domain.hpp"

#include <ftxui/dom/elements.hpp>

namespace speedtest {

[[nodiscard]] auto render_tui(const Model& model) -> ftxui::Element;

} // namespace speedtest

#endif // VIEW_HPP
