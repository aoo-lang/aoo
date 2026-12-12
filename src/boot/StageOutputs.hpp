#pragma once

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include "SourceInputs.hpp"

namespace AOO::Boot {
    enum struct Stage { Token, CST, AST, Names, Types, MIR, IR, Assembly, Object, Executable };
    inline constexpr std::array<std::string_view, 10> stageNames{"token", "cst", "ast", "names", "types", "mir", "ir", "asm", "obj", "exe"};

    struct StageOutputs {
        std::map<Stage, std::filesystem::path> paths;
        std::map<Stage, std::ofstream> files;

        inline bool request(std::string_view spec) {
            const auto equal = spec.find('=');
            const auto name = spec.substr(0, equal);
            const auto it = std::ranges::find(stageNames, name);
            if (it == stageNames.end() || (equal != spec.npos && equal + 1 == spec.size())) {
                std::cerr << "error: invalid --emit argument '" << spec << "'\n";
                return false;
            }
            paths[static_cast<Stage>(it - stageNames.begin())] = equal == spec.npos ? std::filesystem::path{} : SourceInputs::filesystemPath(spec.substr(equal + 1));
            return true;
        }

        inline std::optional<std::filesystem::path> destination(Stage stage) const {
            auto it = paths.find(stage);
            if (it == paths.end()) return std::nullopt;
            return it->second;
        }

        inline bool prepare(const SourceInputs& inputs, const std::filesystem::path& first, const std::optional<std::string>& output) {
            if (paths.empty()) paths.try_emplace(Stage::Executable);
            if (output) {
                if (output->empty() || paths.size() != 1 || !paths.begin()->second.empty()) {
                    std::cerr << "error: -o requires one output kind without an explicit path\n";
                    return false;
                }
                paths.begin()->second = SourceInputs::filesystemPath(*output);
            }
            bool stdoutUsed = false;
            std::vector<std::filesystem::path> destinations;
            for (auto& [stage, path] : paths) {
                if (path.empty() && stage >= Stage::Object)
                    path = first.filename().replace_extension(stage == Stage::Object ? ".obj" : ".exe");
                if (path.empty()) {
                    if (stdoutUsed) {
                        std::cerr << "error: two outputs request stdout\n";
                        return false;
                    }
                    stdoutUsed = true;
                    continue;
                }
                if (inputs.contains(path)) {
                    std::cerr << SourceInputs::utf8(path) << ": error: output file is also a source input or link input\n";
                    return false;
                }
                if (std::ranges::any_of(destinations, [&](const auto& other) { return SourceInputs::samePath(path, other); })) {
                    std::cerr << SourceInputs::utf8(path) << ": error: two outputs have the same path\n";
                    return false;
                }
                destinations.push_back(path);
            }
            for (const auto& [stage, path] : paths) {
                if (stage > Stage::MIR) break;
                if (!path.empty()) {
                    files[stage].open(path, std::ios::binary);
                    if (!files.at(stage)) {
                        std::cerr << SourceInputs::utf8(path) << ": error: could not open output file\n";
                        return false;
                    }
                }
                stream(stage) << "{\"kind\":\"" << stageNames[static_cast<unsigned>(stage)] << "\",\"schema\":1}\n";
            }
            return true;
        }

        inline std::ostream& stream(Stage stage) {
            return files.contains(stage) ? static_cast<std::ostream&>(files.at(stage)) : std::cout;
        }

        inline bool finish() {
            std::cout.flush();
            bool ok = std::cout.good();
            for (auto& [stage, file] : files) {
                file.close();
                ok &= file.good();
            }
            if (!ok) std::cerr << "error: could not write stage output\n";
            return ok;
        }
    };
} // namespace AOO::Boot