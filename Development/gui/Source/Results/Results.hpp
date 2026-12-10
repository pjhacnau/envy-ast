/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Results.hpp
* Description: The project page — the tree, the metrics, and what was found.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: the project
*                                    page's bar, caption,
*                                    chips, tree and footer
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <Detail.hpp>
#include <Report.hpp>
#include <Editor.hpp>
#include <Settings.hpp>
#include <Tree.hpp>
#include <Window.hpp>

#include <imgui.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /** @brief Which page of the project the reader is on. */
    enum class Page
    {
        Findings, ///< The tree, the metrics and the findings.
        Reported, ///< Every deviation and re-categorization the project holds.
        Plan,     ///< The re-categorization plan, edited.
        Settings  ///< What the run was configured with, and the command for CI.
    };

    /*
     *   The project page.
     *
     *   Open() reads a finished run; Draw() shows it. Nothing is drawn until a
     *   report has been read, because a page that opened on an empty report
     *   would be indistinguishable from a project with nothing wrong in it.
     */
    class Results
    {
    public: // Frame
        /**
         * @brief Attach the host window (fonts).
         * @param host The window drawing this screen.
         */
        void AttachWindow(Window* host);

        /**
         * @brief Draw the page into the current content region.
         * @param dt   Seconds since the previous frame.
         * @param dark Whether the dark theme is active.
         */
        void Draw(float dt, bool dark);

        /**
         * @brief Draw whatever dialog the page has open.
         *
         * Called after the enclosing pane's child has closed, never inside it,
         * for the reason the intake screen's modal is: a modal opened within a
         * scrolling child inherits that child's clip rectangle and its scroll.
         *
         * @param dark Whether the dark theme is active.
         */
        void DrawModal(bool dark);

    public: // Opening
        /**
         * @brief Read a finished run and prepare the page.
         * @param report_dir    Where the run was told to write its reports.
         * @param root          The project root, as UTF-8.
         * @param records_dir   Where the run looks for deviation records, as UTF-8.
         * @param command       The command line that ran, verbatim.
         * @param exit_code     What the analyser returned.
         * @param analyser_text What the analyser wrote to its console.
         * @param configuration What the run was told to do, for the settings page.
         * @return true when a report was read and the page can be shown.
         */
        bool Open(const std::filesystem::path& report_dir, const std::string& root,
                  const std::string& records_dir, const std::string& command, int32_t exit_code,
                  const std::string& analyser_text, const Configuration& configuration);

        /** @brief Forget the run. */
        void Clear();

        /** @brief Whether there is a run to show. */
        bool Ready() const
        {
            return report.Loaded();
        }

        /** @brief Why a run could not be shown; empty when one can. */
        const std::string& Problem() const
        {
            return report.Problem();
        }

        /**
         * @brief Whether the reader asked to go back to the intake screen.
         *
         * Consumed by the caller: reading it clears it, so the request is acted
         * on once and cannot be replayed by a later frame.
         *
         * @return true when a return was asked for.
         */
        bool TakeBackRequest();

        /**
         * @brief Whether the reader asked for the same run again.
         *
         * Consumed by the caller, exactly as TakeBackRequest() is.
         *
         * @return true when a re-analysis was asked for.
         */
        bool TakeRerunRequest();

        /**
         * @brief Whether the reader asked to change the standard or the plan.
         *
         * Consumed by the caller. The window that answers it belongs to the
         * intake screen, because it decides a command line and that is where the
         * command line is built; it is reachable from here as well, which is
         * what this request is.
         *
         * @return true when the chooser was asked for.
         */
        bool TakeJudgeRequest();

        /**
         * @brief Whether the reader asked for the compliance evidence report.
         *
         * Consumed by the caller. Asked for from the settings page or the record
         * page; the dialog that answers it is the intake screen's, because it
         * decides a command line.
         *
         * @return true when the report was asked for.
         */
        bool TakeEvidenceRequest();

    private: // Sections
        /**
         * @brief The bar naming the project, the standard, the plan and the verdict.
         * @param dark   Whether the dark theme is active.
         * @param column How wide the panel under it is, which is where its own
         *               divider goes.
         */
        void DrawProjectBar(bool dark, float column);

        /**
         * @brief How wide the column on the left of this page is.
         *
         * Asked before anything is drawn, and asked once: the bar draws its
         * divider at this x and the panel below it begins there, and the two
         * being *nearly* equal is what reads as a mistake.
         *
         * @param region How much room the page has across.
         * @return The width, clamped for a small window.
         */
        float ColumnWidth(float region) const;

        /**
         * @brief How wide the finding list is while a finding is being read.
         * @param region How much room the page has across.
         * @return The width, clamped for a small window.
         */
        float ListWidth(float region) const;

        /**
         * @brief The navigation column the three document pages share.
         *
         * It belongs here rather than to any of them: it decides which page is
         * up, and a column each page drew for itself would be three answers to
         * one question.
         *
         * @param dark   Whether the dark theme is active.
         * @param width  How wide it is.
         * @param height How tall it is.
         */
        void DrawNav(bool dark, float width, float height);

        /**
         * @brief One row of it.
         * @param dark    Whether the dark theme is active.
         * @param label   What it says.
         * @param page_of Which page it leads to.
         * @param width   How wide the column is.
         */
        void DrawNavRow(bool dark, const char* label, Page page_of, float width);

        /**
         * @brief The tree panel.
         * @param dark  Whether the dark theme is active.
         * @param width How wide the panel is.
         * @param height How tall it is.
         */
        void DrawTree(bool dark, float width, float height);

        /**
         * @brief One row of the tree.
         * @param dark Whether the dark theme is active.
         * @param node Index into the tree's nodes.
         */
        void DrawTreeRow(bool dark, uint32_t node);

        /**
         * @brief Draw the folder or file glyph beside a tree row.
         *
         * Drawn from shapes for the reason the caption buttons are: the glyph
         * is not in an interface font, and a font that lacks one renders a
         * replacement box. The shapes are the ones a reader knows from the
         * system's own file explorer — a two-tone folder that opens, a sheet
         * with its corner turned — in the theme's neutral grey, because colour
         * on this page means a category.
         *
         * @param draw      Draw list to append to.
         * @param centre    Where the glyph is centred.
         * @param side      How big its box is, in screen pixels.
         * @param directory Whether it is a folder rather than a file.
         * @param open      Whether that folder is expanded.
         * @param dark      Whether the dark theme is active.
         */
        static void DrawNodeIcon(ImDrawList* draw, const ImVec2& centre, float side,
                                 bool directory, bool open, bool dark);

        /**
         * @brief The metrics band for the selected scope.
         * @param dark Whether the dark theme is active.
         */
        void DrawMetrics(bool dark);

        /**
         * @brief The per-category counts for the selected scope.
         * @param dark Whether the dark theme is active.
         */
        void DrawCompliance(bool dark);

        /**
         * @brief The findings table for the selected scope.
         * @param dark Whether the dark theme is active.
         */
        void DrawFindings(bool dark);

        /**
         * @brief The narrow list of findings that stands beside the detail pane.
         *
         * The same set the table shows, in the design's second layout: two lines
         * a row, and the scope's name over them. It replaces the table rather
         * than sitting under it, because the detail pane needs the width and
         * because a reader in the detail is reading one finding at a time.
         *
         * @param dark   Whether the dark theme is active.
         * @param width  How wide the list is.
         * @param height How tall it is.
         */
        void DrawFindingList(bool dark, float width, float height);

        /**
         * @brief One row of that list.
         * @param dark  Whether the dark theme is active.
         * @param place Index into the scoped set.
         */
        void DrawFindingRow(bool dark, uint32_t place);

        /**
         * @brief One figure of the metrics band.
         * @param value    The figure, already formatted.
         * @param label    What it is.
         * @param accented Whether to draw it in the Required accent.
         * @param dark     Whether the dark theme is active.
         */
        void DrawFigure(const char* value, const char* label, bool accented, bool dark);

        /**
         * @brief The metrics band: as many figures to a row as fit, the rest below.
         * @param values     The figures, already formatted.
         * @param labels     What each is.
         * @param count      How many there are.
         * @param emphasised Which one to draw in the Required accent.
         * @param dark       Whether the dark theme is active.
         */
        void DrawFigures(const char* const* values, const char* const* labels, size_t count,
                         size_t emphasised, bool dark);

        /**
         * @brief The line under the findings table saying how much is being shown.
         * @param dark Whether the dark theme is active.
         */
        void DrawFooter(bool dark);

        /**
         * @brief One pill: a rounded fill, an optional dot, and a word.
         * @param text     What it says.
         * @param ink      Colour of the dot.
         * @param letters  Colour of the words, which is not always the dot's.
         * @param with_dot Whether to draw the dot.
         * @param dark     Whether the dark theme is active.
         * @param fill     What to fill it with. Zero means the theme's frame
         *                 colour, which is what a chip stating a *fact* takes —
         *                 the plan's name, a count. A chip stating a **state of
         *                 this row** passes the category's own colour at a low
         *                 opacity instead, because a neutral fill beside dimmed
         *                 text is the one shape a reader scanning a thousand
         *                 rows does not see.
         * @param height   How tall it is. Zero means a line and five pixels over
         *                 and under, which is what a plate on a findings row
         *                 fits in; the bar passes a frame's height, so its
         *                 pills and its buttons are one height.
         */
        void DrawChip(const char* text, unsigned int ink, unsigned int letters, bool with_dot,
                      bool dark, unsigned int fill = 0U, float height = 0.0f);

        /**
         * @brief One pill that can be switched off, for a category count.
         *
         * Excluded, it is drawn as an outline with a hollow dot rather than
         * greyed: the count it carries is still the scope's and still true, and
         * dimming the number would say it had changed.
         *
         * @param id     Unique control id.
         * @param text   What it says.
         * @param ink    The category's colour.
         * @param active Whether findings of this category are being listed.
         * @param dark   Whether the dark theme is active.
         * @return true when it was clicked.
         */
        bool DrawFilterChip(const char* id, const char* text, unsigned int ink, bool active,
                            bool dark);

        /**
         * @brief How wide DrawChip() will draw a pill, in the current font.
         *
         * Measured before anything is placed, so that a row of pills can be
         * right-aligned from a width that is known rather than one that is
         * discovered after they have already run off the edge.
         *
         * @param text     What it will say.
         * @param with_dot Whether it will carry a dot.
         * @return The width, in pixels.
         */
        static float ChipWidth(const char* text, bool with_dot);

    private: // Scope
        /**
         * @brief Recompute the scoped set when the selection or the filter moved.
         */
        void Rescope();

        /**
         * @brief Whether a finding matches what the reader typed.
         * @param finding The finding.
         * @param lowered The filter text, already lowercased.
         * @return true when the rule, the guideline, the message or the path holds it.
         */
        bool Matches(const Finding& finding, const std::string& lowered) const;

        /**
         * @brief Whether a category is currently listed.
         * @param category The category.
         * @return true when findings of that category belong in the table.
         */
        bool Shown(Category category) const;

        /** @brief The three category switches as one value, for change detection. */
        uint32_t FilterMask() const;

        /**
         * @brief Where a finding sits in the scoped set.
         * @param finding Index into the report's findings.
         * @return Its 1-based place, or 0 when the scope does not hold it.
         */
        uint32_t PlaceOf(uint32_t finding) const;

    private: // Reading the analyser's own words
        /**
         * @brief The analyser's summary sentence, taken from its output verbatim.
         * @param text Everything the analyser wrote.
         * @return The sentence, or an empty string when it wrote none.
         */
        static std::string SummaryLine(const std::string& text);

    private:                      // State
        Window* window = nullptr; ///< Host window; null until attached.

        Report report; ///< What the run said.
        Tree   tree;   ///< Its files, and what is in each.
        Detail detail; ///< One finding, when one is chosen.

        Settings settings;              ///< What the run was configured with.
        Editor   editor;                ///< The plan, and the records beside it.
        Page     page = Page::Findings; ///< Which page is up.

        std::string records; ///< Where a record is written, kept so it can be re-read.
        std::string judged;  ///< The shipped plan the run named, if it named one.

        /*
         *   A document changed since the run on screen was made.
         *
         *   Set when either writer writes — the finding panel or the plan
         *   editor — and cleared only by a new report being opened. It is what
         *   turns the bar's Re-analyse into a Run that asks to be pressed: the
         *   table below it is now answering for a plan the project no longer
         *   has, and nothing else on the page would say so.
         */
        bool stale = false;

        /*
         *   Whether the page is short of room, decided once a frame.
         *
         *   The page is designed for a wide window. Zoomed in, or in a small
         *   one, it drops what is secondary — the tree while a finding is read,
         *   the guideline reference on each row — rather than cutting what is
         *   left into pieces. Measured in heights of the body font, so a monitor
         *   scale and a zoom count alike.
         */
        bool compact = false;

        float finding_row = 0.0f; ///< Height of one row of the finding list, this frame.

        /* The folder the latest single click newly selected, so the second
           click of a double-click opens it rather than undoing what the first
           one did. kNoNode once that click toggled something instead. */
        uint32_t fresh_select = Tree::kNoNode; ///< Folder the last click selected.

        std::string root;              ///< The project root, forward-slashed.
        std::string name;              ///< Its last component, for the bar.
        std::string relative;          ///< A short path shown under the name.
        std::string command;           ///< The command that ran.
        std::string summary;           ///< The analyser's own summary sentence.
        std::string filter;            ///< What the reader typed to narrow the list.
        int32_t     exit_code = -1;    ///< What it returned.
        bool        back      = false; ///< A return to intake was asked for.
        bool        judge     = false; ///< The standard-and-plan window was asked for.
        bool        rerun     = false; ///< The same run was asked for again.
        bool        evidence  = false; ///< The evidence report was asked for.

        std::vector<uint32_t> scoped;                     ///< Findings within the selection.
        uint32_t              scoped_for = Tree::kNoNode; ///< Which node `scoped` is for.
        std::string           scoped_filter;              ///< Which filter it is for.

        /* Which categories the table lists. Presentation, not scope: the counts
           beside them stay the scope's whatever is switched off, so a reader can
           never make a project look compliant by hiding a row. */
        bool show_mandatory = true; ///< Mandatory findings are listed.
        bool show_required  = true; ///< Required findings are listed.
        bool show_advisory  = true; ///< Advisory findings are listed.

        /* The fourth switch, and not a category: it hides findings a deviation
           record covers. On by default and deliberately so — an unapproved
           record excuses nothing, so the findings it names still fail the build,
           and a list that hid them by default would be hiding live failures.
           Left on with every category switched off, it lists only them. */
        bool show_deviated = true; ///< Findings a record covers are listed.

        uint32_t scoped_mask  = 0xFFFFFFFFU; ///< Which switches `scoped` was built with.
        uint32_t scoped_total = 0U;          ///< Findings in the scope before any filter.

        uint32_t mandatory = 0U; ///< Of `scoped`, how many are Mandatory.
        uint32_t required  = 0U; ///< …Required.
        uint32_t advisory  = 0U; ///< …Advisory.
        uint32_t deviated  = 0U; ///< …covered by an approved deviation.
        uint32_t covered   = 0U; ///< …covered by any record, approved or proposed.
    };
} // namespace envy_ast::ui
