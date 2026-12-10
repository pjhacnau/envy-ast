/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Window_x11.cpp
* Description: The window's native frame on Linux (X11 and XWayland).
*
* Comment:
*   The counterpart of Window_win32.cpp, compiled by CMake on Linux alone.
*   The window is borderless, as on Windows, so the caption the interface
*   draws is the only title bar. What Windows gets from WM_NCHITTEST is done
*   here by hand: the resize band along the edges and the caption's drag
*   strip are measured against the pointer, a press on either is kept from
*   the interface, and the move or resize itself is handed to the window
*   manager through EWMH's _NET_WM_MOVERESIZE, so its own cursor, size
*   limits, snapping and drag-to-restore all apply, as GTK and SDL do it.
*   Where the manager does not offer that request, the window is moved and
*   resized by hand instead.
*
*   The program does not link libX11: GLFW opens it at run time, so a machine
*   without it still starts far enough to say so. Xlib is reached the way
*   ImGui's GLFW backend reaches it, by opening the copy GLFW has already
*   loaded and looking up the few calls needed; its headers are used for
*   their types only. Every request made here is one that cannot fail with an
*   X error, because outside GLFW's own brief handler the process runs under
*   Xlib's default one, which ends the program on the first error it sees.
*
*   Ported from the frame of Master A629 (X11Frame.cpp and Window.cpp there).
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 09.12.2026    Iaroslav Zaikin      Draft
* 09.12.2026    Iaroslav Zaikin      Borderless: the manager
*                                    moves and resizes it
*                                    (_NET_WM_MOVERESIZE),
*                                    by hand where it will
*                                    not
* ****************************************************************************
*/

#include "Window.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <imgui.h>

#include <GLFW/glfw3.h> /* GLFW_INCLUDE_NONE comes from the build definitions */

/* Last of all: Xlib declares a type called Window in the global namespace and
   defines macros as short as None, True and Status, which nothing included
   after it may meet. Inside the namespace below, Window is still the class;
   the X type is spelled ::Window. */
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h> /* glfwGetX11Display / glfwGetX11Window; pulls <X11/Xlib.h> */
#include <X11/Xatom.h>        /* XA_ATOM, XA_WINDOW */
#include <X11/Xutil.h>        /* XSizeHints, PMinSize */

namespace envy_ast::ui
{
    namespace
    {
        /* Edges of the window, as bits; two together are a corner. */
        constexpr int kEdgeLeft   = 1;
        constexpr int kEdgeRight  = 2;
        constexpr int kEdgeTop    = 4;
        constexpr int kEdgeBottom = 8;

        /* _NET_WM_MOVERESIZE directions, as EWMH numbers them. */
        constexpr long kSizeTopLeft     = 0;
        constexpr long kSizeTop         = 1;
        constexpr long kSizeTopRight    = 2;
        constexpr long kSizeRight       = 3;
        constexpr long kSizeBottomRight = 4;
        constexpr long kSizeBottom      = 5;
        constexpr long kSizeBottomLeft  = 6;
        constexpr long kSizeLeft        = 7;
        constexpr long kMove            = 8;
        constexpr long kCancel          = 11;

        /**
         * @brief The Xlib calls this file makes, found once.
         *
         * decltype of the real declarations rather than hand-written
         * signatures: an unevaluated operand references no symbol, so nothing
         * reaches the link, and a signature cannot drift from its header.
         */
        struct Xlib
        {
            bool tried  = false; ///< Lookup attempted; not repeated either way.
            bool found  = false; ///< Every call below was found.
            bool manage = false; ///< The running manager lists _NET_WM_MOVERESIZE.

            decltype(&XInternAtom)        intern_atom    = nullptr;
            decltype(&XGetWindowProperty) get_property   = nullptr;
            decltype(&XGetWMNormalHints)  normal_hints   = nullptr;
            decltype(&XFree)              release        = nullptr;
            decltype(&XUngrabPointer)     ungrab_pointer = nullptr;
            decltype(&XSendEvent)         send_event     = nullptr;
            decltype(&XFlush)             flush          = nullptr;

            Atom moveresize = None; ///< _NET_WM_MOVERESIZE.
        };

        Xlib g_xlib;

