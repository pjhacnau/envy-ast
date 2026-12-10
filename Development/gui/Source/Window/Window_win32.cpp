/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Window_win32.cpp
* Description: The window's native frame on Windows.
*
* Comment:
*   The custom frame: the OS title bar taken away, native resize, snap and
*   shadow kept, the interface's caption a drag strip. Moved out of
*   Window.cpp so that the one file including <windows.h> for the window is
*   the one CMake compiles on Windows alone; Window_x11.cpp is its Linux
*   counterpart, and Window.cpp carries no conditional on the system.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 09.12.2026    Iaroslav Zaikin      Draft
* 09.12.2026    Iaroslav Zaikin      TakeButton and
*                                    TendFrame, which the
*                                    shell leaves nothing to
*                                    do
* ****************************************************************************
*/

#include "Window.hpp"

#include <GLFW/glfw3.h> /* GLFW_INCLUDE_NONE comes from the build definitions */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h> /* GET_X_LPARAM / GET_Y_LPARAM */
#include <dwmapi.h>   /* DwmExtendFrameIntoClientArea */
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h> /* glfwGetWin32Window */
#undef IsMaximized            /* winuser.h macro collides with Window::IsMaximized() */
#undef IsMinimized

namespace envy_ast::ui
{
    namespace
    {
        WNDPROC g_glfwWndProc  = nullptr; ///< Original GLFW window procedure.
        int     g_capHeight    = 0;       ///< Caption height (client px), set by the interface.
        int     g_capDragRight = 0;       ///< Right edge of the draggable strip (client px).

        /**
         * @brief Window procedure that hides the OS title bar while keeping native
         *        resize, snap and shadow; everything else falls through to GLFW.
         *
         * The shape of this function is load-bearing for something it does not
         * mention: file drop. GLFW accepts a drop as WM_DROPFILES delivered to
         * its own window procedure, so any branch that returned without the tail
         * call below would silently stop folders being droppable. Two cases, a
         * default that breaks, and one unconditional chain — keep it that way.
         *
         * @param hwnd   Window handle.
         * @param msg    Message id.
         * @param wparam Message wparam.
         * @param lparam Message lparam.
         * @return The message result.
         */
        LRESULT CALLBACK envy_ast_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
        {
            switch (msg)
            {
            case WM_NCCALCSIZE:
                if (wparam == TRUE)
                {
                    if (IsZoomed(hwnd))
                    {
                        /* Maximized: pin the client to the monitor work area so
                           the content fills it exactly and the taskbar stays. */
                        NCCALCSIZE_PARAMS* params =
                            reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                        HMONITOR    monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                        MONITORINFO info    = { sizeof(info), {}, {}, 0 };

                        if (GetMonitorInfoW(monitor, &info))
                        {
                            params->rgrc[0] = info.rcWork;
                        }
                    }

                    /* Otherwise the client fills the whole window, so the title
                       bar is gone. */
                    return 0;
                }

                break;

            case WM_NCHITTEST:
            {
                RECT bounds;

                GetWindowRect(hwnd, &bounds);

                const int x      = GET_X_LPARAM(lparam) - bounds.left;
                const int y      = GET_Y_LPARAM(lparam) - bounds.top;
                const int width  = bounds.right - bounds.left;
                const int height = bounds.bottom - bounds.top;
                const int border = 6; /* resize-border thickness, in pixels */

                if (!IsZoomed(hwnd))
                {
                    /* Synthesize the native resize borders the frame removed. */
                    const bool left   = x < border;
                    const bool right  = x >= width - border;
                    const bool top    = y < border;
                    const bool bottom = y >= height - border;

                    if (top && left)
                    {
                        return HTTOPLEFT;
                    }

                    if (top && right)
                    {
                        return HTTOPRIGHT;
                    }

                    if (bottom && left)
                    {
                        return HTBOTTOMLEFT;
                    }

                    if (bottom && right)
                    {
                        return HTBOTTOMRIGHT;
                    }

                    if (left)
                    {
                        return HTLEFT;
                    }

                    if (right)
                    {
                        return HTRIGHT;
                    }

                    if (top)
                    {
                        return HTTOP;
                    }

                    if (bottom)
                    {
                        return HTBOTTOM;
                    }
                }

                if (y >= 0 && y < g_capHeight && x >= 0 && x < g_capDragRight)
                {
                    return HTCAPTION; /* drag strip -> native move and snap */
                }

                return HTCLIENT; /* buttons and body -> ImGui */
            }

            default:
                break;
            }

            return CallWindowProcW(g_glfwWndProc, hwnd, msg, wparam, lparam);
        }
    } // namespace

    /* Install the custom-frame subclass, keeping the DWM shadow. */
    void Window::InstallFrame(GLFWwindow* window)
    {
        HWND hwnd = glfwGetWin32Window(window);

        if (hwnd == nullptr)
        {
            return;
        }

        g_glfwWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(envy_ast_wnd_proc)));

        /* A 1px frame extension keeps the DWM drop shadow and rounded corners. */
        const MARGINS margins = { 0, 0, 0, 1 };

        DwmExtendFrameIntoClientArea(hwnd, &margins);

        /* Recompute the non-client area now that we own WM_NCCALCSIZE. */
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_NOACTIVATE);
    }

    void Window::PlaceCaption(int height, int drag_right)
    {
        g_capHeight    = height;
        g_capDragRight = drag_right;
    }

    bool Window::TakeButton(GLFWwindow* window, int button, int action)
    {
        /* Nothing to take: WM_NCHITTEST above keeps a press on an edge or on
           the caption in the non-client area, where GLFW never sees it, so
           every button that reaches GLFW is the interface's. */
        static_cast<void>(window);
        static_cast<void>(button);
        static_cast<void>(action);

        return false;
    }

    void Window::TendFrame(GLFWwindow* window)
    {
        /* Nothing to tend: the shell moves, resizes, snaps and draws the edge
           cursors itself. */
        static_cast<void>(window);
    }
} // namespace envy_ast::ui
