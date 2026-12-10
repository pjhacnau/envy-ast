/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Evidence.cpp
* Description: The evidence report's two dialogs.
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

#include "Evidence.hpp"
#include <Document.hpp>
#include <Platform.hpp>

#include <glaze/glaze.hpp>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   The few fields of `envy-ast-evidence.json` the answer states, as they
     *   are on the wire; everything else in the document is skipped.
     *
     *   NOT inside an anonymous namespace, for the reason `Report.cpp` gives
     *   for its own: glaze reflects a structure's field names through a
     *   variable template, and a type with internal linkage cannot name one.
     */
    namespace evidence_wire
    {
        struct Verdict
        {
            bool    satisfies_plan = false;
            int32_t exit_code      = 0;
        };

        struct Counts
        {
            uint32_t approved = 0U;
            uint32_t proposed = 0U;
            uint32_t total    = 0U;
        };

        struct RecordsStatement
        {
            Counts total;
        };

        struct Summary
        {
            std::string      document_id;
            bool             complete = false;
            Verdict          verdict;
            RecordsStatement records_statement;
        };
    } // namespace evidence_wire

    namespace
    {
        /** @brief Ignore every key the answer does not state. */
        constexpr glz::opts kLenient{ .error_on_unknown_keys = false };

        /*
         *   One line of the answer: what it is, what it says, and the whole path
         *   behind a file it names relative.
         */
        struct Fact
        {
            const char* label = "";   ///< What the line is, in capitals.
            std::string value;        ///< What it says.
            std::string full;         ///< The whole path, for the tooltip; may be empty.
            bool        mono = false; ///< Drawn in the fixed-width face.
        };

        /** @brief Width of the asking dialog, in unscaled pixels. */
        constexpr float kAskWidth = 720.0f;

        /** @brief Tallest it is drawn, in unscaled pixels. */
        constexpr float kAskHeight = 600.0f;

        /** @brief Width of the answering dialog, in unscaled pixels; its height fits it. */
        constexpr float kAnswerWidth = 600.0f;

        /** @brief Width of a short field: the date and the issue number. */
        constexpr float kShortField = 160.0f;

        /** @brief Width of the revision field and the project's name. */
        constexpr float kLongField = 380.0f;

        /** @brief The asking dialog's title, which is also its ImGui id. */
        constexpr const char* kAskTitle = "Produce the evidence report";

        /** @brief The answering dialog's. */
        constexpr const char* kAnswerTitle = "The evidence report";

        /**
         * @brief ImGui's own signature for the date field's filter.
         * @param data The callback data.
         * @return Zero to accept, one to refuse the character.
         */
        int date_field(ImGuiInputTextCallbackData* data)
        {
            return static_cast<int>(Document::DateField(data));
        }

        /**
         * @brief Digits and nothing else, at the keystroke.
         *
         * Not `ImGuiInputTextFlags_CharsDecimal`, which lets `.`, `+`, `-`, `*`
         * and `/` through: an issue number is a whole number and nothing else
         * is ever typed into it on purpose.
         *
         * @param data The callback data.
         * @return Zero to accept, one to refuse the character.
         */
        int digits_only(ImGuiInputTextCallbackData* data)
        {
            if ((data->EventChar >= '0') && (data->EventChar <= '9'))
            {
                return 0;
            }

            return 1;
        }

        /**
         * @brief A line of text in one colour.
         * @param colour Packed colour.
         * @param text   What it says.
         */
        void accented(unsigned int colour, const char* text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, colour);
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
        }

        /**
         * @brief A field's label, and the sentence beside it.
         * @param label What the field is.
         * @param note  What to put in it, dimmed.
         * @param wrap  Where the sentence wraps.
         */
        void field_label(const char* label, const char* note, float wrap)
        {
            ImGui::TextUnformatted(label);
            ImGui::PushTextWrapPos(wrap);
            ImGui::TextDisabled("%s", note);
            ImGui::PopTextWrapPos();
        }

        /**
         * @brief Put a dialog in the middle of the window, at a size that fits it.
         * @param width  How wide it wants to be.
         * @param height How tall it wants to be.
         * @return The width it was given.
         */
        float centre_dialog(float width, float height)
        {
            const ImGuiViewport* viewport = ImGui::GetMainViewport();

            ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x * 0.5f),
                                           viewport->WorkPos.y + (viewport->WorkSize.y * 0.5f)),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.5f));

            /* Sized to fit the window rather than to the content, for the reason
               the raw-source dialog gives: the form scrolls, and the buttons
               under it never leave the dialog. */
            const float fitted_width  = std::min(width, viewport->WorkSize.x - 60.0f);
            const float fitted_height = std::min(height, viewport->WorkSize.y - 60.0f);

            ImGui::SetNextWindowSize(ImVec2(fitted_width, fitted_height), ImGuiCond_Always);

            return fitted_width;
        }

        /**
         * @brief How much of a dialog the row of buttons under its form takes.
         *
         * Added up from the style rather than guessed at: three gaps (form to
         * rule, rule to air, air to buttons), the rule and the air themselves,
         * the buttons, and the window's own padding under them. A round figure
         * that came out short put a scrollbar on the dialog itself.
         *
         * @return The height, in pixels.
         */
        float footer_height()
        {
            const ImGuiStyle& style = ImGui::GetStyle();

            return ImGui::GetFrameHeight() + (style.ItemSpacing.y * 3.0f) + 5.0f +
                   style.WindowPadding.y + 1.0f;
        }

        /**
         * @brief A path as a line of the dialog shows it.
         * @param path The path.
         * @return It, as UTF-8, with forward slashes.
         */
        std::string shown(const std::filesystem::path& path)
        {
            std::string text = Platform::ToUtf8(path);

            std::replace(text.begin(), text.end(), '\\', '/');

            return text;
        }

        /**
         * @brief A `--profile=` value as a sentence of the dialog names it.
         * @param value What the flag is given; empty when it is not passed.
         * @return A shipped plan's name, a plan file's name, or what no flag means.
         */
        std::string plan_named(const std::string& value)
        {
            if (value.empty())
            {
                return "the project's own plan, or none";
            }

            /* A shipped plan's name has no directory, so this leaves it as it is
               and shortens a path to the file it names. */
            return "'" + Platform::ToUtf8(Platform::FromUtf8(value).filename()) + "'";
        }
    } // namespace

    bool Evidence::IssueNumber(const std::string& text)
    {
        if (text.empty())
        {
            return true;
        }

        if ((text.size() > 9U) || (text.front() == '0'))
        {
            return false;
        }

        return text.find_first_not_of("0123456789") == std::string::npos;
    }

    void Evidence::Ask(const Configuration& run)
    {
        /* Empty, every time. Last issue's date is not this issue's, and a field
           that arrives filled in is a field a reader signs without reading. */
        typed     = EvidenceIssue();
        previewed = EvidenceIssue();
        command.clear();

        built   = false;
        asking  = true;
        showing = false;
        imports = (run.input == Input::Solution) || (run.input == Input::VcxProject);
        subject = Platform::ToUtf8(run.subject.filename());
        root    = Platform::ToUtf8(run.root);
    }

    bool Evidence::DrawAsk(bool dark, Window* window, const Analysis& run, EvidenceIssue& issue)
    {
        if (!asking)
        {
            return false;
        }

        bool accepted = false;

        ImGui::OpenPopup(kAskTitle);

        const float dialog_width = centre_dialog(kAskWidth, kAskHeight);

        if (!ImGui::BeginPopupModal(kAskTitle, nullptr,
                                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings))
        {
            return false;
        }

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dialog_width - 30.0f);
        ImGui::TextDisabled(
            "The analyser runs this project again, configured as the run on screen was and "
            "reading the deviation records the project holds now, and writes the compliance "
            "evidence beside its reports: envy-ast-evidence.pdf, the "
            "document for signature, and envy-ast-evidence.json. It is a new run, not an "
            "export "
            "of this one — the page is reloaded from what it writes, so the figures on "
            "screen are the ones the document states.");
        ImGui::PopTextWrapPos();

        /* The one setting that can differ from the run on screen without a run
           in between: a plan chosen in the standard-and-plan window over the
           project page is kept for the next run and starts none. That next run
           is this one, so the reader is told rather than assured that nothing
           has changed -- the document states the plan it was judged against. */
        if (run.Judgement() != run.Configured().plan)
        {
            ImGui::Dummy(ImVec2(1.0f, 6.0f));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dialog_width - 30.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Required, dark));
            ImGui::TextWrapped(
                "The plan was changed after the run on screen: this run is judged "
                "against %s, where that one was judged against %s. The document "
                "and the page after it state the new plan.",
                plan_named(run.Judgement()).c_str(), plan_named(run.Configured().plan).c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }

        ImGui::Dummy(ImVec2(1.0f, 8.0f));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 8.0f));

        const float footer = footer_height();

        ImGui::BeginChild("##evidenceform", ImVec2(0.0f, -footer));

        /* The form's own right edge, taken inside the form and before anything
           is placed in it. */
        const float wrap = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;

        /* First, as page 1 states it first. Never filled in from the folder's or
           the database's name: a project's name is what its people call it, and a
           directory's is what a checkout happened to be called (E1). */
        field_label("Project name",
                    "The project's name as the document should state it, on page 1 and at "
                    "the head of every page. Nothing is filled in for you. Left empty, the "
                    "document says it is not stated.",
                    wrap);

        ImGui::SetNextItemWidth(std::min(kLongField, wrap - ImGui::GetCursorPosX()));
        ImGui::InputTextWithHint("##projectname", "not stated", &typed.project);

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        field_label("Issue date",
                    "The day this issue of the document is signed, as dd-mm-yyyy. Nothing is "
                    "filled in for you: the analyser would take today's date from the clock, "
                    "and a document is issued on a day somebody decides.",
                    wrap);

        ImGui::SetNextItemWidth(kShortField);
        ImGui::InputTextWithHint("##issuedate", "DD-MM-YYYY", &typed.date,
                                 ImGuiInputTextFlags_CallbackCharFilter |
                                     ImGuiInputTextFlags_CallbackEdit,
                                 &date_field);

        const bool date_ok = Document::IsDate(typed.date);

        /* Said only of a date typed in full: half a date is a date being
           typed, and telling somebody mid-keystroke that it is wrong is noise. */
        if ((typed.date.size() == 10U) && !date_ok)
        {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::AlignTextToFramePadding();
            accented(Palette::Color(Accent::Required, dark), "not a day that exists");
        }

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        field_label("Issue number",
                    "A whole number from 1. Left empty, the document says the issue is not "
                    "stated.",
                    wrap);

        ImGui::SetNextItemWidth(kShortField);
        ImGui::InputTextWithHint("##issuenumber", "not stated", &typed.number,
                                 ImGuiInputTextFlags_CallbackCharFilter, &digits_only);

        const bool number_ok = IssueNumber(typed.number);

        if (!number_ok)
        {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::AlignTextToFramePadding();
            accented(Palette::Color(Accent::Required, dark),
                     "a whole number from 1, no leading zero");
        }

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        field_label("Revision",
                    "The revision of the source analysed, as your project names one — a tag, a "
                    "commit, a baseline. Nothing reads version control. Left empty, the "
                    "document says it is not stated.",
                    wrap);

        ImGui::SetNextItemWidth(std::min(kLongField, wrap - ImGui::GetCursorPosX()));
        ImGui::InputTextWithHint("##revision", "not stated", &typed.revision);

        /* The database the document digests is the one this window derived, in
           its own `.envy-ast/ui/`, and it names this machine's paths — so the
           document identifies a file no pipeline has. */
        if (imports)
        {
            ImGui::Dummy(ImVec2(1.0f, 12.0f));
            ImGui::PushTextWrapPos(wrap);
            ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Required, dark));
            ImGui::TextWrapped(
                "%s was taken in as a Visual Studio file, so the compilation database this "
                "document identifies is one this window generated, in .envy-ast/ui/. A "
                "pipeline "
                "reproduces the document only from a compilation database written by "
                "'envy-ast import' and committed with the project.",
                subject.c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }

        /* Rebuilt when what was typed changes, never per frame: building it asks
           the filesystem whether the project has recorded anything. */
        if (!built || (typed.date != previewed.date) || (typed.number != previewed.number) ||
            (typed.project != previewed.project) || (typed.revision != previewed.revision))
        {
            previewed = typed;
            command   = run.EvidenceCommand(typed);
            built     = true;
        }

        ImGui::Dummy(ImVec2(1.0f, 12.0f));
        field_label("The command that will run",
                    "Verbatim, as the analyser will receive it. Once the run has written its "
                    "report it is on the settings page as the command that ran; a run that "
                    "writes none leaves it at the top of last-run.log.",
                    wrap);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontMono(), Window::kMonoSize);
        }

        ImGui::PushTextWrapPos(wrap);
        ImGui::TextUnformatted(command.empty() ? "(there is no run to repeat)"
                                               : command.c_str());
        ImGui::PopTextWrapPos();

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        ImGui::EndChild();

        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 4.0f));

        const bool ready = date_ok && number_ok && !command.empty();

        ImGui::BeginDisabled(!ready);

        if (ImGui::Button("Produce", ImVec2(140.0f, 0.0f)))
        {
            issue    = typed;
            accepted = true;
            asking   = false;

            ImGui::CloseCurrentPopup();
        }

        ImGui::EndDisabled();

        ImGui::SameLine();

        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f)))
        {
            asking = false;

            ImGui::CloseCurrentPopup();
        }

        if (!date_ok)
        {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("The document needs its issue date.");
        }

        ImGui::EndPopup();

        return accepted;
    }

    bool Evidence::OpenPath(const std::filesystem::path& path, const char* what)
    {
        std::string problem;

        if (Platform::OpenWithSystem(path, problem))
        {
            return true;
        }

        opened     = std::string(what) + " could not be opened from here: " + problem + ".";
        opened_bad = true;

        return false;
    }

    bool Evidence::OpenDocument()
    {
        if (OpenPath(document, "It"))
        {
            opened     = "Handed to this computer's PDF viewer.";
            opened_bad = false;

            return true;
        }

        return false;
    }

    std::string Evidence::Near(const std::filesystem::path& path) const
    {
        const std::string whole = shown(path);
        const std::string near  = Document::Relative(root, whole);

        /* Relative where the file is under the project, which is where a run
           writes it; a report directory that had to fall back to somewhere
           else is named whole, since a chain of `..` names nothing a reader
           recognises. */
        if (near.empty() || (near.rfind("..", 0U) == 0U))
        {
            return whole;
        }

        return near;
    }

    void Evidence::ReadSummary(const std::filesystem::path& file)
    {
        summary_read = false;
        document_id.clear();

        std::ifstream stream(file, std::ios::binary);

        if (!stream.is_open())
        {
            return;
        }

        const std::string buffer((std::istreambuf_iterator<char>(stream)),
                                 std::istreambuf_iterator<char>());

        evidence_wire::Summary summary;

        if (glz::read<kLenient>(summary, buffer))
        {
            return;
        }

        summary_read = true;
        document_id  = summary.document_id;
        complete     = summary.complete;
        satisfies    = summary.verdict.satisfies_plan;
        records      = summary.records_statement.total.total;
        approved     = summary.records_statement.total.approved;
        proposed     = summary.records_statement.total.proposed;
    }

    void Evidence::Finished(const Analysis& run)
    {
        asking     = false;
        showing    = true;
        exists     = false;
        opened_bad = false;

        headline.clear();
        detail.clear();
        opened.clear();

        document.clear();
        data.clear();
        log.clear();
        blocking.clear();

        root         = Platform::ToUtf8(run.ProjectRoot());
        issued       = run.Configured().issue;
        summary_read = false;

        std::error_code error;

        if (!run.ReportDir().empty())
        {
            document = run.ReportDir() / Analysis::kEvidencePdfName;
            data     = run.ReportDir() / Analysis::kEvidenceJsonName;
            log      = run.ReportDir() / "last-run.log";
            exists   = std::filesystem::is_regular_file(document, error) && !error;

            if (!std::filesystem::is_regular_file(log, error) || error)
            {
                log.clear();
            }
        }

        if (run.State() == RunState::Failed)
        {
            accent   = Accent::Mandatory;
            headline = "No evidence report";
            detail =
                "The analyser could not be started, so no document exists. " + run.Problem();
            exists = false;

            return;
        }

        const int32_t code = run.ExitCode();

        if (((code == 0) || (code == 1) || (code == 3)) && exists)
        {
            if (std::filesystem::is_regular_file(data, error) && !error)
            {
                ReadSummary(data);
            }
            else
            {
                data.clear();
            }

            if (code == 3)
            {
                /* The analyser writes an incomplete run's evidence on purpose
                   (decision 4 of the plan), marked as having no verdict. */
                accent   = Accent::Required;
                headline = "Written for a run that did not complete";
                detail   = "The document says so and carries no verdict. Some of the project "
                           "was not analysed; the page behind this says how much, in the "
                           "analyser's own words.";
            }
            else
            {
                accent   = Accent::Ok;
                headline = "The evidence report is written";
                detail   = "The page behind this is the run the document states: it was "
                           "re-read from what this run wrote.";
            }

            OpenDocument();

            return;
        }

        accent   = Accent::Mandatory;
        headline = "No evidence report";
        exists   = false;

        data.clear();

        switch (code)
        {
        case 0:
        case 1:
            /* Not expected: the analyser writes both evidence files or neither
               and exits 3 when it cannot. Said as it stands rather than guessed at. */
            detail = "The run finished, but wrote no evidence document.";
            break;

        case 2:
            detail = "The analyser refused the command as a usage error, and no document "
                     "exists.";
            break;

        case 3:
            detail = "The run did not complete — it failed, or it was stopped — and no "
                     "document exists.";
            break;

        default:
            detail = "The analyser did not return one of its own exit codes (it exited " +
                     std::to_string(static_cast<int>(code)) + "), and no document exists.";
            break;
        }

        if (!log.empty())
        {
            detail += " What the analyser said is in its log.";
        }
    }

    void Evidence::Refused(const std::filesystem::path& survivor)
    {
        asking     = false;
        showing    = true;
        exists     = false;
        opened_bad = false;

        accent   = Accent::Required;
        headline = "No run was started";
        detail   = "The last evidence document could not be deleted. It is most likely open in "
                   "another program — a PDF viewer holds the file while it shows it. Close it "
                   "there and produce the report again: a run started beside it could not "
                   "replace it, and would leave the earlier issue where this one's belongs. "
                   "The page behind this is unchanged.";

        opened.clear();
        document.clear();
        data.clear();
        log.clear();

        summary_read = false;
        blocking     = survivor;
    }

    void Evidence::DrawHeading(bool dark, Window* window, float wrap)
    {
        const float scale  = (window != nullptr) ? window->Scale() : 1.0f;
        const float radius = 17.0f * scale;
        const float gap    = 14.0f * scale;

        const unsigned int ink = Palette::Color(accent, dark);

        const ImVec2 corner = ImGui::GetCursorScreenPos();
        const float  head_y = ImGui::GetCursorPosY();
        const ImVec2 middle(corner.x + radius, corner.y + radius);

        ImDrawList* draw = ImGui::GetWindowDrawList();

        /* The state is the mark's shape as well as its colour: a tick, an
           exclamation, a cross. Drawn rather than taken from the icon face,
           which is not on every machine, and in the palette's own words for
           done, warned and failed. */
        draw->AddCircleFilled(middle, radius, Palette::Tint(accent, dark, 0.16f));

        const float stroke = 2.2f * scale;
        const float u      = radius / 17.0f;

        if (accent == Accent::Ok)
        {
            const ImVec2 tick[3] = { ImVec2(middle.x - (7.0f * u), middle.y + (0.5f * u)),
                                     ImVec2(middle.x - (2.0f * u), middle.y + (5.5f * u)),
                                     ImVec2(middle.x + (7.5f * u), middle.y - (5.0f * u)) };

            draw->AddPolyline(tick, 3, ink, ImDrawFlags_None, stroke);
        }
        else if (accent == Accent::Required)
        {
            draw->AddLine(ImVec2(middle.x, middle.y - (8.0f * u)),
                          ImVec2(middle.x, middle.y + (2.5f * u)), ink, stroke);
            draw->AddCircleFilled(ImVec2(middle.x, middle.y + (7.0f * u)), 1.6f * scale, ink);
        }
        else
        {
            draw->AddLine(ImVec2(middle.x - (6.0f * u), middle.y - (6.0f * u)),
                          ImVec2(middle.x + (6.0f * u), middle.y + (6.0f * u)), ink, stroke);
            draw->AddLine(ImVec2(middle.x - (6.0f * u), middle.y + (6.0f * u)),
                          ImVec2(middle.x + (6.0f * u), middle.y - (6.0f * u)), ink, stroke);
        }

        const float indent = (radius * 2.0f) + gap;

        ImGui::Indent(indent);

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontHead(), Window::kBodySize + 4.0f);
        }

        /* The headline on the mark's middle when it is one line, which it is
           whenever the detail under it is the part that runs long. */
        const float line = ImGui::GetTextLineHeight();

        ImGui::SetCursorPosY(head_y + std::max(0.0f, radius - (line * 0.5f) - (6.0f * scale)));
        ImGui::PushTextWrapPos(wrap);
        accented(ink, headline.c_str());
        ImGui::PopTextWrapPos();

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        if (!detail.empty())
        {
            ImGui::PushTextWrapPos(wrap);
            ImGui::TextDisabled("%s", detail.c_str());
            ImGui::PopTextWrapPos();
        }

        ImGui::Unindent(indent);

        /* The mark was painted, not submitted, so its height is claimed for
           it where the text beside it is shorter. */
        const float under = head_y + (radius * 2.0f);

        if (ImGui::GetCursorPosY() < under)
        {
            ImGui::Dummy(ImVec2(1.0f, under - ImGui::GetCursorPosY()));
        }
    }

    void Evidence::DrawFacts(Window* window, float wrap)
    {
        /* Each line says something the run wrote or was told, and nothing
           this window worked out: the files by their names, the four
           statements as they were passed, and the document's own answers. */
        std::vector<Fact> facts;

        if (exists)
        {
            facts.push_back({ "DOCUMENT", Near(document), shown(document), true });

            if (!data.empty())
            {
                facts.push_back({ "DATA", Near(data), shown(data), true });
            }

            if (summary_read && !document_id.empty())
            {
                facts.push_back({ "IDENTITY", document_id, std::string(), true });
            }

            facts.push_back(
                { "ISSUE",
                  issued.date + ", issue " +
                      (issued.number.empty() ? std::string("not stated") : issued.number),
                  std::string(), false });

            facts.push_back(
                { "PROJECT",
                  (issued.project.empty() ? std::string("not stated") : issued.project) +
                      ", revision " +
                      (issued.revision.empty() ? std::string("not stated") : issued.revision),
                  std::string(), false });

            if (summary_read)
            {
                facts.push_back({ "VERDICT",
                                  !complete   ? "none — the run did not complete"
                                  : satisfies ? "satisfies the plan"
                                              : "does not satisfy the plan",
                                  std::string(), false });

                facts.push_back({ "RECORDS",
                                  (records == 0U) ? std::string("none read")
                                                  : (std::to_string(records) + " read — " +
                                                     std::to_string(approved) + " approved, " +
                                                     std::to_string(proposed) + " proposed"),
                                  std::string(), false });
            }
        }
        else if (!blocking.empty())
        {
            facts.push_back({ "HELD OPEN", Near(blocking), shown(blocking), true });
        }
        else if (!log.empty())
        {
            facts.push_back({ "LOG", Near(log), shown(log), true });
        }

        if (facts.empty())
        {
            return;
        }

        if (window != nullptr)
        {
            ImGui::PushFont(window->FontBody(), Window::kSmallSize);
        }

        /* The label column as wide as its widest label, measured in the face
           the labels are drawn in, before any of them is placed. */
        float column = 0.0f;

        for (const Fact& fact : facts)
        {
            column = std::max(column, ImGui::CalcTextSize(fact.label).x);
        }

        const float small = ImGui::GetTextLineHeight();

        if (window != nullptr)
        {
            ImGui::PopFont();
        }

        column += ImGui::GetStyle().ItemSpacing.x * 2.0f;

        const float left = ImGui::GetCursorPosX();
        const float body = ImGui::GetTextLineHeight();

        float row_y = 0.0f;
        float value = 0.0f;

        for (const Fact& fact : facts)
        {
            row_y = ImGui::GetCursorPosY();

            /* Three faces on one line, each set on the body's baseline rather
               than its top, so the small label and the fixed-width value read
               as one line with the words beside them. */
            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::SetCursorPosY(row_y + ((body - small) * 0.78f));
            ImGui::TextDisabled("%s", fact.label);

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::SameLine();

            if (fact.mono && (window != nullptr))
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            value = ImGui::GetTextLineHeight();

            ImGui::SetCursorPos(ImVec2(left + column, row_y + ((body - value) * 0.78f)));
            ImGui::PushTextWrapPos(wrap);
            ImGui::TextUnformatted(fact.value.c_str());
            ImGui::PopTextWrapPos();

            if (!fact.full.empty())
            {
                ImGui::SetItemTooltip("%s", fact.full.c_str());
            }

            if (fact.mono && (window != nullptr))
            {
                ImGui::PopFont();
            }
        }
    }

    void Evidence::DrawActions(bool dark, Window* window)
    {
        const float scale = (window != nullptr) ? window->Scale() : 1.0f;

        /* The row's right edge, taken before anything is placed on it. */
        const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;

        const std::filesystem::path& where = exists              ? document
                                             : !blocking.empty() ? blocking
                                                                 : log;

        bool any = false;

        if (exists)
        {
            if (ImGui::Button("Open it again"))
            {
                OpenDocument();
            }

            any = true;
        }
        else if (!log.empty() && blocking.empty())
        {
            if (ImGui::Button("Open the log"))
            {
                if (OpenPath(log, "The log"))
                {
                    opened.clear();
                }
            }

            ImGui::SetItemTooltip("%s", shown(log).c_str());

            any = true;
        }

        if (!where.empty())
        {
            if (any)
            {
                ImGui::SameLine(0.0f, 10.0f);
            }

            /* The folder, opened as the system opens one. Selecting the file in
               it would be a call this window does not have. */
            if (ImGui::Button("Show in folder"))
            {
                if (OpenPath(where.parent_path(), "The folder"))
                {
                    opened_bad = false;
                }
            }

            ImGui::SetItemTooltip("%s", shown(where.parent_path()).c_str());

            any = true;
        }

        const char* const kClose = "Close";

        const float close =
            std::max(96.0f * scale,
                     ImGui::CalcTextSize(kClose).x + (ImGui::GetStyle().FramePadding.x * 2.0f));

        if (any)
        {
            ImGui::SameLine();
        }

        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - close));

        ImGui::PushStyleColor(ImGuiCol_Button, Palette::Color(Accent::Active, dark));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Palette::Color(Accent::Active, dark));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Palette::Color(Accent::Active, dark));
        ImGui::PushStyleColor(ImGuiCol_Text, Palette::OnActive(dark));

        if (ImGui::Button(kClose, ImVec2(close, 0.0f)))
        {
            showing = false;

            ImGui::CloseCurrentPopup();
        }

        ImGui::PopStyleColor(4);
    }

    void Evidence::DrawOutcome(bool dark, Window* window)
    {
        if (!showing)
        {
            return;
        }

        ImGui::OpenPopup(kAnswerTitle);

        const float          scale    = (window != nullptr) ? window->Scale() : 1.0f;
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const float width = std::min(kAnswerWidth * scale, viewport->WorkSize.x - 60.0f);

        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x * 0.5f),
                                       viewport->WorkPos.y + (viewport->WorkSize.y * 0.5f)),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));

        /* As tall as what it says, and no taller: the answer is a few lines,
           and a fixed box left a third of itself empty under them. The width
           is held, so the prose wraps where it was laid out to. */
        ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f),
                                            ImVec2(width, viewport->WorkSize.y - 60.0f));

        /* Read by the popup at its Begin, and popped straight after it. */
        const ImVec2 padding = ImGui::GetStyle().WindowPadding;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(padding.x * 1.6f, padding.y * 1.7f));

        const bool open = ImGui::BeginPopupModal(
            kAnswerTitle, nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);

        ImGui::PopStyleVar();

        if (!open)
        {
            return;
        }

        /* The prose's right edge, from the width the dialog was given rather
           than from the content region, which an auto-sizing window is still
           working out on its first frame. */
        const float wrap = ImGui::GetCursorPosX() + width - (padding.x * 1.6f * 2.0f);

        DrawHeading(dark, window, wrap);

        ImGui::Dummy(ImVec2(1.0f, 6.0f * scale));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 6.0f * scale));

        DrawFacts(window, wrap);

        if (!opened.empty())
        {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * scale));

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontBody(), Window::kSmallSize);
            }

            ImGui::PushTextWrapPos(wrap);

            if (opened_bad)
            {
                accented(Palette::Color(Accent::Required, dark), opened.c_str());
            }
            else
            {
                ImGui::TextDisabled("%s", opened.c_str());
            }

            ImGui::PopTextWrapPos();

            if (window != nullptr)
            {
                ImGui::PopFont();
            }
        }

        ImGui::Dummy(ImVec2(1.0f, 6.0f * scale));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 4.0f * scale));

        DrawActions(dark, window);

        ImGui::EndPopup();
    }
} // namespace envy_ast::ui
