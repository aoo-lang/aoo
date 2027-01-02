#pragma once

#include "ExpressionLookahead.hpp"

namespace AOO::Frontend::detail {
    template<typename Derived>
    struct ExpressionParser : ExpressionLookahead {
        using ExpressionLookahead::ExpressionLookahead;

        inline void expression(bool beforeBlock = false, UnwrapPosition position = UnwrapPosition::Ordinary) {
            value(parseExpression(Assignment, {.beforeBlock = beforeBlock, .unwrapPosition = position}));
        }

        inline void unwrapLevel(Context context = {}) {
            value(parseExpression(Unwrap, context));
        }

        inline void valueIfBranch(bool beforeBlock, bool beforeDeclarationBody = false) {
            value(parseExpression(If, {.beforeBlock = beforeBlock, .beforeDeclarationBody = beforeDeclarationBody,
                .unwrapPosition = UnwrapPosition::ValueIfBranch}));
        }

        inline void inLevel(bool beforeBlock = false) {
            const auto start = mark();
            value(parseExpression(Iteration, {beforeBlock}));
            if (at("else")) unwrap(start, {.beforeBlock = beforeBlock, .unwrapPosition = UnwrapPosition::Head});
        }

        inline void pattern() {
            parseRange({true}, BitXor, false);
        }

        inline bool loopCondition(bool beforeBlock, bool declarationHead = false) {
            const auto shape = parseExpression(Assignment, {.beforeBlock = beforeBlock, .beforeLoopIn = true,
                .unwrapPosition = declarationHead ? UnwrapPosition::DeclarationHead
                    : beforeBlock ? UnwrapPosition::Head : UnwrapPosition::Ordinary});
            value(shape);
            return shape.boundedRange;
        }

        inline void declarationConditionExpression() {
            value(parseExpression(Assignment, {true, false, true}));
        }

        inline void typeExpression(bool stopAtCall = false) {
            parseType({}, stopAtCall ? TypeCall::None : TypeCall::All);
        }

        inline void conversionType() {
            parseType({}, TypeCall::ExceptLast);
        }

        inline void implementationType() {
            const ArgumentContext context(implementationArguments, ImplementationArguments::Target);
            typeExpression();
        }

        inline void traitExpression() {
            traitTerms(true);
        }

        inline void comptimeArgument() {
            const Context context{.comptime = true};
            // Use the ordinary type tree for a nested group that cannot be a
            // value. Preserve expression parsing for calls and multiplication.
            if (!inLookAhead() && at("(") && text(1) == "(" && groupedTypeContinues(afterGroup(1))) {
                const auto count = diagnosticCount();
                auto end = position();
                const bool typeOnly = lookAhead([&] {
                    const auto parsed = parseExpression(Unwrap, context);
                    end = position();
                    return parsed.canBeType && parsed.typeOnly && diagnosticCount() == count;
                });
                if (typeOnly && lookAhead([&] { return parseType(context) && position() == end && diagnosticCount() == count; })) {
                    parseType(context);
                    return;
                }
            }
            parseExpression(Unwrap, context);
        }

        inline void traitArguments() {
            const ArgumentContext context(implementationArguments, ImplementationArguments::Trait);
            comptimeArgs();
        }

        inline void comptimeArgs() {
            auto nesting = nest();
            expect("<");
            if (!hasGreater()) {
                list([this] { comptimeItem(); }, [this] { return hasGreater(); });
            }
            if (!takeGreater()) required(">", "Expected a closing `>`.");
            nesting.finish(CSTKind::ComptimeArguments);
        }

        inline void initializer() {
            const bool named = at("{");
            auto nesting = nest();
            initializerItems(named);
            nesting.finish(initializerKind(named));
        }

        inline bool takeHole() {
            if (!at("...")) return false;
            const auto start = mark();
            error("parse.hole", "A hole must be filled before compilation.");
            bump();
            finish(start, CSTKind::Hole);
            return true;
        }

    protected:
        inline bool expansionStatement(Mark start) {
            if (!at("...") || foldStart()) return false;
            listExpansion(start, {}, true, CSTKind::ExpansionStmt);
            return true;
        }

    private:
        enum struct TypeCall { All, None, ExceptLast };

        struct Shape {
            bool canBeType = false;
            bool typeOnly = false;
            bool range = false;
            bool boundedRange = false;
            bool valuePathBase = false;
            bool literal = false;
            bool missing = false;
        };

        struct TypePathProbe {
            std::optional<Cursor> colon;
            bool allowCalls;
            std::size_t diagnostics;
        };

        enum struct ImplementationArguments { None, Trait, Target };
        ImplementationArguments implementationArguments = ImplementationArguments::None;
        struct ArgumentContext {
            ImplementationArguments& arguments;
            ImplementationArguments saved;
            inline ArgumentContext(ImplementationArguments& arguments, ImplementationArguments next) :
                arguments(arguments), saved(std::exchange(arguments, next))
            {}
            inline ~ArgumentContext() { arguments = saved; }
        };

        std::size_t expansionDepth = 0;
        struct ExpansionPattern {
            std::size_t& depth;
            explicit inline ExpansionPattern(std::size_t& depth) : depth(depth) { ++depth; }
            inline ~ExpansionPattern() { --depth; }
        };

        inline Derived& derived() { return static_cast<Derived&>(*this); }

        inline void namedComptime(Context context, bool forced) {
            if (!at("<")) return;
            if (forced) {
                if (!adjacent()) error("parse.comptime-adjacency", "Comptime arguments must directly follow a name.");
                comptimeArgs();
            } else if (valueComptimeArgs(context)) {
                comptimeArgs();
            }
        }

        inline void pathPart(Context context, bool forced) {
            bump();
            if (!adjacent()) error("parse.path-adjacency", "The path separator `:` must directly precede a name.");
            if (!forced && eat("op")) {
                operatorReference();
            } else {
                name(true);
            }
            namedComptime(context, forced);
        }

