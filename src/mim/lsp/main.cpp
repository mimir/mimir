#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <print>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>

#include <fe/cli.h>
#include <fe/term.h>
#include <fe/utf8.h>
#include <lsp/io/standard_io.h>
#include <lsp/message_handler.h>
#include <lsp/server_endpoint.h>

#include "compiler.h"

using namespace mim;
namespace fs = std::filesystem;

namespace {

fs::path workspace_root(const lsp::InitializeParams& params) {
    if (!params.rootUri.isNull() && params.rootUri->isFileUri()) return params.rootUri->fsPath();
    if (params.rootPath && !params.rootPath->isNull()) return params.rootPath->value();
    return {};
}

size_t byte_offset(std::string_view text, lsp::Position pos, lsp::PositionEncodingKind encoding) {
    auto line_start = std::string_view::size_type(0);
    for (auto line = pos.line; line != 0; --line) {
        auto it = text.find('\n', line_start);
        if (it == std::string_view::npos) return text.size();
        line_start = it + 1;
    }
    auto it   = text.find('\n', line_start);
    auto line = text.substr(line_start, it == std::string_view::npos ? it : it - line_start);

    if (encoding == lsp::PositionEncodingKind::UTF8) return line_start + std::min<size_t>(pos.character, line.size());
    auto byte_col = size_t(0);
    for (auto remaining = pos.character; remaining != 0 && byte_col < line.size();) {
        auto cost = utf16_cost(fe::utf8::decode(line, byte_col));
        if (cost > remaining) break; // Never split a surrogate pair.
        remaining -= cost;
    }
    return line_start + byte_col;
}

void apply_change(std::string& text,
                  const lsp::TextDocumentContentChangeEvent& change,
                  lsp::PositionEncodingKind encoding) {
    if (auto* partial = std::get_if<lsp::TextDocumentContentChangePartial>(&change)) {
        auto start = byte_offset(text, partial->range.start, encoding);
        auto end   = byte_offset(text, partial->range.end, encoding);
        if (start <= end) {
            text.replace(start, end - start, partial->text);
            return;
        }
        std::cerr << "mim-lsp: ignoring change with malformed range; the buffer may be stale\n";
        return;
    }
    text = std::get<lsp::TextDocumentContentChangeWholeDocument>(change).text;
}

class Server {
public:
    explicit Server(Options options)
        : options_(std::move(options))
        , endpoint_(lsp::io::standardIO()) {
        endpoint_.onInitialize([this](const lsp::InitializeParams& params) -> lsp::InitializeResult {
            root_ = workspace_root(params);
            if (const auto& general = params.capabilities.general;
                general && general->positionEncodings
                && std::ranges::contains(*general->positionEncodings, lsp::PositionEncodingKind::UTF8,
                                         [](const auto& encoding) { return encoding.index(); }))
                position_encoding_ = lsp::PositionEncodingKind::UTF8;
            return {
                .capabilities = {
                    .positionEncoding = position_encoding_,
                    .textDocumentSync = lsp::TextDocumentSyncOptions{
                        .openClose = true,
                        .change    = lsp::TextDocumentSyncKind::Incremental,
                        .save      = true,
                    },
                },
                .serverInfo = lsp::ServerInfo{.name = "mim-lsp", .version = MIM_LSP_VERSION},
            };
        });
        endpoint_.onInitialized([this](const lsp::InitializedParams&) { schedule(); });
        endpoint_.onTextDocumentDidOpen([this](const lsp::DidOpenTextDocumentParams& params) {
            const auto& document = params.textDocument.uri;
            if (!document.isFileUri()) return;
            {
                std::lock_guard lock(mutex_);
                buffers_[document.toString()] = params.textDocument.text;
            }
            // Pin the first opened `.mim` file as entry point when none was passed on the command line.
            if (options_.input.empty()) {
                if (fs::path(document.fsPath()).extension() != ".mim") return;
                options_.input = fs::absolute(document.fsPath()).lexically_normal().string();
            }
            schedule();
        });
        endpoint_.onTextDocumentDidChange([this](const lsp::DidChangeTextDocumentParams& params) {
            if (!params.textDocument.uri.isFileUri() || params.contentChanges.empty()) return;
            {
                std::lock_guard lock(mutex_);
                auto& buffer = buffers_[params.textDocument.uri.toString()];
                for (const auto& change : params.contentChanges)
                    apply_change(buffer, change, position_encoding_);
            }
            schedule();
        });
        endpoint_.onTextDocumentDidSave([this](const lsp::DidSaveTextDocumentParams& params) {
            // Clients expect fresh diagnostics after a save.
            if (params.textDocument.uri.isFileUri()) flush();
        });
        endpoint_.onTextDocumentDidClose([this](const lsp::DidCloseTextDocumentParams& params) {
            {
                std::lock_guard lock(mutex_);
                buffers_.erase(params.textDocument.uri.toString());
            }
            schedule();
        });
        endpoint_.onWorkspaceDidChangeWatchedFiles([this](const lsp::DidChangeWatchedFilesParams& params) {
            // Manifest changes are not tracked in open buffers.
            for (const auto& change : params.changes)
                if (change.uri.isFileUri() && fs::path(change.uri.fsPath()).filename() == "mim.toml") {
                    schedule();
                    break;
                }
        });
        endpoint_.onShutdown([this]() -> lsp::ShutdownResult {
            if (!options_.input.empty()) flush(); // Send pending diagnostics before exit.
            return {};
        });
        endpoint_.onExit([] {});

        // Safe to start here; no compile can run before the message loop starts.
        worker_ = std::jthread([this](std::stop_token stop) { compile_loop(stop); });
    }

