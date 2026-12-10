/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Window.hpp
* Description: GLFW + Vulkan + Dear ImGui host window.
*
* Comment:
*   Owns the OS window and the Vulkan swapchain; PumpMessages / BeginFrame /
*   EndFrame drive one frame from App::Run().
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
* 09.12.2026    Iaroslav Zaikin      InstallFrame and
*                                    PlaceCaption, one file
*                                    per system
* 09.12.2026    Iaroslav Zaikin      TakeButton and
*                                    TendFrame: the frame
*                                    sees a button first,
*                                    and each frame
* ****************************************************************************
*/

#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

struct GLFWwindow;
struct ImFont;

namespace envy_ast::ui
{
    /*
     *   Which stage of bring-up failed, and therefore what the reader is told.
     *
     *   Three, not one, because the three have different answers. A machine
     *   with no display driver is told to install one; a machine with a driver
     *   and no device it can draw with is usually a remote session or a virtual
     *   machine, and installing a driver will not help it.
     */
    enum class StartupFault
    {
        WindowSystem, ///< GLFW itself would not start; nothing graphical was reached.
        NoVulkan,     ///< No loader, no driver registered, or the instance was refused.
        NoDevice      ///< A driver answered, but no device this can draw with.
    };

    /*
     *   A bring-up failure.
     *
     *   what() is the detail line — the stage that failed and the code it failed
     *   with — written to be quoted verbatim into a support request. The prose
     *   around it belongs to whoever shows the dialog, because the same fault
     *   has to read differently to a customer and to a developer.
     */
    class StartupError : public std::runtime_error
    {
    public:
        /**
         * @brief Record a bring-up failure.
         * @param fault  Which stage failed.
         * @param detail The stage and its code, as text.
         */
        StartupError(StartupFault fault, const std::string& detail);

        /** @brief Which stage failed. */
        StartupFault Fault() const
        {
            return stage;
        }

    private:
        StartupFault stage; ///< Which stage failed.
    };

    /*
     *   GLFW + Vulkan + Dear ImGui host window.
     *
     *   One instance per process: the Vulkan objects behind it are file-local to
     *   Window.cpp, because only that translation unit drives them and there is
     *   nothing to gain from putting them in a header.
     */
    class Window
    {
    public: // Construction
        /**
         * @brief Create the window and bring up GLFW / Vulkan / ImGui.
         * @param name   Window caption (also the taskbar name).
         * @param width  Initial client width, in logical pixels.
         * @param height Initial client height, in logical pixels.
         */
        Window(const std::string& name, int width, int height);

        /** @brief Tear down ImGui / Vulkan / GLFW. */
        ~Window();

        Window(const Window&)            = delete;
        Window& operator=(const Window&) = delete;

    public: // Frame loop
        /**
         * @brief Poll OS events.
         * @return false when the user asked to quit.
         */
        bool PumpMessages();

        /** @brief Start an ImGui frame, rebuilding the swapchain after a resize. */
        void BeginFrame();

        /** @brief Render the ImGui draw data and present. */
        void EndFrame();

    public: // Theme
        /**
         * @brief Swap between the dark and light palette.
         * @param dark true for the dark theme.
         */
        void SetTheme(bool dark);

        /** @brief Whether the dark palette is active. */
        bool IsDarkTheme() const
        {
            return dark_theme;
        }

    public: // Fonts
        /**
         * @brief What one point of the design's type scale costs in ImGui's units.
         *
         * **A size given to Dear ImGui is NOT the size the design means**, and
         * measuring that was what ended three rounds of "the text is still
         * small". ImGui rasterizes through `stbtt_ScaleForPixelHeight`, which
         * scales a face so that its **ascent plus descent** equals the number
         * given; CSS — and therefore the mock-up every size below came from —
         * scales so that the **em square** does. The two differ by the face's
         * own proportions, and for Segoe UI that is 1.34: asking for 16 drew
         * glyphs a 12 px design would have. Measured on a real capture, not
         * derived from a table — 348 px of a sentence that is 348 px at 12 and
         * 464 px at 16.
         *
         * So the sizes below are written as *the design's* numbers times this,
         * and stay legible as design numbers. The mono factor is Consolas's
         * own, which is a squarer face and needs almost none.
         */
        static constexpr float kUiEm = 1.34f;