        /**
         * @brief What the left button is doing for the frame, if anything.
         *
         * A press the frame took is the frame's until its release, so that the
         * interface never sees one half of a click without the other.
         */
        enum class Hold
        {
            Idle,     ///< Nothing: the button is the interface's.
            Caption,  ///< Pressed on the caption; a move once it travels.
            Moving,   ///< Moving by hand: the manager would not.
            Sizing,   ///< Resizing by hand: the manager would not.
            HandedOff ///< The manager runs it; the release goes to it, not here.
        };

        int g_capHeight    = 0; ///< Caption height, screen px, set by the interface.
        int g_capDragRight = 0; ///< Right edge of the caption's drag strip, screen px.
        int g_band         = 6; ///< Depth of the resize band, screen px.
        int g_slop         = 4; ///< How far a caption press travels before it moves.

        Hold   g_hold         = Hold::Idle; ///< The left button's state.
        bool   g_spent        = false; ///< The press did its work; only its release is left.
        int    g_edges        = 0;     ///< Edges of a resize done by hand.
        int    g_otherButtons = 0;     ///< 1 << button per other button the frame took.
        double g_clickAt      = -1.0;  ///< When the caption was last pressed, glfwGetTime.
        int    g_clickX       = 0;     ///< Where it was pressed, root px.
        int    g_clickY       = 0;     ///< Where it was pressed, root px.

        /* Where a move or resize began, in root pixels: the window is moved
           from these anchors rather than from where it is, which is what keeps
           it under the pointer however far it goes. */
        int g_pressX = 0; ///< The pointer at the press.
        int g_pressY = 0; ///< The pointer at the press.
        int g_startX = 0; ///< The window's left edge at the press.
        int g_startY = 0; ///< The window's top edge at the press.
        int g_startW = 0; ///< The window's width at the press.
        int g_startH = 0; ///< The window's height at the press.
        int g_leastW = 1; ///< The window's minimum width, for a resize by hand.
        int g_leastH = 1; ///< The window's minimum height, for a resize by hand.

        /**
         * @brief One symbol out of the library GLFW loaded.
         * @param module The library.
         * @param name   The symbol.
         * @param into   Receives it, or null.
         */
        template <typename Call> void look_up(void* module, const char* name, Call* into)
        {
            *into = reinterpret_cast<Call>(dlsym(module, name));
        }

        /**
         * @brief Whether a property of the root window lists `wanted`.
         *
         * The root window only: it always exists, so the read cannot raise the
         * BadWindow that would take the process down with it. Hence no read of
         * the _NET_SUPPORTING_WM_CHECK child window, which may be a dead XID.
         *
         * @param display The connection.
         * @param name    The property.
         * @param type    Its type, XA_ATOM or XA_WINDOW.
         * @param wanted  The atom looked for; None asks only whether it is set.
         * @return true when it is.
         */
        bool root_lists(Display* display, Atom name, Atom type, Atom wanted)
        {
            Atom           got    = None;
            int            format = 0;
            unsigned long  count  = 0UL;
            unsigned long  left   = 0UL;
            unsigned char* data   = nullptr;

            if (g_xlib.get_property(display, DefaultRootWindow(display), name, 0L, LONG_MAX,
                                    False, type, &got, &format, &count, &left,
                                    &data) != Success)
            {
                return false;
            }

            bool found = (data != nullptr) && (count > 0UL) && (wanted == None);

            if ((data != nullptr) && (format == 32) && (wanted != None))
            {
                /* Format 32 comes back as an array of long, whatever the width
                   of long is on this machine. */
                const long* atoms = reinterpret_cast<const long*>(data);

                for (unsigned long i = 0UL; (i < count) && !found; ++i)
                {
                    found = static_cast<Atom>(atoms[i]) == wanted;
                }
            }

            if (data != nullptr)
            {
                g_xlib.release(data);
            }

            return found;
        }

        /**
         * @brief Find the calls and ask the manager what it supports, the first time only.
         * @param display The connection.
         * @return Whether the calls were found.
         */
        bool reach(Display* display)
        {
            if (g_xlib.tried)
            {
                return g_xlib.found;
            }

            g_xlib.tried = true;

            /* RTLD_NOLOAD: the copy GLFW already has, or nothing. A GLFW that
               never loaded Xlib is not talking to an X server, and loading it
               here would not give it one. Never closed: one reference for the
               life of the process, which is GLFW's own lifetime for it. */
            void* module = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL | RTLD_NOLOAD);

