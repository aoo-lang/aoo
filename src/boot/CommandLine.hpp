#pragma once

#include <charconv>
#include <format>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <CLI/CLI.hpp>

#include "StageOutputs.hpp"
#include "splashes.hpp"
#include "WarningCodes.hpp"

namespace AOO::Boot {
    struct HelpFormatter : CLI::Formatter {
        inline std::string make_help(const CLI::App* app, std::string name, CLI::AppFormatMode mode) const override {
            return '\n' + make_description(app) + make_usage(app, std::move(name))
                + groupedOptions(app) + make_subcommands(app, mode) + make_footer(app);
        }

        inline std::string make_usage(const CLI::App*, std::string) const override {
            return "Usage: aoo [OPTIONS] [FILES...]\n"
                   "       aoo lsp [OPTIONS]\n";
        }

        // Include the positional input with the other ways to supply source.
        inline std::string groupedOptions(const CLI::App* app) const {
            std::string help;
            for (std::string_view group : {"GENERAL", "INPUTS", "C HEADERS", "COMPILATION", "LINKING", "WINDOWS", "OUTPUT"}) {
                help += '\n';
                help += group;
                help += ":\n";
                for (const auto* option : app->get_options([&](const auto* opt) { return opt->get_group() == group; }))
                    help += make_option(option, option->get_positional());
            }
            return help;
        }

        inline std::string make_option(const CLI::Option* option, bool positional) const override {
            auto name = positional ? std::string("FILES...") : make_option_name(option, false);
            if (!positional && option->get_type_size() != 0) {
                const auto argument = option->get_type_name();
                const auto validator = argument.find(':');
                name += ' ';
                name += argument.substr(0, validator == argument.find(":{") ? argument.npos : validator);
            }
            for (std::size_t comma = 0; (comma = name.find(',', comma)) != std::string::npos; comma += 2)
                if (comma + 1 < name.size() && name[comma + 1] != ' ') name.insert(comma + 1, " ");
            return row(name, option->get_description());
        }

        inline std::string row(std::string_view name, std::string_view description) const {
            return row(name, description, get_column_width());
        }

        static inline std::string row(std::string_view name, std::string_view description, std::size_t column) {
            std::ostringstream out;
            out << "  " << name;
            if (name.size() >= column - 2) out << '\n' << std::string(column, ' ');
            else out << std::string(column - 2 - name.size(), ' ');
            CLI::detail::streamOutAsParagraph(out, std::string(description), 80 - column, std::string(column, ' '), true);
            out << '\n';
            return out.str();
        }

        // The driver recognizes this subcommand before CLI11 parses the options.
        inline std::string make_subcommands(const CLI::App*, CLI::AppFormatMode) const override {
            return "\nSUBCOMMANDS:\n" + row("lsp", "Start the language server over standard input and output.");
        }
    };

    struct CommandLine : AnalysisOptions {
        std::vector<std::string> libraryPaths, libraries, requests;
        std::string outputPath, preference = "speed";
        unsigned optimization = 0;
        std::optional<WindowsSubsystem> windowsSubsystem;

