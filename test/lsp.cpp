#include <chrono>
#include <condition_variable>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include <doctest/doctest.h>
#include <fe/vector.h>
#include <lsp/client_endpoint.h>
#include <lsp/process.h>
#include <lsp/types.h>

namespace {

struct Client {
    explicit Client(const std::filesystem::path& path, lsp::Process::ArgList args = {})
        : process(lsp::Process::start(MIM_LSP_PATH, args))
        , endpoint(process.stdIO())
        , reader([this] { endpoint.runMessageLoop(); }) {
        endpoint.onTextDocumentPublishDiagnostics([this](auto&& params) {
            std::lock_guard lock(mutex);
            publications.push_back(std::move(params));
            ready.notify_all();
        });
        lsp::InitializeParams params;
        params.processId = lsp::Process::currentProcessId();
        params.rootUri   = lsp::Uri::fileUriFromPath(path.parent_path().string());
        init             = endpoint.initialize(params).get();
        endpoint.initialized({});
    }

    ~Client() {
        (void)endpoint.shutdown().get();
        endpoint.exit();
        if (reader.joinable()) reader.join();
        process.wait();
    }

    auto waitFor(size_t count) -> fe::Vector<lsp::notifications::TextDocumentPublishDiagnostics::Params> {
        std::unique_lock lock(mutex);
        REQUIRE(ready.wait_for(lock, std::chrono::seconds(10), [&] { return publications.size() >= count; }));
        return publications;
    }

    lsp::Process process;
    lsp::ClientEndpoint endpoint;
    lsp::InitializeResult init;
    std::thread reader;
    std::mutex mutex;
    std::condition_variable ready;
    fe::Vector<lsp::notifications::TextDocumentPublishDiagnostics::Params> publications;
};

struct TempDir {
    TempDir()
        : path(std::filesystem::temp_directory_path()
               / ("mim-lsp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(path);
    }
    ~TempDir() { std::filesystem::remove_all(path); }
    std::filesystem::path path;
};

} // namespace

TEST_CASE("LSP publishes diagnostics for open buffers") {
    TempDir tmp;
    auto path = tmp.path / "main.mim";
    std::ofstream(path) << "let x = 1;\n";
    auto uri = lsp::Uri::fileUriFromPath(path.string());
    Client client(path);

    client.endpoint.textDocumentDidOpen(
        {.textDocument = {.uri = uri, .languageId = lsp::String("mim"), .version = 1, .text = "let x = missing;\n"}});
    auto publications = client.waitFor(1);
    REQUIRE(publications[0].diagnostics.size() == 1);
    CHECK(std::get<lsp::String>(publications[0].diagnostics[0].message).find("identifier `missing` not found")
          != lsp::String::npos);
    CHECK(publications[0].diagnostics[0].source == "mim");

    lsp::DidChangeTextDocumentParams change;
    change.textDocument.uri     = uri;
    change.textDocument.version = 2;
    change.contentChanges.emplace_back(lsp::TextDocumentContentChangeWholeDocument{.text = ""});
    client.endpoint.textDocumentDidChange(change);
    publications = client.waitFor(2);
    CHECK(publications[1].diagnostics.empty());
}

TEST_CASE("LSP applies incremental content changes to its buffers") {
    TempDir tmp;
    auto path = tmp.path / "main.mim";
    std::ofstream(path) << "let x = 1;\n";
    auto uri = lsp::Uri::fileUriFromPath(path.string());
    Client client(path);

    REQUIRE(client.init.capabilities.textDocumentSync.has_value());
    const auto& sync = std::get<lsp::TextDocumentSyncOptions>(*client.init.capabilities.textDocumentSync);
    CHECK(sync.openClose == true);
    CHECK(sync.change.value() == lsp::TextDocumentSyncKind::Incremental);

    client.endpoint.textDocumentDidOpen({.textDocument = {.uri        = uri,
                                                          .languageId = lsp::String("mim"),
                                                          .version    = 1,
                                                          .text       = "let x = missing;\nlet y = missing;\n"}});
    auto publications = client.waitFor(1);
    REQUIRE(publications[0].diagnostics.size() == 2);

    // Positions are UTF-16 code units: `missing` spans characters 8..15 on both lines.
    // One notification with two changes, applied in order.
    lsp::DidChangeTextDocumentParams change;
    change.textDocument.uri     = uri;
    change.textDocument.version = 2;
    change.contentChanges.emplace_back(lsp::TextDocumentContentChangePartial{
        .range = {.start = {.line = 0, .character = 8}, .end = {.line = 0, .character = 15}},
        .text  = lsp::String("1")});
    change.contentChanges.emplace_back(lsp::TextDocumentContentChangePartial{
        .range = {.start = {.line = 1, .character = 8}, .end = {.line = 1, .character = 15}},
        .text  = lsp::String("2")});
    client.endpoint.textDocumentDidChange(change);
    publications = client.waitFor(2);
    CHECK(publications[1].diagnostics.empty());

    // A zero-width range inserts text: `let x = 1;` becomes `let x = missing1;`.
    change.textDocument.version = 3;
    change.contentChanges.clear();
    change.contentChanges.emplace_back(lsp::TextDocumentContentChangePartial{
        .range = {.start = {.line = 0, .character = 8}, .end = {.line = 0, .character = 8}},
        .text  = lsp::String("missing")});
    client.endpoint.textDocumentDidChange(change);
    publications = client.waitFor(3);
    REQUIRE(publications[2].diagnostics.size() == 1);
    CHECK(std::get<lsp::String>(publications[2].diagnostics[0].message).find("identifier `missing1` not found")
          != lsp::String::npos);

    // And the inserted text can be replaced again by its own range.
    change.textDocument.version = 4;
    change.contentChanges.clear();
    change.contentChanges.emplace_back(lsp::TextDocumentContentChangePartial{
        .range = {.start = {.line = 0, .character = 7}, .end = {.line = 0, .character = 15}},
        .text  = lsp::String("1")});
    client.endpoint.textDocumentDidChange(change);
    publications = client.waitFor(4);
    CHECK(publications[3].diagnostics.empty());
}
