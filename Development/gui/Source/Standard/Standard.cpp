/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Standard.cpp
* Description: Drawing the standard-and-plan window.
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

#include "Standard.hpp"
#include <Palette.hpp>
#include <Platform.hpp>

#include <imgui.h>

#include <algorithm>
#include <cstdio>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Width of the window, in pixels. */
        constexpr float kWidth = 880.0f;

        /** @brief Height of the window, in pixels. */
        constexpr float kHeight = 640.0f;

        /** @brief Width of the standards column, in pixels. */
        constexpr float kStandardsWidth = 376.0f;

        /** @brief Room kept between the window's edges and the dialog's, in pixels. */
        constexpr float kMargin = 60.0f;

        /** @brief Inset of a row from its column's edge, in pixels. */
        constexpr float kRowPad = 20.0f;

        /** @brief Room the round mark takes before a row's text, in pixels. */
        constexpr float kMarkLead = 26.0f;

        /*
         *   The standards the product knows about, and what it can say of each.
         *
         *   Only MISRA is carried, and the other one is named because a reader
         *   asking about it should find the answer here. They are product
         *   facts — what envy-ast checks — rather than anything read out of a
         *   catalog, and they are the same facts `Docs/Rules/`
         *   records.
         */
        struct Known
        {
            const char* name;
            const char* note;
            bool        carried;
        };

        const Known standards[] = { { "MISRA", "", true },
                                    { "CERT C / CERT C++",
                                      "A separate rule set, not a MISRA edition.", false } };

        /*
         *   The editions of MISRA this installation carries.
         *
         *   Stated, never ticked. The counts are the ones this product's own
         *   documentation carries and are what a qualification conversation
         *   quotes; they are not read out of a catalog, because this window reads no
         *   catalog.
         */
        struct Edition
        {
            const char* name;
            const char* covered;
        };

        const Edition editions[] = { { "MISRA C:2025", "212 guidelines · 202 detected" },
                                     { "MISRA C++:2023", "179 guidelines · 173 detected" } };

        /**
         * @brief Draw a tick, in line segments.
         *
         * Drawn rather than typed, for the reason the caption buttons are: the
         * glyph is not in an interface font, and a font that lacks one renders
         * something else — measured here as a lozenge where the tick should
         * have been.
         *
         * @param ink Packed colour.
         */
        void tick(unsigned int ink)
        {
            const float  side = 13.0f;
            const ImVec2 at   = ImGui::GetCursorScreenPos();

            ImGui::Dummy(ImVec2(side, side));

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddLine(ImVec2(at.x + 2.0f, at.y + (side * 0.55f)),
                          ImVec2(at.x + (side * 0.42f), at.y + side - 3.0f), ink, 1.8f);
            draw->AddLine(ImVec2(at.x + (side * 0.42f), at.y + side - 3.0f),
                          ImVec2(at.x + side - 1.0f, at.y + 3.0f), ink, 1.8f);
        }

        /**
         * @brief Draw a line of text in one of the semantic colours.
         * @param colour Packed colour.
         * @param text   What to draw.
         */
        void accented(unsigned int colour, const char* text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, colour);
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
        }

        /**
         * @brief What a plan holds, in one line.
         * @param choice The plan.
         * @param into   Where to put the sentence.
         * @param room   How much of `into` there is.
         */
        void describe(const PlanChoice& choice, char* into, size_t room)
        {
            if (!choice.exists)
            {
                std::snprintf(into, room,
                              "Not written yet: the run is judged against the standard as "
                              "written until a decision recorded on the project page creates "
                              "it here.");

                return;
            }

            if (!choice.readable)
            {
                std::snprintf(into, room, "This file could not be read.");

                return;
            }

            if ((choice.recategorized == 0U) && (choice.deviations == 0U))
            {
                std::snprintf(into, room,
                              "The standard as written: nothing re-categorized, nothing "
                              "disapplied, no deviation recorded.");

                return;
            }

            std::snprintf(into, room,
                          "%u guideline(s) re-categorized, %u of them withdrawn; %u deviation "
                          "record(s), %u approved.",
                          static_cast<unsigned>(choice.recategorized),
                          static_cast<unsigned>(choice.disapplied),
                          static_cast<unsigned>(choice.deviations),
                          static_cast<unsigned>(choice.approved));
        }

        /**
         * @brief A small tinted label after the text just drawn, on that text's baseline.
         *
         * Drawn onto the draw list and claimed with a Dummy as tall as the line
         * it follows, so it never makes its row taller than the name beside it.
         *
         * @param host     The window, for its fonts; may be null.
         * @param dark     Whether the dark theme is active.
         * @param text     What it says.
         * @param baseline The ascent of the text it follows, in its own face.
         * @param line     The height of the line it follows.
         */
        void tag(Window* host, bool dark, const char* text, float baseline, float line)
        {
            const float pad_x = 7.0f;
            const float pad_y = 1.0f;

            ImGui::SameLine(0.0f, 10.0f);

            const ImVec2 at = ImGui::GetCursorScreenPos();

            if (host != nullptr)
            {
                ImGui::PushFont(host->FontBody(), 11.0f * Window::kUiEm);
            }

            const ImVec2 size   = ImGui::CalcTextSize(text);
            const float  ascent = ImGui::GetFontBaked()->Ascent;
            const ImVec2 letters(at.x + pad_x, at.y + baseline - ascent);

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(ImVec2(letters.x - pad_x, letters.y - pad_y),
                                ImVec2(letters.x + size.x + pad_x, letters.y + size.y + pad_y),
                                Palette::Tint(Accent::Idle, dark, 0.18f), 4.0f);
            draw->AddText(letters, Palette::Color(Accent::Idle, dark), text);

            if (host != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(size.x + (pad_x * 2.0f), line));
        }
    } // namespace

    float Standard::Wanted() const
    {
        if (!open || (natural <= 0.0f))
        {
            return 0.0f;
        }

        return natural + kMargin;
    }

    const char* Standard::Editions()
    {
        static const std::string line =
            std::string(editions[0].name) + " · " + std::string(editions[1].name);

        return line.c_str();
    }

    void Standard::Open(const std::filesystem::path& analyser_dir,
                        const std::string&           project_root)
    {
        open    = true;
        pending = chosen;

        Retarget(analyser_dir, project_root);
    }

    void Standard::Retarget(const std::filesystem::path& analyser_dir,
                            const std::string&           project_root)
    {
        shipped = Plan::ShippedDirectory(analyser_dir);
        plans   = Plan::Offered(analyser_dir, project_root);
        found   = !shipped.empty();
    }

    void Standard::DrawMark(bool dark, bool on, bool reachable)
    {
        const float  side = 15.0f;
        const ImVec2 at   = ImGui::GetCursorScreenPos();

        ImGui::Dummy(ImVec2(side, side));

        ImDrawList*  draw   = ImGui::GetWindowDrawList();
        const ImVec2 middle = ImVec2(at.x + (side * 0.5f), at.y + (side * 0.5f));

        const unsigned int ink = on          ? Palette::Color(Accent::Advisory, dark)
                                 : reachable ? Palette::Color(Accent::Idle, dark)
                                             : Palette::Color(Accent::Line, dark);

        draw->AddCircle(middle, side * 0.45f, ink, 0, 1.5f);

        if (on)
        {
            draw->AddCircleFilled(middle, side * 0.22f, ink);
        }
    }

    void Standard::DrawStep(bool dark, Window* host, const char* number, const char* title,
                            const char* note)
    {
        /* The digit and its heading are two faces at two sizes, and Dear ImGui
           puts both at the line's top — which sat the digit above the heading's
           baseline. The difference of the two ascents, asked of each face, puts
           the digit on it. Drawn onto the draw list at that offset and claimed at
           the line's top, so the line itself does not move and the heading after
           it stays where it was. */
        float lift = 0.0f;

        if (host != nullptr)
        {
            ImGui::PushFont(host->FontBody(), Window::kSmallSize);

            const float words = ImGui::GetFontBaked()->Ascent;

            ImGui::PopFont();
            ImGui::PushFont(host->FontMono(), Window::kMonoSize);

            lift = words - ImGui::GetFontBaked()->Ascent;
        }

        if (lift < 0.0f)
        {
            lift = 0.0f;
        }

        {
            const ImVec2 at   = ImGui::GetCursorScreenPos();
            const ImVec2 size = ImGui::CalcTextSize(number);

            ImGui::GetWindowDrawList()->AddText(ImVec2(at.x, at.y + lift),
                                                Palette::Color(Accent::Advisory, dark), number);
            ImGui::Dummy(size);
        }

        if (host != nullptr)
        {
            ImGui::PopFont();
            ImGui::PushFont(host->FontBody(), Window::kSmallSize);
        }

        ImGui::SameLine(0.0f, 9.0f);
        ImGui::TextDisabled("%s", title);

        if (note != nullptr)
        {
            ImGui::SameLine(0.0f, 9.0f);
            ImGui::TextDisabled("%s", note);
        }

        if (host != nullptr)
        {
            ImGui::PopFont();
        }
    }

    void Standard::DrawFootnote(bool dark, Window* host, float width, const char* text)
    {
        /* The column's own left edge, before the indent that follows. The
           footnote is inset by the same kRowPad every row above it is, and it was
           not: it sat flush against the column's edge while everything it
           belongs under started twenty pixels in, which reads as a paragraph
           that has come loose from its column. */
        const float origin = ImGui::GetCursorPosX();

        ImGui::Dummy(ImVec2(width, 6.0f));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(width, 6.0f));

        if (host != nullptr)
        {
            ImGui::PushFont(host->FontBody(), Window::kSmallSize);
        }

        ImGui::Indent(kRowPad);

        /* Wrapped at the column's right inset, computed from the edge taken
           above rather than from the cursor, which the indent has already
           moved. */
        ImGui::PushTextWrapPos(origin + width - kRowPad);
        ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Idle, dark));
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();

        ImGui::Unindent(kRowPad);

        if (host != nullptr)
        {
            ImGui::PopFont();
        }
    }

    void Standard::DrawStandards(bool dark, Window* host, float width)
    {
        ImGui::Indent(kRowPad);
        DrawStep(dark, host, "1", "STANDARD", nullptr);
        ImGui::Unindent(kRowPad);

        ImGui::Dummy(ImVec2(width, 6.0f));

        for (const Known& entry : standards)
        {
            ImGui::Indent(kRowPad);

            DrawMark(dark, entry.carried, entry.carried);
            ImGui::SameLine(0.0f, 11.0f);

            ImGui::BeginGroup();

            if (entry.carried)
            {
                ImGui::TextUnformatted(entry.name);
            }
            else
            {
                ImGui::TextDisabled("%s", entry.name);
                ImGui::SameLine(0.0f, 8.0f);
                accented(Palette::Color(Accent::Idle, dark), "not carried");
            }

            if (host != nullptr)
            {
                ImGui::PushFont(host->FontBody(), Window::kSmallSize);
            }

            if (entry.note[0] != '\0')
            {
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - kRowPad - kMarkLead);
                ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Idle, dark));
                ImGui::TextWrapped("%s", entry.note);
                ImGui::PopStyleColor();
                ImGui::PopTextWrapPos();
            }

            /* The editions, under the standard that has them. A statement of
               what this installation carries and not a set of switches: which
               catalogs load is what is installed, and one plan spans both of
               them. */
            if (entry.carried)
            {
                ImGui::Dummy(ImVec2(1.0f, 6.0f));
                ImGui::TextDisabled("IN THIS INSTALLATION");

                for (const Edition& edition : editions)
                {
                    tick(Palette::Color(Accent::Ok, dark));
                    ImGui::SameLine(0.0f, 8.0f);

                    ImGui::BeginGroup();
                    ImGui::TextUnformatted(edition.name);
                    ImGui::TextDisabled("%s", edition.covered);
                    ImGui::EndGroup();
                }
            }

            if (host != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::EndGroup();
            ImGui::Unindent(kRowPad);

            ImGui::Dummy(ImVec2(width, 8.0f));
        }

        DrawFootnote(dark, host, width,
                     "The editions are stated, not ticked: which catalogs load is what is "
                     "installed, and a unit is judged by its own language's. An edition "
                     "is a catalog file rather than a filter — which is why an older MISRA C "
                     "would appear here as a row, and nowhere else.");
    }

    void Standard::DrawPlans(bool dark, Window* host, float width)
    {
        ImGui::Indent(kRowPad);
        DrawStep(dark, host, "2", "PLAN",
                 "written in the vocabulary of the standard beside it");
        ImGui::Unindent(kRowPad);

        ImGui::Dummy(ImVec2(width, 6.0f));

        char summary[256];
        char id[64];

        /* Said, and the list still drawn: the project's own plan is offered
           whether or not this installation's could be found. */
        if (!found)
        {
            ImGui::Indent(kRowPad);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - kRowPad);
            accented(Palette::Color(Accent::Required, dark),
                     "The plans this installation ships could not be found, so none can be "
                     "offered. The run will use the standard as written, or this project's own "
                     "plan where it has one — which is what the analyser does with no plan "
                     "named.");
            ImGui::PopTextWrapPos();
            ImGui::Unindent(kRowPad);

            ImGui::Dummy(ImVec2(width, 8.0f));
        }

        /* Where the "Built-in" label sits: on the plan name's baseline, which is
           the mono face's ascent below the row's top. Asked once, before the
           rows. */
        float name_ascent = 0.0f;
        float name_line   = 0.0f;

        if (host != nullptr)
        {
            ImGui::PushFont(host->FontMono(), Window::kMonoSize);
        }

        name_ascent = ImGui::GetFontBaked()->Ascent;
        name_line   = ImGui::GetTextLineHeight();

        if (host != nullptr)
        {
            ImGui::PopFont();
        }

        for (size_t i = 0U; i < plans.size(); ++i)
        {
            const PlanChoice& choice = plans[i];

            /* A plan is named to the analyser the way the analyser resolves it:
               a shipped one by name, the project's own by path. Passing a path
               for a shipped plan would work and would put a machine-specific
               absolute path into the command a reader copies into CI. The
               project's own before it is written is named not at all: that is
               what makes the analyser load it, and until then judge against the
               standard as written. */
            const std::string wanted = !choice.project ? choice.name
                                       : choice.exists ? Platform::ToUtf8(choice.path)
                                                       : std::string();

            /* No plan named is the project's own: it is what the analyser loads
               then, so it is the row that answers for the run. */
            const bool on =
                (pending.plan == wanted) || (choice.project && pending.plan.empty());

            std::snprintf(id, sizeof(id), "##plan%zu", i);

            ImGui::Indent(kRowPad);

            const ImVec2 at = ImGui::GetCursorScreenPos();

            DrawMark(dark, on, choice.readable);
            ImGui::SameLine(0.0f, 11.0f);

            ImGui::BeginGroup();

            if (host != nullptr)
            {
                ImGui::PushFont(host->FontMono(), Window::kMonoSize);
            }

            ImGui::TextUnformatted(choice.name.c_str());

            if (host != nullptr)
            {
                ImGui::PopFont();
            }

            /* The ones this installation ships, said as such: they are shared by
               every project on the machine and never written, where the
               project's own is the reader's. */
            if (!choice.project)
            {
                tag(host, dark, "Built-in", name_ascent, name_line);
            }

            if (host != nullptr)
            {
                ImGui::PushFont(host->FontBody(), Window::kSmallSize);
            }

            describe(choice, summary, sizeof(summary));

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - kRowPad - kMarkLead);
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Idle, dark));
            ImGui::TextWrapped("%s", summary);

            if (choice.project)
            {
                ImGui::TextWrapped("%s", "From this project's root. The analyser loads it with "
                                         "no flag at all, which is why it is the one a "
                                         "committed decision belongs in.");
            }

            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();

            if (host != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::EndGroup();

            /* The whole row is the control, claimed after its content so that
               the row's height is the content's. A readable plan only: naming
               one the analyser cannot parse would have it refuse the run over a
               choice this window presented. */
            const ImVec2 corner = ImGui::GetItemRectMax();

            ImGui::SetCursorScreenPos(at);

            if (ImGui::InvisibleButton(id, ImVec2(width - (kRowPad * 2.0f), corner.y - at.y)) &&
                choice.readable)
            {
                pending.plan  = wanted;
                pending.label = choice.name;
            }

            if (ImGui::IsItemHovered() && choice.readable)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }

            ImGui::Unindent(kRowPad);
            ImGui::Dummy(ImVec2(width, 8.0f));
        }

        DrawFootnote(
            dark, host, width,
            "A plan names guidelines the way a compliance document does — \"Rule 11.8\", "
            "\"Dir 4.3\" — and one plan spans both editions. It may raise a guideline's "
            "category or Disapply an Advisory one, and nothing else: a Required "
            "guideline can never be switched off, only deviated from.");
    }

    bool Standard::Draw(bool dark, Window* host)
    {
        if (!open)
        {
            return false;
        }

        bool accepted = false;

        ImGui::OpenPopup("What this project is judged against");

        const ImGuiViewport* viewport = ImGui::GetMainViewport();

        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x * 0.5f),
                                       viewport->WorkPos.y + (viewport->WorkSize.y * 0.5f)),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));

        /* As tall as its two columns need, measured on the frame before, so every
           row and both footnotes are on screen without a scrollbar where the
           window allows; the design's height until it has been measured once.
           No loop: the columns' widths are fixed before they are drawn, so their
           height does not depend on the dialog's. */
        const float width = std::min(kWidth, viewport->WorkSize.x - kMargin);
        const float height =
            std::min((natural > 0.0f) ? natural : kHeight, viewport->WorkSize.y - kMargin);

        ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);

        if (!ImGui::BeginPopupModal("What this project is judged against", nullptr,
                                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings))
        {
            return false;
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - 30.0f);
        ImGui::TextDisabled(
            "The standard says which guidelines exist; the plan says which category each is "
            "judged at. Both are read before any source is parsed, and together they decide "
            "what the exit code means.");
        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(1.0f, 8.0f));
        ImGui::Separator();

        /* The columns' widths are decided here, before either is drawn, and each
           is told what it has. Neither measures itself and neither reads the
           region after the other has filled it. */
        const float footer   = ImGui::GetFrameHeightWithSpacing() + 22.0f;
        const float standard = std::min(kStandardsWidth, width * 0.46f);
        const float top      = ImGui::GetCursorPosY();

        /* How far down each column's content reaches, in the column's own
           coordinates; the children are unbordered, so they have no padding. */
        float left_need  = 0.0f;
        float right_need = 0.0f;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        const bool left = ImGui::BeginChild("##standards", ImVec2(standard, -footer));

        ImGui::PopStyleColor();

        if (left)
        {
            DrawStandards(dark, host, standard);

            left_need = ImGui::GetCursorPosY();
        }

        ImGui::EndChild();

        ImGui::SameLine(0.0f, 1.0f);

        {
            /* The one rule between the columns, drawn rather than left to a
               border: a bordered child draws a rectangle on all four sides, and
               three of them would be lines against the dialog's own edges. */
            const ImVec2 edge = ImGui::GetCursorScreenPos();

            ImGui::GetWindowDrawList()->AddLine(
                edge, ImVec2(edge.x, edge.y + ImGui::GetContentRegionAvail().y - footer),
                Palette::Color(Accent::Line, dark));
        }

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        const bool right = ImGui::BeginChild("##plans", ImVec2(0.0f, -footer));

        ImGui::PopStyleColor();

        if (right)
        {
            DrawPlans(dark, host, ImGui::GetContentRegionAvail().x);

            right_need = ImGui::GetCursorPosY();
        }

        ImGui::EndChild();

        /* The height that holds the taller column whole: what is above the
           columns, the column, the footer reserved below it, and the dialog's own
           padding beneath that. */
        natural =
            top + std::max(left_need, right_need) + footer + ImGui::GetStyle().WindowPadding.y;

        ImGui::Separator();

        if (host != nullptr)
        {
            ImGui::PushFont(host->FontBody(), Window::kSmallSize);
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled(
            "A plan the standard does not permit is refused before any source is read.");

        if (host != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::SameLine();

        const float buttons = ImGui::CalcTextSize("Use").x + ImGui::CalcTextSize("Cancel").x +
                              (ImGui::GetStyle().FramePadding.x * 4.0f) +
                              ImGui::GetStyle().ItemSpacing.x;

        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                      width - buttons - ImGui::GetStyle().WindowPadding.x));

        ImGui::PushStyleColor(ImGuiCol_Button, Palette::Color(Accent::Active, dark));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Palette::Color(Accent::Active, dark));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Palette::Color(Accent::Active, dark));
        ImGui::PushStyleColor(ImGuiCol_Text, Palette::OnActive(dark));

        if (ImGui::Button("Use"))
        {
            chosen   = pending;
            open     = false;
            accepted = true;

            ImGui::CloseCurrentPopup();
        }

        ImGui::PopStyleColor(4);
        ImGui::SameLine();

        if (ImGui::Button("Cancel"))
        {
            open = false;

            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();

        return accepted;
    }
} // namespace envy_ast::ui
