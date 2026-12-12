#pragma once

#include <initializer_list>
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

        inline void anonymousRange(bool beforeBlock = false) {
            parseRange({beforeBlock}, LogicalOr, true);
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
            const auto prior = std::exchange(implementationArguments, ImplementationArguments::Target);
            typeExpression();
            implementationArguments = prior;
        }

        inline void traitExpression() {
            traitTerms(true);
        }

        inline void comptimeArgument() {
            parseExpression(If, {false, true});
        }

        inline void traitArguments() {
            const auto prior = std::exchange(implementationArguments, ImplementationArguments::Trait);
            comptimeArgs();
            implementationArguments = prior;
        }

        inline void comptimeArgs() {
            const auto start = mark();
            expect("<");
            if (!hasGreater()) {
                list([this] { comptimeItem(); }, [this] { return hasGreater(); });
            }
            if (!takeGreater()) required(">", "Expected a closing angle bracket.");
            finish(start, CSTKind::ComptimeArguments);
        }

        inline void initializer() {
            parseInitializer(at("{"));
        }

        inline bool takeHole() {
            if (!at("...")) return false;
            const auto start = mark();
            error("parse.hole", "A hole must be filled before compilation.");
            bump();
            finish(start, CSTKind::Hole);
            return true;
        }

    private:
        enum struct TypeCall { All, None, ExceptLast };

        using Precedence = ExpressionPrecedence;
        using enum ExpressionPrecedence;

        struct Context {
            bool beforeBlock = false;
            bool comptime = false;
            bool beforeDeclarationBody = false;
        };

        struct Shape {
            bool canBeType = false;
            bool typeOnly = false;
            bool range = false;
        };

        enum struct ImplementationArguments { None, Trait, Target };
        ImplementationArguments implementationArguments = ImplementationArguments::None;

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
                    required(",", "Expected a comma between list items.");
                }
            }
        }

        inline bool typeStart(std::size_t offset = 0) const {
            const auto token = text(offset);
            return kind(offset) == TokenKind::Identifier
                || token == "\"C\""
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
            if (at(":") && !adjacent()) {
                error("parse.label-adjacency", "The colon must directly follow a label name.");
            }
            expect(":");
            finish(start, CSTKind::Label);
        }

        inline std::size_t afterGroup(std::size_t opening) const {
            std::vector<std::string_view> closers;
            for (auto i = opening; kind(i) != TokenKind::End; ++i) {
                const auto category = kind(i);
                if (category == TokenKind::FormatStart) {
                    std::size_t formats = 1;
                    while (kind(++i) != TokenKind::End) {
                        if (kind(i) == TokenKind::FormatStart) ++formats;
                        if (kind(i) == TokenKind::FormatEnd && --formats == 0) break;
                    }
                    if (kind(i) == TokenKind::End) return 0;
                    continue;
                }
                if (category != TokenKind::Punctuation) continue;
                const auto token = text(i);
                if (token == "(") closers.push_back(")");
                else if (token == "[") closers.push_back("]");
                else if (token == "{") closers.push_back("}");
                else if (oneOf(token, {")", "]", "}"})) {
                    if (closers.empty() || closers.back() != token) return 0;
                    closers.pop_back();
                    if (closers.empty()) return i + 1;
                }
            }
            return 0;
        }

    protected:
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
                    token == ":="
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
            if (!adjacent()) error("parse.path-adjacency", "A path colon must directly precede a name.");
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
            const auto probe = checkpoint();
            // A parameter's kind is a trait expression. This lookahead need not
            // look for new parameter declarations within its own type arguments.
            const auto prior = std::exchange(implementationArguments, ImplementationArguments::None);
            traitExpression();
            implementationArguments = prior;
            if (at("...") && adjacent()) bump();
            const bool parameter = diagnosticCount() == probe.diagnosticCount && kind() == TokenKind::Identifier;
            restore(probe);
            return parameter;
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
            const bool named = kind() == TokenKind::Identifier && text(1) == ":=";
            if (named) {
                bump();
                bump();
            }
            if (!eat("auto")) comptimeArgument();
            if (at("...") && adjacent() && !named) {
                bump();
                finish(start, CSTKind::PackExpansion);
            } else {
                finish(start, named ? CSTKind::NamedComptimeArgument : CSTKind::ComptimeArgument);
            }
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
                missing("start type");
                bump();
                if (typeStart()) postfixType(context, calls, cast);
                else missing("end type");
                finish(start, CSTKind::RangeType);
                return true;
            }
            if (!postfixType(context, calls, cast)) return false;
            if (at("~>") || (!cast && oneOf(text(), {"..", "..="}))) {
                const auto op = text();
                bump();
                if (op == "~>" || (typeStart() && !(kind() == TokenKind::Identifier && oneOf(text(1), {"=", ":="})))) {
                    postfixType(context, calls, cast);
                }
                else missing("end type");
                finish(start, op == "~>" ? CSTKind::IteratorType : CSTKind::RangeType);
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
            if (kind() == TokenKind::Identifier || at("\"C\"")) {
                bump();
                namedComptime(context, !cast);
                finish(start, CSTKind::NamedType);
            } else if (oneOf(text(), {"auto", "void", "^"})) {
                bump();
                finish(start, CSTKind::BuiltinType);
            } else if (eat("type")) {
                expect("(");
                expression();
                expect(")");
                finish(start, CSTKind::TypeOf);
            } else if (eat("(")) {
                typeExpression();
                expect(")");
                finish(start, CSTKind::GroupedType);
            } else if (eat("[")) {
                if (!at("]")) list([this] { typeExpression(); }, [this] { return at("]"); });
                expect("]");
                parseType({}, TypeCall::None);
                if (at("(") && !adjacent()) {
                    error("parse.callable-adjacency", "A closure type's parameter list must directly follow its return type.");
                }
                callableParameters();
                finish(start, CSTKind::ClosureType);
            } else {
                required("type", "Expected a type expression.");
                if (!boundary() && !hasGreater() && !at("{") && !at("=")) {
                    const auto bad = mark();
                    bump();
                    finish(bad, CSTKind::Error);
                }
                return false;
            }

            while (adjacent()) {
                if (oneOf(text(), {"*", "?", "!"})) {
                    const auto op = text();
                    bump();
                    finish(start, op == "*" ? CSTKind::PointerType : op == "?" ? CSTKind::NullableType : CSTKind::MutableType);
                } else if (at("[")) {
                    bump();
                    const bool slice = at("]");
                    if (!slice && !eat("auto")) expression();
                    expect("]");
                    finish(start, slice ? CSTKind::SliceType : CSTKind::ArrayType);
                } else if (at("(") && calls != TypeCall::None) {
                    if (calls == TypeCall::ExceptLast) {
                        const auto after = afterGroup(0);
                        if (after == 0 || !laterCallableParameters(after)) break;
                    }
                    callableParameters();
                    finish(start, CSTKind::FunctionType);
                } else if (at(":")) {
                    pathPart(context, !cast);
                    finish(start, CSTKind::QualifiedType);
                } else {
                    break;
                }
            }
            return true;
        }

        inline void traitTerms(bool allowUnion) {
            const auto start = mark();
            if (eat("(")) {
                traitTerms(true);
                expect(")");
                finish(start, CSTKind::GroupedTrait);
            } else {
                typeExpression();
            }
            while (at("&") || (allowUnion && at("|"))) {
                const auto op = text();
                bump();
                if (eat("...")) {
                    finish(start, CSTKind::FoldExpansion);
                } else {
                    if (op == "|") traitTerms(false);
                    else if (eat("(")) {
                        const auto term = mark() - 1;
                        traitTerms(true);
                        expect(")");
                        finish(term, CSTKind::GroupedTrait);
                    } else {
                        typeExpression();
                    }
                    finish(start, op == "|" ? CSTKind::TraitUnion : CSTKind::TraitIntersection);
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

            bump();
            Shape right{};
            const bool hasRight = operandStart(context) && !(context.comptime && hasGreater());
            if (hasRight) right = parseExpression(operandLevel, context);
            finish(start, CSTKind::RangeExpression);
            if (oneOf(text(), {"..", "..="})) {
                error("parse.chained-operator", "Range operators cannot be chained without grouping.");
            }
            return {(!hasLeft || left.canBeType) && (!hasRight || right.canBeType), left.typeOnly || right.typeOnly, true};
        }

        inline Shape parseExpression(Precedence minimum, Context context) {
            const auto start = mark();
            if (minimum <= If && (at("if") || labelTarget() == "if")) {
                parseValueIf(context);
                if (minimum > Assignment) return {};
                return continueExpression(start, {}, minimum, context);
            }
            if (minimum <= Iteration && eat("in")) {
                value(parseExpression(Iteration, context));
                finish(start, CSTKind::IterationExpression);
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
                bump();
                postfixType(context, TypeCall::All, true);
                finish(start, CSTKind::IteratorType);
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
                if (level < minimum || level == Range) return left;
                if (op == "*" && (adjacent() || adjacent(1))) {
                    if (adjacent()) return left;
                    error("parse.star-placement", "A dereference needs an operand position, and multiplication needs trivia on both sides.");
                    prefix(context);
                    finish(start, CSTKind::Error);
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
                bump();
                if (level == Cast) {
                    value(left);
                    parseType(context, TypeCall::All, true);
                    finish(start, CSTKind::ConversionExpression);
                    left = {};
                    continue;
                }
                if ((op == "|" || op == "&") && eat("...")) {
                    finish(start, CSTKind::FoldExpansion);
                    left = {left.canBeType, true};
                    continue;
                }
                const auto right = parseExpression(level == Assignment ? If : static_cast<Precedence>(std::to_underlying(level) + 1), context);
                if (op == "in" || level == Equality) {
                    finish(start, op == "in" ? CSTKind::TraitQueryExpression : CSTKind::ComparisonExpression);
                    left = {};
                } else if ((op == "|" || op == "&") && left.canBeType && right.canBeType) {
                    finish(start, CSTKind::BinaryExpression);
                    left = {true, left.typeOnly || right.typeOnly};
                } else {
                    value(left);
                    value(right);
                    finish(
                        start,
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
            const auto start = mark();
            if (at("~")) directPrefix("~");
            else bump();
            value(prefix(context));
            finish(start, CSTKind::PrefixExpression);
            return {};
        }

        inline Shape postfix(Context context) {
            const auto start = mark();
            auto left = primary(context);
            while (!eof()) {
                if (adjacent() && at("(")) {
                    const auto arguments = callArguments();
                    if (!left.canBeType) value(arguments);
                    left = {left.canBeType && arguments.canBeType, left.canBeType && (left.typeOnly || arguments.typeOnly)};
                    finish(start, CSTKind::CallExpression);
                } else if (adjacent() && eat("[")) {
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
                    finish(start, typeConstruct ? CSTKind::ArrayOrSliceType : slice ? CSTKind::SliceExpression : CSTKind::IndexExpression);
                } else if (oneOf(text(), {".", "->"})) {
                    bump();
                    if (eat("(")) {
                        expression();
                        expect(")");
                    } else {
                        name();
                        namedComptime(context, false);
                    }
                    finish(start, CSTKind::MemberExpression);
                    left = {};
                } else if (
                    at(":")
                    && adjacent()
                    && (
                        kind(1) == TokenKind::Identifier
                        || oneOf(text(1), {"type", "trait", "enum", "module", "op"})
                    )
                ) {
                    pathPart(context, false);
                    finish(start, CSTKind::PathExpression);
                    left = {true, false};
                } else if (adjacent() && oneOf(text(), {"!", "??", "++", "--", "*", "?"})) {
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
                    finish(start, op == "*" ? CSTKind::PointerType : op == "?" ? CSTKind::NullableType : CSTKind::PostfixExpression);
                } else if (
                    left.canBeType
                    && ((!context.beforeBlock && at("{")) || (!context.beforeDeclarationBody && at("[") && !adjacent()))
                ) {
                    parseInitializer(at("{"));
                    finish(start, CSTKind::ConstructionExpression);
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
            if (category == TokenKind::Identifier || category == TokenKind::CompilerIdentifier || (at("\"C\"") && text(1) == ":")) {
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
            if (eat("type")) {
                expect("(");
                expression();
                expect(")");
                finish(start, CSTKind::TypeOf);
                return {true, true};
            }
            if (eat("(")) {
                const auto inner = parseExpression(Assignment, {});
                expect(")");
                finish(start, CSTKind::GroupedExpression);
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
                label();
                expect("match");
                expression(true);
                derived().matchBody();
                finish(start, CSTKind::MatchExpression);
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
            const auto start = mark();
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
            finish(start, CSTKind::IfExpression);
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
            parseType({}, TypeCall::All, true);
            if (diagnosticCount() == prior && !oneOf(text(), {"{", "=>"})) {
                return {true, true};
            }
            restore(saved);
            const auto start = mark();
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
            finish(start, CSTKind::LambdaExpression);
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
                        const bool named = kind() == TokenKind::Identifier && text(1) == ":=";
                        if (named) {
                            bump();
                            bump();
                        }
                        Shape shape{};
                        if (!eat("auto")) shape = parseExpression(If, {});
                        canBeType = canBeType && !named && shape.canBeType;
                        typeOnly = typeOnly || shape.typeOnly;
                        if (!named && at("...") && adjacent()) {
                            bump();
                            canBeType = false;
                            finish(argument, CSTKind::PackExpansion);
                        } else {
                            finish(argument, named ? CSTKind::NamedArgument : CSTKind::Argument);
                        }
                    },
                    [this] { return at(")"); }
                );
            }
            expect(")");
            finish(start, CSTKind::Arguments);
            return {canBeType, typeOnly};
        }

        inline void formatArgument() {
            const auto start = mark();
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
                else required("}", "Expected the interpolation's closing brace.");
                finish(interpolation, CSTKind::Interpolation);
            }
            if (kind() == TokenKind::FormatEnd) bump();
            else required("string end", "Expected the end of the formatted string.");
            finish(start, CSTKind::FormatArgument);
        }

        inline void parseInitializer(bool named) {
            const auto start = mark();
            const auto close = named ? "}" : "]";
            expect(named ? "{" : "[");
            if (at("...") && text(1) == close) takeHole();
            else if (!at(close)) {
                list(
                    [this, named] {
                        initializerItem(named);
                        if (named && at(";") && text(1) == "}") {
                            const auto bad = mark();
                            error("parse.initializer-separator", "Separate field initializers with a comma.");
                            bump();
                            finish(bad, CSTKind::Error);
                        }
                    },
                    [this, close] { return at(close); }
                );
            }
            expect(close);
            finish(start, named ? CSTKind::FieldInitializerList : CSTKind::PositionalInitializerList);
        }

        inline void initializerItem(bool named) {
            const auto start = mark();
            if (at("...")) {
                directPrefix("...");
                ifLevel();
                finish(start, CSTKind::Spread);
            } else if (named) {
                name();
                if (eat("=")) ifLevel();
                finish(start, CSTKind::FieldInitializer);
            } else {
                if (!eat("auto")) ifLevel();
                if (eat(";")) {
                    ifLevel();
                    finish(start, CSTKind::RepeatInitializer);
                } else if (at("...") && adjacent()) {
                    bump();
                    finish(start, CSTKind::PackExpansion);
                } else {
                    finish(start, CSTKind::PositionalInitializer);
                }
            }
        }
    };
}