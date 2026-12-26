#pragma once

#include <limits>
#include <ostream>
#include <string>
#include <string_view>

#include <fe/format.h>

/// The common look of all Graphviz output: World::dot, Nest::dot, and the PBQPs of the native backends.
namespace mim::dot {

/// @name Escaping
///@{
/// Escapes @p s for an HTML-like label (`label=<...>`) and cuts it to @p max bytes.
std::string html(std::string_view s, size_t max = std::numeric_limits<size_t>::max());
/// Escapes @p s for a double-quoted string such as `tooltip`.
/// Graphviz turns `\n` back into a newline, so a tooltip may span several lines.
std::string quote(std::string_view s);
///@}

/// @name Hues
///@{
inline constexpr float Red    = 0.00f;
inline constexpr float Orange = 0.08f;
inline constexpr float Yellow = 0.13f;
inline constexpr float Green  = 0.35f;
inline constexpr float Blue   = 0.60f;
inline constexpr float Purple = 0.80f;
///@}

/// The palette on a light or on a dark backdrop, and the markup built from it.
class Style {
public:
    explicit Style(bool dark = false)
        : dark_(dark) {}

    /// @name Colors
    ///@{
    std::string fill(float hue) const; ///< A background that fg() is readable on.
    std::string line(float hue) const; ///< A frame, an edge, or the background of a title bar.
    std::string_view fg() const { return dark_ ? "#c9d1d9" : "black"; }
    std::string_view dim() const { return dark_ ? "#8b949e" : "#57606a"; }
    std::string_view title_fg() const { return dark_ ? "#0d1117" : "white"; }
    ///@}

    /// @name Markup
    ///@{
    /// Opens a graph, `graph` or `digraph` as @p kind says, and sets the defaults of its nodes and edges.
    void open(std::ostream& os, fe::Tab& tab, std::string_view kind, std::string_view name = {}) const;
    void close(std::ostream& os, fe::Tab& tab) const;
    /// Opens the HTML-like table of a node with `shape=plain`, framed in @p hue and headed by the markup @p title.
    std::string table(float hue, std::string_view title, size_t cols, int border = 1) const;
    /// The attributes of a framed cluster labeled with the markup @p label.
    std::string cluster(std::string_view label, std::string_view color) const;
    /// The markup @p s in small print, in @p color if given.
    std::string small(std::string_view s, std::string_view color = {}) const;
    ///@}

private:
    bool dark_;
};

} // namespace mim::dot
