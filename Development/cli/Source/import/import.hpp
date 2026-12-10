/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: import.hpp
* Description: Deriving a compilation database from MSBuild project files
*              (.vcxproj) and solutions (.sln).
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

#include <cstdint>

#include <string>
#include <vector>

namespace envy_ast
{
    /*
     *   One translation unit as the project describes it: the file, and the
     *   compile arguments derived for it. This is the compilation-database entry
     *   before it is written out.
     */
    struct ImportedUnit
    {
        std::string              file;      // absolute path to the source
        std::string              directory; // the project's directory
        std::vector<std::string> arguments; // clang arguments, argv[0] included
    };

    /*
     *   What a project or solution turned into, and everything about it that a
     *   person needs in order to decide whether to trust it.
     *
     *   The diagnostics are not decoration. A .vcxproj whose real settings live
     *   in an imported .props reads as a project with no include directories at
     *   all, and the resulting database is syntactically perfect and describes
     *   nothing. Anything that could produce that outcome is named here.
     */
    struct ImportResult
    {
        std::vector<ImportedUnit> units;

        std::string configuration; // the configuration actually used
        std::string platform;      // the platform actually used

        // Every configuration|platform pair the project offers, so the CLI can
        // list them when the requested one is not there.
        std::vector<std::string> available;

        // Projects read, in the order they were read. More than one only for a
        // solution.
        std::vector<std::string> projects;

        // Property sheets that were read, in the order they were entered. Useful
        // for seeing where a setting actually came from, and for confirming that
        // a project's shared configuration was picked up at all.
        std::vector<std::string> followed_imports;

        // Imports that were seen and *not* followed, each with why. Every one is
        // settings this module did not read, so every one is a reason the answer
        // may be short. Microsoft's own toolchain imports are not listed: they
        // appear in every project ever generated and would bury the rest.
        std::vector<std::string> unresolved_imports;

        // Anything else worth saying: a macro left unexpanded, a source that is
        // not on disk, a language standard with no Clang equivalent.
        std::vector<std::string> warnings;

        bool        failed = false; // nothing usable came out
        std::string error;          // why, when failed
    };

    /**
     * @brief  Derive a compilation database from an MSBuild project or solution.
     * @param  path          A .vcxproj or a .sln.
     * @param  configuration Configuration to take settings from, e.g. "Release".
     *                       Empty selects the first the project offers.
     * @param  platform      Platform to take settings from, e.g. "x64". Empty
     *                       selects the first offered for @p configuration.
     * @return What was derived, plus the diagnostics that qualify it.
     *
     * Never throws and never partially writes: on failure @c failed is set and
     * @c error says why.
     */
    ImportResult import_msbuild(const std::string& path, const std::string& configuration,
                                const std::string& platform);

    /**
     * @brief  Write an import as a compile_commands.json.
     * @param  result Units to write.
     * @param  path   File to write, created or replaced.
     * @return True when the file was written.
     */
    bool write_compilation_database(const ImportResult& result, const std::string& path);
} // namespace envy_ast