            if (module == nullptr)
            {
                return false;
            }

            look_up(module, "XInternAtom", &g_xlib.intern_atom);
            look_up(module, "XGetWindowProperty", &g_xlib.get_property);
            look_up(module, "XGetWMNormalHints", &g_xlib.normal_hints);
            look_up(module, "XFree", &g_xlib.release);
            look_up(module, "XUngrabPointer", &g_xlib.ungrab_pointer);
            look_up(module, "XSendEvent", &g_xlib.send_event);
            look_up(module, "XFlush", &g_xlib.flush);

            if ((g_xlib.intern_atom == nullptr) || (g_xlib.get_property == nullptr) ||
                (g_xlib.normal_hints == nullptr) || (g_xlib.release == nullptr) ||
                (g_xlib.ungrab_pointer == nullptr) || (g_xlib.send_event == nullptr) ||
                (g_xlib.flush == nullptr))
            {
                return false;
            }

            g_xlib.found = true;

            const Atom check = g_xlib.intern_atom(display, "_NET_SUPPORTING_WM_CHECK", False);
            const Atom supported = g_xlib.intern_atom(display, "_NET_SUPPORTED", False);

            g_xlib.moveresize = g_xlib.intern_atom(display, "_NET_WM_MOVERESIZE", False);

            /* An EWMH manager is running, and it says it runs this request. A
               manager that lists it and then ignores it - a tiling one, for a
               tiled window - ignores a move by hand just the same. */
            g_xlib.manage = root_lists(display, check, XA_WINDOW, None) &&
                            root_lists(display, supported, XA_ATOM, g_xlib.moveresize);

            return true;
        }

        /**
         * @brief The connection and the X window behind a GLFW window, with Xlib reached.
         * @param window  The GLFW window.
         * @param display Receives the connection.
         * @param xwindow Receives the X window.
         * @return false when this is not X11 or Xlib cannot be reached.
         */
        bool x_handles(GLFWwindow* window, Display** display, ::Window* xwindow)
        {
            /* Asked first: on any other platform glfwGetX11Display reports an
               error through the callback, one per click. */
            if (glfwGetPlatform() != GLFW_PLATFORM_X11)
            {
                return false;
            }

            *display = glfwGetX11Display();
            *xwindow = glfwGetX11Window(window);

            return (*display != nullptr) && (*xwindow != None) && reach(*display);
        }

        /**
         * @brief Send one _NET_WM_MOVERESIZE message about `xwindow`.
         * @param display   The connection.
         * @param xwindow   The window.
         * @param root_x    The pointer at the press, root px.
         * @param root_y    The pointer at the press, root px.
         * @param direction An EWMH direction.
         */
        void send(Display* display, ::Window xwindow, int root_x, int root_y, long direction)
        {
            XEvent event;

            std::memset(&event, 0, sizeof(event));

            event.xclient.type         = ClientMessage;
            event.xclient.window       = xwindow;
            event.xclient.message_type = g_xlib.moveresize;
            event.xclient.format       = 32;
            event.xclient.data.l[0]    = root_x;
            event.xclient.data.l[1]    = root_y;
            event.xclient.data.l[2]    = direction;
            event.xclient.data.l[3]    = Button1;
            event.xclient.data.l[4]    = 1L; /* source: an ordinary application */

            g_xlib.send_event(display, DefaultRootWindow(display), False,
                              SubstructureRedirectMask | SubstructureNotifyMask, &event);
            g_xlib.flush(display);
        }

