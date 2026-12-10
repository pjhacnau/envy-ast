/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Results.cpp
* Description: Drawing the project page.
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

#include "Results.hpp"
#include <Palette.hpp>
#include <Platform.hpp>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cmath>

#include <cstdio>
#include <utility>

namespace envy_ast::ui
{
    namespace
    {
        /**
         * @brief Draw the gear, in line segments.
         *
         * The fallback for a machine without the system's icon font: Segoe UI
         * and Consolas carry no gear, and a font that lacks a glyph renders a
         * replacement box.
         *
         * @param draw   Draw list to append to.
         * @param centre Where the glyph is centred.
         * @param side   How big its box is.
         * @param ink    Packed colour.
         */
        void gear_glyph(ImDrawList* draw, const ImVec2& centre, float side, unsigned int ink)
        {
            const float unit = side / 16.0f;

            /* The body first, and it is the body that makes this read as a gear
               rather than as a sun: the first cut drew a small ring with long
               thin spokes far outside it, which is a star. A gear is a *thick
               rim* with short stubby teeth on it and a hole in the middle, and
               at sixteen pixels those three parts are the whole of it. */
            const float rim   = 4.6f * unit;
            const float root  = 4.2f * unit;
            const float tip   = 6.8f * unit;
            const float tooth = std::max(2.0f, 2.4f * unit);

            for (int32_t at = 0; at < 8; ++at)
            {
                const float angle = static_cast<float>(at) * 0.7853981634f;
                const float dx    = std::cos(angle);
                const float dy    = std::sin(angle);

                draw->AddLine(ImVec2(centre.x + (dx * root), centre.y + (dy * root)),
                              ImVec2(centre.x + (dx * tip), centre.y + (dy * tip)), ink, tooth);
            }

            draw->AddCircle(centre, rim, ink, 24, std::max(1.6f, 2.0f * unit));
            draw->AddCircle(centre, 1.9f * unit, ink, 16, std::max(1.2f, 1.4f * unit));
        }

        /** @brief Settings, in Segoe Fluent Icons and Segoe MDL2 Assets alike. */
        constexpr ImWchar kSettingsGlyph = 0xE713;

        /**
         * @brief Draw one glyph of the icon font, centred on a point.
         *
         * Centred on the glyph's own ink rather than on its advance box, which
         * in an icon font sits on a text baseline and would put the gear low.
         *
         * @param draw   Draw list to append to.
         * @param icon   The icon font, or null.
         * @param code   Which glyph.
         * @param centre Where its ink is centred.
         * @param size   Font size, in screen pixels.
         * @param ink    Packed colour.
         * @return false when there is no such font or glyph and nothing was drawn.
         */
        bool icon_glyph(ImDrawList* draw, ImFont* icon, ImWchar code, const ImVec2& centre,
                        float size, unsigned int ink)
        {
            if (icon == nullptr)
            {
                return false;
            }

            ImFontBaked*       baked = icon->GetFontBaked(size);
            const ImFontGlyph* glyph =
                (baked != nullptr) ? baked->FindGlyphNoFallback(code) : nullptr;

            if ((glyph == nullptr) || (glyph->X1 <= glyph->X0) || (glyph->Y1 <= glyph->Y0))
            {
                return false;
            }

            const float  scale = size / baked->Size;
            const ImVec2 pen   = ImVec2(centre.x - (((glyph->X0 + glyph->X1) * 0.5f) * scale),
                                        centre.y - (((glyph->Y0 + glyph->Y1) * 0.5f) * scale));

            char text[5] = {};

            /* Every glyph this is asked for lies in the Private Use Area, three
               bytes in UTF-8. */
            text[0] = static_cast<char>(0xE0 | ((code >> 12) & 0x0F));
            text[1] = static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            text[2] = static_cast<char>(0x80 | (code & 0x3F));

            draw->AddText(icon, size, ImVec2(std::floor(pen.x), std::floor(pen.y)), ink, text);

            return true;
        }

        /**
         * @brief A square button carrying the settings icon.
         * @param id   Unique control id.
         * @param icon The system's icon font, or null for the drawn gear.
         * @return true when it was pressed.
         */
        bool gear_button(const char* id, ImFont* icon)
        {
            const ImVec2 at   = ImGui::GetCursorScreenPos();
            const float  side = ImGui::GetFrameHeight();

            const bool pressed = ImGui::InvisibleButton(id, ImVec2(side, side));
            const bool hovered = ImGui::IsItemHovered();

            if (hovered)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(at, ImVec2(at.x + side, at.y + side),
                                ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive
                                                   : hovered ? ImGuiCol_ButtonHovered
                                                             : ImGuiCol_Button),
                                ImGui::GetStyle().FrameRounding);

            const ImVec2       centre = ImVec2(at.x + (side * 0.5f), at.y + (side * 0.5f));
            const unsigned int ink    = ImGui::GetColorU32(ImGuiCol_Text);

            if (!icon_glyph(draw, icon, kSettingsGlyph, centre, std::round(side * 0.56f), ink))
            {
                gear_glyph(draw, centre, side * 0.62f, ink);
            }

            return pressed;
        }

        /**
         * @brief How far below a line's top the middle of a figure's ink sits.
         *
         * In the current font. A line box keeps room for descenders under the
         * baseline and almost none over the capitals, so text centred by its
         * box sits low in a pill, and a dot centred on the same pill reads as
         * high beside it. Centring both on this point puts them on one line.
         *
         * @return The offset, in screen pixels.
         */
        float ink_middle()
        {
            ImFontBaked*       baked = ImGui::GetFontBaked();
            const ImFontGlyph* glyph =
                (baked != nullptr) ? baked->FindGlyphNoFallback(static_cast<ImWchar>('0'))
                                   : nullptr;

            if ((glyph == nullptr) || (glyph->Y1 <= glyph->Y0))
            {
                return ImGui::GetTextLineHeight() * 0.5f;
            }

            return ((glyph->Y0 + glyph->Y1) * 0.5f) * (ImGui::GetFontSize() / baked->Size);
        }

        /** @brief A pill's horizontal measures, in the current font and style. */
        struct ChipShape
        {
            float pad    = 0.0f; ///< Inset of the content from either end.
            float radius = 0.0f; ///< The dot's radius.
            float lead   = 0.0f; ///< Room the dot takes before the text, gap included.
        };

        /**
         * @brief The measures every pill on the page shares.
         *
         * Taken from the style, as a button's are, so a pill and the button
         * beside it carry one padding at every monitor scale.
         *
         * @param with_dot Whether the pill carries a dot.
         * @return The measures.
         */
        ChipShape chip_shape(bool with_dot)
        {
            ChipShape shape;

            shape.pad    = ImGui::GetStyle().FramePadding.x;
            shape.radius = std::max(3.0f, std::round(ImGui::GetFontSize() * 0.4f) * 0.5f);
            shape.lead =
                with_dot ? ((shape.radius * 2.0f) + std::round(shape.pad * 0.6f)) : 0.0f;

            return shape;
        }

