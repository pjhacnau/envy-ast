/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Ui.hpp
* Description: The interface shell — caption, theme, and whichever screen is up.
*
* Comment:
*   One full-window surface: a caption strip the interface draws itself, and a
*   content pane carrying the screen in use.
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

#include <Results.hpp>
#include <Welcome.hpp>
#include <Window.hpp>

#include <string>
#include <vector>

namespace envy_ast::ui
{
    /** @brief Which screen the content pane is showing. */
    enum class Screen
    {
        Intake, ///< The project intake: drop a folder, state the flags, run.
        Results ///< The project page: the tree, the metrics and the findings.
    };

    /*
     *   The whole interface, drawn once per frame from App::Run().
     */
    class Ui
    {
    public: // Construction
        Ui() = default;

        Ui(const Ui&)            = delete;
        Ui& operator=(const Ui&) = delete;

    public: // Frame
        /**
         * @brief Attach the host window (caption buttons and the theme switch).
         * @param host The window drawing this interface.
         */
        void AttachWindow(Window* host);

        /**
         * @brief Draw one frame.
         * @param dt Seconds since the previous frame.
         */
        void Render(float dt);

    public: // Intake
        /**
         * @brief Take paths dropped on the window.
         * @param paths The dropped paths, as UTF-8.
         */
        void Dropped(const std::vector<std::string>& paths);

        /**
         * @brief Open a project the interface was started on.
         * @param utf8_path The path, as UTF-8.
         */
        void Open(const std::string& utf8_path, bool analyse = false);

        /** @brief Which screen is up. */
        Screen CurrentScreen() const
        {
            return screen;
        }

    private: // Sections
        /** @brief Caption strip: the mark and the name, theme switch and window buttons. */
        void DrawCaption();

        /** @brief Ctrl with =, - or 0: zoom in, out, or back to the design's size. */
        void HandleZoomKeys();

        /** @brief The zoom, said briefly over the page after it changes. */
        void DrawZoomNote();

        /** @brief Screen pixels per design pixel, for what is drawn by hand. */
        float Scale() const;

        /** @brief Which glyph a caption button draws. */
        enum class CaptionIcon
        {
            Theme,    ///< Half-filled circle.
            Minimize, ///< Horizontal bar.
            Maximize, ///< Square outline.
            Restore,  ///< Two offset squares.
            Close     ///< Cross.
        };

        /**
         * @brief One caption button, drawn rather than typed.
         *
         * The glyphs a title bar needs are not in the interface font, and a
         * font that lacks one renders a replacement box. Four line segments
         * always look the same and cost nothing.
         *
         * @param id   Unique control id.
         * @param icon Which glyph to draw.
         * @param x    Left edge inside the window.
         * @return true when the button was pressed.
         */
        bool DrawCaptionButton(const char* id, CaptionIcon icon, float x);

    private: // Routing
        /**
         * @brief Open the project page when a run has just finished.
         *
         * Driven by the transition rather than by the state: a run that finishes
         * and is then looked at for a thousand frames must be read once. A run
         * that could not complete (exit 2, 3 or 5) leaves the reader on the
         * intake screen, where the analyser's own words are.
         */
        void FollowRun();

    private:                                 // State
        Window* window     = nullptr;        ///< Host window; null until attached.
        bool    dark_theme = true;           ///< Palette currently applied.
        Screen  screen     = Screen::Intake; ///< Which screen is up.

        Welcome welcome; ///< The project intake screen.
        Results results; ///< The project page.

        RunState seen = RunState::Idle; ///< Run state as of the previous frame.
    };
} // namespace envy_ast::ui
