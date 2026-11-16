#ifdef _WIN32
#    include <io.h>
#else
#    include <unistd.h>
#endif
#include <cassert>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <fe/term.h>
#include <fe/utf8.h>

#include "mim/manifest.h"
#include "mim/plugin.h"

#include "mim/ast/ast.h"
#include "mim/ast/parser.h"
#include "mim/phase/optimize.h"

#include "compiler.h"

namespace mim {
namespace fs = std::filesystem;

lsp::DocumentUri uri(const fs::path& path) {
    return lsp::Uri::fileUriFromPath(fs::absolute(path).lexically_normal().generic_string());
}

namespace {

/// fe's `rowcol` is 1-based and counts code points; LSP wants 0-based UTF-16 (or UTF-8) code units.
/// Out-of-range positions, for which `rowcol` yields `{0, 0}`, collapse to the default Position.
lsp::Position position(const fe::Src& src, fe::Pos pos, lsp::PositionEncodingKind encoding) {
    assert(src.contains(pos));
    auto [row, col] = src.rowcol(pos);
    if (!row || !col) return {};
    auto line = src.line(row);

    auto byte_col  = size_t(0);
    auto utf16_col = uint32_t(0);
    for (auto remaining = col - 1; remaining != 0 && byte_col < line.size(); --remaining) {
        auto point = fe::utf8::decode(line, byte_col);
        utf16_col += point != fe::utf8::Invalid && point > 0xffff ? 2 : 1;
    }

    auto character = utf16_col;
    switch (encoding) {
        case lsp::PositionEncodingKind::UTF8: character = uint32_t(byte_col); break;
        case lsp::PositionEncodingKind::UTF16: break;
        default: std::cerr << "unsupported position encoding; falling back to UTF-16\n";
    }
    return {.line = row - 1, .character = character};
}

lsp::Location location(Loc loc, const lsp::DocumentUri& fallback, lsp::PositionEncodingKind encoding) {
    if (loc && loc.src)
        return {
            .uri   = uri(loc.src->path()),
            .range = {.start = position(*loc.src, loc.begin, encoding), .end = position(*loc.src, loc.end, encoding)}
        };
    return {.uri = fallback, .range = {}};
}

// Collects diagnostics as LSP Diagnostics instead of rendering them for a terminal.
class DiagnosticSink : public Diag {
public:
    DiagnosticSink(const Driver& driver,
                   Diagnostics& diagnostics,
                   lsp::DocumentUri fallback,
                   lsp::PositionEncodingKind encoding)
        : Diag(driver)
        , diagnostics_(diagnostics)
        , fallback_(std::move(fallback))
        , encoding_(encoding) {}

    void header(std::ostream&, Loc loc, Tag tag, std::string_view str) const override {
        auto at          = location(loc, fallback_, encoding_);
        auto& diagnostic = diagnostics_[at.uri.toString()].emplace_back(lsp::Diagnostic{
            .range    = at.range,
            .message  = std::string(str),
            .severity = tag == Tag::W ? lsp::DiagnosticSeverity::Warning : lsp::DiagnosticSeverity::Error,
            .source   = lsp::String("mim")});
        current_         = &diagnostic;
        current_uri_     = at.uri;
    }

    void note(std::ostream&, Loc loc, std::string_view str) const override {
        if (current_) {
            if (!current_->relatedInformation) current_->relatedInformation.emplace();
            current_->relatedInformation->emplace_back(location(loc, current_uri_, encoding_), lsp::String(str));
            if (!loc || !loc.src) std::get<lsp::String>(current_->message) += std::format("\n= note: {}", str);
        }
    }

    void snippet(std::ostream&, Loc, Tag) const override {}
    void summary(std::ostream&, size_t, size_t, bool) const override {}

private:
    Diagnostics& diagnostics_;
    lsp::DocumentUri fallback_;
    lsp::PositionEncodingKind encoding_;
    mutable lsp::Diagnostic* current_ = nullptr;
    mutable lsp::DocumentUri current_uri_;
};

/// Redirects stdout to stderr for the object's lifetime.
/// The LSP protocol owns stdout; `dup2` catches writers to fd 1, like plugins' `printf`.
/// The streambuf swap catches `std::cout`.
class RedirectOutput {
public:
    RedirectOutput() {
        std::cout.flush();
        std::fflush(stdout);
        saved_ = dup(fileno(stdout));
        if (saved_ < 0) throw std::system_error(errno, std::generic_category(), "saving stdout");
        if (dup2(fileno(stderr), fileno(stdout)) < 0) {
            auto error = errno;
            close(saved_);
            throw std::system_error(error, std::generic_category(), "redirecting stdout");
        }
        previous_ = std::cout.rdbuf(std::cerr.rdbuf());
    }