        /**
         * @brief A text button of the bar: a frame's height, its label centred on its ink.
         *
         * Drawn rather than taken from ImGui::Button, whose label is centred on
         * its line box and so sits a pixel or two low — beside a pill centred
         * on its ink, and a gear centred on its own, that was the difference.
         *
         * @param id    Unique control id.
         * @param label What it says.
         * @param width How wide it is.
         * @return true when it was pressed.
         */
        bool bar_button(const char* id, const char* label, float width)
        {
            const ImVec2 at     = ImGui::GetCursorScreenPos();
            const float  height = ImGui::GetFrameHeight();

            const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
            const bool hovered = ImGui::IsItemHovered();

            if (hovered)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height),
                                ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive
                                                   : hovered ? ImGuiCol_ButtonHovered
                                                             : ImGuiCol_Button),
                                ImGui::GetStyle().FrameRounding);

            const float wide = ImGui::CalcTextSize(label).x;

            draw->AddText(ImVec2(std::round(at.x + ((width - wide) * 0.5f)),
                                 std::round(at.y + (height * 0.5f) - ink_middle())),
                          ImGui::GetColorU32(ImGuiCol_Text), label);

            return pressed;
        }

        /**
         * @brief The clause of the analyser's sentence that names its failures.
         *
         * Taken **verbatim** out of the sentence the analyser printed, never
         * re-assembled from a number this window read: the whole sentence does
         * not fit the bar at any usable width, and of its three clauses this is
         * the one a reader acts on — a run with parse failures has analysed less
         * than it was pointed at, and no other figure on the page says so. The
         * rest is a hover away, and all of it is in `last-run.log`.
         *
         * @param sentence The analyser's summary line.
         * @return The clause, or empty when the sentence has no such clause.
         */
        std::string failure_clause(const std::string& sentence)
        {
            const size_t at = sentence.find("parse failure");

            if (at == std::string::npos)
            {
                return std::string();
            }

            size_t begin = sentence.rfind("; ", at);

            begin = (begin == std::string::npos) ? 0U : (begin + 2U);

            size_t end = sentence.find_first_of(";.", at);

            if (end == std::string::npos)
            {
                end = sentence.size();
            }

            return sentence.substr(begin, end - begin);
        }

        /*
         *   A findings row's fixed-width text.
         *
         *   Thirteen rather than the twelve every other mono figure on this page
         *   uses, and the reason is optical rather than arithmetic: Consolas
         *   carries a smaller x-height for its em than Segoe UI does, so a mono
         *   twelve beside an interface fourteen does not read two points
         *   smaller, it reads like a footnote. The rule identifier is the thing
         *   a reader scans a thousand rows by and the location is what they copy
         *   out; neither is a footnote. (The design says 13 for the identifier
         *   and 12 for the location — the second is a deliberate point up.)
         */
        constexpr float kCellMono = 13.0f * Window::kMonoEm;

        /** @brief Width of the tree panel, in pixels, before it is clamped. */
        constexpr float kTreeWidth = 306.0f;

        /* The design narrows the tree when the detail opens -- 240 against 306
           -- and what it buys is the pane's width. The clamp below is the same
           either way, so a small window still gets a usable tree. */
        /** @brief Width of the tree panel while a finding is being read. */
        constexpr float kTreeReading = 240.0f;

        /** @brief Narrowest the tree panel may become on a small window. */
        constexpr float kTreeMinimum = 170.0f;

        /**
         * @brief Below this many heights of the body font across, the page is compact.
         *
         * About 1 160 design pixels: a maximized window zoomed past 130 %, or a
         * small one. Above it every column of the design fits; below it the
         * tree gives way while a finding is read and the rows drop the
         * guideline reference.
         */
        constexpr float kCompactEms = 62.0f;

        /**
         * @brief The least room the message of a finding is given in the table, in
         *        heights of the body font. Below it the guideline column gives way.
         */
        constexpr float kMessageEms = 24.0f;

        /** @brief Width of the narrow findings list beside the detail pane. */
        constexpr float kListWidth = 400.0f;

        /** @brief Narrowest that list may become on a small window. */
        constexpr float kListMinimum = 250.0f;

        /** @brief Height of one row of it, in pixels: two lines and air. */
        constexpr float kFindingRow = 52.0f;

        /** @brief Height of the strip naming the scope over that list. */
        constexpr float kListHead = 32.0f;

        /** @brief Inset of a row of it from the list's edges. */
        constexpr float kListPad = 16.0f;

        /* The key's own content is about 54 px; the rest of this is the gap
           below it. Measured on a capture rather than guessed: 58 left four
           pixels between the last line and the frame, which reads as clipped. */
        /** @brief Height of the colour key under the tree, in pixels. */
        constexpr float kKeyHeight = 66.0f;

        /** @brief Indentation of one tree level, in design pixels. */
        constexpr float kIndent = 16.0f;

        /** @brief Room a folder's disclosure chevron takes, in design pixels. */
        constexpr float kChevron = 14.0f;

        /** @brief Side of the folder or file icon, in design pixels. */
        constexpr float kIconSide = 16.0f;

        /** @brief Gap between the icon and the name, in design pixels. */
        constexpr float kIconGap = 6.0f;

        /**
         * @brief Height of one tree row: a line and half a line of air.
         *
         * In the body font, so it follows the monitor's scale as the text in it
         * does. The rows meet with no gap between them, as a file explorer's
         * do, so that the indentation guides run through.
         */
        float tree_row_height()
        {
            return std::round(ImGui::GetTextLineHeight() * 1.5f);
        }

        /**
         * @brief One colour moved part of the way toward another.
         * @param from   Packed colour.
         * @param to     Packed colour.
         * @param amount 0 for `from`, 1 for `to`.
         * @return Packed colour.
         */
        unsigned int blended(unsigned int from, unsigned int to, float amount)
        {
            const ImVec4 a = ImGui::ColorConvertU32ToFloat4(from);
            const ImVec4 b = ImGui::ColorConvertU32ToFloat4(to);

            return ImGui::ColorConvertFloat4ToU32(
                ImVec4(a.x + ((b.x - a.x) * amount), a.y + ((b.y - a.y) * amount),
                       a.z + ((b.z - a.z) * amount), a.w + ((b.w - a.w) * amount)));
        }

        /** @brief Inset of the page from the window edge, in pixels. */
        constexpr float kPageMargin = 18.0f;

        /** @brief Inset of everything inside the tree panel from its own edge. */
        constexpr float kPanelPad = 12.0f;

        /** @brief Room the category dot takes before a rule identifier, in pixels. */
        constexpr float kRuleLead = 15.0f;

        /*
         *   How much taller than its text a plate is.
         *
         *   The findings table asks every row for at least this much more than
         *   a line, so that a row carrying a plate and a row without are the
         *   same height. Left to the content, the table breathes wherever a
         *   deviation happens to be, which reads as a defect rather than as a
         *   distinction.
         */
        constexpr float kPlateRise = 10.0f;

        /**
         * @brief A byte count as a reader expects to see one.
         *
         * A unit conversion of a figure the analyser produced, not a new
         * figure: 61 017 bytes and 59.6 kB are the same measurement.
         *
         * @param bytes The count.
         * @return "612 B", "59.6 kB" or "1.2 MB".
         */
        std::string size_text(uint64_t bytes)
        {
            char text[32];

            if (bytes < 1024U)
            {
                std::snprintf(text, sizeof(text), "%llu B",
                              static_cast<unsigned long long>(bytes));
            }
            else if (bytes < (1024U * 1024U))
            {
                std::snprintf(text, sizeof(text), "%.1f kB",
                              static_cast<double>(bytes) / 1024.0);
            }
            else
            {
                std::snprintf(text, sizeof(text), "%.1f MB",
                              static_cast<double>(bytes) / (1024.0 * 1024.0));
            }

            return std::string(text);
        }

        /**
         * @brief Cut a line to a width and end it with an ellipsis.
         *
         * One pass through the font's own measurer, which stops at the first
         * glyph that does not fit and says where — so the cut lands on a glyph
         * boundary and never inside a multi-byte character. A cell that simply
         * clips its text hides the fact that there is more; three dots say so.
         *
         * @param text  The line, UTF-8.
         * @param width How much room it has.
         * @return The line, or as much of it as fits followed by an ellipsis.
         */
        std::string fitted(const std::string& text, float width)
        {
            if (ImGui::CalcTextSize(text.c_str()).x <= width)
            {
                return text;
            }

            static const char* const kEllipsis = "…";

            const float room = width - ImGui::CalcTextSize(kEllipsis).x;

            if (room <= 0.0f)
            {
                return std::string(kEllipsis);
            }

            const char* stop = nullptr;

            ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), room, 0.0f, text.c_str(),
                                            text.c_str() + text.size(), &stop);

            std::string head(text.c_str(), stop);

            while (!head.empty() && (head.back() == ' '))
            {
                head.pop_back();
            }

            return head + kEllipsis;
        }

        /**
         * @brief Which accent a category is drawn in.
         * @param category The category.
         * @return The accent.
         */
        Accent accent_for(Category category)
        {
            switch (category)
            {
            case Category::Mandatory:
                return Accent::Mandatory;

            case Category::Required:
                return Accent::Required;

            case Category::Advisory:
                return Accent::Advisory;

            case Category::Disapplied:
            case Category::Unknown:
            default:
                return Accent::Idle;
            }
        }

        /**
         * @brief Group a number so that a six-figure count can be read.
         * @param value The number.
         * @return The number with thin gaps, e.g. "146 797".
         */
        std::string grouped(uint64_t value)
        {
            std::string digits = std::to_string(value);
            std::string answer;

            const size_t first = digits.size() % 3U;

            for (size_t i = 0U; i < digits.size(); ++i)
            {
                if ((i > 0U) && ((i % 3U) == first))
                {
                    answer.push_back(' ');
                }

                answer.push_back(digits[i]);
            }

            return answer;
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
         * @brief The last components of a path, for a line under the project name.
         * @param path  A forward-slashed path.
         * @param count How many components to keep.
         * @return The tail, or the whole path when it is shorter.
         */
        std::string tail_of(const std::string& path, size_t count)
        {
            size_t cut  = path.size();
            size_t kept = 0U;

            while ((cut > 0U) && (kept < count))
            {
                const size_t slash = path.find_last_of('/', cut - 1U);

                if (slash == std::string::npos)
                {
                    return path;
                }

                cut = slash;
                ++kept;
            }

            if (cut == 0U)
            {
                return path;
            }

            return path.substr(cut + 1U);
        }
    } // namespace

    void Results::AttachWindow(Window* host)
    {
        window = host;

        detail.AttachWindow(host);
        settings.AttachWindow(host);
        editor.AttachWindow(host);
    }

    void Results::DrawNodeIcon(ImDrawList* draw, const ImVec2& centre, float side,
                               bool directory, bool open, bool dark)
    {
        const float unit = side / 16.0f;
        const float cx   = std::round(centre.x);
        const float cy   = std::round(centre.y);

        if (directory)
        {
            /* A folder in two tones, as the system's explorer draws one: the
               back with its tab, and a lighter front over it. Open, the front
               tips forward, which with the chevron beside it says the state
               twice — the second time in the shape a reader already knows. */
            const unsigned int back  = Palette::Tint(Accent::Idle, dark, dark ? 0.55f : 0.45f);
            const unsigned int front = Palette::Tint(Accent::Idle, dark, dark ? 0.95f : 0.80f);

            const float left  = cx - (7.0f * unit);
            const float right = cx + (7.0f * unit);
            const float top   = cy - (5.5f * unit);
            const float base  = cy + (5.5f * unit);

            draw->AddRectFilled(ImVec2(left, top),
                                ImVec2(left + (6.0f * unit), top + (3.0f * unit)), back,
                                1.2f * unit, ImDrawFlags_RoundCornersTop);
            draw->AddRectFilled(ImVec2(left, top + (2.0f * unit)), ImVec2(right, base), back,
                                1.5f * unit);

            if (!open)
            {
                draw->AddRectFilled(ImVec2(left, top + (4.0f * unit)), ImVec2(right, base),
                                    front, 1.5f * unit);

                return;
            }

            draw->AddQuadFilled(ImVec2(left + (2.5f * unit), top + (5.0f * unit)),
                                ImVec2(right + (1.5f * unit), top + (5.0f * unit)),
                                ImVec2(right - (1.0f * unit), base), ImVec2(left, base), front);

            return;
        }

        /* A sheet with its corner turned down, and two lines of writing on it. */
        const unsigned int line  = Palette::Color(Accent::Idle, dark);
        const unsigned int paper = Palette::Tint(Accent::Idle, dark, dark ? 0.16f : 0.10f);
        const unsigned int ink   = Palette::Tint(Accent::Idle, dark, 0.75f);

        const float left   = cx - (5.5f * unit);
        const float right  = cx + (5.5f * unit);
        const float top    = cy - (7.0f * unit);
        const float base   = cy + (7.0f * unit);
        const float fold   = 4.0f * unit;
        const float stroke = std::max(1.0f, 1.2f * unit);

        const ImVec2 outline[5] = { ImVec2(left, top), ImVec2(right - fold, top),
                                    ImVec2(right, top + fold), ImVec2(right, base),
                                    ImVec2(left, base) };

        draw->AddConvexPolyFilled(outline, 5, paper);
        draw->AddPolyline(outline, 5, line, ImDrawFlags_Closed, stroke);
        draw->AddLine(ImVec2(right - fold, top), ImVec2(right - fold, top + fold), line,
                      stroke);
        draw->AddLine(ImVec2(right - fold, top + fold), ImVec2(right, top + fold), line,
                      stroke);

        draw->AddLine(ImVec2(left + (2.5f * unit), cy + (1.0f * unit)),
                      ImVec2(right - (2.5f * unit), cy + (1.0f * unit)), ink, stroke);
        draw->AddLine(ImVec2(left + (2.5f * unit), cy + (3.5f * unit)),
                      ImVec2(right - (4.0f * unit), cy + (3.5f * unit)), ink, stroke);
    }

    void Results::Clear()
    {
        report.Clear();
        tree.Clear();
        detail.Clear();
        settings.Clear();
        editor.Clear();

        records.clear();
        judged.clear();

        stale = false;

        /* Back to the findings, or a new project would open on the settings of
           the one before it. */
        page = Page::Findings;

        root.clear();
        name.clear();
        relative.clear();
        command.clear();
        summary.clear();
        scoped.clear();

        exit_code      = -1;
        back           = false;
        judge          = false;
        rerun          = false;
        evidence       = false;
        scoped_for     = Tree::kNoNode;
        scoped_mask    = 0xFFFFFFFFU;
        scoped_total   = 0U;
        show_mandatory = true;
        show_required  = true;
        show_advisory  = true;
        show_deviated  = true;

        filter.clear();
        scoped_filter.clear();
        mandatory = 0U;
        required  = 0U;
        advisory  = 0U;
        deviated  = 0U;
        covered   = 0U;
    }

    bool Results::TakeBackRequest()
    {
        return std::exchange(back, false);
    }

    bool Results::TakeRerunRequest()
    {
        return std::exchange(rerun, false);
    }

    bool Results::TakeJudgeRequest()
    {
        return std::exchange(judge, false);
    }

    bool Results::TakeEvidenceRequest()
    {
        return std::exchange(evidence, false);
    }

    std::string Results::SummaryLine(const std::string& text)
    {
        /* The analyser's own sentence, taken whole. It is not parsed into
           numbers and re-assembled: a count this window printed would be a
           count this window is answerable for, and it is answerable for none. */
        static constexpr const char* kOpening = "Analysed ";

        const size_t at = text.find(kOpening);

        if (at == std::string::npos)
        {
            return std::string();
        }

        size_t end = text.find('\n', at);

        if (end == std::string::npos)
        {
            end = text.size();
        }

        std::string line = text.substr(at, end - at);

        while (!line.empty() && ((line.back() == '\r') || (line.back() == ' ')))
        {
            line.pop_back();
        }

        return line;
    }

    bool Results::Open(const std::filesystem::path& report_dir, const std::string& project_root,
                       const std::string& records_dir, const std::string& ran, int32_t code,
                       const std::string& analyser_text, const Configuration& configuration)
    {
        Clear();

        root      = project_root;
        command   = ran;
        exit_code = code;
        summary   = SummaryLine(analyser_text);

        /* Given the run's own record of what it was told, rather than left to
           read it back off the command line above: that string is already
           quoted, and a page that parsed it would be a second opinion about
           something this process built. */
        settings.Show(configuration, ran);
        records = records_dir;

        for (char& letter : root)
        {
            if (letter == '\\')
            {
                letter = '/';
            }
        }

        while ((root.size() > 1U) && (root.back() == '/'))
        {
            root.pop_back();
        }

        if (!report.Load(report_dir))
        {
            return false;
        }

        /* After the report is loaded, and given what the run was TOLD rather
           than what the report calls its plan. Both halves were wrong: the
           report is cleared at the top of this function, so its plan line was
           always empty here, and that line is a label — "embedded (extends x)"
           — rather than anything that resolves to a file. The consequence was
           silent: a plan this window created recorded no `extends` at all. */
        /* Only a shipped plan's name is worth carrying: it is what a plan
           created here writes into `extends`, and that has to resolve on a
           machine that has never seen this working copy. */
        judged = Plan::NamesPath(configuration.plan) ? std::string() : configuration.plan;

        editor.Open(records_dir, configuration.plan);
        detail.Extending(judged);

        tree.Build(root, report);

        /* The tree re-roots itself on what the run covered when the folder the
           reader pointed at holds none of it, so the bar is named from where the
           tree ended up rather than from where it was asked to start. Naming the
           other one would put a heading over a page that is not about it. */
        root = tree.RootPath();

        name     = tail_of(root, 1U);
        relative = tail_of(root, 2U);

        /* The detail pane reads the project's deviation records here rather than
           when a finding is first clicked: a reviewer who has recorded one
           before should see so on the first finding they open, not on the
           second.

           **It is given the directory the ANALYSER looks in, not `root`.** They
           are not the same and the difference is not cosmetic: `root` has just
           been replaced by where the tree ended up, while `records_dir` is the
           root the run was started in (`Analysis::ProjectRoot`) — for a dropped
           `compile_commands.json` the root offered at intake and perhaps changed
           there, which the tree need not agree with. A record written anywhere
           else is a record the analyser never reads — the panel would say "it
           takes effect on the next run" and no run would ever take it. */
        detail.Open(records_dir);

        Rescope();

        return true;
    }

    void Results::Rescope()
    {
        const uint32_t node = tree.Selected();

        if ((node == scoped_for) && (filter == scoped_filter) && (FilterMask() == scoped_mask))
        {
            return;
        }

        scoped_for    = node;
        scoped_filter = filter;
        scoped_mask   = FilterMask();

        std::string needle = filter;

        for (char& letter : needle)
        {
            letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
        }

        scoped.clear();

        mandatory    = 0U;
        required     = 0U;
        advisory     = 0U;
        deviated     = 0U;
        covered      = 0U;
        scoped_total = 0U;

        if (node == Tree::kNoNode)
        {
            return;
        }

        const std::vector<Finding>&  all   = report.Findings();
        const std::vector<uint32_t>& filed = tree.FindingNodes();

        /* With every category switched off and Deviated on, the list is the
           findings a record covers, whatever their category. Read the other
           way — a category switch hiding them all — the one chip still lit
           listed nothing, which is not what a reader who leaves only it lit is
           asking for (the user's finding, 2026-11-29). With any category on,
           the switches mean what they always did. */
        const bool by_category = show_mandatory || show_required || show_advisory;

        for (size_t i = 0U; i < all.size(); ++i)
        {
            if ((i >= filed.size()) || !tree.IsWithin(filed[i], node))
            {
                continue;
            }

            /* Counted before the filter is applied: the chips say what is in the
               scope, and a filter that could change them would let a reader make
               a project look compliant by typing. */
            switch (all[i].category)
            {
            case Category::Mandatory:
                ++mandatory;
                break;

            case Category::Required:
                ++required;
                break;

            case Category::Advisory:
                ++advisory;
                break;

            default:
                break;
            }

            /* Approved, and not merely recorded. A proposal excuses nothing —
               the analyser counted the finding against the plan exactly as if
               there were no record — so counting one here would put a number
               under the word "approved" that is not the number of approvals. */
            if (all[i].covered == Coverage::Approved)
            {
                ++deviated;
            }

            /* And every record, approved or not, because that is what the switch
               beside it hides: a reviewer has already read this finding once
               either way. */
            if (all[i].covered != Coverage::None)
            {
                ++covered;
            }

            ++scoped_total;

            /* A finding a record covers is listed like any other unless the
               reader switches it off. **Off is never the default**: an
               unapproved record excuses nothing and the finding it names still
               fails the build, so hiding them by default would hide live
               failures — and a reader must never be able to make a project look
               compliant by shortening a list. */
            if (!show_deviated && (all[i].covered != Coverage::None))
            {
                continue;
            }

            if (by_category ? !Shown(all[i].category) : (all[i].covered == Coverage::None))
            {
                continue;
            }

            if (!needle.empty() && !Matches(all[i], needle))
            {
                continue;
            }

            scoped.push_back(static_cast<uint32_t>(i));
        }
    }

    bool Results::Matches(const Finding& finding, const std::string& lowered) const
    {
        const Guideline* guideline = report.GuidelineFor(finding);

        const auto holds = [&lowered](const std::string& haystack)
        {
            return std::search(haystack.begin(), haystack.end(), lowered.begin(), lowered.end(),
                               [](char left, char right)
                               {
                                   return std::tolower(static_cast<unsigned char>(left)) ==
                                          static_cast<unsigned char>(right);
                               }) != haystack.end();
        };

        if (holds(finding.rule_id) || holds(finding.message) || holds(finding.path))
        {
            return true;
        }

        return (guideline != nullptr) && holds(guideline->reference);
    }

    float Results::ColumnWidth(float region) const
    {
        if (page != Page::Findings)
        {
            return Settings::NavWidth(region);
        }

        /* Compact, a finding is read without the tree: the list beside it
           already says which scope it is, and the column the tree took is the
           one the pane needs. The bar's divider then stands at the list's edge. */
        if (compact && detail.Active())
        {
            return ListWidth(region);
        }

        /* The design narrows the tree when the detail opens, and when the page is
           short of room. The clamp is the same either way, so a small window
           still gets a usable tree. */
        float width = (detail.Active() || compact) ? kTreeReading : kTreeWidth;

        if ((region * 0.42f) < width)
        {
            width = region * 0.42f;
        }

        return (width < kTreeMinimum) ? kTreeMinimum : width;
    }

    float Results::ListWidth(float region) const
    {
        float list = kListWidth;

        if ((region * 0.34f) < list)
        {
            list = region * 0.34f;
        }

        return (list < kListMinimum) ? kListMinimum : list;
    }

    void Results::Draw(float dt, bool dark)
    {
        (void)dt;

        if (!report.Loaded())
        {
            ImGui::Dummy(ImVec2(0.0f, 12.0f));
            accented(Palette::Color(Accent::Required, dark), report.Problem().empty()
                                                                 ? "No run has been read."
                                                                 : report.Problem().c_str());

            return;
        }

        /* How wide the page is, read before a pixel of it is drawn. Every
           width below follows from it, including the bar's own divider — which
           is why it is taken here and not after the bar, where it would answer
           about the row underneath. */
        const float region = ImGui::GetContentRegionAvail().x;

        compact = region < (ImGui::GetFontSize() * kCompactEms);

        detail.SetCompact(compact);

        /* Scoped before a pixel of the page is laid out, and the detail dropped
           here if the scope no longer holds what it was showing. Doing both
           first is what makes one frame agree with itself: the tree's width, the
           list beside it and the pane all follow from the same answer, and a
           tree click therefore changes the page on the next frame rather than
           halfway down this one. It is also what `ColumnWidth` reads, and the
           bar is drawn from that — so the scope has to be settled before the
           first thing on the page is drawn rather than merely before the tree. */
        Rescope();

        if (detail.Active() && (PlaceOf(detail.Chosen()) == 0U))
        {
            detail.Clear();
        }

        const bool  reading = detail.Active();
        const float width   = ColumnWidth(region);

        DrawProjectBar(dark, width);

        /* The three document pages are the same window with the tree replaced
           by a navigation column, so the bar above is drawn either way and only
           what sits under it changes. */
        if (page != Page::Findings)
        {
            const ImVec2 region_below = ImGui::GetContentRegionAvail();

            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);

            DrawNav(dark, width, region_below.y);

            ImGui::SameLine(0.0f, 1.0f);

            const float rest = ImGui::GetContentRegionAvail().x;

            if (page == Page::Plan)
            {
                editor.DrawPlan(dark, report, rest, region_below.y);
            }
            else if (page == Page::Reported)
            {
                editor.DrawReported(dark, report, rest, region_below.y);
            }
            else
            {
                settings.Draw(dark, rest, region_below.y);
            }

            ImGui::PopStyleVar();

            /* A move written on the plan page makes the finding panel's own copy
               of both documents stale — it holds one so that a finding can be
               argued without this page being open. Re-read rather than left to
               disagree. */
            if (editor.TakeWriteNotice())
            {
                detail.Open(records);

                stale = true;
            }

            /* Two ways in, one dialog: the settings page, where the run's
               configuration is, and the record page, whose schedule is the
               document's Schedule B. Both only ask; neither builds anything. */
            if (settings.TakeEvidenceRequest() || editor.TakeEvidenceRequest())
            {
                evidence = true;
            }

            return;
        }

        const ImVec2 avail = ImGui::GetContentRegionAvail();

        /* Square corners on both panels. The style rounds every child by ten
           pixels, which suits a card on the intake screen; here the two panels
           meet the bar and each other edge to edge, and a rounded corner shows
           a sliver of the ground behind it that reads as one region cut into
           another. */
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);

        const bool tree_shown = !(reading && compact);

        if (tree_shown)
        {
            DrawTree(dark, width, avail.y);

            /* One pixel, which is the divider the tree panel draws. The findings
               table then begins against that line rather than across a strip of
               ground — in the design the two sections meet, and the text is held
               off the edge by the table's own cell padding rather than by a gap. */
            ImGui::SameLine(0.0f, 1.0f);
        }

        if (reading)
        {
            const float list = tree_shown ? ListWidth(avail.x) : width;

            /* The footer stays, under the list and the pane, at the height the
               table's layout puts it: the six pixels that layout keeps off the
               window's edge, and the line the table leaves itself. Without it
               the reading layout had no count and no version at all — the
               user's finding, 2026-11-29. A group, so that the line under the
               two panels begins where they do and not under the tree. */
            const float footer = ImGui::GetTextLineHeightWithSpacing() + 8.0f;
            const float panels = std::max(0.0f, avail.y - 6.0f - footer);

            ImGui::BeginGroup();

            DrawFindingList(dark, list, panels);

            ImGui::SameLine(0.0f, 1.0f);

            /* The width the pane has, taken here because here is where it is
               decided — the remainder of the row after two panels of known
               width. It is handed to the pane rather than left to a zero, which
               would fill the region but tell the prose inside nothing about
               where to wrap. */
            const float rest = ImGui::GetContentRegionAvail().x;

            detail.Draw(report, PlaceOf(detail.Chosen()), static_cast<uint32_t>(scoped.size()),
                        dark, rest, panels);

            DrawFooter(dark);

            ImGui::EndGroup();

            ImGui::PopStyleVar();

            /* The panel writes into the same two documents the editor holds a
               copy of, so a record written here makes that copy stale — and the
               table under this panel is now answering for a project that has
               changed since the run. Both are said out loud rather than left to
               be noticed. */
            if (detail.TakeWriteNotice())
            {
                editor.Open(records, judged);

                stale = true;
            }

            if (detail.TakeCloseRequest())
            {
                detail.Clear();
            }

            return;
        }

        /* One fill on this page, and it is the tree. The findings side takes the
           window's ground so that the panel beside it reads as a region rather
           than as a seam between two identically coloured children. Popped the
           moment the child opens: a child reads the style at its Begin, and the
           table inside this one wants the theme's colours back. */
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        /* A few pixels short of the window's own bottom edge. The tree panel's
           fill runs to it because that fill is the section; this side has none,
           and a table row half-drawn against the frame reads as a fault. */
        const bool scope_open =
            ImGui::BeginChild("##scope", ImVec2(0.0f, avail.y - 6.0f), ImGuiChildFlags_None);

        ImGui::PopStyleColor();

        if (scope_open)
        {
            /* The bands are text and are inset; the table is a section and is
               not. Its rows reach both edges of the column, and what holds their
               contents off those edges is the cell padding. */
            ImGui::Indent(kPageMargin);

            DrawMetrics(dark);
            DrawCompliance(dark);

            ImGui::Unindent(kPageMargin);

            DrawFindings(dark);
        }

        ImGui::EndChild();
        ImGui::PopStyleVar();
    }

    void Results::DrawModal(bool dark)
    {
        detail.DrawModal(report, dark);
    }

    uint32_t Results::PlaceOf(uint32_t finding) const
    {
        for (size_t i = 0U; i < scoped.size(); ++i)
        {
            if (scoped[i] == finding)
            {
                return static_cast<uint32_t>(i + 1U);
            }
        }

        return 0U;
    }

    float Results::ChipWidth(const char* text, bool with_dot)
    {
        const ChipShape shape = chip_shape(with_dot);

        return ImGui::CalcTextSize(text).x + shape.lead + (shape.pad * 2.0f);
    }

    void Results::DrawChip(const char* text, unsigned int ink, unsigned int letters,
                           bool with_dot, bool dark, unsigned int fill, float height)
    {
        /* A plate on a findings row keeps the old five pixels over and under:
           the row asks for kPlateRise more than a line and no more, and a
           plate a frame tall would make every plated row taller than its
           neighbours. */
        const ChipShape shape = chip_shape(with_dot);
        const ImVec2    whole(ChipWidth(text, with_dot),
                              (height > 0.0f) ? height : (ImGui::GetTextLineHeight() + 10.0f));

        const ImVec2 at     = ImGui::GetCursorScreenPos();
        const float  middle = at.y + (whole.y * 0.5f);

        ImGui::Dummy(whole);

        ImDrawList* draw = ImGui::GetWindowDrawList();

        draw->AddRectFilled(at, ImVec2(at.x + whole.x, at.y + whole.y),
                            (fill != 0U) ? fill : ImGui::GetColorU32(ImGuiCol_FrameBg),
                            ImGui::GetStyle().FrameRounding);

        if (with_dot)
        {
            draw->AddCircleFilled(ImVec2(at.x + shape.pad + shape.radius, middle), shape.radius,
                                  ink);
        }

        draw->AddText(ImVec2(at.x + shape.pad + shape.lead, std::round(middle - ink_middle())),
                      letters, text);

        (void)dark;
    }

    bool Results::DrawFilterChip(const char* id, const char* text, unsigned int ink,
                                 bool active, bool dark)
    {
        /* A frame's height, the filter box's beside it, and the dot and the
           words centred on one line: the dot on the pill's middle and the
           words on their own ink rather than on their line box, which put
           them a pixel or two below the dot. */
        const ChipShape shape = chip_shape(true);
        const ImVec2    whole(ChipWidth(text, true), ImGui::GetFrameHeight());

        const ImVec2 at = ImGui::GetCursorScreenPos();

        const bool clicked = ImGui::InvisibleButton(id, whole);
        const bool hovered = ImGui::IsItemHovered();

        if (hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip(active ? "Hide these from the list" : "List these again");
        }

        ImDrawList*  draw   = ImGui::GetWindowDrawList();
        const ImVec2 corner = ImVec2(at.x + whole.x, at.y + whole.y);
        const ImVec2 middle = ImVec2(at.x + shape.pad + shape.radius, at.y + (whole.y * 0.5f));
        const float  rounding = ImGui::GetStyle().FrameRounding;

        if (active)
        {
            draw->AddRectFilled(
                at, corner,
                ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),
                rounding);
            draw->AddCircleFilled(middle, shape.radius, ink);
        }
        else
        {
            /* Switched off: an outline and a hollow dot. The count inside is
               still the scope's and still true, so nothing about it is dimmed. */
            draw->AddRect(at, corner, Palette::Color(Accent::Line, dark), rounding,
                          ImDrawFlags_None, 1.0f);
            draw->AddCircle(middle, shape.radius - 0.5f, ink, 0, 1.4f);
        }

        draw->AddText(
            ImVec2(at.x + shape.pad + shape.lead, std::round(middle.y - ink_middle())),
            ImGui::GetColorU32(ImGuiCol_Text), text);

        return clicked;
    }

    bool Results::Shown(Category category) const
    {
        switch (category)
        {
        case Category::Mandatory:
            return show_mandatory;

        case Category::Required:
            return show_required;

        case Category::Advisory:
            return show_advisory;

        default:
            break;
        }

        /* A finding whose rule the report did not describe is never hidden by a
           category switch: no chip claims it, so no chip may suppress it. */
        return true;
    }

    uint32_t Results::FilterMask() const
    {
        return (show_mandatory ? 1U : 0U) | (show_required ? 2U : 0U) |
               (show_advisory ? 4U : 0U) | (show_deviated ? 8U : 0U);
    }

    void Results::DrawProjectBar(bool dark, float column)
    {
        /* The page's own left edge, taken before the indent moves the cursor
           off it. The divider below is drawn `column` from here, which is where
           the panel underneath begins. */
        const ImVec2 origin = ImGui::GetCursorScreenPos();

        /* The bar's edges, taken before anything is placed on it. Everything
           that is right-aligned below is placed from `line_right` and a width
           that was measured first — the previous cut positioned the pills from
           the space left after the summary, read on the wrong line, and put
           them off the edge of the window. */
        ImGui::Indent(kPageMargin);

        const float line_left  = ImGui::GetCursorPosX();
        const float line_right = line_left + ImGui::GetContentRegionAvail().x - kPageMargin;

        ImGui::Dummy(ImVec2(0.0f, 4.0f));

        ImGui::BeginGroup();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontHead(), Window::kBodySize + 2.0f);
        }

        /* Both lines are cut to the column they sit in rather than allowed to
           push past it. The divider is a fixed x now — it is the panel's edge
           continued upward — so a long project path would otherwise be drawn
           straight through it. */
        const float room = column - kPageMargin - 14.0f;

        ImGui::TextUnformatted(fitted(name, room).c_str());

        if (window != nullptr)
        {
            ImGui::PopFont();
            ImGui::PushFont(window->FontMono(), Window::kSmallSize);
        }

        ImGui::TextDisabled("%s", fitted(relative, room).c_str());

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::EndGroup();

        /* A hairline between the project's name and the analyser's sentence,
           two facts from two sources kept apart — and it is drawn **at the
           panel's own edge** rather than wherever the name happened to stop.
           The caption, this bar and the panel below then share one vertical
           line; at fourteen pixels off it they read as two columns that failed
           to line up, which is what they were. */
        {
            const ImVec2 top    = ImGui::GetItemRectMin();
            const ImVec2 bottom = ImGui::GetItemRectMax();

            ImGui::GetWindowDrawList()->AddLine(ImVec2(origin.x + column, top.y + 2.0f),
                                                ImVec2(origin.x + column, bottom.y - 2.0f),
                                                Palette::Color(Accent::Line, dark));
        }

        ImGui::SameLine();

        /* Past the divider, not past the name: the two are no longer the same
           place. */
        const float sentence_left = (line_left - kPageMargin) + column + 16.0f;

        ImGui::SetCursorPosX(sentence_left);

        /* Exit 1 is a verdict and is drawn in the Required accent, never the
           Mandatory one: every reference build in this repository exits 1. */
        const bool   broken = (exit_code != 0) && (exit_code != 1);
        const Accent accent = broken             ? Accent::Mandatory
                              : (exit_code == 0) ? Accent::Ok
                                                 : Accent::Required;

        const char* verdict = "The run did not complete";
        const char* outcome = "Run incomplete";

        if (exit_code == 0)
        {
            verdict = "Satisfies the plan";
            outcome = "Run passed";
        }
        else if (exit_code == 1)
        {
            verdict = "Does not satisfy the plan";
            outcome = "Run failed";
        }

        /* The pill names the project and says how its run ended, in the
           verdict's colour; the verdict's sentence and the exit code are its
           hover. The user's decision, 2026-11-29: the sentence and the code
           were the widest thing on the bar and said one fact. The project is
           named as the bar's own heading names it: the line under that
           heading adds the folder it sits in, which is where the project is
           kept rather than what it is called. */
        char verdict_text[192];
        std::snprintf(verdict_text, sizeof(verdict_text), "%s — %s", name.c_str(), outcome);

        char verdict_full[160];
        std::snprintf(verdict_full, sizeof(verdict_full), "%s — exit %d", verdict,
                      static_cast<int>(exit_code));

        const char* plan_name = report.Plan().empty() ? "strict" : report.Plan().c_str();

        char plan[128];
        std::snprintf(plan, sizeof(plan), "MISRA C:2025 · C++:2023   %s", plan_name);

        char plan_full[128];
        std::snprintf(plan_full, sizeof(plan_full), "%s", plan);

        /* One height for the two pills, the two buttons and the gear, and one
           padding: all of it from the style, as a frame's own is, so the five
           stay one row at every monitor scale. The pills used to be five
           unscaled pixels over and under their text and the buttons the
           style's padding, which is two pixels apart at 100 % and more above. */
        const float height      = ImGui::GetFrameHeight();
        const float gap         = ImGui::GetStyle().ItemInnerSpacing.x * 2.0f;
        const float padding     = ImGui::GetStyle().FramePadding.x * 2.0f;
        const float rerun_width = ImGui::CalcTextSize("Re-analyse").x + padding;
        const float new_width   = ImGui::CalcTextSize("New project").x + padding;
        const float buttons     = rerun_width + new_width + height + (4.0f * gap);

        float cluster = ChipWidth(plan, false) + ChipWidth(verdict_text, true) + buttons;

        /* Short of room, the two pills say only what changes from run to run:
           the plan's name and how the run ended, in the verdict's own colour.
           The standards, the project and the sentence are a hover away. The
           controls are never what gives way. */
        const bool short_form = cluster > (line_right - sentence_left);

        if (short_form)
        {
            std::snprintf(plan, sizeof(plan), "%s", plan_name);
            std::snprintf(verdict_text, sizeof(verdict_text), "%s", outcome);

            cluster = ChipWidth(plan, false) + ChipWidth(verdict_text, true) + buttons;
        }

        /* **One clause of the analyser's sentence, not the sentence.** All
           three clauses have never fitted this bar at any window size it can be
           given, and the cut always fell in the middle of the third — which is
           the one that matters, because a run with parse failures analysed less
           than it was pointed at and nothing else on the page says so. The
           clause is lifted verbatim; the whole sentence is one hover away, and
           all of it is in `last-run.log`. */
        const std::string sentence =
            summary.empty() ? std::string("The analyser wrote no summary line.") : summary;

        const std::string clause = failure_clause(sentence);
        const std::string shown  = clause.empty() ? sentence : clause;

        const float space = line_right - cluster - sentence_left - 24.0f;

        /* The clause whole or not at all: "0 parse..." is a number with its
           meaning cut off. Where it does not fit, it goes to the verdict's
           hover with the rest of the sentence. The sentence, when there is no
           clause to lift, is elided as it always was. */
        std::string said;

        if (clause.empty())
        {
            said = (space > 40.0f) ? fitted(shown, space) : std::string();
        }
        else if (ImGui::CalcTextSize(clause.c_str()).x <= space)
        {
            said = clause;
        }

        const bool unsaid = said.empty() && !summary.empty();

        /* On the middle of the pills beside it, by its ink: the pills centre
           their words that way, and a line centred on its box sat a pixel low
           beside them. The cluster goes back to the row's top afterwards. */
        const float row_top = ImGui::GetCursorPosY();

        ImGui::SetCursorPosY(row_top + std::round((height * 0.5f) - ink_middle()));
        ImGui::TextDisabled("%s", said.c_str());

        if (ImGui::IsItemHovered() && !summary.empty())
        {
            ImGui::SetTooltip("%s", sentence.c_str());
        }

        /* Right-aligned, and floored at the page margin rather than at where
           the clause starts. Flooring it at the clause was what pushed the
           cluster off a narrow window: the clause now begins past the divider,
           which is further right than the project name used to end, so the
           floor moved right with it. The clause is the one of the two that can
           be dropped — it is already elided to nothing when the room runs out
           above — and the controls are not. */
        ImGui::SameLine();
        ImGui::SetCursorPos(ImVec2(std::max(line_left, line_right - cluster), row_top));

        const unsigned int ink = ImGui::GetColorU32(ImGuiCol_Text);

        /* The pill says what this run was judged against; pressing it asks for
           the window that decides what the *next* one is. The invisible button
           is placed first and the pill drawn over it, so the whole pill is the
           control and none of it moves. */
        {
            const ImVec2 at = ImGui::GetCursorScreenPos();

            if (ImGui::InvisibleButton("##judge", ImVec2(ChipWidth(plan, false), height)))
            {
                judge = true;
            }

            if (ImGui::IsItemHovered())
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

                if (short_form)
                {
                    ImGui::SetTooltip("%s\nChange the standard or the plan for the next run",
                                      plan_full);
                }
                else
                {
                    ImGui::SetTooltip("Change the standard or the plan for the next run");
                }
            }

            ImGui::SetCursorScreenPos(at);
        }

        DrawChip(plan, ink, ink, false, dark, 0U, height);
        ImGui::SameLine(0.0f, gap);

        /* The verdict keeps its colour: it is a state, and the one line on this
           page a reader looks for before anything else. */
        DrawChip(verdict_text, Palette::Color(accent, dark), Palette::Color(accent, dark), true,
                 dark, 0U, height);

        if (ImGui::IsItemHovered())
        {
            if (unsaid)
            {
                ImGui::SetTooltip("%s\n%s", verdict_full, sentence.c_str());
            }
            else
            {
                ImGui::SetTooltip("%s", verdict_full);
            }
        }

        ImGui::SameLine(0.0f, gap);

        /*
         *   Re-analyse, until a document changes under the run on screen.
         *
         *   Then it is **Run**, and it pulses. The table below it is answering
         *   for a plan the project no longer has, and nothing else on the page
         *   would say so — a reader who writes a deviation and watches the
         *   findings not move has been told, by the interface, that their
         *   record did nothing.
         *
         *   The label is reserved at the width of the longer of the two words,
         *   so the cluster does not jump when it changes. The pulse is slow and
         *   it is the Active accent rather than a category's: this is where the
         *   eye should go, and it is not a statement about compliance.
         */
        {
            const char* run_label = stale ? "Run" : "Re-analyse";

            if (stale)
            {
                const float beat =
                    0.5f + (0.5f * static_cast<float>(std::sin(ImGui::GetTime() * 2.2)));

                ImGui::PushStyleColor(ImGuiCol_Button, Palette::Tint(Accent::Active, dark,
                                                                     0.22f + (0.30f * beat)));
                ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Active, dark));
            }

            if (bar_button("##rerun", run_label, rerun_width))
            {
                rerun = true;
            }

            if (stale)
            {
                ImGui::PopStyleColor(2);

                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("A document changed since this run. The findings below "
                                      "are the old ones until it runs again.");
                }
            }
        }

        ImGui::SameLine(0.0f, gap);

        if (bar_button("##newproject", "New project", new_width))
        {
            back = true;
        }

        ImGui::SameLine(0.0f, gap);

        /* The way to the settings page, where the design puts it. A toggle
           rather than a one-way door: the page's own column offers the way
           back, and a control that does nothing the second time it is pressed
           reads as broken. */
        /* Its own id, and not the settings page's: both are submitted into the
           same parent, so one string would give a 28-pixel button and a
           full-height scrolling child the same ImGuiID — and the child's
           `EndChild` then registers the whole page under the id keyboard focus
           is sitting on. */
        if (gear_button("##settingsgear", (window != nullptr) ? window->FontIcon() : nullptr))
        {
            page = (page == Page::Settings) ? Page::Findings : Page::Settings;
        }

        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(
                "What this run was configured with, and the command for a pipeline");
        }

        ImGui::Unindent(kPageMargin);

        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::Separator();

        /* The sections meet on that rule. A separator leaves ItemSpacing below
           it like any other item, and the panel would then start a few pixels
           down the ground — the design has the bar's edge and the panel's top
           as one line. Taken from the style rather than from anything measured
           this frame. */
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
    }

    void Results::DrawTreeRow(bool dark, uint32_t node)
    {
        const TreeNode& entry = tree.Nodes()[node];

        /* The whole row is drawn onto the draw list rather than assembled from
           widgets. Laying it out with Indent and SameLine put the arrow on top
           of the name and let a five-figure count run off the edge of the panel,
           because each piece was positioned from where the previous one happened
           to end. Here every x is computed from the row's own rectangle, which
           the parent decided. */
        char id[32];
        std::snprintf(id, sizeof(id), "##node%u", static_cast<unsigned>(node));

        const bool chosen = (tree.Selected() == node);

        /* The design's measures follow the body font, as the findings table's
           do, so the row keeps its proportions at every monitor scale. */
        const float em      = ImGui::GetFontSize() / Window::kBodySize;
        const float indent  = std::round(kIndent * em);
        const float chevron = std::round(kChevron * em);
        const float icon    = std::round(kIconSide * em);

        /* The Selectable claims the row for the click and draws none of it: the
           highlight below is inset and rounded, as the system's explorer draws
           one, where Selectable's own is a slab from edge to edge. Double-click
           is let through so that it opens a folder the first click selected. */
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        const bool pressed = ImGui::Selectable(
            id, chosen, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, tree_row_height()));

        ImGui::PopStyleColor(3);

        const bool   hovered = ImGui::IsItemHovered();
        const ImVec2 lo      = ImGui::GetItemRectMin();
        const ImVec2 hi      = ImGui::GetItemRectMax();
        const float  middle  = std::round((lo.y + hi.y) * 0.5f);

        /* Where this row's own level begins: its chevron, then its icon. */
        const float level = lo.x + kPanelPad + (static_cast<float>(entry.depth) * indent);

        /* A folder opens and closes from its chevron without the scope moving,
           as in any file tree. Elsewhere on the row a click selects — which is
           what scopes the page — and a click on the folder already selected
           opens or closes it, as it always has. The second click of a
           double-click opens a folder the first one selected, and does nothing
           where the first one already toggled it. */
        const float mouse_x      = ImGui::GetIO().MousePos.x;
        const bool  over_chevron = entry.directory && hovered && (mouse_x >= (level - 2.0f)) &&
                                   (mouse_x < (level + chevron + 2.0f));

        if (pressed)
        {
            const bool second = (ImGui::GetIO().MouseClickedCount[ImGuiMouseButton_Left] == 2);

            if (over_chevron)
            {
                tree.Toggle(node);

                fresh_select = Tree::kNoNode;
            }
            else if (second)
            {
                if (fresh_select == node)
                {
                    tree.Toggle(node);
                }

                fresh_select = Tree::kNoNode;
            }
            else if (entry.directory && chosen)
            {
                tree.Toggle(node);

                fresh_select = Tree::kNoNode;
            }
            else
            {
                tree.Select(node);

                fresh_select = entry.directory ? node : Tree::kNoNode;
            }
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();

        if (chosen || hovered)
        {
            const float inset = std::round(4.0f * em);

            draw->AddRectFilled(
                ImVec2(lo.x + inset, lo.y + 1.0f), ImVec2(hi.x - inset, hi.y - 1.0f),
                ImGui::GetColorU32(hovered ? ImGuiCol_HeaderHovered : ImGuiCol_Header),
                ImGui::GetStyle().FrameRounding);
        }

        /* Indentation guides: one hairline per level above this row, under the
           chevron of the folder that level belongs to. The rows meet with no gap,
           so a folder's children read as one column hanging off it. */
        const unsigned int guide   = Palette::Color(Accent::Line, dark);
        float              guide_x = 0.0f;

        for (uint32_t above = 0U; above < entry.depth; ++above)
        {
            guide_x = std::floor(lo.x + kPanelPad + (static_cast<float>(above) * indent) +
                                 (chevron * 0.5f)) +
                      0.5f;

            draw->AddLine(ImVec2(guide_x, lo.y), ImVec2(guide_x, hi.y), guide, 1.0f);
        }

        /* The chevron: right when closed, down when open. A folder's state is
           said where every file tree says it, as well as in the folder's shape. */
        const unsigned int quiet = ImGui::GetColorU32(ImGuiCol_TextDisabled);

        if (entry.directory)
        {
            const float  half  = std::round(3.5f * em);
            const ImVec2 point = ImVec2(std::round(level + (chevron * 0.5f)), middle);

            if (entry.open)
            {
                draw->PathLineTo(ImVec2(point.x - half, point.y - (half * 0.5f)));
                draw->PathLineTo(ImVec2(point.x, point.y + (half * 0.5f)));
                draw->PathLineTo(ImVec2(point.x + half, point.y - (half * 0.5f)));
            }
            else
            {
                draw->PathLineTo(ImVec2(point.x - (half * 0.5f), point.y - half));
                draw->PathLineTo(ImVec2(point.x + (half * 0.5f), point.y));
                draw->PathLineTo(ImVec2(point.x - (half * 0.5f), point.y + half));
            }

            draw->PathStroke(over_chevron ? ImGui::GetColorU32(ImGuiCol_Text) : quiet,
                             ImDrawFlags_None, std::max(1.2f, 1.5f * em));
        }

        float x = level + chevron;

        DrawNodeIcon(draw, ImVec2(x + (icon * 0.5f), middle), icon, entry.directory,
                     entry.directory && entry.open, dark);

        x += icon + std::round(kIconGap * em);

        /* The count, or a quiet check where there is nothing to count. The count
           is in the interface face a size down and its category's colour eased
           toward the grey: it still says which category is worst, as the key
           under the panel says, without shouting it on every row. The check is
           the Ok accent at half strength — present for a reader looking for the
           clean files, and nothing to read past for one who is not. */
        const float right = hi.x - kPanelPad;
        float       taken = 0.0f;

        if (entry.findings == 0U)
        {
            const float tick = std::round(4.0f * em);
            const float at_x = right - (tick * 2.0f);

            draw->PathLineTo(ImVec2(at_x - tick, middle));
            draw->PathLineTo(ImVec2(at_x - (tick * 0.35f), middle + (tick * 0.7f)));
            draw->PathLineTo(ImVec2(at_x + tick, middle - (tick * 0.8f)));
            draw->PathStroke(Palette::Tint(Accent::Ok, dark, 0.65f), ImDrawFlags_None,
                             std::max(1.2f, 1.6f * em));

            taken = tick * 3.0f;
        }
        else
        {
            const std::string  count = grouped(entry.findings);
            const unsigned int soft =
                blended(Palette::Color(accent_for(entry.worst), dark), quiet, 0.3f);

            /* Measured in the face it is drawn in: measuring in one face and
               drawing in a wider one is how the number once ended up outside
               the panel. */
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            const float wide = ImGui::CalcTextSize(count.c_str()).x;

            draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                          ImVec2(right - wide, std::round(middle - ink_middle())), soft,
                          count.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            taken = wide;
        }

        /* The name, clipped to whatever the count left, in the text colour for
           a folder and a file alike: the icon says which is which. */
        const float limit = right - taken - 10.0f;

        if (limit > x)
        {
            draw->PushClipRect(ImVec2(x, lo.y), ImVec2(limit, hi.y), true);
            draw->AddText(ImVec2(x, std::round(middle - ink_middle())),
                          ImGui::GetColorU32(ImGuiCol_Text), entry.name.c_str());
            draw->PopClipRect();
        }
    }

    void Results::DrawNav(bool dark, float width, float height)
    {
        const ImVec2 at = ImGui::GetCursorScreenPos();

        if (ImGui::BeginChild("##nav", ImVec2(width, height), ImGuiChildFlags_None))
        {
            ImGui::Dummy(ImVec2(0.0f, 10.0f));

            DrawNavRow(dark, "Findings", Page::Findings, width);
            DrawNavRow(dark, "Reported", Page::Reported, width);
            DrawNavRow(dark, "Plan", Page::Plan, width);
            DrawNavRow(dark, "Settings", Page::Settings, width);
        }

        ImGui::EndChild();

        /* By hand rather than with a bordered child, which would put a rule on
           all four sides and three of them against the window's own edges. */
        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + width, at.y),
                                            ImVec2(at.x + width, at.y + height),
                                            Palette::Color(Accent::Line, dark));
    }

    void Results::DrawNavRow(bool dark, const char* label, Page page_of, float width)
    {
        (void)dark;

        const ImVec2 at      = ImGui::GetCursorScreenPos();
        const float  height  = 34.0f;
        const bool   current = (page == page_of);

        /* Claimed before it is painted: a block put onto the draw list has told
           its parent nothing about how tall it is. */
        const bool pressed = ImGui::InvisibleButton(label, ImVec2(width, height));
        const bool hovered = ImGui::IsItemHovered();

        if (pressed)
        {
            page = page_of;
        }

        if (hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();

        if (current || hovered)
        {
            draw->AddRectFilled(
                at, ImVec2(at.x + width, at.y + height),
                ImGui::GetColorU32(current ? ImGuiCol_Header : ImGuiCol_HeaderHovered));
        }

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kBodySize);
        }

        draw->AddText(
            ImVec2(at.x + 18.0f, at.y + ((height - ImGui::GetTextLineHeight()) * 0.5f)),
            ImGui::GetColorU32(current ? ImGuiCol_Text : ImGuiCol_TextDisabled), label);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }
    }

    void Results::DrawTree(bool dark, float width, float height)
    {
        const ImVec2 panel_at = ImGui::GetCursorScreenPos();

        if (ImGui::BeginChild("##tree", ImVec2(width, height), ImGuiChildFlags_None))
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::Dummy(ImVec2(0.0f, 6.0f));
            ImGui::Indent(kPanelPad);
            ImGui::TextDisabled("PROJECT");
            ImGui::SameLine();

            const float label = ImGui::CalcTextSize("findings").x;
            const float room  = ImGui::GetContentRegionAvail().x;

            if (room > (label + kPanelPad))
            {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room - label - kPanelPad));
            }

            ImGui::TextDisabled("findings");
            ImGui::Unindent(kPanelPad);
            ImGui::Dummy(ImVec2(0.0f, 5.0f));

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Separator();
            ImGui::Dummy(ImVec2(0.0f, 3.0f));

            /* Whether the four category words fit on one line, asked before
               either the rows or the key is placed. At 306 px they do; the
               reading layout narrows this panel to 240 and they do not, and the
               previous cut simply ran "Clean" off the edge. Measuring the words
               is a text measurement at a width already decided, not a reading
               of what was drawn. */
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            const float legend =
                ImGui::CalcTextSize("Mandatory").x + ImGui::CalcTextSize("Required").x +
                ImGui::CalcTextSize("Advisory").x + ImGui::CalcTextSize("Clean").x +
                (ImGui::GetStyle().ItemSpacing.x * 3.0f);

            const bool  one_line = legend <= (width - (kPanelPad * 2.0f));
            const float key_height =
                one_line ? kKeyHeight : (kKeyHeight + ImGui::GetTextLineHeightWithSpacing());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            float rows_height = (height > (key_height + 60.0f))
                                    ? (height - key_height - ImGui::GetCursorPosY() - 8.0f)
                                    : 0.0f;

            /* Snapped down to a whole number of rows. A panel that ends halfway
               through one reads as a rendering fault rather than as a list that
               continues, and the height is arithmetic on the font rather than
               anything measured from what was drawn. The rows meet with no gap,
               so the step is the row. */
            const float step = tree_row_height();

            if (rows_height > step)
            {
                rows_height = std::floor(rows_height / step) * step;
            }

            const bool rows_open =
                ImGui::BeginChild("##rows", ImVec2(0.0f, rows_height), ImGuiChildFlags_None);

            /* Inside the child and not around it: spacing is read as each item
               is placed, and the key below the child keeps the page's own. */
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));

            if (rows_open)
            {
                /* Flattened once per frame so that a clipper can run over it:
                   the tree of a large project is thousands of rows, and drawing
                   every one of them to have ImGui discard it is the cost this
                   page cannot afford. */
                std::vector<uint32_t> visible;

                visible.reserve(tree.Nodes().size());

                std::vector<uint32_t> stack;

                if (tree.Root() != Tree::kNoNode)
                {
                    stack.push_back(tree.Root());
                }

                while (!stack.empty())
                {
                    const uint32_t node = stack.back();

                    stack.pop_back();
                    visible.push_back(node);

                    const TreeNode& entry = tree.Nodes()[node];

                    if (entry.directory && entry.open)
                    {
                        for (size_t i = entry.children.size(); i > 0U; --i)
                        {
                            stack.push_back(entry.children[i - 1U]);
                        }
                    }
                }

                ImGuiListClipper clipper;

                clipper.Begin(static_cast<int>(visible.size()));

                while (clipper.Step())
                {
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                    {
                        DrawTreeRow(dark, visible[static_cast<size_t>(i)]);
                    }
                }
            }

            ImGui::PopStyleVar();
            ImGui::EndChild();

            /* Pinned to the panel's foot. The rows child above is floored to a
               whole number of rows, and whatever that snapping removed would
               otherwise open as a gap *below* the key rather than above it —
               forty-odd pixels of nothing under the last line of the panel. */
            if (height > key_height)
            {
                ImGui::SetCursorPosY(height - key_height);
            }

            ImGui::Separator();
            ImGui::Indent(kPanelPad);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::TextDisabled("WORST CATEGORY IN FILE");

            accented(Palette::Color(Accent::Mandatory, dark), "Mandatory");
            ImGui::SameLine();
            accented(Palette::Color(Accent::Required, dark), "Required");

            /* Two and two when four will not fit, rather than three and a word
               with its end cut off: a key whose last entry is unreadable is a
               key that has stopped being one. */
            if (one_line)
            {
                ImGui::SameLine();
            }

            accented(Palette::Color(Accent::Advisory, dark), "Advisory");
            ImGui::SameLine();
            accented(Palette::Color(Accent::Ok, dark), "Clean");

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Unindent(kPanelPad);
        }

        ImGui::EndChild();

        /* One rule, down the panel's right edge. ImGuiChildFlags_Borders draws a
           rectangle on all four sides, and three of them would be lines against
           the window's own edges — the design has the single division between
           the two sections and nothing else. */
        ImGui::GetWindowDrawList()->AddLine(ImVec2(panel_at.x + width, panel_at.y),
                                            ImVec2(panel_at.x + width, panel_at.y + height),
                                            Palette::Color(Accent::Line, dark));
    }

    void Results::DrawFigure(const char* value, const char* label, bool emphasised, bool dark)
    {
        ImGui::BeginGroup();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), Window::kFigureSize);
        }

        if (emphasised)
        {
            accented(Palette::Color(Accent::Required, dark), value);
        }
        else
        {
            ImGui::TextUnformatted(value);
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::TextDisabled("%s", label);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::EndGroup();
    }

    void Results::DrawFigures(const char* const* values, const char* const* labels,
                              size_t count, size_t emphasised, bool dark)
    {
        /* Spread across the band, as the design's grid does, rather than packed
           at fixed gaps: a figure's column is the band's width over the count.
           But never narrower than the widest figure needs, measured in the faces
           it is drawn in — short of room the band takes a second row rather than
           running one figure into the next. */
        float widest = 0.0f;

        for (size_t i = 0U; i < count; ++i)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kFigureSize);
            }

            widest = std::max(widest, ImGui::CalcTextSize(values[i]).x);

            if (window != nullptr)
            {
                ImGui::PopFont();
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            widest = std::max(widest, ImGui::CalcTextSize(labels[i]).x);

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        const float band   = ImGui::GetContentRegionAvail().x - kPageMargin;
        const float needed = widest + (ImGui::GetStyle().ItemSpacing.x * 3.0f);

        size_t across = count;

        while ((across > 1U) && ((band / static_cast<float>(across)) < needed))
        {
            --across;
        }

        /* Rows of equal count where the figures allow it: seven over two rows is
           four and three, never six and one. */
        const size_t rows = (count + across - 1U) / across;

        across = (count + rows - 1U) / rows;

        const float origin = ImGui::GetCursorPosX();
        const float column = band / static_cast<float>(across);

        for (size_t i = 0U; i < count; ++i)
        {
            if ((i % across) != 0U)
            {
                ImGui::SameLine();
                ImGui::SetCursorPosX(origin + (static_cast<float>(i % across) * column));
            }

            DrawFigure(values[i], labels[i], i == emphasised, dark);
        }
    }

    void Results::DrawMetrics(bool dark)
    {
        const uint32_t node = tree.Selected();

        const bool root_scope = (node == tree.Root());

        const TreeNode* selected_node =
            (node == Tree::kNoNode) ? nullptr : &tree.Nodes()[static_cast<size_t>(node)];

        const char* qualifier = "this folder";

        if (root_scope)
        {
            qualifier = "the whole project";
        }
        else if ((selected_node != nullptr) && !selected_node->directory)
        {
            qualifier = "this file";
        }

        ImGui::Dummy(ImVec2(0.0f, 6.0f));

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::TextDisabled("METRICS");
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::TextUnformatted(tree.ScopeName(node));
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::TextDisabled("%s", qualifier);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        if (!report.HasMetrics())
        {
            ImGui::TextDisabled(
                "This run was not asked for metrics, so there are none to show.");
            ImGui::Dummy(ImVec2(0.0f, 6.0f));

            return;
        }

        const bool      is_root = root_scope;
        const TreeNode* entry   = selected_node;

        const FileMetrics* measured =
            ((entry != nullptr) && !entry->directory) ? report.FileFor(entry->path) : nullptr;

        char cells[7][64];

        if (is_root)
        {
            const MetricsSummary& all = report.Summary();

            std::snprintf(cells[0], sizeof(cells[0]), "%s", grouped(all.files).c_str());
            std::snprintf(cells[1], sizeof(cells[1]), "%s", grouped(all.functions).c_str());
            std::snprintf(cells[2], sizeof(cells[2]), "%s", grouped(all.lines).c_str());
            std::snprintf(cells[3], sizeof(cells[3]), "%s", grouped(all.code_lines).c_str());
            std::snprintf(cells[4], sizeof(cells[4]), "%s", size_text(all.bytes).c_str());
            std::snprintf(cells[5], sizeof(cells[5]), "%.2f", all.cyclomatic_mean);
            std::snprintf(cells[6], sizeof(cells[6]), "%s",
                          grouped(all.cyclomatic_max).c_str());

            const char* const labels[7] = { "files",          "functions", "lines",
                                            "lines of code",  "size",      "cyclomatic, mean",
                                            "cyclomatic, max" };
            const char* const values[7] = { cells[0], cells[1], cells[2], cells[3],
                                            cells[4], cells[5], cells[6] };

            /* Compact, the band keeps one row of what a reader compares runs by
               -- files, functions, lines of code and the worst function -- rather
               than spending a second row of a short page on all seven. */
            const char* const brief_values[4] = { cells[0], cells[1], cells[3], cells[6] };
            const char* const brief_labels[4] = { labels[0], labels[1], labels[3], labels[6] };

            if (compact)
            {
                DrawFigures(brief_values, brief_labels, 4U, 3U, dark);
            }
            else
            {
                DrawFigures(values, labels, 7U, 6U, dark);
            }
        }
        else if (measured != nullptr)
        {
            std::snprintf(cells[0], sizeof(cells[0]), "%s", grouped(measured->lines).c_str());
            std::snprintf(cells[1], sizeof(cells[1]), "%s",
                          grouped(measured->code_lines).c_str());
            std::snprintf(cells[2], sizeof(cells[2]), "%s",
                          grouped(measured->functions).c_str());
            std::snprintf(cells[3], sizeof(cells[3]), "%s", size_text(measured->bytes).c_str());
            std::snprintf(cells[4], sizeof(cells[4]), "%s",
                          grouped(measured->cyclomatic_total).c_str());
            std::snprintf(cells[5], sizeof(cells[5]), "%s",
                          grouped(measured->cyclomatic_max).c_str());

            const char* const labels[6] = { "lines", "lines of code",     "functions",
                                            "size",  "cyclomatic, total", "cyclomatic, max" };
            const char* const values[6] = { cells[0], cells[1], cells[2],
                                            cells[3], cells[4], cells[5] };

            const char* const brief_values[4] = { cells[1], cells[2], cells[4], cells[5] };
            const char* const brief_labels[4] = { labels[1], labels[2], labels[4], labels[5] };

            if (compact)
            {
                DrawFigures(brief_values, brief_labels, 4U, 3U, dark);
            }
            else
            {
                DrawFigures(values, labels, 6U, 5U, dark);
            }

            const FunctionMetrics* worst = report.WorstFunctionIn(entry->path);

            if (worst != nullptr)
            {
                ImGui::TextDisabled("Most complex function: %s — line %u, %u lines, %u "
                                    "parameters, cyclomatic %u.",
                                    worst->name.c_str(), static_cast<unsigned>(worst->line),
                                    static_cast<unsigned>(worst->lines),
                                    static_cast<unsigned>(worst->parameters),
                                    static_cast<unsigned>(worst->cyclomatic));
            }
        }
        else
        {
            /* The analyser publishes a summary for the run and a
               figure per file. It publishes none for a directory in between, and
               summing the files below it here would be this window inventing a
               measurement. Saying so is the requirement; if the figure is wanted,
               the analyser is what changes. */
            if ((entry != nullptr) && !entry->directory)
            {
                /* A file the analyser did not measure: a header it read as part
                   of the units including it, never as a unit of its own. Said as
                   a fact about the product rather than as a hint to click
                   elsewhere — there is nowhere else to click for this file. */
                ImGui::TextDisabled("Metrics are not provided for this file.");
            }
            else
            {
                ImGui::TextDisabled(
                    "Not measured at this scope. The analyser reports figures for the whole "
                    "run and for each file; select either to see them.");
            }
        }

        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::Separator();
    }

    void Results::DrawCompliance(bool dark)
    {
        ImGui::Dummy(ImVec2(0.0f, 6.0f));

        /* The row's right edge, taken before anything is placed on it. Read
           after the chips and the sentence, GetContentRegionAvail() answers
           about the *next* line — which is how the filter box ended up hundreds
           of pixels beyond the window and invisible. The same mistake the
           project bar made; both are fixed the same way. */
        const float line_right =
            ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - kPageMargin;

        /* The row's top, which the chips sit on and the filter box returns to. */
        const float chips_top = ImGui::GetCursorPosY();

        char text[64];

        /* The dot carries the category and the words do not. Three coloured
           labels side by side make a row that has to be decoded; coloured dots
           against plain text make one that can be scanned, which is the design's
           choice and the reason colour is rationed on this page at all. */
        std::snprintf(text, sizeof(text), "%s Mandatory", grouped(mandatory).c_str());

        if (DrawFilterChip("##mandatory", text, Palette::Color(Accent::Mandatory, dark),
                           show_mandatory, dark))
        {
            show_mandatory = !show_mandatory;
        }

        ImGui::SameLine(0.0f, 8.0f);
        std::snprintf(text, sizeof(text), "%s Required", grouped(required).c_str());

        if (DrawFilterChip("##required", text, Palette::Color(Accent::Required, dark),
                           show_required, dark))
        {
            show_required = !show_required;
        }

        ImGui::SameLine(0.0f, 8.0f);
        std::snprintf(text, sizeof(text), "%s Advisory", grouped(advisory).c_str());

        if (DrawFilterChip("##advisory", text, Palette::Color(Accent::Advisory, dark),
                           show_advisory, dark))
        {
            show_advisory = !show_advisory;
        }

        ImGui::SameLine(0.0f, 12.0f);

        /* The fourth switch, and the only one that is not a category: a record
           is a decision somebody wrote, not a judgement the standard made. It
           counts every record covering a finding in this scope, approved or
           merely proposed, because both are things a reviewer has already
           looked at once. */
        std::snprintf(text, sizeof(text), "%s Deviated", grouped(covered).c_str());

        if (DrawFilterChip("##deviated", text, Palette::Color(Accent::Ok, dark), show_deviated,
                           dark))
        {
            show_deviated = !show_deviated;
        }

        /* Compact, how many records are approved is the chip's hover rather
           than a sentence beside it, and the room goes to the filter. */
        if (compact)
        {
            ImGui::SetItemTooltip("%s of them approved", grouped(deviated).c_str());
        }
        else
        {
            /* Centred on the chips' words by its ink, as they are; the filter
               box below goes back to the row's top. */
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::SetCursorPosY(chips_top +
                                 std::round((ImGui::GetFrameHeight() * 0.5f) - ink_middle()));
            ImGui::TextDisabled("%s of them approved", grouped(deviated).c_str());
        }

        /* Filtering is presentation: it shortens the list of what the analyser
           reported and produces no figure of its own. The counts above stay the
           scope's, so a filter can never make a project look compliant. */
        ImGui::SameLine();
        ImGui::SetCursorPosY(chips_top);

        const float box = std::min(280.0f, line_right - ImGui::GetCursorPosX() - 16.0f);

        if (box > 140.0f)
        {
            /* The hint whole or shortened to its verb, never cut mid-word. */
            const char* hint = "Filter by rule, file or text";

            if ((ImGui::CalcTextSize(hint).x + (ImGui::GetStyle().FramePadding.x * 2.0f)) > box)
            {
                hint = "Filter";
            }

            ImGui::SetCursorPosX(line_right - box);
            ImGui::SetNextItemWidth(box);
            ImGui::InputTextWithHint("##filter", hint, &filter);
        }
        else
        {
            ImGui::NewLine();
        }

        ImGui::Dummy(ImVec2(0.0f, 4.0f));
    }

    void Results::DrawFindings(bool dark)
    {
        /* Not Resizable: resizable columns draw a vertical rule down every
           column in the body, and the design has none — the rows are read
           left to right, and a rule between the cells is a thing to read past. */
        /* PadOuterX is not decoration. A table applies CellPadding *between*
           columns and, unless this is set, nothing at all on its outer edge — so
           the category dot sat two pixels from the table's own border however
           wide the padding was made. */
        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX;

        const float footer = ImGui::GetTextLineHeightWithSpacing() + 8.0f;

        const uint32_t node = tree.Selected();

        const bool one_file = (node != Tree::kNoNode) && (node != tree.Root()) &&
                              !tree.Nodes()[static_cast<size_t>(node)].directory;

        /* The design's widths are for its own type size, so they follow the
           body font: at a monitor scale of 150 % a column sized for 100 % cuts
           the guideline it was sized to hold. */
        const float em = ImGui::GetFontSize() / Window::kBodySize;

        const float pad_x     = 18.0f * em;
        const float rule      = 82.0f * em;
        const float reference = 214.0f * em;
        const float location  = (one_file ? 110.0f : 210.0f) * em;

        /* The guideline column is the one that gives way. What a finding says
           is what a reviewer reads; the reference is what they look up, and it
           is on the row's hover and in the detail. A message cut to a few words
           is worse than a reference not shown. */
        const float fixed = rule + reference + location + (pad_x * 8.0f);

        const bool with_reference =
            (ImGui::GetContentRegionAvail().x - fixed) >= (ImGui::GetFontSize() * kMessageEms);
        const int32_t columns        = with_reference ? 4 : 3;
        const int32_t message_column = with_reference ? 2 : 1;

        /* The design's rows are 40 px against the widget default of ~20: a
           list of a thousand findings is read by scanning, and scanning wants
           air between the lines. Set as cell padding so the header row and the
           body agree, and popped after EndTable on every path. */
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(pad_x, 10.0f * em));

        /* ScrollY makes the table an inner child window, and a child takes
           ChildBg — a panel-coloured slab that began exactly at the table's left
           edge and read as the findings touching the tree panel. The design
           gives the list no fill of its own; its rows carry the only tone. */
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        /* Two ids for the two shapes, so neither inherits the other's columns. */
        const bool table_open = ImGui::BeginTable(with_reference ? "##findings" : "##findings3",
                                                  columns, flags, ImVec2(0.0f, -footer));

        ImGui::PopStyleColor();

        if (!table_open)
        {
            ImGui::PopStyleVar();

            return;
        }

        ImGui::TableSetupColumn("RULE", ImGuiTableColumnFlags_WidthFixed, rule);

        if (with_reference)
        {
            ImGui::TableSetupColumn("GUIDELINE", ImGuiTableColumnFlags_WidthFixed, reference);
        }

        ImGui::TableSetupColumn("WHAT IT SAYS", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(one_file ? "LINE:COL" : "LOCATION",
                                ImGuiTableColumnFlags_WidthFixed, location);
        ImGui::TableSetupScrollFreeze(0, 1);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        /* Drawn by hand rather than with TableHeadersRow(): the first column's
           content starts a dot's width in, and a heading left of the thing it
           heads reads as a misalignment because it is one. Nothing else is
           lost — the table does not sort, and these headers open no menu. */
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);

        for (int32_t column = 0; column < columns; ++column)
        {
            ImGui::TableSetColumnIndex(column);

            if (column == 0)
            {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + kRuleLead);
            }

            ImGui::TextDisabled("%s", ImGui::TableGetColumnName(column));
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        const std::vector<Finding>& all = report.Findings();

        ImGuiListClipper clipper;

        clipper.Begin(static_cast<int>(scoped.size()));

        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                const Finding&   finding   = all[scoped[static_cast<size_t>(row)]];
                const Guideline* guideline = report.GuidelineFor(finding);

                /* A minimum height every row shares, whether or not it carries a
                   plate. Left to the content, a plated row is five pixels
                   taller than its neighbours and the column of identifiers
                   beside it stops being a column. */
                ImGui::TableNextRow(ImGuiTableRowFlags_None,
                                    ImGui::GetTextLineHeight() + kPlateRise);

                ImGui::TableSetColumnIndex(0);

                /* The whole row opens the finding. Placed before the cell's own
                   content and then rewound, so that the dot and the identifier
                   land where they always did: a Selectable claims the row for
                   the click and leaves the cursor after itself, and drawing over
                   it is what keeps one row one thing to press. */
                {
                    const ImVec2 cell = ImGui::GetCursorScreenPos();

                    char pick[32];

                    std::snprintf(pick, sizeof(pick), "##open%d", static_cast<int>(row));

                    /* The Selectable claims the row and draws none of it. Its own
                       highlight spans the columns and stops there — outside them
                       lies the table's outer padding, which PadOuterX makes wide
                       enough to notice, so a hovered row came out as a band with
                       a bite out of each end. TableSetBgColor fills the row
                       itself, padding and all, which is the only thing that
                       covers the whole of it. */
                    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                                          ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImGui::PushStyleColor(ImGuiCol_HeaderActive,
                                          ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

                    const bool pressed =
                        ImGui::Selectable(pick, false, ImGuiSelectableFlags_SpanAllColumns);

                    ImGui::PopStyleColor(3);

                    if (pressed)
                    {
                        detail.Show(report, scoped[static_cast<size_t>(row)]);
                    }

                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

                        if (!with_reference)
                        {
                            ImGui::SetTooltip("%s", (guideline != nullptr)
                                                        ? guideline->reference.c_str()
                                                        : "(not catalogued)");
                        }

                        /* RowBg1, not RowBg0: the alternating tone the table
                           paints for itself is RowBg0, and writing over it would
                           make a hovered odd row and a hovered even row two
                           different colours. */
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1,
                                               ImGui::GetColorU32(ImGuiCol_HeaderHovered));
                    }

                    ImGui::SetCursorScreenPos(cell);
                }

                /* A dot before the identifier, in the guideline's category. The
                   colour is the only thing on this row that means anything, and
                   a reader scanning a thousand of them reads the dots.

                   A finding a record covers is drawn a step back — the dot, the
                   identifier and every word of the row. It has been looked at
                   and argued about once already, so it is still here and still
                   counted, and it is no longer the thing a reader is scanning
                   for. The plate beside the message says which kind of record,
                   because *approved* and *proposed* are not the same claim. */
                const bool         quiet = (finding.covered != Coverage::None);
                const unsigned int accent =
                    quiet ? Palette::Tint(accent_for(finding.category), dark, 0.45f)
                          : Palette::Color(accent_for(finding.category), dark);

                /* The identifier is drawn in the row's own face, not the
                   fixed-width one — the user's instruction of 2026-09-16. It is
                   read as a name rather than scanned as a column of digits, and
                   a second face in the leftmost cell made the row start with a
                   footnote. The location keeps the fixed-width face, because it
                   IS a column of digits and a reader lines one up against the
                   next. No font is pushed here at all, so the dot is centred on
                   the line the identifier will be drawn on by construction. */
                /* Every row asks for the height a plate needs, so on a row
                   without one there is room left over and the words would sit at
                   the top of it. `lift` is that leftover, halved: it puts the
                   text of every cell on the line the plate is centred on, which
                   is what keeps the identifiers a column. */
                const float  lift = kPlateRise * 0.5f;
                const ImVec2 at =
                    ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + lift);

                /* On the middle of the identifier's ink, as the chips' dots are,
                   rather than on its line box, which holds it a pixel high. */
                ImGui::GetWindowDrawList()->AddCircleFilled(
                    ImVec2(at.x + 4.0f, std::round(at.y + ink_middle())), 3.5f, accent);

                ImGui::SetCursorScreenPos(ImVec2(at.x + kRuleLead, at.y));

                accented(accent, finding.rule_id.c_str());

                /* The guideline a step quieter than what it says: the message is
                   what a reviewer reads, the reference is what they look up. The
                   colour sits between the ink and the disabled grey, which the
                   theme does not name, so it is mixed here from the two it does. */
                const ImVec4 ink_full = ImGui::GetStyleColorVec4(ImGuiCol_Text);
                const ImVec4 dim      = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                const ImVec4 half =
                    ImVec4((ink_full.x + dim.x) * 0.5f, (ink_full.y + dim.y) * 0.5f,
                           (ink_full.z + dim.z) * 0.5f, 1.0f);

                if (with_reference)
                {
                    ImGui::TableSetColumnIndex(1);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + lift);
                    ImGui::PushStyleColor(ImGuiCol_Text, quiet ? dim : half);
                    ImGui::TextUnformatted((guideline != nullptr) ? guideline->reference.c_str()
                                                                  : "(not catalogued)");
                    ImGui::PopStyleColor();
                }

                ImGui::TableSetColumnIndex(message_column);

                if (quiet)
                {
                    const bool approved = (finding.covered == Coverage::Approved);

                    /* Approved is stated in the Ok accent because it is a state
                       of the run: this finding does not fail the build. A
                       proposal is stated in the Required one because it still
                       does, which is the single fact about the mechanism a
                       reader most often has wrong. */
                    const unsigned int ink =
                        Palette::Color(approved ? Accent::Ok : Accent::Required, dark);

                    if (window != nullptr)
                    {
                        ImGui::PushFont(window->FontBody(), Window::kSmallSize);
                    }

                    /* Filled in the plate's own colour rather than in the
                       theme's frame grey. A chip on a row that is deliberately
                       drawn back has to carry its own contrast or it reads as
                       one more dimmed word; the fill is what makes it a plate
                       a reader sees while scanning past the row. */
                    DrawChip(
                        approved ? "Deviated" : "Proposed", ink, ink, true, dark,
                        Palette::Tint(approved ? Accent::Ok : Accent::Required, dark, 0.17f));

                    if (window != nullptr)
                    {
                        ImGui::PopFont();
                    }

                    ImGui::SameLine(0.0f, 9.0f);
                }

                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + lift);
                ImGui::PushStyleColor(ImGuiCol_Text, quiet ? dim : ink_full);
                ImGui::TextUnformatted(
                    fitted(finding.message, ImGui::GetContentRegionAvail().x).c_str());
                ImGui::PopStyleColor();

                ImGui::TableSetColumnIndex(columns - 1);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + lift);

                if (window != nullptr)
                {
                    ImGui::PushFont(window->FontMono(), kCellMono);
                }

                char where[320];

                if (one_file)
                {
                    std::snprintf(where, sizeof(where), "%u:%u",
                                  static_cast<unsigned>(finding.line),
                                  static_cast<unsigned>(finding.column));
                }
                else
                {
                    std::snprintf(where, sizeof(where), "%s:%u:%u",
                                  tail_of(finding.path, 1U).c_str(),
                                  static_cast<unsigned>(finding.line),
                                  static_cast<unsigned>(finding.column));
                }

                ImGui::TextDisabled("%s", where);

                if (window != nullptr)
                {
                    ImGui::PopFont();
                }
            }
        }

        ImGui::EndTable();
        ImGui::PopStyleVar();

        DrawFooter(dark);
    }

    void Results::DrawFooter(bool dark)
    {
        (void)dark;

        ImGui::Indent(kPageMargin);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        /* The line's right edge, before anything is placed on it. Read after the
           left-hand text it answers about the *next* line — the third time that
           has cost something on this page, and the reason it is written out here
           as well: in Dear ImGui a width read after content is a different width. */
        const float line_right =
            ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - kPageMargin;

        char left[192];

        if (scoped.empty())
        {
            std::snprintf(left, sizeof(left), "Nothing to show in %s",
                          tree.ScopeName(tree.Selected()));
        }
        else if (scoped.size() < static_cast<size_t>(scoped_total))
        {
            std::snprintf(left, sizeof(left), "Showing %s of %s findings in %s",
                          grouped(static_cast<uint64_t>(scoped.size())).c_str(),
                          grouped(scoped_total).c_str(), tree.ScopeName(tree.Selected()));
        }
        else
        {
            std::snprintf(left, sizeof(left), "%s findings in %s",
                          grouped(static_cast<uint64_t>(scoped.size())).c_str(),
                          tree.ScopeName(tree.Selected()));
        }

        ImGui::TextDisabled("%s", left);

        char right[64];
        std::snprintf(right, sizeof(right), "envy-ast.exe %s", build::version);

        const float wide = ImGui::CalcTextSize(right).x;

        ImGui::SameLine();

        if ((line_right - wide) > (ImGui::GetCursorPosX() + 12.0f))
        {
            ImGui::SetCursorPosX(line_right - wide);
            ImGui::TextDisabled("%s", right);
        }
        else
        {
            ImGui::NewLine();
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Unindent(kPageMargin);
    }

    void Results::DrawFindingList(bool dark, float width, float height)
    {
        const ImVec2 panel_at = ImGui::GetCursorScreenPos();

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        const bool open =
            ImGui::BeginChild("##list", ImVec2(width, height), ImGuiChildFlags_None);

        ImGui::PopStyleColor();

        if (open)
        {
            const ImVec2 head = ImGui::GetCursorScreenPos();

            ImGui::GetWindowDrawList()->AddRectFilled(
                head, ImVec2(head.x + width, head.y + kListHead),
                ImGui::GetColorU32(ImGuiCol_FrameBg));

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            char strip[224];

            std::snprintf(strip, sizeof(strip), "%s — %s findings",
                          tree.ScopeName(tree.Selected()),
                          grouped(static_cast<uint64_t>(scoped.size())).c_str());

            ImGui::SetCursorScreenPos(ImVec2(
                head.x + kListPad, head.y + ((kListHead - ImGui::GetTextLineHeight()) * 0.5f)));

            ImGui::TextDisabled("%s",
                                fitted(std::string(strip), width - (kListPad * 2.0f)).c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + kListHead));

            /* A row holds two lines in two faces, and is the design's 52 px or
               the height those two lines need at this scale, whichever is more:
               at a monitor scale above 100 % the fixed height put the message
               of one row over the top of the next. */
            float mono_height  = ImGui::GetTextLineHeight();
            float small_height = ImGui::GetTextLineHeight();

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
                mono_height = ImGui::GetTextLineHeight();
                ImGui::PopFont();
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
                small_height = ImGui::GetTextLineHeight();
                ImGui::PopFont();
            }

            finding_row =
                std::max(kFindingRow, 8.0f + mono_height + 4.0f + small_height + 8.0f);

            /* Snapped down to a whole number of rows, as the tree panel is: a
               list that ends halfway through one reads as a rendering fault
               rather than as a list that continues. Arithmetic on constants,
               never on anything measured from what was drawn. */
            float rows = height - kListHead;

            if (rows > finding_row)
            {
                rows = std::floor(rows / finding_row) * finding_row;
            }

            /* No spacing between rows: the row height IS the design's 52 px, and
               a gap on top of it would make the clipper's step disagree with the
               height it was given. */
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

            if (ImGui::BeginChild("##findrows", ImVec2(0.0f, rows), ImGuiChildFlags_None))
            {
                ImGuiListClipper clipper;

                clipper.Begin(static_cast<int32_t>(scoped.size()), finding_row);

                while (clipper.Step())
                {
                    for (int32_t i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                    {
                        DrawFindingRow(dark, static_cast<uint32_t>(i));
                    }
                }
            }

            ImGui::EndChild();
            ImGui::PopStyleVar();
        }

        ImGui::EndChild();

        /* One rule, down this panel's right edge, exactly as the tree draws its
           own: the three sections of the reading layout meet on two lines. */
        ImGui::GetWindowDrawList()->AddLine(ImVec2(panel_at.x + width, panel_at.y),
                                            ImVec2(panel_at.x + width, panel_at.y + height),
                                            Palette::Color(Accent::Line, dark));
    }

    void Results::DrawFindingRow(bool dark, uint32_t place)
    {
        const uint32_t   index     = scoped[static_cast<size_t>(place)];
        const Finding&   finding   = report.Findings()[index];
        const Guideline* guideline = report.GuidelineFor(finding);
        const bool       reading   = detail.Active() && (detail.Chosen() == index);

        char id[32];

        std::snprintf(id, sizeof(id), "##find%u", static_cast<unsigned>(place));

        if (ImGui::Selectable(id, reading, ImGuiSelectableFlags_None,
                              ImVec2(0.0f, finding_row)))
        {
            detail.Show(report, index);
        }

        if (ImGui::IsItemHovered())
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        const ImVec2 lo = ImGui::GetItemRectMin();
        const ImVec2 hi = ImGui::GetItemRectMax();

        ImDrawList* draw = ImGui::GetWindowDrawList();

        const unsigned int accent = Palette::Color(accent_for(finding.category), dark);

        if (!reading && ((place % 2U) == 1U))
        {
            draw->AddRectFilled(lo, hi, ImGui::GetColorU32(ImGuiCol_TableRowBgAlt));
        }

        /* The row being read carries a bar in its own category down its left
           edge -- the design's mark, and the only colour on the row besides the
           dot. */
        if (reading)
        {
            draw->AddRectFilled(lo, ImVec2(lo.x + 3.0f, hi.y), accent);
        }

        draw->AddLine(ImVec2(lo.x, hi.y - 1.0f), ImVec2(hi.x, hi.y - 1.0f),
                      Palette::Color(Accent::Line, dark));

        const float left  = lo.x + kListPad;
        const float right = hi.x - kListPad;

        if (right <= (left + 40.0f))
        {
            return;
        }

        /* The fixed-width face first, and the location measured in it: measuring
           in the interface font and drawing in the wider one is how the project
           tree's counts once ended up outside their panel. */
        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), Window::kMonoSize);
        }

        const float mono_height = ImGui::GetTextLineHeight();
        const float first       = lo.y + 8.0f;

        char where[64];

        std::snprintf(where, sizeof(where), "%u:%u", static_cast<unsigned>(finding.line),
                      static_cast<unsigned>(finding.column));

        const float where_width = ImGui::CalcTextSize(where).x;
        const float rule_width  = kRuleLead + ImGui::CalcTextSize(finding.rule_id.c_str()).x;

        draw->AddCircleFilled(ImVec2(left + 3.5f, std::round(first + ink_middle())), 3.5f,
                              accent);

        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(left + kRuleLead, first),
                      accent, finding.rule_id.c_str());

        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                      ImVec2(right - where_width, first),
                      ImGui::GetColorU32(ImGuiCol_TextDisabled), where);

        if (window != nullptr)
        {
            ImGui::PopFont();
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        const float small_height = ImGui::GetTextLineHeight();
        const float second       = first + mono_height + 4.0f;

        /* The guideline in full, elided to whatever the location left it.
           Cutting a name is presentation; shortening it to "Rule 15.6"
           would be dropping the half that says which standard. Compact, it is
           not drawn at all: the pane beside the list names the guideline of the
           finding being read, and on every other row the identifier is enough
           to scan by. */
        const ImVec4 ink  = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        const ImVec4 dim  = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        const ImVec4 half = ImVec4((ink.x + dim.x) * 0.5f, (ink.y + dim.y) * 0.5f,
                                   (ink.z + dim.z) * 0.5f, 1.0f);

        const float name_at   = left + rule_width + 10.0f;
        const float name_room = (right - where_width - 12.0f) - name_at;

        if (!compact && (name_room > 24.0f))
        {
            draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                          ImVec2(name_at, first + ((mono_height - small_height) * 0.5f)),
                          ImGui::GetColorU32(half),
                          fitted((guideline != nullptr) ? guideline->reference
                                                        : std::string("(not catalogued)"),
                                 name_room)
                              .c_str());
        }

        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(left, second),
                      ImGui::GetColorU32(ImGuiCol_TextDisabled),
                      fitted(finding.message, right - left).c_str());

        if (window != nullptr)
        {
            ImGui::PopFont();
        }
    }
} // namespace envy_ast::ui