        /** @brief The same, for the fixed-width face (Consolas). */
        static constexpr float kMonoEm = 1.01f;

        /**
         * @brief Point size the interface font is drawn at, before DPI scaling.
         *
         * Every size here is an UNSCALED base. Dear ImGui 1.92 computes the
         * drawn height as FontSizeBase * FontScaleMain * FontScaleDpi, so the
         * monitor's scale factor is applied once, globally, and never has to be
         * multiplied in at a call site.
         */
        static constexpr float kBodySize = 14.0f * kUiEm;

        /** @brief Point size the heading font is drawn at, before DPI scaling. */
        static constexpr float kHeadSize = 21.0f * kUiEm;

        /** @brief Point size the fixed-width font is drawn at, before DPI scaling. */
        static constexpr float kMonoSize = 12.0f * kMonoEm;

        /**
         * @brief Point size for labels and secondary text, before DPI scaling.
         *
         * A page of several hundred findings needs two weights of quiet text,
         * not one: the column headings and the units under a figure are read
         * once and then ignored, and drawing them at the body size makes them
         * compete with the thing they label.
         */
        static constexpr float kSmallSize = 12.0f * kUiEm;

        /** @brief Point size a metric figure is drawn at, before DPI scaling. */
        static constexpr float kFigureSize = 21.0f * kMonoEm;

        /** @brief Interface font (never null; the built-in one when nothing was loaded). */
        ImFont* FontBody() const
        {
            return font_body;
        }

        /** @brief Larger font for the caption and section headings. */
        ImFont* FontHead() const
        {
            return font_head;
        }

        /** @brief Fixed-width font, for paths and rule identifiers. */
        ImFont* FontMono() const
        {
            return font_mono;
        }

        /**
         * @brief The system's icon font, or null where it is not installed.
         *
         * Segoe Fluent Icons on Windows 11, Segoe MDL2 Assets on Windows 10.
         * Read from the system font directory like the interface faces, never
         * shipped; a caller draws its own glyph where this is null.
         */
        ImFont* FontIcon() const
        {
            return font_icon;
        }

        /**
         * @brief Whether the interface fell back to a font with no Cyrillic.
         *
         * Dear ImGui's built-in face carries 257 glyphs — Latin-1 and little
         * else — so on a machine with no system UI font every Russian string
         * would be drawn as replacement boxes. That is a thing to say out loud
         * rather than a thing to let somebody discover.
         *
         * @return true when the built-in font is in use.
         */
        bool FontsAreDegraded() const
        {
            return degraded_fonts;
        }

    public: // Zoom
        /** @brief Smallest zoom the interface goes to. */
        static constexpr float kZoomMin = 0.8f;

        /**
         * @brief Largest zoom the interface goes to, on a screen big enough for it.
         *
         * A smaller screen stops sooner: see ZoomLimit().
         */
        static constexpr float kZoomMax = 2.0f;

        /**
         * @brief Width of the design's smallest page, in design pixels.
         *
         * The project page's bar carries the plan, the verdict, two buttons
         * and the gear, and below this width that cluster runs off the edge.
         */
        static constexpr float kLeastWidth = 960.0f;

        /** @brief Height of the design's smallest page, in design pixels. */
        static constexpr float kLeastHeight = 520.0f;

        /** @brief How far one wheel notch or one key press moves the zoom. */
        static constexpr float kZoomStep = 0.1f;

        /** @brief The reader's zoom, 1.0 being the design's own size. */
        float Zoom() const
        {
            return zoom;
        }

