#pragma once

#include <charconv>
#include <cstddef>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

#include <llvm/ADT/StringRef.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

namespace AOO::LSP {
    namespace json = llvm::json;

    inline std::optional<std::string> readMessage() {
        std::optional<std::size_t> length;
        for (std::string line; std::getline(std::cin, line);) {
            if (line.empty() || line == "\r") break;
            const auto [key, value] = llvm::StringRef(line).split(':');
            if (!key.equals_insensitive("Content-Length")) continue;
            const auto size = value.trim();
            std::size_t n = 0;
            const auto result = std::from_chars(size.begin(), size.end(), n);
            if (result.ec != std::errc{} || result.ptr != size.end() || length || n > 128 * 1024 * 1024) return {};
            length = n;
        }
        if (!length) return {};
        std::string body(*length, '\0');
        if (!std::cin.read(body.data(), static_cast<std::streamsize>(body.size()))) return {};
        return body;
    }

    inline void send(json::Object message) {
        message["jsonrpc"] = "2.0";
        std::string body;
        llvm::raw_string_ostream stream(body);
        stream << json::Value(std::move(message));
        std::cout << "Content-Length: " << body.size() << "\r\n\r\n"
                  << body
                  << std::flush;
    }

    inline void reply(const json::Value& id, json::Value result) {
        send(json::Object{{"id", id}, {"result", std::move(result)}});
    }

    inline void reject(const json::Value& id, int code, const std::string& message) {
        send(json::Object{{"id", id}, {"error", json::Object{{"code", code}, {"message", message}}}});
    }

    inline void notify(llvm::StringRef method, json::Object params) {
        send(json::Object{{"method", method}, {"params", std::move(params)}});
    }

    inline void showError(const std::string& message) {
        notify("window/showMessage", json::Object{{"type", 1}, {"message", json::fixUTF8(message)}});
    }
} // namespace AOO::LSP