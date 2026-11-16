#pragma once

#include <filesystem>
#include <string>

#include <fe/hash.h>
#include <fe/vector.h>
#include <lsp/types.h>

namespace mim {

struct Options {
    std::string input;
    std::filesystem::path config_path;
    int debounce  = 300;
    bool optimize = false;
};

using Diagnostics = fe::StrMap<fe::Vector<lsp::Diagnostic>>;
using Buffers     = fe::StrMap<std::string>;

lsp::DocumentUri uri(const std::filesystem::path& path);
// Compiles using the configured project path and returns diagnostics grouped by document URI.
Diagnostics compile(const Options& options, lsp::PositionEncodingKind encoding, const Buffers& buffers);

} // namespace mim