        /**
         * @brief Interface units per design pixel: the monitor's scale.
         *
         * For what the interface draws by hand rather than through the style,
         * such as the caption strip. The zoom is not in it: the zoom enlarges
         * the whole frame as it is drawn, so the interface lays out in a
         * canvas that is smaller by the zoom and never sees it.
         */
        float Scale() const
        {
            return dpi_scale;
        }

        /**
         * @brief The largest zoom this screen can hold.
         *
         * kZoomMax, or less where the monitor's work area at that zoom would
         * hold less than the design's smallest page; never below 1.0.
         */
        float ZoomLimit() const;

        /**
         * @brief Move the zoom by a number of steps, applied before the next frame.
         * @param steps Positive to enlarge, negative to shrink; a wheel's notches.
         */
        void StepZoom(float steps);

        /** @brief Return to the design's own size before the next frame. */
        void ResetZoom();

        /**
         * @brief When the zoom was last asked to change, in ImGui's clock.
         * @return Seconds, or a negative value when it never was.
         */
        double ZoomAskedAt() const
        {
            return zoom_asked_at;
        }

    public: // Caption controls (the interface draws the custom caption)
        /** @brief Iconify to the taskbar. */
        void Minimize();

        /** @brief Maximize, or restore when already maximized. */
        void ToggleMaximize();

        /** @brief Whether the window is currently maximized. */
        bool IsMaximized() const;

        /**
         * @brief Grow the window to at least this size, and re-centre it.
         *
         * The intake screen is a column and opens small; the project page is
         * a tree beside a table and wants the width the design was drawn at.
         * Never shrinks, never touches a maximized window, and is clamped to
         * the monitor's work area so a small screen still gets a window that
         * fits on it.
         *
         * @param width  Wanted width, in logical pixels before DPI scaling.
         * @param height Wanted height, likewise.
         */
        void Enlarge(int width, int height);

        /**
         * @brief Make the window as tall as a screen's content asks, where the screen allows.
         *
         * The intake screen measures what it drew and asks for that: compact
         * while nothing is chosen, taller once a source and its rows are on
         * it. Before the window is first shown it takes the height exactly, so
         * it opens at its content's size; after that it only grows, so a line
         * that comes and goes does not make the window jump. Never below the
         * minimum size, never past the monitor's work area, never while
         * maximized — and never again once the reader has sized the window
         * themselves, which is detected as a size this class did not set.
         *
         * @param height Height the frame wants, in the interface's units (those
         *               of io.DisplaySize, so the zoom is not in it).
         */
        void FitHeight(float height);

        /** @brief Ask the main loop to exit. */
        void RequestClose();

        /**
         * @brief Report caption geometry for the native drag / hit-test.
         * @param height     Caption height in client pixels.
         * @param drag_right Right edge of the draggable strip in client pixels.
         */
        void SetCaptionDrag(int height, int drag_right);

    public: // Dropped paths
        /**
         * @brief Take everything dropped on the window since the last call.
         *
         * The queue is drained, so two screens cannot both react to one drop.
         *
         * @return The paths as UTF-8, in the order the OS listed them.
         */
        std::vector<std::string> TakeDropped();

        /**
         * @brief Record paths the OS dropped. Called from the GLFW callback only.
         * @param paths The paths, as UTF-8.
         */
        void RecordDropped(const std::vector<std::string>& paths);

        /**
         * @brief Re-apply spacing and font scale for a monitor scale factor.
         *
         * Called at start-up and again whenever the window moves to a monitor
         * with a different scale. Public because the GLFW content-scale
         * callback is a free function and has nothing else to call.
         *
         * @param scale The monitor's content scale, 1.0 at 100 %.
         */
        void ApplyDpi(float scale);

    public: // Called from the GLFW callbacks only
        /**
         * @brief Hand a pointer position to the interface, in its own units.
         * @param x Client x, in screen pixels.
         * @param y Client y, in screen pixels.
         */
        void MovedPointer(double x, double y);

