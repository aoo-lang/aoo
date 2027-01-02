#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include "syntax/ast.hpp"

namespace AOO::Frontend {
    struct ModuleID {
        std::size_t index;
        inline bool operator==(const ModuleID&) const = default;
    };

    struct DeclarationRef {
        FileID file;
        DeclID declaration;
        std::size_t declarator = 0;
        std::optional<std::size_t> fieldElement{};

        static inline std::string elementKey(std::string_view name, std::size_t index) {
            return std::string(name) + "[" + std::to_string(index) + "]";
        }

        inline std::string fieldKey(std::string_view name) const {
            return fieldElement ? elementKey(name, *fieldElement) : std::string(name);
        }
        inline bool operator==(const DeclarationRef&) const = default;
    };

    struct CDeclaration {
        ModuleID module;
        Symbol name;
        inline bool operator==(const CDeclaration&) const = default;
    };

    struct CKeywordType {
        std::string_view name;
        std::string_view primitive;
        inline bool operator==(const CKeywordType&) const = default;
    };

    using DeclarationSite = std::pair<FileID, std::size_t>;

    using ModuleBinding = std::variant<DeclarationRef, ModuleID, CDeclaration, CKeywordType>;

    // The current target is x86_64-windows-msvc (LLP64).
    inline constexpr CKeywordType cKeywordTypes[] = {
        {"char", "u8"}, {"signed_char", "i8"}, {"unsigned_char", "u8"},
        {"short", "i16"}, {"unsigned_short", "u16"}, {"int", "i32"}, {"unsigned_int", "u32"},
        {"long", "i32"}, {"unsigned_long", "u32"}, {"long_long", "i64"}, {"unsigned_long_long", "u64"},
    };

    struct SymbolOrder {
        inline bool operator()(Symbol left, Symbol right) const { return left.index < right.index; }
    };

    template<typename T>
    using SymbolTable = std::map<Symbol, T, SymbolOrder>;

    enum struct ModulePathError { Missing, Ambiguous, ConflictingExports };

    struct TopLevelNames {
        SymbolTable<ModuleBinding> names;
        SymbolTable<SourceRange> nameSites;
    };

    struct ImportedName {
        ModuleID module;
        Symbol name;
    };

    struct ExportedName {
        std::optional<ImportedName> source;
        std::optional<SourceRange> alias;
    };

    struct Module : TopLevelNames {
        std::optional<ModuleID> parent;
        std::optional<Symbol> name;
        SymbolTable<ModuleID> children;
        SymbolTable<std::vector<ModuleBinding>> exports;
        SymbolTable<std::vector<ExportedName>> reexportOrigins;
        SymbolTable<std::vector<SourceRange>> privateSites;
        std::set<Symbol, SymbolOrder> conflictingNames;
        std::vector<DeclarationRef> implementations;

        inline std::variant<ModuleBinding, ModulePathError> lookupPathStep(Symbol key, bool sameModule, bool declarationOnly = false) const {
            const auto exported = exports.find(key);
            if ((sameModule || exported != exports.end()) && conflictingNames.contains(key)) return ModulePathError::ConflictingExports;
            const auto child = children.find(key);
            const auto item = names.find(key);
            if (item != names.end() && (sameModule || exported != exports.end())) {
                if (!declarationOnly && child != children.end()) return ModulePathError::Ambiguous;
                return item->second;
            }
            if (!declarationOnly && child != children.end()) return ModuleBinding{child->second};
            return ModulePathError::Missing;
        }
    };

    struct ImportUse {
        DeclID declaration;
        SpelledName name;
        std::optional<ModuleBinding> target;
        std::optional<ImportedName> source{};
    };

    struct FileScope : TopLevelNames {
        ModuleID module;
        SymbolTable<ModuleBinding> imports;
        SymbolTable<SourceRange> importSites;
        std::map<std::size_t, ImportUse> uses;
        std::set<Symbol, SymbolOrder> invalidImports;
        std::map<SourceRange, std::optional<Symbol>> importBindings;
        SymbolTable<std::vector<SourceRange>> importsForName;
        SymbolTable<std::vector<ImportedName>> importOrigins;
    };