        inline void operatorReference() {
            const auto start = mark();
            if (oneOf(text(), {"if", "+", "-", "*", "/", "%", "++", "--", "<<", ">>", "|", "&", "^", "!", "==", "<", ">", ".."})) {
                bumpOperatorSymbol();
            } else if (at("..=")) {
                error("parse.operator-name", "The end operator is written `op..`.");
                bump();
            } else if (eat("in")) {
                if (adjacent()) eat("!");
            } else if (eat("[")) {
                eat("..");
                expect("]");
                if (adjacent()) eat("!");
            } else {
                conversionType();
            }
            finish(start, CSTKind::OperatorName);
        }

        inline bool beginsImplementationParameter() {
            if (oneOf(text(), {"type", "trait", "enum"}) && text(1) != "(") return true;
            if (!typeStart()) return false;
            // A parameter's kind is a trait expression. This lookahead need not
            // look for new parameter declarations within its own type arguments.
            const ArgumentContext context(implementationArguments, ImplementationArguments::None);
            return lookAhead([&] {
                const auto count = diagnosticCount();
                traitExpression();
                if (at("...") && adjacent()) bump();
                return diagnosticCount() == count && kind() == TokenKind::Identifier;
            });
        }

        inline bool foldStart() const {
            return at("...") && (foldOperator(text(1)) || precedence(text(1)) != None);
        }

        inline void selectedElement(Mark start) {
            auto selection = nest(start);
            if (!adjacent()) error("parse.pack-selection-adjacency", "An expansion label must touch the pack it selects.");
            bump();
            while (kind() == TokenKind::Label && adjacent()) {
                error("parse.pack-selection-repeat", "A pack occurrence can have only one selection label.");
                const auto bad = mark();
                bump();
                finish(bad, CSTKind::Error);
            }
            selection.finish(CSTKind::PackSelection);
        }

        inline void oldExpansion() {
            if (!at("...")) return;
            const auto bad = mark();
            error("parse.pack-expansion-prefix", "A list expansion starts with `...`. Write `...pack` or `...(pattern)`.");
            bump();
            finish(bad, CSTKind::Error);
        }

        inline void listExpansion(Mark start, Context context, bool positional, CSTKind item = CSTKind::PackExpansion, bool fields = false) {
            const bool statement = item == CSTKind::ExpansionStmt;
            const auto pattern = kind(1) == TokenKind::Label ? 2u : 1u;
            if (!positional && !(fields && text(pattern) == "(" && text(pattern + 1) == "." && text(pattern + 2) == "("))
                error("parse.pack-expansion-position", "A list expansion must occupy a positional item.");
            bump();
            if (!adjacent()) error("parse.pack-expansion-adjacency", "The pattern must touch `...`.");
            const bool labeled = kind() == TokenKind::Label;
            if (labeled) {
                bump();
                if (!adjacent())
                    error("parse.pack-expansion-adjacency", "The opening parenthesis must touch the expansion label.");
            }
            const bool nested = expansionDepth != 0;
            {
                const ExpansionPattern mode(expansionDepth);
                if (eat("(")) {
                    if (fields && at(".") && text(1) == "(") initializerItem(true);
                    else {
                        const auto pattern = parseExpression(statement || context.comptime ? Assignment : Unwrap, {});
                        if (!context.comptime) value(pattern);
                    }
                    expect(")");
                } else {
                    if (labeled || nested || oneOf(text(), {"+", "-", "!", "*", "&", "dup", "~"}))
                        error("parse.pack-expansion-pattern", "Write `...(pattern)` for a nested, labeled or unary expansion.");
                    if (oneOf(text(), {"+", "-", "!", "*", "&", "dup", "~"})) prefix(context);
                    else postfix(context);
                }
            }
            if (statement) {
                if (!at(";") && !boundary() && !lineBreakBefore() && precedence(text()) != None) {
                    error("parse.pack-expansion-statement", assignmentOperator(text())
                        ? "An assignment pattern needs parentheses."
                        : "An expansion statement has no result. Enclose the whole pattern in parentheses.");
                    recoverExpansionItem(context);
                    eat(";");
                } else {
                    expect(";");
                }
            } else if (!boundary() && !(context.comptime && hasGreater())) {
                error("parse.pack-expansion-item", "The pattern ends here. A list expansion occupies one entire positional item.");
                recoverExpansionItem(context);
            }
            finish(start, item);
        }

        inline void recoverExpansionItem(Context context) {
            const auto bad = mark();
            while (!boundary() && !(context.comptime && hasGreater())) {
                if (oneOf(text(), {"(", "[", "{"})) {
                    const auto after = afterGroup(0);
                    if (!after) return;
                    for (std::size_t i = 0; i < after; ++i) bump();
                } else bump();
            }
            finish(bad, CSTKind::Error);
        }

        inline Shape fold(Context context, bool trait) {
            auto node = nest();
            bump();
            if (!adjacent()) error("parse.fold-adjacency", "The fold operator must touch `...`.");
            const auto op = text();
            if (!foldOperator(op) || (trait && !oneOf(op, {"&", "|"})))
                error("parse.fold-operator", trait ? "A trait fold uses `|` or `&`." : "This operator cannot be folded.");
            if (!boundary() && !at("(")) bump();
            if (kind() == TokenKind::Label) {
                if (!adjacent()) error("parse.fold-adjacency", "A fold label must touch the operator.");
                bump();
            }
            if (!adjacent() && at("(")) error("parse.fold-adjacency", "The opening parenthesis must touch the fold operator or label.");
            if (eat("(")) {
                const ExpansionPattern mode(expansionDepth);
                if (trait) traitTerms(true);
                else unwrapLevel();
                expect(")");
            } else {
                error("parse.fold-pattern", "A fold needs parentheses. For a unary pattern, write `...(op pack)`.");
                if (operandStart(context) && !at("...")) postfix(context);
            }
            node.finish(trait ? CSTKind::TraitFoldExpansion : CSTKind::FoldExpansion);
            return {context.comptime && oneOf(op, {"|", "&"}), false};
        }

