#pragma once

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

#include "types/semanticTypes.hpp"

namespace AOO::Frontend::MIR {
    using LocalID = std::size_t;
    using BlockID = std::size_t;

    enum struct ProjectionKind { Field, Element, Dereference, Payload };
    struct Projection {
        ProjectionKind kind;
        SemanticTypeID type;
        std::string member{};
        std::optional<LocalID> index{};
        std::optional<std::uint64_t> constantIndex{};
        std::optional<std::uint64_t> endIndex{}; // Exclusive end of a positional expansion.
        std::optional<std::size_t> dispatchSlot{};
        std::optional<std::size_t> dispatchComponent{};
        bool writableVoidPointee = false;
    };
    struct Place {
        LocalID local;
        SemanticTypeID type;
        std::vector<Projection> path{};
    };
    inline bool indirect(const Place& p) {
        return std::ranges::any_of(p.path, [](const Projection& s) { return s.kind == ProjectionKind::Dereference; });
    }
    enum struct Access { Read, Move, Address, Transfer };
    struct Operand {
        Place place;
        Access access = Access::Read;
        std::optional<SourceRange> source{};
        bool checkedBorrow = false;
        bool dependentMove = false;
    };
    struct Local {
        SemanticTypeID type;
        std::string name;
        SourceRange at;
        bool owned;
        bool temporary;
        std::size_t depth{};
        bool writable{};
        bool parameter{};
        bool iterationView{};
        std::optional<DeclarationRef> global{};
        std::vector<Place> contract{};
        std::optional<Place> packElementView{};
        bool dismantlesSelf = false;
        bool destructorRunning = false;
        bool invalid = false;
    };
    enum struct InstructionKind { Live, Dead, Destroy, Assign, Void, Observe };
    struct Instruction {
        InstructionKind kind;
        Place place;
        SourceRange at;
        std::string operation{};
        std::vector<Operand> inputs{};
        std::optional<DeclarationRef> target{};
        // At a destruction point these paths describe statically known exceptions to the root state.
        std::vector<std::pair<std::vector<std::string>, bool>> destructionParts{};
        bool destroyRoot = true;
        bool ifLive = false;
        std::optional<std::size_t> instance{};
        std::map<std::size_t, std::uint64_t> repeatCounts{};
        std::vector<std::uint32_t> stringUnits{};
        std::optional<std::pair<FileID, ExprID>> constant{};
        std::optional<std::size_t> region{};
        std::optional<SemanticTypeID> layoutType{};
        bool inlineFrame = false;
        ElementEquality elementEquality{};
        ExpansionPath lambdaExpansion{};
    };
    enum struct ExitKind { Jump, Branch, Switch, Call, Check, Return, Panic, Unreachable, Yield, GeneratorStart };
    struct Exit {
        ExitKind kind;
        SourceRange at;
        std::vector<BlockID> edges{};
        std::vector<Operand> inputs{};
        std::string operation{};
        std::optional<Place> result{};
        SemanticTypeID signature{};
        std::optional<DeclarationRef> target{};
        std::optional<std::size_t> instance{};
        // Switch labels are parallel to edges. An empty label denotes the fallback.
        std::vector<std::string> labels{};
        std::optional<SemanticTypeID> checkedType{};
        std::optional<std::size_t> dispatchSlot{};
        std::optional<std::size_t> dispatchComponent{};
        bool inlineFrame = false;
        std::vector<LocalID> suspendedLocals{};
        std::optional<Place> iteratorReturn{};
    };
    struct Block {
        std::vector<Instruction> instructions{};
        std::optional<Exit> exit{};
        bool beforeLoopPost = false;
        std::optional<SourceRange> mergeAt{};
    };
    struct OwnershipIssue {
        Diagnostic diagnostic;
        LocalID subject;
        std::optional<LocalID> peer{};
    };
    enum struct CleanupKind { ScopeEnd, Return, Break, Continue, Handler, Arrow, Iteration, LoopEnd };
    struct CleanupSite {
        SourceRange range;
        CleanupKind kind;
    };
    struct Cleanup {
        CleanupSite site;
        Place place;
        std::vector<std::pair<std::vector<std::string>, bool>> parts;
        bool root;
    };
    struct Function {
        DeclarationRef source;
        std::string name;
        std::optional<std::size_t> instance;
        SemanticTypeID result;
        std::vector<Local> locals{};
        std::vector<Block> blocks{1};
        bool complete = true;
        std::optional<ExprID> lambda{};
        std::optional<ExprID> initializer{};
        bool entry = false;
        bool cExport = false;
        SemanticTypeID signature{};
        std::optional<SemanticTypeID> generatorReturn{};
        ExpansionPath lambdaExpansion{};
        std::vector<OwnershipIssue> definitionIssues{};
        std::vector<std::pair<SourceRange, LocalID>> definitionDups{};
        std::vector<std::pair<std::pair<BlockID, std::size_t>, CleanupSite>> cleanupSites;
        std::vector<Cleanup> cleanups;
        std::vector<std::pair<BlockID, std::pair<CleanupSite, CleanupSite>>> cleanupEdges;
        std::vector<std::pair<CleanupSite, CleanupSite>> cleanupPaths;
        inline SemanticTypeID bodyResult() const { return generatorReturn.value_or(result); }
    };
    static_assert(std::is_nothrow_move_constructible_v<Function>);
    struct Field {
        std::string name;
        SemanticTypeID type;
    };
    struct VariantLayout {
        DeclarationRef declaration;
        std::string name;
        SemanticTypeID payload;
        std::uint64_t tag;
        bool failure;
    };
    struct Record {
        std::vector<Field> fields;
        std::vector<VariantLayout> variants;
        std::optional<SemanticTypeID> tag;
        std::optional<DeclarationRef> destructor{};
        std::optional<std::size_t> destructorInstance{};
    };

    inline bool protectedProjection(const Place& place, const Local& local, const std::map<SemanticTypeID, Record>& records, const TypeTable& types) {
        auto type = local.type;
        bool protectedField = false;
        for (std::size_t i = 0; i < place.path.size(); ++i) {
            const auto& step = place.path[i];
            if (step.kind == ProjectionKind::Dereference) protectedField = false;
            if (step.kind == ProjectionKind::Field || step.kind == ProjectionKind::Payload) {
                const auto record = records.find(types.valueType(type));
                if (record != records.end() && ((record->second.destructor && !(local.dismantlesSelf && i == 0))
                    || (step.kind == ProjectionKind::Payload && record->second.tag && types[*record->second.tag].name == "void")))
                    protectedField = true;
            }
            type = step.type;
        }
        return protectedField;
    }

    struct Program {
        std::map<std::pair<FileID, std::size_t>, std::set<const FunctionInstance*>> implicitCopies;
        std::map<std::pair<SemanticTypeID, SemanticTypeID>, DispatchTable> dispatchTables;
        std::set<SemanticTypeID> cClosures;
        std::vector<Function> functions;
        std::vector<Diagnostic> diagnostics;
        std::set<SourceRange> selfAssignments;
        std::map<SemanticTypeID, std::uint64_t> aggregateSizes;
        std::map<SemanticTypeID, Record> records;
        std::map<ConstantTarget, SemanticTypeID> globalInitializers;
        std::map<SourceRange, bool> redundantDups;
    };
    struct Options {
        bool checkWrappable = true;
        bool recordImplicitCopies = false;
        bool checkDefinitionOwnership = false;
        const std::set<FileID>* cleanupFiles = nullptr;
    };
} // namespace AOO::Frontend::MIR