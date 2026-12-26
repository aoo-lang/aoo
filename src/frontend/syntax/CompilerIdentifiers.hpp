#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>

namespace AOO::Frontend {
    inline constexpr std::string_view ignoredCompilerIdentifier = "parse.ignored-compiler-identifier";

    enum struct CompilerIdentifierOrigin { Standard, Own, Foreign };

    [[nodiscard]] inline CompilerIdentifierOrigin compilerIdentifierOrigin(std::string_view root, bool qualified) {
        constexpr std::string_view reserved[]{"#arith", "#build", "#error", "#error_if", "#restrict", "#target", "#volatile"};
        if (!qualified || std::ranges::find(reserved, root) != std::end(reserved)) return CompilerIdentifierOrigin::Standard;
        if (root == "#aoo") return CompilerIdentifierOrigin::Own;
        return CompilerIdentifierOrigin::Foreign;
    }

    enum struct CompilerIdentifierForm { Module, Type, Value, Call };
    enum struct CompilerArguments { None, Expression, OptionName, Message, ConditionAndMessage };

    struct CompilerIdentifier {
        std::string_view root;
        std::string_view member;
        CompilerIdentifierForm form;
        CompilerArguments arguments = CompilerArguments::None;
        bool topLevelStatement = false;
    };

    inline constexpr CompilerIdentifier compilerIdentifiers[]{
        {"#target", {}, CompilerIdentifierForm::Module},
        {"#target", "Os", CompilerIdentifierForm::Type},
        {"#target", "Arch", CompilerIdentifierForm::Type},
        {"#target", "CLibrary", CompilerIdentifierForm::Type},
        {"#target", "os", CompilerIdentifierForm::Value},
        {"#target", "arch", CompilerIdentifierForm::Value},
        {"#target", "c_library", CompilerIdentifierForm::Value},
        {"#arith", "wrapping", CompilerIdentifierForm::Call, CompilerArguments::Expression},
        {"#build", "option", CompilerIdentifierForm::Call, CompilerArguments::OptionName},
        {"#error", {}, CompilerIdentifierForm::Call, CompilerArguments::Message, true},
        {"#error_if", {}, CompilerIdentifierForm::Call, CompilerArguments::ConditionAndMessage, true},
    };

    [[nodiscard]] inline const CompilerIdentifier* compilerIdentifier(std::string_view root, std::string_view member = {}) {
        const auto found = std::ranges::find_if(compilerIdentifiers, [&](const auto& item) {
            return item.root == root && item.member == member;
        });
        return found == std::end(compilerIdentifiers) ? nullptr : found;
    }

    [[nodiscard]] inline bool compilerDiagnostic(CompilerArguments kind) {
        return kind == CompilerArguments::Message || kind == CompilerArguments::ConditionAndMessage;
    }
} // namespace AOO::Frontend