        // Keep the misspelled separator in the tree for SyntaxChecks. This
        // also lets speculative parses recognize the surrounding call.
        inline bool namedArgumentPrefix() {
            if (kind() != TokenKind::Identifier || !oneOf(text(1), {":=", "="})) return false;
            bump();
            bump();
            return true;
        }

        inline void comptimeItem() {
            const auto start = mark();
            if (implementationArguments != ImplementationArguments::None && beginsImplementationParameter()) {
                if (implementationArguments == ImplementationArguments::Target && lookAhead([&] {
                    const ArgumentContext ordinary(implementationArguments, ImplementationArguments::None);
                    derived().comptimeParameter();
                    return (adjacent() && oneOf(text(), {"*", "!", "?", "[", "(", ":"})) || oneOf(text(), {"~>", "..", "..="});
                })) {
                    typeExpression();
                    finish(start, CSTKind::ComptimeArgument);
                    return;
                }
                if (implementationArguments == ImplementationArguments::Trait) {
                    error("parse.trait-argument-parameter", "Declare the parameter on the implemented type and use it here.");
                }
                const ArgumentContext ordinary(implementationArguments, ImplementationArguments::None);
                derived().comptimeParameter();
                return;
            }
            const bool named = namedArgumentPrefix();
            if (at("...") && !foldStart()) return listExpansion(start, {false, true}, !named);
            if (!eat("auto")) comptimeArgument();
            oldExpansion();
            finish(start, named ? CSTKind::NamedComptimeArgument : CSTKind::ComptimeArgument);
            while (named && at(";")) {
                const auto next = mark();
                bump();
                if (at("...") && !foldStart()) return listExpansion(next, {false, true}, false);
                if (!eat("auto")) comptimeArgument();
                finish(next, CSTKind::ComptimeArgument);
            }
        }

        inline void callableParameters() {
            const auto start = mark();
            if (expect("(") && !at(")")) {
                list(
                    [this] {
                        const auto param = mark();
                        const bool expansion = eat("...");
                        if (expansion && !adjacent()) error("parse.pack-expansion-adjacency", "The pattern must touch `...`.");
                        if (expansion && kind() == TokenKind::Label) {
                            bump();
                            if (!adjacent()) error("parse.pack-expansion-adjacency", "The opening parenthesis must touch the expansion label.");
                        }
                        const bool grouped = expansion && eat("(");
                        if (expansion) {
                            const ExpansionPattern mode(expansionDepth);
                            if (!grouped && at("~")) error("parse.pack-expansion-pattern", "Write `...(pattern)` for a unary expansion.");
                            directPrefix("~");
                            typeExpression();
                        } else {
                            directPrefix("~");
                            typeExpression();
                        }
                        if (grouped) expect(")");
                        finish(param, CSTKind::CallableParameter);
                    },
                    [this] { return at(")"); }
                );
            }
            expect(")");
            finish(start, CSTKind::CallableParameters);
        }

        inline void directPrefix(std::string_view token) {
            if (eat(token) && !adjacent()) {
                error("parse.prefix-adjacency", "This prefix must directly precede its operand.");
            }
        }

        inline bool parseType(Context context, TypeCall calls = TypeCall::All, bool cast = false) {
            const auto start = mark();
            if (oneOf(text(), {"..", "..="})) {
                auto nesting = nest(start);
                missing("start type");
                bump();
                if (typeStart()) postfixType(context, calls, cast);
                else missing("end type");
                nesting.finish(CSTKind::RangeType);
                return true;
            }
            if (!postfixType(context, calls, cast)) return false;
            if (at("~>") || (!cast && oneOf(text(), {"..", "..="}))) {
                auto nesting = nest(start);
                const auto op = text();
                bump();
                if (op == "~>" || (typeStart() && !(kind() == TokenKind::Identifier && oneOf(text(1), {"=", ":="})))) {
                    postfixType(context, calls, cast);
                }
                else missing("end type");
                nesting.finish(op == "~>" ? CSTKind::IteratorType : CSTKind::RangeType);
                if (oneOf(text(), {"~>", "..", "..="}) && !cast) {
                    error("parse.chained-type", "Group iterator and range types before combining them.");
                }
            }
            return true;
        }

        inline bool laterCallableParameters(std::size_t position) const {
            for (; kind(position) != TokenKind::End; ++position) {
                const auto token = text(position);
                if (token == "(") return true;
                if (!adjacent(position)) return false;
                if (oneOf(token, {"*", "!", "?"})) continue;
                if (token == "[") {
                    const auto after = afterGroup(position);
                    if (after == 0) return false;
                    position = after - 1;
                } else {
                    return false;
                }
            }
            return false;
        }

        inline std::optional<Cursor> valuePathColon(Context context, TypeCall calls) {
            const auto token = text();
            if (!operandStart(context) || oneOf(token, {"[", "^", "auto", "type", "void", "{", "if", "match"})) return {};
            const auto after = token == "(" ? afterGroup(0) : 1;
            if (after == 0 || !oneOf(text(after), {"(", "[", "<", ":", ".", "->"})) return {};
            TypePathProbe probe{{}, calls != TypeCall::None, diagnosticCount()};
            lookAhead([&] {
                postfix(context, {}, &probe);
                return probe.colon.has_value();
            });
            return probe.colon;
        }

