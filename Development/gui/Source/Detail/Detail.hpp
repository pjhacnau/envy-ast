/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Detail.hpp
* Description: One finding, in full — what the guideline requires, where it is,
*              and what a reviewer may do about it.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: the covering
*                                    deviation record,
*                                    relative paths,
*                                    evidence answer redrawn
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <Deviations.hpp>
#include <Extract.hpp>
#include <Plan.hpp>
#include <Report.hpp>
#include <Window.hpp>

#include <imgui.h>

#include <cstdint>
#include <string>

namespace envy_ast::ui
{
    /*
     *   The finding detail pane.
     *
     *   Holds an index into the report's findings rather than a copy of one:
     *   the report outlives the selection, and a copy would go on describing a
     *   finding after a new run had replaced it.
     */
    class Detail
    {
    public: // What a reviewer may do with a finding
        /** @brief Which instrument, if any, a finding's category admits. */
        enum class Decision
        {
            None,    ///< Neither: a Mandatory guideline, or one with no category.
            Deviate, ///< Required: an exception argued for this one finding.
            Disapply ///< Advisory: the project does not answer for the guideline.
        };

    public: // Frame
        /**
         * @brief Attach the host window (fonts).
         * @param host The window drawing this screen.
         */
        void AttachWindow(Window* host);

        /**
         * @brief Draw the pane into the current cursor position.
         * @param report   What the run said.
         * @param position Which of the scope's findings this is, 1-based.
         * @param total    How many the scope holds.
         * @param dark     Whether the dark theme is active.
         * @param width    How wide the pane is.
         * @param height   How tall it is.
         */
        void Draw(const Report& report, uint32_t position, uint32_t total, bool dark,
                  float width, float height);

        /**
         * @brief Say whether the page is short of room.
         *
         * Short of room, the note under the actions becomes the tooltip of the
         * control it explains, and the body keeps the lines it would take.
         *
         * @param value true when the page is compact.
         */
        void SetCompact(bool value)
        {
            compact = value;
        }

        /**
         * @brief Draw the deviation dialog.
         *
         * Called after the enclosing pane's child has closed, never inside it: a
         * modal opened within a scrolling child inherits that child's clip
         * rectangle and its scroll, and ends up half drawn and unreachable.
         *
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         */
        void DrawModal(const Report& report, bool dark);

    public: // Selection
        /**
         * @brief Whether a document changed here and other screens must re-read.
         *
         * The mirror of the plan editor's own notice, and it was missing. This
         * panel holds its own copy of both documents and the editor holds a
         * second; a record written here left the record page showing the
         * schedule as it stood when the project was opened, which a reader can
         * only explain to themselves as the page being broken. Consumed by the
         * caller.
         *
         * @return true when something was written.
         */
        bool TakeWriteNotice();

        /**
         * @brief The plan a newly created project plan should extend.
         *
         * Only ever a plan this installation ships: `extends` has to be a name
         * the analyser can resolve on any machine, so a `--profile=` naming a
         * path leaves this empty.
         *
         * @param plan_name The shipped plan's name, or empty.
         */
        void Extending(const std::string& plan_name);

        /**
         * @brief Point at a project, and read whatever records it already holds.
         * @param project_root The project root, as UTF-8.
         */
        void Open(const std::string& project_root);

        /**
         * @brief Show one finding.
         * @param report  What the run said.
         * @param finding Index into the report's findings.
         */
        void Show(const Report& report, uint32_t finding);

        /** @brief Show nothing. */
        void Clear();

        /** @brief Whether a finding is being shown. */
        bool Active() const
        {
            return chosen != kNoFinding;
        }

        /** @brief Which finding, as an index into the report's findings. */
        uint32_t Chosen() const
        {
            return chosen;
        }

        /**
         * @brief Whether the reader asked to leave the detail.
         *
         * Consumed by the caller: reading it clears it, exactly as the project
         * page's own requests are consumed.
         *
         * @return true when a return to the findings table was asked for.
         */
        bool TakeCloseRequest();

    public: // No finding is being shown
        /** @brief The value Chosen() takes when nothing is selected. */
        static constexpr uint32_t kNoFinding = 0xFFFFFFFFU;

    private: // Sections
        /**
         * @brief The rule identifier, its category, the guideline and the position.
         * @param report   What the run said.
         * @param position Which of the scope's findings this is, 1-based.
         * @param total    How many the scope holds.
         * @param dark     Whether the dark theme is active.
         */
        void DrawHeader(const Report& report, uint32_t position, uint32_t total, bool dark);

        /**
         * @brief What the guideline requires, what the analyser said, and where.
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         */
        void DrawBody(const Report& report, bool dark);

        /**
         * @brief The source extract, highlighted.
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         */
        void DrawSource(const Report& report, bool dark);