    struct ModuleGraph {
        std::vector<Module> modules;
        std::map<FileID, FileScope> files;
        std::map<DeclarationSite, std::vector<DeclarationRef>> blocks;
        std::map<DeclarationSite, DeclarationRef> blockOwners;
        std::map<DeclarationSite, Visibility> visibility;
        std::map<std::tuple<FileID, std::size_t, std::size_t>, std::vector<std::pair<Symbol, SourceRange>>> exportSites;
        std::vector<Diagnostic> diagnostics;

        static inline auto exportKey(DeclarationRef ref) {
            return std::tuple{ref.file, ref.declaration.index, ref.declarator};
        }

        inline bool isExported(DeclarationRef ref) const {
            return visibilityOf(ref) == Visibility::Exported || exportSites.contains(exportKey(blockOwner(ref)));
        }

        inline DeclarationRef blockOwner(DeclarationRef ref) const {
            const auto found = blockOwners.find({ref.file, ref.declaration.index});
            return found == blockOwners.end() ? ref : found->second;
        }

        inline Visibility visibilityOf(DeclarationRef ref) const {
            const auto found = visibility.find({ref.file, ref.declaration.index});
            return found == visibility.end() ? Visibility::Private : found->second;
        }
    };

    struct CExternal {
        std::string linkName;
        bool function = false;
        bool variadic = false;
        bool incomplete = false;
    };

    struct CNamespace {
        SymbolTable<DeclarationRef> items;
        SymbolTable<CLocation> unsupported;
        SymbolTable<CKeywordType> keywords;
        bool configured = false;
    };
    struct CImports {
        using Identity = std::tuple<std::string, std::string, unsigned, unsigned>;
        struct Translation {
            DeclarationRef declaration;
            CLocation origin;
            std::vector<std::string> description;
        };
        struct Conflict {
            CLocation first, second;
            std::string name;
            DeclarationRef declaration;
        };

        CNamespace common, standard;
        std::set<FileID> standardScope;
        std::set<FileID> translatedFiles;
        std::map<std::pair<FileID, std::size_t>, CExternal> declarations;

        std::map<Identity, Translation> translations;
        std::vector<Conflict> conflicts;
        std::map<std::pair<FileID, std::size_t>, DeclarationRef> recordIdentity;
        // Reflection uses the underlying tag or the typedef of an anonymous record.
        std::map<DeclarationSite, std::string> recordNames;
        std::map<std::pair<FileID, std::size_t>, CLocation> origins;
        std::map<FileID, std::map<std::size_t, CLocation>> sourceLines;

        static inline const CImports& empty() {
            static const CImports imports;
            return imports;
        }

        inline const CLocation* origin(SourceRange at) const {
            auto file = sourceLines.find(at.file);
            if (file == sourceLines.end()) return nullptr;
            auto it = file->second.upper_bound(at.begin);
            return it == file->second.begin() ? nullptr : &std::prev(it)->second;
        }

        inline const CExternal* external(DeclarationRef ref) const {
            const auto it = declarations.find({ref.file, ref.declaration.index});
            return it == declarations.end() ? nullptr : &it->second;
        }
    };

    struct ProgramFile {
        struct GuardedError { SourceRange range, branch; };
        AST ast;
        std::vector<SourceRange> syntaxErrors;
        std::string_view path{};
        const std::set<std::string, std::less<>>* buildFlags = nullptr;
        const std::map<std::string, std::string, std::less<>>* buildOptions = nullptr;
        bool compilerProvided = false;
        std::vector<GuardedError> guardedSyntaxErrors{};
        std::string_view sourceBytes{};

        inline bool hasError(SourceRange at, bool includeNestedBranches = true) const {
            const auto overlaps = [&](SourceRange error) {
                return error.begin < at.end && (error.end > at.begin || error.begin == at.begin);
            };
            return std::ranges::any_of(syntaxErrors, overlaps) || std::ranges::any_of(guardedSyntaxErrors, [&](const GuardedError& error) {
                if (!overlaps(error.range)) return false;
                const auto branch = error.branch;
                return includeNestedBranches || branch == at || branch.begin < at.begin || branch.end > at.end;
            });
        }

        inline bool errorStartsAt(std::size_t offset) const {
            const auto starts = [=](SourceRange error) { return error.begin == offset; };
            return std::ranges::any_of(syntaxErrors, starts) || std::ranges::any_of(guardedSyntaxErrors, starts, &GuardedError::range);
        }
    };
} // namespace AOO::Frontend