        inline bool postfixType(Context context, TypeCall calls, bool cast) {
            const auto start = mark();
            if (kind() == TokenKind::CompilerIdentifier) {
                const auto path = compilerPath();
                if (!compilerType(path)) {
                    invalidCompilerPath(path, false);
                    return true;
                }
            }
            const Context pathContext{.beforeBlock = true, .comptime = context.comptime, .beforeDeclarationBody = true};
            if (implementationArguments == ImplementationArguments::Target && beginsImplementationParameter()) {
                const ArgumentContext ordinary(implementationArguments, ImplementationArguments::None);
                derived().comptimeParameter();
                finish(start, CSTKind::ImplementationParameterType);
            } else if (const auto colon = valuePathColon(pathContext, calls)) {
                postfix(pathContext, colon);
            } else if (kind() == TokenKind::Identifier || kind() == TokenKind::CompilerIdentifier || at("\"C\"") || moduleRoot()) {
                bump();
                namedComptime(context, !cast);
                finish(start, CSTKind::NamedType);
            } else if (oneOf(text(), {"auto", "void", "^"})) {
                bump();
                finish(start, CSTKind::BuiltinType);
            } else if (at("type")) {
                auto nesting = nest(start);
                bump();
                expect("(");
                expression();
                expect(")");
                nesting.finish(CSTKind::TypeOf);
            } else if (at("(")) {
                auto nesting = nest(start);
                bump();
                traitTerms(true);
                expect(")");
                nesting.finish(CSTKind::GroupedType);
            } else if (at("[")) {
                auto nesting = nest(start);
                bump();
                if (!at("]")) list([this] {
                    if (at("...") && !foldStart()) {
                        const auto start = mark();
                        error("parse.callable-capture-expansion", "Closure type captures cannot expand a pack.");
                        listExpansion(start, {}, true, CSTKind::Error);
                    } else typeExpression();
                }, [this] { return at("]"); });
                expect("]");
                parseType({}, TypeCall::None);
                if (at("(") && !adjacent()) {
                    error("parse.callable-adjacency", "A closure type's parameter list must directly follow its return type.");
                }
                callableParameters();
                nesting.finish(CSTKind::ClosureType);
            } else {
                required("type", "Expected a type expression.");
                if (!boundary() && !hasGreater() && !at("{") && !at("=")) {
                    const auto bad = mark();
                    bump();
                    finish(bad, CSTKind::Error);
                }
                return false;
            }

            while (adjacent() || (expansionDepth && kind() == TokenKind::Label)) {
                if (kind() == TokenKind::Label && (expansionDepth || text(1) != ":")) {
                    selectedElement(start);
                } else if (oneOf(text(), {"*", "?", "!"})) {
                    auto nesting = nest(start);
                    const auto op = text();
                    bump();
                    nesting.finish(op == "*" ? CSTKind::PointerType : op == "?" ? CSTKind::NullableType : CSTKind::MutableType);
                } else if (at("[")) {
                    auto nesting = nest(start);
                    bump();
                    const bool slice = at("]");
                    if (!slice && !eat("auto")) {
                        if (implementationArguments == ImplementationArguments::Target && beginsImplementationParameter()) {
                            const ArgumentContext ordinary(implementationArguments, ImplementationArguments::None);
                            derived().comptimeParameter();
                        }
                        else expression();
                    }
                    expect("]");
                    nesting.finish(slice ? CSTKind::SliceType : CSTKind::ArrayType);
                } else if (at("(") && calls != TypeCall::None) {
                    if (calls == TypeCall::ExceptLast) {
                        const auto after = afterGroup(0);
                        if (after == 0 || !laterCallableParameters(after)) break;
                    }
                    auto nesting = nest(start);
                    callableParameters();
                    nesting.finish(CSTKind::FunctionType);
                } else if (at(":")) {
                    auto nesting = nest(start);
                    pathPart(context, !cast);
                    nesting.finish(CSTKind::QualifiedType);
                } else {
                    break;
                }
            }
            return true;
        }

        inline bool groupedTypeContinues(std::size_t after) const {
            if (!after) return false;
            const auto next = text(after);
            const bool suffix = adjacent(after) && oneOf(next, {"*", "?", "!", "[", "(", ":", ".", "->"});
            const bool selection = kind(after) == TokenKind::Label && (expansionDepth || (adjacent(after) && text(after + 1) != ":"));
            return suffix || selection || oneOf(next, {"~>", "..", "..="});
        }

        inline void traitAtom() {
            if (at("(") && !groupedTypeContinues(afterGroup(0))) {
                auto nesting = nest();
                bump();
                traitTerms(true);
                expect(")");
                nesting.finish(CSTKind::GroupedTrait);
            } else if (at("...")) {
                fold({}, true);
            } else {
                typeExpression();
            }
        }

        inline void traitTerms(bool allowUnion) {
            const auto start = mark();
            traitAtom();
            while (at("&") || (allowUnion && at("|"))) {
                auto nesting = nest(start);
                const auto op = text();
                bump();
                if (at("...") && !foldStart()) {
                    const auto bad = mark();
                    error("parse.pack-fold-prefix", "Write `...|(pack)` or `...&(pack)` for a trait fold.");
                    bump();
                    finish(bad, CSTKind::Error);
                    nesting.finish(CSTKind::Error);
                } else {
                    if (op == "|") traitTerms(false);
                    else traitAtom();
                    nesting.finish(op == "|" ? CSTKind::TraitUnion : CSTKind::TraitIntersection);
                }
            }
        }

        inline void value(Shape shape) {
            if (shape.typeOnly) {
                error("parse.type-as-value", "A type expression requires a type-bearing context.");
            }
        }

