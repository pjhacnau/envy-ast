/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Editor.cpp
* Description: Drawing the plan editor and the record schedule.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Editor.hpp"
#include <Document.hpp>
#include <Palette.hpp>
#include <Platform.hpp>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <set>
#include <utility>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Width of the guideline list, in pixels, before it is clamped. */
        constexpr float kListWidth = 470.0f;

        /** @brief Narrowest it may become on a small window. */
        constexpr float kListMinimum = 300.0f;

        /** @brief Height of one of its rows. */
        constexpr float kRow = 46.0f;

        /** @brief Inset of the list's own contents. */
        constexpr float kListPad = 16.0f;

        /** @brief Height of the strip at the foot of the list. */
        constexpr float kListFoot = 32.0f;

        /** @brief Inset of the pane's contents. */
        constexpr float kPanePad = 22.0f;

        /** @brief Gap between two blocks of the pane. */
        constexpr float kBlockGap = 16.0f;

        /** @brief How tall the rationale field is. */
        constexpr float kRationaleRows = 5.0f;

        /** @brief Width of the identifier column in the list. */
        constexpr float kIdWidth = 62.0f;

        /** @brief …and of the reference beside it. */
        constexpr float kReferenceWidth = 92.0f;

        /** @brief How tall the band at the foot of the plan page is. */
        constexpr float kVerdictHeight = 178.0f;

        /** @brief …and one of the cards in it. */
        constexpr float kCardHeight = 64.0f;

        /**
         * @brief A height of the design at the monitor's scale.
         *
         * The two blocks sized here hold text, and text follows the monitor's
         * scale: at 125 % a block sized for 100 % ran its last line into the
         * window's edge.
         *
         * @param design The height at 100 %.
         * @return The height on screen.
         */
        float Dpi(float design)
        {
            return design * ImGui::GetStyle().FontScaleDpi;
        }

        /** @brief The gap between two of those. */
        constexpr float kCardGap = 10.0f;

        /** @brief A record's own text, in the fixed-width face. */
        constexpr float kMono = 12.0f * Window::kMonoEm;

        /** @brief How far a chain of `extends` is followed before giving up. */
        constexpr size_t kExtendsDepth = 8U;

        /** @brief The record page's way to the evidence report. */
        constexpr const char* kEvidenceLabel = "Evidence report…";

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
         * @brief What a category is called, in the standard's own word.
         * @param category The category.
         * @return The word, never null.
         */
        const char* name_of(Category category)
        {
            switch (category)
            {
            case Category::Mandatory:
                return "Mandatory";

            case Category::Required:
                return "Required";

            case Category::Advisory:
                return "Advisory";

            case Category::Disapplied:
                return "Disapplied";

            case Category::Unknown:
            default:
                return "not categorised";
            }
        }

        /**
         * @brief The category a word names.
         * @param text The word, as a plan spells it.
         * @return The category, or Category::Unknown.
         */
        Category category_of(const std::string& text)
        {
            if (text == "Mandatory")
            {
                return Category::Mandatory;
            }

            if (text == "Required")
            {
                return Category::Required;
            }

            if (text == "Advisory")
            {
                return Category::Advisory;
            }

            if (text == "Disapplied")
            {
                return Category::Disapplied;
            }

            return Category::Unknown;
        }

        /**
         * @brief A count with its thousands separated.
         * @param value The count.
         * @return The digits, grouped.
         */
        std::string grouped(uint32_t value)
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
         * @brief A guideline's number without the standard that states it.
         *
         * The column is narrow and every row in it names one of two standards,
         * so the two words that differ are the ones worth the room.
         *
         * @param reference The reference in full, e.g. "MISRA C:2025 Rule 19.2".
         * @return "Rule 19.2", or the whole of it when it is not spelled so.
         */
        std::string short_reference(const std::string& reference)
        {
            const size_t last = reference.rfind(' ');

            if ((last == std::string::npos) || (last == 0U))
            {
                return reference;
            }

            const size_t cut = reference.rfind(' ', last - 1U);

            return (cut == std::string::npos) ? reference : reference.substr(cut + 1U);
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
         * @brief How wide a plate carrying this text will be.
         * @param text     What it says.
         * @param with_dot Whether it leads with the dot.
         * @return The width, in the font in force.
         */
        float plate_width(const char* text, bool with_dot)
        {
            return ImGui::CalcTextSize(text).x + (with_dot ? 15.0f : 0.0f) + 20.0f;
        }

        /**
         * @brief A rounded plate carrying a category or an instrument.
         *
         * **Filled in its own colour at low opacity, not in the theme's frame
         * grey.** These plates sit on rows that are otherwise deliberately
         * quiet — a covered finding, a guideline somebody else's plan moved —
         * and a neutral fill there reads as one more dimmed word rather than as
         * a statement about the row. The fill is what makes it a plate.
         *
         * @param text     What it says.
         * @param accent   What it means.
         * @param dark     Whether the dark theme is active.
         * @param with_dot Whether to lead with the dot.
         */
        void plate(const char* text, Accent accent, bool dark, bool with_dot)
        {
            const ImVec2 at    = ImGui::GetCursorScreenPos();
            const float  pad_x = 10.0f;
            const float  pad_y = 3.0f;
            const float  lead  = with_dot ? 15.0f : 0.0f;
            const ImVec2 size  = ImGui::CalcTextSize(text);
            const ImVec2 whole(plate_width(text, with_dot), size.y + (pad_y * 2.0f));

            const unsigned int ink = Palette::Color(accent, dark);

            ImGui::Dummy(whole);

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(at, ImVec2(at.x + whole.x, at.y + whole.y),
                                Palette::Tint(accent, dark, 0.16f), 5.0f);

            if (with_dot)
            {
                draw->AddCircleFilled(ImVec2(at.x + pad_x + 3.5f, at.y + (whole.y * 0.5f)),
                                      3.5f, ink);
            }

            draw->AddText(ImVec2(at.x + pad_x + lead, at.y + pad_y), ink, text);
        }

        /**
         * @brief An outlined tag naming the plan an entry came from.
         *
         * Outlined rather than filled, and that is the point of it: an inherited
         * move is shown *in place* and marked, never copied into this project's
         * own file. A project that copies nine entries out of `embedded` has
         * taken a fork of it without saying so, and the two will drift.
         *
         * @param text What it says.
         * @param dark Whether the dark theme is active.
         */
        void outline(const char* text, bool dark)
        {
            const ImVec2 at    = ImGui::GetCursorScreenPos();
            const float  pad_x = 7.0f;
            const float  pad_y = 3.0f;
            const ImVec2 size  = ImGui::CalcTextSize(text);
            const ImVec2 whole(size.x + (pad_x * 2.0f), size.y + (pad_y * 2.0f));

            ImGui::Dummy(whole);

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRect(at, ImVec2(at.x + whole.x, at.y + whole.y),
                          Palette::Color(Accent::Line, dark), 4.0f);

            draw->AddText(ImVec2(at.x + pad_x, at.y + pad_y),
                          ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
        }

        /**
         * @brief Cut a line to a width and end it with an ellipsis.
         * @param text  The line, UTF-8.
         * @param width How much room it has.
         * @return The line, or as much of it as fits.
         */
        std::string fitted(const std::string& text, float width)
        {
            if ((width <= 0.0f) || (ImGui::CalcTextSize(text.c_str()).x <= width))
            {
                return text;
            }

            static const char* const kEllipsis = "…";

            const float room = width - ImGui::CalcTextSize(kEllipsis).x;

            if (room <= 0.0f)
            {
                return std::string(kEllipsis);
            }

            const char* begin = text.c_str();
            const char* end   = begin + text.size();
            const char* stop  = nullptr;

            stop = begin;

            while (stop < end)
            {
                const char* next = stop;

                /* One code point at a time, so the cut never lands inside a
                   multi-byte character. */
                next += 1;

                while ((next < end) && ((static_cast<unsigned char>(*next) & 0xC0U) == 0x80U))
                {
                    next += 1;
                }

                if (ImGui::CalcTextSize(begin, next).x > room)
                {
                    break;
                }

                stop = next;
            }

            return std::string(begin, stop) + kEllipsis;
        }
    } // namespace

    void Editor::AttachWindow(Window* host)
    {
        window = host;
    }

    void Editor::Open(const std::string& project_root, const std::string& profile_argument)
    {
        Clear();

        root = project_root;

        /* What a plan created here will extend, and it is only meaningful when
           the run named a plan this installation *ships*: `extends` has to be a
           name the analyser can resolve on any machine, and a path to somebody's
           working copy is not one. */
        starts_from = Plan::NamesPath(profile_argument) ? std::string() : profile_argument;

        plan.Open(project_root);
        deviations.Open(project_root);

        typed_name = plan.Exists() ? plan.Name() : std::string();

        const std::filesystem::path shipped = Platform::FindAnalyser().path.parent_path();

        /* Where the merge starts. **The flag wins**: a run given `--profile=`
           does not read the project's own plan at all, so the page must not
           report against it either. With no flag the project's own is the base,
           and either way the chain of `extends` above it is part of the answer. */
        std::filesystem::path at = Plan::Resolve(shipped, profile_argument);

        bool own_is_base = at.empty();

        if (own_is_base)
        {
            if (!plan.Exists())
            {
                return;
            }

            at = Platform::FromUtf8(plan.Path());
        }

        std::vector<std::string> seen;
        size_t                   hops = 0U;

        /* Bounded, and the bound is the point: a plan that extends itself is a
           document the analyser refuses, and this page must not hang before the
           reader ever gets the refusal. */
        while (!at.empty() && (hops < kExtendsDepth))
        {
            Plan step;

            step.OpenElsewhere(at);

            if (!step.Exists())
            {
                break;
            }

            std::error_code same;

            /* Asked of the filesystem rather than of two strings: a project
               naming its own plan on the command line would otherwise be listed
               twice, once as itself and once as a document it borrowed. */
            const bool ours =
                !plan.Path().empty() &&
                std::filesystem::equivalent(at, Platform::FromUtf8(plan.Path()), same);

            const std::string here = Platform::ToUtf8(std::filesystem::weakly_canonical(at));

            if (std::find(seen.begin(), seen.end(), here) != seen.end())
            {
                break;
            }

            seen.push_back(here);

            if (!ours)
            {
                borrowed.push_back(step);
            }

            at = Plan::Resolve(shipped, step.Extends());

            hops += 1U;
        }
    }

    void Editor::Clear()
    {
        plan.Clear();
        deviations.Clear();

        borrowed.clear();

        root.clear();
        starts_from.clear();
        notice.clear();
        rationale.clear();
        typed.clear();
        typed_name.clear();

        notice_bad = false;
        wrote      = false;
        evidence   = false;
        chosen     = kNoGuideline;
        pending    = Category::Unknown;
        filter     = 0;

        findings.clear();
        files.clear();
        excused.clear();
        tallied_for = 0U;
    }

    bool Editor::TakeEvidenceRequest()
    {
        return std::exchange(evidence, false);
    }

    bool Editor::TakeWriteNotice()
    {
        return std::exchange(wrote, false);
    }

    Category Editor::Standing(const Guideline& guideline)
    {
        /* What the standard says, which is not what the report says when a plan
           has already moved it: `original` is filled only then, and reading
           `category` in that case would offer the moves permitted *from where
           the plan put it* rather than from where the standard did. */
        return guideline.recategorized ? guideline.original : guideline.category;
    }

    std::vector<Category> Editor::Offered(Category from)
    {
        std::vector<Category> to;

        switch (from)
        {
        case Category::Mandatory:
            /* Nothing. MISRA permits no re-categorization and no deviation
               against a Mandatory guideline, which is what makes it the
               category a compliance claim rests on. */
            break;

        case Category::Required:
            to.push_back(Category::Mandatory);
            break;

        case Category::Advisory:
            to.push_back(Category::Required);
            to.push_back(Category::Mandatory);
            to.push_back(Category::Disapplied);
            break;

        case Category::Disapplied:
            /* Every move away from a guideline the standard itself withdrew is
               upward, so all three are open. */
            to.push_back(Category::Advisory);
            to.push_back(Category::Required);
            to.push_back(Category::Mandatory);
            break;

        case Category::Unknown:
        default:
            break;
        }

        return to;
    }

    const Moved* Editor::Entry(const Report& report, uint32_t at) const
    {
        if (at >= report.Guidelines().size())
        {
            return nullptr;
        }

        const Guideline& guideline = report.Guidelines()[at];

        return plan.Find(guideline.id, guideline.reference);
    }

    Category Editor::Effective(const Report& report, uint32_t at) const
    {
        if (at >= report.Guidelines().size())
        {
            return Category::Unknown;
        }

        const Moved* entry = Entry(report, at);

        if (entry != nullptr)
        {
            return category_of(entry->to);
        }

        /* Not the standard's category but the run's: a guideline the plan this
           one extends has already moved is judged where that plan put it, and
           the report is what knows. */
        return report.Guidelines()[at].category;
    }

    bool Editor::Inherited(const Report& report, uint32_t at) const
    {
        if (at >= report.Guidelines().size())
        {
            return false;
        }

        return report.Guidelines()[at].recategorized && (Entry(report, at) == nullptr);
    }

    const Guideline* Editor::Describes(const Report& report, const std::string& spelling)
    {
        if (spelling.empty())
        {
            return nullptr;
        }

        for (const Guideline& guideline : report.Guidelines())
        {
            if ((guideline.id == spelling) || (guideline.reference == spelling) ||
                (short_reference(guideline.reference) == spelling))
            {
                return &guideline;
            }
        }

        return nullptr;
    }

    void Editor::Select(const std::string& rule_id)
    {
        /* Held by identifier until the next draw resolves it: the report is not
           in hand here, and routing from a finding must not need it to be. */
        typed  = rule_id;
        filter = 2;
    }

    void Editor::Tally(const Report& report)
    {
        const std::vector<Finding>&   all  = report.Findings();
        const std::vector<Guideline>& book = report.Guidelines();

        if ((tallied_for == all.size()) && (findings.size() == book.size()))
        {
            return;
        }

        findings.assign(book.size(), 0U);
        files.assign(book.size(), 0U);
        excused.assign(book.size(), 0U);

        std::vector<std::set<std::string>> seen(book.size());

        for (const Finding& finding : all)
        {
            if (finding.rule >= book.size())
            {
                continue;
            }

            findings[finding.rule] += 1U;
            seen[finding.rule].insert(finding.path);

            if (finding.covered == Coverage::Approved)
            {
                excused[finding.rule] += 1U;
            }
        }

        for (size_t i = 0U; i < book.size(); ++i)
        {
            files[i] = static_cast<uint32_t>(seen[i].size());
        }

        tallied_for = static_cast<uint32_t>(all.size());
    }

    void Editor::Load(const Report& report)
    {
        pending = Category::Unknown;
        rationale.clear();

        const Moved* entry = Entry(report, chosen);

        if (entry != nullptr)
        {
            pending   = category_of(entry->to);
            rationale = entry->rationale;
        }
    }

    bool Editor::Dirty(const Report& report) const
    {
        if ((chosen >= report.Guidelines().size()) || (pending == Category::Unknown))
        {
            return false;
        }

        const Moved* entry = Entry(report, chosen);

        if (entry == nullptr)
        {
            return pending != Standing(report.Guidelines()[chosen]);
        }

        return (pending != category_of(entry->to)) || (rationale != entry->rationale);
    }

    bool Editor::Passes(const Report& report, uint32_t at) const
    {
        const Guideline& guideline = report.Guidelines()[at];

        if (!typed.empty())
        {
            /* Number, category or text, which is what the field says it takes:
               a reader looking for "advisory" is looking for a category, and one
               looking for a construct is looking for the guideline that names
               it. */
            std::string haystack = guideline.id + " " + guideline.reference + " " +
                                   name_of(Standing(guideline)) + " " +
                                   name_of(Effective(report, at)) + " " + guideline.description;

            for (char& letter : haystack)
            {
                letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
            }

            std::string needle = typed;

            for (char& letter : needle)
            {
                letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
            }

            if (haystack.find(needle) == std::string::npos)
            {
                return false;
            }
        }

        if (filter == 0)
        {
            return (Entry(report, at) != nullptr) || Inherited(report, at);
        }

        if (filter == 1)
        {
            return (at < findings.size()) && (findings[at] > 0U);
        }

        return true;
    }

    /* ------------------------------------------------------- the plan page -- */

    void Editor::DrawPlan(bool dark, const Report& report, float width, float height)
    {
        Tally(report);

        /* The band is a constant height rather than the extent it measured last
           frame: feeding a measurement back into the next frame's layout is a
           loop that does not converge. */
        const float columns = (height > (Dpi(kVerdictHeight) + (kRow * 4.0f)))
                                  ? (height - Dpi(kVerdictHeight))
                                  : height;

        float list = std::min(kListWidth, width * 0.48f);

        if (list < kListMinimum)
        {
            list = kListMinimum;
        }

        /* Placed from one origin rather than with SameLine, and that is a
           repair rather than a preference: the list is three stacked children
           now, so SameLine would align the pane with the last of them — its
           foot — and put the pane most of a page further down. The three blocks
           of this page know where they go; nothing here needs to ask. */
        const ImVec2 origin = ImGui::GetCursorScreenPos();

        DrawList(dark, report, list, columns);

        ImGui::SetCursorScreenPos(ImVec2(origin.x + list + 1.0f, origin.y));
        DrawPane(dark, report, width - list - 1.0f, columns);

        if (columns < height)
        {
            ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + columns));
            DrawVerdict(dark, report, width, height - columns);
        }
    }

    float Editor::HeadHeight() const
    {
        float small = Window::kSmallSize;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);

            small = ImGui::GetTextLineHeight();

            ImGui::PopFont();
        }

        /* The tab row is measured as a full frame rather than as a small
           button, which over-reserves by a few pixels on purpose: a head one
           pixel short clips the row a reader is meant to press, and the slack
           costs nothing but a little air above the first guideline. */
        return 10.0f + small + 8.0f + ImGui::GetFrameHeight() + 8.0f + ImGui::GetFrameHeight() +
               10.0f;
    }

    void Editor::DrawList(bool dark, const Report& report, float width, float height)
    {
        const ImVec2 at = ImGui::GetCursorScreenPos();

        /* Head, rows and foot are placed from `at` rather than left to flow one
           under the next, for the reason DrawPlan places its own three blocks
           that way: each is a child, and a child positioned by flow is one more
           thing that has to come out right for anything after it to appear.
           They divide `height` exactly, and each knows its own share. */
        const float head = HeadHeight();

        float body = height - head - kListFoot;

        if (body < kRow)
        {
            body = kRow;
        }

        DrawListHead(dark, report, width, head);

        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + head));

        if (ImGui::BeginChild("##guidelines", ImVec2(width, body), ImGuiChildFlags_None))
        {
            const std::vector<Guideline>& book = report.Guidelines();

            for (uint32_t i = 0U; i < book.size(); ++i)
            {
                if (Passes(report, i))
                {
                    DrawListRow(dark, report, i);
                }
            }
        }

        ImGui::EndChild();

        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + head + body));

        DrawListFoot(dark, width, kListFoot);

        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + height));

        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + width, at.y),
                                            ImVec2(at.x + width, at.y + height),
                                            Palette::Color(Accent::Line, dark));
    }

    void Editor::DrawListHead(bool dark, const Report& report, float width, float height)
    {
        const ImVec2 at = ImGui::GetCursorScreenPos();

        if (ImGui::BeginChild("##ghead", ImVec2(width, height), ImGuiChildFlags_None))
        {
            /* The gaps in here are the Dummy calls and nothing else, which is
               what HeadHeight() adds up. Leave the default spacing in and every
               one of them is worth eight pixels more than the arithmetic says,
               and the row of tabs is clipped off the bottom. */
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

            /* The right edge is taken before anything is placed on the row.
               Read after the text, it answers about the *next* row, and the
               label lands off the panel. */
            const float room = ImGui::GetContentRegionAvail().x - (kListPad * 2.0f);

            ImGui::Dummy(ImVec2(0.0f, 10.0f));
            ImGui::Indent(kListPad);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            char counted[96];

            std::snprintf(counted, sizeof(counted), "%zu catalogued",
                          report.Guidelines().size());

            const float used =
                ImGui::CalcTextSize("GUIDELINES").x + 10.0f + ImGui::CalcTextSize(counted).x;

            ImGui::TextDisabled("GUIDELINES");
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::TextDisabled("%s", counted);

            ImGui::SameLine(0.0f, 0.0f);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room - used -
                                 ImGui::CalcTextSize("FINDINGS").x);
            ImGui::TextDisabled("FINDINGS");

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            ImGui::SetNextItemWidth(room);
            ImGui::InputTextWithHint("##find", "Filter by number, category or text", &typed);

            ImGui::Dummy(ImVec2(0.0f, 8.0f));

            static const char* const kTabs[] = { "Moved by this plan", "Reported here", "All" };

            /* Real buttons with the padding the design gives them, not
               SmallButton: that call zeroes the vertical frame padding for its
               duration, so the words sat on the pill's own edges. The outline is
               the other half of the same fix — `style.FrameBorderSize` is zero
               for the whole window, so an unchosen tab was a word on a fill the
               surface already had. */
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(11.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            for (int32_t i = 0; i < 3; ++i)
            {
                if (i > 0)
                {
                    ImGui::SameLine(0.0f, 8.0f);
                }

                const bool on = (filter == i);

                ImGui::PushStyleColor(ImGuiCol_Button, on ? ImGui::GetColorU32(ImGuiCol_FrameBg)
                                                          : IM_COL32(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Border,
                                      on ? Palette::Color(Accent::Line, dark)
                                         : Palette::Tint(Accent::Line, dark, 0.55f));
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      on ? ImGui::GetColorU32(ImGuiCol_Text)
                                         : ImGui::GetColorU32(ImGuiCol_TextDisabled));

                if (ImGui::Button(kTabs[i]))
                {
                    filter = i;
                }

                ImGui::PopStyleColor(3);
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::PopStyleVar(3);

            ImGui::Unindent(kListPad);

            ImGui::PopStyleVar();
        }

        ImGui::EndChild();

        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y + height),
                                            ImVec2(at.x + width, at.y + height),
                                            Palette::Color(Accent::Line, dark));
    }

    void Editor::DrawListFoot(bool dark, float width, float height)
    {
        const ImVec2 at = ImGui::GetCursorScreenPos();

        if (ImGui::BeginChild("##gfoot", ImVec2(width, height), ImGuiChildFlags_None))
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

            uint32_t withdrawn = 0U;
            uint32_t approved  = 0U;

            for (const Moved& entry : plan.Moves())
            {
                if (entry.to == Plan::kDisapplied)
                {
                    withdrawn += 1U;
                }
            }

            const size_t records = deviations.Held().size() + plan.Carried().size();

            for (const Record& record : deviations.Held())
            {
                if (!record.approver.empty())
                {
                    approved += 1U;
                }
            }

            for (const Record& record : plan.Carried())
            {
                if (!record.approver.empty())
                {
                    approved += 1U;
                }
            }

            ImGui::Dummy(ImVec2(0.0f, 7.0f));
            ImGui::Indent(kListPad);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            char said[192];

            std::snprintf(said, sizeof(said),
                          "%zu moved · %u withdrawn · %zu deviation record(s), %u approved",
                          plan.Moves().size(), static_cast<unsigned>(withdrawn), records,
                          static_cast<unsigned>(approved));

            ImGui::TextDisabled("%s", said);

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Unindent(kListPad);

            ImGui::PopStyleVar();
        }

        ImGui::EndChild();

        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y), ImVec2(at.x + width, at.y),
                                            Palette::Color(Accent::Line, dark));
    }

    void Editor::DrawListRow(bool dark, const Report& report, uint32_t at)
    {
        const Guideline& guideline = report.Guidelines()[at];
        const Moved*     entry     = Entry(report, at);
        const Category   from      = Standing(guideline);
        const Category   to        = Effective(report, at);
        const bool       moved     = (entry != nullptr) || Inherited(report, at);

        ImGui::PushID(static_cast<int>(at));

        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float  room   = ImGui::GetContentRegionAvail().x;

        /* Selectable EXPANDS the rectangle it fills by half the item spacing
           above and half below, which is right for a list of words and wrong
           for a row this draws its own divider across: the fill ended four
           pixels under the line. The row's height and pitch are set explicitly
           here — the cursor is placed at origin + kRow at the end — so taking
           the vertical spacing away for the call changes what is FILLED and
           nothing about the layout. */
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));

        const bool picked = ImGui::Selectable(
            "##row", chosen == at, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0.0f, kRow));

        ImGui::PopStyleVar();

        if (picked)
        {
            chosen = at;
            Load(report);
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();

        draw->AddLine(ImVec2(origin.x, origin.y + kRow - 1.0f),
                      ImVec2(origin.x + room, origin.y + kRow - 1.0f),
                      Palette::Tint(Accent::Line, dark, 0.5f));

        /* The chosen row is marked at its left edge in the guideline's own
           colour: the selection fill is the same grey for every row, and the
           one thing worth carrying into it is which category is being argued. */
        if (chosen == at)
        {
            draw->AddRectFilled(origin, ImVec2(origin.x + 3.0f, origin.y + kRow),
                                Palette::Color(accent_for(from), dark));
        }

        float small = Window::kSmallSize;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);

            small = ImGui::GetTextLineHeight();

            ImGui::PopFont();
        }

        const float y_body  = origin.y + ((kRow - ImGui::GetTextLineHeight()) * 0.5f);
        const float y_plate = origin.y + ((kRow - (small + 6.0f)) * 0.5f);
        const float y_small = y_plate + 3.0f;

        ImGui::SetCursorScreenPos(ImVec2(origin.x + kListPad, y_body));
        accented(Palette::Color(accent_for(from), dark), guideline.id.c_str());

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::SetCursorScreenPos(ImVec2(origin.x + kListPad + kIdWidth, y_small));
        ImGui::TextDisabled(
            "%s", fitted(short_reference(guideline.reference), kReferenceWidth).c_str());

        float x = origin.x + kListPad + kIdWidth + kReferenceWidth + 12.0f;

        if (moved)
        {
            char arrow[64];

            std::snprintf(arrow, sizeof(arrow), "%s →", name_of(from));

            ImGui::SetCursorScreenPos(ImVec2(x, y_small));
            ImGui::TextDisabled("%s", arrow);

            x += ImGui::CalcTextSize(arrow).x + 8.0f;

            ImGui::SetCursorScreenPos(ImVec2(x, y_plate));
            plate(name_of(to), accent_for(to), dark, false);

            x += plate_width(name_of(to), false) + 8.0f;

            /* Shown in place and marked, never copied: an entry that came from
               the plan this one extends is that plan's, and a project which
               copies it has silently forked a document somebody else maintains.

               Named from the plan's own `extends` where the project has a plan
               at all, and from the plan the run was judged against where it has
               none — those are two different questions and only one of them is
               answered by the chooser. */
            const std::string& lender = plan.Extends().empty() ? starts_from : plan.Extends();

            if ((entry == nullptr) && !lender.empty())
            {
                ImGui::SetCursorScreenPos(ImVec2(x, y_plate));
                outline(lender.c_str(), dark);
            }
        }
        else
        {
            ImGui::SetCursorScreenPos(ImVec2(x, y_small));
            ImGui::TextDisabled("%s", name_of(from));
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        /* The count is a fact beside the guideline, never the reason it is in
           the list: the column on the left is the standard, and a plan written
           from one run's findings stops being true when a file is added. */
        const uint32_t count = (at < findings.size()) ? findings[at] : 0U;

        if (count > 0U)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), kMono);
            }

            const std::string figure = grouped(count);

            ImGui::SetCursorScreenPos(
                ImVec2(origin.x + room - kListPad - ImGui::CalcTextSize(figure.c_str()).x,
                       origin.y + ((kRow - ImGui::GetTextLineHeight()) * 0.5f)));
            accented(Palette::Color(accent_for(to), dark), figure.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }
        else
        {
            /* The dash is drawn in the interface face rather than the
               fixed-width one: it is the absence of a figure, not a figure. */
            ImGui::SetCursorScreenPos(
                ImVec2(origin.x + room - kListPad - ImGui::CalcTextSize("—").x, y_body));
            ImGui::TextDisabled("—");
        }

        ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + kRow));

        ImGui::PopID();
    }

    void Editor::DrawPane(bool dark, const Report& report, float width, float height)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetColorU32(ImGuiCol_WindowBg));

        const bool open = ImGui::BeginChild("##argument", ImVec2(width, height));

        ImGui::PopStyleColor();

        if (open)
        {
            const float wrap = ImGui::GetContentRegionAvail().x - (kPanePad * 2.0f);

            ImGui::Dummy(ImVec2(0.0f, 14.0f));
            ImGui::Indent(kPanePad);

            if (chosen >= report.Guidelines().size())
            {
                DrawDocument(dark, wrap);

                ImGui::Unindent(kPanePad);
                ImGui::EndChild();

                return;
            }

            const Guideline& guideline = report.Guidelines()[chosen];
            const Category   from      = Standing(guideline);
            const Moved*     entry     = Entry(report, chosen);
            const bool       from_base = Inherited(report, chosen);

            /* The right edge of the header row, taken before a word is put on
               it. */
            const float right = ImGui::GetCursorPosX() + wrap;

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontHead(), Window::kBodySize + 4.0f);
            }

            accented(Palette::Color(accent_for(from), dark), guideline.id.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SameLine(0.0f, 12.0f);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            plate(name_of(from), accent_for(from), dark, true);

            const char* provenance = nullptr;

            if (entry != nullptr)
            {
                provenance = "added by this plan";
            }
            else if (from_base)
            {
                provenance = "inherited, and shown in place";
            }

            if (provenance != nullptr)
            {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::SetCursorPosX(right - ImGui::CalcTextSize(provenance).x);
                ImGui::TextDisabled("%s", provenance);
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::TextUnformatted(guideline.reference.c_str());

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            if (!guideline.description.empty())
            {
                if (window != nullptr)
                {
                    ImGui::PushFont(window->FontBody(), Window::kSmallSize);
                }

                ImGui::TextDisabled("WHAT THE GUIDELINE REQUIRES");

                if (window != nullptr)
                {
                    ImGui::PopFont();
                }

                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
                ImGui::TextUnformatted(guideline.description.c_str());
                ImGui::PopTextWrapPos();

                ImGui::Dummy(ImVec2(0.0f, kBlockGap));
            }

            DrawLegality(dark, from);

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::TextDisabled("RATIONALE — PRINTED WITH THE REPORT");

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SetNextItemWidth(wrap);
            ImGui::InputTextMultiline(
                "##rationale", &rationale,
                ImVec2(wrap, ImGui::GetTextLineHeight() * kRationaleRows));

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            DrawCost(dark, report, chosen, wrap);

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            const bool dirty = Dirty(report);

            ImGui::BeginDisabled(!dirty);

            if (ImGui::Button("Save the plan"))
            {
                std::string failure;

                if (plan.Move(guideline.id, guideline.reference, name_of(pending), rationale,
                              starts_from, failure))
                {
                    notice     = "The plan is written. The next run reads it.";
                    notice_bad = false;
                    wrote      = true;
                }
                else
                {
                    notice     = failure;
                    notice_bad = true;
                }
            }

            ImGui::SameLine(0.0f, 10.0f);

            /* The other half of *nothing is written until Save*. */
            if (ImGui::Button("Revert"))
            {
                Load(report);

                notice.clear();
                notice_bad = false;
            }

            ImGui::EndDisabled();

            if (entry != nullptr)
            {
                ImGui::SameLine(0.0f, 10.0f);

                if (ImGui::Button("Restore to the standard"))
                {
                    std::string failure;

                    if (plan.Restore(guideline.id, guideline.reference, failure))
                    {
                        notice     = "The guideline is judged as the standard wrote it again.";
                        notice_bad = false;
                        wrote      = true;

                        Load(report);
                    }
                    else
                    {
                        notice     = failure;
                        notice_bad = true;
                    }
                }
            }

            ImGui::SameLine(0.0f, 12.0f);
            ImGui::AlignTextToFramePadding();

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            if (!notice.empty())
            {
                accented(Palette::Color(notice_bad ? Accent::Mandatory : Accent::Ok, dark),
                         notice.c_str());
            }
            else if (dirty)
            {
                ImGui::TextDisabled(
                    "One unsaved change · nothing is written until this is pressed.");
            }
            else
            {
                ImGui::TextDisabled("Nothing is written until this is pressed.");
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(0.0f, 18.0f));
            ImGui::Unindent(kPanePad);
        }

        ImGui::EndChild();
    }

    void Editor::DrawDocument(bool dark, float wrap)
    {
        static const char* const kLabels[] = { "Name", "Extends", "Supplier", "Acquirer",
                                               "Agreed on" };

        static const char* const kNotes[] = {
            "Written to envy-ast-profile.json in the project root, where every run finds it.",
            "Its entries are shown in place and marked. They are not copied.", "",
            "A plan is agreed between two parties, and an auditor reads this first.", ""
        };

        const std::string values[] = { plan.Name(), plan.Extends(), plan.Supplier(),
                                       plan.Acquirer(), plan.AgreedOn() };

        const float column = 150.0f;

        uint32_t blank = 0U;
        size_t   i     = 0U;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::TextDisabled("THE PLAN");

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0.0f, 8.0f));

        /* Which document is being edited, said before anything is said about
           its contents. A run judged against a plan this installation ships is
           reading somebody else's document: it is **not** edited in place, and
           a reader who presses a category here is creating the project's own
           plan extending it rather than changing what every other project on
           this machine is judged by. */
        if (!borrowed.empty())
        {
            const Plan& lent = borrowed.front();

            char said[320];

            std::snprintf(said, sizeof(said),
                          "This run was judged against %s, which this installation ships and "
                          "which is read-only here. Saving a decision writes the project's "
                          "own plan, extending it — nothing is copied.",
                          lent.Name().empty() ? "a plan of its own" : lent.Name().c_str());

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            accented(Palette::Color(Accent::Advisory, dark), said);
            ImGui::PopTextWrapPos();

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));
        }

        /* A project with no plan of its own is the ordinary case, not a fault,
           and five rows of *not stated* would read as a broken document rather
           than as an absent one. */
        if (!plan.Exists())
        {
            char said[256];

            std::snprintf(said, sizeof(said),
                          "This project has no plan of its own. One is written the first "
                          "time a move is saved here, extending %s.",
                          starts_from.empty() ? "nothing" : starts_from.c_str());

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextDisabled("%s", said);
            ImGui::PopTextWrapPos();

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));
        }

        for (i = 0U; i < 5U; ++i)
        {
            const float left = ImGui::GetCursorPosX();

            ImGui::TextDisabled("%s", kLabels[i]);
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::SetCursorPosX(left + column);

            /* The name is the one row a reader may write, and it is the row an
               auditor reads first. Everything else here is carried through from
               the file: the parties and the date are a decision made outside
               this window, and inventing a control for them would invite
               somebody to state an agreement that has not happened. */
            if (i == 0U)
            {
                ImGui::SetNextItemWidth(220.0f);
                ImGui::InputTextWithHint("##planname", "give this plan a name", &typed_name);
                ImGui::SameLine(0.0f, 10.0f);

                const bool named = (typed_name != plan.Name()) && !typed_name.empty();

                ImGui::BeginDisabled(!named);

                if (ImGui::Button("Name it"))
                {
                    std::string failure;

                    if (plan.Rename(typed_name, starts_from, failure))
                    {
                        notice     = "The plan is called " + typed_name + " now.";
                        notice_bad = false;
                        wrote      = true;
                    }
                    else
                    {
                        notice     = failure;
                        notice_bad = true;
                    }
                }

                ImGui::EndDisabled();

                ImGui::Dummy(ImVec2(0.0f, 4.0f));
                ImGui::SetCursorPosX(left + column);

                if (window != nullptr)
                {
                    ImGui::PushFont(window->FontBody(), Window::kSmallSize);
                }

                ImGui::PushTextWrapPos(left + wrap);
                ImGui::TextDisabled("%s", kNotes[0]);
                ImGui::PopTextWrapPos();

                if (window != nullptr)
                {
                    ImGui::PopFont();
                }

                ImGui::Dummy(ImVec2(0.0f, 8.0f));

                continue;
            }

            if (values[i].empty())
            {
                blank += 1U;

                accented(Palette::Color(Accent::Required, dark), "—  not stated");
            }
            else
            {
                ImGui::TextUnformatted(values[i].c_str());
            }

            if (kNotes[i][0] != '\0')
            {
                if (window != nullptr)
                {
                    ImGui::PushFont(window->FontBody(), Window::kSmallSize);
                }

                ImGui::SetCursorPosX(left + column);
                ImGui::PushTextWrapPos(left + wrap);
                ImGui::TextDisabled("%s", kNotes[i]);
                ImGui::PopTextWrapPos();

                if (window != nullptr)
                {
                    ImGui::PopFont();
                }
            }

            ImGui::Dummy(ImVec2(0.0f, 8.0f));
        }

        if (blank > 0U)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            accented(Palette::Color(Accent::Required, dark),
                     "The plan is usable without these and it is not signable. Nothing here "
                     "changes what the analyser does — it changes whether an auditor can tell "
                     "who agreed the document.");
            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        ImGui::Dummy(ImVec2(0.0f, kBlockGap));

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextDisabled("Choose a guideline on the left to argue it. The list beside this "
                            "is the whole standard rather than this run's findings, because a "
                            "plan written from one run stops being true the moment somebody "
                            "adds a file.");
        ImGui::PopTextWrapPos();
    }

    void Editor::DrawLegality(bool dark, Category from)
    {
        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::TextDisabled("JUDGED AT");

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0.0f, 6.0f));

        /* Every button on this row carries its outline, which is the design's
           and which no button in this window had: `style.FrameBorderSize` is
           zero for the whole application, so `RenderFrame` never reaches the
           branch that draws one. Pushed here rather than changed globally,
           because a border on every frame in the window is a different decision
           from a border on a control that offers a choice. */
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 5.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);

        /* One row, and everything on it centred in that row rather than aligned
           by its top. The four things here are drawn by three different
           mechanisms — interface text, a hand-drawn plate in the small face, and
           real buttons a frame taller than either — and ImGui aligns a line by
           the tops of its items, so each of the three landed on its own
           baseline. This is DrawListRow's arrangement, which was already right. */
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float  row    = ImGui::GetFrameHeight();
        const float  body   = ImGui::GetTextLineHeight();

        float small = Window::kSmallSize;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);

            small = ImGui::GetTextLineHeight();

            ImGui::PopFont();
        }

        const float plate_high = small + 6.0f;
        const float y_body     = origin.y + ((row - body) * 0.5f);
        const float y_plate    = origin.y + ((row - plate_high) * 0.5f);

        float x = origin.x;

        ImGui::SetCursorScreenPos(ImVec2(x, y_body));
        ImGui::TextDisabled("the standard says");

        x += ImGui::CalcTextSize("the standard says").x + 10.0f;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::SetCursorScreenPos(ImVec2(x, y_plate));
        plate(name_of(from), accent_for(from), dark, true);

        x += plate_width(name_of(from), true);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        x += 12.0f;

        ImGui::SetCursorScreenPos(ImVec2(x, y_body));
        ImGui::TextDisabled("→");

        x += ImGui::CalcTextSize("→").x + 12.0f;

        const std::vector<Category> offered = Offered(from);

        if (offered.empty())
        {
            ImGui::SetCursorScreenPos(ImVec2(x, y_body));
            ImGui::TextDisabled("and nothing else is permitted");

            x += ImGui::CalcTextSize("and nothing else is permitted").x;
        }
        else
        {
            for (const Category to : offered)
            {
                const unsigned int ink = Palette::Color(accent_for(to), dark);
                const bool         on  = (pending == to);

                /* Filled in the category's own colour where it is the one being
                   argued and transparent where it is not — but outlined either
                   way, so an offer that has not been taken still reads as
                   something a reader may press. */
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      on ? Palette::Tint(accent_for(to), dark, 0.18f)
                                         : IM_COL32(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      Palette::Tint(accent_for(to), dark, 0.26f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      Palette::Tint(accent_for(to), dark, 0.34f));
                ImGui::PushStyleColor(ImGuiCol_Border,
                                      on ? ink : Palette::Color(Accent::Line, dark));
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      on ? ink : ImGui::GetColorU32(ImGuiCol_TextDisabled));

                ImGui::SetCursorScreenPos(ImVec2(x, origin.y));

                if (ImGui::Button(name_of(to)))
                {
                    pending = to;
                }

                x += ImGui::GetItemRectSize().x + 8.0f;

                ImGui::PopStyleColor(5);
            }
        }

        ImGui::PopStyleVar(2);

        /* The row claims itself: everything above was placed with the cursor
           rather than emitted in order, and a block that positions itself has
           told its parent nothing about how tall it is. */
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(x - origin.x, row));
    }

    void Editor::DrawCost(bool dark, const Report& report, uint32_t at, float wrap)
    {
        const uint32_t count = (at < findings.size()) ? findings[at] : 0U;
        const uint32_t where = (at < files.size()) ? files[at] : 0U;
        const uint32_t saved = (at < excused.size()) ? excused[at] : 0U;
        const Category to    = Effective(report, at);

        /* An Advisory finding is reported and argued about and never fails a
           build; a Required one fails it unless an *approved* record covers it,
           and a Mandatory one fails it outright, no record being permitted. */
        uint32_t failing = 0U;

        if ((to == Category::Required) && (count > saved))
        {
            failing = count - saved;
        }
        else if (to == Category::Mandatory)
        {
            failing = count;
        }

        /* The block is painted behind the text it holds, in this same frame:
           the splitter puts the fill on a channel under the words, so the
           layout never has to guess at a height it has not drawn yet. */
        ImDrawListSplitter splitter;
        ImDrawList*        draw = ImGui::GetWindowDrawList();

        splitter.Split(draw, 2);
        splitter.SetCurrentChannel(draw, 1);

        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(wrap, 10.0f));
        ImGui::Indent(14.0f);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::TextDisabled("IN THIS RUN");

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap - 28.0f);

        if (count == 0U)
        {
            ImGui::TextDisabled("This run reported nothing against this guideline, which is "
                                "not a reason to move it: a plan is a statement about the "
                                "project, and the next file added may be the one that "
                                "reports.");
        }
        else
        {
            char said[256];

            std::snprintf(said, sizeof(said), "%s finding(s), across %u file(s).",
                          grouped(count).c_str(), static_cast<unsigned>(where));

            accented(Palette::Color(accent_for(to), dark), said);

            char fails[192];

            if (failing > 0U)
            {
                std::snprintf(fails, sizeof(fails), "%s of them fail the build today.",
                              grouped(failing).c_str());
            }
            else
            {
                std::snprintf(fails, sizeof(fails), "%s", "None of them fail the build today.");
            }

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::TextDisabled("%s", fails);

            if (pending == Category::Disapplied)
            {
                ImGui::TextDisabled("Disapplied, the analyser stops reporting them "
                                    "altogether — in every file, for every run, until the "
                                    "plan says otherwise.");
            }
            else if (pending == Category::Mandatory)
            {
                ImGui::TextDisabled("Raised to Mandatory, no deviation may be recorded "
                                    "against any of them and every one fails the build.");
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        ImGui::PopTextWrapPos();

        ImGui::Unindent(14.0f);
        ImGui::Dummy(ImVec2(wrap, 10.0f));
        ImGui::EndGroup();

        const ImVec2 low  = ImGui::GetItemRectMin();
        const ImVec2 high = ImGui::GetItemRectMax();

        splitter.SetCurrentChannel(draw, 0);
        draw->AddRectFilled(low, ImVec2(low.x + wrap, high.y),
                            Palette::Tint(Accent::Line, dark, 0.30f), 8.0f);
        splitter.Merge(draw);
    }

    void Editor::DrawFigure(bool dark, const char* label, Accent accent, uint32_t now,
                            uint32_t then, bool moving, float width)
    {
        const ImVec2 at   = ImGui::GetCursorScreenPos();
        ImDrawList*  draw = ImGui::GetWindowDrawList();

        draw->AddRectFilled(at, ImVec2(at.x + width, at.y + Dpi(kCardHeight)),
                            Palette::Tint(Accent::Line, dark, 0.30f), 8.0f);

        const unsigned int ink = Palette::Color(accent, dark);

        ImGui::Dummy(ImVec2(width, Dpi(kCardHeight)));

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        draw->AddCircleFilled(ImVec2(at.x + 18.0f, at.y + 18.0f), 3.5f, ink);

        ImGui::SetCursorScreenPos(
            ImVec2(at.x + 28.0f, at.y + 18.0f - (ImGui::GetTextLineHeight() * 0.5f)));
        accented(ink, label);

        if (window != nullptr)
        {
            ImGui::PopFont();
            ImGui::PushFont(window->FontMono(), Window::kFigureSize);
        }

        const std::string was = grouped(now);
        const std::string is  = grouped(then);

        float x = at.x + 18.0f;

        ImGui::SetCursorScreenPos(ImVec2(x, at.y + 30.0f));

        if (moving && (now != then))
        {
            ImGui::TextDisabled("%s", was.c_str());

            x += ImGui::CalcTextSize(was.c_str()).x + 9.0f;

            ImGui::SetCursorScreenPos(ImVec2(x, at.y + 30.0f));
            ImGui::TextDisabled("→");

            x += ImGui::CalcTextSize("→").x + 9.0f;

            ImGui::SetCursorScreenPos(ImVec2(x, at.y + 30.0f));
        }

        accented(ink, is.c_str());

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::SetCursorScreenPos(ImVec2(at.x + width, at.y));
    }

    void Editor::DrawVerdict(bool dark, const Report& report, float width, float height)
    {
        uint32_t now[4]     = { 0U, 0U, 0U, 0U };
        uint32_t excuses[4] = { 0U, 0U, 0U, 0U };
        uint32_t then[4]    = { 0U, 0U, 0U, 0U };
        uint32_t after[4]   = { 0U, 0U, 0U, 0U };
        size_t   i          = 0U;

        for (const Finding& finding : report.Findings())
        {
            const size_t slot = static_cast<size_t>(finding.category);

            if (slot < 4U)
            {
                now[slot] += 1U;

                if (finding.covered == Coverage::Approved)
                {
                    excuses[slot] += 1U;
                }
            }
        }

        for (i = 0U; i < 4U; ++i)
        {
            then[i]  = now[i];
            after[i] = excuses[i];
        }

        const bool moving = (chosen < report.Guidelines().size()) &&
                            (pending != Category::Unknown) &&
                            (pending != Effective(report, chosen));

        if (moving)
        {
            const size_t   leaves  = static_cast<size_t>(Effective(report, chosen));
            const size_t   arrives = static_cast<size_t>(pending);
            const uint32_t count   = (chosen < findings.size()) ? findings[chosen] : 0U;
            const uint32_t saved   = (chosen < excused.size()) ? excused[chosen] : 0U;

            if (leaves < 4U)
            {
                then[leaves] -= count;
                after[leaves] -= saved;
            }

            if ((arrives < 4U) && (pending != Category::Disapplied))
            {
                then[arrives] += count;

                /* An approved record does not survive a raise to Mandatory:
                   MISRA permits no deviation against one, so every finding it
                   was covering arrives back at the build unexcused. */
                if (pending != Category::Mandatory)
                {
                    after[arrives] += saved;
                }
            }
        }

        const int32_t verdict_now  = ((now[0] > 0U) || (now[1] > excuses[1])) ? 1 : 0;
        const int32_t verdict_then = ((then[0] > 0U) || (then[1] > after[1])) ? 1 : 0;

        const ImVec2 at = ImGui::GetCursorScreenPos();

        if (ImGui::BeginChild("##verdict", ImVec2(width, height), ImGuiChildFlags_None))
        {
            const float room = ImGui::GetContentRegionAvail().x - (kPanePad * 2.0f);

            ImGui::Dummy(ImVec2(0.0f, 12.0f));
            ImGui::Indent(kPanePad);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::TextDisabled("WHAT THIS PLAN DOES TO THE RUN ON SCREEN");

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(0.0f, 8.0f));

            const float  card = (room - (kCardGap * 3.0f)) * 0.25f;
            const ImVec2 row  = ImGui::GetCursorScreenPos();

            static const char* const kNames[] = { "Mandatory", "Required", "Advisory" };

            static const Accent kAccents[] = { Accent::Mandatory, Accent::Required,
                                               Accent::Advisory };

            for (i = 0U; i < 3U; ++i)
            {
                ImGui::SetCursorScreenPos(
                    ImVec2(row.x + (static_cast<float>(i) * (card + kCardGap)), row.y));
                DrawFigure(dark, kNames[i], kAccents[i], now[i], then[i], moving, card);
            }

            /* The exit code is the only figure on this band that is not a
               count, and it is the one CI reads: a plan that moves three
               hundred findings and does not move this has not changed what a
               build does. */
            const float last = row.x + (3.0f * (card + kCardGap));

            ImGui::SetCursorScreenPos(ImVec2(last, row.y));

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(ImVec2(last, row.y),
                                ImVec2(last + card, row.y + Dpi(kCardHeight)),
                                Palette::Tint(Accent::Line, dark, 0.30f), 8.0f);

            ImGui::Dummy(ImVec2(card, Dpi(kCardHeight)));

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::SetCursorScreenPos(
                ImVec2(last + 18.0f, row.y + 18.0f - (ImGui::GetTextLineHeight() * 0.5f)));
            ImGui::TextDisabled("Exit code");

            if (window != nullptr)
            {
                ImGui::PopFont();
                ImGui::PushFont(window->FontMono(), Window::kFigureSize);
            }

            ImGui::SetCursorScreenPos(ImVec2(last + 18.0f, row.y + 30.0f));
            accented(Palette::Color((verdict_then == 0) ? Accent::Ok : Accent::Required, dark),
                     (verdict_then == 0) ? "0" : "1");

            const float wide = ImGui::CalcTextSize("0").x;

            if (window != nullptr)
            {
                ImGui::PopFont();
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::SetCursorScreenPos(ImVec2(last + 18.0f + wide + 10.0f, row.y + 36.0f));

            if (verdict_then != verdict_now)
            {
                accented(Palette::Color(Accent::Active, dark), "the move changes it");
            }
            else if (verdict_then == 0)
            {
                ImGui::TextDisabled("the plan is satisfied");
            }
            else
            {
                ImGui::TextDisabled("Required still dominates");
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + Dpi(kCardHeight) + 10.0f));

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + room);

            if (moving)
            {
                ImGui::TextDisabled("Every figure is this run's, counted again with the move "
                                    "applied. Nothing is written until the plan is saved.");
            }
            else
            {
                ImGui::TextDisabled("Counted over the findings this run reported. Choose a "
                                    "guideline and a category to see what the move would do "
                                    "to them — a plan raises figures as well as lowering "
                                    "them.");
            }

            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Unindent(kPanePad);
        }

        ImGui::EndChild();

        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y), ImVec2(at.x + width, at.y),
                                            Palette::Color(Accent::Line, dark));
    }

    /* ---------------------------------------------------- the record page --- */

    std::vector<Editor::Source> Editor::Sources() const
    {
        std::vector<Source> all;

        Source own;

        own.label = "envy-ast-deviations.json";
        own.ours  = true;
        own.holds = deviations.Held();

        if (!own.holds.empty())
        {
            all.push_back(own);
        }

        Source mine;

        mine.label = plan.Name().empty() ? std::string(Plan::kFileName) : plan.Name();
        mine.ours  = true;
        mine.holds = plan.Carried();
        mine.moves = plan.Moves();

        if (!mine.holds.empty() || !mine.moves.empty())
        {
            all.push_back(mine);
        }

        /* Every plan the run answers for that this project does not own —
           the one named on the command line, or the chain the project's own
           extends. Without them the page reports on the last of the documents
           the analyser merged and calls that the schedule, which is how a
           project judged against `embedded` showed twelve findings plated
           *Proposed* against an empty record page. */
        for (const Plan& lent : borrowed)
        {
            Source from;

            from.label = lent.Name().empty() ? std::string("a plan with no name") : lent.Name();
            from.ours  = false;
            from.holds = lent.Carried();
            from.moves = lent.Moves();

            if (!from.holds.empty() || !from.moves.empty())
            {
                all.push_back(from);
            }
        }

        return all;
    }

    std::string Editor::Covers(const Record& record) const
    {
        if (record.file.empty())
        {
            return record.scope.empty() ? std::string("every file") : record.scope;
        }

        return Document::Relative(root, record.file) + ":" + std::to_string(record.line);
    }

    void Editor::DrawFrom(bool dark, const Source& source)
    {
        /* The project's own documents are named plainly; a borrowed one is
           outlined, the same mark an inherited re-categorization carries in the
           guideline list. It is the difference between a record this project
           made and one it acquired by naming somebody else's plan. */
        if (source.ours)
        {
            ImGui::TextDisabled("%s",
                                fitted(source.label, ImGui::GetContentRegionAvail().x).c_str());
        }
        else
        {
            outline(fitted(source.label, ImGui::GetContentRegionAvail().x - 16.0f).c_str(),
                    dark);
        }
    }

    void Editor::DrawReported(bool dark, const Report& report, float width, float height)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetColorU32(ImGuiCol_WindowBg));

        const bool open = ImGui::BeginChild("##reported", ImVec2(width, height));

        ImGui::PopStyleColor();

        if (!open)
        {
            ImGui::EndChild();

            return;
        }

        const std::vector<Source> sources = Sources();

        size_t   records   = 0U;
        size_t   moves     = 0U;
        uint32_t approved  = 0U;
        uint32_t inherited = 0U;

        for (const Source& source : sources)
        {
            records += source.holds.size();
            moves += source.moves.size();

            for (const Record& record : source.holds)
            {
                if (!record.approver.empty())
                {
                    approved += 1U;
                }

                if (!source.ours)
                {
                    inherited += 1U;
                }
            }
        }

        const float room = ImGui::GetContentRegionAvail().x - (kPanePad * 2.0f);

        ImGui::Dummy(ImVec2(0.0f, 14.0f));
        ImGui::Indent(kPanePad);

        /* The right edge of the strip, taken before anything is put on it. */
        const float right = ImGui::GetCursorPosX() + room;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        char deviations_said[64];
        char moves_said[64];
        char approved_said[64];

        std::snprintf(deviations_said, sizeof(deviations_said), "%zu deviation(s)", records);
        std::snprintf(moves_said, sizeof(moves_said), "%zu re-categorization(s)", moves);
        std::snprintf(approved_said, sizeof(approved_said), "%u approved",
                      static_cast<unsigned>(approved));

        plate(deviations_said, Accent::Required, dark, true);
        ImGui::SameLine(0.0f, 8.0f);
        plate(moves_said, Accent::Idle, dark, true);
        ImGui::SameLine(0.0f, 8.0f);
        plate(approved_said, Accent::Ok, dark, true);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorPosX(right - ImGui::CalcTextSize(kEvidenceLabel).x -
                             (ImGui::GetStyle().FramePadding.x * 2.0f));

        /* The schedule of records a compliance argument carries is the
           analyser's Schedule B now, in a document it writes and a person can
           sign. This button used to copy the same schedule assembled HERE as
           tab-separated text -- a second account of the records, written by
           the viewer and reproducible from no terminal -- and it is withdrawn
           rather than kept beside its replacement. */
        if (ImGui::Button(kEvidenceLabel))
        {
            evidence = true;
        }

        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Run this project again and write the compliance evidence -- "
                              "these records are its Schedule B");
        }

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        if (records > approved)
        {
            ImGui::Dummy(ImVec2(0.0f, 6.0f));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + room);

            char rest[320];

            if (inherited > 0U)
            {
                std::snprintf(rest, sizeof(rest),
                              "%zu of them are proposals: until an approver is named they "
                              "excuse nothing, and the findings they name still fail the "
                              "build. %u came with the plan this run was judged against, and "
                              "approving one of those is a decision about that plan rather "
                              "than about this project.",
                              records - approved, static_cast<unsigned>(inherited));
            }
            else
            {
                std::snprintf(rest, sizeof(rest),
                              "%zu of them are proposals: until an approver is named they "
                              "excuse nothing, and the findings they name still fail the "
                              "build.",
                              records - approved);
            }

            accented(Palette::Color(Accent::Required, dark), rest);

            ImGui::PopTextWrapPos();
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        ImGui::Unindent(kPanePad);

        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_PadOuterX |
                                      ImGuiTableFlags_NoSavedSettings;

        /* The sentence under the table is part of the page rather than the last
           row of it, so the room it needs is taken out before the table claims
           what is left. A scrolling table given the whole region pushes
           anything after it off the window. */
        const float rest_of_page = ImGui::GetContentRegionAvail().y - kListFoot;

        if (ImGui::BeginTable("##records", 7, flags, ImVec2(0.0f, rest_of_page)))
        {
            ImGui::TableSetupColumn("INSTRUMENT", ImGuiTableColumnFlags_WidthFixed, 118.0f);
            ImGui::TableSetupColumn("RULE", ImGuiTableColumnFlags_WidthFixed, 62.0f);
            ImGui::TableSetupColumn("GUIDELINE", ImGuiTableColumnFlags_WidthFixed, 104.0f);
            ImGui::TableSetupColumn("COVERS", ImGuiTableColumnFlags_WidthFixed, 190.0f);
            ImGui::TableSetupColumn("RATIONALE", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("FROM", ImGuiTableColumnFlags_WidthFixed, 150.0f);
            ImGui::TableSetupColumn("APPROVED", ImGuiTableColumnFlags_WidthFixed, 168.0f);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::TableHeadersRow();

            for (const Source& source : sources)
            {
                for (const Moved& entry : source.moves)
                {
                    const Guideline* described = Describes(report, entry.guideline);
                    const Category   to        = category_of(entry.to);

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    plate(entry.to.c_str(), accent_for(to), dark, false);

                    ImGui::TableSetColumnIndex(1);
                    accented(Palette::Color(accent_for(to), dark),
                             (described != nullptr) ? described->id.c_str()
                                                    : entry.guideline.c_str());

                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextDisabled("%s",
                                        (described != nullptr)
                                            ? short_reference(described->reference).c_str()
                                            : "");

                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextDisabled("every file");

                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextDisabled(
                        "%s",
                        fitted(entry.rationale, ImGui::GetContentRegionAvail().x).c_str());

                    ImGui::TableSetColumnIndex(5);
                    DrawFrom(dark, source);

                    ImGui::TableSetColumnIndex(6);
                    ImGui::TextDisabled("in the plan");
                }

                for (const Record& record : source.holds)
                {
                    const Guideline* described = Describes(report, record.guideline);

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    plate("Deviation", Accent::Required, dark, false);

                    ImGui::TableSetColumnIndex(1);
                    accented(Palette::Color(Accent::Required, dark),
                             (described != nullptr) ? described->id.c_str()
                                                    : record.guideline.c_str());

                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextDisabled("%s",
                                        (described != nullptr)
                                            ? short_reference(described->reference).c_str()
                                            : "");

                    ImGui::TableSetColumnIndex(3);

                    if (window != nullptr)
                    {
                        ImGui::PopFont();
                        ImGui::PushFont(window->FontMono(), kMono);
                    }

                    ImGui::TextDisabled(
                        "%s", fitted(Covers(record), ImGui::GetContentRegionAvail().x).c_str());

                    if (window != nullptr)
                    {
                        ImGui::PopFont();
                        ImGui::PushFont(window->FontBody(), Window::kSmallSize);
                    }

                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextDisabled(
                        "%s",
                        fitted(record.rationale, ImGui::GetContentRegionAvail().x).c_str());

                    ImGui::TableSetColumnIndex(5);
                    DrawFrom(dark, source);

                    ImGui::TableSetColumnIndex(6);

                    if (record.approver.empty())
                    {
                        accented(Palette::Color(Accent::Required, dark), "a proposal");
                    }
                    else
                    {
                        /* Who, and when. A record naming an approver and no date
                           is one the analyser warns about, so the date belongs
                           beside the name rather than only in the file. */
                        std::string agreed = record.approver;

                        if (!record.agreed_on.empty())
                        {
                            agreed += "  ·  " + Document::DayFirst(record.agreed_on);
                        }

                        accented(Palette::Color(Accent::Ok, dark),
                                 fitted(agreed, ImGui::GetContentRegionAvail().x).c_str());
                    }
                }
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::EndTable();
        }

        ImGui::Indent(kPanePad);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        if (sources.empty())
        {
            ImGui::TextDisabled("This project has recorded nothing, and the plan it was judged "
                                "against carries nothing either. A deviation is written from a "
                                "finding's own panel; a re-categorization is written on the "
                                "plan page beside this one.");
        }
        else
        {
            ImGui::TextDisabled("A record is written from a finding's own panel. This page is "
                                "where a hundred of them are read.");
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Unindent(kPanePad);

        ImGui::EndChild();
    }
} // namespace envy_ast::ui
