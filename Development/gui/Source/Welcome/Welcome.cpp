/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Welcome.cpp
* Description: Project intake screen implementation.
*
* Comment:
*   The drop zone is drawn rather than assembled from widgets: a dashed rounded
*   rectangle with solid corner arcs, and a tray glyph made of four line
*   segments.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: a compact
*                                    intake, the plan
*                                    dialog's own plan, a
*                                    visible caret
* 30.11.2026    Iaroslav Zaikin      Fix raw source dialog
*                                    sequencing
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Welcome.hpp"
#include <Deviations.hpp>
#include <Palette.hpp>
#include <Plan.hpp>
#include <Platform.hpp>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Widest the intake column is drawn, in pixels. */
        constexpr float kColumnWidth = 760.0f;

        /** @brief Ground above the column's heading, and below its last row, in pixels. */
        constexpr float kColumnHead = 22.0f;

        /* Tall enough that the button inside it has as much room below it as
           the glyph has above: the zone holds a glyph, two lines and a button,
           and the heights of all three are known constants rather than anything
           measured from a previous frame. */
        /** @brief Height of the drop zone, in pixels. */
        constexpr float kZoneHeight = 240.0f;

        /** @brief How many lines of a failed run's output the intake screen shows. */
        constexpr size_t kTailLines = 14U;

        /** @brief How long the drop zone stays highlighted after a drop, in seconds. */
        constexpr float kFlashSeconds = 0.9f;

        /* Spelled out rather than taken from Dear ImGui's own constant, which
           lives in imgui_internal.h — a header this component has no business
           including for the sake of one number. */
        constexpr float kPi = 3.14159265358979323846f;

        /**
         * @brief Draw one dashed straight line.
         * @param draw      Draw list to append to.
         * @param from      Start point.
         * @param to        End point.
         * @param colour    Packed colour.
         * @param thickness Stroke width.
         * @param dash      Length of one dash.
         * @param gap       Length of one gap.
         */
        void dashed_line(ImDrawList* draw, const ImVec2& from, const ImVec2& to, ImU32 colour,
                         float thickness, float dash, float gap)
        {
            const float dx     = to.x - from.x;
            const float dy     = to.y - from.y;
            const float length = std::sqrt((dx * dx) + (dy * dy));

            if (length <= 0.0f)
            {
                return;
            }

            const float step = dash + gap;
            const float ux   = dx / length;
            const float uy   = dy / length;

            float travelled = 0.0f;

            while (travelled < length)
            {
                const float end = (travelled + dash < length) ? travelled + dash : length;

                draw->AddLine(ImVec2(from.x + (ux * travelled), from.y + (uy * travelled)),
                              ImVec2(from.x + (ux * end), from.y + (uy * end)), colour,
                              thickness);

                travelled += step;
            }
        }

        /**
         * @brief Draw a rounded rectangle whose edges are dashed and whose corners are not.
         *
         * The corners stay solid because a dash broken across an arc reads as a
         * rendering fault rather than as a style.
         *
         * @param draw      Draw list to append to.
         * @param min       Top-left corner.
         * @param max       Bottom-right corner.
         * @param colour    Packed colour.
         * @param rounding  Corner radius.
         * @param thickness Stroke width.
         */
        void dashed_rect(ImDrawList* draw, const ImVec2& min, const ImVec2& max, ImU32 colour,
                         float rounding, float thickness)
        {
            const float dash = 7.0f;
            const float gap  = 5.0f;

            dashed_line(draw, ImVec2(min.x + rounding, min.y), ImVec2(max.x - rounding, min.y),
                        colour, thickness, dash, gap);
            dashed_line(draw, ImVec2(min.x + rounding, max.y), ImVec2(max.x - rounding, max.y),
                        colour, thickness, dash, gap);
            dashed_line(draw, ImVec2(min.x, min.y + rounding), ImVec2(min.x, max.y - rounding),
                        colour, thickness, dash, gap);
            dashed_line(draw, ImVec2(max.x, min.y + rounding), ImVec2(max.x, max.y - rounding),
                        colour, thickness, dash, gap);

            draw->PathArcTo(ImVec2(min.x + rounding, min.y + rounding), rounding, kPi,
                            kPi * 1.5f, 12);
            draw->PathStroke(colour, ImDrawFlags_None, thickness);

            draw->PathArcTo(ImVec2(max.x - rounding, min.y + rounding), rounding, kPi * 1.5f,
                            kPi * 2.0f, 12);
            draw->PathStroke(colour, ImDrawFlags_None, thickness);

            draw->PathArcTo(ImVec2(max.x - rounding, max.y - rounding), rounding, 0.0f,
                            kPi * 0.5f, 12);
            draw->PathStroke(colour, ImDrawFlags_None, thickness);

            draw->PathArcTo(ImVec2(min.x + rounding, max.y - rounding), rounding, kPi * 0.5f,
                            kPi, 12);
            draw->PathStroke(colour, ImDrawFlags_None, thickness);
        }

        /**
         * @brief Draw the tray-and-arrow glyph in the middle of the drop zone.
         * @param draw   Draw list to append to.
         * @param centre Where the glyph is centred.
         * @param colour Packed colour.
         */
        void drop_glyph(ImDrawList* draw, const ImVec2& centre, ImU32 colour)
        {
            const float size      = 17.0f;
            const float thickness = 1.8f;

            const ImVec2 top    = ImVec2(centre.x, centre.y - size);
            const ImVec2 bottom = ImVec2(centre.x, centre.y + (size * 0.25f));

            draw->AddLine(top, bottom, colour, thickness);
            draw->AddLine(bottom, ImVec2(centre.x - (size * 0.5f), centre.y - (size * 0.3f)),
                          colour, thickness);
            draw->AddLine(bottom, ImVec2(centre.x + (size * 0.5f), centre.y - (size * 0.3f)),
                          colour, thickness);

            const float half = size * 0.95f;

            draw->AddLine(ImVec2(centre.x - half, centre.y + (size * 0.55f)),
                          ImVec2(centre.x - half, centre.y + size), colour, thickness);
            draw->AddLine(ImVec2(centre.x - half, centre.y + size),
                          ImVec2(centre.x + half, centre.y + size), colour, thickness);
            draw->AddLine(ImVec2(centre.x + half, centre.y + size),
                          ImVec2(centre.x + half, centre.y + (size * 0.55f)), colour,
                          thickness);
        }

        /**
         * @brief Put the cursor so that the next text of this width is centred.
         *
         * The offset is clamped at zero. Without that, text wider than the
         * column centres to a NEGATIVE offset and is drawn starting left of the
         * panel it belongs to — which is what a long project path did, straddling
         * both edges of the drop zone.
         *
         * @param width Width of the column.
         * @param text  The text about to be drawn.
         */
        void centre_next(float width, const char* text)
        {
            const float size   = ImGui::CalcTextSize(text).x;
            const float offset = (width - size) * 0.5f;

            if (offset > 0.0f)
            {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offset);
            }
        }

        /**
         * @brief Shorten text from the middle until it fits a given width.
         *
         * A path is elided in the middle rather than at the end because both
         * ends carry the meaning: the drive says which machine it is on and the
         * last component is the project's own name. Cuts land on code point
         * boundaries, so a Cyrillic path is shortened rather than corrupted.
         *
         * @param text  The text.
         * @param limit Width to fit, in pixels.
         * @return The text, or a shortened form of it.
         */
        std::string elide_middle(const std::string& text, float limit)
        {
            if (limit <= 0.0f || ImGui::CalcTextSize(text.c_str()).x <= limit)
            {
                return text;
            }

            std::vector<std::size_t> at;

            for (std::size_t i = 0U; i < text.size(); ++i)
            {
                if ((static_cast<unsigned char>(text[i]) & 0xC0U) != 0x80U)
                {
                    at.push_back(i);
                }
            }

            at.push_back(text.size());

            const std::size_t points = at.size() - 1U;

            std::string shortened = text;
            std::size_t keep      = points;

            while (keep > 8U)
            {
                keep -= 2U;

                const std::size_t tail = (keep * 2U) / 3U;
                const std::size_t head = keep - tail;

                shortened = text.substr(0U, at[head]) + "..." + text.substr(at[points - tail]);

                if (ImGui::CalcTextSize(shortened.c_str()).x <= limit)
                {
                    break;
                }
            }

            return shortened;
        }

        /**
         * @brief Draw text in one accent colour.
         * @param colour Packed colour.
         * @param text   The text.
         */
        void accented(ImU32 colour, const char* text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, colour);
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
        }

        /**
         * @brief The last component of a path.
         *
         * The analyser names a unit in full and a deep tree makes that longer
         * than the line it is drawn on; the file's own name is what a reader
         * watching a run recognises.
         *
         * @param path The path, as the analyser wrote it.
         * @return Its last component.
         */
        std::string tail_of(const std::string& path)
        {
            const size_t slash = path.find_last_of("/\\");

            if (slash == std::string::npos)
            {
                return path;
            }

            return path.substr(slash + 1U);
        }

        /*
         *   The deepest directory two directories share, lexically — never through
         *   the filesystem, for the reason every path comparison in this window
         *   gives. Each component is compared as the platform compares names,
         *   the root name included: a database written by a build and a path
         *   dropped or typed by a person can spell one directory `Proj` and
         *   `proj`, and on Windows those are one directory — compared exactly,
         *   they would meet at an ancestor of the project, and rule 3 would
         *   offer that ancestor as the root. The answer is spelled as ONE spells
         *   it, so it compares equal to ONE's own ancestors. Empty when they
         *   share nothing, which is two drives.
         */
        std::filesystem::path common_directory(const std::filesystem::path& one,
                                               const std::filesystem::path& other)
        {
            /* Two drives, or one path rooted and the other not: nothing shared. */
            if (!Platform::SameName(one.root_name(), other.root_name()) ||
                !one.has_root_directory() || !other.has_root_directory())
            {
                return std::filesystem::path();
            }

            std::filesystem::path       shared = one.root_path();
            const std::filesystem::path mine   = one.relative_path();
            const std::filesystem::path theirs = other.relative_path();

            auto a = mine.begin();
            auto b = theirs.begin();

            while ((a != mine.end()) && (b != theirs.end()) && !a->empty() &&
                   Platform::SameName(*a, *b))
            {
                shared /= *a;

                ++a;
                ++b;
            }

            return shared;
        }

        /**
         * @brief A path as UTF-8 with forward slashes, the way this screen prints paths.
         * @param path The path.
         * @return Its text.
         */
        std::string slashed(const std::filesystem::path& path)
        {
            std::string text = Platform::ToUtf8(path);

            std::replace(text.begin(), text.end(), '\\', '/');

            return text;
        }

        /**
         * @brief One path written relative to another, lexically.
         *
         * Components are compared as the platform compares names, for the reason
         * common_directory() gives: the analyser and the reader can spell one
         * directory two ways. Paths on two drives have nothing to be relative to
         * and are written in full; the anchor itself is "./".
         *
         * @param target The path to write.
         * @param anchor The directory it is written from.
         * @return The relative text, with forward slashes.
         */
        std::string relative_text(const std::filesystem::path& target,
                                  const std::filesystem::path& anchor)
        {
            if (anchor.empty() || !Platform::SameName(target.root_name(), anchor.root_name()) ||
                !target.has_root_directory() || !anchor.has_root_directory())
            {
                return slashed(target);
            }

            const std::filesystem::path mine = target.lexically_normal().relative_path();
            const std::filesystem::path base = anchor.lexically_normal().relative_path();

            auto a = mine.begin();
            auto b = base.begin();

            while ((a != mine.end()) && (b != base.end()) && !a->empty() && !b->empty() &&
                   Platform::SameName(*a, *b))
            {
                ++a;
                ++b;
            }

            std::string text;

            for (; b != base.end(); ++b)
            {
                if (!b->empty())
                {
                    text += "../";
                }
            }

            for (; a != mine.end(); ++a)
            {
                if (!a->empty())
                {
                    text += Platform::ToUtf8(*a);
                    text += '/';
                }
            }

            if (text.empty())
            {
                return "./";
            }

            text.pop_back();

            return text;
        }

        /**
         * @brief How wide a button must be to hold its label, and never narrower than asked.
         *
         * The widths below are the design's at 100 %; the label grows with the
         * monitor's scale and the width written beside it does not, which cut
         * "compile_commands.json" short at 125 %.
         *
         * @param label The button's label.
         * @param least The design's width for it.
         * @return The width to give it.
         */
        float fitting(const char* label, float least)
        {
            const float needed =
                ImGui::CalcTextSize(label).x + (ImGui::GetStyle().FramePadding.x * 2.0f);

            return (needed > least) ? needed : least;
        }

        /**
         * @brief Colour the next button as the step to take, beating slowly.
         *
         * The project bar's Run, reused (Results.cpp): the Active accent rather
         * than a category's, because it says where the eye should go and says
         * nothing about compliance. Pops with ImGui::PopStyleColor(2).
         *
         * @param dark Whether the dark theme is active.
         */
        void push_beckon(bool dark)
        {
            const float beat =
                0.5f + (0.5f * static_cast<float>(std::sin(ImGui::GetTime() * 2.2)));

            ImGui::PushStyleColor(ImGuiCol_Button,
                                  Palette::Tint(Accent::Active, dark, 0.22f + (0.30f * beat)));
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Active, dark));
        }

    } // namespace

    Welcome::Welcome()
    {
        analyser = Platform::FindAnalyser();
    }

    void Welcome::AttachWindow(Window* host)
    {
        window = host;
    }

    void Welcome::Dropped(const std::vector<std::string>& paths)
    {
        if (paths.empty())
        {
            return;
        }

        notice.clear();

        /* The shell hands over everything that was selected. Only one project
           can be open, so the first is taken — and the reader is told, because
           silently discarding the rest is how somebody ends up analysing a
           different folder from the one they meant. */
        if (paths.size() > 1U)
        {
            char text[160];

            std::snprintf(text, sizeof(text),
                          "%zu items were dropped. The first was taken; drop one at a time.",
                          paths.size());

            notice = text;
        }

        Open(paths.front());
    }

    void Welcome::Open(const std::string& utf8_path, bool analyse)
    {
        intake      = Project::Classify(utf8_path);
        flash       = kFlashSeconds;
        run_waiting = false;

        /* A new source has a next step of its own, and the button that takes it
           beckons until it is pressed — unless `--run` is about to press it. */
        acted = analyse;

        /* Asked at once, and answered while the reader is still looking at the
           drop zone. Nothing waits on it: the screen draws what it has, and the
           line appears when the analyser has spoken.

           **What is described is what would be ANALYSED**, which is not always the
           path that was dropped: a folder holding a compilation database is analysed
           through that database, and describing the folder instead walks it for
           sources and finds none. Tests/Stages/musl/draft is exactly that shape --
           a database naming 1 315 units beside no sources at all -- and the first
           cut of this said "No translation units" about it. The branch below is the
           same one the run itself takes a few lines down, and the two have to agree
           or the screen describes one program and analyses another. */
        if (Project::Usable(intake))
        {
            std::filesystem::path subject = intake.root;

            if ((intake.kind == IntakeKind::Folder) && !intake.databases.empty())
            {
                subject = intake.databases.front().path;
            }

            static_cast<void>(survey.Start(analyser, subject));
        }
        else
        {
            survey.Reset();
        }

        /* The window that says what this project is judged against opens on its
           own, before the run rather than behind a button — the user's
           instruction of 2026-09-10, and the design's own argument: the standard
           and the plan are *chosen before the first run, not after it*, and a
           choice nobody is shown is a default nobody made.

           Not when an immediate analysis was asked for. `--run` says run it now,
           and stopping to ask would contradict the one thing that flag is for. */
        if (!analyse && Project::Usable(intake))
        {
            OpenJudgement();
        }

        /* --run: start what pressing the button would start, for the input
           kinds that need nothing asked. A folder with no build file is the one
           case it cannot serve, because nothing on disk states its flags — the
           dialog opens below and waits, which is the honest answer. */
        if (analyse)
        {
            /* A database run starts from the root it will be offered, so it may
               have to wait for the analyser to say where the sources are — the
               same answer pressing the button waits for. Draw() starts it once
               the answer is in. */
            if (!Database().empty())
            {
                run_waiting = !StartDatabaseRun();

                return;
            }

            if ((intake.kind == IntakeKind::Solution) ||
                (intake.kind == IntakeKind::VcxProject))
            {
                analysis.StartProject(analyser, intake.root);

                return;
            }
        }

        /* A folder with a compilation database in it needs nothing asked: the
           database states the flags per unit, which is the stronger input, and
           a dialog in front of it would be friction charged for the better
           case. A folder without one carries no flags anywhere on disk, and
           that is precisely when somebody has to supply them -- so the dialog
           opens by itself rather than hiding behind a button. */
        if ((intake.kind == IntakeKind::Folder) && intake.databases.empty())
        {
            options.Open(intake.root);
        }
    }

    void Welcome::DrawModal(bool dark)
    {
        /* Raw sources need both dialogs. Opening both popups in one frame leaves
           neither usable, so the judgement is taken first and the compile flags
           follow on a later frame, before any analysis starts. */
        if (judged.IsOpen())
        {
            if (judged.Draw(dark, window))
            {
                analysis.JudgeAgainst(judged.Chosen().plan);
            }
        }
        else if (options.Draw(dark, window))
        {
            analysis.StartRawSources(analyser, intake.root, options.Chosen());
        }

        EvidenceIssue issue;

        if (evidence.DrawAsk(dark, window, analysis, issue))
        {
            /* The last document goes first, and nothing starts until it has: a
               file a viewer is holding survives every deletion, the analyser's
               included, and would be read afterwards as this run's answer. The
               page stays up when it cannot go, since nothing of it was touched. */
            std::filesystem::path survivor;

            if (analysis.ClearEvidence(survivor))
            {
                analysis.StartEvidence(analyser, issue);

                evidence_started = true;
            }
            else
            {
                evidence.Refused(survivor);
            }
        }

        evidence.DrawOutcome(dark, window);

        /* The window is made as tall as this screen and the dialog over it ask
           for, where the screen allows: compact while nothing is chosen, grown
           once a source and its rows are on it, and tall enough for the
           standard-and-plan window to show every row without a scrollbar. Asked
           here rather than in Draw because the dialog is measured here, and on
           the project page too, where Draw is not called. */
        if (window != nullptr)
        {
            window->FitHeight(std::max(drawn ? intake_need : 0.0f, judged.Wanted()));
        }

        drawn = false;
    }

    void Welcome::Draw(float dt, bool dark)
    {
        /* Once a frame, and only here: this is what moves the analyser's output
           from the reader thread into the screen. */
        analysis.Pump();
        survey.Pump();

        /* `--run` on a database whose root waited on the survey just pumped. */
        if (run_waiting && StartDatabaseRun())
        {
            run_waiting = false;
        }

        /* The standard-and-plan window opens at intake, usually before the analyser
           has said where the sources are, and stays up while the reader decides. A
           root decided under it — the survey answering, or a root chosen — moves
           where the project's own plan is looked for, so the list is read again
           rather than left naming a directory the run will not be started in. */
        if (judged.IsOpen())
        {
            const std::filesystem::path root = PlanRoot();

            if (root != judged_root)
            {
                judged_root = root;

                judged.Retarget(analyser.path.parent_path(), Platform::ToUtf8(judged_root));
            }
        }

        if (flash > 0.0f)
        {
            flash -= dt;

            if (flash < 0.0f)
            {
                flash = 0.0f;
            }
        }

        const float available = ImGui::GetContentRegionAvail().x;
        const float width     = (available < kColumnWidth) ? available : kColumnWidth;
        const float indent    = (available - width) * 0.5f;

        /* Deliberately NOT centred vertically. Centring needs the block's
           height, a screen does not know its own extent until it has been
           drawn, and feeding last frame's height back into this frame's
           position is a loop that does not converge: measured 2026-09-07 as
           three distinct images across eight captures of an idle window,
           which reads as a trembling interface. The window is sized to the
           content instead, which is the fix that has no feedback in it. */

        if (indent > 0.0f)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
        }

        ImGui::BeginGroup();
        ImGui::PushItemWidth(width);

        ImGui::Dummy(ImVec2(width, kColumnHead));

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontHead(), Window::kHeadSize);
        }

        ImGui::TextUnformatted("Point envy-ast at a project");

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextDisabled(
            "Everything reported here is produced by running the analyser as a separate "
            "process. This window computes nothing itself.");
        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(width, 10.0f));

        DrawDropZone(dark, width);

        if (!notice.empty())
        {
            ImGui::Dummy(ImVec2(width, 4.0f));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            accented(Palette::Color(Accent::Required, dark), notice.c_str());
            ImGui::PopTextWrapPos();
        }

        DrawIntake(dark, width);
        DrawRoot(dark, width);
        DrawPathNotice(dark, width);
        DrawJudgedAgainst(dark, width);
        DrawActions(dark, width);
        DrawRun(dark, width);

        /* The analyser's own location is NOT on this screen. The user's
           instruction of 2026-09-10 — the start window carries the drop zone and
           the choice of plan, and nothing else — and the design says the same of
           the running screen: it *told a reader nothing they could act on*.
           Where envy-ast.exe cannot be found at all it is a different sentence,
           because then there is something to act on and nothing else works. */
        if (analyser.origin == AnalyserOrigin::Missing)
        {
            ImGui::Dummy(ImVec2(width, 12.0f));

            DrawAnalyser(dark, width);
        }

        ImGui::PopItemWidth();
        ImGui::EndGroup();

        /* What the window would need to show the whole column: the frame's
           height, less the pane's, plus how far down the pane the column reaches
           with the pane's top padding below it as well. The column's width is
           fixed before it is drawn, so its height does not depend on the
           window's, and asking for it converges in one step rather than feeding
           back on itself. */
        {
            const float reach = (ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y) +
                                ImGui::GetScrollY() + ImGui::GetCursorStartPos().y +
                                kColumnHead;

            intake_need = ImGui::GetIO().DisplaySize.y - ImGui::GetWindowHeight() + reach;
            drawn       = true;
        }
    }

    void Welcome::DrawDropZone(bool dark, float width)
    {
        ImDrawList*  draw   = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 corner = ImVec2(origin.x + width, origin.y + kZoneHeight);

        const bool  lit    = flash > 0.0f;
        const float weight = lit ? (flash / kFlashSeconds) : 0.0f;

        const ImU32 edge =
            lit ? Palette::Color(Accent::Ok, dark) : Palette::Color(Accent::Line, dark);
        const ImU32 ink =
            lit ? Palette::Color(Accent::Ok, dark) : Palette::Color(Accent::Idle, dark);

        draw->AddRectFilled(origin, corner,
                            Palette::Tint(lit ? Accent::Ok : Accent::Line, dark,
                                          lit ? (0.10f * weight) : 0.05f),
                            12.0f);

        dashed_rect(draw, origin, corner, edge, 12.0f, 1.6f);

        drop_glyph(draw, ImVec2(origin.x + (width * 0.5f), origin.y + 62.0f), ink);

        /* ---- what the zone says ---- */
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 100.0f);

        if (intake.kind == IntakeKind::None)
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontHead(), Window::kHeadSize);
            }

            centre_next(width, "Drop a project folder here");
            ImGui::TextUnformatted("Drop a project folder here");

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            const char* second = "or a .sln, a .vcxproj, or a compile_commands.json";

            centre_next(width, second);
            ImGui::TextDisabled("%s", second);
        }
        else
        {
            const char* kind = Project::Describe(intake.kind);

            centre_next(width, kind);
            accented(
                Palette::Color(intake.problem.empty() ? Accent::Ok : Accent::Required, dark),
                kind);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            /* A database is written relative to the project root it will be run
               from, once that root is decided — the way every record names a
               file — and in full in the tooltip. Anything else, and a database
               still waiting on its root, is the path as it was given. */
            std::string written = intake.display;

            if (intake.kind == IntakeKind::CompileDatabase)
            {
                const RootOffer offer = OfferedRoot();

                if (!offer.path.empty())
                {
                    written = relative_text(intake.root, offer.path);
                }
            }

            /* Elided while the mono font is pushed, so the measurement is taken
               in the face the text is actually drawn in. */
            const std::string shown = elide_middle(written, width - 32.0f);

            centre_next(width, shown.c_str());
            ImGui::TextUnformatted(shown.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SetItemTooltip("%s", intake.display.c_str());

            /* What the analyser makes of it, under the path it makes it of. Absent
               until the answer is in rather than replaced by a placeholder: a line
               that says "counting..." and then a number is two pieces of news where
               the reader wanted one. */
            const std::string described = survey.Line();

            if (!described.empty())
            {
                centre_next(width, described.c_str());
                ImGui::TextDisabled("%s", described.c_str());
            }
        }

        /* ---- the button, centred under the text ---- */
        const float button = 190.0f;

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 14.0f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ((width - button) * 0.5f));

        if (ImGui::Button("Browse for a folder...", ImVec2(button, 0.0f)))
        {
            const std::string chosen =
                Platform::PickFolder("Choose a project folder", intake.display);

            if (!chosen.empty())
            {
                notice.clear();
                Open(chosen);
            }
        }

        /* The zone is painted onto the draw list and its contents placed inside
           it by hand, so **nothing has yet told the parent how tall it is** —
           the text and the button sit in the top half and are all the parent
           ever heard about. Moving the cursor past the zone does not tell it
           either: Dear ImGui grows a window's extent from the items submitted
           into it, never from where the cursor was put.

           So the zone claims itself, once, as one item. Two things come of it,
           and only the first is cosmetic: the parent stops reporting *"Code uses
           SetCursorPos() to extend window/parent boundaries"*, and the pane's
           scroll range starts covering the zone — which is what governs whether
           a short window can be scrolled to the bottom of this screen at all.

           **Latent until 2026-09-11**, when the analyser's location was struck
           from the screen below: until then something was always submitted after
           this and grew the extent by accident. A defect that needs an unrelated
           removal to become visible is one worth a comment.

           The claimed height carries the 14 px gap that used to follow, less the
           spacing Dummy adds after itself, so what comes next lands exactly
           where it did before. */
        const float gap   = 14.0f - ImGui::GetStyle().ItemSpacing.y;
        const float claim = (corner.y - origin.y) + ((gap > 0.0f) ? gap : 0.0f);

        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(width, claim));
    }

    void Welcome::DrawIntake(bool dark, float width)
    {
        if (intake.kind == IntakeKind::None)
        {
            return;
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);

        if (!intake.problem.empty())
        {
            const Accent accent =
                (intake.kind == IntakeKind::Unusable) ? Accent::Required : Accent::Advisory;

            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(accent, dark));
            ImGui::TextWrapped("%s", intake.problem.c_str());
            ImGui::PopStyleColor();
        }

        DrawCandidates(dark, "compilation database", intake.databases);
        DrawCandidates(dark, "Visual Studio solution", intake.solutions);
        DrawCandidates(dark, "Visual Studio project", intake.projects);

        if (intake.swept)
        {
            ImGui::Dummy(ImVec2(width, 4.0f));

            if (intake.truncated)
            {
                accented(Palette::Color(Accent::Required, dark),
                         "The folder has more subdirectories than this screen opens, so this "
                         "list may be incomplete.");
            }
            else
            {
                ImGui::TextDisabled("Looked in the folder itself and one level below it.");
            }
        }

        ImGui::PopTextWrapPos();
    }

    void Welcome::DrawCandidates(bool dark, const char* label,
                                 const std::vector<Candidate>& found)
    {
        if (found.empty())
        {
            return;
        }

        ImGui::Dummy(ImVec2(1.0f, 6.0f));

        char heading[96];

        std::snprintf(heading, sizeof(heading), "%zu %s%s", found.size(), label,
                      (found.size() == 1U) ? "" : "s");

        accented(Palette::Color(Accent::Ok, dark), heading);

        const std::size_t shown = (found.size() < 6U) ? found.size() : 6U;

        for (std::size_t i = 0U; i < shown; ++i)
        {
            ImGui::Bullet();

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            /* Written relative to the folder that was chosen; in full on hover. */
            ImGui::TextUnformatted(found[i].display.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SetItemTooltip("%s", slashed(found[i].path).c_str());
        }

        if (shown < found.size())
        {
            ImGui::TextDisabled("and %zu more", found.size() - shown);
        }
    }

    void Welcome::Rerun()
    {
        analysis.Repeat(analyser);
    }

    void Welcome::OpenEvidence()
    {
        /* Never over a run in flight: the dialog repeats the run on screen, and
           while one is running there is no finished run to repeat. */
        if (analysis.State() == RunState::Running)
        {
            return;
        }

        evidence.Ask(analysis.Configured());
    }

    bool Welcome::TakeEvidenceStarted()
    {
        return std::exchange(evidence_started, false);
    }

    void Welcome::EvidenceFinished()
    {
        evidence.Finished(analysis);
    }

    void Welcome::OpenJudgement()
    {
        /* The project's own plan is looked for where the analyser will look for
           it — the root the run is started in — which for a database run is not
           the path that was dropped. That root may be decided only after the
           window is up, and Draw() reads the list again when it is. */
        judged_root = PlanRoot();

        judged.Open(analyser.path.parent_path(), Platform::ToUtf8(judged_root));
    }

    std::filesystem::path Welcome::PlanRoot() const
    {
        const RootOffer offer = OfferedRoot();

        if (!offer.path.empty())
        {
            return offer.path;
        }

        /* Still waiting on the analyser: the database's directory is the root rule
           3 falls back to, and a better guess than the database file itself. */
        const std::filesystem::path database = Database();

        return database.empty() ? intake.root : database.parent_path();
    }

    std::filesystem::path Welcome::Database() const
    {
        if (intake.kind == IntakeKind::CompileDatabase)
        {
            return intake.root;
        }

        /* A folder holding a database is analysed through it — the branch Open()
           describes and the action below takes, which have to agree. */
        if ((intake.kind == IntakeKind::Folder) && !intake.databases.empty())
        {
            return intake.databases.front().path;
        }

        return std::filesystem::path();
    }

    RootOffer Welcome::OfferedRoot() const
    {
        const std::filesystem::path database = Database();

        const auto chosen = chosen_roots.find(database);

        if (!database.empty() && (chosen != chosen_roots.end()))
        {
            RootOffer offer;

            offer.path   = chosen->second;
            offer.reason = RootReason::Chosen;

            return offer;
        }

        return DefaultRoot();
    }

    RootOffer Welcome::DefaultRoot() const
    {
        RootOffer offer;

        const std::filesystem::path database = Database();

        if (database.empty())
        {
            return offer;
        }

        const std::filesystem::path home = database.parent_path();

        /* 1. A project configured beside its database keeps its home. Three
              reference builds are this shape: `.envy-ast/config.json` beside the
              database carries `boolean_type`, and a run started anywhere else
              reads none of it and reports as though the project had no Boolean
              type (measured once already). A file test and only that: this
              window reads no database. */
        offer.holds = MarkIn(home);

        if (!offer.holds.empty())
        {
            offer.path   = home;
            offer.reason = RootReason::Configured;

            return offer;
        }

        /* Every rule from here on starts where the sources are — the analyser's
           answer, because only it reads a database the way a run reads one.
           Nothing to offer until it has spoken, and nothing is started until then
           either. */
        if (!survey.Finished())
        {
            offer.reason = RootReason::Waiting;

            return offer;
        }

        if (!survey.Readable())
        {
            offer.path   = home;
            offer.reason = RootReason::Unread;

            return offer;
        }

        const std::filesystem::path& sources = survey.SourceRoot();

        /* 5. No common directory. A drive's root counts as none: it is a directory
              every file on the drive shares, and a project's committed records
              written to the top of a drive are records nobody would look for. */
        if (sources.empty() || (sources == sources.root_path()))
        {
            offer.path   = home;
            offer.reason = RootReason::NoCommon;

            return offer;
        }

        /* Where the sources meet the database's directory. It bounds every walk
           below and is rule 3's answer; empty when the two are on different
           drives. */
        const std::filesystem::path meeting = common_directory(sources, home);

        /* 1, continued. Rule 1's reason holds above the sources as well as beside
              the database: the commonest configured project keeps its plan at the
              repository root, its sources under src/ and its database under
              build/, and started in src/ the analyser would not load that plan
              — the verdict would change and nothing would say so. So the nearest directory from
           the sources upward that already holds one of the three files is the root, looked for
           no higher than where the sources meet the database's directory, or the folder that
           was dropped when that is higher, and never at a drive's root. Still a file test and
           only that. */
        std::filesystem::path stop = meeting;

        if (intake.kind == IntakeKind::Folder)
        {
            stop = common_directory(stop.empty() ? sources : stop, intake.root);
        }

        std::filesystem::path at = sources;

        while (at.has_relative_path())
        {
            offer.holds = MarkIn(at);

            if (!offer.holds.empty())
            {
                offer.path   = at;
                offer.reason = (at == sources) ? RootReason::Sources : RootReason::Enclosing;

                return offer;
            }

            if (stop.empty() || (at == stop))
            {
                break;
            }

            at = at.parent_path();
        }

        offer.holds.clear();

        /* 2. The checkout. An unconfigured project's records belong where its
              version control is: decision 5 was put to the user with the root
              named as the directory holding build/, and records anchored `a.c`
              inside src/ are not what was chosen. The nearest directory from the
              sources upward holding a version-control marker, looked for no
              higher than the meeting point. A meeting point that is a drive's
              root counts as none, as it does for rules 3 and 5: a database at
              C:/build meets sources under C:/Users/me/proj/src only at C:/,
              which says nothing about where the project is. So where the
              database sits among the sources, on another drive, or meets them
              only at a drive's root, only the sources themselves are asked — a
              home directory kept under version control is not climbed to from
              a project beneath it that is not. Unlike rule 1, this walk does not
              extend to a dropped folder: missing a plan changes the verdict,
              missing a checkout only places the records, and the reader sees
              where. */
        const std::filesystem::path bound =
            (meeting.empty() || !meeting.has_relative_path()) ? sources : meeting;

        at = sources;

        while (at.has_relative_path())
        {
            offer.holds = CheckoutIn(at);

            if (!offer.holds.empty())
            {
                offer.path   = at;
                offer.reason = RootReason::Checkout;

                return offer;
            }

            if (at == bound)
            {
                break;
            }

            at = at.parent_path();
        }

        offer.holds.clear();

        /* 3. Where the sources and the database meet, unless that is a drive's
              root. A database at repo/ or repo/build/ over sources under repo/src/
              meets them at repo/, which is the directory decision 5's example
              names, and it is offered ahead of src/ when nothing is under version
              control. A build directory beside an unversioned checkout meets it
              at their parent: known, accepted in the plan, shown, and one click
              from being changed. */
        if (!meeting.empty() && meeting.has_relative_path())
        {
            offer.path   = meeting;
            offer.reason = RootReason::Meeting;

            return offer;
        }

        /* 4. The sources — the database is on another drive, or meets them only
              at a drive's root. */
        offer.path   = sources;
        offer.reason = RootReason::Sources;

        return offer;
    }

    std::string Welcome::MarkIn(const std::filesystem::path& directory)
    {
        const std::filesystem::path marks[] = {
            Plan::FileIn(directory),
            Deviations::FileIn(directory),
            directory / ".envy-ast" / "config.json",
        };

        std::error_code error;
        std::string     holds;

        for (const std::filesystem::path& mark : marks)
        {
            if (std::filesystem::is_regular_file(mark, error))
            {
                holds = Platform::ToUtf8(mark.lexically_relative(directory));

                std::replace(holds.begin(), holds.end(), '\\', '/');

                return holds;
            }
        }

        return holds;
    }

    std::string Welcome::CheckoutIn(const std::filesystem::path& directory)
    {
        std::error_code error;

        /* A worktree or a submodule writes `.git` as a file naming where the
           repository is; either form marks the checkout's root. */
        const std::filesystem::path git = directory / ".git";

        if (std::filesystem::is_directory(git, error) ||
            std::filesystem::is_regular_file(git, error))
        {
            return ".git";
        }

        if (std::filesystem::is_directory(directory / ".hg", error))
        {
            return ".hg";
        }

        if (std::filesystem::is_directory(directory / ".svn", error))
        {
            return ".svn";
        }

        return std::string();
    }

    bool Welcome::StartDatabaseRun()
    {
        const std::filesystem::path database = Database();

        if (database.empty())
        {
            return true;
        }

        const RootOffer offer = OfferedRoot();

        if (offer.reason == RootReason::Waiting)
        {
            return false;
        }

        analysis.StartDatabase(analyser, database, offer.path);

        return true;
    }

    void Welcome::DrawRoot(bool dark, float width)
    {
        const std::filesystem::path database = Database();

        if (!Project::Usable(intake) || database.empty())
        {
            return;
        }

        const RootOffer offer = OfferedRoot();
        const bool      busy  = (analysis.State() == RunState::Running);

        ImGui::Dummy(ImVec2(width, 10.0f));

        /* What is left for the path is worked out before anything is placed on
           the row: a width read after the label answers about the next row. */
        const char* label   = "Project root";
        const char* change  = "Change…";
        const float padding = 12.0f;
        const float room    = width - ImGui::CalcTextSize(label).x -
                              ImGui::GetStyle().ItemSpacing.x - ImGui::CalcTextSize(change).x -
                              (padding * 2.0f) - 14.0f;

        const std::string shown = slashed(offer.path);

        /* Written relative to what was chosen — the folder, or the folder the
           database is in — so the row says where the root sits from there, and
           in full in the tooltip. */
        const std::filesystem::path chosen =
            (intake.kind == IntakeKind::Folder) ? intake.root : database.parent_path();

        /* One baseline for the label, the path and the button's word.
           AlignTextToFramePadding lifts the label by the frame padding in force,
           so the button's own padding is pushed first and the two agree; the
           path is a mono figure beside interface prose, and Dear ImGui aligns
           the two by their tops, so it is lowered by the difference of the two
           faces' ascents, asked of each face. */
        float lift = 0.0f;

        if (window != nullptr)
        {
            const float prose = ImGui::GetFontBaked()->Ascent;

            ImGui::PushFont(window->FontMono(), Window::kMonoSize);

            lift = prose - ImGui::GetFontBaked()->Ascent;

            ImGui::PopFont();
        }

        if (lift < 0.0f)
        {
            lift = 0.0f;
        }

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding, 4.0f));

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine();

        if (offer.reason == RootReason::Waiting)
        {
            ImGui::TextDisabled("waiting for the analyser");
        }
        else
        {
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            /* Elided while the mono face is pushed, so it is measured in the face
               it is drawn in. */
            const std::string fitted = elide_middle(relative_text(offer.path, chosen), room);

            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + lift);
            ImGui::TextUnformatted(fitted.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SetItemTooltip("%s", shown.c_str());
        }

        ImGui::SameLine(0.0f, 14.0f);

        ImGui::BeginDisabled(busy || (offer.reason == RootReason::Waiting));

        /* Its own id: the plan row below carries a button with the same label,
           and two items sharing an id in one window answer each other's clicks. */
        const bool pressed = ImGui::Button("Change…##root");

        ImGui::EndDisabled();
        ImGui::PopStyleVar();

        if (pressed)
        {
            const std::string picked = Platform::PickFolder("Choose the project root", shown);

            if (!picked.empty())
            {
                const std::filesystem::path root =
                    Platform::FromUtf8(picked).lexically_normal();

                /* Picking the directory that would have been offered anyway is not a
                   choice worth remembering: the offer then keeps following the
                   project as it would have without the detour through the dialog. */
                if (root == DefaultRoot().path)
                {
                    chosen_roots.erase(database);
                }
                else
                {
                    chosen_roots[database] = root;
                }
            }
        }

        std::string note;

        switch (offer.reason)
        {
        case RootReason::Waiting:
            note = "Nothing is started until the analyser has said where the database's "
                   "sources are: the root decides where this project's records and reports "
                   "are kept.";
            break;

        case RootReason::Configured:
            note = "The database's own directory, because it already holds " + offer.holds +
                   ". A project configured beside its database keeps its home: the analyser "
                   "is started here and reads its plan, its configuration and its deviation "
                   "records here.";
            break;

        case RootReason::Sources:
            /* Rule 1 answering at the sources themselves: say which file decided it,
               or a checkout above would look passed over for no reason. */
            if (!offer.holds.empty())
            {
                note = "The directory holding every source the database names, because it "
                       "already holds " +
                       offer.holds +
                       ". A project configured there keeps its home: the analyser is started "
                       "here and reads its plan, its configuration and its deviation records "
                       "here, and every record names its file relative to it.";
                break;
            }

            note = "The directory holding every source the database names, as the analyser "
                   "reports it — not the one the database sits in, which a build usually owns "
                   "and a clean build removes. The analyser is started here: "
                   "envy-ast-deviations.json is kept here, every record names its file "
                   "relative "
                   "to it, and this window's reports go to .envy-ast/ui/ beneath it.";
            break;

        case RootReason::Enclosing:
            note = "Above the directory holding every source the database names, because "
                   "it already holds " +
                   offer.holds +
                   ". A project configured there keeps its home: the analyser is started "
                   "here and reads its plan, its configuration and its deviation records "
                   "here, and every record names its file relative to it.";
            break;

        case RootReason::Checkout:
            note = "The checkout holding every source the database names, because it holds " +
                   offer.holds +
                   " — a project's records belong with its version control, not inside its "
                   "sources or in a directory a build owns. The analyser is started here: "
                   "envy-ast-deviations.json is kept here, every record names its file "
                   "relative "
                   "to it, and this window's reports go to .envy-ast/ui/ beneath it.";
            break;

        case RootReason::Meeting:
            note = "The deepest directory holding both every source the database names and the "
                   "database itself. The analyser is started here: "
                   "envy-ast-deviations.json is "
                   "kept here, every record names its file relative to it, and this window's "
                   "reports go to .envy-ast/ui/ beneath it.";
            break;

        case RootReason::NoCommon:
            note = "The database's sources share no directory short of a drive's root, so the "
                   "database's own directory is used. Change it if the project keeps its "
                   "records elsewhere.";
            break;

        case RootReason::Unread:
            note = "The analyser could not say where the sources are, so the database's own "
                   "directory is used.";
            break;

        case RootReason::Chosen:
            note = "Chosen for this database, and kept until this window closes. The analyser "
                   "is started here, so the records and the reports live here.";
            break;

        case RootReason::None:
        default:
            break;
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Idle, dark));
        ImGui::TextWrapped("%s", note.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();

        if (offer.reason == RootReason::Chosen)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding, 4.0f));
            ImGui::BeginDisabled(busy);

            if (ImGui::Button("Use the offered root##root"))
            {
                chosen_roots.erase(database);
            }

            ImGui::EndDisabled();
            ImGui::PopStyleVar();
        }
    }

    void Welcome::DrawPathNotice(bool dark, float width)
    {
        if (!Project::Usable(intake))
        {
            return;
        }

        std::string where = "The project root";
        std::string what;

        /* The root first, for a database: the analyser is started there, and a
           database inside it carries whatever the root's name holds. A root not yet
           decided is no answer, and the path taken in is asked instead. A test of
           two names and nothing more, so no source is read. */
        if (!Database().empty())
        {
            const RootOffer offer = OfferedRoot();

            if (offer.reason != RootReason::Waiting)
            {
                what = Project::Caution(Platform::ToUtf8(offer.path));
            }
        }

        if (what.empty())
        {
            where = "This path";
            what  = Project::Caution(intake.display);
        }

        if (what.empty())
        {
            return;
        }

        const std::string line =
            where + " holds " + what +
            ". envy-ast reads such a name correctly; another tool in your "
            "build may not.";

        ImGui::Dummy(ImVec2(width, 6.0f));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        accented(Palette::Color(Accent::Advisory, dark), line.c_str());
        ImGui::PopTextWrapPos();
    }

    void Welcome::DrawJudgedAgainst(bool dark, float width)
    {
        if (!Project::Usable(intake))
        {
            return;
        }

        ImGui::Dummy(ImVec2(width, 10.0f));

        /* The row carries a framed control, so its text is lifted onto that
           frame's centre line. Without this the words sit at the top of the row
           and the button hangs below them. Lifted by the button's own padding,
           pushed here for the whole row, or the words and the button's word land
           a padding's difference apart. */
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 4.0f));
        ImGui::AlignTextToFramePadding();

        ImGui::TextDisabled("Judged against");
        ImGui::SameLine();
        ImGui::TextUnformatted("MISRA C:2025 and MISRA C++:2023");
        ImGui::SameLine();
        ImGui::TextDisabled("and the plan");
        ImGui::SameLine();

        /* What the run will actually pass. An empty choice is not `strict` and
           must not be drawn as it: with no flag the analyser auto-loads the
           project's own plan where there is one, and calling that "strict" on
           screen would tell a project with a committed plan that its plan is
           being ignored. */
        const std::string& plan = analysis.Judgement();

        ImGui::TextUnformatted(plan.empty() ? "the project's own, or none" : plan.c_str());

        ImGui::SameLine(0.0f, 14.0f);

        /* Both are chosen **before** the first run, in that order, and the
           control says so where the reader is about to press Analyse.

           A framed button rather than a small one: `SmallButton` zeroes the
           vertical padding, which left the word pressed against the top and
           bottom of its own frame — the control read as though the text had not
           fitted. The padding here is smaller than the style's so it still sits
           inside a line of prose rather than beside it. */
        const bool change = ImGui::Button("Change…");

        ImGui::PopStyleVar();

        if (change)
        {
            OpenJudgement();
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Idle, dark));
        ImGui::TextWrapped(
            "Chosen before the first run, not after it: a plan is written in the standard's "
            "vocabulary, and one naming a guideline the loaded catalog does not hold is "
            "refused "
            "before a line of source is read.");
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
    }

    void Welcome::DrawActions(bool dark, float width)
    {
        if (!Project::Usable(intake))
        {
            return;
        }

        const bool busy = (analysis.State() == RunState::Running);

        ImGui::Dummy(ImVec2(width, 10.0f));

        ImGui::BeginDisabled(busy);

        /* The first button in the row is the step to take, and it beckons — the
           user's instruction of 2026-11-29 — until one of them is pressed for
           this source. Never while it cannot be pressed: a disabled control that
           pulses asks for a click it will refuse. */
        bool beckon = !acted && !busy;

        /* The database first and named first, because where one exists it is the
           better answer and the interface should say so by its ordering rather
           than by a paragraph. */
        if (!Database().empty())
        {
            /* Not until the root is decided: the root is where the run is
               started, and so where its records and reports go. */
            const bool waiting = (OfferedRoot().reason == RootReason::Waiting);
            const bool lead    = beckon && !waiting;

            beckon = false;

            ImGui::BeginDisabled(waiting);

            if (lead)
            {
                push_beckon(dark);
            }

            if (ImGui::Button(
                    "Analyse using compile_commands.json",
                    ImVec2(fitting("Analyse using compile_commands.json", 300.0f), 0.0f)))
            {
                acted = true;

                static_cast<void>(StartDatabaseRun());
            }

            if (lead)
            {
                ImGui::PopStyleColor(2);
            }

            ImGui::EndDisabled();
        }

        /* A Visual Studio project, dropped directly or found by the sweep. The
           database is the better answer where one exists, so this comes after
           it — and before raw sources, because a project states per-unit flags
           that a folder walk can only guess at. */
        const bool project_dropped =
            (intake.kind == IntakeKind::Solution) || (intake.kind == IntakeKind::VcxProject);

        std::filesystem::path project;

        if (project_dropped)
        {
            project = intake.root;
        }
        else if (!intake.solutions.empty())
        {
            project = intake.solutions.front().path;
        }
        else if (!intake.projects.empty())
        {
            project = intake.projects.front().path;
        }

        if (!project.empty())
        {
            if (!intake.databases.empty())
            {
                ImGui::SameLine();
            }

            const bool lead = beckon;

            beckon = false;

            if (lead)
            {
                push_beckon(dark);
            }

            if (ImGui::Button("Import and analyse",
                              ImVec2(fitting("Import and analyse", 190.0f), 0.0f)))
            {
                acted = true;

                analysis.StartProject(analyser, project);
            }

            if (lead)
            {
                ImGui::PopStyleColor(2);
            }
        }

        if (intake.kind == IntakeKind::Folder)
        {
            if (!intake.databases.empty() || !project.empty())
            {
                ImGui::SameLine();
            }

            const bool lead = beckon;

            if (lead)
            {
                push_beckon(dark);
            }

            if (ImGui::Button("Analyse raw sources...",
                              ImVec2(fitting("Analyse raw sources...", 200.0f), 0.0f)))
            {
                acted = true;

                options.Open(intake.root);
            }

            if (lead)
            {
                ImGui::PopStyleColor(2);
            }
        }

        ImGui::EndDisabled();

        if (!project.empty())
        {
            ImGui::Dummy(ImVec2(width, 4.0f));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Idle, dark));
            ImGui::TextWrapped(
                "'envy-ast import' reads %s and writes a compilation database, which is "
                "then "
                "analysed. It is a reader of MSBuild rather than an evaluator: whatever it "
                "could not follow is named in its output below, and that list is the "
                "difference between a database that describes your build and one that merely "
                "parses.",
                Platform::ToUtf8(project.filename()).c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }
    }

    void Welcome::DrawRun(bool dark, float width)
    {
        if (analysis.State() == RunState::Idle)
        {
            return;
        }

        ImGui::Dummy(ImVec2(width, 14.0f));

        /* The command that ran is NOT here any more. It belongs with everything
           else the run was configured with, on the settings page — the user's
           instruction of 2026-09-10. It is still kept and still written to
           `last-run.log`, so a run stays reproducible; what moved is where a reader is shown
           it. */

        if (analysis.State() == RunState::Failed)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Mandatory, dark));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            ImGui::TextWrapped("%s", analysis.Problem().c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();

            return;
        }

        if (analysis.State() == RunState::Running)
        {
            DrawProgress(dark, width);

            return;
        }

        /* Exit 1 is the compliance verdict, not a broken run, and is drawn in
           the Required accent rather than the Mandatory one for that reason.
           Every reference build in this repository exits 1. */
        const Accent accent = analysis.Broken()            ? Accent::Mandatory
                              : (analysis.ExitCode() == 0) ? Accent::Ok
                                                           : Accent::Required;

        ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(accent, dark));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextWrapped("%s", analysis.Verdict());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();

        /* The analyser's console output is NOT shown here, and that is the
           user's instruction of 2026-09-08 twice over: the findings belong on
           the project page, and putting an unbounded stream through one text
           call every frame is what makes a large run crawl — musl alone is
           38 463 findings. The whole of it is written to `last-run.log` beside
           the reports, and the last few lines are shown only when a run
           produced no page to open. */
        if (!analysis.Broken())
        {
            return;
        }

        const std::string tail = analysis.Tail(kTailLines);

        if (tail.empty())
        {
            return;
        }

        ImGui::Dummy(ImVec2(width, 8.0f));
        ImGui::TextDisabled("The last of what the analyser said");

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), Window::kMonoSize);
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextUnformatted(tail.c_str());
        ImGui::PopTextWrapPos();

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        if (!analysis.ReportDir().empty())
        {
            ImGui::Dummy(ImVec2(width, 4.0f));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            ImGui::TextDisabled("All of it, and this run's reports: %s",
                                Platform::ToUtf8(analysis.ReportDir()).c_str());
            ImGui::PopTextWrapPos();
        }
    }

    void Welcome::DrawProgress(bool dark, float width)
    {
        const uint32_t done  = analysis.UnitsDone();
        const uint32_t total = analysis.UnitsTotal();

        /* Counted in translation units read, which the design calls the only
           honest measure while the whole-program phase is still ahead — and it
           is the analyser's count, not one this window kept. Until the first
           unit finishes there is no fraction to draw and the line says so
           rather than drawing an empty bar that means nothing. */
        const float part =
            (total > 0U) ? (static_cast<float>(done) / static_cast<float>(total)) : 0.0f;

        char counted[64];

        if (total > 0U)
        {
            std::snprintf(counted, sizeof(counted), "%u / %u", static_cast<unsigned>(done),
                          static_cast<unsigned>(total));
        }
        else
        {
            std::snprintf(counted, sizeof(counted), "%s", "Reading the project");
        }

        /* The row's right edge, before anything is placed on it. */
        const float line_right = ImGui::GetCursorPosX() + width;

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), Window::kMonoSize + 2.0f);
        }

        accented(Palette::Color(Accent::Advisory, dark), counted);

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        if (total > 0U)
        {
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::TextDisabled("translation units read");
        }

        /* The unit most recently finished, right-aligned, named as the analyser
           named it and cut to its last component so a deep path does not push
           the count off the line. */
        const std::string unit = tail_of(analysis.CurrentUnit());

        if (!unit.empty() && (window != nullptr))
        {
            ImGui::PushFont(window->FontMono(), Window::kMonoSize);

            const float room = ImGui::CalcTextSize(unit.c_str()).x;

            ImGui::SameLine();

            if ((line_right - room) > (ImGui::GetCursorPosX() + 12.0f))
            {
                ImGui::SetCursorPosX(line_right - room);
                ImGui::TextDisabled("%s", unit.c_str());
            }
            else
            {
                ImGui::NewLine();
            }

            ImGui::PopFont();
        }

        /* The track: four pixels, as the design draws it, and the filled part is
           the analyser's fraction. Drawn rather than ImGui::ProgressBar, which
           puts a percentage inside a tall frame and cannot be told not to. */
        ImGui::Dummy(ImVec2(width, 6.0f));

        {
            const ImVec2 at     = ImGui::GetCursorScreenPos();
            const float  height = 4.0f;

            ImDrawList* draw = ImGui::GetWindowDrawList();

            draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height),
                                ImGui::GetColorU32(ImGuiCol_FrameBg), height * 0.5f);

            if (part > 0.0f)
            {
                draw->AddRectFilled(at, ImVec2(at.x + (width * part), at.y + height),
                                    Palette::Color(Accent::Advisory, dark), height * 0.5f);
            }

            ImGui::Dummy(ImVec2(width, height));
        }

        ImGui::Dummy(ImVec2(width, 6.0f));

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextDisabled("The whole-program rules run once every unit has been read, so "
                            "nothing is reported until the parse finishes.");
        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(width, 8.0f));

        if (ImGui::Button("Stop"))
        {
            analysis.Cancel();
        }

        ImGui::SameLine(0.0f, 12.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Stopping discards the run; nothing is written until it finishes.");
    }

    void Welcome::DrawAnalyser(bool dark, float width)
    {
        /* Drawn rather than ImGui::Separator(), which spans the whole pane: the
           rule has to stop where the column stops, or it reads as a divider
           belonging to the window instead of to this block of text. */
        const ImVec2 rule = ImGui::GetCursorScreenPos();

        ImGui::GetWindowDrawList()->AddLine(rule, ImVec2(rule.x + width, rule.y),
                                            Palette::Color(Accent::Line, dark), 1.0f);

        ImGui::Dummy(ImVec2(width, 10.0f));

        switch (analyser.origin)
        {
        case AnalyserOrigin::Installed:
            accented(Palette::Color(Accent::Ok, dark),
                     "envy-ast.exe is beside this window.");
            break;

        case AnalyserOrigin::BuildTree:
        {
            accented(Palette::Color(Accent::Advisory, dark),
                     "envy-ast.exe was found in the build tree, not beside this window.");

            const std::string where = Platform::ToUtf8(analyser.path);

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            ImGui::TextDisabled("%s", where.c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            break;
        }

        case AnalyserOrigin::Missing:
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Mandatory, dark));
            ImGui::TextWrapped(
                "envy-ast.exe was not found beside this window. Nothing can be analysed "
                "until "
                "it is there: this interface runs the analyser as a separate process and "
                "links none of it.");
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
            break;
        }
    }
} // namespace envy_ast::ui
