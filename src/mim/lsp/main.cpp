#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <print>
#include <stop_token>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>

#include <fe/cli.h>
#include <fe/term.h>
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

class Server {
public:
    explicit Server(Options options)
        : options_(std::move(options))
        , endpoint_(lsp::io::standardIO()) {
        endpoint_.onInitialize([this](const lsp::InitializeParams& params) -> lsp::InitializeResult {
            root_ = workspace_root(params);
            // Prefer UTF-8 when supported.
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
                        .change    = lsp::TextDocumentSyncKind::Full,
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
            // Without an entry point from the command line, the first opened `.mim` file pins the input.
            if (options_.input.empty() && fs::path(document.fsPath()).extension() == ".mim") {
                options_.input = fs::absolute(document.fsPath()).lexically_normal().string();
                schedule();
            }
            // Opening any document other than the pinned entry point recompiles it.
            if (!options_.input.empty() && uri(options_.input).toString() != document.toString()) schedule();
        });
        endpoint_.onTextDocumentDidChange([this](const lsp::DidChangeTextDocumentParams& params) {
            if (!params.textDocument.uri.isFileUri() || params.contentChanges.empty()) return;
            {
                std::lock_guard lock(mutex_);
                // Full sync (see onInitialize): the last change carries the complete document text.
                buffers_[params.textDocument.uri.toString()]
                    = std::visit([](const auto& change) { return change.text; }, params.contentChanges.back());
            }
            schedule();
        });
        endpoint_.onTextDocumentDidSave([this](const lsp::DidSaveTextDocumentParams& params) {
            // Make sure the published diagnostics match the saved state before the client proceeds.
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
            // Only recompile on manifest changes; without `--config` the manifest is re-read per compile.
            for (const auto& change : params.changes)
                if (change.uri.isFileUri() && fs::path(change.uri.fsPath()).filename() == "mim.toml") {
                    schedule();
                    break;
                }
        });
        endpoint_.onShutdown([this]() -> lsp::ShutdownResult {
            if (!options_.input.empty()) flush(); // Ensure the client receives the last diagnostics before exit.
            return {};
        });
        endpoint_.onExit([] {});

        // Idles until the first `schedule()`; safe to start after registration because `run()`
        // starts the message loop.
        worker_ = std::jthread([this](std::stop_token stop) { compile_loop(stop); });
    }

    void run() {
        endpoint_.runMessageLoop();
        flush(); // Publish anything still pending before exiting; no-op when everything was sent.
    }

private:
    // The message loop updates `buffers_` and increments `requested_version_` under `mutex_`.
    // The worker waits for `compile_deadline_`, snapshots buffers under the lock, then compiles unlocked.
    // It publishes only if the requested version is still current, updates `completed_version_`, then wakes `flush()`.
    // `options_`, `root_`, and `position_encoding_` stop changing before the first scheduled compile.
    void schedule(bool immediate = false) {
        if (options_.input.empty()) return;
        {
            std::lock_guard lock(mutex_);
            ++requested_version_;
            compile_deadline_
                = std::chrono::steady_clock::now() + std::chrono::milliseconds(immediate ? 0 : options_.debounce);
        }
        work_changed_.notify_one();
    }

    // Synchronously compiles everything scheduled so far, skipping the debounce delay. Returns only
    // after the worker publishes the latest diagnostics; no-op when nothing is pending.
    void flush() {
        std::unique_lock lock(mutex_);
        if (completed_version_ >= requested_version_) return;
        compile_deadline_      = std::chrono::steady_clock::now(); // Skip the debounce delay.
        auto scheduled_version = requested_version_;
        work_changed_.notify_one(); // Wake the worker in case it sleeps with a stale deadline.
        work_changed_.wait(lock, [this, scheduled_version] { return completed_version_ >= scheduled_version; });
    }

    void compile_loop(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            if (!work_changed_.wait(lock, stop, [this] { return requested_version_ != completed_version_; }))
                return; // Shutdown.
            // Debounce: a newer request before `compile_deadline_` restarts the delay.
            auto scheduled_version = requested_version_;
            if (work_changed_.wait_until(lock, stop, compile_deadline_,
                                         [this, scheduled_version] { return requested_version_ != scheduled_version; }))
                continue;
            if (stop.stop_requested()) return; // Shutdown can end the timed wait even though the predicate is false.

            auto buffers = buffers_;
            lock.unlock();
            auto diagnostics = compile_for(buffers);
            lock.lock();
            // Drop results that went stale because edits arrived while compiling.
            auto current = scheduled_version == requested_version_;
            lock.unlock(); // Don't hold the lock while pushing notifications to the client.
            if (current) publish(std::move(diagnostics));
            lock.lock();
            completed_version_ = scheduled_version; // A newer request keeps the loop going after stale work.
            work_changed_.notify_all();
        }
    }

    // Runs on the worker thread; may read `options_`, `root_` and `position_encoding_` unlocked (see
    // the concurrency notes above).
    Diagnostics compile_for(const Buffers& buffers) {
        auto options = options_;
        if (options.config_path.empty() && !root_.empty()) {
            auto candidate = root_ / "mim.toml";
            auto ec        = std::error_code();
            // If `fs::exists` fails, still pass the path on so `load_manifest` can report the error.
            if (fs::exists(candidate, ec) || ec) options.config_path = std::move(candidate);
        }
        return compile(options, position_encoding_, buffers);
    }

    // Runs on the worker thread. Sends empty diagnostics for files that dropped out since the last
    // compile, clearing their stale errors in the client.
    void publish(Diagnostics diagnostics) {
        for (const auto& file : published_)
            if (!diagnostics.contains(file))
                endpoint_.messageHandler().sendNotification<lsp::notifications::TextDocumentPublishDiagnostics>(
                    {.uri = lsp::Uri::parse(file), .diagnostics = {}});
        published_.clear();
        for (auto& [file, messages] : diagnostics) {
            endpoint_.messageHandler().sendNotification<lsp::notifications::TextDocumentPublishDiagnostics>({
                .uri         = lsp::Uri::parse(file),
                .diagnostics = {messages.begin(), messages.end()}
            });
            published_.insert(file);
        }
    }

    // Written by the message-loop thread only before any compile can run; read unlocked by `compile_for`.
    Options options_;
    fs::path root_;
    lsp::PositionEncodingKind position_encoding_ = lsp::PositionEncodingKind::UTF16;

    fe::StrSet published_; // Only accessed by the worker thread.
    Buffers buffers_;      // Guarded by `mutex_`.
    std::mutex mutex_;
    std::condition_variable_any work_changed_; // `_any` to allow waiting on a `std::stop_token`.
    uint64_t requested_version_ = 0, completed_version_ = 0;
    std::chrono::steady_clock::time_point compile_deadline_;

    lsp::ServerEndpoint endpoint_;
    // Declared last: the worker stops and joins before `endpoint_` is destroyed, and the worker may
    // still be publishing at that point.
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
