#include <chrono>
#include <condition_variable>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <print>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fe/cli.h>
#include <lsp/client_endpoint.h>
#include <lsp/process.h>
#include <lsp/types.h>

namespace fs = std::filesystem;
using Clock  = std::chrono::steady_clock;

namespace {

struct Options {
    int iterations = 20;
    std::vector<int> sizes;
    bool real = false;
    std::vector<std::string> server_args;
};

auto parse(int argc, const char* const* argv, bool& help) -> Options {
    Options options;
    auto cli = fe::Cli("mim-lsp-bench", "Benchmark mim-lsp diagnostics and requests.")
                   .help(help)
                   .opt(options.iterations, "count", "-i", "--iterations", "Warm edit/save iterations (default: 20).")
                   .opt(options.sizes, "lines", "-s", "--synthetic", "Synthetic program size in lines; repeatable.")
                   .opt(options.real, "-r", "--real", "Run benchmarks on the real source files.")
                   .arg(options.server_args, "server-arg", "Arguments passed to mim-lsp after `--`.");
    cli.epilog("Examples:\n  mim-lsp-bench --synthetic 200 --synthetic 2000\n  mim-lsp-bench --real --synthetic 200");
    if (auto error = cli.parse(argc, argv)) throw std::runtime_error(*error);
    if (help) {
        std::cout << cli;
        return options;
    }
    if (options.sizes.empty() && !options.real) options.sizes = {200};
    if (options.iterations < 1 || (options.sizes.empty() && !options.real)
        || std::ranges::any_of(options.sizes, [](int size) { return size < 1; }))
        throw std::runtime_error("iterations and sizes must be positive");
    return options;
}

struct TempDir {
    fs::path path
        = fs::temp_directory_path() / ("mim-lsp-bench-" + std::to_string(Clock::now().time_since_epoch().count()));
    TempDir() { fs::create_directories(path); }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct Client {
    explicit Client(const fs::path& root, const lsp::Process::ArgList& args)
        : process(lsp::Process::start(MIM_LSP_PATH, args))
        , endpoint(process.stdIO())
        , reader([this] { endpoint.runMessageLoop(); }) {
        endpoint.onTextDocumentPublishDiagnostics([this](auto&&) {
            std::lock_guard lock(mutex);
            ++published;
            ready.notify_all();
        });
        lsp::InitializeParams params;
        params.processId = lsp::Process::currentProcessId();
        params.rootUri   = lsp::Uri::fileUriFromPath(root.string());
        (void)endpoint.initialize(params).get();
        endpoint.initialized({});
    }
    ~Client() {
        try {
            (void)endpoint.shutdown().get();
        } catch (...) {}
        endpoint.exit();
        if (reader.joinable()) reader.join();
        process.wait();
    }
    void wait_for(int count) {
        std::unique_lock lock(mutex);
        if (!ready.wait_for(lock, std::chrono::seconds(60), [&] { return published >= count; }))
            throw std::runtime_error("timed out waiting for diagnostics");
    }
    auto publication_count() -> int {
        std::lock_guard lock(mutex);
        return published;
    }
    lsp::Process process;
    lsp::ClientEndpoint endpoint;
    std::thread reader;
    std::mutex mutex;
    std::condition_variable ready;
    int published = 0;
};

auto with_diagnostic_sentinel(std::string text) -> std::string {
    // The server publishes diagnostics only for files with at least one diagnostic.
    return text + "\nlet benchmark_error = mim_lsp_bench_unresolved;\n";
}

auto synthetic(int lines) -> std::string {
    std::string text;
    for (int i = 0; i < lines; ++i)
        text += "let value_" + std::to_string(i) + " = 1;\n";
    return text;
}

auto edited_text(const std::string& text, bool insert) -> std::string {
    auto edited = text;
    if (insert)
        edited += '\n';
    else if (!edited.empty() && edited.back() == '\n')
        edited.pop_back();
    return edited;
}

auto millis(Clock::time_point start) -> double {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void report(const std::string& name, std::vector<double> values) {
    if (values.empty()) return;
    auto [best, worst] = std::minmax_element(values.begin(), values.end());
    auto sum           = std::accumulate(values.begin(), values.end(), 0.0);
    std::println("  {}: best={}ms avg={}ms worst={}ms", name, *best, sum / values.size(), *worst);
}

void probe(Client& client, const lsp::DocumentUri& uri) {
    auto position = lsp::Position{.line = 0, .character = 4};
    auto range    = lsp::Range{.start = position, .end = position};
    auto check    = [](std::string_view name, auto&& request) {
        auto start = Clock::now();
        try {
            (void)request().get();
            std::println("  {}: {}ms", name, millis(start));
        } catch (const lsp::ResponseError&) { std::println("  {}: not supported", name); }
    };
    auto at_position = [&](auto params) {
        params.textDocument.uri = uri;
        params.position         = position;
        return params;
    };
    auto for_document = [&](auto params) {
        params.textDocument.uri = uri;
        return params;
    };
    check("hover", [&] { return client.endpoint.textDocumentHover(at_position(lsp::HoverParams{})); });
    check("completion", [&] { return client.endpoint.textDocumentCompletion(at_position(lsp::CompletionParams{})); });
    check("signatureHelp",
          [&] { return client.endpoint.textDocumentSignatureHelp(at_position(lsp::SignatureHelpParams{})); });
    check("definition", [&] { return client.endpoint.textDocumentDefinition(at_position(lsp::DefinitionParams{})); });
    check("declaration",
          [&] { return client.endpoint.textDocumentDeclaration(at_position(lsp::DeclarationParams{})); });
    check("typeDefinition",
          [&] { return client.endpoint.textDocumentTypeDefinition(at_position(lsp::TypeDefinitionParams{})); });
    check("implementation",
          [&] { return client.endpoint.textDocumentImplementation(at_position(lsp::ImplementationParams{})); });
    auto references                       = at_position(lsp::ReferenceParams{});
    references.context.includeDeclaration = false;
    check("references", [&] { return client.endpoint.textDocumentReferences(references); });
    check("documentHighlight",
          [&] { return client.endpoint.textDocumentDocumentHighlight(at_position(lsp::DocumentHighlightParams{})); });
    check("moniker", [&] { return client.endpoint.textDocumentMoniker(at_position(lsp::MonikerParams{})); });
    check("linkedEditingRange",
          [&] { return client.endpoint.textDocumentLinkedEditingRange(at_position(lsp::LinkedEditingRangeParams{})); });
    check("prepareRename",
          [&] { return client.endpoint.textDocumentPrepareRename(at_position(lsp::PrepareRenameParams{})); });
    check("prepareCallHierarchy", [&] {
        return client.endpoint.textDocumentPrepareCallHierarchy(at_position(lsp::CallHierarchyPrepareParams{}));
    });
    check("prepareTypeHierarchy", [&] {
        return client.endpoint.textDocumentPrepareTypeHierarchy(at_position(lsp::TypeHierarchyPrepareParams{}));
    });
    auto inline_completion                = at_position(lsp::InlineCompletionParams{});
    inline_completion.context.triggerKind = lsp::InlineCompletionTriggerKind::Invoked;
    check("inlineCompletion", [&] { return client.endpoint.textDocumentInlineCompletion(inline_completion); });
    auto rename    = at_position(lsp::RenameParams{});
    rename.newName = "bench_value";
    check("rename", [&] { return client.endpoint.textDocumentRename(rename); });
    check("documentSymbol",
          [&] { return client.endpoint.textDocumentDocumentSymbol(for_document(lsp::DocumentSymbolParams{})); });
    check("foldingRange",
          [&] { return client.endpoint.textDocumentFoldingRange(for_document(lsp::FoldingRangeParams{})); });
    check("codeLens", [&] { return client.endpoint.textDocumentCodeLens(for_document(lsp::CodeLensParams{})); });
    check("documentLink",
          [&] { return client.endpoint.textDocumentDocumentLink(for_document(lsp::DocumentLinkParams{})); });
    check("documentColor",
          [&] { return client.endpoint.textDocumentDocumentColor(for_document(lsp::DocumentColorParams{})); });
    check("semanticTokens",
          [&] { return client.endpoint.textDocumentSemanticTokensFull(for_document(lsp::SemanticTokensParams{})); });
    check("diagnostic",
          [&] { return client.endpoint.textDocumentDiagnostic(for_document(lsp::DocumentDiagnosticParams{})); });
    auto inlay_hint  = for_document(lsp::InlayHintParams{});
    inlay_hint.range = range;
    check("inlayHint", [&] { return client.endpoint.textDocumentInlayHint(inlay_hint); });
    auto code_action  = for_document(lsp::CodeActionParams{});
    code_action.range = range;
    check("codeAction", [&] { return client.endpoint.textDocumentCodeAction(code_action); });
    auto range_formatting    = for_document(lsp::DocumentRangeFormattingParams{});
    range_formatting.range   = range;
    range_formatting.options = {.tabSize = 4, .insertSpaces = true};
    check("rangeFormatting", [&] { return client.endpoint.textDocumentRangeFormatting(range_formatting); });
    auto ranges_formatting    = for_document(lsp::DocumentRangesFormattingParams{});
    ranges_formatting.ranges  = {range};
    ranges_formatting.options = {.tabSize = 4, .insertSpaces = true};
    check("rangesFormatting", [&] { return client.endpoint.textDocumentRangesFormatting(ranges_formatting); });
    auto on_type_formatting     = for_document(lsp::DocumentOnTypeFormattingParams{});
    on_type_formatting.position = position;
    on_type_formatting.ch       = "{";
    on_type_formatting.options  = {.tabSize = 4, .insertSpaces = true};
    check("onTypeFormatting", [&] { return client.endpoint.textDocumentOnTypeFormatting(on_type_formatting); });
    auto selection_range      = for_document(lsp::SelectionRangeParams{});
    selection_range.positions = {position};
    check("selectionRange", [&] { return client.endpoint.textDocumentSelectionRange(selection_range); });
    auto inline_value                    = for_document(lsp::InlineValueParams{});
    inline_value.range                   = range;
    inline_value.context.frameId         = 0;
    inline_value.context.stoppedLocation = range;
    check("inlineValue", [&] { return client.endpoint.textDocumentInlineValue(inline_value); });
    auto semantic_tokens_range  = for_document(lsp::SemanticTokensRangeParams{});
    semantic_tokens_range.range = range;
    check("semanticTokensRange",
          [&] { return client.endpoint.textDocumentSemanticTokensRange(semantic_tokens_range); });
    auto semantic_tokens_delta             = for_document(lsp::SemanticTokensDeltaParams{});
    semantic_tokens_delta.previousResultId = "0";
    check("semanticTokensDelta",
          [&] { return client.endpoint.textDocumentSemanticTokensFullDelta(semantic_tokens_delta); });
    auto will_save_wait_until   = for_document(lsp::WillSaveTextDocumentParams{});
    will_save_wait_until.reason = lsp::TextDocumentSaveReason::Manual;
    check("willSaveWaitUntil", [&] { return client.endpoint.textDocumentWillSaveWaitUntil(will_save_wait_until); });
    auto color_presentation  = for_document(lsp::ColorPresentationParams{});
    color_presentation.color = {.red = 0, .green = 0, .blue = 0, .alpha = 1};
    color_presentation.range = range;
    check("colorPresentation", [&] { return client.endpoint.textDocumentColorPresentation(color_presentation); });
    check("completionItem/resolve", [&] { return client.endpoint.completionItemResolve(lsp::CompletionItem{}); });
    auto code_action_resolve  = lsp::CodeAction{};
    code_action_resolve.title = "bench";
    check("codeAction/resolve", [&] { return client.endpoint.codeActionResolve(code_action_resolve); });
    auto code_lens_resolve  = lsp::CodeLens{};
    code_lens_resolve.range = range;
    check("codeLens/resolve", [&] { return client.endpoint.codeLensResolve(code_lens_resolve); });
    auto inlay_hint_resolve     = lsp::InlayHint{};
    inlay_hint_resolve.position = position;
    check("inlayHint/resolve", [&] { return client.endpoint.inlayHintResolve(inlay_hint_resolve); });
    auto document_link_resolve  = lsp::DocumentLink{};
    document_link_resolve.range = range;
    check("documentLink/resolve", [&] { return client.endpoint.documentLinkResolve(document_link_resolve); });
    auto workspace_symbol_resolve     = lsp::WorkspaceSymbol{};
    workspace_symbol_resolve.name     = "bench";
    workspace_symbol_resolve.kind     = lsp::SymbolKind::File;
    workspace_symbol_resolve.location = lsp::Location{.uri = uri, .range = range};
    check("workspaceSymbol/resolve", [&] { return client.endpoint.workspaceSymbolResolve(workspace_symbol_resolve); });
    auto call_item           = lsp::CallHierarchyItem{};
    call_item.name           = "bench";
    call_item.kind           = lsp::SymbolKind::File;
    call_item.uri            = uri;
    call_item.range          = range;
    call_item.selectionRange = range;
    check("callHierarchy/incomingCalls",
          [&] { return client.endpoint.callHierarchyIncomingCalls({.item = call_item}); });
    check("callHierarchy/outgoingCalls",
          [&] { return client.endpoint.callHierarchyOutgoingCalls({.item = call_item}); });
    auto type_item           = lsp::TypeHierarchyItem{};
    type_item.name           = "bench";
    type_item.kind           = lsp::SymbolKind::File;
    type_item.uri            = uri;
    type_item.range          = range;
    type_item.selectionRange = range;
    check("typeHierarchy/supertypes", [&] { return client.endpoint.typeHierarchySupertypes({.item = type_item}); });
    check("typeHierarchy/subtypes", [&] { return client.endpoint.typeHierarchySubtypes({.item = type_item}); });
    lsp::WorkspaceSymbolParams workspace_symbol_params;
    workspace_symbol_params.query = "value";
    check("workspace/symbol", [&] { return client.endpoint.workspaceSymbol(workspace_symbol_params); });
    check("workspace/diagnostic",
          [&] { return client.endpoint.workspaceDiagnostic(lsp::WorkspaceDiagnosticParams{}); });
    auto execute_command    = lsp::ExecuteCommandParams{};
    execute_command.command = "mim-lsp-bench";
    check("workspace/executeCommand", [&] { return client.endpoint.workspaceExecuteCommand(execute_command); });
}

void run_pass(const fs::path& file,
              const std::string& text,
              const Options& options,
              const std::vector<std::string>& server_args) {
    auto uri    = lsp::Uri::fileUriFromPath(file.string());
    auto random = std::mt19937(Clock::now().time_since_epoch().count());
    auto insert = std::bernoulli_distribution{};
    auto start  = Clock::now();
    auto client = std::make_unique<Client>(file.parent_path(), server_args);
    std::println("  spawn+initialize: {}ms", millis(start));

    probe(*client, uri);

    auto base = client->publication_count();
    start     = Clock::now();
    client->endpoint.textDocumentDidOpen({
        .textDocument = {.uri = uri, .languageId = lsp::String("mim"), .version = 1, .text = text}
    });
    client->wait_for(base + 1);
    auto cold_open = millis(start);
    std::println("  didOpen->diagnostics: {}ms", cold_open);

    // Warm: repeat edits on the same server; stats include the cold first compile.
    std::vector<double> change{cold_open};
    int version      = 2;
    auto send_change = [&] {
        lsp::DidChangeTextDocumentParams params;
        params.textDocument.uri     = uri;
        params.textDocument.version = version++;
        params.contentChanges.emplace_back(
            lsp::TextDocumentContentChangeWholeDocument{.text = edited_text(text, insert(random))});
        client->endpoint.textDocumentDidChange(params);
    };
    for (int i = 0; i < options.iterations; ++i) {
        auto base = client->publication_count();
        start     = Clock::now();
        send_change();
        client->wait_for(base + 1);
        change.push_back(millis(start));
    }
    report("didChange->diagnostics", std::move(change));

    // Save path: the change makes a compile pending; didSave flushes it and skips the debounce.
    std::vector<double> save;
    for (int i = 0; i < options.iterations; ++i) {
        send_change();
        auto base = client->publication_count();
        start     = Clock::now();
        client->endpoint.textDocumentDidSave({.textDocument = {.uri = uri}});
        client->wait_for(base + 1);
        save.push_back(millis(start));
    }
    report("didSave->diagnostics", std::move(save));

    // Burst: back-to-back edits; a non-zero debounce should coalesce them into one compile.
    std::vector<double> burst;
    for (int i = 0; i < 5; ++i) {
        for (int k = 0; k < 10; ++k)
            send_change();
        auto base = client->publication_count();
        start     = Clock::now();
        client->wait_for(base + 1);
        burst.push_back(millis(start));
    }
    report("burst didChange->diagnostics", std::move(burst));

    start = Clock::now();
    client.reset();
    std::println("  shutdown/teardown: {}ms", millis(start));
}

} // namespace

int main(int argc, char** argv) try {
    bool help    = false;
    auto options = parse(argc, const_cast<const char* const*>(argv), help);
    if (help) return 0;
    TempDir temp;
    auto run_corpus = [&](const fs::path& file, std::string text, std::string label) {
        text = with_diagnostic_sentinel(std::move(text));
        std::println("{}", label);
        run_pass(file, text, options, options.server_args);
    };
    if (options.real)
        for (auto source :
             {fs::path(MIM_SOURCE_DIR) / "lit/infer_rank.mim", fs::path(MIM_SOURCE_DIR) / "src/mim/plug/ord/ord.mim"}) {
            std::ifstream input(source);
            if (!input) continue;
            std::string text((std::istreambuf_iterator<char>(input)), {});
            run_corpus(source, std::move(text), source.filename().string());
        }
    for (auto size : options.sizes) {
        auto text = synthetic(size);
        auto file = temp.path / ("synthetic-" + std::to_string(size) + ".mim");
        std::ofstream(file) << text;
        run_corpus(file, std::move(text), std::to_string(size) + " lines");
    }
} catch (const std::exception& e) {
    std::cerr << "mim-lsp-bench: " << e.what() << '\n';
    return 1;
}
