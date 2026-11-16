#pragma once

#include <filesystem>
#include <string>

#include <fe/hash.h>
#include <fe/utf8.h>
#include <fe/vector.h>
#include <lsp/types.h>

namespace mim {

constexpr uint32_t utf16_cost(char32_t point) noexcept { return point != fe::utf8::Invalid && point > 0xffff ? 2 : 1; }

struct Options {
    std::string input;
    std::filesystem::path config_path;
    int debounce  = 300;
    bool optimize = false;
};

using Diagnostics = fe::StrMap<fe::Vector<lsp::Diagnostic>>;
using Buffers     = fe::StrMap<std::string>;

lsp::DocumentUri uri(const std::filesystem::path& path);
Diagnostics compile(const Options& options, lsp::PositionEncodingKind encoding, const Buffers& buffers);

} // namespace mim
