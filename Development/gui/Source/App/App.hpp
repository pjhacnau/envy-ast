/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: App.hpp
* Description: Top-level application object.
*
* Comment:
*   Owns the window and the interface and runs the frame loop.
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

#include <Ui.hpp>
#include <Window.hpp>

#include <chrono>
#include <string>

namespace envy_ast::ui
{
    /** @brief Wall-clock spacing between frames. */
    struct FrameTimer
    {
        /**
         * @brief Time since the previous call.
         * @return Elapsed seconds (the first call returns the time since construction).
         */
        float Mark();

        std::chrono::steady_clock::time_point counter =
            std::chrono::steady_clock::now(); ///< Last mark.
    };

    /** @brief Window + interface + frame loop. */
    class App
    {
    public: // Construction
        /**
         * @brief Create the window and attach the interface to it.
         * @param name   Window caption.
         * @param width  Initial client width.
         * @param height Initial client height.
         */
        App(const std::string& name, int width, int height);

    public: // Frame loop
        /**
         * @brief Open a project without waiting for one to be dropped.
         * @param utf8_path The path, as given on the command line.
         */
        void Open(const std::string& utf8_path, bool analyse = false);

        /**
         * @brief Run until the user closes the window.
         * @return Process exit code.
         */
        int Run();

    private:               // State
        Window     window; ///< Host window (must be constructed first).
        Ui         screen; ///< The interface drawn into it.
        FrameTimer timer;  ///< Frame spacing.
    };
} // namespace envy_ast::ui
