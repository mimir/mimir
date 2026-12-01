#include "mim/plugin.h"

namespace mim {

namespace {
constexpr auto Alphabet = std::string_view("_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
}

std::optional<plugin_t> Annex::mangle(std::string_view plugin) {
    auto n = plugin.size();
    if (n > Max_Plugin_Size) return {};

    plugin_t result = 0;
    for (size_t i = 0; i != Max_Plugin_Size; ++i) {
        plugin_t u = '\0';

        if (i < n) {
            auto pos = Alphabet.find(plugin[i]);
            if (pos == std::string_view::npos) return {};
            u = pos + 1;
        }

        result = (result << 6) | u;
    }

    return result << 32;
}

std::string Annex::demangle(plugin_t plugin) {
    std::string result;
    for (size_t i = 0; i != Max_Plugin_Size; ++i) {
        auto c = size_t(plugin >> 122);
        if (c == 0) return result;
        result += Alphabet[c - 1];

        plugin <<= 6;
    }

    return result;
}

} // namespace mim
