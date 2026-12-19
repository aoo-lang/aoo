#pragma once

#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "ParserCore.hpp"

namespace AOO::detail {
    enum struct ExpressionPrecedence {
        None,
        Assignment,
        If,
        Iteration,
        Range,
        LogicalOr,
        LogicalAnd,
        BitOr,
        BitXor,
        BitAnd,
        Equality,
        Relational,
        Shift,
        Add,
        Multiply,
        Cast
    };


    template<typename Derived>
    struct ExpressionParser : ParserCore {
        using ParserCore::ParserCore;

        inline void expression(bool beforeBlock = false) {
            value(parseExpression(Assignment, {beforeBlock}));
        }

        inline void ifLevel(bool beforeBlock = false) {
            value(parseExpression(If, {beforeBlock}));
        }

        inline void inLevel(bool beforeBlock = false) {
            value(parseExpression(Iteration, {beforeBlock}));
        }

        inline void pattern() {
            parseRange({true}, BitXor, false);
        }

        inline bool loopCondition(bool beforeBlock) {
            const auto shape = parseExpression(Assignment, {.beforeBlock = beforeBlock, .beforeLoopIn = true});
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
            parseExpression(If, {false, true});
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

        inline bool moduleRoot(std::size_t offset = 0) const {
            return text(offset) == "module" && text(offset + 1) == ":" && adjacent(offset + 1) && adjacent(offset + 2);
        }

    private:
        enum struct TypeCall { All, None, ExceptLast };

        using Precedence = ExpressionPrecedence;
        using enum ExpressionPrecedence;

        struct Context {
            bool beforeBlock = false;
            bool comptime = false;
            bool beforeDeclarationBody = false;
            bool beforeLoopIn = false;
        };

        struct Shape {
            bool canBeType = false;
            bool typeOnly = false;
            bool range = false;
            bool boundedRange = false;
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

        mutable std::vector<std::optional<std::size_t>> groupEnds;
        std::size_t expansionDepth = 0;
        struct ExpansionPattern {
            std::size_t& depth;
            explicit inline ExpansionPattern(std::size_t& depth) : depth(depth) { ++depth; }
            inline ~ExpansionPattern() { --depth; }
        };

        inline Derived& derived() { return static_cast<Derived&>(*this); }

        static inline bool oneOf(std::string_view word, std::initializer_list<std::string_view> choices) {
            for (const auto choice : choices) {
                if (word == choice) return true;
            }
            return false;
        }

        inline void required(std::string_view spelling, std::string_view message) {
            error("parse.expected-token", std::string(message));
            missing(spelling);
        }

        inline bool boundary() const {
            return eof()
                || kind() == TokenKind::InterpolationEnd
                || kind() == TokenKind::FormatEnd
                || oneOf(text(), {")", "]", "}", ";", ",", "else", "=>"});
        }

        inline void name(bool path = false) {
            if (kind() == TokenKind::Identifier || (path && oneOf(text(), {"type", "trait", "enum", "module"}))) {
                bump();
            } else {
                required("identifier", "Expected a name.");
            }
        }

        template<typename Item, typename Done>
        inline void list(Item item, Done done) {
            while (!eof() && !done()) {
                const auto prior = position();
                item();
                if (done()) return;
                if (eat(",")) continue;
                if (boundary() || hasGreater()) return;
                if (prior == position()) {
                    const auto bad = mark();
                    bump();
                    finish(bad, CSTKind::Error);
                }
                else {
                    required(",", "Expected `,` between list items.");
                }
            }
        }

        inline bool typeStart(std::size_t offset = 0) const {
            const auto token = text(offset);
            return kind(offset) == TokenKind::Identifier
                || token == "\"C\""
                || moduleRoot(offset)
                || oneOf(token, {"void", "auto", "^", "type", "(", "["});
        }

        inline bool operandStart(Context context) const {
            const auto token = text();
            if (context.beforeBlock && token == "{") return false;
            const auto category = kind();
            return typeStart()
                || category == TokenKind::Integer
                || category == TokenKind::Float
                || category == TokenKind::String
                || category == TokenKind::Character
                || category == TokenKind::Label
                || category == TokenKind::CompilerIdentifier
                || category == TokenKind::FormatStart
                || oneOf(token, {"+", "-", "!", "~", "*", "&", "dup", "self", "match", "if", "in", "{"});
        }

        inline std::string_view labelTarget() const {
            if (kind() == TokenKind::Label && text(1) == ":") return text(2);
            return {};
        }

        inline void label() {
            if (kind() != TokenKind::Label) return;
            const auto start = mark();
            bump();
            labelSeparator();
            finish(start, CSTKind::Label);
        }

        inline std::size_t afterGroup(std::size_t opening) const {
            const auto first = position().token;
            if (groupEnds.empty()) groupEnds.resize(lexed.tokens.size());
            if (const auto cached = groupEnds[first + opening]) return *cached ? *cached - first : 0;
            std::vector<std::pair<std::size_t, char>> closers;
            for (auto i = opening; kind(i) != TokenKind::End; ++i) {
                const auto category = kind(i);
                if (category == TokenKind::FormatStart) {
                    std::size_t formats = 1;
                    while (kind(++i) != TokenKind::End) {
                        if (kind(i) == TokenKind::FormatStart) ++formats;
                        if (kind(i) == TokenKind::FormatEnd && --formats == 0) break;
                    }
                    if (kind(i) == TokenKind::End) break;
                    continue;
                }
                if (category != TokenKind::Punctuation) continue;
                const auto token = text(i);
                if (token == "(") closers.emplace_back(first + i, ')');
                else if (token == "[") closers.emplace_back(first + i, ']');
                else if (token == "{") closers.emplace_back(first + i, '}');
                else if (oneOf(token, {")", "]", "}"})) {
                    if (closers.empty() || closers.back().second != token.front()) break;
                    groupEnds[closers.back().first] = first + i + 1;
                    closers.pop_back();
                    if (closers.empty()) return i + 1;
                }
            }
            for (const auto& [start, close] : closers) groupEnds[start] = 0;
            return 0;
        }

    protected:
        inline bool beginsValueComptimeArguments() const {
            return valueComptimeArgs({});
        }

        static inline bool assignmentOperator(std::string_view token) {
            return oneOf(token, {"=", ":=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "^=", "|="});
        }

    private:
        static inline Precedence precedence(std::string_view token) {
            if (token == "as") return Cast;
            if (oneOf(token, {"*", "/", "%"})) return Multiply;
            if (oneOf(token, {"+", "-"})) return Add;
            if (oneOf(token, {"<<", ">>"})) return Shift;
            if (oneOf(token, {"<", "<=", ">", ">=", "in"})) return Relational;
            if (oneOf(token, {"==", "!="})) return Equality;
            if (token == "&") return BitAnd;
            if (token == "^") return BitXor;
            if (token == "|") return BitOr;
            if (token == "&&") return LogicalAnd;
            if (token == "||") return LogicalOr;
            if (oneOf(token, {"..", "..="})) return Range;
            return assignmentOperator(token) ? Assignment : None;
        }

        static inline bool comptimeFollower(std::string_view next, bool nested) {
            if (nested && (next.starts_with('>') || next == "..." || next == "?")) return true;
            const auto level = precedence(next);
            return level >= Range
                || oneOf(
                    next,
                    {
                        "(",
                        ")",
                        "[",
                        "]",
                        "{",
                        "}",
                        ".",
                        ":",
                        "->",
                        ";",
                        ",",
                        "!",
                        "?",
                        "??",
                        "else"
                    }
                );
        }

        inline bool valueComptimeArgs(Context context) const {
            if (!at("<") || !adjacent()) return false;
            std::size_t depth = 1;
            for (std::size_t i = 1; kind(i) != TokenKind::End; ++i) {
                const auto token = text(i);
                if (kind(i) == TokenKind::FormatStart) return false;
                if (oneOf(token, {"(", "[", "{"})) {
                    const auto after = afterGroup(i);
                    if (after == 0) return false;
                    i = after - 1;
                }
                else if (token == "..." && adjacent(i + 1) && foldOperator(text(i + 1))) ++i;
                else if (token == "<") ++depth;
                else if (token.starts_with('>')) {
                    if (depth == 1 && (oneOf(token, {">>", ">>=", ">="}) && !context.comptime)) {
                        if (token == ">>=") return false;
                        continue;
                    }
                    std::size_t part = 0;
                    while (part < token.size() && token[part] == '>') {
                        ++part;
                        if (--depth == 0) {
                            return comptimeFollower(
                                part == token.size() ? text(i + 1) : token.substr(part),
                                context.comptime
                            );
                        }
                    }
                }
                else if (
                    (token == ":=" || token == "=")
                    && kind(i - 1) == TokenKind::Identifier
                    && i >= 2
                    && oneOf(text(i - 2), {"<", ","})
                ) {
                    continue;
                }
                else if (assignmentOperator(token) || oneOf(token, {";", "=>", "&&", "||", ")", "]", "}"})) {
                    return false;
                }
            }
            return false;
        }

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
            if (oneOf(text(), {"if", "+", "-", "*", "/", "%", "++", "--", "<<", ">>", "|", "&", "^", "!", "==", "<", ">"})) {
                bumpOperatorSymbol();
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

        static inline bool foldOperator(std::string_view token) {
            return oneOf(token, {"+", "-", "*", "/", "%", "<<", ">>", "&", "|", "^", "&&", "||"});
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

        inline void listExpansion(Mark start, Context context, bool positional, CSTKind item = CSTKind::PackExpansion) {
            if (!positional)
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
                    const auto pattern = parseExpression(If, {});
                    if (!context.comptime) value(pattern);
                    expect(")");
                } else {
                    if (labeled || nested || oneOf(text(), {"+", "-", "!", "*", "&", "dup", "~"}))
                        error("parse.pack-expansion-pattern", "Write `...(pattern)` for a nested, labeled or unary expansion.");
                    if (oneOf(text(), {"+", "-", "!", "*", "&", "dup", "~"})) prefix(context);
                    else postfix(context);
                }
            }
            if (!boundary() && !(context.comptime && hasGreater())) {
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
                else parseExpression(If, {});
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
                if (implementationArguments == ImplementationArguments::Trait) {
                    error("parse.trait-argument-parameter", "Declare the parameter on the implemented type and use it here.");
                }
                derived().comptimeParameter();
                return;
            }
            const bool named = namedArgumentPrefix();
            if (at("...") && !foldStart()) return listExpansion(start, {false, true}, !named);
            if (!eat("auto")) comptimeArgument();
            oldExpansion();
            finish(start, named ? CSTKind::NamedComptimeArgument : CSTKind::ComptimeArgument);
        }

        inline void callableParameters() {
            const auto start = mark();
            if (expect("(") && !at(")")) {
                list(
                    [this] {
                        const auto param = mark();
                        directPrefix("~");
                        typeExpression();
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

        inline bool postfixType(Context context, TypeCall calls, bool cast) {
            const auto start = mark();
            if (kind() == TokenKind::Identifier || at("\"C\"") || moduleRoot()) {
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
                typeExpression();
                expect(")");
                nesting.finish(CSTKind::GroupedType);
            } else if (at("[")) {
                auto nesting = nest(start);
                bump();
                if (!at("]")) list([this] { typeExpression(); }, [this] { return at("]"); });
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
                    if (!slice && !eat("auto")) expression();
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

        inline void traitAtom() {
            if (at("(")) {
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
            if (minimum <= If && (at("if") || labelTarget() == "if")) {
                parseValueIf(context);
                if (minimum > Assignment) return {};
                return continueExpression(start, {}, minimum, context);
            }
            if (minimum <= Iteration && at("in")) {
                {
                    auto nesting = nest(start);
                    bump();
                    value(parseExpression(Iteration, context));
                    nesting.finish(CSTKind::IterationExpression);
                }
                if (minimum > Assignment) return {};
                return continueExpression(start, {}, minimum, context);
            }
            if (minimum <= Range) {
                auto range = parseRange(context, LogicalOr, false);
                if (minimum > Assignment) return range;
                return continueExpression(start, range, minimum, context);
            }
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
                const auto right = parseExpression(level == Assignment ? If : static_cast<Precedence>(std::to_underlying(level) + 1), context);
                if (op == "in" || level == Equality) {
                    nesting.finish(op == "in" ? CSTKind::TraitQueryExpression : CSTKind::ComparisonExpression);
                    left = {};
                } else if ((op == "|" || op == "&") && left.canBeType && right.canBeType) {
                    nesting.finish(CSTKind::BinaryExpression);
                    left = {true, left.typeOnly || right.typeOnly};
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
                    left = {};
                }
            }
        }

        inline Shape prefix(Context context) {
            if (!oneOf(text(), {"+", "-", "!", "*", "&", "dup", "~"})) return postfix(context);
            auto nesting = nest();
            if (at("~")) directPrefix("~");
            else bump();
            value(prefix(context));
            nesting.finish(CSTKind::PrefixExpression);
            return {};
        }

        inline Shape postfix(Context context) {
            const auto start = mark();
            auto left = primary(context);
            while (!eof()) {
                if (kind() == TokenKind::Label && (expansionDepth || (adjacent() && text(1) != ":"))) {
                    selectedElement(start);
                } else if (adjacent() && at("(")) {
                    auto nesting = nest(start);
                    const auto arguments = callArguments();
                    if (!left.canBeType) value(arguments);
                    left = {left.canBeType && arguments.canBeType, left.canBeType && (left.typeOnly || arguments.typeOnly)};
                    nesting.finish(CSTKind::CallExpression);
                } else if (adjacent() && at("[")) {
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
                    left = {left.canBeType && !slice, left.typeOnly || typeConstruct};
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
                    left = {};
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
                } else if (adjacent() && oneOf(text(), {"!", "??", "++", "--", "*", "?"})) {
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
                error("parse.pack-expansion-position", "A list expansion must occupy a positional list item.");
                listExpansion(start, context, true, CSTKind::Error);
                return {};
            }
            if (category == TokenKind::Identifier || category == TokenKind::CompilerIdentifier || (at("\"C\"") && text(1) == ":") || moduleRoot()) {
                const bool type = category != TokenKind::CompilerIdentifier;
                bump();
                namedComptime(context, false);
                finish(start, CSTKind::NameExpression);
                return {type, false};
            }
            if (
                category == TokenKind::String
                || category == TokenKind::Character
                || category == TokenKind::Integer
                || category == TokenKind::Float
                || oneOf(text(), {"void", "self"})
            ) {
                const bool type = at("void");
                bump();
                finish(start, CSTKind::LiteralExpression);
                return {type, false};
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
                    return parseLambdaOrClosure();
                }
                initializer();
                return {};
            }
            if (at("match") || labelTarget() == "match") {
                auto nesting = nest(start);
                label();
                expect("match");
                expression(true);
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
            return {};
        }

        inline void parseValueIf(Context context) {
            auto nesting = nest();
            label();
            expect("if");
            const bool parenthesized = eat("(");
            derived().ifHead(parenthesized);
            if (parenthesized) {
                expect(")");
                if (at("{")) derived().block();
                else ifLevel(context.beforeBlock);
            } else {
                derived().block();
            }
            if (expect("else")) {
                if (at("{")) derived().block();
                else ifLevel(context.beforeBlock);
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

        inline Shape parseLambdaOrClosure() {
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
            if (!at("]")) list([this] { capture(); }, [this] { return at("]"); });
            expect("]");
            finish(captures, CSTKind::CaptureList);
            parseType({}, TypeCall::None);
            derived().parameters();
            if (eat("=>")) expression();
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
                ifLevel();
            }
            finish(start, CSTKind::Capture);
        }

        inline Shape callArguments() {
            const auto start = mark();
            bool canBeType = true;
            bool typeOnly = false;
            expect("(");
            if (!at(")")) {
                list(
                    [this, &canBeType, &typeOnly] {
                        const auto argument = mark();
                        if (kind() == TokenKind::FormatStart) {
                            formatArgument();
                            canBeType = false;
                            return;
                        }
                        const bool named = namedArgumentPrefix();
                        if (at("...") && !foldStart()) {
                            canBeType = false;
                            return listExpansion(argument, {}, !named);
                        }
                        Shape shape{};
                        if (!eat("auto")) shape = parseExpression(If, {});
                        oldExpansion();
                        canBeType = canBeType && !named && shape.canBeType;
                        typeOnly = typeOnly || shape.typeOnly;
                        finish(argument, named ? CSTKind::NamedArgument : CSTKind::Argument);
                    },
                    [this] { return at(")"); }
                );
            }
            expect(")");
            finish(start, CSTKind::Arguments);
            return {canBeType, typeOnly};
        }

        inline void formatArgument() {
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
                if (kind() != TokenKind::InterpolationEnd) expression();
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
            if (at("...") && text(1) == "=" && (named || !adjacent(1) || text(2) != "(")) {
                bump();
                if (adjacent()) error("parse.spread-spacing", "Write `... = source` with trivia between `...` and `=`.");
                bump();
                ifLevel();
                finish(start, CSTKind::Spread);
            } else if (at("...") && !foldStart()) {
                if (named && kind(1) != TokenKind::Label && text(1) != "(")
                    error("parse.spread-equals", "Write `... = source` for a spread.");
                listExpansion(start, {}, !named);
            } else if (named) {
                name();
                if (eat("=")) ifLevel();
                finish(start, CSTKind::FieldInitializer);
            } else {
                if (!eat("auto")) ifLevel();
                if (eat(";")) {
                    ifLevel();
                    finish(start, CSTKind::RepeatInitializer);
                } else {
                    oldExpansion();
                    finish(start, CSTKind::PositionalInitializer);
                }
            }
        }
    };
}