        inline Shape parseRange(Context context, Precedence operandLevel, bool requiredRange) {
            const auto start = mark();
            Shape left{};
            const bool hasLeft = !oneOf(text(), {"..", "..="});
            if (hasLeft) left = parseExpression(operandLevel, context);
            if (!oneOf(text(), {"..", "..="})) {
                if (requiredRange) required("..", "Expected a bounded range.");
                return left;
            }

            auto nesting = nest(start);
            bump();
            Shape right{};
            const bool hasRight = operandStart(context) && !(context.comptime && hasGreater());
            if (hasRight) right = parseExpression(operandLevel, context);
            nesting.finish(CSTKind::RangeExpression);
            if (oneOf(text(), {"..", "..="})) {
                error("parse.chained-operator", "Range operators cannot be chained without grouping.");
            }
            return {(!hasLeft || left.canBeType) && (!hasRight || right.canBeType), left.typeOnly || right.typeOnly, true, hasLeft && hasRight};
        }

        inline Shape parseExpression(Precedence minimum, Context context) {
            const auto start = mark();
            if (minimum <= Unwrap) {
                const auto left = parseExpression(If, context);
                if (context.unwrapPosition != UnwrapPosition::ValueIfBranch && !left.missing && at("else") && text(1) != ":") {
                    value(left);
                    unwrap(start, context);
                    return {};
                }
                return minimum == Assignment ? continueExpression(start, left, minimum, context) : left;
            }
            if (minimum <= If && (at("if") || labelTarget() == "if")) {
                parseValueIf(context);
                return {};
            }
            if (minimum <= Iteration && at("in")) {
                {
                    auto nesting = nest(start);
                    bump();
                    value(parseExpression(Iteration, context));
                    nesting.finish(CSTKind::IterationExpression);
                }
                return {};
            }
            if (minimum <= Range) return parseRange(context, LogicalOr, false);
            auto left = prefix(context);
            if (at("~>") && left.canBeType) {
                auto nesting = nest(start);
                bump();
                postfixType(context, TypeCall::All, true);
                nesting.finish(CSTKind::IteratorType);
                left = {true, true};
                if (at("~>")) error("parse.chained-type", "Group iterator types before combining them.");
            }
            return continueExpression(start, left, minimum, context);
        }

        inline void unwrap(Mark start, Context context) {
            auto nesting = nest(start);
            const bool head = context.unwrapPosition == UnwrapPosition::Head || context.unwrapPosition == UnwrapPosition::DeclarationHead;
            if (context.unwrapPosition == UnwrapPosition::Unbraced) {
                error("parse.unbraced-unwrap", "An unwrapping expression in this body needs brackets.",
                    "Wrap the statement in `{ ... }` or put the unwrapping expression in parentheses.");
            } else if (context.unwrapPosition == UnwrapPosition::Head) {
                error("parse.unwrap-head", "An unwrapping expression in this head needs parentheses.",
                    "Write the unwrapped value in parentheses, because `{` after `else` begins a handler.");
            } else if (context.unwrapPosition == UnwrapPosition::DeclarationHead) {
                error("parse.unwrap-declaration-head", "A declaration head cannot have an `else` handler in its initializer.",
                    "Write the failure path as the statement's `else` branch.");
            }
            context.unwrapPosition = UnwrapPosition::Ordinary;
            const auto end = [&] {
                return boundary() || at(":") || (context.beforeBlock && at("{")) || (context.comptime && hasGreater());
            };
            expect("else");
            const auto handler = mark();
            bool delimited = false;
            if (at("match") && text(1) == "{") {
                bump();
                derived().matchBody();
                delimited = true;
            } else if (eat("return")) {
                if (!eat("auto") && !end()) unwrapLevel(context);
            } else if (eat("break")) {
                if (kind() == TokenKind::Label) bump();
                if (!end()) unwrapLevel(context);
            } else if (eat("continue")) {
                if (kind() == TokenKind::Label) bump();
            } else if (at("{")) {
                const auto after = head && context.beforeBlock ? afterGroup(0) : 0;
                if (head && context.beforeBlock && (!after || !oneOf(text(after), {"{", ";", ","}))) {
                    // Recover with the only available block as the statement body.
                    missing("handler");
                } else if (kind(1) == TokenKind::Identifier && oneOf(text(2), {"=", ",", "}"}) && lookAhead([&] {
                    const auto count = diagnosticCount();
                    initializer();
                    return diagnosticCount() == count;
                })) {
                    error("parse.unwrap-initializer", "After `else`, `{` starts a block.", "To use a field initializer as the fallback, write its type name before `{`.");
                    initializer();
                } else {
                    derived().block();
                    delimited = true;
                }
            } else unwrapLevel(context);
            finish(handler, CSTKind::UnwrapHandler);
            nesting.finish(CSTKind::UnwrapExpression);

            if (delimited && precedence(text()) != None && !(context.comptime && hasGreater())) {
                error("parse.unwrap-operator", "A block or match handler ends the unwrapping expression.",
                    "Put the unwrapping expression in parentheses before applying an operator.");
                if (precedence(text()) == Range) {
                    const auto bad = mark();
                    value(parseExpression(If, context));
                    finish(bad, CSTKind::Error);
                } else continueExpression(start, {}, Assignment, context);
            }
        }

