/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Project.hpp
* Description: What a dropped path turned out to be.
*
* Comment:
*   The first screen accepts a folder, a .sln, a .vcxproj or a
*   compile_commands.json.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /** @brief What was dropped, or chosen from the dialog. */
    enum class IntakeKind
    {
        None,            ///< Nothing has been chosen yet.
        Folder,          ///< A directory, to be swept for something to start from.
        Solution,        ///< A Visual Studio solution.
        VcxProject,      ///< A Visual Studio C/C++ project.
        CompileDatabase, ///< A compile_commands.json.
        Unusable         ///< Something envy-ast cannot start from.
    };

    /** @brief One candidate found inside a folder. */
    struct Candidate
    {
        std::filesystem::path path;    ///< Where it is.
        std::string           display; ///< How to name it, relative to the folder, UTF-8.
    };

    /*
     *   The result of looking at one dropped path.
     *
     *   `problem` is the field to read first: when it is not empty nothing else
     *   is meaningful, and the screen prints it instead of pretending a project
     *   was accepted.
     */
    struct Intake
    {
        IntakeKind            kind = IntakeKind::None; ///< What the path itself is.
        std::filesystem::path root;                    ///< The path as given.
        std::string           display;                 ///< The path as UTF-8 text.
        std::string           problem; ///< Why it cannot be used; empty when it can.

        std::vector<Candidate> databases; ///< compile_commands.json files found.
        std::vector<Candidate> solutions; ///< .sln files found.
        std::vector<Candidate> projects;  ///< .vcxproj files found.

        bool swept     = false; ///< Whether the folder sweep ran at all.
        bool truncated = false; ///< Whether the sweep stopped at its cap.
    };

    /*
     *   Intake classification. Every member is static: it is a question about a
     *   path, and there is no state worth keeping between two of them.
     */
    class Project
    {
    public: // Classification
        /**
         * @brief Decide what a path is, and what is inside it when it is a folder.
         * @param utf8_path The path as UTF-8, exactly as the drop or the dialog gave it.
         * @return What was found; check `problem` before using anything else.
         */
        static Intake Classify(const std::string& utf8_path);

        /**
         * @brief Whether an intake is something envy-ast could be pointed at.
         * @param intake The classification.
         * @return true when the CLI has something to start from.
         */
        static bool Usable(const Intake& intake);

    public: // Presentation
        /**
         * @brief Name a kind for the interface.
         * @param kind The kind.
         * @return A short noun phrase, never null.
         */
        static const char* Describe(IntakeKind kind);

        /**
         * @brief What a path holds that another tool in a build may misread.
         *
         * A test of the name and nothing else: a space, a character
         * outside ASCII, or both. The analyser reads such a name correctly
         * and warns about it on every run; the intake screen says it
         * before the first one.
         *
         * @param utf8_path The path as UTF-8.
         * @return "a space", "a character outside ASCII", both joined by "and",
         *         or empty when the name holds neither.
         */
        static std::string Caution(const std::string& utf8_path);

    public: // Bounds of the sweep, stated so the screen can say them out loud
        /** @brief How deep a folder is swept: the folder and one level below. */
        static constexpr int kSweepDepth = 1;

        /** @brief How many subdirectories the sweep will open before stopping. */
        static constexpr int kSweepDirectories = 256;
    };
} // namespace envy_ast::ui
