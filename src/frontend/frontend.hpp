#pragma once

#include <map>
#include <span>

#include "mir/analysis.hpp"
#include "mir/lowering.hpp"
#include "resolve/Documentation.hpp"
#include "resolve/ModuleResolver.hpp"
#include "resolve/NameResolver.hpp"
#include "source.hpp"
#include "syntax/ASTLowerer.hpp"
#include "syntax/Parser.hpp"
#include "syntax/ast.hpp"
#include "syntax/cst.hpp"
#include "syntax/lexer.hpp"
#include "types/TypeChecker.hpp"

namespace AOO {
    [[nodiscard]] inline LexResult lex(const SourceFile& source) {
        return detail::Scanner(source).scan();
    }
    [[nodiscard]] inline ParseResult parse(const SourceFile& source, const LexResult& lexed) {
        return detail::Parser(source, lexed).parseFile();
    }
    [[nodiscard]] inline AST lowerAST(const SourceFile& source, const LexResult& lexed, const ParseResult& parsed, Interner& interner) {
        return detail::ASTLowerer(source, lexed, parsed, interner).lower();
    }
    [[nodiscard]] inline ModuleGraph resolveModules(std::span<const ProgramFile> inputs, const Interner& interner, const CImports* headers = &CImports::empty()) {
        return ModuleResolver(inputs, interner, headers).resolve();
    }
    [[nodiscard]] inline FileNames resolveNames(const ProgramFile& file, const NameIndex& index, const Interner& interner) {
        return NameResolver(file, index, interner).resolve();
    }
    [[nodiscard]] inline ProgramTypes checkTypes(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner,
        std::size_t depth = InstantiationLimits::defaultDepth, GenericDefinitions* definitions = nullptr
    ) {
        return TypeChecker(index, names, interner, depth).check(definitions);
    }
    [[nodiscard]] inline MIR::Program lowerMIR(
        const NameIndex& index,
        const std::map<FileID, FileNames>& names,
        const Interner& interner,
        const ProgramTypes& types,
        MIR::Options options = {}
    ) {
        auto program = MIR::lower(index, names, interner, types, options);
        MIR::analyze(program, types, index, interner);
        GenericBodyChecks::publish(types.definitionWrites, program.diagnostics);
        return program;
    }
} // namespace AOO