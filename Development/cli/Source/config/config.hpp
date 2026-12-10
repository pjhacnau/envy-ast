/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: config.hpp
* Description: Local .envy-ast configuration: path exclusions and the project's
*              Boolean type.
*
* Comment: The config file is the one stable part of .envy-ast.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <string>
#include <vector>

namespace envy_ast
{
    /*
     *   Local project configuration stored in .envy-ast/config.json.
     *
     *   **Nothing here decides which guidelines apply.** That is the guideline
     *   re-categorization plan's job and only its job: a `disabled_rules` list
     *   lived here until 2026-09-03 and was withdrawn with `.envy-astignore`, for the
     *   same reason — a plan may Disapply only an Advisory guideline, while a list
     *   of rule IDs could silence a Required one with no rationale recorded
     *   anywhere.
     *
     *   What is left answers two different questions: which *files* are part of the
     *   program and which are reported on, and how to read a type the language does
     *   not describe.
     */
    struct Config
    {
        std::vector<std::string> exclude_paths;   // '*'/'?' globs of source paths
        std::vector<std::string> no_report_paths; // analysed, but findings suppressed

        // The typedef this project uses as its Boolean type, if it declared one
        // (e.g. "bool_t"). C90 has none and C99's `bool` is a <stdbool.h> macro, so a
        // bare-metal project defines its own and nothing in the source says so.
        std::string boolean_type;
    };

    /**
     * @brief  The default configuration written by `envy-ast init`.
     * @return An empty exclusion set (nothing excluded).
     */
    Config default_config();

    /**
     * @brief  Write configuration to <envy_ast_dir>/config.json.
     * @param  envy_ast_dir Path to the .envy-ast directory.
     * @param  config     Configuration to serialise (glaze).
     * @return true on success.
     */
    bool write_config(const std::string& envy_ast_dir, const Config& config);

    /**
     * @brief  Read configuration from <envy_ast_dir>/config.json.
     * @param  envy_ast_dir Path to the .envy-ast directory.
     * @return Parsed configuration, or the default if the file is absent/invalid.
     */
    Config read_config(const std::string& envy_ast_dir, std::string& problem);

    /**
     * @brief  Match text against a simple wildcard glob supporting '*' and '?'.
     * @param  pattern Glob pattern.
     * @param  text    Text to test.
     * @return true if the whole text matches the pattern.
     */
    bool glob_match(const std::string& raw_pattern, const std::string& raw_text);

    /**
     * @brief  Turn a path filter written on the command line into a matchable glob.
     * @param  argument A '*'/'?' glob, or the plain path of a file or a directory.
     * @return The glob to match source paths against.
     *
     * An argument carrying a wildcard is already a glob and is returned unchanged.
     * A plain path is resolved against the working directory and, when it names a
     * directory, widened to cover everything beneath it at any depth — naming a
     * vendor tree must not mean repeating the flag once per file.
     */
    std::string path_filter_to_glob(const std::string& argument);
} // namespace envy_ast