        /**
         * @brief Ask the window manager to move or resize the window, now.
         *
         * The implicit pointer grab the press started is released first,
         * because EWMH requires it and a manager that finds the pointer still
         * grabbed does not start at all. From here the manager owns the pointer
         * and the release goes to it rather than to GLFW, which goes on
         * reporting the left button held until the next real press.
         *
         * @param window    The GLFW window.
         * @param direction An EWMH direction.
         * @return false when the manager does not offer the request; the caller
         *         then does it by hand.
         */
        bool hand_over(GLFWwindow* window, long direction)
        {
            Display* display = nullptr;
            ::Window xwindow = None;

            if (!x_handles(window, &display, &xwindow) || !g_xlib.manage)
            {
                return false;
            }

            g_xlib.ungrab_pointer(display, CurrentTime);
            send(display, xwindow, g_pressX, g_pressY, direction);

            return true;
        }

        /**
         * @brief Withdraw a request whose button came back to the program.
         *
         * A release that reaches GLFW after hand_over means the manager never
         * took the pointer: the click was too quick, or the manager declined.
         * Cancelling then is what EWMH asks for, so a manager that was about to
         * start does not start with no button held.
         *
         * @param window The GLFW window.
         */
        void cancel(GLFWwindow* window)
        {
            Display* display = nullptr;
            ::Window xwindow = None;

            if (x_handles(window, &display, &xwindow) && g_xlib.manage)
            {
                send(display, xwindow, 0, 0, kCancel);
            }
        }

        /**
         * @brief The window's minimum size, as the manager was told it.
         *
         * GLFW keeps the limits Window.cpp gave it and offers no way to read
         * them back, so they are read from the window's own WM_NORMAL_HINTS.
         * The manager holds its own resize to these; nobody holds a resize by
         * hand to them but this.
         *
         * @param window The GLFW window.
         */
        void read_least_size(GLFWwindow* window)
        {
            Display*   display = nullptr;
            ::Window   xwindow = None;
            XSizeHints hints;
            long       supplied = 0L;

            std::memset(&hints, 0, sizeof(hints));

            g_leastW = 1;
            g_leastH = 1;

            if (x_handles(window, &display, &xwindow) &&
                (g_xlib.normal_hints(display, xwindow, &hints, &supplied) != 0) &&
                ((hints.flags & PMinSize) != 0))
            {
                g_leastW = std::max(1, hints.min_width);
                g_leastH = std::max(1, hints.min_height);
            }
        }

        /**
         * @brief Where the pointer is, in the window's pixels.
         * @param window The GLFW window.
         * @param x      Receives the window x.
         * @param y      Receives the window y.
         */
        void pointer_in(GLFWwindow* window, int* x, int* y)
        {
            double cursor_x = 0.0;
            double cursor_y = 0.0;

            glfwGetCursorPos(window, &cursor_x, &cursor_y);

            *x = static_cast<int>(std::floor(cursor_x));
            *y = static_cast<int>(std::floor(cursor_y));
        }

        /**
         * @brief Which resize edges a point of the window is on.
         *
         * The same band on every side and the corners where two meet, as the
         * Windows frame's WM_NCHITTEST, but grown with the display's scale.
         *
         * @param window The GLFW window.
         * @param x      Window x.
         * @param y      Window y.
         * @return Edge bits; 0 off the band, and 0 while the window is
         *         maximized or something else lies over it.
         */
        int edges_at(GLFWwindow* window, int x, int y)
        {
            int width  = 0;
            int height = 0;

            glfwGetWindowSize(window, &width, &height);

            if ((x < 0) || (y < 0) || (x >= width) || (y >= height))
            {
                return 0;
            }

            int edges = 0;

            if (x < g_band)
            {
                edges |= kEdgeLeft;
            }
            else if (x >= (width - g_band))
            {
                edges |= kEdgeRight;
            }

            if (y < g_band)
            {
                edges |= kEdgeTop;
            }
            else if (y >= (height - g_band))
            {
                edges |= kEdgeBottom;
            }

            /* Asked last, because each is a round trip to the X server and the
               band is a few pixels of a large window. HOVERED is what keeps
               another window lying over the edge from showing a resize cursor
               that a press would not honour. */
            if ((edges == 0) || (glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0) ||
                (glfwGetWindowAttrib(window, GLFW_HOVERED) == 0))
            {
                return 0;
            }

            return edges;
        }

        /**
         * @brief Whether a point of the window is on the caption's drag strip.
         * @param x Window x.
         * @param y Window y.
         * @return true when it is.
         */
        bool on_caption(int x, int y)
        {
            return (y >= 0) && (y < g_capHeight) && (x >= 0) && (x < g_capDragRight);
        }

