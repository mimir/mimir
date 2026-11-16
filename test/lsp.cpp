#include <chrono>
#include <condition_variable>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#include <doctest/doctest.h>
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
        (void)endpoint.initialize(params).get();
        endpoint.initialized({});
    }

    ~Client() {
        (void)endpoint.shutdown().get();
        endpoint.exit();
        if (reader.joinable()) reader.join();
        process.wait();
    }

    auto waitFor(size_t count) -> std::vector<lsp::notifications::TextDocumentPublishDiagnostics::Params> {
        std::unique_lock lock(mutex);
        REQUIRE(ready.wait_for(lock, std::chrono::seconds(10), [&] { return publications.size() >= count; }));
        return publications;
    }

    lsp::Process process;
    lsp::ClientEndpoint endpoint;
    std::thread reader;
    std::mutex mutex;
    std::condition_variable ready;
    std::vector<lsp::notifications::TextDocumentPublishDiagnostics::Params> publications;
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

    client.endpoint.textDocumentDidOpen({
        .textDocument = {.uri = uri, .languageId = lsp::String("mim"), .version = 1, .text = "let x = missing;\n"}
    });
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
