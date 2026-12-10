#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "modules.hpp"

namespace AOO {
    enum struct NameStatus { None, Local, Declaration, Import, Builtin, Deferred, Error };

    struct NameTarget {
        NameStatus status = NameStatus::None;
        std::string_view kind{};
        std::optional<ModuleBinding> identity{};
        std::optional<SourceRange> binding{};
        std::optional<SourceRange> outsideLambda{};
    };

    struct NameUse {
        std::optional<Symbol> name;
        SourceRange range;
        ASTRef node;
        NameTarget target;
        std::optional<std::size_t> declarator = {};
    };

    struct FileNames {
        std::vector<NameUse> uses;
        std::vector<std::vector<std::size_t>> expressions;
        std::vector<std::vector<std::size_t>> types;
        std::vector<Diagnostic> diagnostics;
    };
} // namespace AOO