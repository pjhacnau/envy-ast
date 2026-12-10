/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Survey.hpp
* Description: What the analyser says a dropped path is, before anything is run.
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

#include "Platform.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   How many translation units a project holds, and in which languages.
     *
     *   Every figure the analyser worked out before parsing anything. `skipped` is
     *   units in neither language — assembly, a resource script — and it is worth
     *   showing: a database of four hundred assembly files and three C ones is a
     *   project envy-ast is nearly the wrong tool for, and learning that from a
     *   finished report is learning it late.
     */
    struct Units
    {
        uint32_t total   = 0U;
        uint32_t c       = 0U;
        uint32_t cpp     = 0U;
        uint32_t skipped = 0U;
    };

    /*
     *   One `envy-ast describe` and what it said.
     *
     *   Asynchronous like every other child this window starts: Start() returns at
     *   once and Pump() is called from the frame loop until Finished() answers true.
     *   A describe of a large database is quick, but "quick" is not a promise this
     *   window may make about somebody else's project.
     */
    class Survey
    {
    public: // Running
        /**
         * @brief Ask the analyser what a path is.
         * @param analyser Where envy-ast.exe was found.
         * @param path     The project, as the intake screen resolved it.
         * @return true when the child started; Problem() says why not otherwise.
         */
        bool Start(const Analyser& analyser, const std::filesystem::path& path);

        /** @brief Read what the child has said. Called once a frame. */
        void Pump();

        /** @brief Whether a survey has been asked for at all. */
        bool Asked() const
        {
            return asked;
        }

        /** @brief Whether the answer is in. */
        bool Finished() const
        {
            return finished;
        }

        /** @brief Stop a survey in flight and forget it. */
        void Reset();

    public: // What it said
        /** @brief True when the analyser could read the project. */
        bool Readable() const
        {
            return readable;
        }

        /** @brief The unit counts. Meaningful once Finished() and Readable(). */
        const Units& Counts() const
        {
            return units;
        }

        /** @brief Why the project could not be read, or why the survey failed. */
        const std::string& Problem() const
        {
            return problem;
        }

        /**
         * @brief Where the analyser says the project's sources are.
         *
         * For a compilation database, the deepest directory holding every unit
         * it names, each resolved against its own entry's `directory` — which is
         * the analyser's reading of the database and not one this window could
         * make, since it reads no database. For a folder, the folder. Empty when
         * the analyser could not say: an unreadable database, or sources on two
         * drives.
         *
         * @return The directory; meaningful once Finished().
         */
        const std::filesystem::path& SourceRoot() const
        {
            return source_root;
        }

        /** @brief What the analyser wants said about the project, in its own words. */
        const std::vector<std::string>& Warnings() const
        {
            return warnings;
        }

        /** @brief One line for the intake screen, or empty while there is nothing to say. */
        std::string Line() const;

    private:                          // State
        Process     child;            ///< The describe run.
        bool        asked    = false; ///< Whether Start() was called.
        bool        finished = false; ///< Whether the answer is in.
        bool        readable = false; ///< What the document said.
        Units       units;            ///< What it counted.
        std::string document;         ///< Standard output, accumulated.
        std::string problem;          ///< Why there is no answer.

        std::filesystem::path source_root; ///< Where the sources are, as the analyser said.

        std::vector<std::string> warnings; ///< What the analyser said about the project.
    };
} // namespace envy_ast::ui
