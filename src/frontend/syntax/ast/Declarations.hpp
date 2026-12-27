#pragma once

#include "Components.hpp"

namespace AOO::Frontend {
    enum struct Visibility { Private, Public, Exported };

    struct TopLevelVisibilityDecl {
        static inline constexpr std::string_view kind = "TopLevelVisibilityDecl";
        std::optional<Symbol> visibility;
        Symbol effectiveVisibility;
        DeclID declaration;
        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("visibility", visibility);
            visit("effectiveVisibility", effectiveVisibility);
            visit("declaration", declaration);
        }
    };

    struct ExportDecl {
        static inline constexpr std::string_view kind = "ExportDecl";
        bool cLinkage;
        DeclID declaration;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("cLinkage", cLinkage);
            visit("declaration", declaration);
        }
    };

    struct ImportDecl {
        static inline constexpr std::string_view kind = "ImportDecl";
        bool module;
        bool reexport;
        bool cImport;
        bool ownExport;
        std::vector<SpelledName> root;
        std::optional<SpelledName> alias;
        std::optional<ImportBranch> tail;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("module", module);
            visit("reexport", reexport);
            visit("cImport", cImport);
            visit("ownExport", ownExport);
            visit("root", root);
            visit("alias", alias);
            visit("tail", tail);
        }
    };

    struct FunctionDecl {
        static inline constexpr std::string_view kind = "FunctionDecl";
        TypeID result;
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> comptimeParameters;
        Parameters parameters;
        std::optional<VoidContracts> contracts;
        std::optional<DeclarationCondition> condition;
        std::optional<StmtID> body;
        // Half-open interval of expression IDs allocated while lowering the body.
        std::pair<std::size_t, std::size_t> bodyExpressions{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("result", result);
            visit("name", name);
            visit("comptimeParameters", comptimeParameters);
            visit("parameters", parameters);
            visit("contracts", contracts);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct OperatorDecl {
        static inline constexpr std::string_view kind = "OperatorDecl";
        std::optional<TypeID> result;
        OperatorName operation;
        std::optional<ComptimeParameterList> comptimeParameters;
        Parameters parameters;
        std::optional<DeclarationCondition> condition;
        std::optional<StmtID> body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("result", result);
            visit("operation", operation);
            visit("comptimeParameters", comptimeParameters);
            visit("parameters", parameters);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct VariableDecl {
        static inline constexpr std::string_view kind = "VariableDecl";
        TypeID type;
        std::vector<Declarator> declarators;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("declarators", declarators);
        }
    };

    struct FieldDecl {
        static inline constexpr std::string_view kind = "FieldDecl";
        TypeID type;
        std::vector<FieldBinding> fields;
        bool pack = false;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("fields", fields);
            if (pack) visit("pack", pack);
        }
    };

    struct FieldRequirementDecl {
        static inline constexpr std::string_view kind = "FieldRequirementDecl";
        TypeID type;
        std::optional<SpelledName> name;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("name", name);
        }
    };

    struct TypeDecl {
        static inline constexpr std::string_view kind = "TypeDecl";
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        std::optional<DeclarationCondition> condition;
        DeclarationBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("parameters", parameters);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct EnumDecl {
        static inline constexpr std::string_view kind = "EnumDecl";
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        std::optional<DeclarationCondition> condition;
        std::optional<TypeID> trait;
        std::optional<TypeID> tagType;
        EnumBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("parameters", parameters);
            visit("condition", condition);
            visit("trait", trait);
            visit("tagType", tagType);
            visit("body", body);
        }
    };

    struct TraitDecl {
        static inline constexpr std::string_view kind = "TraitDecl";
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        DeclarationBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("parameters", parameters);
            visit("body", body);
        }
    };

    struct AliasDecl {
        static inline constexpr std::string_view kind = "AliasDecl";
        bool trait;
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        TypeID target;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("trait", trait);
            visit("name", name);
            visit("parameters", parameters);
            visit("target", target);
        }
    };

    struct TraitImplementationDecl {
        static inline constexpr std::string_view kind = "TraitImplementationDecl";
        bool inlineImplementation;
        std::vector<PathSegment> trait;
        std::optional<TypeID> target;
        std::optional<DeclarationCondition> condition;
        DeclarationBody body;
        bool forwarding = false;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("inlineImplementation", inlineImplementation);
            visit("forwarding", forwarding);
            visit("trait", trait);
            visit("target", target);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct MemberDecl {
        static inline constexpr std::string_view kind = "MemberDecl";
        std::optional<Symbol> visibility;
        DeclID declaration;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("visibility", visibility);
            visit("declaration", declaration);
        }
    };

    struct VisibilityDecl {
        static inline constexpr std::string_view kind = "VisibilityDecl";
        std::optional<Symbol> visibility;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("visibility", visibility);
        }
    };

    struct DupDecl {
        static inline constexpr std::string_view kind = "DupDecl";
        std::optional<Symbol> mode;
        std::optional<DeclarationCondition> condition;
        std::optional<Symbol> visibility;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("mode", mode);
            visit("condition", condition);
            visit("visibility", visibility);
        }
    };

    struct DestructorDecl {
        static inline constexpr std::string_view kind = "DestructorDecl";
        std::optional<SpelledName> receiver;
        bool mutableReceiver;
        StmtID body;
        std::optional<Symbol> visibility;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("receiver", receiver);
            visit("mutableReceiver", mutableReceiver);
            visit("body", body);
            visit("visibility", visibility);
        }
    };
} // namespace AOO::Frontend