    void run() { endpoint_.runMessageLoop(); }

private:
    void schedule() {
        if (options_.input.empty()) return;
        {
            std::lock_guard lock(mutex_);
            ++requested_version_;
            compile_deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.debounce);
        }
        work_changed_.notify_one();
    }

    // Skip waiting when nothing is queued, or the wait hangs.
    void flush() {
        std::unique_lock lock(mutex_);
        if (completed_version_ >= requested_version_) return;
        compile_deadline_      = std::chrono::steady_clock::now();
        auto scheduled_version = requested_version_;
        work_changed_.notify_one(); // Wake the worker in case it sleeps with a stale deadline.
        work_changed_.wait(lock, [this, scheduled_version] { return completed_version_ >= scheduled_version; });
    }

    void compile_loop(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            if (!work_changed_.wait(lock, stop, [this] { return requested_version_ != completed_version_; })) return;
            auto scheduled_version = requested_version_;
            if (work_changed_.wait_until(lock, stop, compile_deadline_,
                                         [this, scheduled_version] { return requested_version_ != scheduled_version; }))
                continue;
            if (stop.stop_requested()) return; // Stop requests end wait_until even when the predicate is false.

            auto buffers = buffers_;
            lock.unlock();
            auto diagnostics = compile_for(buffers);
            lock.lock();
            // Drop stale results if edits arrived during compilation.
            auto current = scheduled_version == requested_version_;
            lock.unlock(); // Release the lock before sending notifications.
            if (current) publish(std::move(diagnostics));
            lock.lock();
            completed_version_ = scheduled_version; // Leave newer requests pending so the loop runs again.
            work_changed_.notify_all();
        }
    }

    Diagnostics compile_for(const Buffers& buffers) {
        auto options = options_;
        if (options.config_path.empty() && !root_.empty()) {
            auto candidate = root_ / "mim.toml";
            auto ec        = std::error_code();
            // Pass the path on error so the manifest loader reports it.
            if (fs::exists(candidate, ec) || ec) options.config_path = std::move(candidate);
        }
        return compile(options, position_encoding_, buffers);
    }

    void publish(Diagnostics diagnostics) {
        for (const auto& file : published_)
            if (!diagnostics.contains(file))
                endpoint_.messageHandler().sendNotification<lsp::notifications::TextDocumentPublishDiagnostics>(
                    {.uri = lsp::Uri::parse(file), .diagnostics = {}});
        published_.clear();
        for (auto& [file, messages] : diagnostics) {
            endpoint_.messageHandler().sendNotification<lsp::notifications::TextDocumentPublishDiagnostics>(
                {.uri = lsp::Uri::parse(file), .diagnostics = {messages.begin(), messages.end()}});
            published_.insert(file);
        }
    }

    // Written only before the first compile; read unlocked by the worker afterwards.
    Options options_;
    fs::path root_;
    lsp::PositionEncodingKind position_encoding_ = lsp::PositionEncodingKind::UTF16;

    fe::StrSet published_; // Worker thread only.
    Buffers buffers_;      // Guarded by the mutex.
    std::mutex mutex_;
    std::condition_variable_any work_changed_; // `_any` to allow waiting on a `std::stop_token`.
    uint64_t requested_version_ = 0, completed_version_ = 0;
    std::chrono::steady_clock::time_point compile_deadline_;

    lsp::ServerEndpoint endpoint_;
    // Declared last so the worker joins before the message loop is destroyed.
    std::jthread worker_;
};

} // namespace

int main(int argc, char** argv) {
    try {
        Options options;
        std::string config_path;
        bool help    = false;
        bool version = false;
        auto cli = fe::Cli("mim-lsp", "MimIR language server over stdio.")
                       .arg(options.input, "file", "Optional pinned Mim entry-point file.")
                       .opt(config_path, "path", "", "--config", "Reads project configuration from <path>.")
                       .opt(options.debounce, "milliseconds", "", "--debounce", "Sets the diagnostics debounce delay.")
                       .opt(options.optimize, "", "--optimize", "Runs the optimization pipeline and backends.")
                       .help(help)
                       .opt(version, "-v", "--version", "Displays version info and exits.");
        if (auto error = cli.parse(argc, argv)) fe::throwf<std::invalid_argument>("{}", *error);
        if (options.debounce < 0) fe::throwf<std::invalid_argument>("`--debounce` must be non-negative");
        if (help) {
            cli.help(std::cout);
            return EXIT_SUCCESS;
        }
        if (version) {
            std::println("mim-lsp {}", MIM_LSP_VERSION);
            return EXIT_SUCCESS;
        }
        if (!options.input.empty()) options.input = fs::absolute(options.input).string();
        if (!config_path.empty()) options.config_path = fs::absolute(config_path);
        auto server = Server(std::move(options));
        server.run();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::println(std::cerr, "mim-lsp: {}", error.what());
        return EXIT_FAILURE;
    }
}