        inline Shape continueExpression(Mark start, Shape left, Precedence minimum, Context context) {
            auto last = None;
            for (;;) {
                const auto op = text();
                const auto level = precedence(op);
                if (level < minimum || level == Range || (context.beforeLoopIn && op == "in")) return left;
                if (op == "*" && (adjacent() || adjacent(1))) {
                    if (adjacent()) return left;
                    auto nesting = nest(start);
                    error("parse.star-placement", "For dereferencing, `*` needs an operand position. For multiplication, `*` needs trivia on both sides.");
                    prefix(context);
                    nesting.finish(CSTKind::Error);
                    left = {};
                    continue;
                }
                if (
                    context.comptime
                    && (
                        level == Assignment
                        || level == Equality
                        || level == Relational
                        || level == LogicalAnd
                        || level == LogicalOr
                        || hasGreater()
                    )
                ) return left;
                if (last == level && (level == Relational || level == Equality || level == Assignment)) {
                    error("parse.chained-operator", "This operator cannot be chained without grouping.");
                }
                last = level;
                auto nesting = nest(start);
                bump();
                if (level == Cast) {
                    value(left);
                    parseType(context, TypeCall::All, true);
                    nesting.finish(CSTKind::ConversionExpression);
                    left = {};
                    continue;
                }
                if ((op == "|" || op == "&") && at("...") && !foldStart()) {
                    error("parse.pack-fold-prefix", "Write `...|(pack)` or `...&(pack)` for a fold.");
                    bump();
                    nesting.finish(CSTKind::Error);
                    left = {};
                    continue;
                }
                const auto right = parseExpression(level == Assignment ? Unwrap : static_cast<Precedence>(std::to_underlying(level) + 1), context);
                const bool missing = left.missing || right.missing;
                if (op == "in" || level == Equality) {
                    nesting.finish(op == "in" ? CSTKind::TraitQueryExpression : CSTKind::ComparisonExpression);
                    left = {.missing = missing};
                } else if ((op == "|" || op == "&") && left.canBeType && right.canBeType) {
                    nesting.finish(CSTKind::BinaryExpression);
                    left = {.canBeType = true, .typeOnly = left.typeOnly || right.typeOnly, .missing = missing};
                } else {
                    value(left);
                    value(right);
                    nesting.finish(
                        level == Assignment ?
                            CSTKind::AssignmentExpression
                            : level == Relational ?
                                CSTKind::ComparisonExpression
                                : CSTKind::BinaryExpression
                    );
                    left = {.missing = missing};
                }
            }
        }

        inline Shape prefix(Context context) {
            if (!oneOf(text(), {"+", "-", "!", "*", "&", "dup", "~"})) return postfix(context);
            auto nesting = nest();
            if (at("~")) directPrefix("~");
            else bump();
            const auto operand = prefix(context);
            value(operand);
            nesting.finish(CSTKind::PrefixExpression);
            return {.missing = operand.missing};
        }

    protected:
        bool forInitializerSpacing = false;

    private:
        inline bool spacedCall(Shape left, Context context, const TypePathProbe* probe) const {
            if (probe || (inLookAhead() && !forInitializerSpacing) || lineBreakBefore() || left.literal || left.typeOnly)
                return false;
            if (context.beforeBlock && !forInitializerSpacing) {
                const auto after = afterGroup(0);
                return after && text(after) == "{";
            }
            return true;
        }

        inline bool spacedIndex(Shape left, Context context, const TypePathProbe* probe) const {
            if (context.beforeDeclarationBody || probe || inLookAhead() || lineBreakBefore()) return false;
            if (!left.canBeType) return true;
            // An omitted bound is only valid in a slice, never in a positional list.
            const auto after = afterGroup(0);
            return after > 2 && (oneOf(text(1), {"..", "..="}) || text(after - 2) == "..");
        }

        inline Shape postfix(Context context, std::optional<Cursor> end = {}, TypePathProbe* probe = nullptr) {
            const auto start = mark();
            auto role = CompilerArguments::None;
            if (kind() == TokenKind::CompilerIdentifier && text(1) == "(")
                if (const auto directive = compilerPath(); directive.definition && directive.end == 1)
                    role = directive.definition->arguments;
            auto left = primary(context);
            left.valuePathBase |= !left.canBeType;
            while (!eof() && (!end || position() != *end)) {
                if (left.missing && !adjacent() && oneOf(text(), {"(", "[", "++", "--", "??", "!"})) return left;
                if (probe && at(":") && adjacent() && left.valuePathBase && diagnosticCount() == probe->diagnostics)
                    probe->colon = position();
                if (kind() == TokenKind::Label && (expansionDepth || (adjacent() && text(1) != ":"))) {
                    selectedElement(start);
                } else if (at("(") && (adjacent() || spacedCall(left, context, probe))) {
                    if (probe && !probe->allowCalls) return left;
                    if (!adjacent()) postfixSpacing();
                    auto nesting = nest(start);
                    const auto arguments = callArguments(std::exchange(role, CompilerArguments::None));
                    if (!left.canBeType) value(arguments);
                    left = {left.canBeType && arguments.canBeType, left.canBeType && (left.typeOnly || arguments.typeOnly),
                        false, false, true};
                    nesting.finish(CSTKind::CallExpression);
                } else if (at("[") && (adjacent() || spacedIndex(left, context, probe))) {
                    if (!adjacent()) postfixSpacing();
                    auto nesting = nest(start);
                    bump();
                    const bool typeConstruct = at("]") || at("auto");
                    bool slice = false;
                    if (typeConstruct) {
                        if (!left.canBeType) {
                            error("parse.expected-type", "An array or slice type requires a type expression.");
                        }
                        eat("auto");
                    } else {
                        const auto argument = parseExpression(Assignment, {});
                        value(argument);
                        slice = argument.range;
                    }
                    expect("]");
                    left = {left.canBeType && !slice, left.typeOnly || typeConstruct, false, false, !typeConstruct};
                    nesting.finish(typeConstruct ? CSTKind::ArrayOrSliceType : slice ? CSTKind::SliceExpression : CSTKind::IndexExpression);
                } else if (oneOf(text(), {".", "->"})) {
                    auto nesting = nest(start);
                    bump();
                    if (eat("(")) {
                        expression();
                        expect(")");
                    } else {
                        name();
                        namedComptime(context, false);
                    }
                    nesting.finish(CSTKind::MemberExpression);
                    left = {.valuePathBase = true};
                } else if (
                    at(":")
                    && adjacent()
                    && (
                        kind(1) == TokenKind::Identifier
                        || oneOf(text(1), {"type", "trait", "enum", "module", "op"})
                    )
                ) {
                    auto nesting = nest(start);
                    pathPart(context, false);
                    nesting.finish(CSTKind::PathExpression);
                    left = {true, false};
                } else if ((adjacent() && oneOf(text(), {"!", "??", "++", "--", "*", "?"}))
                    || (!probe && !inLookAhead() && !lineBreakBefore()
                        && (oneOf(text(), {"??", "++", "--"}) || (at("!") && oneOf(text(1), {")", "]", ",", ";"}))))) {
                    if (!adjacent()) postfixSpacing();
                    auto nesting = nest(start);
                    const auto op = text();
                    if (op == "*" || op == "?") {
                        if (!left.canBeType) {
                            error("parse.expected-type", "This postfix type constructor requires a type expression.");
                        }
                        left = {left.canBeType, true};
                    } else if (op != "!") {
                        value(left);
                        left = {};
                    }
                    bump();
                    nesting.finish(op == "*" ? CSTKind::PointerType : op == "?" ? CSTKind::NullableType : CSTKind::PostfixExpression);
                } else if (
                    left.canBeType
                    && ((!context.beforeBlock && at("{")) || (!context.beforeDeclarationBody && at("[") && !adjacent()))
                ) {
                    auto nesting = nest(start);
                    const auto list = mark();
                    const bool named = at("{");
                    initializerItems(named);
                    finish(list, initializerKind(named));
                    nesting.finish(CSTKind::ConstructionExpression);
                    left = {};
                } else {
                    return left;
                }
            }
            return left;
        }

