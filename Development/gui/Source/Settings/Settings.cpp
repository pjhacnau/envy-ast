/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Settings.cpp
* Description: Drawing the settings page.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Build metadata for both
*                                    executables, and Info
*                                    on the settings page
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Settings.hpp"
#include <Document.hpp>
#include <Palette.hpp>
#include <Platform.hpp>
#include <Standard.hpp>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <system_error>
#include <utility>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Width of the navigation column, in pixels, before it is clamped. */
        constexpr float kNavWidth = 200.0f;

        /** @brief Narrowest it may become on a small window. */
        constexpr float kNavMinimum = 140.0f;

        /** @brief Height of one of its rows. */
        constexpr float kNavRow = 34.0f;

        /** @brief Inset of a row from the column's left edge. */
        constexpr float kNavPad = 18.0f;

        /** @brief The page's own margin, left and right. */
        constexpr float kPagePad = 26.0f;

        /** @brief …and above the first block. */
        constexpr float kPageTop = 22.0f;

        /** @brief Width of the table's label column. */
        constexpr float kLabelWidth = 190.0f;

        /** @brief Air above and below a table row's content. */
        constexpr float kRowAir = 5.0f;

        /** @brief Gap between two blocks of the page. */
        constexpr float kBlockGap = 20.0f;

        /** @brief Inset inside a command block. */
        constexpr float kBoxPad = 15.0f;

        /** @brief Width of the column an exit code's digit occupies. */
        constexpr float kDigitWidth = 16.0f;

        /** @brief Gap between that digit and what it means. */
        constexpr float kDigitGap = 10.0f;

        /** @brief Side of the copy glyph, in pixels. */
        constexpr float kGlyph = 14.0f;

        /* The design's sizes, each written as its own number times the em factor
           of the face it is drawn in. Dear ImGui fits ascent + descent to the
           number it is given where a design fits the em square, so a bare 14
           draws what a 10 was drawn at. Do not tidy the factors away. */

        /** @brief A table row's value, in the fixed-width face. */
        constexpr float kValueSize = 14.0f * Window::kMonoEm;

        /** @brief The sentence under it. */
        constexpr float kNoteSize = 13.0f * Window::kUiEm;

        /** @brief A command. */
        constexpr float kCommandSize = 13.0f * Window::kMonoEm;

        /** @brief Where a pipeline step is told to write its report. */
        constexpr const char* kPipelineOut = "reports";

        /*
         *   Where a pipeline step derives its compilation database.
         *
         *   In the project's own directory, and under a name of ours, for two
         *   measured reasons. **`envy-ast import` does not create the directory
         *   its `--out=` names** — it opens a stream and reports what it could
         *   not write, exit 3 — so a step told to write into `.envy-ast/ui/` fails
         *   on a fresh checkout, where that directory exists only because this
         *   window made it. And the plain name `compile_commands.json` would
         *   land on top of whatever the reader's own tools had put there, which
         *   is the thing `StartProject` refuses to do for exactly this reason.
         */
        constexpr const char* kPipelineDatabase = "envy-ast-compile-commands.json";

        /**
         * @brief Whether a `--profile=` value is a path rather than a plan's name.
         *
         * The analyser's own test, copied from `profile.cpp` so the two answer
         * alike: a value holding a separator or ending in `.json` is a path, and
         * anything else names a plan this installation ships.
         *
         * @param value What `--profile=` was given.
         * @return true when it is a path.
         */
        bool plan_is_path(const std::string& value)
        {
            return (value.find('/') != std::string::npos) ||
                   (value.find('\\') != std::string::npos) ||
                   ((value.size() > 5U) &&
                    (value.compare(value.size() - 5U, 5U, ".json") == 0));
        }

        /*
         *   What the analyser's exit codes mean.
         *
         *   The CLI's own table (`CLAUDE.md`), stated here because a CI author
         *   needs it beside the command and nowhere else in the interface
         *   carries it. **1 is drawn in the Required accent and never the
         *   Mandatory one**: it is the compliance verdict, every reference build
         *   in this repository returns it, and painting it red teaches a reader
         *   the wrong thing about their own build. 4 is unassigned and is
         *   therefore absent rather than listed as reserved.
         */
        struct ExitCode
        {
            const char* digit;   ///< What the step will see.
            const char* meaning; ///< What it means, in one sentence.
            Accent      accent;  ///< Which state it is.
        };

        const ExitCode kExitCodes[] = {
            { "0", "the run satisfies the plan", Accent::Ok },
            { "1",
              "it does not — findings to fix or deviate from. A verdict, not a broken build",
              Accent::Required },
            { "2", "usage error: the flags, or the plan, were refused", Accent::Idle },
            { "3", "the analyser could not complete the run", Accent::Mandatory }
        };

        /**
         * @brief Draw the copy glyph, in line segments.
         *
         * Drawn rather than typed, for the reason the caption buttons are: the
         * faces loaded here are Segoe UI and Consolas, neither of which holds an
         * icon, and a font that lacks a glyph renders a replacement box.
         *
         * @param draw Draw list to append to.
         * @param at   Top-left of the glyph's box.
         * @param side How big that box is.
         * @param ink  Packed colour.
         */
        void copy_glyph(ImDrawList* draw, const ImVec2& at, float side, unsigned int ink)
        {
            const float unit = side / 16.0f;

            /* The sheet in front. */
            draw->AddRect(ImVec2(at.x + (5.5f * unit), at.y + (5.5f * unit)),
                          ImVec2(at.x + (13.5f * unit), at.y + (13.5f * unit)), ink,
                          1.2f * unit, 0, 1.2f);

            /* And the two edges of the one behind it that are not hidden. */
            draw->AddLine(ImVec2(at.x + (10.5f * unit), at.y + (3.5f * unit)),
                          ImVec2(at.x + (3.0f * unit), at.y + (3.5f * unit)), ink, 1.2f);
            draw->AddLine(ImVec2(at.x + (2.5f * unit), at.y + (4.0f * unit)),
                          ImVec2(at.x + (2.5f * unit), at.y + (11.5f * unit)), ink, 1.2f);
        }

        /**
         * @brief One value, as the row wants them.
         * @param text What it says.
         * @return A list of one.
         */
        std::vector<std::string> one(const std::string& text)
        {
            return std::vector<std::string>(1U, text);
        }

        /**
         * @brief One value, or none when there is nothing to say.
         * @param text What it says; empty draws the row's absent text instead.
         * @return A list of one, or an empty one.
         */
        std::vector<std::string> one_or_none(const std::string& text)
        {
            return text.empty() ? std::vector<std::string>() : one(text);
        }

        /**
         * @brief Whether a line opens with a prefix, and the rest of it if it does.
         * @param line   The line.
         * @param prefix What it must open with.
         * @param rest   Set to what follows the prefix; untouched otherwise.
         * @return true when it does.
         */
        bool opens_with(const std::string& line, const std::string& prefix, std::string& rest)
        {
            if (line.compare(0U, prefix.size(), prefix) != 0)
            {
                return false;
            }

            rest = line.substr(prefix.size());

            return true;
        }

        /**
         * @brief Text without the line ends and spaces at its end.
         * @param text What a child wrote.
         * @return The same, trimmed at the end.
         */
        std::string trimmed(const std::string& text)
        {
            const size_t last = text.find_last_not_of(" \t\r\n");

            return (last == std::string::npos) ? std::string() : text.substr(0U, last + 1U);
        }

        /**
         * @brief What a commit's value means, where that is not plain from it.
         * @param commit The value, as a build stamped it.
         * @return A sentence, or null when the hash says it all.
         */
        const char* commit_note(const std::string& commit)
        {
            if (commit == "unknown")
            {
                return "Built without git, or from outside a repository, so no commit was "
                       "recorded.";
            }

            if (commit.find("(modified)") != std::string::npos)
            {
                return "Built from this commit with uncommitted changes to tracked files.";
            }

            return nullptr;
        }
    } // namespace

    void Settings::AttachWindow(Window* host)
    {
        window = host;
    }

    void Settings::Show(const Configuration& configuration, const std::string& command)
    {
        config = configuration;
        ran    = command;

        /* Built once, here, because it is a statement about this run and not
           about this frame. Rebuilding it per frame would also mean asking the
           filesystem how a path relates to the project sixty times a second. */
        pipeline = Pipeline();

        notice.clear();

        /* Asked again the next time the page is drawn: the analyser may have been
           rebuilt since, and the page states the one this run used. */
        ResetInfo();
    }

    void Settings::Clear()
    {
        config = Configuration();

        ran.clear();
        pipeline.clear();
        notice.clear();

        evidence = false;

        ResetInfo();
    }

    bool Settings::TakeEvidenceRequest()
    {
        return std::exchange(evidence, false);
    }

    float Settings::NavWidth(float region)
    {
        const float column = std::min(kNavWidth, region * 0.42f);

        return (column < kNavMinimum) ? kNavMinimum : column;
    }

    void Settings::Draw(bool dark, float width, float height)
    {
        /* The navigation column is the project page's, not this page's: three
           pages share it now, and a column each of them drew for itself would be
           three answers to one question. */
        PumpInfo();

        DrawPage(dark, width, height);
    }

    void Settings::DrawPage(bool dark, float width, float height)
    {
        /* The ground rather than the panel: the column beside it is the panel,
           and in the design the page itself sits on the window. Read by
           BeginChild at the moment it opens, so it is popped the instant it
           has. */
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetColorU32(ImGuiCol_WindowBg));

        const bool open = ImGui::BeginChild("##settings", ImVec2(width, height));

        ImGui::PopStyleColor();

        if (open)
        {
            /* Taken once, at the top of a child nothing has been emitted into,
               and every block below is laid out from it. A width read after
               content is a width about the next row. */
            const float wrap = ImGui::GetContentRegionAvail().x - (kPagePad * 2.0f);

            ImGui::Dummy(ImVec2(0.0f, kPageTop - ImGui::GetStyle().ItemSpacing.y));
            ImGui::Indent(kPagePad);

            if (config.input == Input::None)
            {
                ImGui::TextDisabled("No run has been read.");

                /* What the two programs are does not depend on a run. */
                ImGui::Dummy(ImVec2(0.0f, kBlockGap));

                DrawInfo(dark, wrap);

                ImGui::Dummy(ImVec2(0.0f, kPageTop));
                ImGui::Unindent(kPagePad);
                ImGui::EndChild();

                return;
            }

            DrawHeading("THIS RUN WAS CONFIGURED WITH", nullptr, wrap, nullptr);
            DrawTable(dark, wrap);

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            DrawEvidence(wrap);

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            if (DrawHeading("COMMAND THAT RAN",
                            "verbatim — paste it into a terminal to reproduce "
                            "the result",
                            wrap, "##ran"))
            {
                Copy(ran, "##ran");
            }

            DrawCommand("##ranbox", ran, wrap);

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            if (DrawHeading(
                    "COMMAND FOR CI",
                    "the same run, with a report written before the verdict is returned", wrap,
                    "##ci"))
            {
                Copy(pipeline, "##ci");
            }

            DrawCommand("##cibox", pipeline, wrap);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), kNoteSize);
            }

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextDisabled(
                "It runs from the project root, the directory \"%s\" — its paths are relative "
                "to it, and it is where the analyser looks for this project's own plan and "
                "configuration. The report goes to \"%s\" beside the code rather than into "
                "this window's own directory, and --progress is left off: it exists for the "
                "bar drawn here and would fill a build log.",
                Named(config.root).c_str(), kPipelineOut);
            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            DrawHeading("WHAT THE STEP WILL EXIT WITH", nullptr, wrap, nullptr);
            DrawExitCodes(dark, wrap);

            ImGui::Dummy(ImVec2(0.0f, kBlockGap));

            DrawInfo(dark, wrap);

            ImGui::Dummy(ImVec2(0.0f, kPageTop));
            ImGui::Unindent(kPagePad);
        }

        ImGui::EndChild();
    }

    void Settings::DrawTable(bool dark, float wrap)
    {
        const bool stated = (config.input == Input::RawSources);

        DrawRow(dark, "Input", one(InputLine()), "", InputNote(), wrap);

        /* Named in full, and the one path on this page that is: every other one is
           relative to it, and for a database run it is not where the database is —
           so a reader who is not shown it cannot tell what the commands below are
           relative to. */
        std::string root_text = Platform::ToUtf8(config.root);

        for (char& letter : root_text)
        {
            if (letter == '\\')
            {
                letter = '/';
            }
        }

        DrawRow(dark, "Project root",
                root_text.empty() ? std::vector<std::string>() : one(root_text), "",
                "The directory the analyser was started in. It reads envy-ast-profile.json and "
                ".envy-ast/config.json there, the deviation records are kept there, and every "
                "relative path in the two commands below is relative to it.",
                wrap);

        DrawRow(
            dark, "Standard", one(Standard::Editions()), "",
            "Each unit is judged by its own language's edition. The report names it, because "
            "a compliance argument is made against one.",
            wrap);

        /* A shipped plan is a name and stays one; the project's own is carried
           as a path, and an absolute path here is two lines of machine name
           before the part that matters. */
        std::vector<std::string> named;

        if (!config.plan.empty())
        {
            named = one(plan_is_path(config.plan) ? Named(Platform::FromUtf8(config.plan))
                                                  : config.plan);
        }

        DrawRow(
            dark, "Plan", named, "the project's own, or none",
            config.plan.empty()
                ? "No --profile was passed, so the analyser read this project's own "
                  "envy-ast-profile.json where there is one. Naming a plan is how a reader says "
                  "to ignore it, which is why the two are not the same choice."
                : "Passed as --profile=. The standard says which guidelines exist; the plan "
                  "says which category each is judged at, and together they decide what the "
                  "exit code means.",
            wrap);

        if (stated)
        {
            DrawRow(
                dark, "C standard",
                config.stated.std_c.empty() ? std::vector<std::string>()
                                            : one(config.stated.std_c),
                "the compiler's own default",
                config.stated.std_c.empty()
                    ? "No --std was given for C, so the analyser used its default and said so."
                    : nullptr,
                wrap);

            DrawRow(dark, "C++ standard",
                    config.stated.std_cxx.empty() ? std::vector<std::string>()
                                                  : one(config.stated.std_cxx),
                    "the compiler's own default", "MISRA C++:2023 is written against C++17.",
                    wrap);

            DrawRow(dark, "Target",
                    config.stated.target.empty() ? std::vector<std::string>()
                                                 : one(config.stated.target),
                    "this machine",
                    "Decides the type widths and which predefined macros exist.", wrap);

            DrawRow(dark, "Definitions", config.stated.defines, "none", nullptr, wrap);

            /* Shortened against the project, because an absolute path here is
               two lines of machine name before the part that matters. Named
               rather than made relative: the project's own directory is the
               commonest include of all, and as an argument it is "." — right
               for the step below and no use at all to a reader. */
            std::vector<std::string> includes;

            for (const std::string& directory : config.stated.includes)
            {
                includes.push_back(Named(Platform::FromUtf8(directory)));
            }

            DrawRow(dark, "Include directories", includes, "none", nullptr, wrap);
        }
        else
        {
            /* One row rather than five empty ones. A database carries a command
               line per translation unit and this window never opens one, so the
               standards, the target, the definitions and the include directories
               are all the same answer — and it is an answer, not a gap. */
            DrawRow(
                dark, "Compile flags", std::vector<std::string>(),
                "stated per unit by the compilation database",
                "The standards, the target, the definitions and the include paths are in the "
                "database, one command line per translation unit. Nothing here overrides them "
                "and this window does not read them.",
                wrap);
        }

        /* What the run was told about the document, when it was told to write
           one — the reader's four statements as they were passed, and the word
           "not stated" where one was left empty, which is what the document
           prints for it. */
        std::vector<std::string> issued;

        if (config.evidence)
        {
            issued.push_back("issued " + config.issue.date);
            issued.push_back("issue " + (config.issue.number.empty() ? std::string("not stated")
                                                                     : config.issue.number));
            issued.push_back("project " + (config.issue.project.empty()
                                               ? std::string("not stated")
                                               : config.issue.project));
            issued.push_back("revision " + (config.issue.revision.empty()
                                                ? std::string("not stated")
                                                : config.issue.revision));
        }

        DrawRow(dark, "Evidence", issued, "not asked for",
                config.evidence
                    ? "Passed as --report-date=, and as --issue=, --project-name= and "
                      "--revision= where one was stated, with evidence and pdf among the "
                      "formats. Where the run "
                      "wrote the document, it is beside this run's own reports, and the "
                      "figures on this page are the ones it states."
                    : "This run wrote no evidence document. Asking for one runs the project "
                      "again, as configured here.",
                wrap);

        DrawRow(
            dark, "Deviation records",
            config.records.empty() ? std::vector<std::string>()
                                   : one(Where(Platform::FromUtf8(config.records))),
            "none recorded",
            config.records.empty()
                ? "Nothing has been recorded against this project, so no --deviations was "
                  "passed. A record is written from a finding's own panel."
                : "Passed as --deviations=. A record excuses nothing until a person has named "
                  "an approver: until then it is a proposal, and the finding it names still "
                  "fails the build.",
            wrap);
    }

    void Settings::DrawRow(bool dark, const char* label, const std::vector<std::string>& values,
                           const char* absent, const char* note, float wrap)
    {
        const float origin = ImGui::GetCursorPosX();

        ImGui::Dummy(ImVec2(0.0f, kRowAir));

        ImGui::BeginGroup();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kBodySize);
        }

        ImGui::TextDisabled("%s", label);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::EndGroup();

        /* The value column begins where the label column ends, which is a
           constant — not where the label happened to stop. */
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorPosX(origin + kLabelWidth);

        const float room = wrap - kLabelWidth;

        ImGui::BeginGroup();

        if (values.empty())
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), kValueSize);
            }

            ImGui::TextDisabled("%s", absent);

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }
        else
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), kValueSize);
            }

            ImGui::PushTextWrapPos(origin + kLabelWidth + room);

            for (const std::string& value : values)
            {
                ImGui::TextUnformatted(value.c_str());
            }

            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        if (note != nullptr)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), kNoteSize);
            }

            ImGui::PushTextWrapPos(origin + kLabelWidth + room);
            ImGui::TextDisabled("%s", note);
            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        ImGui::EndGroup();

        ImGui::Dummy(ImVec2(0.0f, kRowAir));

        const ImVec2 at = ImGui::GetCursorScreenPos();

        ImGui::GetWindowDrawList()->AddLine(at, ImVec2(at.x + wrap, at.y),
                                            Palette::Tint(Accent::Line, dark, 0.55f));
    }

    bool Settings::DrawHeading(const char* text, const char* note, float wrap, const char* id)
    {
        bool pressed = false;

        const float origin = ImGui::GetCursorPosX();

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", text);

        if (note != nullptr)
        {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::TextDisabled("%s", note);
        }

        if (id != nullptr)
        {
            /* Right-aligned from a width that was decided before a word of the
               heading was placed, never from the region left after it. */
            const float button = kGlyph + 7.0f + ImGui::CalcTextSize("Copy").x +
                                 (ImGui::GetStyle().FramePadding.x * 2.0f);

            /* Before the button rather than after it: the button is the last
               thing on a row whose right edge is the page's own margin, and a
               word placed after it lands outside the page. */
            if (notice == id)
            {
                const float said = ImGui::CalcTextSize("copied").x;

                ImGui::SameLine();
                ImGui::SetCursorPosX(origin + wrap - button - 10.0f - said);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("copied");
            }

            ImGui::SameLine();
            ImGui::SetCursorPosX(origin + wrap - button);

            pressed = DrawCopyButton(id);
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        return pressed;
    }

    bool Settings::DrawCopyButton(const char* id)
    {
        const ImVec2 at = ImGui::GetCursorScreenPos();

        const float label   = ImGui::CalcTextSize("Copy").x;
        const float padding = ImGui::GetStyle().FramePadding.x;
        const float height  = ImGui::GetFrameHeight();
        const float width   = kGlyph + 7.0f + label + (padding * 2.0f);

        const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
        const bool hovered = ImGui::IsItemHovered();

        if (hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();

        const unsigned int ground =
            ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive
                               : hovered             ? ImGuiCol_ButtonHovered
                                                     : ImGuiCol_Button);

        draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ground,
                            ImGui::GetStyle().FrameRounding);

        const unsigned int ink = ImGui::GetColorU32(ImGuiCol_Text);

        copy_glyph(draw, ImVec2(at.x + padding, at.y + ((height - kGlyph) * 0.5f)), kGlyph,
                   ink);

        draw->AddText(ImVec2(at.x + padding + kGlyph + 7.0f,
                             at.y + ((height - ImGui::GetTextLineHeight()) * 0.5f)),
                      ink, "Copy");

        return pressed;
    }

    void Settings::DrawCommand(const char* id, const std::string& text, float wrap)
    {
        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), kCommandSize);
        }

        /* The block's height, measured from the string it will draw at a width
           already decided — never from what it drew last frame, which is a
           loop that does not converge. */
        const float room = wrap - (kBoxPad * 2.0f);
        const float body =
            ImGui::CalcTextSize(text.c_str(), nullptr, false, room).y + (kBoxPad * 2.0f);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        /* The panel colour on the page's ground, and both are read by BeginChild
           at the moment it opens — so the push is popped the instant it has, not
           after EndChild. */
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kBoxPad, kBoxPad));

        const bool open =
            ImGui::BeginChild(id, ImVec2(wrap, body), ImGuiChildFlags_AlwaysUseWindowPadding);

        ImGui::PopStyleVar(2);

        if (open)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), kCommandSize);
            }

            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + room);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        ImGui::EndChild();
    }

    void Settings::DrawEvidence(float wrap)
    {
        DrawHeading("EVIDENCE REPORT", "the compliance document for signature", wrap, nullptr);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), kNoteSize);
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextDisabled(
            "Written by the analyser, not by this window: the project is analysed again as "
            "configured above, and the run writes envy-ast-evidence.pdf and "
            "envy-ast-evidence.json beside its reports. You state the issue date, the issue "
            "number, the project's name and the revision; nothing about them is filled in "
            "for you. The document opens in this computer's PDF viewer.");
        ImGui::PopTextWrapPos();

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0.0f, 6.0f));

        if (ImGui::Button("Produce the evidence report…"))
        {
            evidence = true;
        }
    }

    void Settings::DrawExitCodes(bool dark, float wrap)
    {
        ImGui::Dummy(ImVec2(0.0f, 3.0f));

        if (!ImGui::BeginTable("##codes", 2,
                               ImGuiTableFlags_SizingStretchSame |
                                   ImGuiTableFlags_NoSavedSettings,
                               ImVec2(wrap, 0.0f)))
        {
            return;
        }

        /* The digit and its sentence are drawn in two faces at two sizes, and
           Dear ImGui puts both at the cursor's *top* — which leaves them sitting
           on two different baselines, measured at three pixels apart. The
           difference of the two ascents is what puts them back on one, and both
           are asked of the font rather than guessed at. */
        float lift = 0.0f;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), kNoteSize);

            const float sentence = ImGui::GetFontBaked()->Ascent;

            ImGui::PopFont();
            ImGui::PushFont(window->FontMono(), kValueSize);

            lift = sentence - ImGui::GetFontBaked()->Ascent;

            ImGui::PopFont();
        }

        if (lift < 0.0f)
        {
            lift = 0.0f;
        }

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), kNoteSize);
        }

        for (const ExitCode& code : kExitCodes)
        {
            ImGui::TableNextColumn();

            const float cell = ImGui::GetCursorPosX();
            const float top  = ImGui::GetCursorPosY();

            if (window != nullptr)
            {
                ImGui::PopFont();
                ImGui::PushFont(window->FontMono(), kValueSize);
            }

            ImGui::SetCursorPosY(top + lift);

            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(code.accent, dark));
            ImGui::TextUnformatted(code.digit);
            ImGui::PopStyleColor();

            if (window != nullptr)
            {
                ImGui::PopFont();
                ImGui::PushFont(window->FontBody(), kNoteSize);
            }

            ImGui::SameLine(0.0f, 0.0f);
            ImGui::SetCursorPosX(cell + kDigitWidth + kDigitGap);
            ImGui::SetCursorPosY(top);
            ImGui::TextWrapped("%s", code.meaning);
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::EndTable();
    }

    void Settings::DrawInfo(bool dark, float wrap)
    {
        DrawHeading(
            "INFO",
            "each program states its own build — the two are built apart and may differ", wrap,
            nullptr);

        /* The viewer: the values its own build generated (Platform/Version.hpp.in,
           Platform/BuildStamp.cmake), and nothing asked of the analyser. */
        DrawBlockTitle("Viewer", "envy-ast-ui.exe, as its own build recorded it");

        const std::string commit = build::Commit();

        DrawRow(dark, "Version", one(build::version), "", nullptr, wrap);
        DrawRow(dark, "Build date (UTC)", one(build::Date()), "", nullptr, wrap);
        DrawRow(dark, "Commit", one(commit), "", commit_note(commit), wrap);
        DrawRow(dark, "Platform", one(std::string(build::platform) + " " + build::arch), "",
                nullptr, wrap);
        DrawRow(dark, "Compiler",
                one(std::string(build::compiler) + " " + build::compiler_version), "", nullptr,
                wrap);

        ImGui::Dummy(ImVec2(0.0f, kBlockGap));

        /* The analyser: only what it says of itself. This window links none of it
           and works none of it out; a line it did not print is said to be missing
           rather than filled in from the viewer's own, which may differ. */
        DrawBlockTitle("Analyser", "envy-ast.exe, as its own --version reports it");

        std::string where = Platform::ToUtf8(info_analyser.path);

        std::replace(where.begin(), where.end(), '\\', '/');

        const char* origin = nullptr;

        if (info_analyser.origin == AnalyserOrigin::Installed)
        {
            origin = "Beside this viewer, where a package puts it.";
        }
        else if (info_analyser.origin == AnalyserOrigin::BuildTree)
        {
            origin = "Not beside this viewer: the path its build recorded, which only a "
                     "development tree has.";
        }

        DrawRow(dark, "Executable", one_or_none(where), "not found", origin, wrap);

        if (!info_done)
        {
            DrawRow(dark, "Build", std::vector<std::string>(), "reading…", nullptr, wrap);

            return;
        }

        if (!info_problem.empty())
        {
            DrawRow(dark, "Build", one("could not be read"), "", info_problem.c_str(), wrap);

            return;
        }

        const char* absent = "not reported by this analyser";

        DrawRow(dark, "Version", one_or_none(info_build.version), absent, nullptr, wrap);
        DrawRow(dark, "Clang/LLVM", one_or_none(info_build.clang), absent, nullptr, wrap);
        DrawRow(dark, "Build date (UTC)", one_or_none(info_build.built), absent, nullptr, wrap);
        DrawRow(dark, "Commit", one_or_none(info_build.commit), absent,
                commit_note(info_build.commit), wrap);
        DrawRow(dark, "Platform", one_or_none(info_build.platform), absent, nullptr, wrap);
        DrawRow(dark, "Compiler", one_or_none(info_build.compiler), absent, nullptr, wrap);
    }

    void Settings::DrawBlockTitle(const char* title, const char* note)
    {
        ImGui::Dummy(ImVec2(0.0f, kRowAir));

        /* One face at one size for the title and its remark: two sizes on one line
           sit on two baselines (DrawExitCodes). */
        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kBodySize);
        }

        ImGui::TextUnformatted(title);

        if (note != nullptr)
        {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::TextDisabled("%s", note);
        }

        if (window != nullptr)
        {
            ImGui::PopFont();
        }
    }

    void Settings::PumpInfo()
    {
        std::string problem;

        if (!info_asked)
        {
            info_asked    = true;
            info_analyser = Platform::FindAnalyser();

            if (info_analyser.origin == AnalyserOrigin::Missing)
            {
                info_problem = "No envy-ast.exe was found, beside this viewer or where its "
                               "build recorded one, so there is nothing to ask.";
                info_done    = true;

                return;
            }

            /* Separate: its standard output is what is read, and a warning the
               analyser writes to standard error -- an incomplete installation, a
               path it would rather not meet -- must not be read as a line of it. */
            if (!info_child.Start(info_analyser.path, { "--version" }, std::filesystem::path(),
                                  problem, Process::Streams::Separate))
            {
                info_problem = "envy-ast --version could not be started: " + problem;
                info_done    = true;
            }

            return;
        }

        if (info_done)
        {
            return;
        }

        info_output += info_child.TakeOutput();

        if (info_child.Running())
        {
            return;
        }

        /* Once more after it stopped, for what was still in the pipe when the
           reader saw the end (Survey::Pump). */
        info_output += info_child.TakeOutput();
        info_done = true;

        const int32_t code = info_child.ExitCode();

        if (code != 0)
        {
            const std::string said = trimmed(info_child.TakeDiagnostics());

            info_problem = "envy-ast --version exited with code " + std::to_string(code) +
                           (said.empty() ? std::string(".") : (": " + said));

            return;
        }

        ReadInfo();
    }

    void Settings::ReadInfo()
    {
        /* The format the analyser's global help states: its first line names the
           product and its version, one fact a line follows, and the first empty
           line ends them. Read by prefix and not by position, so a fact the
           analyser adds later is passed over rather than misread. */
        const std::string product = std::string(build::analyser) + " ";

        std::string line;
        std::string rest;
        size_t      at  = 0U;
        size_t      end = 0U;

        while (at < info_output.size())
        {
            end  = info_output.find('\n', at);
            line = info_output.substr(at, (end == std::string::npos) ? std::string::npos
                                                                     : (end - at));
            at   = (end == std::string::npos) ? info_output.size() : (end + 1U);

            if (!line.empty() && (line.back() == '\r'))
            {
                line.pop_back();
            }

            if (line.empty())
            {
                break;
            }

            if (opens_with(line, product, rest))
            {
                info_build.version = rest;
            }
            else if (opens_with(line, "Clang/LLVM ", rest))
            {
                info_build.clang = rest;
            }
            else if (opens_with(line, "Built: ", rest))
            {
                info_build.built = rest;
            }
            else if (opens_with(line, "Commit: ", rest))
            {
                info_build.commit = rest;
            }
            else if (opens_with(line, "Platform: ", rest))
            {
                info_build.platform = rest;
            }
            else if (opens_with(line, "Compiler: ", rest))
            {
                info_build.compiler = rest;
            }
        }

        if (info_build.version.empty())
        {
            info_problem = "What envy-ast --version printed does not open with \"" +
                           product + "<version>\", so none of it was taken for this build's.";
            info_build   = AnalyserBuild();
        }
    }

    void Settings::ResetInfo()
    {
        info_child.Stop();

        info_analyser = Analyser();
        info_asked    = false;
        info_done     = false;
        info_build    = AnalyserBuild();

        info_output.clear();
        info_problem.clear();
    }

    std::string Settings::Where(const std::filesystem::path& path) const
    {
        if (path.empty())
        {
            return std::string();
        }

        std::string text;

        if (config.root.empty())
        {
            text = Platform::ToUtf8(path);
        }
        else
        {
            std::error_code error;

            const std::filesystem::path near =
                std::filesystem::relative(path, config.root, error);

            /* A relative path that climbs out of the project is no use to a step
               running inside it, and neither is one the filesystem declined to
               work out. A long right answer beats a short wrong one. */
            if (error || near.empty() || (*near.begin() == ".."))
            {
                text = Platform::ToUtf8(path);
            }
            else
            {
                text = Platform::ToUtf8(near);
            }
        }

        /* Forward-slashed, as every other path this window prints is. The
           analyser takes either separator on Windows, and the command below is
           one a reader may well paste into a runner that takes only this one —
           the verbatim command above keeps the separators the child was given
           and is the place that must not be tidied. */
        for (char& letter : text)
        {
            if (letter == '\\')
            {
                letter = '/';
            }
        }

        return text;
    }

    std::string Settings::Named(const std::filesystem::path& path) const
    {
        const std::string shortened = Where(path);

        /* The project's own directory relative to itself is ".", which is the
           right argument for a step that runs from there and tells a reader
           nothing at all. Named after itself, it says which folder was read. */
        if (shortened == ".")
        {
            return Platform::ToUtf8(path.filename());
        }

        return shortened;
    }

    std::string Settings::InputLine() const
    {
        switch (config.input)
        {
        case Input::RawSources:
            return "Raw sources, walked recursively · " + Named(config.subject);

        case Input::Database:
            return "Compilation database · " + Named(config.subject);

        case Input::Solution:
            return "Visual Studio solution · " + Named(config.subject);

        case Input::VcxProject:
            return "Visual Studio project · " + Named(config.subject);

        case Input::None:
        default:
            return std::string();
        }
    }

    const char* Settings::InputNote() const
    {
        switch (config.input)
        {
        case Input::RawSources:
            return "No compile_commands.json was used. A database states the flags per "
                   "translation unit and is the stronger input wherever one exists — without "
                   "it "
                   "the flags below are the same for every file.";

        case Input::Database:
            return "The database states a command line per translation unit, and the analyser "
                   "read it as written.";

        case Input::Solution:
        case Input::VcxProject:
            return "envy-ast import derived a compilation database from it and the analysis read "
                   "that. Two commands rather than one, because a derived file list is worth "
                   "looking at before it is believed.";

        case Input::None:
        default:
            return "";
        }
    }

    std::string Settings::Pipeline() const
    {
        if (config.input == Input::None)
        {
            return std::string();
        }

        std::vector<std::string> arguments;
        std::string              line;

        /* The database this step would read is **not** the one the run read: that
           one is in this window's own `.envy-ast/ui/`, which a build has no
           business writing into and which `envy-ast import` would not create. */
        const bool imports =
            (config.input == Input::Solution) || (config.input == Input::VcxProject);

        if (imports)
        {
            arguments.emplace_back("import");
            arguments.emplace_back(Where(config.subject));
            arguments.emplace_back("--out=" + std::string(kPipelineDatabase));

            line = Process::CommandLineText("envy-ast", arguments) + "\n";

            arguments.clear();
        }

        arguments.emplace_back("analyse");

        if (config.input == Input::RawSources)
        {
            arguments.emplace_back(Where(config.subject));
            arguments.emplace_back("--recursive");

            if (!config.stated.std_c.empty())
            {
                arguments.emplace_back("--std=" + config.stated.std_c);
            }

            if (!config.stated.std_cxx.empty())
            {
                arguments.emplace_back("--std=" + config.stated.std_cxx);
            }

            if (!config.stated.target.empty())
            {
                arguments.emplace_back("--target=" + config.stated.target);
            }
        }
        else if (imports)
        {
            arguments.emplace_back("--compile-db=" + std::string(kPipelineDatabase));
        }
        else
        {
            /* Named exactly as the run named it (`Analysis::StartDatabase`), and
               not through `Where`: the database of a CMake build sits beside the
               root rather than under it (`../build/compile_commands.json`), and
               `Where` would put a machine's whole path into a step that runs on
               another machine, while the run beside it used the relative form.
               The two commands must say the same thing about the same file; the
               whole path only where no relative form exists, which is another
               drive. */
            std::string database = Document::Relative(Platform::ToUtf8(config.root),
                                                      Platform::ToUtf8(config.database));

            std::replace(database.begin(), database.end(), '\\', '/');

            arguments.emplace_back("--compile-db=" + database);
        }

        if (!config.plan.empty())
        {
            /* Shortened like every other path on this line, and only when it is
               one: `relative("embedded", root)` would turn the name of a shipped
               plan into nonsense. */
            arguments.emplace_back("--profile=" + (plan_is_path(config.plan)
                                                       ? Where(Platform::FromUtf8(config.plan))
                                                       : config.plan));
        }

        if (config.input == Input::RawSources)
        {
            for (const std::string& macro : config.stated.defines)
            {
                arguments.emplace_back("--define=" + macro);
            }

            for (const std::string& directory : config.stated.includes)
            {
                arguments.emplace_back("--include=" + Where(Platform::FromUtf8(directory)));
            }
        }

        /* Carried into the step, and it is the flag a build most needs: without
           it every finding a reviewer has already argued and had approved comes
           back, and the step fails on evidence the project has answered for. */
        if (!config.records.empty())
        {
            arguments.emplace_back("--deviations=" + Where(Platform::FromUtf8(config.records)));
        }

        /* Not the run's own `--format=sarif,metrics --out=<project>/.envy-ast/ui`:
           the metrics are this window's, and that directory is the viewer's.

           **Not the evidence either, even after a run that wrote it.** A step runs on every
           commit, and one repeating `--report-date=`, `--issue=`, `--project-name=` and
           `--revision=` would issue that past issue's date and number again on each of them
           -- two different signable documents with one identity, and four values this window
           handed to runs nobody stated them for. An issue of the document is produced
           deliberately, with the reader's own statements; whether a pipeline should produce
           one is not settled here. */
        arguments.emplace_back("--format=sarif");
        arguments.emplace_back("--out=" + std::string(kPipelineOut));

        return line + Process::CommandLineText("envy-ast", arguments);
    }

    void Settings::Copy(const std::string& text, const char* what)
    {
        if (text.empty())
        {
            return;
        }

        ImGui::SetClipboardText(text.c_str());

        notice = what;
    }
} // namespace envy_ast::ui
