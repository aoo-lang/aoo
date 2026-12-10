#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "GenericFunction.hpp"
#include "LiteralEvaluator.hpp"
#include "LiteralTyper.hpp"
#include "resolve/NameIndex.hpp"
#include "semanticTypes.hpp"

namespace AOO {
    struct TypeChecker {
        const NameIndex& index;
        const std::map<FileID, FileNames>& names;
        const Interner& interner;

        inline TypeChecker(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner)
            : index(index), names(names), interner(interner) {}

        inline ProgramTypes check() {
            for (const auto& [file, input] : index.files) {
                result.files[file].expressions.resize(input->ast.exprs.size());
                literalSubtrees[file].resize(input->ast.exprs.size());
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) collectGeneric(file, id);
            for (auto& [site, generic] : generics) {
                const auto& fn = std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax);
                generic.signature = signature(site.first, fn.result, fn.parameters, TypeForm::Closure);
                for (const auto& param : fn.comptimeParameters->items)
                    generic.defaults.push_back(param.defaults.empty() ? deferred : typeArgument(site.first, param.defaults.front()));
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, false);
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, true);
            for (std::size_t i = 0; i < result.instances.size(); ++i) checkInstance(i);
            return std::move(result);
        }

    private:
        using ID = SemanticTypeID;
        using Site = std::pair<FileID, std::size_t>;
        using Key = std::tuple<FileID, std::size_t, std::size_t>;
        static inline constexpr auto deferred = TypeTable::deferred;
        static inline constexpr auto error = TypeTable::error;
        static inline constexpr auto inferred = TypeTable::inferred;

        ProgramTypes result;
        std::map<FileID, std::vector<std::optional<bool>>> literalSubtrees;
        struct Scope {
            std::map<Site, ID> bindings;
            std::map<Site, ID> syntaxTypes;
            std::map<Key, ID> declared;
            std::set<Key> active;
            std::set<Key> initialized;
        };
        Scope global, local;
        FunctionInstance* current = nullptr;
        std::size_t currentID = 0;
        std::map<Site, GenericFunction> generics;
        std::map<std::pair<Site, std::vector<ID>>, std::size_t> instanceIDs;

        inline Scope& scope(SourceRange at) { return current && current->contains(at) ? local : global; }
        inline TypedExpression& record(FileID file, ExprID id) {
            return result.expression(ast(file).exprs[id.index].source, id, current);
        }

        inline void collectGeneric(FileID file, DeclID id) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                collectGeneric(file, exported->declaration);
                return;
            }
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            if (!fn || !fn->name || !fn->comptimeParameters || fn->condition) return;
            const auto& params = fn->comptimeParameters->items;
            if (std::ranges::any_of(params, [&](const ComptimeParameter& p) {
                return !p.name || p.pack || !p.category || interner.text(*p.category) != "type" || p.constraint;
            })) return;
            const Site owner{file, id.index};
            auto& generic = generics[owner];
            for (const auto& param : params) {
                const auto& name = *param.name;
                auto placeholder = result.table.intern({TypeForm::Parameter, std::string(interner.text(name.symbol)), {}, {}, owner});
                generic.parameters.push_back(placeholder);
                global.bindings.emplace(Site{file, name.at.source.begin}, placeholder);
            }
        }

        inline void checkInstance(std::size_t instanceID) {
            auto& instance = result.instances[instanceID];
            current = &instance;
            currentID = instanceID;
            const auto file = instance.source.file;
            const auto& fn = std::get<FunctionDecl>(ast(file).decls[instance.declaration.index].syntax);
            for (std::size_t i = 0; i < instance.arguments.size(); ++i)
                bind(fn.comptimeParameters->items[i].name, instance.arguments[i]);
            const auto firstDiagnostic = result.diagnostics.size();
            functionBody(file, fn, instance.signature);
            if (result.diagnostics.size() > firstDiagnostic) {
                std::string specialization(interner.text(fn.name->symbol));
                specialization += "<";
                for (std::size_t i = 0; i < instance.arguments.size(); ++i) {
                    if (i) specialization += ", ";
                    specialization += result.table.spelling(instance.arguments[i]);
                }
                for (auto i = firstDiagnostic; i < result.diagnostics.size(); ++i)
                    if (instance.contains(result.diagnostics[i].range)) result.diagnostics[i].message += " In " + specialization + ">.";
            }
            current = nullptr;
            local = {};
        }

        inline const AST& ast(FileID file) const { return index.files.at(file)->ast; }
        inline ID fail(SourceRange at, std::string code, std::string message) {
            if (!index.files.at(at.file)->hasError(at))
                result.diagnostics.push_back({std::move(code), std::move(message), at});
            return error;
        }
        inline void bind(const std::optional<SpelledName>& name, ID type) {
            if (!name) return;
            const auto at = name->at.source;
            if (scope(at).bindings.emplace(Site{at.file, at.begin}, type).second) {
                auto& declarations = current && current->contains(at) ? current->declarations : result.files.at(at.file).declarations;
                declarations.push_back({name->symbol, at, type});
            }
        }

        template<typename NodeID>
        inline const NameUse* use(FileID file, NodeID id) const {
            const auto& resolved = names.at(file);
            const auto& entries = [&]() -> const auto& {
                if constexpr (std::is_same_v<NodeID, TypeID>) return resolved.types;
                else return resolved.expressions;
            }();
            const auto& items = entries[id.index];
            return items.empty() ? nullptr : &resolved.uses[items.back()];
        }

        inline const DeclarationRef* identity(const NameUse* entry) const {
            if (!entry || !entry->target.identity) return nullptr;
            return std::get_if<DeclarationRef>(&*entry->target.identity);
        }

        inline ID nominal(DeclarationRef ref, const SpelledName& name) {
            const auto module = index.graph.files.at(ref.file).module;
            const auto& blocks = index.graph.modules[module.index].blocks;
            if (const auto it = blocks.find(name.symbol); it != blocks.end()) ref = it->second.front();
            std::string spelling(interner.text(name.symbol));
            auto ancestor = module;
            while (index.graph.modules[ancestor.index].parent) {
                const auto& part = index.graph.modules[ancestor.index];
                spelling = std::string(interner.text(*part.name)) + ":" + spelling;
                ancestor = *part.parent;
            }
            return result.table.intern({TypeForm::Nominal, std::move(spelling), {}, {}, Site{ref.file, ref.declaration.index}});
        }

        inline ID signature(FileID file, TypeID returns, const Parameters& params, TypeForm form) {
            SemanticType shape{form, {}, {type(file, returns)}};
            for (const auto& param : params.items) {
                if (!param.type || param.receiver || param.pack) return deferred;
                shape.parts.push_back(type(file, *param.type));
                shape.transfers.push_back(param.transfer);
            }
            return callableType(std::move(shape));
        }

        inline ID callableType(SemanticType shape) {
            for (auto part : shape.parts)
                if (part == deferred || part == inferred || part == error) return part == error ? error : deferred;
            return result.table.intern(std::move(shape));
        }

        inline ID declarationType(DeclarationRef ref) {
            const auto [file, id, slot] = ref;
            const Key key{file, id.index, slot};
            const auto& node = ast(file).decls[id.index];
            auto& [bindings, syntaxTypes, declared, active, initialized] = scope(node.source);
            if (const auto it = declared.find(key); it != declared.end()) return it->second;
            if (!active.insert(key).second)
                return fail(node.source, "type.declaration-cycle", "The type of this declaration depends on itself.");
            const auto& syntax = node.syntax;
            ID answer = deferred;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (!alias->trait && !alias->parameters) answer = type(file, alias->target);
            }
            else if (const auto* named = std::get_if<TypeDecl>(&syntax)) {
                if (named->name && !named->parameters) answer = nominal(ref, *named->name);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                if (enumeration->name && !enumeration->parameters) answer = nominal(ref, *enumeration->name);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                if (!fn->comptimeParameters && !fn->condition)
                    answer = signature(file, fn->result, fn->parameters, TypeForm::Closure);
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) answer = type(file, fields->type);
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                const auto& item = vars->declarators[slot];
                if (!item.comptimeParameters) {
                    answer = type(file, vars->type);
                    const auto value = result.table.valueType(answer);
                    if (value == inferred || (result.table[value].form == TypeForm::Array && !result.table[value].length)) {
                        initialized.insert(key);
                        auto initial = expression(file, item.initializer, value);
                        answer = result.table[answer].form == TypeForm::Mutable ? result.table.wrap(TypeForm::Mutable, initial) : initial;
                    }
                }
            }
            active.erase(key);
            declared.emplace(key, answer);
            return answer;
        }

        inline ID resolved(const NameUse* entry, bool asType, ID expected) {
            if (!entry || !entry->name) return deferred;
            const auto& target = entry->target;
            const auto word = interner.text(*entry->name);
            if (target.status == NameStatus::Error) return error;
            if (target.status == NameStatus::Builtin) {
                if (asType && detail::isPrimitiveTypeName(word)) return result.table.primitive(word);
                if (!asType && (word == "true" || word == "false")) return result.table.primitive("bool");
                return fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (target.identity && std::holds_alternative<ModuleID>(*target.identity))
                return fail(entry->range, "type.name-category", "This name denotes a module.");
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                const bool isType = std::holds_alternative<TypeDecl>(decl) || std::holds_alternative<EnumDecl>(decl)
                    || std::holds_alternative<AliasDecl>(decl) || std::holds_alternative<TraitDecl>(decl);
                if (asType != isType && target.kind != "variant")
                    return fail(entry->range, "type.name-category", asType ? "This name does not denote a type." : "This name does not denote a value.");
                return declarationType(*ref);
            }
            if (target.status == NameStatus::Local && target.binding) {
                const auto& bindings = scope(*target.binding).bindings;
                if (auto it = bindings.find({target.binding->file, target.binding->begin}); it != bindings.end()) {
                    if ((target.kind == "alias" || target.kind == "comptime-parameter") != asType) return fail(entry->range, "type.name-category", "The name has the wrong category here.");
                    return it->second;
                }
            }
            if (target.status == NameStatus::None) {
                const auto& shape = result.table[expected];
                if (shape.declaration) {
                    const auto it = index.members.find(*shape.declaration);
                    if (it != index.members.end() && !it->second.complete) return deferred;
                }
                return fail(entry->range, "type.unknown-name", "No binding for '" + std::string(word) + "' in this context.");
            }
            return deferred;
        }

        inline ID typeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) return type(file, *id);
            const auto id = std::get<ExprID>(operand);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&node.syntax)) return type(file, wrapped->type);
            if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return typeArgument(file, group->expression);
            if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && interner.text(literal->spelling) == "void")
                return result.table.primitive("void");
            if (std::holds_alternative<NameExpr>(node.syntax) || std::holds_alternative<PathExpr>(node.syntax))
                return resolved(use(file, id), true, deferred);
            // The parser preserves ambiguous type/value syntax until the parameter category is known.
            if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax); postfix && interner.text(postfix->operation) == "!")
                return result.table.wrap(TypeForm::Mutable, typeArgument(file, postfix->operand));
            if (const auto* array = std::get_if<IndexExpr>(&node.syntax); array && !array->slice)
                return arrayType(file, typeArgument(file, array->operand), array->index);
            if (const auto* range = std::get_if<RangeExpr>(&node.syntax); range && range->first && range->last)
                return rangeType(node.source, typeArgument(file, *range->first), typeArgument(file, *range->last), range->inclusive);
            if (const auto* fn = std::get_if<CallExpr>(&node.syntax)) {
                SemanticType shape{TypeForm::Function, {}, {typeArgument(file, fn->callee)}};
                for (const auto& arg : fn->arguments.items) {
                    if (!arg.value || arg.name || arg.expansion || arg.useDefault)
                        return fail(arg.at.source, "type.argument-type", "A function type requires parameter types here.");
                    auto value = *arg.value;
                    const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax);
                    const bool transfer = prefix && interner.text(prefix->operation) == "~";
                    shape.transfers.push_back(transfer);
                    shape.parts.push_back(typeArgument(file, transfer ? prefix->operand : value));
                }
                return callableType(std::move(shape));
            }
            return fail(node.source, "type.argument-type", "This compile-time argument must be a type.");
        }

        inline ID type(FileID file, TypeID id) {
            const Site key{file, id.index};
            auto& syntaxTypes = scope(ast(file).types[id.index].source).syntaxTypes;
            if (const auto found = syntaxTypes.find(key); found != syntaxTypes.end()) return found->second;
            auto resolvedType = readType(file, id);
            syntaxTypes.emplace(key, resolvedType);
            return resolvedType;
        }
        inline ID readType(FileID file, TypeID id) {
            const auto& node = ast(file).types[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorType>(syntax) || index.files.at(file)->hasError(node.source)) return error;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) {
                const auto name = interner.text(builtin->spelling);
                return name == "auto" ? inferred : result.table.primitive(name);
            }
            if (const auto* named = std::get_if<NamedType>(&syntax))
                return named->arguments ? deferred : resolved(use(file, id), true, deferred);
            if (const auto* path = std::get_if<PathType>(&syntax))
                return path->segment.arguments ? deferred : resolved(use(file, id), true, deferred);
            if (const auto* group = std::get_if<GroupType>(&syntax)) return type(file, group->type);
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(qual->qualifier);
                if (op != "!" && op != "?" && op != "*") return deferred;
                return result.table.wrap(op == "!" ? TypeForm::Mutable : op == "?" ? TypeForm::Nullable : TypeForm::Pointer,
                    typeArgument(file, qual->type));
            }
            if (const auto* range = std::get_if<RangeType>(&syntax)) {
                return rangeType(node.source, type(file, range->first), type(file, range->last), range->inclusive);
            }
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return result.table.wrap(TypeForm::Slice, typeArgument(file, slice->element));
            if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                auto element = typeArgument(file, array->element);
                if (array->inferLength) return result.table.wrap(TypeForm::Array, element);
                return array->length ? arrayType(file, element, *array->length) : deferred;
            }
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return signature(file, fn->result, fn->parameters, TypeForm::Function);
            if (const auto* fn = std::get_if<ClosureType>(&syntax); fn && fn->captures.empty())
                return signature(file, fn->result, fn->parameters, TypeForm::Closure);
            return deferred;
        }

        inline ID arrayType(FileID file, ID element, ExprID bound) {
            if (element == deferred || element == error) return element;
            const auto lengthType = expression(file, bound);
            const auto& shape = result.table[lengthType];
            if (shape.form == TypeForm::Primitive && !shape.name.starts_with('u'))
                return fail(ast(file).exprs[bound.index].source, "type.array-length", "An array length must be an unsigned integer.");
            if (lengthType == error) return error;
            const auto length = record(file, bound).constantBits;
            return length && shape.name.starts_with('u') ? result.table.wrap(TypeForm::Array, element, length) : deferred;
        }

        inline ID rangeType(SourceRange at, ID first, ID last, bool inclusive) {
            if (first == error || last == error) return error;
            if (first == deferred || last == deferred) return deferred;
            if (first != last || (!integerType(first) && result.table[first].form != TypeForm::Parameter))
                return fail(at, "type.range-bounds", "Both range bounds must have the same integer type.");
            return result.table.wrap(inclusive ? TypeForm::InclusiveRange : TypeForm::Range, first);
        }

        inline ID expression(FileID file, ExprID id, ID expected = deferred, bool exact = false) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            auto actual = expected == error || index.files.at(file)->hasError(at) ? error : infer(file, id, expected);
            return finish(file, id, actual, expected, exact);
        }

        inline ID finish(FileID file, ExprID id, ID actual, ID expected, bool exact) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            actual = result.table.valueType(actual);
            if (result.table[actual].name != "^" && !result.table.accepts(expected, actual, exact))
                actual = fail(at, "type.mismatch", "Expected " + result.table.spelling(expected) + ", got " + result.table.spelling(actual) + ".");
            auto& checked = record(file, id);
            checked.type = actual;
            checked.expected = expected;
            if (actual == error) checked.constantBits.reset();
            return actual;
        }

        inline std::optional<ID> variant(FileID file, ExprID id, ID expected, const Arguments* args = nullptr) {
            const auto* entry = use(file, id);
            if (!entry || !entry->name) return {};
            const DeclarationRef* ref = nullptr;
            if (entry->target.kind == "variant") ref = identity(entry);
            else if (std::holds_alternative<NameExpr>(ast(file).exprs[id.index].syntax) && result.table[expected].declaration) {
                const auto it = index.members.find(*result.table[expected].declaration);
                if (it == index.members.end()) return {};
                const auto member = it->second.names.find(*entry->name);
                if (member == it->second.names.end() || member->second.kind != "variant") return {};
                if (entry->target.status == NameStatus::Error) return error;
                if (entry->target.status != NameStatus::None)
                    return fail(entry->range, "type.ambiguous-variant", "Use the full variant path to distinguish it from the visible binding.");
                ref = std::get_if<DeclarationRef>(&*member->second.identity);
            }
            if (!ref) return {};
            const auto& enumeration = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            if (enumeration.parameters) return deferred;
            const auto& item = std::get<Variant>(enumeration.body.variants[ref->declarator]);
            if (item.payload) {
                if (!args || args->items.size() != 1 || !args->items[0].value || args->items[0].name || args->items[0].useDefault)
                    return fail(entry->range, "type.variant-payload", "Supply one positional payload for this variant.");
                expression(file, *args->items[0].value, type(ref->file, *item.payload));
            }
            else if (args) return fail(entry->range, "type.variant-payload", "Write a payload-free variant without parentheses.");
            return declarationType({ref->file, ref->declaration});
        }

        inline LiteralEvaluator literals(FileID file) { return {ast(file), interner, result, current, literalSubtrees.at(file)}; }

        inline bool integerType(ID id) const {
            const auto& shape = result.table[id];
            return shape.form == TypeForm::Primitive && TypeTable::width(shape.name) && !shape.name.starts_with('f');
        }

        inline ID rangeType(FileID file, const RangeExpr& range, ID bound) {
            const auto form = range.inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
            auto constants = literals(file);
            if (bound == deferred && range.first && range.last && constants.matches(*range.first) && constants.matches(*range.last))
                return result.table.wrap(form, constants.commonBounds(*range.first, *range.last));
            const bool inferFirst = bound == deferred && range.first && constants.matches(*range.first) && range.last;
            ID first = deferred, last = deferred;
            if (range.first && !inferFirst) first = expression(file, *range.first, bound);
            if (range.last) last = expression(file, *range.last, bound == deferred && integerType(first) && constants.matches(*range.last) ? first : bound);
            if (inferFirst) first = expression(file, *range.first, last);
            if (first == error || last == error) return error;
            if ((range.first && first == deferred) || (range.last && last == deferred)) return deferred;
            for (auto item : {range.first, range.last}) {
                if (item && !integerType(record(file, *item).type))
                    return fail(ast(file).exprs[item->index].source, "type.range-bounds", "A range bound must have an integer type.");
            }
            if (bound != deferred) return result.table.wrap(form, bound);
            if (!range.first) return result.table.wrap(form, last);
            if (!range.last) return result.table.wrap(form, first);
            if (result.table.accepts(first, last, false)) return result.table.wrap(form, first);
            if (result.table.accepts(last, first, false)) return result.table.wrap(form, last);
            return fail(ast(file).exprs[range.last->index].source, "type.range-bounds", "The range bounds have no common integer type.");
        }

        inline ID binaryType(FileID file, const BinaryExpr& binary) {
            const auto op = interner.text(binary.operation);
            const bool leftLiteral = literals(file).matches(binary.left);
            const bool rightLiteral = literals(file).matches(binary.right);
            auto left = leftLiteral ? deferred : expression(file, binary.left);
            auto right = rightLiteral ? deferred : expression(file, binary.right);
            if (left == error || right == error) return error;
            const auto known = leftLiteral ? right : left;
            if (result.table[known].form == TypeForm::Pointer && (op == "+" || op == "-")) {
                if (rightLiteral) return expression(file, binary.right) == error ? error : left;
                if (leftLiteral && op == "+") return expression(file, binary.left) == error ? error : right;
                return deferred;
            }
            if (result.table[known].form != TypeForm::Primitive || !TypeTable::width(result.table[known].name))
                return deferred;
            if (op == "<<" || op == ">>") {
                if (leftLiteral) left = expression(file, binary.left, known);
                if (result.table[left].name.starts_with('f')) return fail(ast(file).exprs[binary.left.index].source, "type.literal-integer", "The shifted operand must be an integer.");
                if (rightLiteral) right = expression(file, binary.right, result.table.primitive("u" + std::to_string(TypeTable::width(result.table[left].name))));
                if (left == error || right == error) return error;
                if (right == deferred) return deferred;
                if (!result.table[right].name.starts_with('u')) return fail(ast(file).exprs[binary.right.index].source, "type.literal-shift", "A typed shift count must be unsigned.");
                const auto count = record(file, binary.right).constantBits;
                if (count && *count >= TypeTable::width(result.table[left].name))
                    return fail(ast(file).exprs[binary.right.index].source, "type.literal-shift", "The shift count must be smaller than the operand width.");
                return left;
            }
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return deferred;
            if (leftLiteral) left = expression(file, binary.left, known);
            if (rightLiteral) right = expression(file, binary.right, known);
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            if (result.table[right].form != TypeForm::Primitive || !TypeTable::width(result.table[right].name)) return deferred;
            if ((op == "%" || op == "&" || op == "|" || op == "^") && (result.table[left].name.starts_with('f') || result.table[right].name.starts_with('f')))
                return fail(ast(file).exprs[binary.right.index].source, "type.literal-integer", "This operator requires integer operands.");
            if (result.table.accepts(left, right, false)) return left;
            if (result.table.accepts(right, left, false)) return right;
            return fail(ast(file).exprs[binary.right.index].source, "type.mismatch", "These numeric operands have no common type.");
        }

        inline ID infer(FileID file, ExprID id, ID expected) {
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            auto constants = literals(file);
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                const auto kind = literal->tokenKind;
                if (kind == TokenKind::Integer || kind == TokenKind::Float)
                    return constants.number(id, expected, NumericLiteral(token, kind == TokenKind::Float).suffix);
                if (kind == TokenKind::String || kind == TokenKind::Character)
                    return LiteralTyper{result.table, result.diagnostics, node.source}.quoted(token, kind == TokenKind::Character, expected);
                if (token == "void") {
                    if (result.table[expected].form == TypeForm::Nullable) return expected;
                    if (expected == deferred) return deferred;
                    return fail(node.source, "type.null-context", "The null value requires a nullable pointer or closure type.");
                }
                return resolved(use(file, id), false, expected);
            }
            if (constants.matches(id)) return constants.number(id, expected);
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax)) {
                if (const auto* name = std::get_if<NameExpr>(&syntax); name && name->arguments) return deferred;
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.arguments) return deferred;
                if (auto constructed = variant(file, id, expected)) return *constructed;
                return resolved(use(file, id), false, expected);
            }
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return expression(file, group->expression, expected);
            if (const auto* call = std::get_if<CallExpr>(&syntax)) return callType(file, id, *call, expected);
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax); lambda && lambda->captures.items.empty()) {
                const auto callable = signature(file, lambda->result, lambda->parameters, TypeForm::Closure);
                if (callable == error || callable == deferred) return callable;
                const auto& parts = result.table[callable].parts;
                for (std::size_t i = 0; i < lambda->parameters.items.size(); ++i) bind(lambda->parameters.items[i].name, parts[i + 1]);
                if (const auto* block = std::get_if<StmtID>(&lambda->body)) statement(file, *block, parts.front());
                else expression(file, std::get<ExprID>(lambda->body), parts.front());
                return callable;
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) return binaryType(file, *binary);
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) {
                const auto& shape = result.table[expected];
                const bool contextual = shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange;
                return rangeType(file, *range, contextual ? shape.parts.front() : deferred);
            }
            if (const auto* indexExpr = std::get_if<IndexExpr>(&syntax)) {
                const auto container = expression(file, indexExpr->operand);
                const auto& shape = result.table[container];
                if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice && shape.form != TypeForm::Pointer) return deferred;
                const auto offset = shape.form == TypeForm::Pointer ? deferred : result.table.primitive("usize");
                if (indexExpr->slice) {
                    if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[indexExpr->index.index].syntax)) {
                        const auto rangeID = rangeType(file, *range, offset);
                        record(file, indexExpr->index).type = rangeID;
                        if (rangeID == error) return error;
                    }
                    return result.table.wrap(TypeForm::Slice, shape.parts.front());
                }
                return expression(file, indexExpr->index, offset) == error ? error : shape.parts.front();
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                auto owner = expression(file, member->operand);
                if (member->dereference && result.table[owner].form == TypeForm::Pointer)
                    owner = result.table.valueType(result.table[owner].parts.front());
                if (member->member.name && result.table[owner].declaration) {
                    const auto it = index.members.find(*result.table[owner].declaration);
                    if (it != index.members.end()) {
                        const auto field = it->second.names.find(member->member.name->symbol);
                        if (field != it->second.names.end() && field->second.kind == "field")
                            return declarationType(std::get<DeclarationRef>(*field->second.identity));
                    }
                }
                return deferred;
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(prefix->operation);
                if (op == "dup" || op == "~") {
                    auto value = expression(file, prefix->operand, expected);
                    return op == "~" && expected == deferred ? result.table.primitive("void") : value;
                }
                if (op == "!") {
                    const auto type = expression(file, prefix->operand);
                    const auto& name = result.table[type].name;
                    if (type == error || name == "bool") return type;
                    if (TypeTable::width(name) && !name.starts_with('f')) return type;
                    return deferred;
                }
                if (op == "+" || op == "-") {
                    auto value = expression(file, prefix->operand);
                    const auto& shape = result.table[value];
                    if (value == error) return error;
                    if (shape.form != TypeForm::Primitive || !TypeTable::width(shape.name)) return deferred;
                    if (op == "-" && shape.name.front() == 'u')
                        return fail(node.source, "type.unsigned-negation", "Unary minus requires a signed integer or floating-point operand.");
                    return value;
                }
                return deferred;
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) {
                auto target = type(file, cast->target);
                if (target == inferred) target = expected;
                if (expression(file, cast->operand, constants.matches(cast->operand) ? target : deferred) == error) return error;
                return target;
            }
            if (const auto* construct = std::get_if<ConstructionExpr>(&syntax)) {
                auto target = typeArgument(file, construct->constructor);
                return expression(file, construct->initializer, target);
            }
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) {
                const auto& shape = result.table[expected];
                if (shape.form == TypeForm::Array) {
                    for (const auto& item : init->items)
                        if (item.value && !item.spread && !item.expansion) expression(file, *item.value, shape.parts.front());
                    return expected;
                }
                if (shape.declaration) {
                    const auto it = index.members.find(*shape.declaration);
                    if (it != index.members.end()) {
                        for (const auto& item : init->items) {
                            if (!item.field || !item.value || item.spread || item.expansion) continue;
                            const auto field = it->second.names.find(item.field->symbol);
                            if (field == it->second.names.end() || field->second.kind != "field") continue;
                            const auto ref = std::get<DeclarationRef>(*field->second.identity);
                            expression(file, *item.value, declarationType(ref));
                        }
                    }
                    return expected;
                }
                return deferred;
            }
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) {
                if (interner.text(assign->operation) == "=") {
                    const auto left = expression(file, assign->left);
                    if (left != deferred) expression(file, assign->right, left);
                }
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<ExprID>(&test->left);
                const auto* right = std::get_if<ExprID>(&test->right);
                if (left && right && constants.matches(*left) && constants.matches(*right))
                    return constants.compare(id, *left, *right, interner.text(test->operation));
                if (left && right && (constants.matches(*left) || constants.matches(*right))) {
                    const bool literalLeft = constants.matches(*left);
                    const auto other = expression(file, literalLeft ? *right : *left);
                    if (other == error) return error;
                    if (result.table[other].form == TypeForm::Primitive && TypeTable::width(result.table[other].name))
                        if (expression(file, literalLeft ? *left : *right, other) == error) return error;
                    return result.table.primitive("bool");
                }
                // The operands can also be types and reflection handles.
                for (auto operand : {test->left, test->right})
                    if (const auto* expr = std::get_if<ExprID>(&operand); expr && std::holds_alternative<CallExpr>(ast(file).exprs[expr->index].syntax))
                        expression(file, *expr);
                return result.table.primitive("bool");
            }
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (!branch->head.type) expression(file, branch->head.condition);
                const auto* yes = std::get_if<ExprID>(&branch->thenBranch);
                const auto* no = std::get_if<ExprID>(&branch->otherwise);
                auto a = yes ? expression(file, *yes, expected) : deferred;
                auto b = no ? expression(file, *no, expected) : deferred;
                if (a == error || b == error) return error;
                if (a == b) return a;
                if (expected != inferred && expected != deferred && a != deferred && b != deferred) return expected;
            }
            return deferred;
        }

        inline ExprID ungroup(FileID file, ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast(file).exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline const ComptimeArgumentList* typeArguments(FileID file, ExprID id) const {
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* name = std::get_if<NameExpr>(&node); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathExpr>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        // Runtime and compile-time argument lists share the positional and named slot rules.
        template<typename Arg, typename Params>
        inline std::optional<std::size_t> argumentSlot(const Arg& arg, std::size_t position, bool named,
            const Params* params, std::vector<bool>& supplied) {
            auto slot = position;
            if (named != arg.name.has_value()) {
                fail(arg.at.source, "type.argument-style", "Use either named or positional arguments throughout this list.");
                return {};
            }
            if (arg.name) {
                if (!params) {
                    fail(arg.name->at.source, "type.argument-name", "This callable has no parameter names.");
                    return {};
                }
                const auto it = std::ranges::find_if(params->items, [&](const auto& p) { return p.name && p.name->symbol == arg.name->symbol; });
                if (it == params->items.end()) {
                    fail(arg.name->at.source, "type.argument-name", "No parameter has this name.");
                    return {};
                }
                slot = static_cast<std::size_t>(it - params->items.begin());
            }
            if (slot >= supplied.size()) {
                fail(arg.at.source, "type.argument-count", "The call has too many arguments.");
                return {};
            }
            if (supplied[slot]) {
                fail(arg.at.source, "type.duplicate-argument", "This parameter already has an argument.");
                return {};
            }
            supplied[slot] = true;
            return slot;
        }

        inline bool distribute(const Arguments& args, const Parameters* params, std::size_t count, std::vector<std::size_t>& slots) {
            std::vector<bool> supplied(count);
            const bool named = !args.items.empty() && args.items.front().name.has_value();
            for (std::size_t i = 0; i < args.items.size(); ++i) {
                const auto& arg = args.items[i];
                const auto slot = argumentSlot(arg, i, named, params, supplied);
                if (!slot) return false;
                slots.push_back(*slot);
                if (arg.useDefault && (!params || params->items[*slot].defaults.empty())) {
                    fail(arg.at.source, "type.argument-default", "This parameter has no default value.");
                    return false;
                }
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (!supplied[i] && !(named && params && !params->items[i].defaults.empty())) {
                    fail(args.at.source, "type.argument-count", "The call is missing an argument.");
                    return false;
                }
            }
            return true;
        }

        enum struct ArgumentKind { Typed, Contextual, Quoted, GenericCall };
        enum struct DeductionMode { Final, Independent, WithDefaults };

        inline ArgumentKind argumentKind(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* lit = std::get_if<LiteralExpr>(&node)) {
                if (lit->tokenKind == TokenKind::Character || lit->tokenKind == TokenKind::String) return ArgumentKind::Quoted;
                if (interner.text(lit->spelling) == "void") return ArgumentKind::Contextual;
            }
            if (literals(file).matches(id) || std::holds_alternative<InitializerExpr>(node)) return ArgumentKind::Contextual;
            auto name = id;
            if (const auto* call = std::get_if<CallExpr>(&node)) {
                name = ungroup(file, call->callee);
                if (const auto* ref = identity(use(file, name)); ref && generics.contains({ref->file, ref->declaration.index}))
                    return ArgumentKind::GenericCall;
            }
            if (std::holds_alternative<NameExpr>(ast(file).exprs[name.index].syntax)) {
                const auto* entry = use(file, name);
                if (entry && entry->target.status == NameStatus::None) return ArgumentKind::Contextual;
            }
            return ArgumentKind::Typed;
        }

        inline ID attachInstance(FileID file, ExprID id, ExprID callee, DeclarationRef ref, const std::vector<ID>& args, ID signature) {
            const auto key = std::make_pair(Site{ref.file, ref.declaration.index}, args);
            auto found = instanceIDs.find(key);
            if (found == instanceIDs.end()) {
                const auto site = ast(file).exprs[id.index].source;
                std::optional<std::size_t> parent;
                if (current && current->contains(site)) parent = currentID;
                std::size_t recursiveDepth = 0;
                for (auto ancestor = parent; ancestor; ancestor = result.instances[*ancestor].parent) {
                    const auto& caller = result.instances[*ancestor];
                    if (caller.source.file == ref.file && caller.declaration == ref.declaration && ++recursiveDepth == 64)
                        return fail(site, "type.instantiation-depth", "This recursive call keeps creating distinct function instantiations.");
                }
                found = instanceIDs.emplace(key, result.instances.size()).first;
                result.instances.push_back({ast(ref.file).decls[ref.declaration.index].source, ref.declaration, args, signature, parent});
            }
            record(file, callee) = {signature, {}, {}, found->second};
            record(file, id).instance = found->second;
            return result.table[signature].parts.front();
        }

        inline ID nestedCallType(FileID file, ExprID id, DeductionMode mode) {
            id = ungroup(file, id);
            const auto& call = std::get<CallExpr>(ast(file).exprs[id.index].syntax);
            const auto actual = callType(file, id, call, deferred, mode);
            if (actual != deferred) record(file, id).type = actual;
            return actual;
        }

        inline ID genericCall(FileID file, ExprID id, const CallExpr& call, ID expected, DeclarationRef ref,
            const FunctionDecl& fn, const GenericFunction& generic, DeductionMode mode) {
            if (generic.signature == deferred || generic.signature == error) return generic.signature;
            const auto callee = ungroup(file, call.callee);
            const auto& params = *fn.comptimeParameters;
            std::vector<ID> types(params.items.size(), deferred);
            std::vector<bool> fixed(types.size());
            if (const auto* list = typeArguments(file, callee)) {
                bool named = false;
                for (std::size_t i = 0; i < list->items.size(); ++i) {
                    const auto* arg = std::get_if<ComptimeArgument>(&list->items[i]);
                    if (!arg || arg->expansion) return deferred;
                    if (!i) named = arg->name.has_value();
                    const auto slot = argumentSlot(*arg, i, named, &params, fixed);
                    if (!slot) return error;
                    if (arg->useDefault) {
                        if (params.items[*slot].defaults.empty())
                            return fail(arg->at.source, "type.argument-default", "This type parameter has no default.");
                    }
                    else if (arg->value) {
                        types[*slot] = typeArgument(file, *arg->value);
                        if (types[*slot] == error || types[*slot] == deferred) return types[*slot];
                    }
                }
            }

            std::vector<std::size_t> slots;
            if (!distribute(call.arguments, &fn.parameters, fn.parameters.items.size(), slots)) return error;
            const auto& patterns = result.table[generic.signature].parts;
            struct Input {
                ExprID id;
                ID pattern;
                ArgumentKind kind;
                std::optional<ID> actual{};
            };
            std::vector<Input> inputs;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                if (const auto value = call.arguments.items[i].value)
                    inputs.push_back({*value, result.table.valueType(patterns[slots[i] + 1]), argumentKind(file, *value)});
            }
            const auto deduce = [&](Input& input, ID actual, const std::vector<bool>& locked) {
                if (actual == error) return false;
                const auto match = generic.match(result.table, input.pattern, actual, types, locked);
                if (match == GenericFunction::Match::Success) return true;
                const auto at = ast(file).exprs[input.id.index].source;
                if (match == GenericFunction::Match::Conflict)
                    fail(at, "type.deduction-conflict", "The arguments deduce different types for the same type parameter.");
                else
                    fail(at, "type.mismatch", "Expected " + result.table.spelling(input.pattern) + ", got " + result.table.spelling(actual) + ".");
                return false;
            };
            const auto explicitTypes = types;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Typed) continue;
                const auto context = generic.substitute(result.table, input.pattern, explicitTypes);
                input.actual = expression(file, input.id, context, true);
                if (!deduce(input, *input.actual, fixed)) return error;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall) continue;
                const auto actual = nestedCallType(file, input.id, DeductionMode::Independent);
                if (actual == deferred) continue;
                input.actual = actual;
                if (!deduce(input, actual, fixed)) return error;
            }
            if (mode == DeductionMode::Independent && std::ranges::find(types, deferred) != types.end()) return deferred;
            auto locked = fixed;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            if (expected != inferred && expected != deferred) {
                const auto match = generic.match(result.table, result.table.valueType(patterns.front()), expected, types, locked, true);
                if (match == GenericFunction::Match::Conflict)
                    return fail(ast(file).exprs[id.index].source, "type.deduction-conflict", "The expected return type gives conflicting type arguments.");
            }
            // Explicit auto selects a default even when the call has another source of type information.
            for (std::size_t i = 0; i < types.size(); ++i)
                if (fixed[i] && types[i] == deferred) types[i] = generic.substitute(result.table, generic.defaults[i], types);
            const auto contextualTypes = types;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Quoted || generic.substitute(result.table, input.pattern, contextualTypes) != deferred) continue;
                const auto actual = expression(file, input.id);
                if (!deduce(input, actual, locked)) return error;
                input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall || input.actual || generic.substitute(result.table, input.pattern, types) != deferred) continue;
                // With no outer context, an inner call may still have a natural string type or a default of its own.
                const auto actual = nestedCallType(file, input.id, DeductionMode::WithDefaults);
                if (actual == deferred) continue;
                input.actual = actual;
                if (!deduce(input, actual, locked)) return error;
            }
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] == deferred) types[i] = generic.substitute(result.table, generic.defaults[i], types);
                if (types[i] == error) return error;
                if (types[i] == deferred && mode != DeductionMode::Final) return deferred;
                if (types[i] == deferred)
                    return fail(ast(file).exprs[id.index].source, "type.deduction-missing",
                        "Supply a type argument for '" + std::string(interner.text(params.items[i].name->symbol)) + "'.");
            }
            const auto signature = generic.substitute(result.table, generic.signature, types);
            bool valid = true;
            for (const auto& input : inputs) {
                const auto want = generic.substitute(result.table, input.pattern, types);
                const auto actual = input.actual ? finish(file, input.id, *input.actual, want, true) : expression(file, input.id, want, true);
                if (actual == error) valid = false;
            }
            return valid ? attachInstance(file, id, call.callee, ref, types, signature) : error;
        }

        inline ID callType(FileID file, ExprID id, const CallExpr& call, ID expected, DeductionMode mode = DeductionMode::Final) {
            const auto calleeID = ungroup(file, call.callee);
            const auto* entry = use(file, calleeID);
            if (const auto constructed = variant(file, calleeID, expected, &call.arguments)) {
                record(file, call.callee) = {*constructed, expected};
                return *constructed;
            }
            if (std::ranges::any_of(call.arguments.items, [](const Argument& a) { return a.expansion; })) return deferred;
            const Parameters* params = nullptr;
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                if (const auto* fn = std::get_if<FunctionDecl>(&decl)) {
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    if (generic != generics.end()) return genericCall(file, id, call, expected, *ref, *fn, generic->second, mode);
                    if (!fn->comptimeParameters && typeArguments(file, calleeID))
                        return fail(ast(file).exprs[calleeID.index].source, "type.argument-count", "This function has no compile-time parameters.");
                    params = &fn->parameters;
                }
            }
            const auto callee = expression(file, call.callee);
            if (callee == deferred || callee == error) return callee;
            const auto& shape = result.table[callee];
            if (shape.form != TypeForm::Function && shape.form != TypeForm::Closure)
                return fail(ast(file).exprs[call.callee.index].source, "type.not-callable", "A value of type " + result.table.spelling(callee) + " cannot be called.");
            std::vector<std::size_t> slots;
            if (!distribute(call.arguments, params, shape.parts.size() - 1, slots)) return error;
            for (std::size_t i = 0; i < slots.size(); ++i)
                if (const auto value = call.arguments.items[i].value) expression(file, *value, shape.parts[slots[i] + 1], true);
            return shape.parts.front();
        }

        inline ID destructuredField(const NameIndex::TypeMembers& members, const SpelledName& field) {
            const auto found = members.names.find(field.symbol);
            if (found == members.names.end() && !members.complete) return deferred;
            const auto spelling = std::string(interner.text(field.symbol));
            if (found == members.names.end() || found->second.kind != "field")
                return fail(field.at.source, "type.destructuring-field", "The source type has no field named '" + spelling + "'.");
            if (!members.fieldVisible(field.symbol, field.at.source, interner))
                return fail(field.at.source, "type.private-field", "Field '" + spelling + "' is private here.");
            return declarationType(std::get<DeclarationRef>(*found->second.identity));
        }

        inline void namedDestructuring(FileID file, const DestructuringStmt& stmt) {
            const auto owner = expression(file, stmt.initializer);
            const auto& shape = result.table[owner];
            const NameIndex::TypeMembers* members = nullptr;
            auto unknown = owner == error ? error : deferred;
            if (shape.form == TypeForm::Nominal && shape.declaration) {
                const auto& [source, id] = *shape.declaration;
                if (std::holds_alternative<TypeDecl>(ast(source).decls[id].syntax)) {
                    const auto found = index.members.find(*shape.declaration);
                    if (found == index.members.end()) return;
                    members = &found->second;
                }
            }
            if (!members && owner != deferred && owner != error)
                unknown = fail(ast(file).exprs[stmt.initializer.index].source, "type.destructuring-source", "Named destructuring requires a compound value.");
            for (const auto& slot : stmt.bindings) {
                const auto [name, field] = stmt.names(slot);
                if (!name) continue;
                auto value = members && field ? result.table.valueType(destructuredField(*members, *field)) : unknown;
                bind(*name, stmt.mutableBindings ? result.table.wrap(TypeForm::Mutable, value) : value);
            }
        }

        inline void statement(FileID file, StmtID id, ID returns) {
            const auto& node = ast(file).stmts[id.index];
            const auto& syntax = node.syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax)) {
                for (auto item : block->statements) statement(file, item, returns);
            }
            else if (const auto* decl = std::get_if<DeclarationStmt>(&syntax)) declaration(file, decl->declaration, true);
            else if (const auto* unpack = std::get_if<DestructuringStmt>(&syntax); unpack && !unpack->positional) namedDestructuring(file, *unpack);
            else if (const auto* ret = std::get_if<ReturnStmt>(&syntax)) {
                if (result.table[returns].name == "^")
                    fail(node.source, "type.noreturn", "A function returning ^ cannot return.");
                else if (ret->value) expression(file, *ret->value, returns);
                else if (returns != deferred && returns != error && result.table[returns].name != "void")
                    fail(node.source, "type.return-value", "A return value of type " + result.table.spelling(returns) + " is required.");
            }
            else if (const auto* body = std::get_if<ExpressionBodyStmt>(&syntax)) expression(file, body->expression, returns);
            else if (const auto* stmt = std::get_if<ExpressionStmt>(&syntax)) expression(file, stmt->expression);
            else if (const auto* branch = std::get_if<IfStmt>(&syntax)) {
                if (!branch->head.type) expression(file, branch->head.condition);
                statement(file, branch->thenBranch, returns);
                if (branch->otherwise) statement(file, *branch->otherwise, returns);
            }
            else if (const auto* loop = std::get_if<ForStmt>(&syntax)) {
                if (loop->head) {
                    if (const auto* c = std::get_if<CStyleFor>(&*loop->head)) {
                        if (c->initializer) std::visit([&](auto init) {
                            if constexpr (std::is_same_v<decltype(init), DeclID>) declaration(file, init, true);
                            else expression(file, init);
                        }, *c->initializer);
                        expression(file, c->condition);
                        if (c->step) expression(file, *c->step);
                    }
                    else if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head)) {
                        if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[iterator->iterable.index].syntax)) {
                            auto item = iterator->type ? result.table.valueType(type(file, *iterator->type)) : deferred;
                            const auto value = rangeType(file, *range, item == inferred ? deferred : item);
                            record(file, iterator->iterable).type = value;
                            const auto& shape = result.table[value];
                            if (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange) bind(iterator->name, shape.parts.front());
                        }
                    }
                    else if (const auto* range = std::get_if<RangeFor>(&*loop->head)) expression(file, range->range);
                }
                statement(file, loop->body, returns);
            }
        }

        inline void functionBody(FileID file, const FunctionDecl& fn, ID callable) {
            const auto& parts = result.table[callable].parts;
            for (std::size_t i = 0; i < fn.parameters.items.size(); ++i) {
                const auto& param = fn.parameters.items[i];
                bind(param.name, parts[i + 1]);
                for (auto value : param.defaults) expression(file, value, parts[i + 1]);
            }
            if (fn.body) statement(file, *fn.body, parts.front());
        }

        inline void declaration(FileID file, DeclID id, bool body) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            const DeclarationRef ref{file, id};
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) declaration(file, exported->declaration, body);
            else if (const auto* member = std::get_if<MemberDecl>(&syntax)) declaration(file, member->declaration, body);
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) bind(alias->name, declarationType(ref));
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                bind(record->name, declarationType(ref));
                if (!record->parameters && !record->condition)
                    for (auto child : record->body.members) declaration(file, child, body);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                bind(enumeration->name, declarationType(ref));
                if (!enumeration->parameters && !enumeration->condition && !enumeration->trait)
                    for (auto child : enumeration->body.members) declaration(file, child, body);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                const auto callable = declarationType(ref);
                bind(fn->name, callable);
                if (!body || callable == deferred || callable == error) return;
                functionBody(file, *fn, callable);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) continue;
                    auto declaredType = declarationType({file, id, i});
                    bind(item.name, declaredType);
                    if (body && scope(ast(file).decls[id.index].source).initialized.insert({file, id.index, i}).second && declaredType != deferred)
                        expression(file, item.initializer, declaredType);
                }
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                for (const auto& field : fields->fields) {
                    auto fieldType = declarationType(ref);
                    bind(field.name, fieldType);
                    if (body && field.initializer && fieldType != deferred) expression(file, *field.initializer, fieldType);
                }
            }
        }
    };
} // namespace AOO