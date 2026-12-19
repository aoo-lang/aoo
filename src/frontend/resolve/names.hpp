#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "modules.hpp"

namespace AOO::Frontend {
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
        std::optional<SourceRange> expansion{};
    };

    struct FileNames {
        std::vector<NameUse> uses;
        std::vector<std::vector<std::size_t>> expressions;
        std::vector<std::vector<std::size_t>> types;
        std::vector<Diagnostic> diagnostics;
        std::map<std::size_t, std::size_t> shorthandFields;
        std::map<std::size_t, std::vector<std::size_t>> expansionUses;
    };
} // namespace AOO::Frontend