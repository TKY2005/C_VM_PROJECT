#include "Queries.hpp"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace tky::lsp {
using Clock = std::chrono::steady_clock;
void send(const Json& message) {
    auto body = message.dump(-1, ' ', false, Json::error_handler_t::replace);
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body << std::flush;
}
void failure(const Json& id, int code, const std::string& message) {
    send({{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}});
}
struct Inbox {
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Json> messages;
    bool closed = false;
    void read() {
        try {
            std::string line;
            while (std::getline(std::cin, line)) {
                size_t length = 0; bool foundLength = false;
                do {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.empty()) break;
                    auto colon = line.find(':');
                    if (colon == std::string::npos) throw std::runtime_error("Malformed LSP header");
                    auto name = line.substr(0, colon);
                    for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
                    if (name == "content-length") {
                        auto value = line.substr(colon + 1);
                        size_t consumed = 0;
                        auto parsed = std::stoull(value, &consumed);
                        if (value.find_first_not_of(" \t", consumed) != std::string::npos || parsed > 16 * 1024 * 1024)
                            throw std::runtime_error("Invalid LSP Content-Length");
                        length = size_t(parsed); foundLength = true;
                    }
                } while (std::getline(std::cin, line));
                if (!foundLength) throw std::runtime_error("Missing LSP Content-Length");
                std::string body(length, '\0');
                if (!std::cin.read(body.data(), std::streamsize(length))) break;
                auto message = Json::parse(body, nullptr, false);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    // Parse failures are handled on the writer/event-loop thread.
                    messages.push_back(message.is_discarded() ? Json{{"parseError", true}} : std::move(message));
                }
                ready.notify_one();
            }
        } catch (const std::exception& e) { std::cerr << "tkyc-lsp transport: " << e.what() << '\n'; }
        { std::lock_guard<std::mutex> lock(mutex); closed = true; }
        ready.notify_one();
    }
    std::optional<Json> pop(Clock::time_point deadline) {
        std::unique_lock<std::mutex> lock(mutex);
        ready.wait_until(lock, deadline, [&] { return closed || !messages.empty(); });
        if (messages.empty()) return {};
        auto message = std::move(messages.front()); messages.pop_front(); return message;
    }
    bool ended() {
        std::lock_guard<std::mutex> lock(mutex); return closed && messages.empty();
    }
    bool hasChanges() {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& message : messages) {
            if (!message.is_object() || !message.contains("method") || !message["method"].is_string()) continue;
            const auto method = message["method"].get<std::string>();
            if (method == "textDocument/didChange" || method == "textDocument/didOpen" || method == "textDocument/didClose" ||
                method == "textDocument/didSave" || method == "workspace/didChangeWatchedFiles") return true;
        }
        return false;
    }
};
struct Document { std::string uri, text; int version; };
class Server {
    Inbox& inbox;
    std::map<std::string, Document> documents;
    std::map<std::string, std::unique_ptr<Snapshot>> snapshots;
    std::set<std::string> published;
    std::set<std::string> dependencies;
    std::set<std::string> changedPaths;
    std::vector<std::string> analysisRoots;
    std::vector<std::string> sourceFiles;
    bool initialized = false, shutdown = false, dirty = false;
    Clock::time_point deadline;
    void changed(const std::string& path = {}) {
        if (!path.empty()) changedPaths.insert(path);
        dirty = true; deadline = Clock::now() + std::chrono::milliseconds(150);
    }
    std::string uriFor(const std::string& path) const {
        auto open = documents.find(path); return open == documents.end() ? toUri(path) : open->second.uri;
    }
    void refresh() {
        std::map<std::string, Json> allDiagnostics;
        std::map<std::string, std::unique_ptr<Snapshot>> next;
        std::map<std::string, std::optional<std::string>> loadedSources;
        std::set<std::string> nextDependencies;
        for (const auto& [path, document] : documents) {
            auto previous = snapshots.find(path);
            if (previous != snapshots.end() && !changedPaths.count(path) &&
                std::none_of(changedPaths.begin(), changedPaths.end(), [&](const auto& changedPath) {
                    return previous->second->dependencies.count(changedPath);
                })) {
                next.emplace(path, std::move(previous->second)); continue;
            }
            auto snapshot = std::make_unique<Snapshot>();
            auto& diagnostics = snapshot->diagnostics;
            diagnostics.try_emplace(path, Json::array());
            try {
                auto loader = [&](const std::string& imported) -> std::optional<std::string> {
                    auto key = pathKey(imported);
                    snapshot->dependencies.insert(key); // Also track missing imports.
                    auto [loaded, unread] = loadedSources.try_emplace(key);
                    if (unread) {
                        auto open = documents.find(key);
                        if (open != documents.end()) loaded->second = open->second.text;
                        else {
                            std::ifstream file(std::filesystem::u8path(key), std::ios::binary);
                            if (file) loaded->second = std::string(std::istreambuf_iterator<char>(file), {});
                        }
                    }
                    if (!loaded->second) return {};
                    snapshot->sources.insert_or_assign(key, SourceText(*loaded->second)); return loaded->second;
                };
                std::vector<std::string> missingInputs;
                for (const auto& source : sourceFiles) {
                    auto text = loader(source);
                    if (text) snapshot->inputs.push_back({*text, source});
                    else missingInputs.push_back(source);
                }
                if (!sourceFiles.empty()) snapshot->compilation = std::make_unique<Compilation>(
                    Compiler{}.compileSources(snapshot->inputs, loader, CompilationMode::Analysis));
                // Only use the configured program for its sources and imports.
                // Unrelated open documents retain ordinary standalone analysis.
                bool program = snapshot->sources.count(path) != 0;
                if (!program) {
                    snapshot->sources.clear(); snapshot->dependencies.clear();
                    snapshot->sources.emplace(path, SourceText(document.text));
                    snapshot->inputs = {{document.text, path}};
                    snapshot->compilation = std::make_unique<Compilation>(
                        Compiler{}.compileSources(snapshot->inputs, loader, CompilationMode::Analysis));
                } else {
                    auto& context = snapshot->compilation->context;
                    if (!context.errors.hasFailed()) context.validateDefinitions();
                    for (const auto& missing : missingInputs) {
                        Token token; token.sourceFile = path;
                        context.errors.add(token, "input", "cannot read source: " + missing);
                    }
                }
                snapshot->buildIndex();
                for (auto& [file, source] : snapshot->sources) { (void)source; diagnostics.try_emplace(file, Json::array()); }
                auto addDiagnostics = [&](const std::vector<Error>& errors, int severity) {
                    for (const auto& error : errors) {
                        auto key = error.token.sourceFile.empty() ? path : pathKey(error.token.sourceFile);
                        if (!diagnostics.count(key)) diagnostics[key] = Json::array();
                        auto token = error.token;
                        if (!token.sourceLength && snapshot->sources.count(key)) {
                            // Diagnostics created directly by the frontend may be point locations.
                            auto& source = snapshot->sources.at(key);
                            if (!token.sourceOffset && token.row > 0 && size_t(token.row) <= source.lines.size())
                                token.sourceOffset = source.lines[size_t(token.row - 1)] + size_t(std::max(0, token.column - 1));
                            token.sourceLength = token.sourceOffset < source.text.size() ? 1 : 0;
                        }
                        Json diagnostic {{"range", snapshot->range(token)}, {"severity", severity},
                                         {"source", "tkyc"}, {"code", error.stage}, {"message", error.message}};
                        auto& entries = diagnostics[key];
                        if (std::find(entries.begin(), entries.end(), diagnostic) == entries.end()) entries.push_back(std::move(diagnostic));
                    }
                };
                addDiagnostics(snapshot->compilation->context.errors.errors, 1);
                addDiagnostics(snapshot->compilation->context.errors.warnings, 2);
            } catch (const std::exception& e) {
                snapshot->compilation.reset();
                diagnostics[path].push_back({{"range", SourceText{}.range(0, 0)}, {"severity", 1},
                    {"source", "tkyc"}, {"message", std::string("Analysis failed: ") + e.what()}});
                std::cerr << "tkyc-lsp analysis: " << e.what() << '\n';
            }
            next.emplace(path, std::move(snapshot));
        }
        for (const auto& [path, snapshot] : next) {
            (void)path; nextDependencies.insert(snapshot->dependencies.begin(), snapshot->dependencies.end());
        }
        snapshots = std::move(next); dependencies = std::move(nextDependencies);
        changedPaths.clear(); dirty = false;
        // Imports share their importer's file scope. Prefer the broadest open
        // translation units so opening an imported fragment does not introduce
        // false undefined-name errors from a standalone compilation.
        std::vector<std::string> candidates;
        for (const auto& [path, document] : documents) { (void)document; candidates.push_back(path); }
        auto sourceCount = [&](const std::string& path) {
            auto found = snapshots.find(path); return found == snapshots.end() ? size_t(0) : found->second->sources.size();
        };
        std::stable_sort(candidates.begin(), candidates.end(), [&](const auto& a, const auto& b) { return sourceCount(a) > sourceCount(b); });
        std::set<std::string> covered;
        analysisRoots.clear();
        for (const auto& root : candidates) {
            if (covered.count(root)) continue;
            analysisRoots.push_back(root); covered.insert(root);
            auto snapshot = snapshots.find(root);
            if (snapshot != snapshots.end()) for (const auto& [path, source] : snapshot->second->sources) { (void)source; covered.insert(path); }
            for (const auto& [path, entries] : snapshots.at(root)->diagnostics) {
                if (!allDiagnostics.count(path)) allDiagnostics[path] = Json::array();
                for (const auto& entry : entries) {
                    auto& combined = allDiagnostics[path];
                    if (std::find(combined.begin(), combined.end(), entry) == combined.end()) combined.push_back(entry);
                }
            }
        }
        // The reader can receive a newer edit while analysis runs. Its queued
        // notification will schedule the next pass; suppress obsolete squiggles.
        if (inbox.hasChanges()) { changed(); return; }
        for (const auto& uri : published) {
            bool retained = false;
            for (const auto& [path, entries] : allDiagnostics) { (void)entries; if (uriFor(path) == uri) retained = true; }
            if (!retained) send({{"jsonrpc", "2.0"}, {"method", "textDocument/publishDiagnostics"},
                                {"params", {{"uri", uri}, {"diagnostics", Json::array()}}}});
        }
        published.clear();
        for (const auto& [path, entries] : allDiagnostics) {
            auto uri = uriFor(path);
            Json params {{"uri", uri}, {"diagnostics", entries}};
            auto open = documents.find(path);
            if (open != documents.end()) params["version"] = open->second.version;
            send({{"jsonrpc", "2.0"}, {"method", "textDocument/publishDiagnostics"}, {"params", params}});
            published.insert(uri);
        }
    }
    Json query(const std::string& method, const Json& params) {
        auto path = fromUri(params.at("textDocument").at("uri").get<std::string>());
        if (dirty) refresh();
        auto found = snapshots.find(path);
        for (const auto& root : analysisRoots) {
            auto candidate = snapshots.find(root);
            if (candidate != snapshots.end() && candidate->second->sources.count(path)) { found = candidate; break; }
        }
        if (found == snapshots.end() || !found->second->compilation) {
            if (method == "textDocument/completion") return {{"isIncomplete", false}, {"items", Json::array()}};
            return method == "textDocument/documentSymbol" ? Json::array() : Json(nullptr);
        }
        auto& snapshot = *found->second;
        if (method == "textDocument/completion" || method == "textDocument/signatureHelp") {
            Query query(snapshot, snapshot.forQueries(), snapshot.sources.at(path), path, params.at("position"));
            return method == "textDocument/completion" ? query.completion() : query.signatureHelp();
        }
        if (method == "textDocument/documentSymbol") {
            auto outline = snapshot.outlines.find(path);
            return outline == snapshot.outlines.end() ? Json::array() : outline->second;
        }
        const auto* use = snapshot.at(path, params.at("position"));
        if (!use) return nullptr;
        if (method == "textDocument/definition") {
            if (use->target.sourceFile.empty()) return nullptr; // Operators have hover text, no declaration.
            return {{"uri", uriFor(pathKey(use->target.sourceFile))}, {"range", snapshot.range(use->target)}};
        }
        return {{"contents", {{"kind", "markdown"}, {"value", "```tkyc\n" + use->detail + "\n```"}}}, {"range", snapshot.range(use->token)}};
    }
public:
    explicit Server(Inbox& input) : inbox(input) {}
    int run() {
        for (;;) {
            auto message = inbox.pop(dirty ? deadline : Clock::time_point::max());
            if (!message) {
                if (inbox.ended()) return shutdown ? 0 : 1;
                if (dirty) refresh();
                continue;
            }
            const auto& request = *message;
            if (request.is_object() && request.contains("parseError") && request["parseError"] == true) { failure(nullptr, -32700, "Parse error"); continue; }
            if (!request.is_object() || !request.contains("jsonrpc") || request["jsonrpc"] != "2.0" || !request.contains("method") || !request["method"].is_string()) {
                failure(request.is_object() ? request.value("id", Json(nullptr)) : Json(nullptr), -32600, "Invalid Request"); continue;
            }
            auto method = request["method"].get<std::string>();
            bool hasId = request.contains("id");
            auto id = request.value("id", Json(nullptr));
            auto params = request.value("params", Json::object());
            try {
                if (method == "exit") return shutdown ? 0 : 1;
                if (method == "initialize") {
                    if (initialized || shutdown) { if (hasId) failure(id, -32600, "Already initialized"); continue; }
                    auto options = params.value("initializationOptions", Json::object());
                    std::string base;
                    if (params.contains("rootUri") && params["rootUri"].is_string()) base = fromUri(params["rootUri"]);
                    if (options.is_object() && options.contains("sourceFiles")) {
                        if (!options["sourceFiles"].is_array()) throw std::invalid_argument("sourceFiles must be an array of file paths");
                        for (const auto& source : options["sourceFiles"]) {
                            if (!source.is_string() || source.get_ref<const std::string&>().empty())
                                throw std::invalid_argument("sourceFiles must contain nonempty file paths");
                            sourceFiles.push_back(pathKey((std::filesystem::u8path(base) /
                                std::filesystem::u8path(source.get<std::string>())).generic_u8string()));
                        }
                    }
                    initialized = true;
                    send({{"jsonrpc", "2.0"}, {"id", id}, {"result", {
                        {"capabilities", {{"positionEncoding", "utf-16"}, {"textDocumentSync", {{"openClose", true}, {"change", 1}, {"save", true}}},
                            {"hoverProvider", true}, {"definitionProvider", true}, {"documentSymbolProvider", true},
                            {"completionProvider", {{"triggerCharacters", Json::array({"."})}, {"resolveProvider", false}}},
                            {"signatureHelpProvider", {{"triggerCharacters", Json::array({"(", ","})}, {"retriggerCharacters", Json::array({")"})}}}}},
                        {"serverInfo", {{"name", "tkyc-lsp"}, {"version", "0.7.0"}}}}}}); continue;
                }
                if (!initialized || shutdown) { if (hasId) failure(id, !initialized ? -32002 : -32600, !initialized ? "Server not initialized" : "Server has shut down"); continue; }
                if (method == "shutdown") {
                    shutdown = true; dirty = false;
                    send({{"jsonrpc", "2.0"}, {"id", id}, {"result", nullptr}}); continue;
                }
                if (method == "textDocument/didOpen") {
                    auto& doc = params.at("textDocument"); auto uri = doc.at("uri").get<std::string>();
                    auto path = fromUri(uri);
                    documents.insert_or_assign(path, Document{uri, doc.at("text"), doc.at("version")}); changed(path);
                } else if (method == "textDocument/didChange") {
                    auto& doc = params.at("textDocument"); auto found = documents.find(fromUri(doc.at("uri")));
                    auto version = doc.at("version").get<int>();
                    if (found != documents.end() && version > found->second.version) {
                        const auto& changes = params.at("contentChanges");
                        for (const auto& change : changes) if (change.contains("range")) throw std::invalid_argument("Full document synchronization is required");
                        bool textChanged = !changes.empty() && found->second.text != changes.back().at("text").get_ref<const std::string&>();
                        if (textChanged) found->second.text = changes.back().at("text").get<std::string>();
                        found->second.version = version; changed(textChanged ? found->first : std::string{});
                    }
                } else if (method == "textDocument/didClose") {
                    auto path = fromUri(params.at("textDocument").at("uri")); documents.erase(path); snapshots.erase(path); changed(path);
                } else if (method == "textDocument/didSave") changed(fromUri(params.at("textDocument").at("uri")));
                else if (method == "workspace/didChangeWatchedFiles") {
                    for (const auto& change : params.at("changes")) {
                        auto path = fromUri(change.at("uri"));
                        if (documents.count(path) || dependencies.count(path)) changed(path);
                    }
                }
                else if (method == "textDocument/hover" || method == "textDocument/definition" || method == "textDocument/documentSymbol" ||
                         method == "textDocument/completion" || method == "textDocument/signatureHelp") {
                    if (hasId) send({{"jsonrpc", "2.0"}, {"id", id}, {"result", query(method, params)}});
                } else if (hasId) failure(id, -32601, "Method not found: " + method);
            } catch (const std::exception& e) {
                if (hasId) failure(id, -32602, e.what());
                else std::cerr << "tkyc-lsp notification: " << e.what() << '\n';
            }
        }
    }
};
}

int main(int argc, char** argv) {
    if (argc > 1) {
        if (argc == 2 && std::string(argv[1]) == "--version") { std::cout << "tkyc-lsp 0.7.0\n"; return 0; }
        if (argc == 2 && std::string(argv[1]) == "--help") {
            std::cout << "Usage: tkyc-lsp [--stdio|--version|--help]\nLSP over stdin/stdout; full document synchronization and UTF-16 positions.\n"; return 0;
        }
        if (argc != 2 || std::string(argv[1]) != "--stdio") { std::cerr << "Unknown option\n"; return 2; }
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY);
#endif
    tky::lsp::Inbox inbox;
    std::thread reader([&] { inbox.read(); }); reader.detach();
    // Process exit also terminates a reader blocked on the client's stdin pipe.
    std::exit(tky::lsp::Server(inbox).run());
}