        inline Shape primary(Context context) {
            const auto start = mark();
            const auto category = kind();
            if (at("...")) {
                if (foldStart()) return fold(context, false);
                error("parse.pack-expansion-position", "An expansion must occupy a positional list item or a statement.",
                    "Write `{ ...pattern; }` for an expansion in a function body.");
                listExpansion(start, context, true, CSTKind::Error);
                return {};
            }
            if (category == TokenKind::Identifier || category == TokenKind::CompilerIdentifier || (at("\"C\"") && text(1) == ":") || moduleRoot()) {
                const bool type = category != TokenKind::CompilerIdentifier;
                if (!type) {
                    const auto path = compilerPath();
                    if (!path.definition) {
                        consumeCompilerPath(path);
                        finish(start, CSTKind::NameExpression);
                        if (path.modifierPath && path.origin == CompilerIdentifierOrigin::Foreign
                            && ((at("(") && adjacent()) || recoveredCompilerArguments())) {
                            const auto arguments = mark();
                            consumeCompilerArguments();
                            finish(arguments, CSTKind::Arguments);
                            finish(start, CSTKind::CallExpression);
                        }
                        return {};
                    }
                }
                const bool literal = at("true") || at("false");
                bump();
                namedComptime(context, false);
                finish(start, CSTKind::NameExpression);
                return {.canBeType = type, .literal = literal};
            }
            if (
                category == TokenKind::String
                || category == TokenKind::Character
                || category == TokenKind::Integer
                || category == TokenKind::Float
                || oneOf(text(), {"void", "self"})
            ) {
                const bool type = at("void");
                const bool literal = !at("self");
                bump();
                finish(start, CSTKind::LiteralExpression);
                return {.canBeType = type, .literal = literal};
            }
            if (at("^")) {
                postfixType(context, TypeCall::All, true);
                return {true, true};
            }
            if (at("type")) {
                auto nesting = nest(start);
                bump();
                expect("(");
                expression();
                expect(")");
                nesting.finish(CSTKind::TypeOf);
                return {true, true};
            }
            if (at("(")) {
                auto nesting = nest(start);
                bump();
                const auto inner = parseExpression(Assignment, {});
                expect(")");
                nesting.finish(CSTKind::GroupedExpression);
                return inner;
            }
            if (at("[") || (at("{") && !context.beforeBlock)) {
                if (at("[") && lambdaOrClosure(context)) {
                    return parseLambdaOrClosure(context);
                }
                initializer();
                return {};
            }
            if (at("match") || labelTarget() == "match") {
                auto nesting = nest(start);
                label();
                expect("match");
                expression(true, UnwrapPosition::Head);
                derived().matchBody();
                nesting.finish(CSTKind::MatchExpression);
                return {};
            }
            if (category == TokenKind::FormatStart) {
                error("parse.formatted-value", "A formatted string is only allowed as a call argument.");
                formatArgument();
                return {};
            }
            required("expression", "Expected an expression.");
            if (!boundary() && !(context.comptime && hasGreater()) && !(context.beforeBlock && at("{"))) {
                const auto bad = mark();
                bump();
                finish(bad, CSTKind::Error);
            }
            return {.missing = true};
        }

        inline void parseValueIf(Context context) {
            auto nesting = nest();
            label();
            expect("if");
            const bool parenthesized = eat("(");
            derived().ifHead(parenthesized);
            if (parenthesized) {
                expect(")");
                if (at("{")) derived().branchBlock();
                else valueIfBranch(context.beforeBlock);
            } else {
                derived().branchBlock();
            }
            if (expect("else")) {
                if (at("{")) derived().branchBlock();
                // Only the final branch can run into a positional declaration body.
                else valueIfBranch(context.beforeBlock, context.beforeDeclarationBody);
            }
            nesting.finish(CSTKind::IfExpression);
        }

        inline bool lambdaOrClosure(Context context) const {
            const auto after = afterGroup(0);
            if (after == 0 || !typeStart(after)) return false;
            // An adjacent bracket can instead index a complete initializer;
            // in that ambiguous case a type-looking return must lead to parameters.
            if (text(after) == "[" && adjacent(after)) {
                const auto afterReturnList = afterGroup(after);
                return afterReturnList != 0 && typeStart(afterReturnList);
            }
            return !(context.comptime && hasGreater());
        }

