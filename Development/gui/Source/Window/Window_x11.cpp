/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Window_x11.cpp
* Description: The window's native frame on Linux (X11 and XWayland).
*
* Comment:
*   The counterpart of Window_win32.cpp, compiled by CMake on Linux alone.
*   For now the window manager keeps its own frame: its title bar moves the
*   window and its borders resize it, and the interface's caption is drawn
*   inside the window as on Windows. A borderless window whose caption moves
*   and resizes it is a matter of EWMH's _NET_WM_MOVERESIZE, and is not yet
*   written.
*
* ----------------------------------------------------------------------------
* История изменений:
* Дата        | Автор              | Описание изменения     | Issue, PR |
* 09.12.2026    Iaroslav Zaikin      Draft
* ****************************************************************************
*/

#include "Window.hpp"

namespace envy_ast::ui
{
    void Window::InstallFrame(GLFWwindow* window)
    {
        /* The window manager's frame stays: nothing to take away. */
        static_cast<void>(window);
    }

    void Window::PlaceCaption(int height, int drag_right)
    {
        /* With the manager's frame the caption is not a drag strip, so there is
           nothing to tell it. */
        static_cast<void>(height);
        static_cast<void>(drag_right);
    }
} // namespace envy_ast::ui
