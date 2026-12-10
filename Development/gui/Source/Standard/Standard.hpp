/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Standard.hpp
* Description: What this project is judged against — the coding standard, and
*              then the plan.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: a compact
*                                    intake, the plan
*                                    dialog's own plan, a
*                                    visible caret
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <Plan.hpp>
#include <Window.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   What a run is judged against.
     *
     *   `plan` is empty for no plan named — the project's own where it has one,
     *   and otherwise the standard exactly as written, which is what the shipped
     *   `strict` also is; otherwise it is the name of a shipped plan or the path
     *   to one, which is exactly what `--profile=` takes.
     */
    struct Judgement
    {
        std::string plan;             ///< A shipped plan's name, a path, or empty.
        std::string label = "strict"; ///< What to call it on screen.
    };

    /*
     *   The standard-and-plan window.
     *
     *   Opened over whichever screen asked for it and drawn after that screen's
     *   pane has closed, for the reason every modal in this component is: a
     *   popup begun inside a scrolling child inherits its clip rectangle and its
     *   scroll.
     */
    class Standard
    {
    public: // Opening
        /**
         * @brief Open the window on a project.
         * @param analyser_dir Where `envy-ast.exe` is, for finding the shipped plans.
         * @param project_root The project root, as UTF-8; may be empty.
         */
        void Open(const std::filesystem::path& analyser_dir, const std::string& project_root);

        /**
         * @brief Read the plans on offer again, for another project root.
         *
         * For a root decided after the window opened: what is selected and
         * whether the window is up are left as they are, only the list changes.
         *
         * @param analyser_dir Where `envy-ast.exe` is, for finding the shipped plans.
         * @param project_root The project root, as UTF-8; may be empty.
         */
        void Retarget(const std::filesystem::path& analyser_dir,
                      const std::string&           project_root);

        /** @brief Whether the window is up. */
        bool IsOpen() const
        {
            return open;
        }

        /**
         * @brief How tall the host window has to be to show this one whole.
         *
         * The dialog's own height, as its columns measured it on the last frame
         * it was drawn, and the margin it keeps from the window's edges.
         *
         * @return Interface units; zero while it is closed or not yet measured.
         */
        float Wanted() const;

    public: // What this installation carries
        /**
         * @brief The editions of MISRA this installation judges against.
         *
         * One line, built from the same table this window draws its rows from,
         * so that a second screen naming them cannot drift from the first. A
         * product fact and deliberately not a reading of the catalogs, which
         * this component does not read.
         *
         * @return The line, never null.
         */
        static const char* Editions();

    public: // Frame
        /**
         * @brief Draw the window.
         * @param dark Whether the dark theme is active.
         * @param host The window drawing this interface, for its fonts.
         * @return true when the reader accepted a choice this frame.
         */
        bool Draw(bool dark, Window* host);

        /** @brief What the reader chose. */
        const Judgement& Chosen() const
        {
            return chosen;
        }

    private: // Sections
        /**
         * @brief The standards column: what the product knows, and what it carries.
         * @param dark  Whether the dark theme is active.
         * @param host  The window, for its fonts.
         * @param width How wide the column is.
         */
        void DrawStandards(bool dark, Window* host, float width);

        /**
         * @brief The plans column.
         * @param dark  Whether the dark theme is active.
         * @param host  The window, for its fonts.
         * @param width How wide the column is.
         */
        void DrawPlans(bool dark, Window* host, float width);

        /**
         * @brief One numbered column heading, as the design draws it.
         * @param dark   Whether the dark theme is active.
         * @param host   The window, for its fonts.
         * @param number "1" or "2".
         * @param title  What the column is.
         * @param note   A remark beside it, or null.
         */
        static void DrawStep(bool dark, Window* host, const char* number, const char* title,
                             const char* note);

        /**
         * @brief The round mark beside a row, filled when that row is the choice.
         * @param dark    Whether the dark theme is active.
         * @param on      Whether it is chosen.
         * @param reachable Whether it may be chosen at all.
         */
        static void DrawMark(bool dark, bool on, bool reachable);

        /**
         * @brief A paragraph pinned to the foot of a column.
         * @param dark  Whether the dark theme is active.
         * @param host  The window, for its fonts.
         * @param width How wide the column is.
         * @param text  What it says.
         */
        static void DrawFootnote(bool dark, Window* host, float width, const char* text);

    private:               // State
        bool open = false; ///< Whether the window is up.

        Judgement chosen;  ///< What has been chosen, and stands after Cancel.
        Judgement pending; ///< What is selected in the window right now.

        std::vector<PlanChoice> plans;         ///< What this installation offers.
        std::filesystem::path   shipped;       ///< Where the shipped plans were found.
        bool                    found = false; ///< Whether any were.

        float natural = 0.0f; ///< The height its columns asked for, last drawn.
    };
} // namespace envy_ast::ui
