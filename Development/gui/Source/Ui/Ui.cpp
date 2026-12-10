/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Ui.cpp
* Description: Interface shell implementation.
*
* Comment:
*   Everything is drawn into one borderless window that fills the viewport, so
*   there are no floating panels to arrange and the layout is computed from the
*   window size on every frame.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: the project
*                                    page's bar, caption,
*                                    chips, tree and footer
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast; the caption
*                                    draws no mark
* ****************************************************************************
*/

#include "Ui.hpp"
#include <Palette.hpp>
#include <Platform.hpp>

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Height of the caption strip, in design pixels. */
        constexpr float kCaptionHeight = 44.0f;

        /** @brief Width of a caption button, in design pixels. */
        constexpr float kCaptionButton = 44.0f;

        /** @brief Gap between the window edge and the content, in pixels. */
        constexpr float kOuterMargin = 12.0f;

        /** @brief How long the zoom is shown after it changes, in seconds. */
        constexpr double kZoomNoteSeconds = 1.2;

        /**
         * @brief Where the middle of a lowercase word's ink sits below its line top.
         *
         * Taken from 'd', which runs from the ascender to the baseline: the
         * part of "envy-ast" the eye reads as the word's height.
         *
         * @param font The face.
         * @param size Font size, in screen pixels.
         * @return The offset, in screen pixels.
         */
        float word_middle(ImFont* font, float size)
        {
            ImFontBaked*       baked = font->GetFontBaked(size);
            const ImFontGlyph* glyph =
                (baked != nullptr) ? baked->FindGlyphNoFallback(static_cast<ImWchar>('d'))
                                   : nullptr;

            if ((glyph == nullptr) || (glyph->Y1 <= glyph->Y0))
            {
                return size * 0.5f;
            }

            return ((glyph->Y0 + glyph->Y1) * 0.5f) * (size / baked->Size);
        }
    } // namespace

    float Ui::Scale() const
    {
        return (window != nullptr) ? window->Scale() : 1.0f;
    }

    void Ui::AttachWindow(Window* host)
    {
        window = host;

        welcome.AttachWindow(host);
        results.AttachWindow(host);

        if (window != nullptr)
        {
            window->SetTheme(dark_theme);
            window->SetCaptionDrag(static_cast<int>(kCaptionHeight * window->Scale()), 0);
        }
    }

    void Ui::Dropped(const std::vector<std::string>& paths)
    {
        welcome.Dropped(paths);
    }

    void Ui::Open(const std::string& utf8_path, bool analyse)
    {
        welcome.Open(utf8_path, analyse);
    }

    void Ui::Render(float dt)
    {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();

        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);

        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings;

        /* Only the root window is unpadded — it is the backdrop, and the caption
           has to reach its edges. The padding is restored immediately after it
           opens, because a child reads the style at the moment it is begun. */
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        const bool root_open = ImGui::Begin("##root", nullptr, flags);
        ImGui::PopStyleVar();

        if (root_open)
        {
            HandleZoomKeys();
            DrawCaption();

            /* The intake screen is a column and is inset from the window; the
               project page is two sections and runs to its edges, as the design
               draws it — the tree panel's own fill IS the left edge, and a gap
               of ground outside it would read as a card floating on a desk. */
            const float margin = (screen == Screen::Results) ? 0.0f : (kOuterMargin * Scale());

            ImGui::SetCursorPos(ImVec2(margin, (kCaptionHeight * Scale()) + margin));

            const ImVec2 size = ImVec2(ImGui::GetContentRegionAvail().x - margin,
                                       ImGui::GetContentRegionAvail().y - margin);

            /* The pane is the backdrop and takes no fill of its own: the design
               paints one region, the tree panel, and everything else sits on the
               window's ground. Popped immediately after the child opens rather
               than after it closes, because a child reads the style at the moment
               it is begun — which is what lets the tree panel inside keep the
               theme's panel colour.

               Scrollable, and that is not a detail. The intake block grows with
               what a folder turned out to contain, and NoScrollbar does not
               shorten content -- it hides it, unreachably. The column width is
               pinned at its maximum whether or not a scrollbar is present, so the
               bar appearing shifts the block a few pixels sideways and never
               changes its height: no feedback, and nothing to oscillate. */
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

            const bool pane_open =
                ImGui::BeginChild("##pane", size, ImGuiChildFlags_None, ImGuiWindowFlags_None);

            ImGui::PopStyleColor();

            if (pane_open)
            {
                if (screen == Screen::Results)
                {
                    results.Draw(dt, dark_theme);
                }
                else
                {
                    welcome.Draw(dt, dark_theme);
                }
            }

            ImGui::EndChild();

            /* After the pane, deliberately: a modal opened inside a scrolling
               child inherits its clip rectangle and its scroll. */
            welcome.DrawModal(dark_theme);
            results.DrawModal(dark_theme);

            FollowRun();

            if (results.TakeBackRequest())
            {
                screen = Screen::Intake;
            }

            /* Opened over the project page rather than by going back to intake:
               the chooser is the intake screen's, because it decides a command
               line, but a reader who has just read a finding and wants a
               different plan should not lose the page to ask for one. Welcome's
               modal is drawn on every frame whichever screen is up, which is
               what makes that free. */
            if (results.TakeJudgeRequest())
            {
                welcome.OpenJudgement();
            }

            /* Back to the intake screen while it runs, which is where a run in
               flight reports itself; FollowRun brings the page back when the new
               report is written. */
            if (results.TakeRerunRequest())
            {
                welcome.Rerun();
                screen = Screen::Intake;
            }

            /* The dialog is the intake screen's, for the reason the chooser is:
               it decides a command line. It is opened over the project page, and
               the run it starts is followed from the intake screen like any
               other — it is a new run, and the page comes back when it has
               written its report. */
            if (results.TakeEvidenceRequest())
            {
                welcome.OpenEvidence();
            }

            if (welcome.TakeEvidenceStarted())
            {
                screen = Screen::Intake;
            }
        }

        ImGui::End();

        DrawZoomNote();
    }

    void Ui::HandleZoomKeys()
    {
        if (window == nullptr)
        {
            return;
        }

        const ImGuiIO& io = ImGui::GetIO();

        if (!io.KeyCtrl)
        {
            return;
        }

        if (ImGui::IsKeyPressed(ImGuiKey_Equal) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd))
        {
            window->StepZoom(1.0f);
        }

        if (ImGui::IsKeyPressed(ImGuiKey_Minus) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract))
        {
            window->StepZoom(-1.0f);
        }

        if (ImGui::IsKeyPressed(ImGuiKey_0, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Keypad0, false))
        {
            window->ResetZoom();
        }
    }

    void Ui::DrawZoomNote()
    {
        if (window == nullptr)
        {
            return;
        }

        const double since = ImGui::GetTime() - window->ZoomAskedAt();

        if ((window->ZoomAskedAt() < 0.0) || (since > kZoomNoteSeconds))
        {
            return;
        }

        /* Said where the eye already is, briefly, and on top of everything: the
           page under it is resizing, and the number is the only thing that says
           by how much -- or that a limit has been reached. */
        const float zoom = window->Zoom();
        char        note[64];

        if (zoom <= Window::kZoomMin)
        {
            std::snprintf(note, sizeof(note), "Zoom %.0f %%, the smallest", zoom * 100.0f);
        }
        else if (zoom >= window->ZoomLimit())
        {
            std::snprintf(note, sizeof(note), "Zoom %.0f %%, the largest", zoom * 100.0f);
        }
        else
        {
            std::snprintf(note, sizeof(note), "Zoom %.0f %%", zoom * 100.0f);
        }

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImDrawList*          draw     = ImGui::GetForegroundDrawList();

        const ImVec2 text = ImGui::CalcTextSize(note);
        const ImVec2 pad  = ImGui::GetStyle().FramePadding;
        const ImVec2 size = ImVec2(text.x + (pad.x * 2.0f), text.y + (pad.y * 2.0f));
        const ImVec2 at =
            ImVec2(viewport->WorkPos.x + ((viewport->WorkSize.x - size.x) * 0.5f),
                   viewport->WorkPos.y + (kCaptionHeight * Scale()) + (12.0f * Scale()));

        /* Fades over its last third rather than vanishing mid-read. */
        const float alpha = static_cast<float>(
            std::min(1.0, (kZoomNoteSeconds - since) / (kZoomNoteSeconds / 3.0)));

        draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y),
                            ImGui::GetColorU32(ImGuiCol_PopupBg, alpha),
                            ImGui::GetStyle().FrameRounding);
        draw->AddRect(at, ImVec2(at.x + size.x, at.y + size.y),
                      Palette::Color(Accent::Line, dark_theme),
                      ImGui::GetStyle().FrameRounding);
        draw->AddText(ImVec2(at.x + pad.x, at.y + pad.y),
                      ImGui::GetColorU32(ImGuiCol_Text, alpha), note);
    }

    void Ui::FollowRun()
    {
        const Analysis& run = welcome.CurrentAnalysis();
        const RunState  now = run.State();

        if (now == seen)
        {
            return;
        }

        seen = now;

        /* A run asked to write the evidence is answered whatever became of it:
           the reader is told when no document exists as plainly as when one
           does, and a run that could not even start is one of those. */
        const bool evidence = run.Configured().evidence;

        if ((now == RunState::Failed) && evidence)
        {
            welcome.EvidenceFinished();

            return;
        }

        if (now != RunState::Finished)
        {
            return;
        }

        /* A run that did not complete is still opened when it produced a report.
           musl analysed as raw sources reads 1 600 units, fails to parse 1 360
           of them for want of its generated headers, and exits 3 -- and the
           38 463 findings it did produce are real. Throwing them away and
           leaving the reader on the intake screen would be hiding the run's own
           output; the bar says the run did not complete, and the analyser's
           summary sentence beside it says how many units failed. Where no report
           was written, Open() fails and the reader stays where they are, with
           the last of what the analyser said. */

        const std::string root = Platform::ToUtf8(welcome.CurrentIntake().root);

        /* Two roots, because there are two questions. The first names the page
           and seeds its tree; the second is the directory the run itself treats
           as the project's, and therefore the only directory a deviation record
           may be written to. Passing one for both is what put a record where no
           run would ever read it. */
        if (results.Open(run.ReportDir(), root, Platform::ToUtf8(run.ProjectRoot()),
                         run.CommandLine(), run.ExitCode(), run.Output(), run.Configured()))
        {
            screen = Screen::Results;

            /* The intake column opens small; the page is a tree beside a table
               and wants the width the design was drawn at. The user's
               instruction, 2026-09-08. */
            if (window != nullptr)
            {
                window->Enlarge(1280, 800);
            }
        }

        /* After the page, never before it: the document is opened over the
           figures of the run that wrote it, which is the whole of "a new run". */
        if (evidence)
        {
            welcome.EvidenceFinished();
        }
    }

    void Ui::DrawCaption()
    {
        /* Drawn at the interface's scale, so the strip grows with the zoom and
           with the monitor, as the text in it does. */
        const float  scale   = Scale();
        const float  caption = kCaptionHeight * scale;
        const float  button  = kCaptionButton * scale;
        ImDrawList*  draw    = ImGui::GetWindowDrawList();
        const ImVec2 start   = ImGui::GetWindowPos();
        const float  width   = ImGui::GetWindowSize().x;

        draw->AddRectFilled(start, ImVec2(start.x + width, start.y + caption),
                            ImGui::GetColorU32(ImGuiCol_ChildBg));
        draw->AddLine(ImVec2(start.x, start.y + caption),
                      ImVec2(start.x + width, start.y + caption),
                      Palette::Color(Accent::Line, dark_theme));

        /* ---- identity ----
           The name, in the body face a step quieter than
           the text. The project's own name is the bold line right under this
           strip, and a bold name here at a larger size read as two headings
           stacked on each other — the user's finding, 2026-11-29. The version
           is not up here at all: it is in the page's footer and on the
           settings page, where a reader looking for it looks. */
        {
            /* The name alone: the program has no mark, by the user's decision of
               2026-12-05. It starts where the mark used to. */
            const float  left   = start.x + (16.0f * scale);
            const float  middle = start.y + (caption * 0.5f);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kBodySize);
            }

            /* Between the text and the disabled grey, which the theme does not
               name: present, and not competing with the project's name. */
            const ImVec4 full = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            const ImVec4 dim  = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
            const ImVec4 word =
                ImVec4((full.x * 0.6f) + (dim.x * 0.4f), (full.y * 0.6f) + (dim.y * 0.4f),
                       (full.z * 0.6f) + (dim.z * 0.4f), 1.0f);

            ImFont* const face = ImGui::GetFont();
            const float   size = ImGui::GetFontSize();

            draw->AddText(face, size,
                          ImVec2(left, std::round(middle - word_middle(face, size))),
                          ImGui::GetColorU32(word), build::app_title);

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        /* ---- window buttons, right to left ---- */
        const bool maximized = (window != nullptr) && window->IsMaximized();

        float x = width - button;

        if (DrawCaptionButton("##close", CaptionIcon::Close, x) && window != nullptr)
        {
            window->RequestClose();
        }

        x -= button;

        if (DrawCaptionButton("##max", maximized ? CaptionIcon::Restore : CaptionIcon::Maximize,
                              x) &&
            window != nullptr)
        {
            window->ToggleMaximize();
        }

        x -= button;

        if (DrawCaptionButton("##min", CaptionIcon::Minimize, x) && window != nullptr)
        {
            window->Minimize();
        }

        x -= button + (8.0f * scale);

        if (DrawCaptionButton("##theme", CaptionIcon::Theme, x))
        {
            dark_theme = !dark_theme;

            if (window != nullptr)
            {
                window->SetTheme(dark_theme);
            }
        }

        ImGui::SetItemTooltip("%s", dark_theme ? "Switch to the light theme"
                                               : "Switch to the dark theme");

        /* The strip left of the buttons drags the window through the OS. It is
           reported every frame because the buttons move with the width. */
        if (window != nullptr)
        {
            window->SetCaptionDrag(static_cast<int>(caption),
                                   static_cast<int>(x - (8.0f * scale)));
        }
    }

    bool Ui::DrawCaptionButton(const char* id, CaptionIcon icon, float x)
    {
        ImGui::SetCursorPos(ImVec2(x, 0.0f));

        const float  scale  = Scale();
        const ImVec2 size   = ImVec2(kCaptionButton * scale, (kCaptionHeight * scale) - 1.0f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();

        const bool pressed = ImGui::InvisibleButton(id, size);
        const bool hovered = ImGui::IsItemHovered();

        ImDrawList* draw = ImGui::GetWindowDrawList();

        if (hovered)
        {
            /* Closing is the one irreversible button up here, so it is the one
               that announces itself when the pointer is on it. */
            const ImU32 fill = (icon == CaptionIcon::Close)
                                   ? Palette::Tint(Accent::Mandatory, dark_theme, 0.9f)
                                   : ImGui::GetColorU32(ImGuiCol_ButtonHovered);

            draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), fill);
        }

        const ImU32 ink = (hovered && icon == CaptionIcon::Close)
                              ? IM_COL32(255, 255, 255, 255)
                              : ImGui::GetColorU32(ImGuiCol_Text);

        const ImVec2 centre = ImVec2(origin.x + size.x * 0.5f, origin.y + size.y * 0.5f);
        const float  half   = 5.0f * scale;
        const float  stroke = 1.4f * scale;
        const float  offset = 2.0f * scale;

        switch (icon)
        {
        case CaptionIcon::Theme:
            draw->AddCircle(centre, half + scale, ink, 20, stroke);
            draw->PathArcTo(centre, half + scale, -1.5708f, 1.5708f, 16);
            draw->PathFillConvex(ink);
            break;

        case CaptionIcon::Minimize:
            draw->AddLine(ImVec2(centre.x - half, centre.y), ImVec2(centre.x + half, centre.y),
                          ink, stroke);
            break;

        case CaptionIcon::Maximize:
            draw->AddRect(ImVec2(centre.x - half, centre.y - half),
                          ImVec2(centre.x + half, centre.y + half), ink, 0.0f, 0, stroke);
            break;

        case CaptionIcon::Restore:
            draw->AddRect(ImVec2(centre.x - half, centre.y - half + offset),
                          ImVec2(centre.x + half - offset, centre.y + half), ink, 0.0f, 0,
                          stroke);
            draw->AddRect(ImVec2(centre.x - half + offset, centre.y - half),
                          ImVec2(centre.x + half, centre.y + half - offset), ink, 0.0f, 0,
                          stroke);
            break;

        case CaptionIcon::Close:
            draw->AddLine(ImVec2(centre.x - half, centre.y - half),
                          ImVec2(centre.x + half, centre.y + half), ink, stroke);
            draw->AddLine(ImVec2(centre.x - half, centre.y + half),
                          ImVec2(centre.x + half, centre.y - half), ink, stroke);
            break;
        }

        return pressed;
    }
} // namespace envy_ast::ui
