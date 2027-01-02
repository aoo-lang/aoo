#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "../cst.hpp"
#include "source.hpp"

namespace AOO::Frontend {
    enum struct ASTCategory { Decl, Stmt, Expr, Type, Pattern };

    template<ASTCategory Category>
    struct ASTID {
        static inline constexpr std::string_view category = [] {
            if constexpr (Category == ASTCategory::Decl) return "Decl";
            if constexpr (Category == ASTCategory::Stmt) return "Stmt";
            if constexpr (Category == ASTCategory::Expr) return "Expr";
            if constexpr (Category == ASTCategory::Type) return "Type";
            return "Pattern";
        }();
        std::size_t index;
        inline bool operator==(const ASTID&) const = default;
    };

    using DeclID = ASTID<ASTCategory::Decl>;
    using StmtID = ASTID<ASTCategory::Stmt>;
    using ExprID = ASTID<ASTCategory::Expr>;
    using TypeID = ASTID<ASTCategory::Type>;
    using PatternID = ASTID<ASTCategory::Pattern>;
    using ASTRef = std::variant<DeclID, StmtID, ExprID, TypeID, PatternID>;
    using TypeOrExpr = std::variant<TypeID, ExprID>;
    using BodySyntax = std::variant<StmtID, ExprID>;

    struct Symbol {
        std::size_t index;
        inline bool operator==(const Symbol&) const = default;
    };

    struct SymbolHash {
        inline std::size_t operator()(Symbol symbol) const noexcept { return symbol.index; }
    };

    struct Interner {
        inline Interner() = default;
        Interner(const Interner&) = delete;
        Interner& operator=(const Interner&) = delete;

        inline Symbol intern(std::string_view spelling) {
            if (const auto found = known.find(spelling); found != known.end()) return found->second;
            const Symbol symbol{spellings.size()};
            spellings.emplace_back(spelling);
            try {
                known.emplace(spellings.back(), symbol);
            }
            catch (...) {
                spellings.pop_back();
                throw;
            }
            return symbol;
        }

        [[nodiscard]] inline std::optional<Symbol> find(std::string_view spelling) const {
            if (auto it = known.find(spelling); it != known.end()) return it->second;
            return {};
        }

        [[nodiscard]] inline std::string_view text(Symbol symbol) const { return spellings.at(symbol.index); }
        [[nodiscard]] inline std::size_t size() const noexcept { return spellings.size(); }

    private:
        std::deque<std::string> spellings;
        std::unordered_map<std::string_view, Symbol> known;
    };

    struct Argument;
    struct ImportBranch;

    struct ASTOrigin {
        SourceRange source;
        NodeID origin;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("source", source);
            visit("origin", origin);
        }
    };

    struct SpelledName {
        ASTOrigin at;
        Symbol symbol;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("symbol", symbol);
        }
    };

    struct ModulePath {
        ASTOrigin at;
        std::vector<SpelledName> segments;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("segments", segments);
            visit("errors", errors);
        }
    };

    struct Hole {
        ASTOrigin at;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
        }
    };

    struct OperatorName {
        ASTOrigin at;
        std::optional<Symbol> spelling;
        std::optional<TypeID> conversion;
        std::vector<ASTRef> errors;
        std::optional<SourceRange> spellingRange{};

        inline SourceRange nameSource() const {
            return spellingRange.value_or(at.source);
        }

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("spelling", spelling);
            visit("conversion", conversion);
            visit("errors", errors);
        }
    };

    struct ComptimeArgument {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeOrExpr> value;
        bool useDefault;
        bool expansion;
        std::vector<ASTRef> errors;
        std::optional<SpelledName> expansionLabel{};
        bool continuation = false;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("value", value);
            visit("useDefault", useDefault);
            visit("expansion", expansion);
            if (continuation) visit("continuation", continuation);
            visit("expansionLabel", expansionLabel);
            visit("errors", errors);
        }
    };

    struct ComptimeParameter {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<Symbol> category;
        std::optional<TypeID> constraint;
        bool pack;
        std::vector<TypeOrExpr> defaults;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("category", category);
            visit("constraint", constraint);
            visit("pack", pack);
            visit("defaults", defaults);
            visit("errors", errors);
        }
    };

    struct ComptimeArgumentList {
        ASTOrigin at;
        std::vector<std::variant<ComptimeArgument, ComptimeParameter>> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct ComptimeParameterList {
        ASTOrigin at;
        std::vector<ComptimeParameter> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct PathSegment {
        std::optional<SpelledName> name;
        std::optional<ComptimeArgumentList> arguments;
        std::optional<OperatorName> operation;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("arguments", arguments);
            visit("operation", operation);
        }
    };

    struct Parameter {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeID> type;
        bool receiver;
        bool transfer;
        bool mutableReceiver;
        bool pack;
        std::vector<ExprID> defaults;
        std::vector<ASTRef> errors;
        bool expansion = false;
        std::optional<SpelledName> expansionLabel{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("type", type);
            visit("receiver", receiver);
            visit("transfer", transfer);
            visit("mutableReceiver", mutableReceiver);
            visit("pack", pack);
            if (expansion) visit("expansion", expansion);
            if (expansionLabel) visit("expansionLabel", *expansionLabel);
            visit("defaults", defaults);
            visit("errors", errors);
        }
    };

    struct Parameters {
        ASTOrigin at;
        std::vector<Parameter> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct Capture {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeID> type;
        std::optional<ExprID> initializer;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("type", type);
            visit("initializer", initializer);
            visit("errors", errors);
        }
    };

    struct CaptureList {
        ASTOrigin at;
        std::vector<Capture> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct PartialVoid {
        ASTOrigin at;
        std::vector<SpelledName> path;
        std::vector<ASTRef> errors;

        inline bool namesTransferredParameter(const Parameters& parameters) const {
            if (path.empty()) return false;
            const auto root = path.front().symbol;
            for (const auto& parameter : parameters.items)
                if (parameter.transfer && parameter.name && parameter.name->symbol == root) return true;
            return false;
        }

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("path", path);
            visit("errors", errors);
        }
    };

    struct VoidContracts {
        ASTOrigin at;
        std::vector<PartialVoid> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct DeclarationCondition {
        ASTOrigin at;
        ExprID expression;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("expression", expression);
            visit("errors", errors);
        }
    };

    struct DeclarationBody {
        ASTOrigin at;
        bool positional;
        std::optional<Hole> hole;
        std::vector<DeclID> members;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("positional", positional);
            visit("hole", hole);
            visit("members", members);
            visit("errors", errors);
        }
    };
} // namespace AOO::Frontend