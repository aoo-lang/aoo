#pragma once

#include <bit>
#include <charconv>
#include <cstdint>

#include "ExpressionContext.hpp"
#include "types/LiteralTyper.hpp"

namespace AOO::LSP {
    struct ExpressionHovers : ExpressionContext {
        using ExpressionContext::ExpressionContext;

        inline std::optional<Frontend::SourceRange> token(std::size_t begin, std::size_t end, std::string_view word = {}) const {
            auto it = std::ranges::lower_bound(result.tokens, begin, {}, &Frontend::SourceRange::begin);
            for (; it != result.tokens.end() && it->end <= end; ++it)
                if (word.empty() || declarations.text(*it) == word) return *it;
            return {};
        }

        inline void show(Frontend::SourceRange at, const Results& lines, std::string docs) {
            auto code = hover.format(lines);
            if (code.empty()) return;
            result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(code), std::move(docs)});
        }

        inline void each(Frontend::ExprID id, auto visit) const {
            if (instances[id.index].empty()) visit(nullptr, checked(id, nullptr));
            else
                for (const auto& [instance, value] : instances[id.index]) visit(instance, *value);
        }

        inline void traitQuery(Frontend::ExprID id, const Frontend::TraitQueryExpr& query) {
            const auto at = token(source(ast, query.trait).end, source(ast, query.subject).begin, "in");
            if (!at) return;
            Results lines;
            each(id, [&](Instance instance, const Frontend::TypedExpression& value) {
                const auto& type = table[value.type];
                if (!value.constantBits) return;
                if (type.name == "bool" || type.name == "trait query" || table[value.expected].name == "bool" || !*value.constantBits) {
                    lines.add(declarations.text(ast.exprs[id.index].source), *value.constantBits ? "true" : "false", instance);
                    return;
                }
                if (type.form != Frontend::TypeForm::TraitImplementation) return;
                auto subject = type.parts[0];
                if (table[subject].form == Frontend::TypeForm::TraitSelf && instance && instance->owner) subject = *instance->owner;
                auto owner = hover.spelling(subject);
                auto trait = hover.spelling(type.parts[1]);
                if (!owner.empty() && !trait.empty()) lines.add({}, "trait " + trait + " in " + owner, instance);
            });
            show(*at, lines, {});
        }

        inline void packAccess(Frontend::ExprID id) {
            const auto& node = ast.exprs[id.index];
            Results lines;
            std::optional<Frontend::SourceRange> at;
            if (const auto* definition = definitionFacts[id.index]) {
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax); index && definition->packElement) {
                    at = token(ast.exprs[index->operand.index].source.end, node.source.end, "[");
                    lines.add(declarations.text(node.source), symbolicArgument(definition->constantValue.value_or(definition->type)), nullptr);
                }
                else if (const auto* path = std::get_if<Frontend::PathExpr>(&node.syntax); path && path->segment.name
                    && definition->builtin == "pack-length" && definition->constantBits) {
                    at = path->segment.name->at.source;
                    lines.add(declarations.text(node.source), std::to_string(*definition->constantBits), nullptr);
                }
                if (at && !lines.groups.empty()) return show(*at, lines, {});
            }
            each(id, [&](Instance instance, const Frontend::TypedExpression& value) {
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax); index && value.packElement) {
                    at = token(ast.exprs[index->operand.index].source.end, node.source.end, "[");
                    lines.add(declarations.text(node.source), hover.argumentSpelling(value.constantValue.value_or(value.type)), instance);
                } else if (const auto* path = std::get_if<Frontend::PathExpr>(&node.syntax); path && path->segment.name
                    && value.builtin == "pack-length" && value.constantBits) {
                    at = path->segment.name->at.source;
                    lines.add(declarations.text(node.source), std::to_string(*value.constantBits), instance);
                }
            });
            if (at) show(*at, lines, {});
        }

        inline void packExpansion(const Frontend::Argument& arg) {
            if (!arg.expansion || !arg.value) return;
            const auto pattern = ast.exprs[arg.value->index].source;
            const auto at = token(arg.at.source.begin, pattern.begin, "...");
            if (!at) return;
            if (showPackDeclaration(*arg.value, arg.at.source, *at)) return;
            std::vector<std::pair<Instance, std::vector<ID>>> types;
            for (const auto& [caller, value] : instances[arg.value->index]) {
                if (!hover.complete(value->type)) continue;
                if (types.empty() || types.back().first != caller) types.emplace_back(caller, std::vector<ID>{});
                types.back().second.push_back(value->type);
            }
            if (const auto empty = emptyExpansions.find(arg.at.source.begin); empty != emptyExpansions.end())
                for (auto instance : empty->second) types.emplace_back(instance, std::vector<ID>{});
            Results lines;
            const auto limit = hoverDisplayLimits.packElements;
            for (const auto& [caller, elements] : types) {
                auto text = std::string("(pack");
                for (std::size_t i = 0; i < std::min(limit, elements.size()); ++i) {
                    text += i == 0 ? " " : ", ";
                    text += hover.spelling(elements[i]);
                }
                if (elements.size() > limit) text += ", ... " + std::to_string(elements.size() - limit) + " more";
                lines.add(declarations.text(pattern), text + ')', caller);
            }
            show(*at, lines, {});
        }

        inline bool showPackDeclaration(Frontend::TypeOrExpr expression, Frontend::SourceRange expansion, Frontend::SourceRange at) {
            const auto* pack = expandedPack(expression, expansion);
            if (!pack) return false;
            auto signature = pack->signature;
            if (signature.starts_with("(view) ")) signature.erase(0, 7);
            else if (signature.starts_with("(local) ")) signature.erase(0, 8);
            else if (signature.starts_with("(comptime) ")) signature.erase(0, 11);
            result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(signature)});
            return true;
        }

        inline void comptimeExpansion(const Frontend::ComptimeArgumentList* args) {
            if (!args) return;
            for (const auto& item : args->items) {
                const auto* arg = std::get_if<Frontend::ComptimeArgument>(&item);
                if (!arg || !arg->expansion || !arg->value) continue;
                const auto pattern = source(ast, *arg->value);
                const auto at = token(arg->at.source.begin, pattern.begin, "...");
                if (!at || showPackDeclaration(*arg->value, arg->at.source, *at)) continue;
                const auto* expr = std::get_if<Frontend::ExprID>(&*arg->value);
                std::map<Instance, std::vector<std::string>> values;
                auto append = [&](Instance instance, auto spelling) {
                    auto& pack = values[instance];
                    if (pack.size() >= hoverDisplayLimits.packElements + 1) return;
                    auto text = spelling();
                    if (!text.empty()) pack.push_back(std::move(text));
                };
                if (const auto types = comptimeTypeExpansions.find(pattern.begin); types != comptimeTypeExpansions.end()) {
                    for (const auto& [instance, type] : types->second) append(instance, [&] { return hover.spelling(type); });
                }
                else if (expr) {
                    for (const auto& [instance, value] : instances[expr->index]) append(instance, [&] {
                        return value->constantValue ? hover.argumentSpelling(*value->constantValue)
                            : value->constantBits ? number(hover.spelling(value->type), *value->constantBits) : hover.spelling(value->type);
                    });
                }
                Results lines;
                if (const auto empty = emptyExpansions.find(arg->at.source.begin); empty != emptyExpansions.end())
                    for (auto instance : empty->second) lines.add(declarations.text(pattern), "(pack)", instance);
                for (const auto& [instance, elements] : values) {
                    if (elements.empty()) continue;
                    std::string text = "(pack";
                    for (std::size_t i = 0; i < std::min(elements.size(), hoverDisplayLimits.packElements); ++i)
                        text += (i ? ", " : " ") + elements[i];
                    if (elements.size() > hoverDisplayLimits.packElements) text += ", ...";
                    lines.add(declarations.text(pattern), text + ')', instance);
                }
                show(*at, lines, {});
            }
        }

        static inline std::string bounds(bool inclusive) {
            return inclusive ? "Includes start and end." : "Includes start, excludes end.";
        }

        inline void rangeType(const Frontend::RangeType& range, Frontend::SourceRange at) {
            const auto op = token(ast.types[range.first.index].source.end, ast.types[range.last.index].source.begin, range.inclusive ? "..=" : "..");
            if (!op) return;
            Results lines;
            const auto type = declarations.text(at);
            lines.add({}, type, nullptr);
            show(*op, lines, bounds(range.inclusive));
        }

        inline std::optional<Frontend::TypeID> typeSyntax(Frontend::TypeOrExpr part) const {
            if (const auto* type = std::get_if<Frontend::TypeID>(&part)) return *type;
            const auto* wrapped = std::get_if<Frontend::TypeOperandExpr>(&ast.exprs[ungroup(std::get<Frontend::ExprID>(part)).index].syntax);
            return wrapped ? std::optional{wrapped->type} : std::nullopt;
        }

        inline const Frontend::TypeSyntax* ungroupedTypeSyntax(Frontend::TypeOrExpr part) const {
            auto type = typeSyntax(part);
            if (!type) return nullptr;
            while (const auto* group = std::get_if<Frontend::GroupType>(&ast.types[type->index].syntax)) type = group->type;
            return &ast.types[type->index].syntax;
        }

        inline bool wholeTypePack(Frontend::TypeOrExpr part) const {
            const auto* expr = std::get_if<Frontend::ExprID>(&part);
            const auto* use = declarations.primary(ast.file, expr ? Frontend::TypeOrExpr{ungroup(*expr)} : part);
            return use && use->target.kind == "pack" && !use->expansion;
        }

        inline bool typePackIndex(const Frontend::ArrayType& array) const {
            return array.length && wholeTypePack(array.element);
        }

        inline void typeConstructors() {
            // Only postfix constructors and grouping extend a qualifier's type.
            // Callable parameters, captures and iterator endpoints start their own chains.
            std::vector<std::optional<Frontend::TypeOrExpr>> parents(ast.types.size()), expressionParents(ast.exprs.size());
            const auto parent = [&](Frontend::TypeOrExpr part) -> std::optional<Frontend::TypeOrExpr>& {
                if (const auto id = typeSyntax(part)) return parents[id->index];
                return expressionParents[ungroup(std::get<Frontend::ExprID>(part)).index];
            };
            for (std::size_t i = 0; i < ast.types.size(); ++i) {
                const auto link = [&](Frontend::TypeOrExpr part) { parent(part) = Frontend::TypeID{i}; };
                const auto& syntax = ast.types[i].syntax;
                if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) link(group->type);
                else if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&syntax)) link(qualifier->type);
                else if (const auto* array = std::get_if<Frontend::ArrayType>(&syntax); array && !typePackIndex(*array)) link(array->element);
                else if (const auto* slice = std::get_if<Frontend::SliceType>(&syntax)) link(slice->element);
            }
            for (auto i : ambiguousTypeConstructors) {
                const auto& syntax = ast.exprs[i].syntax;
                if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&syntax)) parent(postfix->operand) = Frontend::ExprID{i};
                else if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax)) parent(index->operand) = Frontend::ExprID{i};
            }
            const auto endToken = [&](Frontend::SourceRange at, std::string_view word) -> std::optional<Frontend::SourceRange> {
                return at.end - at.begin >= word.size() ? token(at.end - word.size(), at.end, word) : std::nullopt;
            };
            const auto quoted = [&](Frontend::SourceRange at) {
                auto value = declarations.text(at);
                if (!result.markdown || value.empty()) return value;
                std::string fence = "`";
                while (value.contains(fence)) fence += '`';
                const auto padding = value.starts_with('`') || value.ends_with('`') ? " " : "";
                return fence + padding + value + padding + fence;
            };
            const auto pointer = [&](const Frontend::TypeSyntax* syntax) {
                const auto* qualifier = syntax ? std::get_if<Frontend::QualifierType>(syntax) : nullptr;
                return qualifier && session.names.text(qualifier->qualifier) == "*";
            };
            const auto put = [&](std::optional<Frontend::SourceRange> sign, Frontend::SourceRange type, const std::string& docs) {
                if (sign) result.hovers.try_emplace(sign->begin, Navigation::Hover{*sign, declarations.text(type), docs});
            };
            const auto parameters = [&](Frontend::SourceRange at, Frontend::SourceRange type, const std::string& docs) {
                put(token(at.begin, std::min(at.end, at.begin + 1), "("), type, docs);
                put(endToken(at, ")"), type, docs);
            };
            const auto arrayHover = [&](Frontend::SourceRange at, Frontend::SourceRange element, std::optional<Frontend::ExprID> length, bool inferLength) {
                auto docs = "Array of " + quoted(element) + " elements";
                if (inferLength) docs += " with length inferred from context";
                else if (length) docs += " with length " + quoted(ast.exprs[length->index].source);
                docs += '.';
                put(token(element.end, at.end, "["), at, docs);
                put(endToken(at, "]"), at, docs);
            };
            const auto mutableType = [&](std::optional<Frontend::SourceRange> mark, Frontend::TypeOrExpr part, Frontend::TypeOrExpr type) {
                if (!mark) return;
                auto outer = parent(type);
                while (outer) {
                    const auto id = typeSyntax(*outer);
                    if (!id || !std::holds_alternative<Frontend::GroupType>(ast.types[id->index].syntax)) break;
                    outer = parent(*outer);
                }
                const auto* enclosing = outer ? ungroupedTypeSyntax(*outer) : nullptr;
                const auto* base = ungroupedTypeSyntax(part);
                if (const auto* nullable = base ? std::get_if<Frontend::QualifierType>(base) : nullptr;
                    nullable && session.names.text(nullable->qualifier) == "?") base = ungroupedTypeSyntax(nullable->type);
                const char* subject = "the value";
                if (pointer(enclosing)) subject = "the pointed-to value";
                else if (enclosing && std::holds_alternative<Frontend::SliceType>(*enclosing)) subject = "the elements of the slice";
                else if (pointer(base)) subject = "the pointer itself";
                else if (base && std::holds_alternative<Frontend::SliceType>(*base)) subject = "the slice itself";
                else if (const auto* array = base ? std::get_if<Frontend::ArrayType>(base) : nullptr; array && !typePackIndex(*array)) subject = "the array";
                else if (const auto* expr = std::get_if<Frontend::ExprID>(&part)) {
                    const auto id = ungroup(*expr);
                    if (ambiguousTypeConstructors.contains(id.index) && std::holds_alternative<Frontend::IndexExpr>(ast.exprs[id.index].syntax))
                        subject = "the array";
                }
                const auto docs = "Makes " + std::string(subject) + " mutable: " + quoted(source(ast, part)) + ".";
                while (const auto root = parent(type)) type = *root;
                put(mark, source(ast, type), docs);
            };
            for (std::size_t i = 0; i < ast.types.size(); ++i) {
                const auto& node = ast.types[i];
                if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&node.syntax)) {
                    const auto word = session.names.text(qualifier->qualifier);
                    const auto part = source(ast, qualifier->type);
                    const auto mark = token(part.end, node.source.end, word);
                    if (!mark) continue;
                    if (word == "*") put(mark, node.source, "Pointer to " + quoted(part) + ".");
                    else if (word == "?") {
                        const auto* base = ungroupedTypeSyntax(qualifier->type);
                        const auto* closure = base ? std::get_if<Frontend::ClosureType>(base) : nullptr;
                        const auto kind = pointer(base) ? "the pointer" : closure && closure->captures.empty() ? "the closure without captures" : "the type";
                        put(mark, node.source, "Makes " + std::string(kind) + " nullable: " + quoted(part) + ".");
                    }
                    else if (word == "!") mutableType(mark, qualifier->type, Frontend::TypeID{i});
                }
                else if (const auto* array = std::get_if<Frontend::ArrayType>(&node.syntax)) {
                    if (typePackIndex(*array)) continue;
                    arrayHover(node.source, source(ast, array->element), array->length, array->inferLength);
                }
                else if (const auto* slice = std::get_if<Frontend::SliceType>(&node.syntax)) {
                    const auto element = source(ast, slice->element);
                    const auto docs = "Slice of " + quoted(element) + " elements.";
                    put(token(element.end, node.source.end, "["), node.source, docs);
                    put(endToken(node.source, "]"), node.source, docs);
                }
                else if (const auto* function = std::get_if<Frontend::FunctionType>(&node.syntax))
                    parameters(function->parameters.at.source, node.source, "Parameter list of the function type.");
                else if (const auto* closure = std::get_if<Frontend::ClosureType>(&node.syntax)) {
                    const auto result = ast.types[closure->result.index].source;
                    const auto lastCapture = closure->captures.empty() ? node.source.begin : ast.types[closure->captures.back().index].source.end;
                    put(token(node.source.begin, result.begin, "["), node.source, "Capture list of the closure type.");
                    put(token(lastCapture, result.begin, "]"), node.source, "Capture list of the closure type.");
                    parameters(closure->parameters.at.source, node.source, "Parameter list of the closure type.");
                }
                else if (const auto* iterator = std::get_if<Frontend::IteratorType>(&node.syntax)) {
                    const auto yielded = source(ast, iterator->yielded);
                    const auto returned = ast.types[iterator->returned.index].source;
                    put(token(yielded.end, returned.begin, "~>"), node.source, "Yield type " + quoted(yielded) + ", return type " + quoted(returned) + ".");
                }
            }
            for (auto i : ambiguousTypeConstructors) {
                const auto& node = ast.exprs[i];
                if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&node.syntax))
                    mutableType(token(source(ast, postfix->operand).end, node.source.end, "!"), postfix->operand, Frontend::ExprID{i});
                else if (const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax))
                    arrayHover(node.source, source(ast, index->operand), index->index, false);
                else if (const auto* call = std::get_if<Frontend::CallExpr>(&node.syntax))
                    parameters(call->arguments.at.source, node.source, "Parameter list of the function type.");
            }
        }

        inline void rangeValue(Frontend::ExprID id, const Frontend::RangeExpr& range, Frontend::LiteralEvaluator& evaluator) {
            const auto at = ast.exprs[id.index].source;
            const auto sign = range.inclusive ? "..=" : "..";
            auto op = token(range.first ? ast.exprs[range.first->index].source.end : at.begin, at.end, sign);
            if (!op) return;
            const auto slice = slices.find(id.index);
            auto docs = bounds(range.inclusive);
            auto declared = context(id);
            if (declared.empty() && range.first && range.last) {
                auto a = operandType(*range.first), b = operandType(*range.last);
                if (auto it = literalContexts.find(range.first->index); a.empty() && it != literalContexts.end()) a = it->second;
                if (auto it = literalContexts.find(range.last->index); b.empty() && it != literalContexts.end()) b = it->second;
                if (a.empty() && evaluator.matches(*range.first)) a = b;
                if (b.empty() && evaluator.matches(*range.last)) b = a;
                if (!a.empty() && a == b) declared = a + sign + b;
                if (declared.empty() && naturalLiterals.contains(range.first->index) && naturalLiterals.contains(range.last->index))
                    if (const auto& type = naturalLiterals.at(range.first->index); !type.empty()) declared = type + sign + type;
            }
            if (slice != slices.end()) {
                const auto base = slice->second;
                if (!range.first) docs += "\n\nstart = 0";
                if (!range.last) {
                    auto end = declarations.text(ast.exprs[base.index].source) + ".len()";
                    const auto type = written(base);
                    if (type.ends_with(']') && !type.ends_with("[]") && type.contains('[') && !type.ends_with("[auto]"))
                        end = type.substr(type.rfind('[') + 1, type.size() - type.rfind('[') - 2);
                    if (!end.empty()) docs += "\n\nend = " + end;
                }
            }
            Results lines;
            // A match pattern records checked expressions for its bounds, but
            // not for the range itself. Follow their instances in that case.
            const bool literals = range.first && range.last && evaluator.matches(*range.first) && evaluator.matches(*range.last);
            const auto facts = literals && instances[id.index].empty() ? *range.first : id;
            each(facts, [&](Instance instance, const Frontend::TypedExpression&) {
                auto type = declared.empty() ? hover.spelling(checked(id, instance).type) : declared;
                if (type.empty() && literals) {
                    const auto first = hover.spelling(checked(*range.first, instance).type);
                    const auto last = hover.spelling(checked(*range.last, instance).type);
                    type = !first.empty() && first == last ? first + sign + last : declarations.text(at);
                }
                if (type.empty() && slice != slices.end()) type = std::string("usize") + sign + "usize";
                if (type.empty()) return;
                lines.add({}, type, !declared.empty() || slice != slices.end() ? nullptr : instance);
            });
            show(*op, lines, docs);
        }

        inline void member(Frontend::ExprID id, const Frontend::MemberExpr& access) {
            if (!access.member.name || resolved[id.index] || instanceMembers.contains(id.index)) return;
            const auto at = access.member.name->at.source;
            const auto name = declarations.text(at);
            const bool method = name == "len" || name == "ptr";
            if (!method && name != "start" && name != "end") return;
            auto receiver = [&](bool specialize) {
                auto type = written(access.operand, specialize);
                if (access.dereference && type.ends_with('*')) {
                    type.pop_back();
                    if (type.ends_with('!')) type.pop_back();
                }
                return type;
            };
            // Classify tokens from the declaration and checked facts only.
            // Hover substitution may reveal or hide the receiver's shape.
            const auto original = receiver(false);
            const auto declared = receiver(true);
            auto matches = [&](const std::string& type) { return method ? type.ends_with("[]") : type.contains(".."); };
            bool highlight = false;
            Results lines;
            each(id, [&](Instance instance, const Frontend::TypedExpression& expr) {
                auto owner = checked(access.operand, instance).type;
                if (access.dereference && table[owner].form == Frontend::TypeForm::Pointer) owner = table.valueType(table[owner].parts.front());
                const auto checkedType = original.empty() || declared.empty() ? hover.spelling(owner) : "";
                const auto& shape = original.empty() ? checkedType : original;
                if (!shape.empty() && (matches(shape) || expr.builtin == name)) highlight = true;
                const auto& type = declared.empty() ? checkedType : declared;
                if (type.empty()) return;
                std::string code;
                if (method && type.ends_with("[]")) {
                    auto returns = name == "len" ? "usize" : type.substr(0, type.size() - 2) + "*";
                    code = returns + " " + type + ":" + name + "(self)";
                }
                else if (!method && type.contains("..")) code = "(field) " + type.substr(0, type.find("..")) + " " + type + ":" + name;
                else if (expr.builtin == name) {
                    auto value = expr.type;
                    if (method && !table[value].parts.empty()) value = table[value].parts.front();
                    code = (method ? "" : "(field) ") + hover.spelling(value) + " " + type + ":" + name + (method ? "(self)" : "");
                }
                else return;
                lines.add({}, code, !declared.empty() && matches(declared) ? nullptr : instance);
            });
            if (highlight) result.highlights.try_emplace(at.begin, Navigation::Highlight{at, method ? SymbolKind::Method : SymbolKind::Property, false, false, false, true});
            show(at, lines, method ? "Built-in method." : "Built-in field.");
        }

        static inline std::string number(std::string_view type, std::uint64_t bits) {
            if (type == "bool") return bits ? "true" : "false";
            if (type.starts_with('f')) {
                char buffer[64];
                auto end = type == "f32" ?
                    std::to_chars(buffer, buffer + sizeof(buffer), std::bit_cast<float>(static_cast<std::uint32_t>(bits))).ptr :
                    std::to_chars(buffer, buffer + sizeof(buffer), std::bit_cast<double>(bits)).ptr;
                return {buffer, end};
            }
            if (type.starts_with('i') && Frontend::TypeTable::width(type)) {
                const auto extended = Frontend::IntegerValue{Frontend::TypeTable::width(type), true}.extend(bits);
                return std::to_string(std::bit_cast<std::int64_t>(extended));
            }
            return std::to_string(bits);
        }

        // For bodies that have never been checked, reuse the front end's exact
        // evaluator in an isolated table. Do not specialize a generic function.
        inline std::string evaluate(Frontend::ExprID id, std::string declared, const Frontend::LiteralExpr* leaf, Frontend::LiteralEvaluator& evaluator, Frontend::TypedExpression& value) {
            const auto at = ast.exprs[id.index].source;
            const auto word = leaf ? session.names.text(leaf->spelling) : std::string_view{};
            auto& types = scratch.table;
            if (word == "true" || word == "false") {
                value.constantBits = word == "true";
                return "bool";
            }
            if (word == "void" && declared.ends_with('?')) {
                value.constantBits = 0;
                return declared;
            }
            if (leaf && (leaf->tokenKind == Frontend::TokenKind::Character || leaf->tokenKind == Frontend::TokenKind::String)) {
                auto target = Frontend::TypeTable::deferred;
                for (auto encoding : {"u8", "u16", "u32"}) {
                    if (!declared.starts_with(encoding)) continue;
                    target = types.primitive(encoding);
                    if (declared.ends_with("[]")) target = types.wrap(Frontend::TypeForm::Slice, target);
                    else if (declared.contains('[')) target = types.wrap(Frontend::TypeForm::Array, target);
                    else if (declared.contains('*')) {
                        target = types.wrap(Frontend::TypeForm::Pointer, target);
                        if (declared.ends_with('?')) target = types.wrap(Frontend::TypeForm::Nullable, target);
                    }
                }
                auto type = Frontend::LiteralTyper{types, scratch.diagnostics, at, value}.quoted(word, leaf->tokenKind == Frontend::TokenKind::Character, target);
                return type == Frontend::TypeTable::error ? "" : types.spelling(type);
            }
            if (leaf && leaf->tokenKind != Frontend::TokenKind::Integer && leaf->tokenKind != Frontend::TokenKind::Float) return {};
            const auto* comparison = std::get_if<Frontend::ComparisonExpr>(&ast.exprs[id.index].syntax);
            if (!leaf && !comparison && !evaluator.matches(id)) return {};
            auto& exprs = scratch.files[ast.file].expressions;
            if (exprs.empty()) exprs.resize(ast.exprs.size());
            if (comparison) {
                const auto* left = std::get_if<Frontend::ExprID>(&comparison->left);
                const auto* right = std::get_if<Frontend::ExprID>(&comparison->right);
                if (!left || !right || !evaluator.matches(*left) || !evaluator.matches(*right)) return {};
                if (evaluator.compare(id, *left, *right, session.names.text(comparison->operation)) == Frontend::TypeTable::error) return {};
                value = exprs[id.index];
                return "bool";
            }
            const auto suffix = leaf ? Frontend::NumericLiteral(word, leaf->tokenKind == Frontend::TokenKind::Float).suffix : std::string_view{};
            if (const auto negative = signedLiterals.find(id.index); negative != signedLiterals.end()) id = negative->second;
            const auto target = Frontend::TypeTable::width(declared) ? types.primitive(declared) : Frontend::TypeTable::deferred;
            const auto type = evaluator.number(id, target, suffix);
            if (type == Frontend::TypeTable::error) return {};
            value = exprs[id.index];
            value.expected = target;
            return types.spelling(type);
        }

        inline void literal(Frontend::ExprID id, Frontend::LiteralEvaluator& evaluator) {
            const auto& node = ast.exprs[id.index];
            if (const auto* name = std::get_if<Frontend::NameExpr>(&node.syntax); name && name->name) {
                const auto word = session.names.text(name->name->symbol);
                if ((word == "true" || word == "false") && !resolved[id.index])
                    result.hovers.insert_or_assign(node.source.begin, Navigation::Hover{node.source, "(literal) bool = " + std::string(word)});
                return;
            }
            const auto* leaf = std::get_if<Frontend::LiteralExpr>(&node.syntax);
            const auto word = leaf ? session.names.text(leaf->spelling) : std::string_view{};
            if (word == "void") {
                auto it = result.highlights.find(node.source.begin);
                if (it != result.highlights.end() && it->second.kind == SymbolKind::Type) return;
                result.highlights.try_emplace(node.source.begin, Navigation::Highlight{node.source, SymbolKind::Literal});
            }
            const bool numeric = evaluator.matches(id);
            if (!leaf && !numeric && !std::holds_alternative<Frontend::ComparisonExpr>(node.syntax)) return;
            if (word == "self") return;
            auto declared = context(id);
            if (declared.empty()) {
                const auto it = literalContexts.find(id.index);
                if (it != literalContexts.end()) declared = it->second;
            }
            Results lines;
            std::string docs;
            bool nullPointer = false, nullClosure = false;
            const auto negative = signedLiterals.find(id.index);
            const auto inferred = naturalLiterals.find(id.index);
            const bool natural = inferred != naturalLiterals.end()
                || (expected.contains(id.index) && text(expected.at(id.index)) == "auto");
            each(negative == signedLiterals.end() ? id : negative->second, [&](Instance instance, const Frontend::TypedExpression& expr) {
                auto type = hover.spelling(expr.type);
                const auto* value = &expr;
                Frontend::TypedExpression fallback;
                if (table[expr.type].form == Frontend::TypeForm::Literal && !natural) return;
                if ((type.empty() || natural) && (natural || !instance) && expr.type != Frontend::TypeTable::error) {
                    type = evaluate(id, inferred != naturalLiterals.end() && !inferred->second.empty() ? inferred->second : declared,
                        leaf, evaluator, fallback);
                    if (numeric && declared.empty() && !natural) {
                        if (fallback.constantBits) lines.add({}, "(literal) " + number(type, *fallback.constantBits), nullptr);
                        else if (leaf) lines.add({}, "(literal) " + std::string(word), nullptr);
                        return;
                    }
                    value = &fallback;
                }
                if (type.empty() || (!leaf && !value->numericLiteral)) return;
                auto display = type;
                if (!declared.empty() && !declared.contains("auto") && (numeric || word == "void" || value->stringUnits || (leaf && leaf->tokenKind == Frontend::TokenKind::Character))) {
                    display = declared;
                }
                auto code = "(literal) " + display;
                if (value->stringUnits) {
                    docs = "Length: " + std::to_string(value->stringUnits->size());
                    if (word.substr(0, word.find('"')).contains('c')) docs += " (excluding the terminating zero).";
                    else {
                        Frontend::TypedExpression plain;
                        const auto defaultType = Frontend::LiteralTyper{scratch.table, scratch.diagnostics, node.source, plain}.quoted(word, false, Frontend::TypeTable::deferred);
                        const auto ordinary = scratch.table.spelling(defaultType);
                        if (defaultType != Frontend::TypeTable::error && ordinary != type) {
                            const std::string tick = result.markdown ? "`" : "";
                            docs = "Type inferred from context, otherwise " + tick + ordinary + tick + ".\n" + docs;
                        }
                    }
                }
                else if (value->constantBits) {
                    code += " = " + (word == "void" ? "void" : number(type, *value->constantBits));
                    if (word == "void") {
                        const auto& shape = table[table.valueType(expr.type)];
                        if (shape.form == Frontend::TypeForm::Nullable) {
                            const auto form = table[shape.parts.front()].form;
                            nullPointer |= form == Frontend::TypeForm::Pointer;
                            nullClosure |= form == Frontend::TypeForm::Closure;
                        }
                        else if (value == &fallback) {
                            // Uninstantiated bodies have only the written target type.
                            nullPointer |= type.ends_with("*?");
                            nullClosure |= type.ends_with(")?");
                        }
                    }
                    if (numeric) docs = (natural || value->expected == Frontend::TypeTable::deferred) && declared.empty() && !type.starts_with('f') ?
                        "Smallest integer type that holds the value." :
                        "Type inferred from context.";
                }
                else return;
                const bool writtenContext = !declared.empty() && type == display && (Frontend::TypeTable::width(declared) || value->stringUnits || word == "void")
                    || (leaf && (leaf->tokenKind == Frontend::TokenKind::Integer || leaf->tokenKind == Frontend::TokenKind::Float)
                        && !Frontend::NumericLiteral(word, leaf->tokenKind == Frontend::TokenKind::Float).suffix.empty());
                const bool symbolicContext = !declared.empty() && display == declared && (numeric || value->stringUnits);
                lines.add({}, code, writtenContext || symbolicContext || natural || word == "true" || word == "false" ? nullptr : instance);
            });
            if (lines.groups.empty()) return;
            if (word == "void") {
                if (nullPointer && !nullClosure) docs = "The null value of a nullable pointer. It points to no object.";
                else if (nullClosure && !nullPointer) docs = "The null value of a nullable closure. No function is bound.";
                else docs = "The null value of a nullable pointer or closure.";
            }
            // The exact result belongs to the entire literal subtree, including
            // grouping parentheses and operators. Discard any inner signatures.
            result.hovers.erase(result.hovers.lower_bound(node.source.begin), result.hovers.lower_bound(node.source.end));
            show(node.source, lines, docs);
        }

        inline void conversion(Frontend::ExprID id, Frontend::ExprID operand, std::optional<Frontend::TypeID> target, Frontend::LiteralEvaluator& evaluator) {
            const auto at = ast.exprs[id.index].source;
            const auto lhs = ast.exprs[operand.index].source;
            auto op = token(lhs.end, at.end, target ? "as" : "??");
            if (!op) return;
            if (target && evaluator.matches(operand)) {
                auto it = result.hovers.find(lhs.begin);
                if (it != result.hovers.end()) {
                    auto value = it->second;
                    value.range = *op;
                    result.hovers.insert_or_assign(op->begin, std::move(value));
                }
                return;
            }
            auto from = written(operand);
            if (from.empty()) from = sourceOperandType(operand);
            auto to = target ? text(*target) : written(id);
            if (to == "auto") to.clear();
            Results observed;
            observed.dependencies = dependencies(id);
            Navigation::Hover value{*op};
            std::optional<std::string> docs;
            const auto note = [&](std::string text) {
                if (!docs) docs = std::move(text);
                else if (*docs != text) docs->clear();
            };
            const auto pointer = [](const std::string& type) {
                const auto shape = ungroupType(type);
                return shape.ends_with('*') || shape.ends_with("*?");
            };
            const auto declared = !from.empty() && !to.empty() && ((!target && from.ends_with('?'))
                || ((Frontend::TypeTable::width(from) || pointer(from)) && (Frontend::TypeTable::width(to) || pointer(to))));
            const auto original = result.hovers.find(op->begin);
            each(id, [&](Instance instance, const Frontend::TypedExpression& expr) {
                if (expr.type == Frontend::TypeTable::error) return;
                const auto* entry = expr.target ? declarations.find(*expr.target) : nullptr;
                const auto a = declared || !instance ? from.empty() ? hover.spelling(checked(operand, instance).type) : from
                    : hover.spelling(checked(operand, instance).type);
                const auto b = to.empty() ? hover.spelling(expr.type) : to;
                if (a.empty() || b.empty()) return;
                const auto expression = a + " as " + b;
                std::string signature;
                if (entry) {
                    if (!instance && original != result.hovers.end() && !original->second.code.empty()) {
                        signature = original->second.code;
                        value.details = original->second.details;
                    }
                    else signature = entry->signature;
                    note(hover.documentation(entry->documentation.value_or(entry->name)));
                }
                else if (hover.complete(expr.type) || !target || (a.contains('*') && b.contains('*'))) {
                    signature = a + ":op " + b + "(~self)";
                    note("Built-in operator.");
                }
                if (!instance || (declared && !entry)) {
                    value.expression = expression;
                    value.code = std::move(signature);
                }
                else {
                    observed.add({}, expression, instance);
                    observed.add({}, std::move(signature), instance);
                }
            });
            auto extra = hover.format(observed);
            if (!extra.empty()) value.details = std::move(extra);
            value.documentation = docs.value_or("");
            if (!value.expression.empty() || !value.details.empty()) result.hovers.insert_or_assign(op->begin, std::move(value));
        }

        inline void build() {
            Frontend::LiteralEvaluator evaluator{ast, session.names, scratch, nullptr, literalSubtrees};
            typeConstructors();
            for (const auto& node : ast.types) {
                if (const auto* range = std::get_if<Frontend::RangeType>(&node.syntax)) rangeType(*range, node.source);
                if (const auto* name = std::get_if<Frontend::NamedType>(&node.syntax); name && name->arguments) comptimeExpansion(&*name->arguments);
                if (const auto* path = std::get_if<Frontend::PathType>(&node.syntax); path && path->segment.arguments) comptimeExpansion(&*path->segment.arguments);
            }
            for (const auto& node : ast.exprs) {
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax)) slices.emplace(ungroup(index->index).index, index->operand);
                if (const auto* cast = std::get_if<Frontend::ConversionExpr>(&node.syntax)) expected.emplace(cast->operand.index, cast->target);
            }
            for (const auto& node : ast.stmts) {
                if (const auto* statement = std::get_if<Frontend::ExpressionStmt>(&node.syntax))
                    naturalLiterals.try_emplace(ungroup(statement->expression).index);
                const auto* loop = std::get_if<Frontend::ForStmt>(&node.syntax);
                if (!loop || !loop->head) continue;
                const auto* iter = std::get_if<Frontend::IteratorFor>(&*loop->head);
                const auto* simple = std::get_if<Frontend::RangeFor>(&*loop->head);
                if (!iter && !simple) continue;
                if (const auto* range = std::get_if<Frontend::RangeExpr>(&ast.exprs[ungroup(iter ? iter->iterable : simple->range).index].syntax)) {
                    if (!iter || !iter->type) {
                        if (range->first && range->last && evaluator.matches(*range->first) && evaluator.matches(*range->last)) {
                            auto& expressions = scratch.files[ast.file].expressions;
                            if (expressions.empty()) expressions.resize(ast.exprs.size());
                            const auto type = evaluator.commonBounds(*range->first, *range->last);
                            if (type != Frontend::TypeTable::error) {
                                naturalLiterals.emplace(range->first->index, scratch.table[type].name);
                                naturalLiterals.emplace(range->last->index, scratch.table[type].name);
                            }
                        }
                        continue;
                    }
                    auto type = text(*iter->type);
                    if (type.ends_with('!')) type.pop_back();
                    if (type == "auto") continue;
                    for (auto bound : {range->first, range->last})
                        if (bound) literalContexts.emplace(bound->index, type);
                }
            }
            // Parents supply expected types before their operands are visited.
            for (std::size_t i = ast.exprs.size(); i-- > 0;) {
                const auto* prefix = std::get_if<Frontend::PrefixExpr>(&ast.exprs[i].syntax);
                if (prefix && session.names.text(prefix->operation) == "-" && !evaluator.signedSuffix(prefix->operand).empty())
                    signedLiterals.emplace(ungroup(prefix->operand).index, Frontend::ExprID{i});
                if (!instances[i].empty() || checked(Frontend::ExprID{i}, nullptr).type == Frontend::TypeTable::deferred) literalHints(Frontend::ExprID{i}, evaluator);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& syntax = ast.exprs[i].syntax;
                Frontend::ExprID id{i};
                comptimeExpansion(callArguments(id));
                if (const auto* range = std::get_if<Frontend::RangeExpr>(&syntax)) rangeValue(id, *range, evaluator);
                else if (const auto* access = std::get_if<Frontend::MemberExpr>(&syntax)) member(id, *access);
                else if (const auto* query = std::get_if<Frontend::TraitQueryExpr>(&syntax)) traitQuery(id, *query);
                else if (const auto* call = std::get_if<Frontend::CallExpr>(&syntax)) {
                    for (const auto& arg : call->arguments.items) packExpansion(arg);
                }
                else if (const auto* cast = std::get_if<Frontend::ConversionExpr>(&syntax)) conversion(id, cast->operand, cast->target, evaluator);
                else if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&syntax); postfix && session.names.text(postfix->operation) == "??")
                    conversion(id, postfix->operand, {}, evaluator);
                else literal(id, evaluator);
                if (std::holds_alternative<Frontend::IndexExpr>(syntax) || std::holds_alternative<Frontend::PathExpr>(syntax)) packAccess(id);
            }
        }
    };
} // namespace AOO::LSP