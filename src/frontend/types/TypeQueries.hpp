#pragma once

#include <bit>
#include <cstdint>

#include "ConstantBranch.hpp"
#include "IntegerValue.hpp"
#include "LiteralEvaluator.hpp"
#include "TypeCheckingState.hpp"

namespace AOO::Frontend {
    struct TypeQueries : TypeCheckingState {
    protected:
        using TypeCheckingState::TypeCheckingState;

        inline bool childDiverges(FileID file, const ExprSyntax& syntax) {
            const auto diverges = [&](ExprID id) { return result.table[record(file, id).type].name == "^"; };
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                return diverges(call->callee) || std::ranges::any_of(call->arguments.items, [&](const auto& arg) { return arg.value && diverges(*arg.value); });
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) return diverges(assign->left) || diverges(assign->right);
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                if (diverges(binary->left)) return true;
                const auto op = interner.text(binary->operation);
                if (op == "&&" || op == "||") {
                    const auto constant = record(file, binary->left).constantBits;
                    if (!constant || (*constant != 0) != (op == "&&")) return false;
                }
                return diverges(binary->right);
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return diverges(prefix->operand);
            if (const auto* post = std::get_if<PostfixExpr>(&syntax)) return diverges(post->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return diverges(member->operand);
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) return diverges(subscript->operand) || diverges(subscript->index);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return diverges(cast->operand);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* a = std::get_if<ExprID>(&compare->left);
                const auto* b = std::get_if<ExprID>(&compare->right);
                return (a && diverges(*a)) || (b && diverges(*b));
            }
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) return (range->first && diverges(*range->first)) || (range->last && diverges(*range->last));
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) return diverges(branch->head.condition);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) return diverges(match->scrutinee);
            if (const auto* init = std::get_if<InitializerExpr>(&syntax))
                return std::ranges::any_of(init->items, [&](const auto& item) { return item.value && diverges(*item.value); });
            return false;
        }

        inline ID finishExpression(FileID file, ExprID id, ID actual, ID expected, bool exact, ExpressionUse use) {
            const auto& shape = result.table[actual];
            if (use == ExpressionUse::Index && (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange)) {
                if (!result.table.accepts(expected, shape.parts.front(), false))
                    actual = fail(ast(file).exprs[id.index].source, "type.slice-bounds", "The range bounds must be implicitly convertible to `usize`.");
                expected = deferred;
            }
            return finish(file, id, actual, expected, exact);
        }

        inline ID finish(FileID file, ExprID id, ID actual, ID expected, bool exact) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            actual = result.table.valueType(actual);
            if (checkingDefinitions) record(file, id).definitionType = actual;
            const bool dependentArray = checkingDefinitions && expected != actual && matchDependentArrays(expected, actual);
            if (result.table[actual].name != "^" && !result.table.accepts(expected, actual, exact) && !dependentArray)
                actual = mismatch(at, expected, actual);
            auto& checked = record(file, id);
            checked.type = actual;
            checked.expected = expected;
            checked.category = actual == deferred || actual == error ? ValueCategory::Unknown : category(file, id);
            if (
                evaluatingDefault
                && !evaluatingDefault->address
                && checked.constantValue && result.table[*checked.constantValue].address
            ) {
                if (evaluatingDefault->contains(at)) evaluatingDefault->address = at;
            }
            checked.conversions = dependentArray ? std::vector<ImplicitConversion>{} : implicitConversions(actual, expected);
            if (actual == error) {
                checked.constantValue.reset();
                checked.constantBits.reset();
                checked.unevaluatedConstant = false;
                checked.stringSliceLength.reset();
            }
            return actual;
        }

        // A symbolic length can be written by a different expression at the
        // source and destination. Any valid instance has equal lengths: array
        // values cannot convert. Keep the element type for the ownership check.
        inline bool matchDependentArrays(ID expected, ID actual) const {
            if (expected == actual) return true;
            const auto& to = result.table[expected];
            const auto& from = result.table[actual];
            return to.form == TypeForm::Array && from.form == TypeForm::Array
                && (to.length == from.length || to.lengthParameter || to.dependentExpression || from.lengthParameter || from.dependentExpression)
                && matchDependentArrays(to.parts.front(), from.parts.front());
        }

        inline std::vector<ImplicitConversion> implicitConversions(ID actual, ID expected) const {
            std::vector<ImplicitConversion> conversions;
            if (
                expected != deferred
                && expected != inferred
                && actual != expected
                && actual != error
                && actual != deferred
                && result.table[actual].name != "^"
                && !result.table.matchesArray(expected, actual)
            ) {
                const auto& to = result.table[expected];
                const auto& from = result.table[actual];
                const bool nullable = to.form == TypeForm::Nullable && from.form != TypeForm::Nullable;
                const auto base = nullable ? to.parts.front() : expected;
                if (base != actual) conversions.push_back({to.form == TypeForm::Primitive ? "widen" : "removeMutability", base});
                if (nullable) conversions.push_back({"nullable", expected});
            }
            return conversions;
        }

        inline const DeclarationRef* pathTraitDeclaration(FileID file, const PathExpr& path) {
            const auto* ref = identity(operandName(file, path.base));
            if (!ref) return nullptr;
            const auto& syntax = syntaxOf(*ref);
            const auto* alias = std::get_if<AliasDecl>(&syntax);
            return std::holds_alternative<TraitDecl>(syntax) || (alias && alias->trait) ? ref : nullptr;
        }

        inline bool isTraitPath(FileID file, const PathExpr& path, ID owner) {
            const auto form = result.table[owner].form;
            return form == TypeForm::Trait || form == TypeForm::TraitCombination || traitKindParameters.contains(owner)
                || pathTraitDeclaration(file, path);
        }

        inline ID missingPathTraitArguments(SourceRange at) {
            return fail(at, "type.trait-path", "Write the compile-time arguments of the trait before the member, as in `Trait<u32>:method(value)`.");
        }

        inline ID pathTrait(FileID file, const PathExpr& path, ID trait, SourceRange at) {
            if (const auto* ref = pathTraitDeclaration(file, path); ref && !pathBaseArguments(file, path.base)) {
                const auto& syntax = syntaxOf(*ref);
                const auto* declared = std::get_if<TraitDecl>(&syntax);
                if (declared ? declared->parameters.has_value() : std::get<AliasDecl>(syntax).parameters.has_value())
                    return missingPathTraitArguments(at);
            }
            if (trait.index <= inferred.index) return trait;
            if (traitKindParameters.contains(trait)) return deferred;
            if (result.table[trait].form != TypeForm::Trait)
                return fail(at, "type.trait-path", "Use a single concrete trait, as in `Trait:method(value)`.");
            return trait;
        }

        inline ID uncalledTraitPath(SourceRange at) {
            return fail(at, "type.trait-path", "Call the method with its receiver, as in `Trait:method(value)`, or write `(Trait in Type):method` for a function value.");
        }

        inline ID queryMemberError(SourceRange at) {
            const auto before = result.diagnostics.size();
            const auto issue = fail(at, "type.unknown-member", "This trait query has no members.",
                "Query one concrete trait on a type. Supply its compile-time arguments if needed, as in `Into<u8> in value`.");
            markDefinitionOperation(before, at);
            return issue;
        }

        inline ID fieldPathError(SourceRange at, const PathSegment& segment) {
            if (segment.arguments)
                return fail(segment.arguments->at.source, "type.argument-count", "A field takes no compile-time arguments.");
            return fail(at, "type.field-path", "A field requires a receiver.", "Use member access with `.` or `->`.");
        }

        inline LiteralEvaluator literals(FileID file) {
            return {
                ast(file), interner, result, current, literalSubtrees.at(file), shortCircuited, expressionError,
                [this, file](ExprID id) -> TypedExpression& { return record(file, id); }
            };
        }

        inline bool integerType(ID id) const {
            const auto& shape = result.table[id];
            return shape.form == TypeForm::Primitive && TypeTable::width(shape.name) && !shape.name.starts_with('f');
        }

        // Preserve the declaration table for lookup. Only the ordered list of
        // physical fields changes when a positional type is instantiated.
        mutable std::map<ID, NameIndex::TypeMembers> instantiatedMembers;

        inline const NameIndex::TypeMembers* membersOf(ID id) const {
            const auto& shape = result.table[id];
            if (!shape.declaration || shape.form != TypeForm::Nominal) return nullptr;
            const auto it = index.members.find(*shape.declaration);
            if (it == index.members.end()) return nullptr;
            const auto& declared = it->second;
            if (declared.fieldPacks.empty() || shape.parts.empty()) return &declared;
            if (const auto cached = instantiatedMembers.find(id); cached != instantiatedMembers.end()) return &cached->second;
            auto& members = instantiatedMembers.emplace(id, declared).first->second;
            members.fields.clear();
            for (auto field : declared.fields) {
                const auto& binding = fieldBinding(field);
                if (binding.name && std::get<FieldDecl>(syntaxOf(field)).pack) {
                    const auto slot = declared.fieldPacks.find(binding.name->symbol);
                    if (slot == declared.fieldPacks.end() || slot->second >= shape.parts.size()) continue;
                    const auto& pack = result.table[shape.parts[slot->second]];
                    if (pack.form != TypeForm::Pack) continue;
                    for (std::size_t i = 0; i < pack.parts.size(); ++i) {
                        field.fieldElement = i;
                        members.fields.push_back(field);
                    }
                } else members.fields.push_back(field);
            }
            return &members;
        }

        inline bool needsTypeInformation(ID id) const {
            const auto* members = membersOf(id);
            return !concreteType(id) || (members && !members->completeBody);
        }

        inline bool memberVisible(const NameIndex::TypeMembers& members, Symbol name, SourceRange at) const {
            if (members.fieldVisible(name, at, interner)) return true;
            if (members.blocks.empty()) return false;
            const auto type = members.blocks.front();
            const auto bodies = implementationBodies.find({type.file, type.declaration.index});
            return bodies != implementationBodies.end()
                && std::ranges::any_of(
                    bodies->second,
                    [&](SourceRange body) {
                        return body.file == at.file && body.begin <= at.begin && at.end <= body.end;
                    }
                );
        }

        inline bool hasCompoundHole(ID id) const {
            const auto* members = membersOf(result.table.valueType(id));
            return members && std::ranges::any_of(members->blocks, [&](auto ref) {
                const auto& decl = syntaxOf(ref);
                if (const auto* record = std::get_if<TypeDecl>(&decl)) return record->body.hole.has_value();
                return std::get<EnumDecl>(decl).body.hole.has_value();
            });
        }

        inline bool hasTraitHole(ID id) const {
            const auto& shape = result.table[result.table.valueType(id)];
            if (shape.form == TypeForm::TraitCombination)
                return std::ranges::any_of(shape.parts, [&](ID part) { return hasTraitHole(part); });
            if (shape.form != TypeForm::Trait || !shape.declaration) return false;
            const auto [file, index] = *shape.declaration;
            const auto* decl = std::get_if<TraitDecl>(&ast(file).decls[index].syntax);
            return decl && decl->body.hole.has_value();
        }

        inline ID unknownHoleOperation() const {
            explainFailure();
            return deferred;
        }

        inline ID traitAlias(ID target) {
            const auto form = result.table[target].form;
            if (form == TypeForm::Trait || form == TypeForm::TraitCombination || target.index <= inferred.index) return target;
            // An alias of one type still denotes a constraint, not a comptime value parameter.
            return result.table.wrap(TypeForm::TraitCombination, target);
        }

        inline bool bindImplementationParameters(DeclarationRef ref, const ComptimeArgumentList& args, const GenericFunction& pattern) {
            if (args.items.size() != pattern.parameters.size()) {
                fail(args.at.source, "type.argument-count", "Declare one compile-time parameter for each parameter of the type.");
                return false;
            }
            for (std::size_t i = 0; i < args.items.size(); ++i) {
                const auto& param = std::get<ComptimeParameter>(args.items[i]);
                if (param.name) global.bindings.emplace(Site{ref.file, param.name->at.source.begin}, pattern.parameters[i]);
            }
            return true;
        }

        inline void checkMemberNames(const NameIndex::TypeMembers& members) {
            for (const auto& [duplicate, first] : members.duplicateNames)
                fail(duplicate, "type.duplicate-member", "This member has already been declared.", {}, {{first, "Previous declaration"}});
        }

        inline ID combination(std::string_view op, ID left, ID right) {
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            return result.table.intern({TypeForm::TraitCombination, std::string(op), {left, right}});
        }

        // A binary operator may still have a viable form on the other side.
        // Keep the first failed parameter until selection finishes. Only a
        // reported constraint should enter the diagnostic deduplication set.
        struct ArgumentFailure {
            const ComptimeParameter* parameter = nullptr;
            ID argument = deferred;
            ID requirement = deferred;
            std::size_t element = 0;
        };

        inline ID argumentFailure(SourceRange at, ArgumentFailure failure, ArgumentFailure* pending = nullptr) {
            if (pending) {
                if (!pending->parameter) *pending = failure;
                return deferred;
            }
            const auto& param = *failure.parameter;
            const auto name = std::string(interner.text(param.name->symbol));
            if (failure.argument == deferred)
                return fail(at, "type.deduction-missing", "Supply a compile-time argument for " + diagnosticCode(name) + ".");
            explainFailure();
            if (conditionErrors.emplace(at.file, at.begin, param.at.source.file, param.at.source.begin).second) {
                std::string requirement;
                if (param.constraint) {
                    const auto range = ast(param.at.source.file).types[param.constraint->index].source;
                    const auto source = index.files.at(range.file)->sourceBytes;
                    if (range.end <= source.size()) requirement = source.substr(range.begin, range.end - range.begin);
                } else if (param.category) requirement = interner.text(*param.category);
                if (requirement.empty() && failure.requirement != deferred) requirement = result.table.spelling(failure.requirement);
                fail(at, "type.constraint", diagnosticCode(result.table.spelling(failure.argument)) + " does not meet the requirement "
                    + diagnosticCode(requirement) + " of " + diagnosticCode(name) + ".", {}, {{param.at.source, "Parameter declared here"}});
            }
            return error;
        }

        inline void addForwarding(ID owner, FileID file, TypeID syntax, ID trait) {
            const auto& shape = result.table[trait];
            if (shape.form == TypeForm::TraitCombination && shape.name == "&") {
                for (auto part : shape.parts) addForwarding(owner, file, syntax, part);
                return;
            }
            const auto at = ast(file).types[syntax.index].source;
            if (shape.form != TypeForm::Trait) {
                if (trait != error && trait != deferred) fail(at, "type.trait-forward", "An enum can forward only concrete traits joined with `&`.");
                return;
            }
            auto& entry = implementations[owner].emplace_back(ImplementedTrait{declarationOf(trait), trait, {}, at});
            entry.forwarded = true;
            entry.operators = traits.at(*shape.declaration).operators;
        }

        inline bool mentionsSelf(DeclarationRef ref) const {
            const auto& syntax = syntaxOf(ref);
            const auto containsSelf = [&](TypeID type) {
                const auto& tree = ast(ref.file);
                const auto at = tree.types[type.index].source;
                return std::ranges::any_of(
                    tree.exprs,
                    [&](const auto& n) {
                        const auto* token = std::get_if<LiteralExpr>(&n.syntax);
                        return token && at.begin <= n.source.begin && n.source.end <= at.end && interner.text(token->spelling) == "self";
                    }
                );
            };
            if (const auto* field = std::get_if<FieldRequirementDecl>(&syntax)) return containsSelf(field->type);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            const auto returns = fn ? std::optional{fn->result} : op->result ? op->result : op->operation.conversion;
            const auto& params = fn ? fn->parameters : op->parameters;
            return (returns && containsSelf(*returns))
                || std::ranges::any_of(
                    params.items,
                    [&](const Parameter& p) {
                        return p.type && containsSelf(*p.type);
                    }
                );
        }

        inline bool validatingDefault() const {
            return current && current->defaultMethod && result.table[*current->owner].form == TypeForm::TraitSelf;
        }

        inline const std::optional<ComptimeParameterList>& methodParameters(DeclarationRef ref) const {
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(ref))) return fn->comptimeParameters;
            return operatorDecl(ref).comptimeParameters;
        }

        inline std::string privateTypeHelp(ID owner) const {
            if (result.table[owner].form != TypeForm::Nominal || typeVisibility(owner) != Visibility::Private) return {};
            const auto ref = declarationOf(owner);
            const auto& syntax = syntaxOf(ref);
            const auto* record = std::get_if<TypeDecl>(&syntax);
            const auto* enumeration = std::get_if<EnumDecl>(&syntax);
            const auto name = record ? record->name : enumeration ? enumeration->name : std::nullopt;
            if (!name) return {};
            const auto& module = index.graph.modules[index.graph.files.at(ref.file).module.index];
            const auto found = module.names.find(name->symbol);
            if (found == module.names.end()) return {};
            const auto* other = std::get_if<DeclarationRef>(&found->second);
            if (!other || syntaxOf(*other).index() != syntax.index()) return {};
            return "If this is a block of the module's " + diagnosticCode(interner.text(name->symbol))
                + ", give it the same visibility as that type.";
        }

        inline bool includesTrait(ID alias, ID trait) const {
            const auto& shape = result.table[alias];
            if (shape.form != TypeForm::TraitCombination) return alias == trait;
            return std::ranges::any_of(shape.parts, [&](ID part) { return includesTrait(part, trait); });
        }

        inline const OperatorDecl& operatorDecl(DeclarationRef ref) const {
            return std::get<OperatorDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
        }

        struct OperatorMatch {
            std::optional<DeclarationRef> ref;
            bool ambiguous = false;
            std::optional<ID> trait{};
            std::optional<std::size_t> instance{};
            bool failed = false;
        };

        struct ComparisonProbe {
            bool invalidCondition = false;
        };

        inline bool requiresOperandType(FileID file, ExprID operand) const {
            const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return interner.text(literal->spelling) == "void";
            return std::holds_alternative<InitializerExpr>(syntax);
        }

        // These operators have no operand that can gain a type from
        // substitution. The definition walk checks that the expression runs.
        inline bool hasUnboundDefinitionOperands(FileID file, ExprID id) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                return interner.text(prefix->operation) != "dup" && requiresOperandType(file, prefix->operand);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) return requiresOperandType(file, postfix->operand);
            const auto pair = [&](ExprID left, ExprID right) {
                const bool untypedLeft = requiresOperandType(file, left), untypedRight = requiresOperandType(file, right);
                return (untypedLeft && (untypedRight || literals(file).matches(right))) || (untypedRight && literals(file).matches(left));
            };
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) return pair(binary->left, binary->right);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<ExprID>(&compare->left);
                const auto* right = std::get_if<ExprID>(&compare->right);
                const auto nullLiteral = [&](ExprID id) {
                    const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[ungroup(file, id).index].syntax);
                    return literal && interner.text(literal->spelling) == "void";
                };
                return left && right && (pair(*left, *right) || nullLiteral(*left) || nullLiteral(*right));
            }
            return false;
        }

        struct BinaryOperand {
            ExprID expression;
            std::optional<ID> type;
            const ExpansionFrame* expansion;
            bool numberLiteral;
        };
        template<typename Apply>
        inline decltype(auto) withOperand(const BinaryOperand& operand, Apply apply) {
            return operand.expansion ? inExpansion(*operand.expansion, apply) : apply();
        }

        struct DispatchLayout {
            std::vector<DeclarationRef> slots;
            std::size_t fields = 0;
        };

        std::map<ID, DispatchLayout> dispatchLayouts;

        struct PackedDispatch {
            DeclarationRef method;
            ID signature;
            std::vector<std::size_t> parameterSlots;
            SourceRange at;
        };
        std::map<ID, std::vector<PackedDispatch>> packedDispatch;
        std::set<std::pair<ID, ID>> failedDispatchTables;

        inline ID dispatchSignature(ID signature, ID owner, bool writable) {
            auto shape = result.table[signature];
            shape.parts[1] = bindingType(owner, writable);
            return result.table.intern(std::move(shape));
        }

        inline bool knownTypePattern(ID id) const {
            if (id.index <= inferred.index) return false;
            const auto& type = result.table[id];
            return std::ranges::all_of(type.parts, [&](ID part) { return knownTypePattern(part); })
                && std::ranges::all_of(type.captures, [&](ID capture) { return knownTypePattern(capture); });
        }

        // A trait default can only call members declared by its own trait.
        inline bool dependentReceiverType(ID pattern) const {
            const auto form = result.table[result.table.valueType(pattern)].form;
            return form == TypeForm::Parameter || form == TypeForm::DependentType
                || form == TypeForm::PackElement;
        }

        inline bool dependentVariantContext(ID pattern) const {
            return dependentReceiverType(pattern) || result.table[result.table.valueType(pattern)].form == TypeForm::TraitSelf;
        }

        inline bool incompleteCType(ID id) const {
            const auto& shape = result.table[result.table.valueType(id)];
            if (!shape.declaration) return false;
            const auto* c = index.cImports.external({shape.declaration->first, DeclID{shape.declaration->second}});
            return c && c->incomplete;
        }

        inline ID valueTypeAt(ID id, SourceRange at) {
            const auto value = result.table.valueType(id);
            if (
                result.table[value].form == TypeForm::TraitCombination
                || (result.table[value].form == TypeForm::Trait && (!current || current->trait != value))
            )
                return fail(at, "type.trait-value", "A trait has no standalone runtime value.", "Use a trait pointer.");
            if (genericDeclaration(value))
                return fail(at, "type.deduction-missing", "Use a concrete instantiation of this type.");
            if (!incompleteCType(id)) return id;
            const auto site = *result.table[result.table.valueType(id)].declaration;
            return fail(at, "type.c-incomplete", "An incomplete C type can only be used behind a pointer.", {}, {{index.cImports.origins.at(site), "C declaration"}});
        }

        inline bool pointerOffset(FileID file, ExprID id, ID value) {
            const auto& name = result.table[value].name;
            const auto target = result.table.primitive(name.starts_with('i') ? "isize" : "usize");
            if (value == target) return true;
            if (TypeTable::width(name) > TypeTable::width(result.table[target].name)) {
                fail(ast(file).exprs[id.index].source, "type.pointer-offset", "The integer offset exceeds the pointer width.");
                return false;
            }
            auto& checked = record(file, id);
            checked.conversions.push_back({"widen", target});
            return true;
        }

        static inline bool constantNumber(const TypedExpression& expression) {
            return expression.constantBits.has_value() || expression.unevaluatedConstant;
        }

        inline ID constantOperationFailure(FileID file, ExprID id, ID type, std::string code, std::string message) {
            if (!shortCircuited) return fail(ast(file).exprs[id.index].source, std::move(code), std::move(message));
            record(file, id).unevaluatedConstant = true;
            return type;
        }

        inline ID foldedBinary(FileID file, ExprID id, const TypedExpression& left, ExprID rhs, std::string_view op, ID value) {
            const auto& right = record(file, rhs);
            if (!left.constantBits || !right.constantBits) {
                record(file, id).unevaluatedConstant = constantNumber(left) && constantNumber(right);
                return value;
            }
            if (result.table[value].name.starts_with('f')) {
                const auto a = result.table.convertBits(*left.constantBits, left.type, value);
                const auto b = result.table.convertBits(*right.constantBits, right.type, value);
                const auto compute = [&](auto x, auto y) {
                    if (op == "+") return x + y;
                    if (op == "-") return x - y;
                    if (op == "*") return x * y;
                    return x / y;
                };
                if (result.table[value].name == "f32")
                    record(file, id).constantBits = std::bit_cast<std::uint32_t>(compute(std::bit_cast<float>(static_cast<std::uint32_t>(a)), std::bit_cast<float>(static_cast<std::uint32_t>(b))));
                else record(file, id).constantBits = std::bit_cast<std::uint64_t>(compute(std::bit_cast<double>(a), std::bit_cast<double>(b)));
                return value;
            }
            if (!integerType(value)) return value;
            const auto integer = [&](ID type) {
                const auto& name = result.table[type].name;
                return IntegerValue{TypeTable::width(name), name.starts_with('i')};
            };
            const auto bits = integer(value).apply(
                op,
                integer(left.type).extend(*left.constantBits),
                integer(right.type).extend(*right.constantBits),
                wrapping
            );
            if (!bits) return constantOperationFailure(file, id, value, "type.integer-operation",
                "This constant integer operation exceeds its range or divides by zero.");
            record(file, id).constantBits = bits;
            return value;
        }

        inline bool memberValueError(FileID file, ExprID id, const MemberExpr& member, ExpressionUse context) {
            const auto& checked = record(file, id);
            if (context != ExpressionUse::Callee && !checked.receiver.empty()) {
                fail(ast(file).exprs[id.index].source, "type.bound-method-value",
                    "A method reached through a value must be called.", "Use the type path or write a lambda.");
                return true;
            }
            if (!member.member.arguments || !checked.target) return false;
            const auto& declaration = syntaxOf(*checked.target);
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration); fn && fn->comptimeParameters) return false;
            fail(member.member.arguments->at.source, "type.argument-count", std::holds_alternative<FieldDecl>(declaration)
                ? "A field takes no compile-time arguments." : "This member takes no compile-time arguments.");
            return true;
        }

        static inline SourceRange closing(SourceRange at) {
            if (at.end > at.begin) at.begin = at.end - 1;
            return at;
        }

        inline const FieldBinding& fieldBinding(DeclarationRef ref) const {
            return std::get<FieldDecl>(ast(ref.file).decls[ref.declaration.index].syntax).fields[ref.declarator];
        }

        std::map<Site, Diagnostic> defaultDiagnostics;
        std::set<Site> defaultErrors;
        struct DefaultEvaluation {
            SourceRange expression;
            std::optional<SourceRange> address{};
            bool pendingCondition = false;
            inline bool contains(SourceRange at) const {
                return expression.file == at.file && expression.begin <= at.begin && at.end <= expression.end;
            }
        };
        DefaultEvaluation* evaluatingDefault = nullptr;

        inline std::optional<bool> knownCondition(FileID file, ExprID id) {
            const auto& value = record(file, id);
            const auto& type = result.table[value.type];
            if (value.condition) return {};
            if ((type.name == "bool" || type.form == TypeForm::TraitImplementation || type.form == TypeForm::Nullable) && value.constantBits)
                return *value.constantBits != 0;
            if (type.form == TypeForm::Nullable && value.constantValue && result.table[*value.constantValue].function) return true;
            return {};
        }

        std::map<FileID, std::map<std::size_t, ExprID>> configurationInitializers;

        // Follow the operands that determine the result, including bindings of compile-time constants.
        inline bool dependsOnConfiguration(FileID file, ExprID expression) {
            std::set<Site> active;
            const auto inspect = [&](this const auto& self, FileID file, ExprID id) -> bool {
                id = ungroup(file, id);
                if (!active.emplace(file, id.index).second) return false;
                struct Leave {
                    std::set<Site>& active;
                    Site key;
                    ~Leave() { active.erase(key); }
                } leave{active, {file, id.index}};
                const auto& checked = readRecord(file, id);
                const auto& syntax = ast(file).exprs[id.index].syntax;
                const auto value = [&](TypeOrExpr term) {
                    const auto* expr = std::get_if<ExprID>(&term);
                    return expr && self(file, *expr);
                };
                if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                    // The call checker uses this result for build options. Other compile-time
                    // values, such as reflection paths, do not depend on the configuration.
                    if (checked.builtin == "comptime-value") return true;
                    return checked.builtin == "wrapping" && !call->arguments.items.empty() && call->arguments.items.front().value
                        && value(*call->arguments.items.front().value);
                }
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                    const auto op = interner.text(binary->operation);
                    const bool left = self(file, binary->left);
                    if (op == "&&" || op == "||") {
                        const bool decisive = op == "||";
                        if (!left && knownCondition(file, binary->left) == decisive) return false;
                        const bool right = self(file, binary->right);
                        if (!right && knownCondition(file, binary->right) == decisive) return false;
                        return left || right;
                    }
                    return left || self(file, binary->right);
                }
                if (const auto* comparison = std::get_if<ComparisonExpr>(&syntax)) return value(comparison->left) || value(comparison->right);
                if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return self(file, prefix->operand);
                if (const auto* conversion = std::get_if<ConversionExpr>(&syntax)) return self(file, conversion->operand);
                if (const auto* index = std::get_if<IndexExpr>(&syntax)) return self(file, index->operand) || self(file, index->index);
                if (const auto* range = std::get_if<RangeExpr>(&syntax))
                    return (range->first && self(file, *range->first)) || (range->last && self(file, *range->last));
                if (const auto* branch = std::get_if<IfExpr>(&syntax))
                    return self(file, branch->head.condition) || (checked.selectedBranch && self(file, *checked.selectedBranch));
                if (!std::holds_alternative<NameExpr>(syntax) && !std::holds_alternative<PathExpr>(syntax)) return false;
                const auto* binding = use(file, id);
                if (const auto* ref = identity(binding)) {
                    const auto* variable = std::get_if<VariableDecl>(&syntaxOf(*ref));
                    if (!variable || ref->declarator >= variable->declarators.size()) return false;
                    return index.files.at(ref->file)->compilerProvided || self(ref->file, variable->declarators[ref->declarator].initializer);
                }
                if (!binding || !binding->target.binding || binding->target.status != NameStatus::Local) return false;
                auto [found, fresh] = configurationInitializers.try_emplace(file);
                if (fresh) for (const auto& node : ast(file).decls)
                    if (const auto* vars = std::get_if<VariableDecl>(&node.syntax))
                        for (const auto& item : vars->declarators) if (item.name)
                            found->second.emplace(item.name->at.source.begin, item.initializer);
                const auto init = found->second.find(binding->target.binding->begin);
                return init != found->second.end() && self(file, init->second);
            };
            return inspect(file, expression);
        }

        std::map<Site, bool> independentBranchTests;

        inline std::optional<bool> knownBranchTest(FileID file, ExprID id) {
            if (const auto known = knownCondition(file, id)) return known;
            id = ungroup(file, id);
            if (const auto known = independentBranchTests.find({file, id.index}); known != independentBranchTests.end())
                return known->second;
            if (const auto* test = use(file, id); test && test->target.kind == "literal" && test->name) {
                const auto word = interner.text(*test->name);
                if (word == "true" || word == "false") return word == "true";
            }
            return {};
        }

        inline std::optional<SourceRange> nonconstantBranch(FileID file, ExprID id) {
            return constantBranch(ast(file), id, [&](ExprID test) { return knownBranchTest(file, test); },
                [&](ExprID match) { return readRecord(file, match).selectedMatch; });
        }

        inline ID failConstant(FileID file, ExprID id, Diagnostic diagnostic) {
            const auto block = nonconstantBranch(file, id);
            if ((block || diagnostic.code == "type.constant-initializer")
                && compilerErrorIn(result.diagnostics, block.value_or(diagnostic.range))) {
                explainFailure();
                return error;
            }
            return fail(constantBranchDiagnostic(std::move(diagnostic), block));
        }

        inline ID rejectDefault(FileID file, ExprID id, SourceRange at, std::optional<SourceRange> address = {}) {
            explainFailure();
            const Site site{at.file, at.begin};
            if (defaultErrors.contains(site)) return error;
            if (address)
                defaultDiagnostics.try_emplace(site, "type.default-address", "The default cannot use an address constant in a value computation.", *address);
            else
                defaultDiagnostics.try_emplace(site, constantBranchDiagnostic(
                    {"type.default-constant", "A field or parameter default must be known at compile time.", at}, nonconstantBranch(file, id)));
            return error;
        }

        inline bool dependsOnParameter(SourceRange at) const {
            const auto& uses = parameterUses.at(at.file);
            const auto it = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* use) { return use->range.begin; });
            return it != uses.end() && (*it)->range.begin < at.end;
        }


        std::set<Site> invalidConstantSites;

        inline ID invalidConstantInitializer(FileID file, ExprID initializer) {
            const auto at = ast(file).exprs[initializer.index].source;
            explainFailure();
            if (!invalidConstantSites.emplace(at.file, at.begin).second) return error;
            return failConstant(file, initializer, {"type.constant-initializer", "A parametric constant needs a compile-time known initializer.", at});
        }

        inline std::optional<DeclarationRef> parametricConstant(const NameUse* name) const {
            if (!name) return {};
            if (const auto* ref = identity(name)) {
                const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
                if (vars && vars->declarators[ref->declarator].comptimeParameters) return *ref;
            } else if (name->target.binding && name->target.kind == "constant") {
                const auto at = *name->target.binding;
                const auto it = parametricBindings.find({at.file, at.begin});
                if (it != parametricBindings.end()) return it->second;
            }
            return {};
        }

        inline void checkUninstantiatedConstantUses() {
            // Arity is independent of substitution. Inside a conditional arm its
            // uses are checked by the instance that selects that arm.
            std::map<FileID, SourceRangeIndex> guardedRanges;
            for (const auto& [site, generic] : generics) {
                const auto file = site.first;
                const auto& tree = ast(file);
                const auto& fn = std::get<FunctionDecl>(tree.decls[site.second].syntax);
                if (
                    !fn.body
                    || fn.condition
                    || std::ranges::any_of(
                        result.instances,
                        [&](const auto& i) {
                            return i.source.file == file && i.declaration.index == site.second;
                        }
                    )
                ) continue;
                auto [guardsForFile, inserted] = guardedRanges.try_emplace(file);
                if (inserted) for (const auto& guard : guards.at(file))
                    guardsForFile->second.append(guard.arm.begin, guard.arm.end);
                const auto [first, last] = fn.bodyExpressions;
                for (std::size_t index = first; index < last; ++index) {
                    const ExprID id{index};
                    const auto& node = tree.exprs[index];
                    if (
                        (std::holds_alternative<NameExpr>(node.syntax) || std::holds_alternative<PathExpr>(node.syntax))
                        && parametricConstant(use(file, id))
                        && !typeArguments(file, id)
                        && !guardsForFile->second.contains(node.source)
                    )
                        fail(node.source, "type.constant-arguments", "Supply the arguments of this parametric constant.");
                }
            }
        }

        inline SourceRange initializerSite(SourceRange at, const InitializerExpr& init) const {
            if (current && currentID < result.instances.size() && current == &result.instances[currentID]
                && std::ranges::any_of(init.items, &InitializerItem::expansion)) {
                const auto call = instanceUses.find(currentID);
                if (call != instanceUses.end()) return call->second;
            }
            return closing(at);
        }

        inline ValueCategory category(FileID file, ExprID id, bool namedOnly = false) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (record(file, id).traitReceiver && record(file, id).receiver.empty())
                return category(file, *record(file, id).traitReceiver, namedOnly);
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return category(file, group->expression, namedOnly);
            if (const auto* fold = std::get_if<FoldExpr>(&syntax); fold && record(file, id).foldPatterns.size() == 1) {
                if (const auto* operand = std::get_if<ExprID>(&fold->operand)) {
                    const ExpansionFrame frame{record(file, id).foldPatterns.front()};
                    return inExpansion(frame, [&] { return category(file, *operand, namedOnly); });
                }
            }
            if (const auto* post = std::get_if<PostfixExpr>(&syntax); post && interner.text(post->operation) == "!") return category(file, post->operand, namedOnly);
            return place(file, id, namedOnly) ? ValueCategory::Place : ValueCategory::Prvalue;
        }

        inline const IndexExpr* indexExpression(FileID file, ExprID id) {
            if (const auto* index = std::get_if<IndexExpr>(&ast(file).exprs[id.index].syntax)) return index;
            const auto& recovered = record(file, id).recoveredIndex;
            return recovered ? &*recovered : nullptr;
        }

        inline bool place(FileID file, ExprID id, bool marker) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return !record(file, id).receiver.empty() ? false : member->dereference ? !marker : category(file, member->operand, marker) == ValueCategory::Place;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return !marker && interner.text(prefix->operation) == "*";
            if (const auto* subscript = indexExpression(file, id)) {
                if (subscript->slice) return false;
                const auto container = result.table[record(file, subscript->operand).type].form;
                if (container != TypeForm::Array && container != TypeForm::Slice && container != TypeForm::Pointer) return true;
                const auto indexForm = result.table[record(file, subscript->index).type].form;
                if (indexForm == TypeForm::Range || indexForm == TypeForm::InclusiveRange) return false;
                return container == TypeForm::Array ? category(file, subscript->operand, marker) == ValueCategory::Place : !marker;
            }
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return interner.text(literal->spelling) == "self";
            if (!std::holds_alternative<NameExpr>(syntax) && !std::holds_alternative<PathExpr>(syntax)) return false;
            if (record(file, id).builtin == "comptime-value") return false;
            // A bare variant gets its declaration during contextual type checking.
            if (const auto target = record(file, id).target; target && std::holds_alternative<EnumDecl>(syntaxOf(*target))) return false;
            const auto* entry = use(file, id);
            return !entry
                || entry->target.kind == "receiver"
                || (
                    entry->target.status != NameStatus::Builtin
                    && entry->target.kind != "variant"
                    && entry->target.kind != "FunctionDecl"
                    && entry->target.kind != "method"
                );
        }

        inline const ComptimeArgumentList* typeArguments(FileID file, TypeOrExpr operand) const {
            if (const auto* expr = std::get_if<ExprID>(&operand)) return typeArguments(file, *expr);
            const auto& syntax = ast(file).types[std::get<TypeID>(operand).index].syntax;
            if (const auto* named = std::get_if<NamedType>(&syntax); named && named->arguments) return &*named->arguments;
            if (const auto* path = std::get_if<PathType>(&syntax); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        inline const ComptimeArgumentList* typeArguments(FileID file, ExprID id) const {
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* name = std::get_if<NameExpr>(&node); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathExpr>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            if (const auto* member = std::get_if<MemberExpr>(&node); member && member->member.arguments) return &*member->member.arguments;
            return nullptr;
        }

        inline const ComptimeArgumentList* pathBaseArguments(FileID file, TypeOrExpr operand) const {
            if (const auto* expr = std::get_if<ExprID>(&operand)) {
                const auto id = ungroup(file, *expr);
                if (const auto* node = std::get_if<TypeOperandExpr>(&ast(file).exprs[id.index].syntax))
                    return pathBaseArguments(file, node->type);
                return typeArguments(file, id);
            }
            const auto& syntax = ast(file).types[std::get<TypeID>(operand).index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return pathBaseArguments(file, group->type);
            if (const auto* name = std::get_if<NamedType>(&syntax); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathType>(&syntax); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        inline Visibility typeVisibility(ID type) const {
            const auto& shape = result.table[type];
            if ((shape.form == TypeForm::Nominal || shape.form == TypeForm::Trait) && shape.declaration) {
                const auto declaration = declarationOf(type);
                if (!index.cImports.translatedFiles.contains(declaration.file))
                    return index.graph.isExported(declaration) ? Visibility::Exported : index.graph.visibilityOf(declaration);
            }
            return Visibility::Exported;
        }

        static inline std::string_view visibilityName(Visibility visibility) {
            switch (visibility) {
                case Visibility::Private: return "private";
                case Visibility::Public: return "public";
                case Visibility::Exported: return "exported";
            }
            return {};
        }
    };
} // namespace AOO::Frontend