        /**
         * @brief Hand a mouse button to the frame first, and to the interface
         *        when the frame does not take it.
         * @param button GLFW button.
         * @param action GLFW_PRESS or GLFW_RELEASE.
         * @param mods   Modifier bits.
         */
        void PressedButton(int button, int action, int mods);

    private: // Setup helpers
        /** @brief Rounding and spacing at their unscaled values. */
        void ApplyLayout();

        /** @brief Scale the pristine style and the fonts by the monitor's scale. */
        void ApplyScale();

        /** @brief Apply a zoom asked for since the last frame. */
        void ApplyPendingZoom();

        /** @brief Lay the frame out in a canvas smaller by the zoom, drawn at it. */
        void ApplyZoomToFrame();

        /** @brief Load the interface fonts from the system font directory. */
        void LoadFonts();

    private: // Native frame: Window_win32.cpp on Windows, Window_x11.cpp on Linux
        /**
         * @brief Give the window the frame the interface's caption expects.
         * @param window The GLFW window, just created.
         */
        static void InstallFrame(GLFWwindow* window);

        /**
         * @brief Tell the frame where the caption's drag strip lies.
         * @param height     Caption height, in screen pixels.
         * @param drag_right Right edge of the draggable strip, in screen pixels.
         */
        static void PlaceCaption(int height, int drag_right);

        /**
         * @brief Let the frame take a mouse button before the interface sees it.
         *
         * Where the system has a non-client area, a press on an edge or on the
         * caption never reaches the client, and this takes nothing. Where it
         * has none, the frame measures the edges and the caption itself, and
         * a press there, with its release, is the frame's.
         *
         * @param window The GLFW window.
         * @param button GLFW button.
         * @param action GLFW_PRESS or GLFW_RELEASE.
         * @return true when the frame took the event.
         */
        static bool TakeButton(GLFWwindow* window, int button, int action);

        /**
         * @brief The frame's part of each frame, after the interface has drawn.
         *
         * A move or resize the frame runs by hand, and the pointer's shape
         * over a resize edge. Called before ImGui::Render, so a shape set here
         * has the last word.
         *
         * @param window The GLFW window.
         */
        static void TendFrame(GLFWwindow* window);

    private:                                  // State
        GLFWwindow* handle         = nullptr; ///< The GLFW window.
        bool        dark_theme     = true;    ///< Palette currently applied.
        bool        degraded_fonts = false;   ///< Built-in font in use.
        float       dpi_scale      = 1.0f;    ///< Monitor content scale in force.
        float       zoom           = 1.0f;    ///< The reader's zoom.
        float       zoom_steps     = 0.0f;    ///< Steps asked for since the last frame.
        bool        zoom_reset     = false;   ///< A reset asked for since the last frame.
        double      zoom_asked_at  = -1.0;    ///< ImGui time of the last request.
        ImFont*     font_body      = nullptr; ///< Interface font.
        ImFont*     font_head      = nullptr; ///< Heading font.
        ImFont*     font_mono      = nullptr; ///< Fixed-width font.
        ImFont*     font_icon      = nullptr; ///< System icon font, or null.
        std::vector<std::string> dropped;     ///< Paths awaiting TakeDropped().

        /* Sizes in GLFW's own int, which is what its calls take and return. */
        int     least_height = 0;     ///< The minimum height the window was given, screen px.
        int     fitted_width = 0;     ///< The width this class last set, screen px.
        int     fitted_tall  = 0;     ///< The height this class last set, screen px.
        bool    fitting      = true;  ///< Whether FitHeight may still size the window.
        int32_t frames_drawn = 0;     ///< Frames presented while the window was hidden.
        bool    revealed     = false; ///< Whether the window has been shown.

        /** @brief Frames drawn before the window is first shown. */
        static constexpr int32_t kRevealFrames = 3;
    };
} // namespace envy_ast::ui