        /**
         * @brief Track the pointer over the extract, and copy on request.
         *
         * Called with the geometry the block was laid out from, before a
         * character of it is drawn: the selection has to be known in order to be
         * painted *under* the text, and computing it from where the text ended
         * up would be reading an extent this frame had not finished producing.
         *
         * @param origin    Top-left of the first line's row.
         * @param code_left Where a line's characters begin, in screen space.
         * @param step      Distance from one line's top to the next's.
         */
        void TrackSelection(const ImVec2& origin, float code_left, float step);

        /**
         * @brief Draw the selection behind one line of the extract.
         * @param draw        Draw list to append to.
         * @param row         Index of the line within the extract.
         * @param origin      Top-left of that line's row.
         * @param code_left   Where the line's characters begin, in screen space.
         * @param line_height Height of one line.
         */
        void DrawSelection(ImDrawList* draw, size_t row, const ImVec2& origin, float code_left,
                           float line_height) const;

        /**
         * @brief A file as this pane should print it: relative to the project.
         *
         * The absolute path is what the report carries and what a defect report
         * needs; it is not what a reader recognises, and on this pane it is two
         * lines of machine name before the part that identifies the file. Where
         * the path does not lie under the project the absolute one is printed,
         * because a wrong short answer is worse than a long right one.
         *
         * @param path The path, as the report spelled it.
         * @return The text, forward-slashed, as UTF-8.
         */
        std::string Relative(const std::string& path) const;

        /** @brief The characters the reader has selected, as they would paste. */
        std::string SelectedText() const;

        /**
         * @brief Put the extract on the clipboard.
         * @param selection_only Take what is selected; the whole extract when
         *                       nothing is.
         */
        void Copy(bool selection_only);

        /** @brief Whether anything is selected. */
        bool AnySelected() const;

        /**
         * @brief Which byte of a line the pointer is over.
         *
         * The fixed-width font must already be pushed: the answer is measured in
         * the face the line is drawn in, and measuring in another is how a caret
         * lands somewhere the reader did not click.
         *
         * @param text What the line says.
         * @param dx   How far into the line the pointer is, in pixels.
         * @return The byte offset, always on a character boundary.
         */
        static size_t ColumnAt(const std::string& text, float dx);

        /**
         * @brief What a reviewer may do with this finding, and what it would mean.
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         */
        void DrawActions(const Report& report, bool dark);

        /**
         * @brief A label over a block of prose, in the manner of the design.
         * @param text What the block is.
         */
        void DrawLabel(const char* text);

        /**
         * @brief How much room the action block below the body needs.
         *
         * Measured from the strings it will draw, at a width already decided —
         * never from what it drew last frame, which is a loop that does not
         * converge.
         *
         * @param report What the run said.
         * @param wrap   How wide the prose in it may run.
         * @return The height, in pixels.
         */
        float ActionsHeight(const Report& report, float wrap) const;

        /**
         * @brief Whether the note on the instrument is drawn under the actions.
         * @param report What the run said.
         * @return false when the page is compact and the note is a tooltip instead.
         */
        bool NoteBelowActions(const Report& report) const;

        /**
         * @brief What the report says about a deviation covering this finding.
         * @param report What the run said.
         * @param full   Set to the full path the sentence names relative, or
         *               cleared when it names none; may be null.
         * @return The sentence, or empty when there is nothing to say.
         */
        std::string CoverageLine(const Report& report, std::string* full) const;

        /**
         * @brief The record a deviated finding was covered by, in the body.
         *
         * Approved or proposed as the run read it, who agreed it and when, the
         * document it is written in, and its rationale and precautions — read
         * out of that document, which is the only place the approver and the
         * date are written; the report carries the rationale alone.
         *
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         */
        void DrawRecord(const Report& report, bool dark);

        /**
         * @brief A line of text naming a file relative, with the full path on hover.
         * @param colour Packed colour.
         * @param text   What the line says.
         * @param full   The full path; no tooltip when empty.
         */
        static void PathLine(unsigned int colour, const std::string& text,
                             const std::string& full);

        /**
         * @brief What deviating from this guideline would and would not do.
         * @param report What the run said.
         * @return The sentence, never null.
         */
        const char* ActionNote(const Report& report) const;

        /**
         * @brief Put a complete defect report on the clipboard.
         * @param report What the run said.
         */
        void CopyDefectReport(const Report& report);

    private: // Deviating
        /**
         * @brief Open the dialog on this finding, filled in from what is recorded.
         * @param report What the run said.
         * @param what   Which instrument the dialog is for.
         */
        void OpenDialog(const Report& report, Decision what);

        /**
         * @brief The plan entry withdrawing this finding's guideline, if there is one.
         * @param report What the run said.
         * @return The entry, or null when the plan leaves the guideline alone.
         */
        const Moved* Withdrawn(const Report& report) const;

