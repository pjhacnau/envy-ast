/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Extract.hpp
* Description: The lines of source around a finding, and what each run of
*              characters in them is.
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

#include <Palette.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   One run of characters within a line, and what it is.
     *
     *   Byte offsets into the line's own text, which has already had its tabs
     *   expanded — so a span can be handed straight to a draw call without
     *   anything having to re-derive where it starts.
     */
    struct Span
    {
        uint32_t begin = 0U;           ///< First byte of the run.
        uint32_t end   = 0U;           ///< One past its last byte.
        Token    token = Token::Plain; ///< What the run is.
    };

    /*
     *   One line of the extract.
     *
     *   `spans` covers the whole of `text` with no gaps, so drawing the line is
     *   walking the spans and nothing else.
     */
    struct SourceLine
    {
        uint32_t          number = 0U; ///< 1-based, as the file numbers it.
        std::string       text;        ///< The line, tabs expanded, no line ending.
        std::vector<Span> spans;       ///< Its runs, in order, covering it whole.
    };

    /*
     *   The source around one finding.
     *
     *   Open() is total: it never throws, and a file that is absent, unreadable
     *   or too short leaves the object empty with Problem() saying which. That
     *   is an ordinary state rather than an error — a report outlives the tree
     *   it was made from — and the panel says so plainly and still shows the
     *   guideline, the category and the location.
     */
    class Extract
    {
    public: // Reading
        /**
         * @brief Read the lines around one line of a file.
         * @param file    What to read.
         * @param line    The 1-based line the finding is on.
         * @param context How many lines to take either side of it.
         * @return true when the file was read and holds that line.
         */
        bool Open(const std::filesystem::path& file, uint32_t line, uint32_t context);

        /** @brief Forget the file, as though none had been read. */
        void Clear();

    public: // What was read
        /** @brief Whether an extract is there to show. */
        bool Ready() const
        {
            return !lines.empty();
        }

        /** @brief Why there is none; empty when there is. */
        const std::string& Problem() const
        {
            return problem;
        }

        /** @brief The lines, in file order. */
        const std::vector<SourceLine>& Lines() const
        {
            return lines;
        }

        /** @brief The 1-based line the finding is on. */
        uint32_t Focus() const
        {
            return focus;
        }

        /**
         * @brief The finding's own line, with its leading and trailing space cut.
         *
         * The shape a deviation record's anchor wants: the CLI compares that
         * field whitespace-trimmed, so trimming here is what makes a record
         * this window writes match on the next run rather than read as stale.
         *
         * @return The line, or an empty string when none was read.
         */
        const std::string& FocusText() const
        {
            return focus_text;
        }

        /** @brief How wide the widest line number in the extract is, in digits. */
        uint32_t GutterDigits() const
        {
            return digits;
        }

    private: // Reading
        /**
         * @brief Read one file whole.
         * @param file What to read.
         * @param into Where to put it.
         * @return true when it was read.
         */
        static bool ReadWholeFile(const std::filesystem::path& file, std::string& into);

        /**
         * @brief Copy one line out of the buffer, expanding its tabs.
         * @param buffer The file.
         * @param begin  First byte of the line.
         * @param end    One past its last byte, before any line ending.
         * @return The line as it will be drawn.
         */
        static std::string LineText(const std::string& buffer, size_t begin, size_t end);

        /**
         * @brief Say what each run of characters in one line is.
         *
         * `open_comment` carries the one piece of state a line cannot decide for
         * itself — a block comment opened on an earlier line — in on entry and
         * out on return.
         *
         * @param text         The line, tabs already expanded.
         * @param open_comment Whether the line begins inside a block comment.
         * @param into         Where to put the runs.
         */
        static void Tokenize(const std::string& text, bool& open_comment,
                             std::vector<Span>& into);

    private:                                 // State
        std::vector<SourceLine> lines;       ///< The window of the file.
        std::string             problem;     ///< Why there is none, when there is none.
        std::string             focus_text;  ///< The finding's own line, trimmed.
        uint32_t                focus  = 0U; ///< The 1-based line it is on.
        uint32_t                digits = 1U; ///< Width of the widest line number.
    };
} // namespace envy_ast::ui