    RedirectOutput(const RedirectOutput&)            = delete;
    RedirectOutput& operator=(const RedirectOutput&) = delete;
    RedirectOutput(RedirectOutput&&)                 = delete;
    RedirectOutput& operator=(RedirectOutput&&)      = delete;

    ~RedirectOutput() {
        std::cout.flush();
        std::fflush(stdout);
        dup2(saved_, fileno(stdout));
        close(saved_);
        std::cout.rdbuf(previous_);
    }

private:
#ifdef _WIN32
    static int dup(int fd) { return _dup(fd); }
    static int dup2(int from, int to) { return _dup2(from, to); }
    static int close(int fd) { return _close(fd); }
    static int fileno(FILE* file) { return _fileno(file); }
#endif
    int saved_                = -1;
    std::streambuf* previous_ = nullptr;
};

} // namespace

Diagnostics compile(const Options& options, lsp::PositionEncodingKind encoding, const Buffers& buffers) {
    auto diagnostics = Diagnostics();
    auto fallback    = uri(options.input);
    auto output      = RedirectOutput();
    auto mode        = fe::term::ScopedMode(fe::term::Mode::Never); // diagnostics must not carry ANSI color codes
    auto driver      = Driver();
    driver.diag(std::make_unique<DiagnosticSink>(driver, diagnostics, fallback, encoding));
    driver.log().set(&std::cerr);
    auto report_error = [&](std::string message) {
        diagnostics[fallback.toString()].push_back(
            {.message = std::move(message), .severity = lsp::DiagnosticSeverity::Error, .source = lsp::String("mim")});
    };

    try {
        auto manifest = Manifest();
        if (!options.config_path.empty()) manifest = load_manifest(options.config_path);

        for (auto&& path : paths_from_env(Plugin_Path_Env))
            driver.add_plugin_path(path);
        for (auto&& path : manifest.plugin_paths)
            driver.add_plugin_path(path);
        for (auto&& path : paths_from_env(Import_Path_Env))
            driver.add_import_path(path);
        for (auto&& path : manifest.import_paths)
            driver.add_import_path(path);
        for (auto&& path : paths_from_env(Prefix_Path_Env))
            driver.add_prefix_path(path);
        for (auto&& path : manifest.prefix_paths)
            driver.add_prefix_path(path);
        for (auto&& arg : manifest.plugin_args) {
            auto pos = arg.find(':');
            if (pos == std::string::npos)
                fe::throwf<std::invalid_argument>("`--plugin-arg` expects `<plugin>:<arg>`, got `{}`", arg);
            driver.add_arg(arg.substr(0, pos), arg.substr(pos + 1));
        }

        auto& world = driver.world();
        for (auto&& [file, text] : buffers)
            driver.src().add(lsp::Uri::parse(file).fsPath(), text);
        world.set(fs::path(options.input).stem().string());
        auto ast    = ast::AST(world);
        auto parser = ast::Parser(ast);
        auto file   = parser.import_main(options.input, manifest.plugins, nullptr);
        if (!file) {
            ast.error().ack();
            fe::throwf("could not read file `{}`", options.input);
        }
        file->bind(ast);
        ast.error().ack();
        file->compile(ast);
        if (options.optimize)
            optimize(world);
        else
            driver.move_to_library(world);
        driver.error().ack();
    } catch (const Error::Bail&) {
        // DiagnosticSink already turned the diagnostics into LSP diagnostics.
    } catch (const std::exception& error) { report_error(error.what()); } catch (...) {
        report_error("unknown compiler exception");
    }
    driver.error().report();
    return diagnostics;
}

} // namespace mim