        /**
         * @brief How many findings of this finding's guideline the run reported.
         *
         * The blast radius of a Disapply, which is guideline-wide: a reviewer
         * withdrawing Dir 4.6 is withdrawing every one of them, not the one on
         * screen. Counting a list is presentation and is
         * permitted; it produces no measurement the analyser did not report.
         *
         * @param report What the run said.
         * @return The count, this run only.
         */
        uint32_t SameGuideline(const Report& report) const;

        /**
         * @brief Draw the deviation half of the dialog.
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         * @param wrap   How wide the prose in it may run.
         */
        void DrawDeviationForm(const Report& report, bool dark, float wrap);

        /**
         * @brief Draw the disapplication half of the dialog.
         * @param report What the run said.
         * @param dark   Whether the dark theme is active.
         * @param wrap   How wide the prose in it may run.
         */
        void DrawDisapplyForm(const Report& report, bool dark, float wrap);

        /**
         * @brief What the standard permits against this finding, if anything.
         *
         * Asked before the control is constructed, never after it is pressed.
         *
         * @param report What the run said.
         * @return The instrument, or Decision::None.
         */
        Decision Instrument(const Report& report) const;

        /**
         * @brief The record this project already holds for the shown finding.
         * @param report What the run said.
         * @return The record, or null when there is none.
         */
        const Record* Existing(const Report& report) const;

        /*
         *   The record that covered a deviated finding, as this window reads it.
         *
         *   Found by the place the analyser gave it — the document and the
         *   record's number there, from the SARIF suppression's properties —
         *   and checked against the finding before it is believed: a document
         *   edited since the run has moved its records, and a number taken on
         *   trust would show another finding's argument.
         */
        struct Applied
        {
            const Record* record =
                nullptr;             ///< As its document holds it now; null when not found.
            std::string document;    ///< That document's full path, as UTF-8.
            std::string named;       ///< How the pane names the document.
            size_t      number = 0U; ///< The record's 1-based place there.
            std::string missing;     ///< Why it was not found, when it was not.
        };

        /**
         * @brief The record covering the shown finding, where it can be read.
         * @param report What the run said.
         * @return What was found; `record` is null when nothing was.
         */
        Applied Covering(const Report& report) const;

        /**
         * @brief Read a plan this installation ships, unless it is already read.
         * @param into   Where to read it.
         * @param loaded The name `into` was last read for; updated.
         * @param name   The plan's name, as `--profile=` or `extends` gives it.
         */
        static void ReadShipped(Plan& into, std::string& loaded, const std::string& name);

    private:                      // State
        Window* window = nullptr; ///< Host window; null until attached.

        Extract    extract;    ///< The source around the finding.
        Deviations deviations; ///< The project's own records.
        Plan       plan;       ///< The project's own re-categorization plan.
        Plan       judged;     ///< The shipped plan the run was judged against, if one was.
        Plan       inherited;  ///< The shipped plan an inherited record came from.

        std::string judged_name;    ///< What `judged` was read for.
        std::string inherited_name; ///< What `inherited` was read for.

        std::string extending;     ///< What a plan created here should extend.
        bool        wrote = false; ///< Something reached disk; the caller consumes it.

        std::string root;               ///< The project root, as UTF-8.
        std::string notice;             ///< What just happened, said in the window.
        std::string notice_path;        ///< The full path the notice names relative.
        bool        notice_bad = false; ///< Whether that was a refusal.

        uint32_t chosen  = kNoFinding; ///< Which finding, or none.
        bool     close   = false;      ///< A return to the table was asked for.
        bool     compact = false;      ///< The page is short of room.

        Decision    dialog  = Decision::None; ///< Which dialog is up, if any.
        bool        editing = false;          ///< It opened on something already recorded.
        std::string rationale;                ///< Why the project deviates.
        std::string precautions;              ///< What keeps the deviation safe.
        std::string approver;                 ///< Who agreed it.
        std::string agreed_on;                ///< When they agreed it.
        std::string refusal;                  ///< Why the dialog would not record.

        /* Where the reader has dragged over the extract. A line index into
           `extract.Lines()` and a byte offset into that line's text, kept as the
           pair the pointer made rather than as an ordered range: which end came
           first is what tells a drag upward from a drag downward, and only the
           drawing cares which is smaller. */
        size_t anchor_line = 0U;    ///< Where the drag began.
        size_t anchor_byte = 0U;    ///< …
        size_t head_line   = 0U;    ///< Where it has got to.
        size_t head_byte   = 0U;    ///< …
        bool   dragging    = false; ///< The button is still down.
        bool   copied      = false; ///< The last copy notice was about the extract.
        bool   rewind      = false; ///< A finding was just shown; the body starts at its top.
    };
} // namespace envy_ast::ui