        /**
         * @brief The EWMH direction for a set of edges.
         * @param edges Edge bits, not 0.
         * @return The direction.
         */
        long direction_of(int edges)
        {
            const bool left   = (edges & kEdgeLeft) != 0;
            const bool right  = (edges & kEdgeRight) != 0;
            const bool top    = (edges & kEdgeTop) != 0;
            const bool bottom = (edges & kEdgeBottom) != 0;

            if (top && left)
            {
                return kSizeTopLeft;
            }

            if (top && right)
            {
                return kSizeTopRight;
            }

            if (bottom && left)
            {
                return kSizeBottomLeft;
            }

            if (bottom && right)
            {
                return kSizeBottomRight;
            }

            if (left)
            {
                return kSizeLeft;
            }

            if (right)
            {
                return kSizeRight;
            }

            if (top)
            {
                return kSizeTop;
            }

            return kSizeBottom;
        }

        /**
         * @brief The pointer shape for a set of edges.
         * @param edges Edge bits, not 0.
         * @return The ImGui cursor the backend turns into GLFW's resize shape.
         */
        ImGuiMouseCursor edge_cursor(int edges)
        {
            const bool across = (edges & (kEdgeLeft | kEdgeRight)) != 0;
            const bool along  = (edges & (kEdgeTop | kEdgeBottom)) != 0;

            if (across && along)
            {
                return (((edges & kEdgeLeft) != 0) == ((edges & kEdgeTop) != 0))
                           ? ImGuiMouseCursor_ResizeNWSE
                           : ImGuiMouseCursor_ResizeNESW;
            }

            return across ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS;
        }

        /**
         * @brief Take the anchors a move or resize is measured from.
         * @param window The GLFW window.
         * @param x      The pointer, window x.
         * @param y      The pointer, window y.
         */
        void anchor(GLFWwindow* window, int x, int y)
        {
            glfwGetWindowPos(window, &g_startX, &g_startY);
            glfwGetWindowSize(window, &g_startW, &g_startH);

            g_pressX = g_startX + x;
            g_pressY = g_startY + y;
        }

        /**
         * @brief Whether a press on the caption is the second of a double click.
         *
         * Timed and measured as the interface times its own double clicks, so
         * the caption is not quicker or slower to the hand than the rest of it.
         *
         * @return true when it is; the next press then starts a new pair.
         */
        bool second_click()
        {
            const ImGuiIO& io     = ImGui::GetIO();
            const double   now    = glfwGetTime();
            const float    spread = io.MouseDoubleClickMaxDist;

            const bool second =
                (g_clickAt >= 0.0) &&
                ((now - g_clickAt) <= static_cast<double>(io.MouseDoubleClickTime)) &&
                (static_cast<float>(std::abs(g_pressX - g_clickX)) <= spread) &&
                (static_cast<float>(std::abs(g_pressY - g_clickY)) <= spread);

            g_clickAt = second ? -1.0 : now;
            g_clickX  = g_pressX;
            g_clickY  = g_pressY;

            return second;
        }

        /**
         * @brief A left press: an edge resizes, the caption moves or maximizes.
         * @param window The GLFW window.
         * @return true when the press is the frame's.
         */
        bool press_left(GLFWwindow* window)
        {
            /* Always afresh: after a hand-over the release went to the manager,
               and this press is the first the program hears of the button since. */
            g_hold  = Hold::Idle;
            g_spent = false;

            int x = 0;
            int y = 0;

            pointer_in(window, &x, &y);

            const int edges = edges_at(window, x, y);

            if (edges != 0)
            {
                anchor(window, x, y);
                read_least_size(window);

                g_edges = edges;
                g_hold =
                    hand_over(window, direction_of(edges)) ? Hold::HandedOff : Hold::Sizing;

                return true;
            }

            if (!on_caption(x, y))
            {
                return false;
            }

            anchor(window, x, y);

            if (second_click())
            {
                /* What a double click on a title bar does everywhere. */
                if (glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0)
                {
                    glfwRestoreWindow(window);
                }
                else
                {
                    glfwMaximizeWindow(window);
                }

                g_spent = true;

                return true;
            }

            /* Not a move yet: a click on the caption is not one, and handing
               the manager a press that is about to be released only to cancel
               it would make every click a race. TendFrame starts the move once
               the pointer has travelled. */
            g_hold = Hold::Caption;

            return true;
        }

