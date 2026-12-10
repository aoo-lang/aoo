#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <variant>
#include <vector>

#include "syntax/ast.hpp"

namespace AOO {
    struct ModuleID {
        std::size_t index;
        inline bool operator==(const ModuleID&) const = default;
    };

    struct DeclarationRef {
        FileID file;
        DeclID declaration;
        std::size_t declarator = 0;
        inline bool operator==(const DeclarationRef&) const = default;
    };

    struct CDeclaration {
        ModuleID module;
        Symbol name;
        inline bool operator==(const CDeclaration&) const = default;
    };

    using ModuleBinding = std::variant<DeclarationRef, ModuleID, CDeclaration>;

    struct SymbolOrder {
        inline bool operator()(Symbol left, Symbol right) const { return left.index < right.index; }
    };

    template<typename T>
    using SymbolTable = std::map<Symbol, T, SymbolOrder>;

    enum struct ModulePathError { Missing, Ambiguous, ConflictingExports };

    struct Module {
        std::optional<ModuleID> parent;
        std::optional<Symbol> name;
        SymbolTable<ModuleID> children;
        SymbolTable<ModuleBinding> names;
        SymbolTable<SourceRange> nameSites;
        SymbolTable<std::vector<ModuleBinding>> exports;
        SymbolTable<std::vector<DeclarationRef>> blocks;
        std::vector<DeclarationRef> implementations;

        inline std::variant<ModuleBinding, ModulePathError> lookupPathStep(Symbol key, bool sameModule) const {
            const auto exported = exports.find(key);
            if (exported != exports.end() && exported->second.size() > 1) return ModulePathError::ConflictingExports;
            const auto child = children.find(key);
            const auto item = names.find(key);
            if (item != names.end() && (sameModule || exported != exports.end())) {
                if (child != children.end()) return ModulePathError::Ambiguous;
                return item->second;
            }
            if (child != children.end()) return ModuleBinding{child->second};
            return ModulePathError::Missing;
        }
    };

    struct ImportUse {
        DeclID declaration;
        SpelledName name;
        std::optional<ModuleBinding> target;
    };

    struct FileScope {
        ModuleID module;
        SymbolTable<ModuleBinding> imports;
        SymbolTable<SourceRange> importSites;
        std::map<std::size_t, ImportUse> uses;
        std::set<Symbol, SymbolOrder> invalidImports;
    };

    struct ModuleGraph {
        std::vector<Module> modules;
        std::map<FileID, FileScope> files;
        std::vector<Diagnostic> diagnostics;
    };

    struct ProgramFile {
        AST ast;
        std::vector<SourceRange> syntaxErrors;

        inline bool hasError(SourceRange at) const {
            return std::ranges::any_of(syntaxErrors, [&](SourceRange error) {
                return error.begin < at.end && (error.end > at.begin || error.begin == at.begin);
            });
        }
    };
} // namespace AOO