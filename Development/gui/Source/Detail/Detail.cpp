/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Detail.cpp
* Description: Drawing one finding in full.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: the covering
*                                    deviation record,
*                                    relative paths,
*                                    evidence answer redrawn
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Detail.hpp"
#include <Document.hpp>
#include <Palette.hpp>
#include <Platform.hpp>

#include <system_error>

#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Lines of source taken either side of the finding's own. */
        constexpr uint32_t kContext = 3U;

        /** @brief Inset of the pane's contents from its edges, in pixels. */
        constexpr float kPad = 20.0f;

        /** @brief Gap between the pane's sections, in pixels. */
        constexpr float kSectionGap = 14.0f;

        /* The design's numbers times the factor Window documents, and written
           that way on purpose: ImGui fits a face's ascent plus descent to the
           size it is given where the mock-up's CSS fits the em square, so a
           design's 20 is not ImGui's 20. */
        /** @brief Size the rule identifier is drawn at, in the fixed-width face. */
        constexpr float kRuleSize = 20.0f * Window::kMonoEm;

        /** @brief Size a line of source is drawn at. */
        constexpr float kCodeSize = 13.0f * Window::kMonoEm;

        /** @brief Gap between the gutter and the code, in pixels. */
        constexpr float kGutterGap = 14.0f;

        /** @brief Inset of the code block's contents from its edges, in pixels. */
        constexpr float kCodePad = 12.0f;

        /** @brief How opaque the band behind the finding's own line is. */
        constexpr float kBandAlpha = 0.13f;

        /** @brief How opaque the fill behind a category word is. */
        constexpr float kChipAlpha = 0.13f;

        /** @brief Width of the deviation dialog, in pixels. */
        constexpr float kDialogWidth = 720.0f;

        /* Tall enough that the approver row and the sentence explaining it are
           on screen without scrolling. They are the difference between a record
           and a proposal, and a reviewer who has to go looking for that control
           will not know they left it empty. */
        /** @brief Height of the deviation dialog, in pixels. */
        constexpr float kDialogHeight = 690.0f;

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
         * @brief Cut a line to a width and end it with an ellipsis.
         *
         * One pass through the font's own measurer, which stops at the first
         * glyph that does not fit and says where — so the cut lands on a glyph
         * boundary and never inside a multi-byte character.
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

            return std::string(text.c_str(), stop) + kEllipsis;
        }

        /**
         * @brief Whether a record's guideline names the one a finding reports.
         *
         * The rule `Deviations.cpp` applies to its own records, restated for
         * the records a plan carries: the identifier, or the number a
         * compliance document uses, matched on a component boundary so that
         * "Rule 11.4" never matches "Rule 111.4".
         *
         * @param written   What the record says.
         * @param guideline The rule identifier.
         * @param reference The guideline in full.
         * @return true when they name the same guideline.
         */
        bool names_guideline(const std::string& written, const std::string& guideline,
                             const std::string& reference)
        {
            if (written.empty())
            {
                return false;
            }

            if (written == guideline)
            {
                return true;
            }

            if ((reference.size() <= written.size()) ||
                (reference.compare(reference.size() - written.size(), written.size(),
                                   written) != 0))
            {
                return false;
            }

            return reference[reference.size() - written.size() - 1U] == ' ';
        }

        /**
         * @brief Whether a string holds anything but whitespace.
         * @param text The string.
         * @return true when it does.
         */
        bool has_words(const std::string& text)
        {
            return text.find_first_not_of(" \t\r\n") != std::string::npos;
        }

        /**
         * @brief Today's date, as a compliance record spells one.
         *
         * UTC, and deliberately not the machine's local zone: the date goes into
         * a document two organisations read, and one of them is not in this
         * time zone.
         *
         * @return The date as YYYY-MM-DD.
         */
        std::string today()
        {
            return Document::Today();
        }

        /**
         * @brief ImGui's own signature for the date field's filter.
         *
         * A thin adapter: `Document` keeps imgui out of its header, because the
         * format it owns is a property of the document rather than of the
         * toolkit drawing it.
         *
         * @param data The callback data.
         * @return Zero to accept, one to refuse the character.
         */
        int date_field(ImGuiInputTextCallbackData* data)
        {
            return static_cast<int>(Document::DateField(data));
        }

        /**
         * @brief One pill carrying a category: a tinted fill, a dot and the word.
         *
         * The same geometry the project page's pills use, so that a category
         * reads identically wherever it is shown.
         *
         * @param text What it says.
         * @param ink  The category's colour.
         * @param fill The same colour, at a fraction of its weight.
         */
        void category_chip(const char* text, unsigned int ink, unsigned int fill)
        {
            const float  pad_x = 11.0f;
            const float  pad_y = 4.0f;
            const float  lead  = 15.0f;
            const ImVec2 size  = ImGui::CalcTextSize(text);
            const ImVec2 whole(size.x + lead + (pad_x * 2.0f), size.y + (pad_y * 2.0f));
            const ImVec2 at = ImGui::GetCursorScreenPos();

            ImGui::Dummy(whole);

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(at, ImVec2(at.x + whole.x, at.y + whole.y), fill, 5.0f);
            draw->AddCircleFilled(ImVec2(at.x + pad_x + 3.5f, at.y + (whole.y * 0.5f)), 3.5f,
                                  ink);
            draw->AddText(ImVec2(at.x + pad_x + lead, at.y + pad_y), ink, text);
        }
    } // namespace

    void Detail::AttachWindow(Window* host)
    {
        window = host;
    }

    bool Detail::TakeWriteNotice()
    {
        return std::exchange(wrote, false);
    }

    void Detail::Extending(const std::string& plan_name)
    {
        extending = plan_name;

        /* The same name is the plan the run was judged against, when that is
           one this installation ships, and the records it carries are what a
           finding the run covered "from the plan" was covered by. Read here,
           once per run, rather than when a finding is opened. */
        ReadShipped(judged, judged_name, plan_name);
    }

    void Detail::ReadShipped(Plan& into, std::string& loaded, const std::string& name)
    {
        if (name == loaded)
        {
            return;
        }

        loaded = name;

        if (name.empty())
        {
            into.Clear();

            return;
        }

        /* Resolved exactly as the plan editor resolves a `--profile=` value:
           beside the analyser first, which is where the analyser itself looks.
           A path it cannot produce leaves the plan empty, and the pane says the
           record could not be read rather than inventing one. */
        into.OpenElsewhere(Plan::Resolve(Platform::FindAnalyser().path.parent_path(), name));
    }

    void Detail::Open(const std::string& project_root)
    {
        Clear();

        root = project_root;

        deviations.Open(project_root);
        plan.Open(project_root);
    }

    void Detail::Clear()
    {
        extract.Clear();

        notice.clear();
        notice_path.clear();
        rationale.clear();
        precautions.clear();
        approver.clear();
        agreed_on.clear();
        refusal.clear();

        chosen     = kNoFinding;
        close      = false;
        dialog     = Decision::None;
        editing    = false;
        notice_bad = false;
    }

    void Detail::Show(const Report& report, uint32_t finding)
    {
        if (finding >= report.Findings().size())
        {
            return;
        }

        const Finding& entry = report.Findings()[finding];

        chosen     = finding;
        dialog     = Decision::None;
        notice_bad = false;

        anchor_line = 0U;
        anchor_byte = 0U;
        head_line   = 0U;
        head_byte   = 0U;
        dragging    = false;
        copied      = false;
        rewind      = true;

        notice.clear();
        notice_path.clear();

        /* A record the project's plan inherited is in the shipped plan it
           extends, which nothing else here has read. */
        if (entry.record_source == "inherited")
        {
            ReadShipped(inherited, inherited_name, entry.record_plan);
        }

        /* The report's path is usually absolute and occasionally is not: the
           analyser writes the file exactly as the compilation database named it,
           and a database whose command says `clang -c sensor.c` leaves a relative
           name in the SARIF. There is no base in the document to resolve it
           against — SARIF would carry a uriBaseId and envy-ast writes none — so the
           project root is the only anchor this window has. It is tried second,
           never first, so a genuine absolute path is never re-rooted; and where
           the guess is wrong the extract simply says the file is not there,
           which is what it said before the guess existed. */
        std::filesystem::path file = Platform::FromUtf8(entry.path);

        if (file.is_relative() && !root.empty())
        {
            file = Platform::FromUtf8(root) / file;
        }

        extract.Open(file, entry.line, kContext);
    }

    bool Detail::TakeCloseRequest()
    {
        return std::exchange(close, false);
    }

    Detail::Decision Detail::Instrument(const Report& report) const
    {
        if (!Active() || (chosen >= report.Findings().size()))
        {
            return Decision::None;
        }

        const Category category = report.Findings()[chosen].category;

        /* The standard's own rule, and this project's: where a construct has
           no compliant form, the guideline's
           category says how the plan expresses it. A Required guideline is
           deviated from — an exception argued for one line, which presumes a
           compliant way to write that line exists. An Advisory one is
           Disapplied, which is the project saying it does not answer for the
           guideline at all; MISRA's re-categorization table permits no other
           guideline to be Disapplied, and permits no deviation whatever against
           a Mandatory one.

           Unknown gets neither, and that is the conservative half: a guideline
           the report did not describe might be Mandatory, and offering an
           instrument against it would be making that mistake blind. */
        if (category == Category::Required)
        {
            return Decision::Deviate;
        }

        if (category == Category::Advisory)
        {
            return Decision::Disapply;
        }

        return Decision::None;
    }

    const Moved* Detail::Withdrawn(const Report& report) const
    {
        if (!Active() || (chosen >= report.Findings().size()))
        {
            return nullptr;
        }

        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        return plan.Find(entry.rule_id,
                         (guideline != nullptr) ? guideline->reference : std::string());
    }

    uint32_t Detail::SameGuideline(const Report& report) const
    {
        if (!Active() || (chosen >= report.Findings().size()))
        {
            return 0U;
        }

        const std::string&          wanted = report.Findings()[chosen].rule_id;
        const std::vector<Finding>& all    = report.Findings();

        uint32_t count = 0U;

        for (const Finding& entry : all)
        {
            if (entry.rule_id == wanted)
            {
                ++count;
            }
        }

        return count;
    }

    const Record* Detail::Existing(const Report& report) const
    {
        if (!Active() || (chosen >= report.Findings().size()))
        {
            return nullptr;
        }

        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        /* Both spellings, because a record written by hand names the guideline
           the way a compliance document does. Looking only for the identifier
           made an existing record invisible and offered to write a second one
           beside it. */
        return deviations.Find(entry.rule_id,
                               (guideline != nullptr) ? guideline->reference : std::string(),
                               entry.path, entry.line);
    }

    Detail::Applied Detail::Covering(const Report& report) const
    {
        Applied found;

        if (!Active() || (chosen >= report.Findings().size()))
        {
            return found;
        }

        const Finding&    entry     = report.Findings()[chosen];
        const Guideline*  guideline = report.GuidelineFor(entry);
        const std::string reference =
            (guideline != nullptr) ? guideline->reference : std::string();

        /* The document the analyser says the record was written in. A report
           that does not say is read as the project's own records file, which is
           the one document this window writes records into. */
        const std::vector<Record>* held = &deviations.Held();

        if (entry.record_source == "plan")
        {
            /* The plan the run was judged against: a shipped one by the name it
               was given, or else the project's own, which is the plan this
               window passes by path. */
            const Plan& source = judged_name.empty() ? plan : judged;

            held           = &source.Carried();
            found.document = source.Path();
            found.named    = judged_name.empty() ? Relative(source.Path())
                                                 : ("the shipped plan '" + judged_name + "'");
        }
        else if (entry.record_source == "inherited")
        {
            held           = &inherited.Carried();
            found.document = inherited.Path();
            found.named    = "the shipped plan '" + entry.record_plan +
                             "', which the project's plan extends";
        }
        else
        {
            found.document = deviations.Path();
            found.named    = Relative(deviations.Path());
        }

        /* The analyser's own number first, believed only when the record there
           is about this finding: the same guideline, and anchored to this line
           or not anchored at all. */
        const std::string file = Document::Resolved(root, entry.path);
        const size_t      at   = static_cast<size_t>(entry.record_index);

        if (!entry.record_source.empty() && (at < held->size()))
        {
            const Record& candidate = (*held)[at];

            if (names_guideline(candidate.guideline, entry.rule_id, reference) &&
                (candidate.file.empty() ||
                 ((candidate.line == entry.line) &&
                  (Document::Resolved(root, candidate.file) == file))))
            {
                found.record = &candidate;
                found.number = at + 1U;

                return found;
            }
        }

        /* The records file was edited after the run and its records moved, or
           the report did not number them: the record anchored to this line. */
        if (entry.record_source.empty() || (entry.record_source == "deviations"))
        {
            const Record* anchored = Existing(report);

            if (anchored != nullptr)
            {
                found.record = anchored;
                found.number = static_cast<size_t>(anchored - deviations.Held().data()) + 1U;

                return found;
            }
        }

        if (found.named.empty())
        {
            found.missing = "The plan this run took the record from is not where this "
                            "installation keeps its plans, so who approved it and when cannot "
                            "be read here.";
        }
        else
        {
            found.missing = "No record for this finding is where the run found it in " +
                            found.named +
                            ": the document has changed since this run, so who approved it and "
                            "when cannot be read here.";
        }

        return found;
    }

    void Detail::DrawLabel(const char* text)
    {
        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::TextDisabled("%s", text);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }
    }

    void Detail::Draw(const Report& report, uint32_t position, uint32_t total, bool dark,
                      float width, float height)
    {
        if (!Active() || (chosen >= report.Findings().size()))
        {
            return;
        }

        /* Square, because this pane meets the list beside it edge to edge. The
           style rounds a child by ten pixels, which suits a card on the intake
           screen and shows a sliver of the ground behind it here. Popped
           immediately after the child opens: a child reads the style at its
           Begin, and nothing inside wants square corners. */
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);

        const bool open =
            ImGui::BeginChild("##detail", ImVec2(width, height), ImGuiChildFlags_None);

        ImGui::PopStyleVar();

        if (open)
        {
            DrawHeader(report, position, total, dark);

            ImGui::Separator();

            /* The room the actions need, taken from the strings they will draw
               at a width this frame already knows. A negative height then
               reserves it, so the buttons stay put while the body scrolls. */
            const float wrap   = width - (kPad * 2.0f);
            const float footer = ActionsHeight(report, wrap);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

            /* A finding opens at its top. The body is one child whichever
               finding it shows, so it kept the last one's scroll, and the next
               finding opened part-way down -- past what its guideline requires,
               to the record of the one before. */
            if (rewind)
            {
                ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));

                rewind = false;
            }

            const bool body = ImGui::BeginChild("##body", ImVec2(0.0f, -footer));

            ImGui::PopStyleColor();

            if (body)
            {
                DrawBody(report, dark);
            }

            ImGui::EndChild();

            DrawActions(report, dark);
        }

        ImGui::EndChild();

        /* Escape leaves. It is not in the design, which draws states rather than
           an inventory of controls, but a panel that replaces the findings table
           has to have a way back out of it — and the cross above is easy to miss.
           Suppressed while the dialog is up, where Escape means cancel it.

           **The arrows deliberately do nothing here.** Walking the scope from
           the keyboard was built and then removed, because Dear ImGui's own
           keyboard navigation is enabled and owns those keys: it takes ownership
           of them for moving focus, and IsKeyPressed then answers no to everyone
           else. Claiming them back would be this panel fighting the toolkit's
           navigation to add a control the design does not specify, and picking
           some other key would be inventing one. The list beside this pane is
           how the next finding is reached. */
        if ((dialog == Decision::None) && !ImGui::GetIO().WantTextInput &&
            ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            close = true;
        }

        /* Ctrl+C copies what is selected in the extract, and it is checked HERE
           — outside the code block's own child window — because that is the one
           place in this pane a key press is known to arrive. Escape has worked
           from here since the panel was built; the same call inside the child
           fired for neither Escape nor C, measured by making a plain 'c' copy
           and watching nothing happen. Which of Dear ImGui's mechanisms swallows
           it in there was not run to ground, and the fix that works is cheaper
           than the answer: ask at the level that answers.

           Not conditioned on the pointer still being over the block, which no
           text view anywhere requires — a reader selects, lets go, and reaches
           for the keyboard. Conditioned instead on no field wanting the
           keyboard, so the deviation dialog's own Ctrl+C stays with the box the
           caret is in. */
        if ((dialog == Decision::None) && !ImGui::GetIO().WantTextInput &&
            ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false) && AnySelected())
        {
            Copy(true);
        }
    }

    void Detail::DrawHeader(const Report& report, uint32_t position, uint32_t total, bool dark)
    {
        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        const unsigned int ink = Palette::Color(accent_for(entry.category), dark);

        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::Indent(kPad);

        /* The row's edges, before anything is placed on it. Read afterwards,
           GetContentRegionAvail() answers about the next row — which is how the
           project bar put its own pills off the edge of the window. */
        const float line_left  = ImGui::GetCursorPosX();
        const float line_right = line_left + ImGui::GetContentRegionAvail().x - kPad;
        const float row_y      = ImGui::GetCursorPosY();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), kRuleSize);
        }

        const float row_height = ImGui::GetTextLineHeight();

        accented(ink, entry.rule_id.c_str());

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::SameLine(0.0f, 12.0f);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        const float small_height = ImGui::GetTextLineHeight();

        ImGui::SetCursorPosY(row_y + ((row_height - small_height) * 0.5f) - 4.0f);

        category_chip(Report::Name(entry.category), ink,
                      Palette::Tint(accent_for(entry.category), dark, kChipAlpha));

        /* The counter and the way out, right-aligned from an edge taken before
           the identifier was drawn. */
        char place[64];

        std::snprintf(place, sizeof(place), "%u of %u", static_cast<unsigned>(position),
                      static_cast<unsigned>(total));

        const float counter = ImGui::CalcTextSize(place).x;
        const float cluster = counter + 12.0f + row_height;

        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(line_left, line_right - cluster));
        ImGui::SetCursorPosY(row_y + ((row_height - small_height) * 0.5f));
        ImGui::TextDisabled("%s", place);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::SameLine(0.0f, 12.0f);
        ImGui::SetCursorPosY(row_y);

        const ImVec2 corner = ImGui::GetCursorScreenPos();

        if (ImGui::InvisibleButton("##leave", ImVec2(row_height, row_height)))
        {
            close = true;
        }

        const bool over = ImGui::IsItemHovered();

        if (over)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Back to the findings (Esc)");
        }

        {
            ImDrawList*  draw = ImGui::GetWindowDrawList();
            const ImVec2 middle =
                ImVec2(corner.x + (row_height * 0.5f), corner.y + (row_height * 0.5f));
            const float half = 5.0f;
            const ImU32 stroke =
                over ? ImGui::GetColorU32(ImGuiCol_Text) : Palette::Color(Accent::Idle, dark);

            draw->AddLine(ImVec2(middle.x - half, middle.y - half),
                          ImVec2(middle.x + half, middle.y + half), stroke, 1.4f);
            draw->AddLine(ImVec2(middle.x - half, middle.y + half),
                          ImVec2(middle.x + half, middle.y - half), stroke, 1.4f);
        }

        /* The guideline in full — the standard, its edition and the number. A
           bare "Rule 15.6" is ambiguous the moment a project is judged against
           more than one standard, and this is the one place a reviewer reads
           the name rather than scanning past it. */
        ImGui::Dummy(ImVec2(0.0f, 6.0f));

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontHead(), Window::kBodySize + 2.0f);
        }

        ImGui::TextUnformatted((guideline != nullptr)
                                   ? guideline->reference.c_str()
                                   : "This rule is not in the loaded catalog");

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        /* A plan that moved this guideline is said out loud. The category above
           is the one it was judged at, and a reader who knows the standard's own
           would otherwise read the chip as a mistake. */
        if ((guideline != nullptr) && guideline->recategorized)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::TextDisabled("%s in the standard; the plan judges it %s.",
                                Report::Name(guideline->original),
                                Report::Name(guideline->category));

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        ImGui::Unindent(kPad);
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
    }

    void Detail::DrawBody(const Report& report, bool dark)
    {
        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        ImGui::Indent(kPad);

        const float wrap = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - kPad;

        ImGui::PushTextWrapPos(wrap);

        DrawLabel("WHAT THE GUIDELINE REQUIRES");

        if ((guideline != nullptr) && !guideline->description.empty())
        {
            ImGui::TextUnformatted(guideline->description.c_str());
        }
        else
        {
            /* The description comes off the report's own rule descriptor and
               nowhere else: reading a rule catalog to fill this in is forbidden
               outright, and would have this window
               describing a guideline the run may not even have loaded. */
            ImGui::TextDisabled(
                "The report describes no rule by this identifier, so there is nothing here to "
                "quote. What the analyser said about this line is below.");
        }

        ImGui::Dummy(ImVec2(0.0f, kSectionGap));

        DrawLabel("WHAT THE ANALYSER REPORTED");
        ImGui::TextUnformatted(entry.message.c_str());

        ImGui::Dummy(ImVec2(0.0f, kSectionGap));

        /* The label's row, and the hint on the far end of it. On its own line
           under the block it was one line too many for the body and came out
           half-clipped; here it costs no height at all and sits where a reader
           looking at the extract is already looking. */
        const float label_left = ImGui::GetCursorPosX();
        const bool  copyable   = extract.Ready() && (window != nullptr);

        /* The label sits on the button's baseline. A button is taller than a
           line of text by its frame padding, and a label placed beside one
           without being told so reads that much higher than the button's own. */
        if (copyable)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            ImGui::AlignTextToFramePadding();
            ImGui::PopFont();
        }

        DrawLabel("WHERE");

        if (copyable)
        {
            static const char* const kHint = "drag to select";
            static const char* const kCopy = "Copy";

            ImGui::PushFont(window->FontBody(), Window::kSmallSize);

            /* The button as well as the shortcut, and not only for the reader
               who does not know the shortcut: a keystroke is routed through the
               toolkit and can be claimed out from under this screen, where a
               button cannot. One of the two always works.

               An ordinary button with the style's own padding, sized to its
               label. The small one this was carries no vertical padding and
               only the horizontal, and its word sat against both ends. */
            const float button =
                ImGui::CalcTextSize(kCopy).x + (ImGui::GetStyle().FramePadding.x * 2.0f);
            const float room = ImGui::CalcTextSize(kHint).x + 10.0f + button;

            ImGui::SameLine();

            if ((wrap - room) > (label_left + 90.0f))
            {
                ImGui::SetCursorPosX(wrap - room);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", kHint);
                ImGui::SameLine(0.0f, 10.0f);

                if (ImGui::Button(kCopy))
                {
                    Copy(true);
                }

                ImGui::SetItemTooltip("Copies what is selected, or the whole extract when "
                                      "nothing is. Ctrl+C does the same.");
            }
            else
            {
                ImGui::NewLine();
            }

            ImGui::PopFont();
        }

        ImGui::PopTextWrapPos();

        DrawSource(report, dark);

        DrawRecord(report, dark);

        ImGui::Unindent(kPad);
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
    }

    size_t Detail::ColumnAt(const std::string& text, float dx)
    {
        /* One code point at a time, measured in the pushed face. A prefix
           measured from the start each step would be quadratic; a character
           width multiplied by an index would assume every glyph is the same
           width, which is true of the Latin ones in a fixed-width face and not
           of anything else a source file may hold. */
        size_t at    = 0U;
        size_t next  = 0U;
        float  x     = 0.0f;
        float  width = 0.0f;

        while (at < text.size())
        {
            next = at + 1U;

            /* Continuation bytes are 10xxxxxx; the offset lands on a lead byte,
               so a selection can never cut a character in half. */
            while ((next < text.size()) &&
                   ((static_cast<unsigned char>(text[next]) & 0xC0U) == 0x80U))
            {
                ++next;
            }

            width = ImGui::CalcTextSize(text.c_str() + at, text.c_str() + next).x;

            if (dx < (x + (width * 0.5f)))
            {
                return at;
            }

            x += width;
            at = next;
        }

        return text.size();
    }

    bool Detail::AnySelected() const
    {
        return (anchor_line != head_line) || (anchor_byte != head_byte);
    }

    void Detail::TrackSelection(const ImVec2& origin, float code_left, float step)
    {
        const std::vector<SourceLine>& lines = extract.Lines();

        if (lines.empty())
        {
            return;
        }

        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool   over  = ImGui::IsWindowHovered();

        if (over)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        }

        /* Which character the pointer is over, clamped into the block: a drag
           that leaves the bottom selects to the end rather than stopping, which
           is what every text view does and what a reader dragging quickly
           expects. */
        float row = (mouse.y - origin.y) / step;

        if (row < 0.0f)
        {
            row = 0.0f;
        }

        size_t index = static_cast<size_t>(row);

        if (index >= lines.size())
        {
            index = lines.size() - 1U;
        }

        const size_t byte = ColumnAt(lines[index].text, mouse.x - code_left);

        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            anchor_line = index;
            anchor_byte = byte;
            head_line   = index;
            head_byte   = byte;
            dragging    = true;
        }

        if (dragging)
        {
            head_line = index;
            head_byte = byte;

            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                dragging = false;
            }
        }
    }

    void Detail::Copy(bool selection_only)
    {
        std::string picked = selection_only ? SelectedText() : std::string();

        if (picked.empty())
        {
            /* Nothing picked out, so the whole extract: a reader who pressed a
               button labelled Copy with no selection wants the block, not
               silence. */
            const std::vector<SourceLine>& lines = extract.Lines();

            for (size_t row = 0U; row < lines.size(); ++row)
            {
                if (row > 0U)
                {
                    picked += '\n';
                }

                picked += lines[row].text;
            }
        }

        if (picked.empty())
        {
            return;
        }

        ImGui::SetClipboardText(picked.c_str());

        notice     = AnySelected() ? "The selected lines are on the clipboard."
                                   : "The extract is on the clipboard.";
        notice_bad = false;
        copied     = true;

        notice_path.clear();
    }

    void Detail::DrawSelection(ImDrawList* draw, size_t row, const ImVec2& origin,
                               float code_left, float line_height) const
    {
        if (!AnySelected())
        {
            return;
        }

        size_t first = anchor_line;
        size_t last  = head_line;
        size_t from  = anchor_byte;
        size_t to    = head_byte;

        /* Ordered here and nowhere else: the pair is kept as the pointer made
           it, because which end came first is what tells an upward drag from a
           downward one. */
        if ((last < first) || ((last == first) && (to < from)))
        {
            first = head_line;
            last  = anchor_line;
            from  = head_byte;
            to    = anchor_byte;
        }

        if ((row < first) || (row > last))
        {
            return;
        }

        const std::string& text = extract.Lines()[row].text;

        const size_t begin = (row == first) ? from : 0U;
        const size_t end   = (row == last) ? to : text.size();

        const float x0 = code_left + ImGui::CalcTextSize(text.c_str(), text.c_str() + begin).x;

        float x1 = code_left + ImGui::CalcTextSize(text.c_str(), text.c_str() + end).x;

        /* A line selected through to its end shows a little past its last
           character, which is how a reader sees that the newline went with it. */
        if ((row < last) && (end >= text.size()))
        {
            x1 += ImGui::CalcTextSize(" ").x;
        }

        if (x1 <= x0)
        {
            return;
        }

        draw->AddRectFilled(ImVec2(x0, origin.y), ImVec2(x1, origin.y + line_height),
                            ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
    }

    std::string Detail::Relative(const std::string& path) const
    {
        return Document::Relative(root, path);
    }

    std::string Detail::SelectedText() const
    {
        if (!AnySelected())
        {
            return std::string();
        }

        size_t first = anchor_line;
        size_t last  = head_line;
        size_t from  = anchor_byte;
        size_t to    = head_byte;

        if ((last < first) || ((last == first) && (to < from)))
        {
            first = head_line;
            last  = anchor_line;
            from  = head_byte;
            to    = anchor_byte;
        }

        const std::vector<SourceLine>& lines = extract.Lines();

        std::string picked;
        size_t      begin = 0U;
        size_t      end   = 0U;

        for (size_t row = first; (row <= last) && (row < lines.size()); ++row)
        {
            begin = (row == first) ? from : 0U;
            end   = (row == last) ? to : lines[row].text.size();

            if (end > lines[row].text.size())
            {
                end = lines[row].text.size();
            }

            if (row > first)
            {
                picked += '\n';
            }

            if (end > begin)
            {
                picked.append(lines[row].text, begin, end - begin);
            }
        }

        return picked;
    }

    void Detail::DrawSource(const Report& report, bool dark)
    {
        const Finding& entry = report.Findings()[chosen];

        /* The region, before a character of it is spent. Everything below is
           laid out against this number rather than against what the previous
           line happened to leave. */
        const float region = ImGui::GetContentRegionAvail().x - kPad;

        char where[600];

        std::snprintf(where, sizeof(where), "%s:%u:%u", Relative(entry.path).c_str(),
                      static_cast<unsigned>(entry.line), static_cast<unsigned>(entry.column));

        if (!extract.Ready())
        {
            /* No extract is an ordinary state, not a failure: a report outlives
               the tree it was made from. The location still stands, and the
               reason is said in words rather than left as an empty box. */
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            ImGui::TextUnformatted(fitted(std::string(where), region).c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + region);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            accented(Palette::Color(Accent::Required, dark), extract.Problem().c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::PopTextWrapPos();

            return;
        }

        const std::vector<SourceLine>& lines = extract.Lines();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), kCodeSize);
        }

        /* Every width the block needs, measured in the face it will be drawn in
           before anything is placed. Measuring the gutter in the interface font
           and drawing it in the fixed-width one is exactly how the project
           page's finding counts ended up outside their panel. */
        const float line_height = ImGui::GetTextLineHeight();
        const float gutter =
            ImGui::CalcTextSize("0").x * static_cast<float>(extract.GutterDigits());

        float widest = 0.0f;

        for (const SourceLine& line : lines)
        {
            widest = std::max(widest, ImGui::CalcTextSize(line.text.c_str()).x);
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        const float gap     = 3.0f;
        const float content = gutter + kGutterGap + widest;
        const float rows    = static_cast<float>(lines.size() + 1U);

        float block = (kCodePad * 2.0f) + (rows * (line_height + gap));

        if ((content + (kCodePad * 2.0f)) > region)
        {
            block += ImGui::GetStyle().ScrollbarSize;
        }

        /* The block's own ground, its corners and its inset are all read by
           BeginChild at the moment it opens, so all three are popped the
           instant it has.

           **ImGuiChildFlags_AlwaysUseWindowPadding is what makes the inset exist
           at all**, and it is not a preference. A child window ignores
           style.WindowPadding unless it has a border or is told this — so the
           padding pushed on the line above was read, applied, and then zeroed,
           and the gutter sat flat against the block's own edge. Pushing a
           larger number would never have fixed it: the flag is the mechanism. */
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetColorU32(ImGuiCol_WindowBg));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kCodePad, kCodePad));

        const bool open = ImGui::BeginChild("##code", ImVec2(region, block),
                                            ImGuiChildFlags_AlwaysUseWindowPadding,
                                            ImGuiWindowFlags_HorizontalScrollbar);

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();

        if (open)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, gap));

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            ImGui::TextDisabled(
                "%s", fitted(std::string(where), ImGui::GetContentRegionAvail().x).c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
                ImGui::PushFont(window->FontMono(), kCodeSize);
            }

            const float band = std::max(content, ImGui::GetContentRegionAvail().x);

            /* The band behind the finding's own line is the category's colour at
               a tenth of its weight. That is the one place a category colour is
               allowed near the extract, and it is allowed because it is saying
               the category — the tokens above and below it never are. */
            const unsigned int fill =
                Palette::Tint(accent_for(entry.category), dark, kBandAlpha);
            const unsigned int number = Palette::Color(Accent::Idle, dark);

            ImDrawList* draw = ImGui::GetWindowDrawList();

            /* The block's geometry, settled before a character of it is drawn.
               Every line's position follows from it by arithmetic — the row
               height and the spacing pushed above are both constants — so the
               pointer can be turned into a character without asking where
               anything ended up. */
            const ImVec2 first_at  = ImGui::GetCursorScreenPos();
            const float  code_left = first_at.x + gutter + kGutterGap;
            const float  step      = line_height + gap;

            TrackSelection(first_at, code_left, step);

            ImVec2      at;
            std::string ordinal;
            float       x     = 0.0f;
            float       digit = 0.0f;
            const char* begin = nullptr;
            const char* stop  = nullptr;
            size_t      row   = 0U;

            for (const SourceLine& line : lines)
            {
                at      = ImGui::GetCursorScreenPos();
                ordinal = std::to_string(line.number);

                if (line.number == extract.Focus())
                {
                    draw->AddRectFilled(ImVec2(at.x - 4.0f, at.y),
                                        ImVec2(at.x + band, at.y + line_height), fill, 3.0f);
                }

                /* Under the text and over the category band: what a reader has
                   picked out is the nearer of the two statements. */
                DrawSelection(draw, row, at, code_left, line_height);

                digit = ImGui::CalcTextSize(ordinal.c_str()).x;

                draw->AddText(ImVec2(at.x + gutter - digit, at.y), number, ordinal.c_str());

                x = code_left;

                for (const Span& span : line.spans)
                {
                    begin = line.text.c_str() + span.begin;
                    stop  = line.text.c_str() + span.end;

                    draw->AddText(ImVec2(x, at.y), Palette::Syntax(span.token, dark), begin,
                                  stop);

                    x += ImGui::CalcTextSize(begin, stop).x;
                }

                /* The row is claimed rather than drawn: the text went onto the
                   draw list directly, and this is what advances the cursor and
                   tells the child how wide its content is. */
                ImGui::Dummy(ImVec2(content, line_height));

                ++row;
            }

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::PopStyleVar();
        }

        ImGui::EndChild();
    }

    bool Detail::NoteBelowActions(const Report& report) const
    {
        /* Where there is no instrument the note is the only thing saying why,
           and it has no control to hang from, so it stays whatever the room. */
        const Decision what = Instrument(report);

        return !compact || ((what != Decision::Deviate) && (what != Decision::Disapply));
    }

    float Detail::ActionsHeight(const Report& report, float wrap) const
    {
        /* The button row, the air above it, and the air below the last line of
           prose. Without the last of those the note ends on the pane's own
           bottom edge, which reads as text that has been cut off rather than
           text that has finished. */
        float total = ImGui::GetFrameHeightWithSpacing() + (kSectionGap * 2.0f) + 10.0f;

        const std::string state = CoverageLine(report, nullptr);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        if (NoteBelowActions(report))
        {
            total += ImGui::CalcTextSize(ActionNote(report), nullptr, false, wrap).y;
        }

        if (!state.empty())
        {
            total += ImGui::CalcTextSize(state.c_str(), nullptr, false, wrap).y +
                     ImGui::GetStyle().ItemSpacing.y;
        }

        if (!notice.empty())
        {
            total += ImGui::CalcTextSize(notice.c_str(), nullptr, false, wrap).y +
                     ImGui::GetStyle().ItemSpacing.y;
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        return total;
    }

    std::string Detail::CoverageLine(const Report& report, std::string* full) const
    {
        const Finding& entry = report.Findings()[chosen];
        const Moved*   gone  = Withdrawn(report);

        if (full != nullptr)
        {
            full->clear();
        }

        /* A withdrawn guideline is not a suppressed finding: the run reported
           this one, so the plan the run used did not carry the entry. Saying
           which of the two states the reader is in is the whole point of the
           line. */
        if (gone != nullptr)
        {
            return "This project's plan withdraws " + gone->guideline +
                   ", and this run was not judged against that plan — re-analyse, or choose "
                   "the project's own plan, and these findings stop counting.";
        }

        const Record* held = Existing(report);

        /* A finding a record covered is said about in the record's own card in
           the body, with the record beside it; saying it here as well spent a
           line of the footer, which is a line the body is read in. */
        if (entry.covered != Coverage::None)
        {
            return std::string();
        }

        if (held != nullptr)
        {
            /* Named relative to the project, as every file on this pane is; the
               whole path is the line's tooltip. */
            if (full != nullptr)
            {
                *full = deviations.Path();
            }

            return "Recorded in " + Relative(deviations.Path()) +
                   ", after this run. The next run reads it.";
        }

        return std::string();
    }

    const char* Detail::ActionNote(const Report& report) const
    {
        const Category category = report.Findings()[chosen].category;

        if (category == Category::Mandatory)
        {
            return "MISRA permits no deviation against a Mandatory guideline, so the only "
                   "thing "
                   "a reviewer can say about this finding is that the analyser is wrong — and "
                   "that is a bug report, not a compliance record.";
        }

        if (category == Category::Required)
        {
            /* The scope is stated out loud because a reader asked, which is the
               only evidence that matters: a deviation is anchored to *this*
               file and *this* line, and the Disapply below is guideline-wide.
               The two instruments differ in what they cover as much as in what
               they are called, and a panel that says only the second teaches
               half the model. */
            return "A deviation covers this one finding — this file, this line — and nothing "
                   "else: the same construct elsewhere is reported again and needs its own "
                   "record. It needs a written rationale, it is printed with the report, and "
                   "the finding stays in the report and stays counted. A deviation only stops "
                   "it failing the build.";
        }

        if (category == Category::Advisory)
        {
            /* Not a deviation, and the difference is the standard's. MISRA's
               re-categorization table permits an Advisory guideline to be
               Disapplied and permits that of no other category; a deviation is
               the instrument for a Required one. */
            return "An Advisory guideline is not deviated from — it is Disapplied, which is "
                   "the "
                   "project stating that it does not answer for the guideline at all. That is "
                   "a "
                   "decision about every finding of it, in every file, and it is written into "
                   "the project's plan rather than beside this line.";
        }

        return "The report gives this rule no category, so whether the standard permits a "
               "deviation against it cannot be answered here — and a guideline nobody can "
               "name the category of might be one that permits none.";
    }

    void Detail::DrawActions(const Report& report, bool dark)
    {
        const Finding& entry = report.Findings()[chosen];
        const Decision what  = Instrument(report);

        ImGui::Indent(kPad);
        ImGui::Dummy(ImVec2(0.0f, 4.0f));

        const float wrap = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - kPad;

        /* One control, named for the instrument the category admits, and
           constructed only where there is one. The guard is here rather than
           inside the dialog: a control that opens and then refuses has already
           taught the wrong thing. */
        const char* label = nullptr;

        if (what == Decision::Deviate)
        {
            label = (Existing(report) != nullptr) ? "Edit the deviation…" : "Deviate…";
        }
        else if (what == Decision::Disapply)
        {
            label = (Withdrawn(report) != nullptr) ? "Edit the disapplication…" : "Disapply…";
        }

        if (label != nullptr)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, Palette::Color(Accent::Active, dark));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Palette::Color(Accent::Active, dark));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, Palette::Color(Accent::Active, dark));
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::OnActive(dark));

            if (ImGui::Button(label))
            {
                OpenDialog(report, what);
            }

            ImGui::PopStyleColor(4);

            /* Short of room, what the instrument covers is said where it is
               chosen rather than in a paragraph under the buttons, which would
               otherwise take the lines the finding itself is read in. */
            if (!NoteBelowActions(report) && ImGui::BeginItemTooltip())
            {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
                ImGui::TextUnformatted(ActionNote(report));
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }

            ImGui::SameLine(0.0f, 10.0f);
        }

        if (ImGui::Button("Report as tool defect"))
        {
            CopyDefectReport(report);
        }

        ImGui::SetItemTooltip(
            "Puts a complete report on the clipboard. envy-ast reaches no "
            "network, so nothing is sent from here.");

        ImGui::SameLine(0.0f, 10.0f);

        /* Reserved, and **drawn disabled rather than left out** — the user's
           instruction of 2026-09-15. It is the one control on this panel that
           is offered without being available, so it says so on hover instead of
           doing nothing when pressed, which is the distinction that
           actually matters: a Mandatory finding gets no Deviate button because
           the standard forbids the instrument, while this one exists and is
           simply not built. */
        ImGui::BeginDisabled();
        ImGui::Button("AI Fix");
        ImGui::EndDisabled();

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("Not built yet. Reserved for a suggested rewrite of this line.");
        }

        ImGui::PushTextWrapPos(wrap);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        std::string       state_path;
        const std::string state = CoverageLine(report, &state_path);

        if (!state.empty())
        {
            PathLine(Palette::Color((entry.covered == Coverage::Approved) ? Accent::Ok
                                                                          : Accent::Required,
                                    dark),
                     state, state_path);
        }

        if (NoteBelowActions(report))
        {
            ImGui::TextDisabled("%s", ActionNote(report));
        }

        if (!notice.empty())
        {
            PathLine(Palette::Color(notice_bad ? Accent::Mandatory : Accent::Ok, dark), notice,
                     notice_path);
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::PopTextWrapPos();
        ImGui::Unindent(kPad);
    }

    void Detail::DrawRecord(const Report& report, bool dark)
    {
        const Finding& entry = report.Findings()[chosen];

        if (entry.covered == Coverage::None)
        {
            return;
        }

        const Applied found      = Covering(report);
        const Record* record     = found.record;
        const bool    approved   = (entry.covered == Coverage::Approved);
        const bool    signed_now = (record != nullptr) && has_words(record->approver);
        const Accent  state      = approved ? Accent::Ok : Accent::Required;

        /* Approved or proposed is the run's answer, from the report, and the
           chip says it. Who agreed it and when are only in the record, read
           now — so where the two disagree the record has changed since the run,
           and that is said rather than shown as if the run had read it. */
        std::string who;
        std::string changed;
        std::string dated;

        if ((record != nullptr) && has_words(record->agreed_on))
        {
            dated = Document::DayFirst(record->agreed_on);
        }

        if (record == nullptr)
        {
            who = approved ? "as this run read it" : "nobody has approved it";
        }
        else if (approved && signed_now)
        {
            who = "by " + record->approver +
                  (dated.empty() ? ", with no date" : (" on " + dated));
        }
        else if (!approved && !signed_now)
        {
            who = "nobody has approved it" +
                  (dated.empty() ? std::string() : (", dated " + dated));
        }
        else if (signed_now)
        {
            who     = "nobody had approved it when this run read it";
            changed = "Approved since, by " + record->approver +
                      (dated.empty() ? std::string() : (" on " + dated)) +
                      ". The next run reads it as approved.";
        }
        else
        {
            who = "as this run read it";
            changed =
                "The record names no approver now, so the next run counts this finding as "
                "a proposal.";
        }

        if ((record != nullptr) && !entry.rationale.empty() &&
            (record->rationale != entry.rationale))
        {
            changed += changed.empty() ? std::string() : std::string(" ");
            changed +=
                "Its rationale has been edited since this run; below is the record as it "
                "stands.";
        }

        /* What the run did with the finding, which the record does not say. */
        const char* const consequence =
            approved
                ? "The run read it as approved. The finding is still reported and still "
                  "counted; only the verdict lets it pass."
                : "An unapproved record is a proposal: the run counted this finding against "
                  "the plan exactly as if there were none.";

        std::string where;

        if (record != nullptr)
        {
            where = found.named + ", record " + std::to_string(found.number);

            if (!record->file.empty())
            {
                where += " — anchored to this line";
            }
            else if (!record->scope.empty())
            {
                where += " — covers " + record->scope;
            }
            else
            {
                where += " — covers this guideline in every file";
            }
        }

        ImGui::Dummy(ImVec2(0.0f, kSectionGap));

        DrawLabel("THE DEVIATION RECORD");

        /* The card's edges, taken before anything is placed in it. */
        const float  region = ImGui::GetContentRegionAvail().x - kPad;
        const float  left   = ImGui::GetCursorPosX();
        const ImVec2 top    = ImGui::GetCursorScreenPos();

        ImDrawList* draw = ImGui::GetWindowDrawList();

        /* The text into the upper channel, and the ground into the lower one
           once the text has said how tall it is: measuring the card first would
           be laying it out twice, and the two layouts would drift. */
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + kCodePad);
        ImGui::Indent(kCodePad);
        ImGui::PushTextWrapPos(left + region - kCodePad);

        const float row_y = ImGui::GetCursorPosY();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        /* The chip's own padding, as category_chip lays it out. */
        const float chip = ImGui::GetTextLineHeight() + 8.0f;

        category_chip(approved ? "Approved" : "Proposed", Palette::Color(state, dark),
                      Palette::Tint(state, dark, kChipAlpha));

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetCursorPosY(row_y + ((chip - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextUnformatted(who.c_str());

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        if (record != nullptr)
        {
            PathLine(ImGui::GetColorU32(ImGuiCol_TextDisabled), where, found.document);
        }
        else
        {
            accented(Palette::Color(Accent::Required, dark), found.missing.c_str());
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0.0f, 2.0f));

        /* The record's own words where it was found, and the report's — the
           justification the run printed — where it was not. */
        const std::string& why = (record != nullptr) ? record->rationale : entry.rationale;

        DrawLabel("RATIONALE");

        if (has_words(why))
        {
            ImGui::TextUnformatted(why.c_str());
        }
        else
        {
            ImGui::TextDisabled("None is recorded.");
        }

        if ((record != nullptr) && has_words(record->precautions))
        {
            ImGui::Dummy(ImVec2(0.0f, 2.0f));

            DrawLabel("PRECAUTIONS");
            ImGui::TextUnformatted(record->precautions.c_str());
        }

        ImGui::Dummy(ImVec2(0.0f, 2.0f));

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        accented(Palette::Color(state, dark), consequence);

        if (!changed.empty())
        {
            accented(Palette::Color(Accent::Required, dark), changed.c_str());
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::PopTextWrapPos();
        ImGui::Unindent(kCodePad);

        const float bottom = ImGui::GetItemRectMax().y + kCodePad;

        draw->ChannelsSetCurrent(0);
        draw->AddRectFilled(top, ImVec2(top.x + region, bottom),
                            ImGui::GetColorU32(ImGuiCol_WindowBg), 8.0f);
        draw->ChannelsMerge();

        /* The ground was painted, not submitted, so the card claims its last
           strip of padding with an item: a child's extent grows from what is
           submitted into it, and a scroll range short of the card's bottom
           would never show it. */
        ImGui::SetCursorScreenPos(ImVec2(top.x, bottom));
        ImGui::Dummy(ImVec2(region, 0.0f));
    }

    void Detail::PathLine(unsigned int colour, const std::string& text, const std::string& full)
    {
        accented(colour, text.c_str());

        if (full.empty())
        {
            return;
        }

        /* Forward-slashed, as the relative spelling beside it is: a path put
           together from a build-time directory and a file name otherwise
           reads with both separators in it. */
        std::string whole = full;

        std::replace(whole.begin(), whole.end(), '\\', '/');

        ImGui::SetItemTooltip("%s", whole.c_str());
    }

    void Detail::CopyDefectReport(const Report& report)
    {
        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        std::string text;

        text += "envy-ast — suspected defect in the analyser\n\n";
        text += "Guideline: ";
        text += (guideline != nullptr) ? guideline->reference : std::string("(not catalogued)");
        text += "  [" + entry.rule_id + "]\n";
        text += "Category:  ";
        text += Report::Name(entry.category);
        text += "\n";

        char where[512];

        std::snprintf(where, sizeof(where), "Location:  %s:%u:%u\n", entry.path.c_str(),
                      static_cast<unsigned>(entry.line), static_cast<unsigned>(entry.column));
        text += where;

        text += "Reported:  ";
        text += entry.message;
        text += "\n";

        if (extract.Ready())
        {
            text += "Line:      ";
            text += extract.FocusText();
            text += "\n";
        }
        else if (!extract.Problem().empty())
        {
            text += "Line:      ";
            text += extract.Problem();
            text += "\n";
        }

        text += "\nWhy this looks wrong:\n  (say what the code does, and what the guideline "
                "asks for)\n";

        /* The rule wording is never quoted, here or anywhere: MISRA's prose is
           copyrighted, and a defect report is a document that leaves this
           machine. The guideline is named by number, which is a fact. */
        ImGui::SetClipboardText(text.c_str());

        notice     = "A complete report is on the clipboard. Paste it into a bug report.";
        notice_bad = false;

        notice_path.clear();
    }

    void Detail::OpenDialog(const Report& report, Decision what)
    {
        dialog  = what;
        editing = false;

        refusal.clear();
        rationale.clear();
        precautions.clear();
        approver.clear();
        agreed_on.clear();

        if (what == Decision::Disapply)
        {
            const Moved* gone = Withdrawn(report);

            if (gone != nullptr)
            {
                editing   = true;
                rationale = gone->rationale;
            }

            return;
        }

        const Record* held = Existing(report);

        if (held != nullptr)
        {
            editing     = true;
            rationale   = held->rationale;
            precautions = held->precautions;
            approver    = held->approver;

            /* The record's own date, turned round where it was written before
               this window kept dates day-first. Shown in the order the field
               takes, and written back in that order the next time this record is
               saved — which migrates it once, with a person watching, rather
               than rewriting somebody's evidence behind their back. */
            agreed_on = Document::DayFirst(held->agreed_on);
        }
        else
        {
            /* A new record is dated today unless the reader says otherwise.
               The date is only meaningful once an approver is named, and
               filling it in beforehand costs nothing: a proposal carrying a
               date is still a proposal, and the analyser warns about the
               opposite case — an approver with no date at all. */
            agreed_on = Document::Today();
        }
    }

    void Detail::DrawModal(const Report& report, bool dark)
    {
        if (dialog == Decision::None)
        {
            return;
        }

        if (!Active() || (chosen >= report.Findings().size()))
        {
            dialog = Decision::None;

            return;
        }

        /* Belt and braces: the control is not constructed
           against a category that admits no instrument, so this can only be
           reached by the selection moving under an open dialog — and the answer
           to that is to shut it, not to let it record. It also catches the
           selection moving from a Required finding to an Advisory one, where the
           dialog on screen would be for the wrong instrument entirely. */
        if (Instrument(report) != dialog)
        {
            dialog = Decision::None;

            return;
        }

        const bool  withdrawing = (dialog == Decision::Disapply);
        const char* title       = withdrawing ? "Disapply a guideline" : "Record a deviation";

        ImGui::OpenPopup(title);

        const ImGuiViewport* viewport = ImGui::GetMainViewport();

        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x * 0.5f),
                                       viewport->WorkPos.y + (viewport->WorkSize.y * 0.5f)),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));

        const float dialog_width = std::min(kDialogWidth, viewport->WorkSize.x - 60.0f);

        /* The withdrawal form is the shorter of the two — it has no anchor and no
           approver — so it is given less room rather than the same box with a
           gap in it. */
        const float wanted        = withdrawing ? (kDialogHeight - 130.0f) : kDialogHeight;
        const float dialog_height = std::min(wanted, viewport->WorkSize.y - 60.0f);

        ImGui::SetNextWindowSize(ImVec2(dialog_width, dialog_height), ImGuiCond_Always);

        if (!ImGui::BeginPopupModal(title, nullptr,
                                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings))
        {
            return;
        }

        const float wrap = ImGui::GetCursorPosX() + dialog_width - 30.0f;

        ImGui::PushTextWrapPos(wrap);

        if (withdrawing)
        {
            ImGui::TextDisabled(
                "Disapplying withdraws a guideline from this project altogether: every finding "
                "of it stops being reported and stops counting, in every file. It is not about "
                "the finding you were reading. The standard permits it for an Advisory "
                "guideline and for no other.");
        }
        else
        {
            ImGui::TextDisabled(
                "A deviation is a scoped, justified permission to violate one guideline. The "
                "finding stays in the report and stays counted — it is the evidence the "
                "argument is made of — and only the verdict stops treating it as a failure.");
        }

        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(1.0f, 8.0f));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 8.0f));

        const float footer = ImGui::GetFrameHeightWithSpacing() + 40.0f;

        ImGui::BeginChild("##record", ImVec2(0.0f, -footer));

        /* The form's own right edge, taken inside the form and before anything
           is placed in it. The dialog's `wrap` above is a coordinate in the
           popup's space and is a dozen pixels wider than this child, so prose
           wrapped at it ran under the scrollbar and lost its last glyphs. A
           width is only meaningful in the window it was measured in. */
        const float form_wrap = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;

        if (withdrawing)
        {
            DrawDisapplyForm(report, dark, form_wrap);
        }
        else
        {
            DrawDeviationForm(report, dark, form_wrap);
        }

        ImGui::EndChild();

        ImGui::Separator();

        const Finding&    entry     = report.Findings()[chosen];
        const Guideline*  guideline = report.GuidelineFor(entry);
        const std::string reference =
            (guideline != nullptr) ? guideline->reference : std::string();

        const bool complete = has_words(rationale);

        ImGui::BeginDisabled(!complete);

        const char* commit = withdrawing ? (editing ? "Save the decision" : "Disapply")
                                         : (editing ? "Save the record" : "Record");

        if (ImGui::Button(commit))
        {
            std::string failure;

            if (withdrawing)
            {
                /* The plan the run was judged against is what a newly created
                   project plan extends, so the project's own decisions read as a
                   diff rather than as a replacement. Where the project already
                   has a plan, Plan::Disapply leaves that choice alone. */
                const Guideline* described = report.GuidelineFor(entry);

                if (plan.Disapply(entry.rule_id,
                                  (described != nullptr) ? described->reference : std::string(),
                                  rationale, extending, failure))
                {
                    notice      = "Written to " + Relative(plan.Path()) +
                                  ". It takes effect on the next run judged against that plan.";
                    notice_path = plan.Path();
                    notice_bad  = false;
                    wrote       = true;
                    dialog      = Decision::None;

                    ImGui::CloseCurrentPopup();
                }
                else
                {
                    refusal = failure;
                }
            }
            else
            {
                Record record;

                /* The record this replaces, when there is one. Its guideline keeps
                   the spelling it was written with — "Rule 15.6" in a record a
                   person wrote is theirs, and saving a rationale is not a reason
                   to rename it. */
                const Record* held = Existing(report);

                /* The file relative to the project root, `/`-separated — the
                   anchor a CI checkout elsewhere still matches, and one that
                   carries no home directory into a committed document.
                   Deviations::Write would store it that way whatever it was
                   handed; saying so here keeps the panel's own record of what
                   it wrote honest. */
                record.guideline   = (held != nullptr) ? held->guideline : entry.rule_id;
                record.file        = deviations.Anchor(entry.path);
                record.line        = entry.line;
                record.text        = extract.Ready() ? extract.FocusText() : std::string();
                record.rationale   = rationale;
                record.precautions = precautions;
                record.approver    = approver;
                record.agreed_on   = agreed_on;

                if (has_words(record.approver) && !has_words(record.agreed_on))
                {
                    record.agreed_on = today();
                }

                if (deviations.Write(record, reference, failure))
                {
                    notice =
                        "Recorded in " + Relative(deviations.Path()) +
                        ". It takes effect on the next run — re-analyse to see the verdict "
                        "change.";
                    notice_path = deviations.Path();
                    notice_bad  = false;
                    wrote       = true;
                    dialog      = Decision::None;

                    ImGui::CloseCurrentPopup();
                }
                else
                {
                    refusal = failure;
                }
            }
        }

        ImGui::EndDisabled();

        if (!complete)
        {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::AlignTextToFramePadding();
            accented(Palette::Color(Accent::Required, dark),
                     withdrawing
                         ? "A guideline is withdrawn with a reason or not at all."
                         : "A rationale is what makes this a record rather than a switch.");
        }

        if (editing)
        {
            ImGui::SameLine(0.0f, 12.0f);

            if (ImGui::Button(withdrawing ? "Apply it again" : "Remove"))
            {
                std::string failure;

                const bool gone = withdrawing
                                      ? plan.Restore(entry.rule_id, reference, failure)
                                      : deviations.Remove(entry.rule_id, reference, entry.path,
                                                          entry.line, failure);

                if (gone)
                {
                    notice = withdrawing
                                 ? ("The guideline is back in " + Relative(plan.Path()) +
                                    ". The next run reports it again.")
                                 : ("The record is gone from " + Relative(deviations.Path()) +
                                    ". The next run counts this finding again.");
                    notice_path = withdrawing ? plan.Path() : deviations.Path();
                    notice_bad  = false;
                    wrote       = true;
                    dialog      = Decision::None;

                    ImGui::CloseCurrentPopup();
                }
                else
                {
                    refusal = failure;
                }
            }
        }

        ImGui::SameLine(0.0f, 12.0f);

        if (ImGui::Button("Cancel"))
        {
            dialog = Decision::None;

            ImGui::CloseCurrentPopup();
        }

        if (!refusal.empty())
        {
            ImGui::PushTextWrapPos(wrap);
            accented(Palette::Color(Accent::Mandatory, dark), refusal.c_str());
            ImGui::PopTextWrapPos();
        }

        ImGui::EndPopup();
    }

    void Detail::DrawDeviationForm(const Report& report, bool dark, float form_wrap)
    {
        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        DrawLabel("AGAINST");
        ImGui::TextUnformatted((guideline != nullptr) ? guideline->reference.c_str()
                                                      : entry.rule_id.c_str());

        DrawLabel("ANCHORED TO");

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), Window::kMonoSize);
        }

        /* The anchor exactly as the record will carry it — relative to the
           project root — so what the form shows is what the committed
           document says, not the report's absolute spelling of it. */
        const std::string written = deviations.Anchor(entry.path);

        char anchor[600];

        std::snprintf(anchor, sizeof(anchor), "%s:%u", written.c_str(),
                      static_cast<unsigned>(entry.line));

        ImGui::TextUnformatted(
            fitted(std::string(anchor), form_wrap - ImGui::GetCursorPosX()).c_str());

        if (extract.Ready())
        {
            ImGui::TextDisabled(
                "%s", fitted(extract.FocusText(), form_wrap - ImGui::GetCursorPosX()).c_str());
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        /* The one exception: a file on another drive or share
           than the project root has no relative form, so the record keeps the
           whole path — the only spelling that still means that file, and one
           that means nothing on the machine a pipeline runs on. Said here,
           where the record is written, rather than discovered there. */
        if (Platform::FromUtf8(written).is_absolute())
        {
            ImGui::PushTextWrapPos(form_wrap);
            accented(Palette::Color(Accent::Required, dark),
                     "This file has no path relative to the project root — it is on another "
                     "drive or share, or its drive is spelled in another case — so the record "
                     "names it in full, and it holds only on this machine.");
            ImGui::PopTextWrapPos();
        }

        if (extract.Ready())
        {
            ImGui::PushTextWrapPos(form_wrap);
            ImGui::TextDisabled(
                "The line is checked on every later run. When it stops matching, the record is "
                "reported as stale rather than applied to whatever took its place.");
            ImGui::PopTextWrapPos();
        }
        else
        {
            ImGui::PushTextWrapPos(form_wrap);
            accented(
                Palette::Color(Accent::Required, dark),
                "The source line could not be read, so the record carries no text to check "
                "itself against. It will cover whatever is on that line on the next run.");
            ImGui::PopTextWrapPos();
        }

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        DrawLabel("WHY THE PROJECT DEVIATES — REQUIRED");
        ImGui::InputTextMultiline("##rationale", &rationale,
                                  ImVec2(-1.0f, ImGui::GetTextLineHeight() * 4.0f));

        ImGui::Dummy(ImVec2(1.0f, 6.0f));

        DrawLabel("WHAT KEEPS IT SAFE");
        ImGui::InputTextMultiline("##precautions", &precautions,
                                  ImVec2(-1.0f, ImGui::GetTextLineHeight() * 2.5f));

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        DrawLabel("APPROVED BY");
        ImGui::SetNextItemWidth(260.0f);
        ImGui::InputTextWithHint("##approver", "nobody yet", &approver);
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::SetNextItemWidth(140.0f);

        /* Day-first, prefilled with the machine's own date, and filtered as it
           is typed: the separators are put in by the callback, so somebody who
           types them and somebody who does not end with the same text — and a
           date pasted in the other order is regrouped rather than silently
           mangled. `Document` owns the format because two screens write it. */
        ImGui::InputTextWithHint("##agreed", "DD-MM-YYYY", &agreed_on,
                                 ImGuiInputTextFlags_CallbackCharFilter |
                                     ImGuiInputTextFlags_CallbackEdit,
                                 &date_field);

        ImGui::PushTextWrapPos(form_wrap);
        ImGui::TextDisabled(
            "Leave the approver empty and the record is a proposal: it is written, it is read "
            "back, and it excuses nothing. Compliance 2020 wants a deviation agreed, not "
            "merely written.");
        ImGui::PopTextWrapPos();
    }

    void Detail::DrawDisapplyForm(const Report& report, bool dark, float form_wrap)
    {
        const Finding&   entry     = report.Findings()[chosen];
        const Guideline* guideline = report.GuidelineFor(entry);

        DrawLabel("THE GUIDELINE");
        ImGui::TextUnformatted((guideline != nullptr) ? guideline->reference.c_str()
                                                      : entry.rule_id.c_str());

        DrawLabel("WHAT THIS WITHDRAWS");

        char reach[192];

        /* The blast radius, stated as a count of what this run reported. It is
           the length of a list and not a new measurement, and it is the one
           number that stops a reviewer thinking they are deciding about the line
           they were looking at. */
        std::snprintf(
            reach, sizeof(reach),
            "%u finding(s) of this guideline in this run, and every one it reports in "
            "any later run.",
            static_cast<unsigned>(SameGuideline(report)));

        ImGui::PushTextWrapPos(form_wrap);
        accented(Palette::Color(Accent::Required, dark), reach);
        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        DrawLabel("WHY THE PROJECT DOES NOT ANSWER FOR IT — REQUIRED");
        ImGui::InputTextMultiline("##rationale", &rationale,
                                  ImVec2(-1.0f, ImGui::GetTextLineHeight() * 5.0f));

        ImGui::PushTextWrapPos(form_wrap);
        ImGui::TextDisabled(
            "The analyser refuses a plan that disapplies a guideline without one, before a "
            "line "
            "of source is read. It is what an auditor reads instead of the findings, so it is "
            "the whole of the argument.");

        if (!plan.Exists())
        {
            ImGui::Dummy(ImVec2(1.0f, 6.0f));
            ImGui::TextDisabled(
                "This project has no plan yet. One will be created, starting from the plan "
                "this "
                "run was judged against, so that what it holds is the project's own decisions "
                "and not a copy of everything it inherited.");
        }

        ImGui::PopTextWrapPos();
    }

} // namespace envy_ast::ui
