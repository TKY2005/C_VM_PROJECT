#ifndef TKYC_LSP_SOURCE_TEXT_HPP
#define TKYC_LSP_SOURCE_TEXT_HPP

#include <json.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace tky::lsp {
using Json = nlohmann::json;

inline std::string pathKey(const std::string& path) {
    auto key = std::filesystem::absolute(std::filesystem::u8path(path)).lexically_normal().generic_u8string();
#ifdef _WIN32
    // Windows paths are case insensitive. Do not lowercase UTF-8 continuation bytes.
    for (char& c : key) if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
#endif
    return key;
}
inline std::string fromUri(const std::string& uri) {
    if (uri.compare(0, 7, "file://") != 0) throw std::invalid_argument("Only file URIs are supported");
    auto path = uri.substr(7);
    if (path.compare(0, 10, "localhost/") == 0) path = path.substr(9);
    if (path.find_first_of("?#") != std::string::npos) throw std::invalid_argument("Invalid file URI");
    std::string decoded;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        throw std::invalid_argument("Invalid URI escape");
    };
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '%') {
            if (i + 2 >= path.size()) throw std::invalid_argument("Invalid URI escape");
            decoded += char(hex(path[i + 1]) * 16 + hex(path[i + 2])); i += 2;
        } else decoded += path[i];
    }
    if (decoded.empty() || decoded.find('\0') != std::string::npos) throw std::invalid_argument("Invalid file URI path");
#ifdef _WIN32
    if (decoded.size() >= 3 && decoded[0] == '/' && decoded[2] == ':') decoded.erase(0, 1);
    else if (decoded[0] != '/') decoded = "//" + decoded; // UNC authority
#else
    if (decoded[0] != '/') throw std::invalid_argument("Remote file authorities are unsupported");
#endif
    return pathKey(decoded);
}
inline std::string toUri(const std::string& path) {
    auto key = pathKey(path);
    std::string uri = "file://";
    if (key.compare(0, 2, "//") == 0) key.erase(0, 2);
    else if (key[0] != '/') uri += '/';
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : key) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') uri += char(c);
        else { uri += '%'; uri += hex[c >> 4]; uri += hex[c & 15]; }
    }
    return uri;
}

class SourceText {
public:
    std::string text;
    std::vector<size_t> lines {0};
    std::vector<bool> asciiLines {true};
    SourceText() = default;
    explicit SourceText(std::string source) : text(std::move(source)) {
        for (size_t i = 0; i < text.size(); ++i) {
            if (static_cast<unsigned char>(text[i]) >= 0x80) asciiLines.back() = false;
            if (text[i] == '\n') { lines.push_back(i + 1); asciiLines.push_back(true); }
        }
    }
    Json position(size_t byte) const {
        byte = std::min(byte, text.size());
        size_t row = size_t(std::upper_bound(lines.begin(), lines.end(), byte) - lines.begin() - 1);
        if (asciiLines[row]) return {{"line", row}, {"character", byte - lines[row]}};
        size_t units = 0;
        for (size_t i = lines[row]; i < byte;) {
            auto width = utf8Width(static_cast<unsigned char>(text[i]));
            if (i + width > byte) break;
            units += width == 4 ? 2 : 1; i += width;
        }
        return {{"line", row}, {"character", units}};
    }
    size_t offset(const Json& position) const {
        auto row = position.at("line").get<size_t>();
        auto wanted = position.at("character").get<size_t>();
        if (row >= lines.size()) return text.size();
        size_t i = lines[row], units = 0;
        while (i < text.size() && text[i] != '\r' && text[i] != '\n') {
            size_t width = utf8Width(static_cast<unsigned char>(text[i]));
            size_t count = width == 4 ? 2 : 1;
            if (units + count > wanted) break;
            units += count; i = std::min(i + width, text.size());
        }
        return i;
    }
    Json range(size_t begin, size_t length) const {
        return {{"start", position(begin)}, {"end", position(begin + std::min(length, text.size() - std::min(begin, text.size())))}};
    }
private:
    static size_t utf8Width(unsigned char c) {
        return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    }
};
}
#endif
