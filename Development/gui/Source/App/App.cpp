/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: App.cpp
* Description: Top-level application implementation.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "App.hpp"
#include <Platform.hpp>

#include <imgui.h>

#include <cstdint>
#include <fstream>

namespace envy_ast::ui
{
    float FrameTimer::Mark()
    {
        const auto previous = counter;

        counter = std::chrono::steady_clock::now();

        return std::chrono::duration<float>(counter - previous).count();
    }

    App::App(const std::string& name, int width, int height) : window(name, width, height)
    {
        screen.AttachWindow(&window);
    }

    void App::Open(const std::string& utf8_path, bool analyse)
    {
        screen.Open(utf8_path, analyse);
    }

    int App::Run()
    {
        const std::string probe = Platform::Environment("ENVY_AST_UI_PROBE");
        uint32_t          frame = 0U;

        while (window.PumpMessages())
        {
            const float dt = timer.Mark();

            const std::vector<std::string> dropped = window.TakeDropped();

            if (!dropped.empty())
            {
                screen.Dropped(dropped);
            }

            window.BeginFrame();

            const float before = ImGui::GetFontSize();

            screen.Render(dt);

            /* ENVY_AST_UI_PROBE=<file>: every frame, overwrite the file with the
               type scale the interface actually resolved to — before the screen
               drew and after it. A window cannot be asked what size it is
               drawing at from outside, and a capture cannot be measured with
               any confidence, so this is the one honest instrument. It settled
               2026-09-08's "the text is still small": the sizes the code sets
               against the size the frame ends on, which is where a PushFont
               without its PopFont would show. */
            if (!probe.empty())
            {
                const ImGuiStyle& style = ImGui::GetStyle();
                const ImGuiIO&    io    = ImGui::GetIO();

                std::ofstream out(probe, std::ios::trunc);

                out << "Frame " << frame << "\n"
                    << "Screen " << static_cast<int>(screen.CurrentScreen()) << "\n"
                    << "FontSizeBefore " << before << "\n"
                    << "FontSizeAfter " << ImGui::GetFontSize() << "\n"
                    << "FontSizeBase " << style.FontSizeBase << "\n"
                    << "FontScaleMain " << style.FontScaleMain << "\n"
                    << "FontScaleDpi " << style.FontScaleDpi << "\n"
                    << "DisplaySize " << io.DisplaySize.x << " " << io.DisplaySize.y << "\n"
                    << "Fonts " << io.Fonts->Fonts.Size << "\n"
                    << "Degraded " << (window.FontsAreDegraded() ? 1 : 0) << "\n";
            }

            ++frame;

            window.EndFrame();
        }

        return 0;
    }
} // namespace envy_ast::ui
