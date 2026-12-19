#pragma once

#include <ostream>

#include "source.hpp"
#include "syntax/cst.hpp"

namespace AOO::Debug {
    inline void writeJSONString(std::ostream& output, std::string_view bytes) {
        constexpr auto hex = "0123456789abcdef";
        output.put('"');
        for (std::size_t offset = 0; offset < bytes.size();) {
            const auto byte = static_cast<unsigned char>(bytes[offset]);
            if (byte == '"' || byte == '\\') {
                output.put('\\');
                output.put(static_cast<char>(byte));
                ++offset;
            }
            else if (byte < 0x20) {
                output << "\\u00" << hex[byte >> 4] << hex[byte & 0x0f];
                ++offset;
            }
            else if (const auto length = Frontend::utf8ScalarLength(bytes, offset)) {
                output << bytes.substr(offset, length);
                offset += length;
            }
            else {
                output << "\\ufffd";
                ++offset;
            }
        }
        output.put('"');
    }

    inline void writeToken(std::ostream& output, const Frontend::SourceFile& source, const Frontend::Token& token) {
        output << "{\"file\":";
        writeJSONString(output, source.path());
        output << ",\"kind\":";
        writeJSONString(output, Frontend::tokenKindName(token.kind));
        output
            << ",\"begin\":"
            << token.range.begin
            << ",\"end\":"
            << token.range.end
            << ",\"leadingBegin\":"
            << token.leadingTrivia.begin
            << ",\"leadingEnd\":"
            << token.leadingTrivia.end
            << ",\"trailingBegin\":"
            << token.trailingTrivia.begin
            << ",\"trailingEnd\":"
            << token.trailingTrivia.end
            << ",\"spelling\":";
        writeJSONString(output, source.bytes().substr(token.range.begin, token.range.end - token.range.begin));
        output << "}\n";
    }

    inline void writeCST(std::ostream& output, const Frontend::SourceFile& source, const Frontend::ParseResult& result) {
        output << "{\"file\":";
        writeJSONString(output, source.path());
        output << ",\"root\":" << result.root << ",\"nodes\":[";
        bool firstNode = true;
        for (const auto& node : result.nodes) {
            if (!firstNode) output.put(',');
            firstNode = false;
            output << "{\"kind\":";
            writeJSONString(output, Frontend::cstKindName(node.kind));
            if (const auto& leaf = node.leaf) {
                output
                    << ",\"token\":"
                    << leaf->token
                    << ",\"begin\":"
                    << leaf->range.begin
                    << ",\"end\":"
                    << leaf->range.end
                    << ",\"leadingBegin\":"
                    << leaf->leadingTrivia.begin
                    << ",\"leadingEnd\":"
                    << leaf->leadingTrivia.end
                    << ",\"trailingBegin\":"
                    << leaf->trailingTrivia.begin
                    << ",\"trailingEnd\":"
                    << leaf->trailingTrivia.end;
            }
            else {
                output << ",\"children\":[";
                bool firstChild = true;
                for (const auto child : node.children) {
                    if (!firstChild) output.put(',');
                    firstChild = false;
                    output << child;
                }
                output.put(']');
                if (node.missingOffset) {
                    output << ",\"begin\":" << *node.missingOffset << ",\"end\":" << *node.missingOffset;
                }
            }
            output.put('}');
        }
        output << "]}\n";
    }
} // namespace AOO::Debug