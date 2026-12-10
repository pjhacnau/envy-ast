/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Editor.hpp
* Description: The guideline re-categorization plan, as a document somebody
*              edits — and the records that go with it.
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

#include <Deviations.hpp>
#include <Document.hpp>
#include <Palette.hpp>
#include <Plan.hpp>
#include <Report.hpp>
#include <Window.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   The plan editor, and the record schedule beside it.
     */
    class Editor
    {
    public: // What the page reports against
        /*
         *   One document the project answers for, and what it holds.
         *
         *   There are up to three and the analyser merges all of them: the
         *   project's own deviations file, the project's own plan, and **the
         *   plan the run was judged against** when that is one this
         *   installation ships. A page that read only the first two answered
         *   for the last of the three and called that the schedule — which is
         *   how a project judged against `embedded` showed twelve findings
         *   plated *Proposed* against an empty record page.
         */
        struct Source
        {
            std::string label;       ///< What to call the document on screen.
            bool        ours = true; ///< The project's own, or borrowed.

            std::vector<Record> holds; ///< Its deviation records.
            std::vector<Moved>  moves; ///< Its re-categorizations.
        };

    public: // Frame
        /**
         * @brief Attach the host window (fonts).
         * @param host The window drawing this screen.
         */
        void AttachWindow(Window* host);

        /**
         * @brief Point at a project and read what it already holds.
         * @param project_root     The project root, as UTF-8.
         * @param profile_argument What the run's `--profile=` named, verbatim —
         *                         a shipped plan's bare name, a path, or empty.
         *                         **Not the report's plan line**, which is what
         *                         the plan calls itself and reads "embedded
         *                         (extends x)" where it extends one: a label for
         *                         a reader, not something that resolves to a
         *                         file. It is also read off a report that has
         *                         not been loaded yet at the moment this is
         *                         called, so it was always empty.
         */
        void Open(const std::string& project_root, const std::string& profile_argument);

        /** @brief Forget the project. */
        void Clear();

        /**
         * @brief Draw the plan page.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said, for the guidelines and the counts.
         * @param width  How wide the page is, the navigation column excluded.
         * @param height How tall it is.
         */
        void DrawPlan(bool dark, const Report& report, float width, float height);

        /**
         * @brief Draw the record schedule.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said, for the guideline references.
         * @param width  How wide the page is, the navigation column excluded.
         * @param height How tall it is.
         */
        void DrawReported(bool dark, const Report& report, float width, float height);

        /**
         * @brief Open the editor on one guideline.
         *
         * How the finding panel routes here: the decision is guideline-wide, so
         * it is taken where its blast radius is on screen rather than beside one
         * finding.
         *
         * @param rule_id The rule identifier, e.g. "R133".
         */
        void Select(const std::string& rule_id);

        /**
         * @brief Whether the plan on disk changed and the page must be re-read.
         *
         * Consumed by the caller, exactly as the project page's own requests
         * are: the finding panel holds its own copy of both documents, and a
         * move written here makes that copy stale.
         *
         * @return true when something was written.
         */
        bool TakeWriteNotice();

        /**
         * @brief Whether the reader asked for the evidence report from the record page.
         *
         * Consumed by the caller. The record page used to hand a reader the
         * schedule of records as tab-separated text assembled here; that is the
         * analyser's Schedule B now, in a document it can sign, and the button
         * that copied the old one asks for the new one instead.
         *
         * @return true when the report was asked for.
         */
        bool TakeEvidenceRequest();

    private: // The plan page
        /**
         * @brief The guideline list.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said.
         * @param width  How wide the list is.
         * @param height How tall it is.
         */
        void DrawList(bool dark, const Report& report, float width, float height);

        /**
         * @brief One row of it.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said.
         * @param at     Index into the report's guidelines.
         */
        void DrawListRow(bool dark, const Report& report, uint32_t at);

        /**
         * @brief How tall the head of the list is.
         *
         * Worked out from the fonts and the style in force **this** frame, never
         * from what the head measured last one: a screen that positions itself
         * from its own measured extent does not converge, and it reads as a
         * trembling interface.
         *
         * @return The height, in pixels.
         */
        float HeadHeight() const;

        /**
         * @brief The head of the list: what it holds, and how to narrow it.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said.
         * @param width  How wide the column is.
         * @param height How tall the head is.
         */
        void DrawListHead(bool dark, const Report& report, float width, float height);

        /**
         * @brief The foot of it, which counts what the plan holds.
         * @param dark   Whether the dark theme is active.
         * @param width  How wide the column is.
         * @param height How tall the foot is.
         */
        void DrawListFoot(bool dark, float width, float height);

        /**
         * @brief The pane arguing one guideline.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said.
         * @param width  How wide the pane is.
         * @param height How tall it is.
         */
        void DrawPane(bool dark, const Report& report, float width, float height);

        /**
         * @brief The control offering the moves the standard permits.
         * @param dark Whether the dark theme is active.
         * @param from The category the standard itself gives the guideline.
         */
        void DrawLegality(bool dark, Category from);

        /**
         * @brief The plan as a document: who wrote it, and who agreed it.
         *
         * Shown where the argument would be when no guideline is chosen, which
         * is where a reader opening the page lands. It is the half of the file
         * that makes it a compliance document rather than a configuration, and
         * it is the half nobody fills in unless a screen says it is empty.
         *
         * @param dark Whether the dark theme is active.
         * @param wrap How wide the block may run.
         */
        void DrawDocument(bool dark, float wrap);

        /**
         * @brief What the whole plan does to the run on screen.
         *
         * A band across the foot of the page: the findings of each category as
         * this run reported them, and -- while a move is pending -- what that
         * move would make of them, with the exit code it would produce. Both
         * figures are counted over findings the analyser already reported.
         *
         * @param dark   Whether the dark theme is active.
         * @param report What the run said.
         * @param width  How wide the page is.
         * @param height How tall the band is.
         */
        void DrawVerdict(bool dark, const Report& report, float width, float height);

        /**
         * @brief One card of it.
         * @param dark   Whether the dark theme is active.
         * @param label  What the figure counts.
         * @param accent What colour that is.
         * @param now    The figure as the run stands.
         * @param then   The figure the pending move would make of it.
         * @param moving Whether a move is pending at all.
         * @param width  How wide the card is.
         */
        void DrawFigure(bool dark, const char* label, Accent accent, uint32_t now,
                        uint32_t then, bool moving, float width);

        /**
         * @brief What the pending move would do to the run on screen.
         * @param dark   Whether the dark theme is active.
         * @param report What the run said.
         * @param at     Index into the report's guidelines.
         * @param wrap   How wide the block may run.
         */
        void DrawCost(bool dark, const Report& report, uint32_t at, float wrap);

    private: // Reading the document
        /**
         * @brief Which categories a plan may move a guideline to.
         *
         * **The analyser's table, restated.** `may_move` in the CLI's
         * `profile.cpp` is the authority and this is a second copy of it, which
         * is a shape this repository distrusts on principle. Two things bound
         * the risk and both are worth stating rather than assuming: the table is
         * four rows the standard itself fixes, and a plan the analyser does not
         * permit is **refused before a line of source is read**, exit 2 — so a
         * drift here surfaces as a refusal the reader sees, never as a wrong
         * answer nobody notices. The fix is `may_move_to` on
         * `envy-ast rules --format=json`, which waits on `Process` growing a
         * second pipe.
         *
         * @param from The category the standard gives the guideline.
         * @return The categories it may be judged at instead, never including
         *         `from` itself.
         */
        static std::vector<Category> Offered(Category from);

        /**
         * @brief The plan's entry for a guideline, if it has one.
         * @param report What the run said.
         * @param at     Index into the report's guidelines.
         * @return The entry, or null.
         */
        const Moved* Entry(const Report& report, uint32_t at) const;

        /**
         * @brief The category the standard itself gives a guideline.
         * @param guideline The descriptor.
         * @return The category before any plan moved it.
         */
        static Category Standing(const Guideline& guideline);

        /**
         * @brief Count the findings of every guideline, once.
         * @param report What the run said.
         */
        void Tally(const Report& report);

        /**
         * @brief The category a guideline is actually judged at today.
         * @param report What the run said.
         * @param at     Index into the report's guidelines.
         * @return The plan's category where it moves the guideline, the
         *         standard's where it does not.
         */
        Category Effective(const Report& report, uint32_t at) const;

        /**
         * @brief Whether a move on a guideline came from the plan this one extends.
         *
         * The run was judged against some plan, and the report says which
         * guidelines that plan moved. A move the report knows about and the
         * project's own file does not is inherited -- shown in place and marked,
         * never copied, because a project that copies nine entries out of
         * `embedded` has taken a fork of it without saying so.
         *
         * @param report What the run said.
         * @param at     Index into the report's guidelines.
         * @return true when the move is somebody else's.
         */
        bool Inherited(const Report& report, uint32_t at) const;

        /**
         * @brief The descriptor a record's own spelling names.
         *
         * A record names a guideline the way whoever wrote it names one --
         * "R107", "Rule 11.4", or the reference in full -- so all three are
         * tried, exactly as `Plan::Find` tries them.
         *
         * @param report   What the run said.
         * @param spelling What the record calls the guideline.
         * @return The descriptor, or null when this run's catalog has none.
         */
        static const Guideline* Describes(const Report& report, const std::string& spelling);

        /**
         * @brief Every document this run answers for, in the order they merge.
         * @return The documents that hold anything.
         */
        std::vector<Source> Sources() const;

        /**
         * @brief What a record covers, as a row shows it.
         * @param record The record.
         * @return A file and line relative to the project, a scope, or
         *         "every file".
         */
        std::string Covers(const Record& record) const;

        /**
         * @brief Name the document a row came from.
         * @param dark   Whether the dark theme is active.
         * @param source The document.
         */
        void DrawFrom(bool dark, const Source& source);

        /** @brief Fill the pending fields from what the plan currently says. */
        void Load(const Report& report);

        /** @brief Whether the row at `at` passes the list's filter. */
        bool Passes(const Report& report, uint32_t at) const;

        /**
         * @brief Whether the argument on screen differs from the one on disk.
         * @param report What the run said.
         * @return true when there is something to save, and something to revert.
         */
        bool Dirty(const Report& report) const;

    private:                      // State
        Window* window = nullptr; ///< Host window; null until attached.

        Plan       plan;       ///< The project's own re-categorization plan.
        Deviations deviations; ///< Its records.

        /*
         *   The plans this run answers for that the project does not own.
         *
         *   The plan named on the command line when one was named — the flag
         *   wins, and the project's own is then not read at all — otherwise the
         *   chain the project's own `extends`. Read so the record page can
         *   answer for them, and never writable: a window that wrote into a
         *   shipped document would change what every other project on this
         *   machine is judged by.
         */
        std::vector<Plan> borrowed;

        std::string root;               ///< The project root, as UTF-8.
        std::string starts_from;        ///< The plan a new one should extend.
        std::string notice;             ///< What just happened, said on the page.
        bool        notice_bad = false; ///< Whether that was a refusal.
        bool        wrote      = false; ///< Something was written to disk.
        bool        evidence   = false; ///< The evidence report was asked for.

        /* Which guideline the pane is arguing, as an index into the report's
           descriptors. Held as an index rather than a copy for the reason the
           finding detail holds one: the report outlives the selection, and a
           copy would go on describing a guideline a new run had replaced. */
        uint32_t chosen = kNoGuideline;

        /* The move being argued, which is not the move on disk until Save. The
           pending/chosen split the standard-and-plan window already uses: a
           compliance document is not edited live under somebody who is halfway
           through the argument. */
        Category    pending = Category::Unknown; ///< The category being moved to.
        std::string rationale;                   ///< The argument for it.

        std::vector<uint32_t> findings; ///< Findings per guideline.
        std::vector<uint32_t> files;    ///< Files those findings are in.
        std::vector<uint32_t> excused;  ///< Of those, how many an approved record covers.
        uint32_t tallied_for = 0U;      ///< How many findings `findings` was built from.

        std::string typed_name; ///< What the reader is calling the plan, before Save.

        int32_t     filter = 0; ///< 0 moved by this plan, 1 reported here, 2 all.
        std::string typed;      ///< What the reader typed to narrow the list.

    public: // No guideline is chosen
        /** @brief The value `chosen` takes when the pane is arguing nothing. */
        static constexpr uint32_t kNoGuideline = 0xFFFFFFFFU;
    };
} // namespace envy_ast::ui