        inline const CLI::Option* configure(CLI::App& app) {
            app.allow_windows_style_options(false);
            app.description("The AOO toolchain executable");
            app.footer("https://aoo-lang.org\nhttps://github.com/aoo-lang/aoo\n\nCopyright © 2026 LJM12914. Released under the MIT License.");
            // CLI11 calls this for each help text and puts the result before the footer above.
            app.footer([] { return std::string(randomSplash()) + '\n'; });
            const auto formatter = std::make_shared<HelpFormatter>();
            app.formatter(formatter);
            app.set_help_flag("-h,--help", "Display this help and exit.")->group("GENERAL");
            app.set_version_flag("-v,--version", "0.0.1", "Display program version information and exit.")->group("GENERAL");
            app.set_help_all_flag();

            auto repeated = [&app](const char* flag, auto& values, const char* description, const char* argument, const char* group) {
                app.add_option(flag, values, description)->type_name(argument)->expected(1)->allow_extra_args(false)->take_all()->group(group);
            };
            app.add_option("files", inputFiles, "AOO files or directories, C headers, COFF objects and libraries.")->type_name("FILE")->group("INPUTS");
            repeated("--literal-code", literals, "Join source text from each occurrence with a newline.", "CODE", "INPUTS");
            const auto toggle = [&](const char* flag, bool& setting, bool enabled, const char* description, const char* group) {
                app.add_flag_callback(flag, [&setting, enabled] { setting = enabled; }, description)->trigger_on_parse()->group(group);
            };
            const auto each = [&](const char* flag, auto handler, const char* description, const char* argument, const char* group) {
                app.add_option_function<std::string>(flag, std::move(handler), description)
                    ->type_name(argument)->trigger_on_parse()->group(group);
            };
            toggle("--no-std", noStd, true, "Omit the shipped standard library.", "INPUTS");
            toggle("--std", noStd, false, "Include the shipped standard library.", "INPUTS");
            each("--no-std-module", [this](const std::string& module) { excludedModules.push_back(module); },
                "Omit one exact shipped module. Repeat to omit several.", "MODULE", "INPUTS");
            each("--std-module", [this](const std::string& module) { std::erase(excludedModules, module); },
                "Cancel an exclusion of an exact shipped module.", "MODULE", "INPUTS");

            repeated("-I", includePaths, "Add a C header search directory.", "DIR", "C HEADERS");
            repeated("-D", definitions, "Define a C preprocessor macro.", "NAME[=VALUE]", "C HEADERS");

            const auto validateFlag = [](const std::string& value, const char* flag) {
                if (value.empty()) throw CLI::ValidationError(flag, "Expected a nonempty flag name.");
                if (value.contains('=')) throw CLI::ValidationError(flag, "Write `--option " + value + "` to set an option.");
            };
            each("--flag", [this, validateFlag](const std::string& value) {
                validateFlag(value, "--flag");
                buildFlags.insert(value);
            }, "Enable a named build flag.", "NAME", "COMPILATION");
            each("--no-flag", [this, validateFlag](const std::string& value) {
                validateFlag(value, "--no-flag");
                buildFlags.erase(value);
            }, "Cancel a named build flag.", "NAME", "COMPILATION");
            each("--option", [this](const std::string& value) {
                const auto equal = value.find('=');
                if (value.empty() || equal == 0)
                    throw CLI::ValidationError("--option", "Expected a nonempty option name.");
                if (equal == value.npos)
                    throw CLI::ValidationError("--option", "Expected NAME=VALUE. Write `--flag " + value + "` to set a flag.");
                buildOptions.insert_or_assign(value.substr(0, equal), value.substr(equal + 1));
            }, "Set the text of a named build option.", "NAME=VALUE", "COMPILATION");
            app.add_option("--target", target, "Target platform (default: " + target + ").")
                ->type_name("TARGET")->take_last()->check(CLI::IsMember({"x86_64-windows-msvc"}))->group("COMPILATION");
            app.add_option("-O", optimization, "Optimization level from 0 through 3 (default: " + std::to_string(optimization) + ").")
                ->type_name("LEVEL")->take_last()->check(CLI::Range(0u, 3u))->group("COMPILATION");
            app.add_option("--optimize-for", preference, "Optimization preference (default: " + preference + ").")
                ->type_name("GOAL")->take_last()->check(CLI::IsMember({"speed", "size"}))->group("COMPILATION");
            app.add_option_function<std::string>(
                "--instantiation-depth",
                [this](const std::string& value) {
                    const auto end = value.data() + value.size();
                    const auto parsed = std::from_chars(value.data(), end, instantiationDepth);
                    if (parsed.ec != std::errc{} || parsed.ptr != end || !instantiationDepth)
                        throw CLI::ValidationError("--instantiation-depth", "Expected a positive integer.");
                },
                "Maximum depth of nested instantiations. Enter a positive integer (default: " + std::to_string(instantiationDepth) + ")."
            )->type_name("N")->take_last()->default_str(std::to_string(instantiationDepth))->group("COMPILATION");
            toggle("--no-wrappable-checks", unchecked, true, "Use wrapping arithmetic for runtime wrappable operations.", "COMPILATION");
            toggle("--wrappable-checks", unchecked, false, "Check runtime wrappable operations.", "COMPILATION");
            const auto warning = [&](const char* flag, bool enabled, const char* description) {
                each(flag, [this, flag, enabled](const std::string& code) {
                    if (code != "all" && !Frontend::findWarning(code))
                        throw CLI::ValidationError(flag, "Unknown warning code " + Frontend::diagnosticCode(code) + ".");
                    warnings.set(code, enabled);
                }, description, "CODE", "COMPILATION");
            };
            warning("--no-warning", false, "Disable the given warning code, or all warnings with 'all'.");
            warning("--warning", true, "Enable the given warning code, or all warnings with 'all'.");
            toggle("--warnings-as-errors", warnings.asErrors, true, "Treat enabled warnings as errors.", "COMPILATION");
            toggle("--no-warnings-as-errors", warnings.asErrors, false, "Keep enabled warnings at warning severity.", "COMPILATION");

            repeated("-L", libraryPaths, "Add a library search directory.", "DIR", "LINKING");
            repeated("-l", libraries, "Link a named library.", "NAME", "LINKING");
            app.add_option_function<std::string>("--crt", [this](const std::string& value) {
                crt = value == "static" ? CRuntime::Static : CRuntime::Dynamic;
            }, "Choose the C runtime (default for executables: static).")
                ->type_name("MODE")->take_last()->check(CLI::IsMember({"static", "dynamic"}))->group("LINKING");
            app.add_option_function<std::string>("--windows-subsystem", [this](const std::string& value) {
                windowsSubsystem = value == "console" ? WindowsSubsystem::Console : WindowsSubsystem::Windows;
            }, "Choose the executable subsystem (default: console).")
                ->type_name("SUBSYSTEM")->take_last()->check(CLI::IsMember({"console", "windows"}))->group("WINDOWS");

            auto* emit = app.add_option_function<std::string>(
                "--emit",
                [this](const std::string& spec) { requests.push_back(spec); },
                "Emit the specified output. Repeat for multiple outputs."
            );
            emit->type_name(std::format("KIND:{{{}}}[=PATH]", CLI::detail::join(stageNames, ",")))->trigger_on_parse()->group("OUTPUT");
            app.add_flag_callback("-c", [this] { requests.emplace_back("obj"); }, "Short for --emit obj.")->trigger_on_parse()->group("OUTPUT");
            const auto* outputOption = app.add_option("-o,--output", outputPath, "Write the single requested output to FILE.")
                ->type_name("FILE")->take_last()->group("OUTPUT");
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
            append("--flag", buildFlags);
            for (const auto& [name, value] : buildOptions)
                args.insert(args.end(), {"--option", name + "=" + value});
            append("-L", libraryPaths);
            append("-l", libraries);
            if (crt) args.insert(args.end(), {"--crt", *crt == CRuntime::Static ? "static" : "dynamic"});
            if (windowsSubsystem)
                args.insert(args.end(), {"--windows-subsystem", *windowsSubsystem == WindowsSubsystem::Console ? "console" : "windows"});
            append("--no-std-module", excludedModules);
            append("--literal-code", literals);
            args.insert(args.end(), {"--instantiation-depth", std::to_string(instantiationDepth)});
            if (noStd) args.emplace_back("--no-std");
            if (unchecked) args.emplace_back("--no-wrappable-checks");
            if (!warnings.enabledByDefault) args.insert(args.end(), {"--no-warning", "all"});
            for (const auto& [code, enabled] : warnings.overrides)
                args.insert(args.end(), {enabled ? "--warning" : "--no-warning", code});
            if (warnings.asErrors) args.emplace_back("--warnings-as-errors");
            args.emplace_back("--");
            args.insert(args.end(), inputFiles.begin(), inputFiles.end());
            return args;
        }
    };
} // namespace AOO::Boot