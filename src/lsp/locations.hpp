#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/JSON.h>

#include "boot/SourceInputs.hpp"
#include "source.hpp"

namespace AOO::LSP {
    namespace json = llvm::json;
    using Boot::SourceInputs;

    inline std::optional<std::filesystem::path> filePath(llvm::StringRef uri) {
        if (!uri.consume_front("file://")) return {};
        std::string path;
        if (!uri.starts_with("/")) {
            if (uri.starts_with("localhost/")) uri = uri.drop_front(9);
            else path = "//";
        }
        for (std::size_t i = 0; i < uri.size(); ++i) {
            if (uri[i] == '%') {
                if (i + 2 >= uri.size() || !llvm::isHexDigit(uri[i + 1]) || !llvm::isHexDigit(uri[i + 2])) return {};
                path += static_cast<char>(llvm::hexDigitValue(uri[i + 1]) * 16 + llvm::hexDigitValue(uri[i + 2]));
                i += 2;
            }
            else path += uri[i];
        }
        if (path.find('\0') != std::string::npos || !json::isUTF8(path)) return {};
#ifdef _WIN32
        if (path.size() >= 3 && path[0] == '/' && llvm::isAlpha(path[1]) && path[2] == ':') path.erase(0, 1);
#endif
        auto result = SourceInputs::filesystemPath(path).lexically_normal();
        if (!result.is_absolute()) return {};
        return result;
    }

    inline std::string fileURI(const std::filesystem::path& path) {
        const auto bytes = std::filesystem::absolute(path).lexically_normal().generic_u8string();
        std::string uri = "file://";
        if (!bytes.starts_with(u8"/")) uri += '/';
        if (bytes.starts_with(u8"//")) uri = "file:";
        for (auto byte : bytes) {
            auto c = static_cast<char>(byte);
            if (llvm::isAlnum(c) || std::string_view("/:-._~").contains(c)) uri += c;
            else {
                uri += '%';
                uri += llvm::hexdigit(byte >> 4);
                uri += llvm::hexdigit(byte & 15);
            }
        }
        return uri;
    }

    inline std::size_t utf16Length(const Frontend::SourceFile& file, std::size_t begin, std::size_t end) {
        const auto bytes = file.bytes();
        std::size_t i = begin, character = 0;
        if (!i && bytes.starts_with("\xef\xbb\xbf")) i = 3;
        while (i < std::min(end, bytes.size()) && !Frontend::lineBreakWidth(bytes, i)) {
            const auto scalar = Frontend::decodeUTF8(bytes, i);
            if (i + scalar.width > end) break;
            character += scalar.value > 0xffff ? 2 : 1;
            i += scalar.width;
        }
        return character;
    }

    inline json::Object position(const Frontend::SourceFile& file, std::size_t offset) {
        const auto line = file.lineIndex(offset);
        return json::Object{{"line", line}, {"character", utf16Length(file, file.lineStart(line), offset)}};
    }

    inline std::optional<std::size_t> byteOffset(const Frontend::SourceFile& file, const json::Object* where) {
        if (!where) return {};
        auto line = where->getInteger("line"), character = where->getInteger("character");
        if (!line || !character || *line < 0 || *character < 0) return {};
        const auto bytes = file.bytes();
        auto i = file.lineStart(static_cast<std::size_t>(*line));
        if (!i && bytes.starts_with("\xef\xbb\xbf")) i = 3;
        while (*character && i < bytes.size() && !Frontend::lineBreakWidth(bytes, i)) {
            const auto scalar = Frontend::decodeUTF8(bytes, i);
            *character -= scalar.value > 0xffff ? 2 : 1;
            if (*character < 0) return {};
            i += scalar.width;
        }
        return i;
    }

    inline json::Object range(const Frontend::SourceFile& file, std::size_t begin, std::size_t end) {
        return json::Object{{"start", position(file, begin)}, {"end", position(file, end)}};
    }

    inline json::Object point(std::size_t line = 0, std::size_t character = 0) {
        json::Object start{{"line", line}, {"character", character}};
        return json::Object{{"start", json::Object(start)}, {"end", std::move(start)}};
    }
} // namespace AOO::LSP