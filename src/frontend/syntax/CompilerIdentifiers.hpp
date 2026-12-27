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
        std::string_view produces{};
        std::string_view meaning{};
    };

    inline constexpr CompilerIdentifier compilerIdentifiers[]{
        {"#target", {}, CompilerIdentifierForm::Module, CompilerArguments::None, false,
            {}, "Describes the platform that the program is compiled for."},
        {"#target", "Os", CompilerIdentifierForm::Type, CompilerArguments::None, false,
            {}, "The enum of target operating systems."},
        {"#target", "Arch", CompilerIdentifierForm::Type, CompilerArguments::None, false,
            {}, "The enum of target processor architectures."},
        {"#target", "CLibrary", CompilerIdentifierForm::Type, CompilerArguments::None, false,
            {}, "The enum of target C libraries."},
        {"#target", "os", CompilerIdentifierForm::Value, CompilerArguments::None, false,
            "#target:Os", "The target operating system."},
        {"#target", "arch", CompilerIdentifierForm::Value, CompilerArguments::None, false,
            "#target:Arch", "The target processor architecture."},
        {"#target", "c_library", CompilerIdentifierForm::Value, CompilerArguments::None, false,
            "#target:CLibrary", "The target C library."},
        {"#arith", "wrapping", CompilerIdentifierForm::Call, CompilerArguments::Expression, false,
            "the type of its argument", "Evaluates the argument with wrapping arithmetic for every wrappable operation."},
        {"#build", "flag", CompilerIdentifierForm::Call, CompilerArguments::OptionName, false,
            "bool", "`#build:flag(name)` is a compile-time known `bool` that tells whether the build sets the flag `name`."},
        {"#build", "option", CompilerIdentifierForm::Call, CompilerArguments::OptionName, false,
            "u8[N]", "`#build:option(name)` is the text that the build gives to the option `name`."},
        {"#error", {}, CompilerIdentifierForm::Call, CompilerArguments::Message, true,
            "^", "Reports a compile error with a message supplied by the program."},
        {"#error_if", {}, CompilerIdentifierForm::Call, CompilerArguments::ConditionAndMessage, true,
            "void", "Reports a compile error if the condition is `true`."},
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

    [[nodiscard]] inline bool compilerModule(std::string_view root) {
        return std::ranges::any_of(compilerIdentifiers, [&](const auto& item) {
            return item.root == root && !item.member.empty();
        });
    }
} // namespace AOO::Frontend