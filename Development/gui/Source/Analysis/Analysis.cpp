/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Analysis.cpp
* Description: Building the analyser's command line, and reading it back.
*
* Comment:
*   Long forms are used for the include paths and the defines — --include= and
*   --define= rather than -I and -D — for one reason: each is then a single
*   argument.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Analysis.hpp"
#include <Deviations.hpp>
#include <Document.hpp>
#include <Report.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief The formats every run of this window asks for. */
        constexpr const char* kFormats = "--format=sarif,metrics";

        /*
         *   The formats a run asking for the evidence asks for.
         *
         *   `sarif` and `metrics` still, because the run replaces the one on screen
         *   and the page is reloaded from them; `evidence` and `pdf` both, because
         *   the analyser refuses `pdf` without `evidence` and `evidence` without
         *   `sarif` -- the document carries the SARIF's digest.
         */
        constexpr const char* kEvidenceFormats = "--format=sarif,metrics,evidence,pdf";

        /**
         * @brief Append what the reader stated about the document, as flags.
         *
         * **`--report-date=` is always passed, even empty.** Left off, the
         * analyser would date the document from the clock -- a value this window
         * would then have supplied by omission, which it must never do --
         * while an empty one is refused as a usage error, which is the honest
         * outcome of a date nobody stated. The dialog does not let it be empty;
         * this is what makes that a property rather than a hope. The other three are
         * passed only when stated, and the document says *not stated* otherwise --
         * the project's name included, which is never taken from a folder's.
         *
         * @param issue What the reader stated, or null for no evidence.
         * @param flags Where to append.
         */
        void append_issue(const EvidenceIssue* issue, std::vector<std::string>& flags)
        {
            if (issue == nullptr)
            {
                return;
            }

            flags.emplace_back("--report-date=" + issue->date);

            if (!issue->number.empty())
            {
                flags.emplace_back("--issue=" + issue->number);
            }

            if (!issue->project.empty())
            {
                flags.emplace_back("--project-name=" + issue->project);
            }

            if (!issue->revision.empty())
            {
                flags.emplace_back("--revision=" + issue->revision);
            }
        }

        /**
         * @brief Whether a flag is one a repeated run states afresh.
         * @param flag An argument of the last run.
         * @return true for the records, the plan, the formats and the evidence flags.
         */
        bool restated(const std::string& flag)
        {
            static const char* const kTaken[] = {
                "--deviations=", "--profile=",      "--format=",  "--report-date=",
                "--issue=",      "--project-name=", "--revision="
            };

            for (const char* prefix : kTaken)
            {
                if (flag.rfind(prefix, 0U) == 0U)
                {
                    return true;
                }
            }

            return false;
        }
    } // namespace

    std::filesystem::path Analysis::WorkDir(const std::filesystem::path& root)
    {
        /* The project's own `.envy-ast/`, which is where everything a run produces
           belongs: the derived compilation database, the reports and the log of
           what the analyser said. The user's decision, 2026-09-08 — one place
           per project rather than a scratch directory somewhere else, so that
           what a run left behind is beside the code it was about and survives
           the window being closed.
           `.envy-ast/` is the analyser's own directory and its layout is internal,
           so the interface keeps to a subdirectory of its own inside it. */
        std::error_code error;

        if (!root.empty())
        {
            const std::filesystem::path where = root / ".envy-ast" / "ui";

            std::filesystem::create_directories(where, error);

            if (!error)
            {
                return where;
            }
        }

        /* A tree that cannot be written to is a real case — a read-only checkout,
           a network share, an analysis of somebody else's sources. Falling back
           keeps the window working rather than refusing the run. */
        return Platform::RunDir();
    }

    void Analysis::JudgeAgainst(const std::string& wanted)
    {
        plan = wanted;
    }

    std::vector<std::string> Analysis::ReportFlags(const std::filesystem::path& root)
    {
        std::vector<std::string> flags;

        /* **The one place the run's project root is settled**, and it is here
           because it is the one place every start already passes it. Set only
           in StartProject before, it was empty for a dropped folder and for a
           dropped database — so Repeat() re-derived the deviations flag from
           nothing and dropped it, and a root left over from an earlier project
           in the same session was worse than empty. */
        project_root = root;

        /* Recorded as the flags are settled rather than read back off them
           afterwards: this is the one place that knows both what was asked for
           and what was declined, and a page that re-derived it would be a second
           opinion about a command line this process built itself. */
        config.root = root;
        config.plan.clear();
        config.records.clear();
        config.evidence = false;
        config.issue    = EvidenceIssue();

        report_dir = WorkDir(root);

        if (report_dir.empty())
        {
            return flags;
        }

        /* Emptied rather than reused. A run that writes no SARIF -- refused
           flags, a plan the standard does not permit -- would otherwise leave
           the previous run's report in place, and the page would open on it
           looking entirely current. */
        Empty();

        if (!plan.empty())
        {
            config.plan = plan;
        }

        const std::filesystem::path records = DeviationFile(root);

        if (!records.empty())
        {
            config.records = Platform::ToUtf8(records);
        }

        config.evidence = asked;
        config.issue    = asked ? stated : EvidenceIssue();

        return ReportArguments(asked ? &stated : nullptr);
    }

    std::vector<std::string> Analysis::ReportArguments(const EvidenceIssue* issue) const
    {
        std::vector<std::string> flags;

        if (report_dir.empty())
        {
            return flags;
        }

        /* Asked for, because without it the analyser says nothing at all while
           it works and a progress bar would have to be invented here. It prints
           one line per finished unit on stderr and is off by default, so a build
           log is not filled with it. */
        flags.emplace_back("--progress");

        flags.emplace_back((issue != nullptr) ? kEvidenceFormats : kFormats);
        flags.emplace_back("--out=" + Platform::ToUtf8(report_dir));

        /* The plan the reader chose, named the way the analyser resolves it.
           Absent when they chose none, and that absence is meaningful: with no
           flag the analyser auto-loads the project's own plan, which is exactly
           what a project that committed one wants. */
        if (!plan.empty())
        {
            flags.emplace_back("--profile=" + plan);
        }

        /* The project's own deviation records, when it has any. Only when the
           file is there: the analyser refuses a run whose deviations file it
           cannot read, and pointing it at one nobody has written yet would turn
           "this project has recorded nothing" into a usage error. */
        const std::filesystem::path records = DeviationFile(project_root);

        if (!records.empty())
        {
            flags.emplace_back("--deviations=" + Platform::ToUtf8(records));
        }

        append_issue(issue, flags);

        return flags;
    }

    void Analysis::Empty() const
    {
        if (report_dir.empty())
        {
            return;
        }

        std::error_code error;

        std::filesystem::remove(report_dir / Report::kSarifName, error);
        std::filesystem::remove(report_dir / Report::kMetricsName, error);

        /* Only when this run asks for them. A plain re-analysis leaves a
           document the reader produced earlier where it is; it is the evidence
           run whose answer is read off the file's existence. */
        if (asked)
        {
            std::filesystem::remove(report_dir / kEvidencePdfName, error);
            std::filesystem::remove(report_dir / kEvidenceJsonName, error);
        }
    }

    bool Analysis::ClearEvidence(std::filesystem::path& survivor) const
    {
        survivor.clear();

        if (report_dir.empty())
        {
            return true;
        }

        std::filesystem::path        file;
        std::filesystem::file_status status;
        std::error_code              error;

        for (const char* name : { kEvidencePdfName, kEvidenceJsonName })
        {
            file = report_dir / name;

            std::filesystem::remove(file, error);

            /* Asked again rather than read off `remove`'s error: what matters is
               whether the file is there. Only "not found" says it is gone --
               `status` sets the error for that answer too -- and a status that
               cannot be read at all is counted as a file that may be there, since
               the run would otherwise rest on a guess. */
            status = std::filesystem::status(file, error);

            if (status.type() != std::filesystem::file_type::not_found)
            {
                survivor = file;

                return false;
            }
        }

        return true;
    }

    std::filesystem::path Analysis::DeviationFile(const std::filesystem::path& root)
    {
        if (root.empty())
        {
            return std::filesystem::path();
        }

        const std::filesystem::path file = Deviations::FileIn(root);

        std::error_code error;

        if (!std::filesystem::exists(file, error))
        {
            return std::filesystem::path();
        }

        return file;
    }

    std::string Analysis::DeviationFlag(const std::filesystem::path& root)
    {
        const std::filesystem::path file = DeviationFile(root);

        if (file.empty())
        {
            return std::string();
        }

        return "--deviations=" + Platform::ToUtf8(file);
    }

    void Analysis::Run(const Analyser& analyser, const std::vector<std::string>& arguments,
                       bool fresh)
    {
        if (fresh)
        {
            output.clear();
            pending.clear();
            current_unit.clear();

            units_done  = 0U;
            units_total = 0U;

            command_line.clear();
            stage = Stage::Single;
            derived.clear();

            first_arguments = arguments;
        }

        problem.clear();
        unusual.clear();
        tool = analyser;
        code = -1;

        if (!command_line.empty())
        {
            /* Both commands, one under the other. A reader who copies this gets
               the whole of what was done rather than half of it. */
            command_line += "\n";
        }

        command_line += Process::CommandLineText(analyser.path, arguments);

        if (analyser.origin == AnalyserOrigin::Missing)
        {
            state = RunState::Failed;
            problem =
                "envy-ast.exe was not found beside this window, so there is nothing to run. "
                "This interface analyses nothing itself.";

            return;
        }

        /* Started **in the project**, not wherever this window was launched
           from. The analyser auto-loads `./envy-ast-profile.json` and
           `./.envy-ast/config.json`, and a child inheriting the viewer's own
           directory finds neither — so a project that committed a plan was
           judged without it while the window said otherwise, and the command
           this window prints for a pipeline, which does run from the project,
           could return a different verdict from the run above it. */
        if (!process.Start(analyser.path, arguments, project_root, problem))
        {
            state = RunState::Failed;

            return;
        }

        state = RunState::Running;
    }

    void Analysis::StartRawSources(const Analyser&              analyser,
                                   const std::filesystem::path& folder,
                                   const RawSourceOptions&      options)
    {
        /* A fresh start is never an evidence run: that is asked for from the
           project page, of the run already on it. */
        asked  = false;
        stated = EvidenceIssue();

        config         = Configuration();
        config.input   = Input::RawSources;
        config.subject = folder;
        config.stated  = options;

        std::vector<std::string> arguments;

        arguments.emplace_back("analyse");
        arguments.emplace_back(Platform::ToUtf8(folder));
        arguments.emplace_back("--recursive");

        /* One --std per language. Either may be absent, which tells the analyser
           to leave that language at the compiler default — and it says so on
           stderr, which is text this screen shows rather than swallows. */
        if (!options.std_c.empty())
        {
            arguments.emplace_back("--std=" + options.std_c);
        }

        if (!options.std_cxx.empty())
        {
            arguments.emplace_back("--std=" + options.std_cxx);
        }

        if (!options.target.empty())
        {
            arguments.emplace_back("--target=" + options.target);
        }

        for (const std::string& directory : options.includes)
        {
            arguments.emplace_back("--include=" + directory);
        }

        for (const std::string& macro : options.defines)
        {
            arguments.emplace_back("--define=" + macro);
        }

        for (const std::string& flag : ReportFlags(folder))
        {
            arguments.push_back(flag);
        }

        Run(analyser, arguments);
    }

    void Analysis::StartDatabase(const Analyser&              analyser,
                                 const std::filesystem::path& database,
                                 const std::filesystem::path& root)
    {
        asked  = false;
        stated = EvidenceIssue();

        config          = Configuration();
        config.input    = Input::Database;
        config.subject  = database;
        config.database = database;

        /* Never an empty root: the child is started in it, and an empty one is
           this window's own working directory — where no project's plan, config
           or records are. */
        const std::filesystem::path home = root.empty() ? database.parent_path() : root;

        std::vector<std::string> arguments;

        arguments.emplace_back("analyse");

        /* Named relative to the root the child is started in, which is how the
           command reads to a person and how the pipeline command beside it on the
           settings page names it. `Document::Relative` rather than a filesystem
           question, for the reason it gives: lexical on both sides, `..` allowed,
           and the whole path only where no relative form exists — another drive,
           where the whole path is the only spelling that still means the file. */
        arguments.emplace_back(
            "--compile-db=" +
            Document::Relative(Platform::ToUtf8(home), Platform::ToUtf8(database)));

        for (const std::string& flag : ReportFlags(home))
        {
            arguments.push_back(flag);
        }

        Run(analyser, arguments);
    }

    void Analysis::StartProject(const Analyser& analyser, const std::filesystem::path& project)
    {
        asked  = false;
        stated = EvidenceIssue();

        ImportProject(analyser, project);
    }

    void Analysis::ImportProject(const Analyser& analyser, const std::filesystem::path& project)
    {
        output.clear();
        command_line.clear();

        /* Which of the two it is, read off the name. The importer takes either
           and this class is handed only a path — and the two are not the same
           thing to say out loud, a solution being a set of projects. */
        std::string extension = Platform::ToUtf8(project.extension());

        for (char& letter : extension)
        {
            letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
        }

        config         = Configuration();
        config.input   = (extension == ".sln") ? Input::Solution : Input::VcxProject;
        config.subject = project;

        /* Recorded before the import rather than left to the analysis that
           follows it: an import that fails is the whole run, and an evidence run
           whose import failed must still be told it produced no document. */
        config.evidence = asked;
        config.issue    = asked ? stated : EvidenceIssue();

        std::vector<std::string> arguments;

        arguments.emplace_back("import");
        arguments.emplace_back(Platform::ToUtf8(project));

        /* Kept even though this command is run with `fresh` false: Repeat()
           replays the run's *first* command, and without this it had none to
           replay — so Re-analyse on a solution did nothing at all, silently,
           and left the reader on the intake screen with the project page
           unreachable. */
        first_arguments = arguments;

        /* Into the project's own `.envy-ast/ui/`, never beside the project file:
           a compile_commands.json already sitting there is somebody else's,
           written by their tools, and overwriting it would change a build this
           window was only asked to look at. */
        project_root = project.parent_path();
        config.root  = project_root;

        const std::filesystem::path where = WorkDir(project_root);

        if (where.empty())
        {
            state   = RunState::Failed;
            problem = "No directory could be made for the derived compilation database.";

            return;
        }

        derived         = where / "compile_commands.json";
        config.database = derived;

        /* This run's report directory, settled here rather than left to the
           `ReportFlags` that `FollowImport` calls: an import that fails never
           reaches that call, and a `report_dir` still naming the *previous*
           run's project opens the page on that run's findings under this run's
           settings. Emptied for the reason ReportFlags empties it. */
        report_dir = where;

        Empty();

        std::error_code error;
        std::filesystem::remove(derived, error);

        arguments.emplace_back("--out=" + Platform::ToUtf8(derived));

        Run(analyser, arguments, false);

        if (state == RunState::Running)
        {
            stage = Stage::Importing;
        }
    }

    bool Analysis::FollowImport()
    {
        std::error_code error;

        if (!std::filesystem::exists(derived, error))
        {
            /* The importer said it succeeded and wrote nothing. Report that as
               it stands rather than analysing a database that is not there. */
            output += "\nenvy-ast import reported success but wrote no database at ";
            output += Platform::ToUtf8(derived);
            output += ".\n";

            return false;
        }

        std::vector<std::string> arguments;

        arguments.emplace_back("analyse");
        arguments.emplace_back("--compile-db=" + Platform::ToUtf8(derived));

        for (const std::string& flag : ReportFlags(project_root))
        {
            arguments.push_back(flag);
        }

        output += "\n";

        Run(tool, arguments, false);

        return state == RunState::Running;
    }

    void Analysis::Repeat(const Analyser& analyser)
    {
        asked  = false;
        stated = EvidenceIssue();

        Again(analyser);
    }

    void Analysis::StartEvidence(const Analyser& analyser, const EvidenceIssue& issue)
    {
        asked  = true;
        stated = issue;

        Again(analyser);
    }

    std::vector<std::string> Analysis::Replay(const EvidenceIssue* issue) const
    {
        std::vector<std::string> again = first_arguments;

        /* The command is repeated, but not its list of deviation records. A
           reviewer's reason for pressing Re-analyse is very often that they have
           just written one, and replaying the flags verbatim would run the
           analyser against the set that existed before they did — reporting the
           finding they had just deviated from, with no way to tell why. The plan
           is rebuilt for the same reason: the reader may have changed it since.
           The formats and the evidence flags are rebuilt because this run may
           ask for a different set of them than the last one did. */
        again.erase(std::remove_if(again.begin(), again.end(), restated), again.end());

        if (!report_dir.empty())
        {
            again.emplace_back((issue != nullptr) ? kEvidenceFormats : kFormats);
        }

        if (!plan.empty())
        {
            again.push_back("--profile=" + plan);
        }

        const std::filesystem::path records = DeviationFile(project_root);

        if (!records.empty())
        {
            again.push_back("--deviations=" + Platform::ToUtf8(records));
        }

        append_issue(issue, again);

        return again;
    }

    std::string Analysis::EvidenceCommand(const EvidenceIssue& issue) const
    {
        if (first_arguments.empty())
        {
            return std::string();
        }

        if (first_arguments.front() != "import")
        {
            return Process::CommandLineText(tool.path, Replay(&issue));
        }

        /* A project is imported again first, into the directory ImportProject
           settles -- the report directory, which it is always the same as. */
        const std::filesystem::path database = report_dir / "compile_commands.json";

        std::vector<std::string> importing;
        std::vector<std::string> analysing;

        importing.emplace_back("import");
        importing.emplace_back(Platform::ToUtf8(config.subject));
        importing.emplace_back("--out=" + Platform::ToUtf8(database));

        analysing.emplace_back("analyse");
        analysing.emplace_back("--compile-db=" + Platform::ToUtf8(database));

        for (const std::string& flag : ReportArguments(&issue))
        {
            analysing.push_back(flag);
        }

        return Process::CommandLineText(tool.path, importing) + "\n" +
               Process::CommandLineText(tool.path, analysing);
    }

    void Analysis::Again(const Analyser& analyser)
    {
        if (first_arguments.empty() || (state == RunState::Running))
        {
            return;
        }

        const bool importing = (first_arguments.front() == "import");

        /* An importing run is **restarted, not replayed**, and the replay was
           wrong in three ways at once: `first_arguments` was taken before
           `--out=` was appended to it, so the repeat ran a bare
           `envy-ast import <project>` — which writes `compile_commands.json`
           beside the project file, over whatever the reader's own tools had put
           there; `Run(fresh)` clears `derived`, which is the path
           `FollowImport` tests, so the analysis half never started; and the
           window then reported a finished run that had analysed nothing.
           StartProject rebuilds all three, and takes the plan and the records
           again on its way through `FollowImport`, which is what Repeat is
           for. */
        if (importing)
        {
            /* Copied first, and that is not a style choice. StartProject takes
               its path by reference and resets `config` on its way through, so
               handing it `config.subject` hands it a reference to the member it
               is about to empty — and the child is then started with `import`
               and no project at all. Measured: the repeat failed with the
               analyser's own usage error while the first run had been fine. */
            const std::filesystem::path subject = config.subject;

            /* ImportProject, not StartProject: the public one forgets whether the
               evidence was asked for, which is right for a project dropped anew
               and wrong for this. */
            ImportProject(analyser, subject);

            return;
        }

        const std::vector<std::string> again = Replay(asked ? &stated : nullptr);

        /* The configuration follows the flags, for the reason it is recorded at
           all: the settings page describes the run on screen, and after a repeat
           the run on screen is this one. An importing repeat rebuilds neither
           here — FollowImport's ReportFlags does it, and records it there. */
        config.plan.clear();
        config.records.clear();

        if (!plan.empty())
        {
            config.plan = plan;
        }

        const std::filesystem::path records = DeviationFile(project_root);

        if (!records.empty())
        {
            config.records = Platform::ToUtf8(records);
        }

        config.evidence = asked;
        config.issue    = asked ? stated : EvidenceIssue();

        /* The previous run's report goes before the new one starts, for the
           reason ReportFlags gives: a run that writes no SARIF would otherwise
           leave the last one in place, and the page would open on it looking
           entirely current. Again() replays the flags rather than rebuilding
           them through ReportFlags, so it has to do this itself. */
        Empty();

        Run(analyser, again);
    }

    void Analysis::Cancel()
    {
        if (state != RunState::Running)
        {
            return;
        }

        process.Stop();
        Pump();

        state = RunState::Finished;
        code  = process.ExitCode();
    }

    void Analysis::Absorb(const std::string& text)
    {
        pending += text;

        size_t begin = 0U;
        size_t end   = pending.find('\n');

        std::string line;

        while (end != std::string::npos)
        {
            line = pending.substr(begin, end - begin + 1U);

            if (line.rfind("progress: ", 0U) == 0U)
            {
                ReadProgress(line);
            }
            else
            {
                output += line;
            }

            begin = end + 1U;
            end   = pending.find('\n', begin);
        }

        pending.erase(0U, begin);
    }

    void Analysis::ReadProgress(const std::string& line)
    {
        /* "progress: 21/33 C:/.../lparser.c" — read, never computed. Both figures
           are the analyser's; this only finds them. Read by hand rather than with
           a scan function, which on this toolchain is deprecated and which would
           answer partially on a line it half understood. A line this cannot read
           is dropped rather than guessed at, and the bar simply does not move: a
           progress figure invented here would be a claim about work this window
           did not do. */
        static const std::string kPrefix = "progress: ";

        size_t at = kPrefix.size();

        uint64_t done   = 0U;
        uint64_t total  = 0U;
        size_t   digits = 0U;

        while ((at < line.size()) && (line[at] >= '0') && (line[at] <= '9'))
        {
            done = (done * 10U) + static_cast<uint64_t>(line[at] - '0');

            ++at;
            ++digits;
        }

        if ((digits == 0U) || (at >= line.size()) || (line[at] != '/'))
        {
            return;
        }

        ++at;
        digits = 0U;

        while ((at < line.size()) && (line[at] >= '0') && (line[at] <= '9'))
        {
            total = (total * 10U) + static_cast<uint64_t>(line[at] - '0');

            ++at;
            ++digits;
        }

        if ((digits == 0U) || (total == 0U))
        {
            return;
        }

        units_done  = static_cast<uint32_t>(done);
        units_total = static_cast<uint32_t>(total);

        while ((at < line.size()) && (line[at] == ' '))
        {
            ++at;
        }

        current_unit.assign(line, at, std::string::npos);

        while (!current_unit.empty() &&
               ((current_unit.back() == '\n') || (current_unit.back() == '\r')))
        {
            current_unit.pop_back();
        }
    }

    void Analysis::Pump()
    {
        if (state != RunState::Running)
        {
            return;
        }

        Absorb(process.TakeOutput());

        if (!process.Running())
        {
            /* Once more after it stopped: the reader thread appends what was in
               the pipe before it saw the end, and skipping this drops the summary
               — which is the one part of the output anybody reads. */
            Absorb(process.TakeOutput());

            /* Whatever never ended in a newline. A line the analyser was still
               writing when it exited is still something it said. */
            output += pending;

            pending.clear();

            code = process.ExitCode();

            /* An import that succeeded is half a run: the database it wrote is
               what the second command reads. An import that failed is the whole
               answer, and its exit code is the run's. */
            if ((stage == Stage::Importing) && (code == 0))
            {
                stage = Stage::Single;

                if (FollowImport())
                {
                    return;
                }
            }

            state = RunState::Finished;

            WriteLog();

            if ((code != 0) && (code != 1) && (code != 2) && (code != 3) && (code != 5))
            {
                /* Naming it matters. The set is the product's contract, and a
                   code outside it means the analyser did not return at all --
                   an LLVM fatal error exits 127, for one, and a reader who is
                   told only that it was "unrecognised" has nothing to report. */
                unusual = "The analyser did not return one of its own exit codes; it exited " +
                          std::to_string(static_cast<int>(code)) +
                          ". Its output above is the whole of what it said.";
            }
        }
    }

    bool Analysis::Broken() const
    {
        return (code != 0) && (code != 1);
    }

    void Analysis::WriteLog()
    {
        if (report_dir.empty() || output.empty())
        {
            return;
        }

        std::ofstream log(report_dir / "last-run.log", std::ios::binary | std::ios::trunc);

        if (log.is_open())
        {
            log << command_line << "\n\n" << output;
        }
    }

    std::string Analysis::Tail(size_t lines) const
    {
        if (output.empty() || (lines == 0U))
        {
            return std::string();
        }

        size_t at    = output.size();
        size_t found = 0U;

        while ((at > 0U) && (found < lines))
        {
            const size_t line = output.find_last_of('\n', at - 1U);

            if (line == std::string::npos)
            {
                return output;
            }

            at = line;
            ++found;
        }

        return output.substr(at + 1U);
    }

    const char* Analysis::Verdict() const
    {
        if (state == RunState::Failed)
        {
            return "The analyser could not be started.";
        }

        if (state != RunState::Finished)
        {
            return "Running.";
        }

        switch (code)
        {
        case 0:
            return "Analysis ran, and the run satisfies the plan.";

        case 1:
            /* Not a failure, and not drawn as one. This is the compliance
               verdict: findings that must be fixed or covered by an approved
               deviation. Every one of this project's own reference builds
               exits 1. */
            return "Analysis ran. The run does not satisfy the plan: findings must be fixed "
                   "or covered by an approved deviation.";

        case 2:
            return "Usage error: the analyser refused these flags.";

        case 3:
            return "The analyser could not complete the run.";

        default:
            break;
        }

        return unusual.empty() ? "The analyser exited with an unrecognised code."
                               : unusual.c_str();
    }
} // namespace envy_ast::ui
