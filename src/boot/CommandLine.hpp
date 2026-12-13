#pragma once

#include <string>
#include <vector>

#include <CLI/CLI.hpp>

#include "SourceInputs.hpp"

namespace AOO::Boot {
    struct CommandLine : AnalysisOptions {
        std::vector<std::string> libraryPaths, libraries, requests;
        std::string outputPath, preference = "speed";
        unsigned optimization = 0;

        inline const CLI::Option* configure(CLI::App& app) {
            app.allow_windows_style_options(false);
            const auto formatter = app.get_formatter();
            formatter->long_option_alignment_ratio(2.0f / static_cast<float>(formatter->get_column_width()));
            app.set_version_flag("-v,--version", "0.0.1");
            app.set_help_flag("-h,--help");
            app.set_help_all_flag();

            auto repeated = [&app](const char* flag, auto& values, const char* description, const char* argument) {
                app.add_option(flag, values, description)->type_name(argument)->expected(1)->allow_extra_args(false)->take_all();
            };
            repeated("-I", includePaths, "Add a C header search directory.", "DIR");
            repeated("-D", definitions, "Define a C preprocessor macro.", "NAME[=VALUE]");
            repeated("-L", libraryPaths, "Add a library search directory.", "DIR");
            repeated("-l", libraries, "Link a named library.", "NAME");
            repeated("--no-std-module", excludedModules, "Omit one exact shipped module.", "MODULE");
            app.add_flag("--no-std", noStd, "Omit the shipped standard library.");

            const auto* outputOption = app.add_option("-o,--output", outputPath, "Write the single requested output to FILE.")->type_name("FILE")->take_last();
            app.add_option("--target", target, "Target platform.")->take_last()->check(CLI::IsMember({"x86_64-windows-msvc"}));
            app.add_option("-O", optimization, "Optimization level (0 through 3).")->take_last()->check(CLI::Range(0u, 3u));
            app.add_option("--optimize-for", preference, "Optimize for speed or size.")->take_last()->check(CLI::IsMember({"speed", "size"}));
            app.add_flag("--no-wrappable-checks", unchecked, "Use wrapping arithmetic for runtime wrappable operations.");

            auto* emit = app.add_option_function<std::string>(
                "--emit",
                [this](const std::string& spec) { requests.push_back(spec); },
                "Emit token, cst, ast, names, types, mir, ir, asm, obj or exe. Repeat for multiple outputs."
            );
            emit->type_name("KIND[=PATH]")->trigger_on_parse();
            app.add_flag_callback("-c", [this] { requests.emplace_back("obj"); }, "Short for --emit obj.")->trigger_on_parse();
            repeated("--literal-code", literals, "Join source text from each occurrence with a newline.", "CODE");
            app.add_option("files", inputFiles, "AOO files or directories, C headers, COFF objects and libraries.")->type_name("FILE");
            return outputOption;
        }

        // Running in the editor always writes a fresh executable. Keep every
        // program option, but never reuse output destinations from settings.
        inline std::vector<std::string> runArguments() const {
            std::vector<std::string> args{"--target", target, "-O", std::to_string(optimization), "--optimize-for", preference};
            auto append = [&](const char* flag, const auto& values) {
                for (const auto& value : values) args.insert(args.end(), {flag, value});
            };
            append("-I", includePaths);
            append("-D", definitions);
            append("-L", libraryPaths);
            append("-l", libraries);
            append("--no-std-module", excludedModules);
            append("--literal-code", literals);
            if (noStd) args.emplace_back("--no-std");
            if (unchecked) args.emplace_back("--no-wrappable-checks");
            args.emplace_back("--");
            args.insert(args.end(), inputFiles.begin(), inputFiles.end());
            return args;
        }
    };
} // namespace AOO::Boot