        /**
         * @brief A left release: the end of whatever the frame's press began.
         * @param window The GLFW window.
         * @return true when the release is the frame's.
         */
        bool release_left(GLFWwindow* window)
        {
            const Hold was = std::exchange(g_hold, Hold::Idle);

            if (std::exchange(g_spent, false))
            {
                return true;
            }

            if (was == Hold::Idle)
            {
                return false;
            }

            if (was == Hold::HandedOff)
            {
                /* The release came back, so the manager never took the pointer;
                   tell it not to start now. */
                cancel(window);
            }

            return true;
        }

        /**
         * @brief Any other button: kept from the interface on the band and the caption.
         *
         * The frame does nothing with them; they are only kept from the
         * interface, as the shell keeps them from the client area on Windows.
         * By bit, because a release has to follow its own press wherever the
         * pointer has gone since.
         *
         * @param window The GLFW window.
         * @param button GLFW button.
         * @param action GLFW_PRESS or GLFW_RELEASE.
         * @return true when the event is the frame's.
         */
        bool other_button(GLFWwindow* window, int button, int action)
        {
            if ((button < 0) || (button > GLFW_MOUSE_BUTTON_LAST))
            {
                return false;
            }

            const int bit = 1 << button;

            if (action == GLFW_PRESS)
            {
                int x = 0;
                int y = 0;

                pointer_in(window, &x, &y);

                if ((edges_at(window, x, y) == 0) && !on_caption(x, y))
                {
                    return false;
                }

                g_otherButtons |= bit;

                return true;
            }

            if ((g_otherButtons & bit) == 0)
            {
                return false;
            }

            g_otherButtons &= ~bit;

            return true;
        }

        /**
         * @brief Move the window by hand, from the anchors.
         * @param window The GLFW window.
         * @param x      The pointer, window x.
         * @param y      The pointer, window y.
         */
        void follow_move(GLFWwindow* window, int x, int y)
        {
            if (glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0)
            {
                return;
            }

            int window_x = 0;
            int window_y = 0;

            glfwGetWindowPos(window, &window_x, &window_y);

            const int dx = (window_x + x) - g_pressX;
            const int dy = (window_y + y) - g_pressY;

            if (((g_startX + dx) != window_x) || ((g_startY + dy) != window_y))
            {
                glfwSetWindowPos(window, g_startX + dx, g_startY + dy);
            }
        }

