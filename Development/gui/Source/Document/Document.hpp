/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Document.hpp
* Description: The conventions the compliance documents this window writes are
*              written in.
*
* Comment:
*   Two screens write into the same two files — the finding panel records a
*   deviation, the plan editor records a re-categorization — and a third reads
*   them back.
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

#include <string>

namespace envy_ast::ui
{
    /*
     *   How this window spells the things a compliance document carries.
     *
     *   Every member is static: these are conventions, not state.
     */
    class Document
    {
    public: // Dates
        /**
         * @brief Today, as the machine reckons it.
         *
         * **Local, not UTC.** The reader asked for the date on their computer,
         * and the date on somebody's computer is their own; a record dated a
         * day earlier than the day they wrote it reads as a mistake whatever
         * the zone argument for it.
         *
         * @return The date as dd-mm-yyyy.
         */
        static std::string Today();

        /**
         * @brief A stored date, in the order this window shows dates.
         *
         * Day-first already: returned unchanged. Year-first, which is what a
         * record written before 2026-09-16 carries: converted, for display and
         * for the field a reader edits. Anything else — a date somebody typed
         * by hand into the file — is returned as it stands rather than guessed
         * at, because a date this code cannot read is one it must not reorder.
         *
         * @param stored What the file holds.
         * @return The date as dd-mm-yyyy where that can be said with certainty.
         */
        static std::string DayFirst(const std::string& stored);

        /**
         * @brief Whether a string is a date this window would write.
         * @param text The candidate.
         * @return true when it is dd-mm-yyyy and names a day that exists, in a
         *         year from 0001 -- the analyser's own reading of a date.
         */
        static bool IsDate(const std::string& text);

        /**
         * @brief Keep a date field typeable.
         *
         * Digits only, with the separators put in as the reader types and a cap
         * at ten characters. Written as an ImGui input callback because the
         * alternative — validating on the way out — lets somebody type
         * something the field will silently drop.
         *
         * **Paste goes through this one character at a time**, so pasting a
         * year-first date would otherwise arrive as eight digits and be
         * regrouped into nonsense. The edit callback re-reads the whole buffer
         * for exactly that reason.
         *
         * @param data ImGui's callback data, as `ImGuiInputTextCallbackData*`.
         * @return Zero, which is what ImGui expects.
         */
        static int32_t DateField(void* data);

    public: // Paths
        /**
         * @brief A file as the analyser resolves it: absolute, normal, `/`-separated.
         *
         * A relative path is taken against the project root, as the analyser
         * takes an anchor against the directory it is started in, and `.` and
         * `..` are resolved lexically — which the analyser does to both the
         * anchor and the finding's file, so two spellings of one file compare
         * equal here exactly when they do there. An empty path, a record that is
         * scoped rather than anchored, stays empty.
         *
         * @param root The project root, as UTF-8.
         * @param path A record's anchor or a finding's file.
         * @return The form two spellings of one file agree on.
         */
        static std::string Resolved(const std::string& root, const std::string& path);

        /**
         * @brief A path relative to the project, as a record stores it and a row shows it.
         *
         * The one answer this window has to how a committed document spells a
         * file: the finding panel stores it, and the panel and the plan editor
         * show it, so what a row says is what the file says. Lexical,
         * `/`-separated, and allowed to begin `..` — a source beside the root,
         * such as `../src/a.c` from a `build/` directory holding the
         * compilation database, is still relative to the root, and the analyser
         * resolves it identically. The path is returned whole only where no
         * relative form exists: a file on another drive or share.
         *
         * @param root The project root, as UTF-8.
         * @param path The file, as the report spells it — or already relative to
         *             the root, as a deviation record anchors it.
         * @return The path relative to the root, forward-slashed.
         */
        static std::string Relative(const std::string& root, const std::string& path);
    };
} // namespace envy_ast::ui
