#pragma once

#include <algorithm>
#include <optional>
#include <vector>

#include "AnalysisSession.hpp"

namespace AOO::LSP {
    // Recover the arguments of a written alias from its expanded type.
    inline std::optional<std::vector<Frontend::SemanticTypeID>> typeAliasArguments(Frontend::DeclarationRef alias,
        Frontend::SemanticTypeID actual, const Frontend::ProgramTypes& types, const Frontend::FunctionInstance* instance = nullptr) {
        using namespace Frontend;
        const auto pattern = [&]() -> const TypeAliasPattern* {
            if (instance && instance->source.file == alias.file) {
                const auto found = instance->typeAliasPatterns.find(alias.declaration.index);
                if (found != instance->typeAliasPatterns.end()) return &found->second;
            }
            const auto file = types.files.find(alias.file);
            if (file == types.files.end()) return nullptr;
            const auto found = file->second.typeAliasPatterns.find(alias.declaration.index);
            return found == file->second.typeAliasPatterns.end() ? nullptr : &found->second;
        }();
        if (!pattern) return {};
        const auto& table = types.table;
        const auto& parameters = pattern->parameters;
        std::vector<SemanticTypeID> arguments(parameters.size(), TypeTable::deferred);
        const auto match = [&](this const auto& self, SemanticTypeID written, SemanticTypeID concrete) -> bool {
            if (const auto param = std::ranges::find(parameters, written); param != parameters.end()) {
                auto& argument = arguments[param - parameters.begin()];
                if (argument == TypeTable::deferred) argument = concrete;
                return concrete == argument;
            }
            const auto& a = table[written];
            const auto& b = table[concrete];
            if (a.form != b.form || a.declaration != b.declaration || a.parts.size() != b.parts.size()
                || a.captures.size() != b.captures.size()) return false;
            if (written != concrete) {
                auto left = a, right = b;
                left.parts.clear(); right.parts.clear();
                left.captures.clear(); right.captures.clear();
                if (left != right) return false;
            }
            for (std::size_t i = 0; i < a.parts.size(); ++i)
                if (!self(a.parts[i], b.parts[i])) return false;
            for (std::size_t i = 0; i < a.captures.size(); ++i)
                if (!self(a.captures[i], b.captures[i])) return false;
            return true;
        };
        if (!match(pattern->target, actual)
            || std::ranges::any_of(arguments, [](SemanticTypeID arg) { return arg.index <= TypeTable::inferred.index; })) return {};
        return arguments;
    }
} // namespace AOO::LSP