        /**
         * @brief Resize the window by hand, from the anchors.
         * @param window The GLFW window.
         * @param x      The pointer, window x.
         * @param y      The pointer, window y.
         */
        void follow_resize(GLFWwindow* window, int x, int y)
        {
            if (glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0)
            {
                return;
            }

            int window_x = 0;
            int window_y = 0;

            glfwGetWindowPos(window, &window_x, &window_y);

            /* In screen space, from the anchors, as the move is: the window
               moves under the pointer while its left or top edge is dragged,
               and anything measured against the moving window would chase
               itself. */
            const int dx = (window_x + x) - g_pressX;
            const int dy = (window_y + y) - g_pressY;

            int left   = g_startX;
            int top    = g_startY;
            int width  = g_startW;
            int height = g_startH;

            if ((g_edges & kEdgeRight) != 0)
            {
                width = std::max(g_leastW, g_startW + dx);
            }

            if ((g_edges & kEdgeBottom) != 0)
            {
                height = std::max(g_leastH, g_startH + dy);
            }

            /* The far edge stays where it was, the limit included: at the
               minimum the window stops rather than being pushed across the
               screen. */
            if ((g_edges & kEdgeLeft) != 0)
            {
                width = std::max(g_leastW, g_startW - dx);
                left  = (g_startX + g_startW) - width;
            }

            if ((g_edges & kEdgeTop) != 0)
            {
                height = std::max(g_leastH, g_startH - dy);
                top    = (g_startY + g_startH) - height;
            }

            int now_w = 0;
            int now_h = 0;

            glfwGetWindowSize(window, &now_w, &now_h);

            /* One request, not a move and then a resize: dragging the left or
               top edge changes both, and two requests let the far edge jump for
               a frame. For a window that is not full screen, GLFW's X11 backend
               makes this a single XMoveResizeWindow. */
            if ((left != window_x) || (top != window_y) || (width != now_w) ||
                (height != now_h))
            {
                glfwSetWindowMonitor(window, nullptr, left, top, width, height, GLFW_DONT_CARE);
            }
        }
    } // namespace

    void Window::InstallFrame(GLFWwindow* window)
    {
        /* Before the window is first mapped, so the manager never frames it.
           GLFW says "undecorated" through _MOTIF_WM_HINTS, and the border a
           manager would have resized by is a decoration too: the band below
           stands in for it. */
        glfwSetWindowAttrib(window, GLFW_DECORATED, GLFW_FALSE);

        /* The band and the slop follow the display's scale, not the zoom: they
           are about how finely a hand can place the pointer. On X11 there is
           one scale for the whole screen, so reading it once is exact. */
        float scale_x = 1.0f;
        float scale_y = 1.0f;

        glfwGetWindowContentScale(window, &scale_x, &scale_y);

        const float scale = (scale_x > 0.0f) ? scale_x : 1.0f;

        g_band = std::max(4, static_cast<int>(std::lround(6.0f * scale)));
        g_slop = std::max(3, static_cast<int>(std::lround(4.0f * scale)));
    }

    void Window::PlaceCaption(int height, int drag_right)
    {
        g_capHeight    = height;
        g_capDragRight = drag_right;
    }

    bool Window::TakeButton(GLFWwindow* window, int button, int action)
    {
        if (button != GLFW_MOUSE_BUTTON_LEFT)
        {
            return other_button(window, button, action);
        }

        if (action == GLFW_PRESS)
        {
            return press_left(window);
        }

        return release_left(window);
    }

    void Window::TendFrame(GLFWwindow* window)
    {
        int x = 0;
        int y = 0;

        pointer_in(window, &x, &y);

        /* A move or resize by hand holds the press's implicit grab, so the
           release comes back to this window wherever the pointer is, and GLFW's
           record of the button can be trusted. The poll covers a release that
           went missing all the same. */
        const bool held = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;

        if (!held &&
            ((g_hold == Hold::Caption) || (g_hold == Hold::Moving) || (g_hold == Hold::Sizing)))
        {
            g_hold = Hold::Idle;
        }

        if (g_hold == Hold::Caption)
        {
            int window_x = 0;
            int window_y = 0;

            glfwGetWindowPos(window, &window_x, &window_y);

            if ((std::abs((window_x + x) - g_pressX) >= g_slop) ||
                (std::abs((window_y + y) - g_pressY) >= g_slop))
            {
                /* From the press, not from here: the manager moves the window by
                   the pointer's travel from the point it is given. A press that
                   became a move is not the first half of a double click. */
                g_hold    = hand_over(window, kMove) ? Hold::HandedOff : Hold::Moving;
                g_clickAt = -1.0;
            }
        }

        if (g_hold == Hold::Moving)
        {
            follow_move(window, x, y);
        }

        if (g_hold == Hold::Sizing)
        {
            follow_resize(window, x, y);
        }

        /* The last word on the pointer's shape, after everything the interface
           set this frame: over the band a press resizes, so that is what the
           cursor has to say, whatever is drawn underneath. Not while the
           interface holds the button for a drag of its own, which would flicker
           the shape for the pixels it spends crossing the edge. The backend
           applies it at the start of the next frame. */
        int edges = 0;

        if (g_hold == Hold::Sizing)
        {
            edges = g_edges;
        }
        else if ((g_hold == Hold::Idle) || (g_hold == Hold::HandedOff))
        {
            edges = edges_at(window, x, y);
        }

        if ((edges != 0) &&
            ((g_hold == Hold::Sizing) || !ImGui::IsMouseDown(ImGuiMouseButton_Left)))
        {
            ImGui::SetMouseCursor(edge_cursor(edges));
        }
    }
} // namespace envy_ast::ui