        inline Shape parseLambdaOrClosure(Context context) {
            const auto saved = checkpoint();
            const auto prior = diagnosticCount();
            try {
                parseType({}, TypeCall::All, true);
                if (diagnosticCount() == prior && !oneOf(text(), {"{", "=>"})) return {true, true};
            } catch (const NestingDepth&) {
                // The bracketed list may be lambda captures rather than types.
            }
            restore(saved);
            auto nesting = nest();
            const auto captures = mark();
            expect("[");
            list([this] { capture(); }, [this] { return at("]"); }, ModifierSite::ParameterOrCapture);
            expect("]");
            finish(captures, CSTKind::CaptureList);
            parseType({}, TypeCall::None);
            derived().parameters();
            if (eat("=>")) expression(context.beforeBlock, context.unwrapPosition);
            else if (at("{")) derived().block();
            else required("lambda body", "Expected a block or expression body for the lambda.");
            nesting.finish(CSTKind::LambdaExpression);
            return {};
        }

        inline void capture() {
            const auto start = mark();
            if ((kind() == TokenKind::Identifier || kind() == TokenKind::Keyword) && oneOf(text(1), {",", "]"})) {
                derived().declarationName();
            } else {
                typeExpression();
                derived().declarationName();
                expect("=");
                unwrapLevel();
            }
            finish(start, CSTKind::Capture);
        }

        inline Shape callArguments(CompilerArguments role) {
            const auto start = mark();
            bool canBeType = true;
            bool typeOnly = false;
            bool first = true;
            expect("(");
            if (!at(")")) {
                list(
                    [this, role, &first, &canBeType, &typeOnly] {
                        const bool condition = std::exchange(first, false);
                        const bool message = role == CompilerArguments::Message
                            || (role == CompilerArguments::ConditionAndMessage && !condition);
                        const auto argument = mark();
                        if (kind() == TokenKind::FormatStart) {
                            formatArgument(message);
                            canBeType = false;
                            return;
                        }
                        const bool named = namedArgumentPrefix();
                        if (at("...") && !foldStart()) {
                            canBeType = false;
                            return listExpansion(argument, {}, !named);
                        }
                        Shape shape{};
                        if (!eat("auto")) shape = parseExpression(Unwrap, {});
                        oldExpansion();
                        canBeType = canBeType && !named && shape.canBeType;
                        typeOnly = typeOnly || (!message && shape.typeOnly);
                        finish(argument, named ? CSTKind::NamedArgument : CSTKind::Argument);
                        while (named && at(";")) {
                            const auto next = mark();
                            bump();
                            if (at("...") && !foldStart()) return listExpansion(next, {}, false);
                            if (!eat("auto")) unwrapLevel();
                            finish(next, CSTKind::Argument);
                        }
                    },
                    [this] { return at(")"); }
                );
            }
            expect(")");
            finish(start, CSTKind::Arguments);
            return {canBeType, typeOnly};
        }

        inline void formatArgument(bool message = false) {
            auto nesting = nest();
            bump();
            while (kind() == TokenKind::FormatText || kind() == TokenKind::InterpolationStart) {
                if (kind() == TokenKind::FormatText) {
                    const auto piece = mark();
                    bump();
                    finish(piece, CSTKind::FormatText);
                    continue;
                }
                const auto interpolation = mark();
                bump();
                if (kind() != TokenKind::InterpolationEnd) {
                    if (message) parseExpression(Assignment, {});
                    else expression();
                }
                while (kind() != TokenKind::InterpolationEnd && kind() != TokenKind::FormatEnd && !eof()) {
                    if (oneOf(text(), {")", ";", "]"})) break;
                    const auto bad = mark();
                    error("parse.interpolation", "Unexpected token in a formatted string interpolation.");
                    if (kind() == TokenKind::FormatStart) formatArgument();
                    else bump();
                    finish(bad, CSTKind::Error);
                }
                if (kind() == TokenKind::InterpolationEnd) bump();
                else required("}", "Expected the interpolation's closing `}`.");
                finish(interpolation, CSTKind::Interpolation);
            }
            if (kind() == TokenKind::FormatEnd) bump();
            else required("string end", "Expected the end of the formatted string.");
            nesting.finish(CSTKind::FormatArgument);
        }

        static inline CSTKind initializerKind(bool named) {
            return named ? CSTKind::FieldInitializerList : CSTKind::PositionalInitializerList;
        }

        inline void initializerItems(bool named) {
            const auto close = named ? "}" : "]";
            expect(named ? "{" : "[");
            if (at("...") && text(1) == close) takeHole();
            else if (!at(close)) {
                list(
                    [this, named] {
                        initializerItem(named);
                        if (named && at(";") && text(1) == "}") {
                            const auto bad = mark();
                            error("parse.initializer-separator", "Separate field initializers with `,`.");
                            bump();
                            finish(bad, CSTKind::Error);
                        }
                    },
                    [this, close] { return at(close); }
                );
            }
            expect(close);
        }

        inline void initializerItem(bool named) {
            const auto start = mark();
            if (at("...") && text(1) == "=") {
                bump();
                bump();
                unwrapLevel();
                finish(start, CSTKind::Spread);
            } else if (at("...") && !foldStart()) {
                if (named && kind(1) != TokenKind::Label && text(1) != "(")
                    error("parse.spread-equals", "Write `... = source` for a spread.");
                listExpansion(start, {}, !named, CSTKind::PackExpansion, named);
            } else if (named) {
                if (eat(".")) {
                    const auto field = mark();
                    expect("(");
                    expression();
                    expect(")");
                    finish(field, CSTKind::FieldDesignator);
                    if (expect("=")) unwrapLevel();
                } else {
                    name();
                    if (eat("=")) unwrapLevel();
                }
                finish(start, CSTKind::FieldInitializer);
            } else {
                if (!eat("auto")) unwrapLevel();
                if (eat(";")) {
                    unwrapLevel();
                    finish(start, CSTKind::RepeatInitializer);
                } else {
                    oldExpansion();
                    finish(start, CSTKind::PositionalInitializer);
                }
            }
        }
    };
} // namespace AOO::Frontend::detail