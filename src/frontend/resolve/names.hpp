#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "modules.hpp"
#include "reflection.hpp"

namespace AOO::Frontend {
    enum struct NameStatus { None, Local, Declaration, Import, Builtin, Deferred, Error };

    struct NameTarget {
        NameStatus status = NameStatus::None;
        std::string_view kind{};
        std::optional<ModuleBinding> identity{};
        std::optional<SourceRange> binding{};
        std::optional<SourceRange> outsideLambda{};
        const ReflectionItem* reflection = nullptr;
        std::optional<ModuleID> qualifiedModule{};
    };

    struct NameUse {
        std::optional<Symbol> name;
        SourceRange range;
        ASTRef node;
        NameTarget target;
        std::optional<std::size_t> declarator = {};
        std::optional<SourceRange> expansion{};
    };

    struct ReflectionBinding {
        SourceRange binding;
        SourceRange pack;
        HandleKind kind;
    };

    struct ModulePathAlternative {
        Symbol root;
        SourceRange variable;
        Symbol member;
    };

    struct FileNames {
        struct Binding {
            SpelledName name;
            std::string_view kind;
            ASTRef owner;
            bool ownsValue;
            SourceRange visibility;
            bool visibleAcrossLambda;
        };
        struct LocalAlias {
            Symbol name;
            DeclarationRef declaration;
            std::optional<std::size_t> parent;
        };
        std::vector<NameUse> uses;
        std::vector<std::vector<std::size_t>> expressions;
        std::vector<std::vector<std::size_t>> types;
        std::vector<Diagnostic> diagnostics;
        std::map<std::size_t, std::size_t> shorthandFields;
        std::map<std::size_t, std::vector<std::size_t>> expansionUses;
        std::map<std::size_t, ReflectionBinding> reflectionBindings;
        std::map<SourceRange, ModulePathAlternative> modulePathAlternatives;
        std::map<std::size_t, std::vector<Diagnostic>> compilerMessageDiagnostics;
        std::vector<LocalAlias> localAliases;
        std::map<std::size_t, std::size_t> expressionAliasScopes;
        std::vector<Binding> bindings;
        std::vector<SourceRange> lambdaBodies;
        std::set<SourceRange> possiblyUsedBindings;
        std::map<SourceRange, std::vector<SourceRange>> equivalentBindings;
        bool unknownNames = false;
        SymbolTable<NameTarget> cursorBindings;
        bool cursorIntroducesName = false;
    };
} // namespace AOO::Frontend