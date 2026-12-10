/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Analysis.hpp
* Description: One run of envy-ast.exe, and what it said.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <Options.hpp>
#include <Platform.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /** @brief Where a run has got to. */
    enum class RunState
    {
        Idle,     ///< Nothing has been started.
        Running,  ///< The analyser is working.
        Finished, ///< It exited; ExitCode() says what it decided.
        Failed    ///< It could not be started at all.
    };

    /** @brief How the analyser was told to read the project. */
    enum class Input
    {
        None,       ///< Nothing has been started.
        RawSources, ///< A folder walked recursively, the flags stated by hand.
        Database,   ///< A compilation database, which states the flags per unit.
        Solution,   ///< A Visual Studio solution; a database was derived from it.
        VcxProject  ///< A Visual Studio project; likewise.
    };

    /*
     *   What the reader states about an issue of the evidence document.
     *
     *   Four things the analyser prints on the document and cannot know: the day
     *   it is issued, which issue it is, the project's name and which revision
     *   of the source it is about. **Every one of them is typed by the reader
     *   and none is supplied here** -- not even the date, which the analyser
     *   would take from the clock were `--report-date=` left off, and which is
     *   exactly why this window never leaves it off; nor the name, which is
     *   never read off the folder. An empty issue, name or revision is passed as
     *   no flag at all, and the document then says *not stated*, which is the
     *   truth; a value made up here would not be.
     */
    struct EvidenceIssue
    {
        std::string date;     ///< dd-mm-yyyy, local, as typed.
        std::string number;   ///< A positive whole number, as typed; may be empty.
        std::string project;  ///< The project's name, as typed; may be empty.
        std::string revision; ///< The source's revision, as typed; may be empty.
    };

    /*
     *   What one run was told to do.
     *
     *   Kept because a reader has to be able to see it, and because the command
     *   a pipeline would run is derived from it. Every field is something this
     *   process *said* on a command line, never anything the analyser concluded
     *   — which is what keeps a page built from it computing nothing of its own.
     *
     *   It is recorded **when the run starts**, and that is the whole of why it
     *   exists rather than being read off the members beside it. `Judgement()`
     *   answers what the *next* run will be judged against; a reader who changes
     *   the plan after a run and then opens the settings page would otherwise be
     *   shown a setting the run on screen never had.
     */
    struct Configuration
    {
        Input input = Input::None; ///< How the project was read.

        std::filesystem::path subject;  ///< The folder, database or project, as given.
        std::filesystem::path database; ///< The database read; derived for a project.
        std::filesystem::path root;     ///< What the run treats as the project's own.

        std::string plan;    ///< What `--profile=` named; empty when it was absent.
        std::string records; ///< What `--deviations=` named; empty when it was absent.

        RawSourceOptions stated; ///< The flags stated by hand. Input::RawSources only.

        bool          evidence = false; ///< Whether it asked for the evidence document.
        EvidenceIssue issue;            ///< What the reader stated for it, when it did.
    };

    /*
     *   One run of the analyser.
     *
     *   Pump() must be called once a frame while a run is in flight; it is what
     *   moves the child's output into this object. Nothing here blocks.
     */
    class Analysis
    {
    public: // What the evidence is called
        /** @brief The evidence document, as the analyser names it in `--out=`. */
        static constexpr const char* kEvidencePdfName = "envy-ast-evidence.pdf";

        /** @brief Its machine-readable half, written beside it. */
        static constexpr const char* kEvidenceJsonName = "envy-ast-evidence.json";

    public: // What the run is judged against
        /**
         * @brief Name the guideline re-categorization plan every later run uses.
         *
         * Empty means none is named, which is not the same as `strict`: with no
         * flag the analyser auto-loads the project's own `envy-ast-profile.json`
         * where there is one, and that is the behaviour a project committing a
         * plan expects. Naming `strict` explicitly is how a reader says *ignore
         * it*, and this window must therefore never substitute one for the
         * other.
         *
         * @param plan A shipped plan's name, a path to one, or empty.
         */
        void JudgeAgainst(const std::string& plan);

        /** @brief The plan later runs will be judged against; empty when none. */
        const std::string& Judgement() const
        {
            return plan;
        }

    public: // Starting
        /**
         * @brief Analyse a folder of raw sources, recursively.
         * @param analyser Where envy-ast.exe is.
         * @param folder   The folder to walk.
         * @param options  The flags the reader chose.
         */
        void StartRawSources(const Analyser& analyser, const std::filesystem::path& folder,
                             const RawSourceOptions& options);

        /**
         * @brief Analyse a compilation database, from a project root chosen for it.
         *
         * The root is **not** where the database sits, by design: CMake writes its database
         * into `build/`, which a clean build removes and a `.gitignore` hides, and
         * a run started there keeps its deviation records — committed evidence —
         * and this window's reports in exactly that directory. The intake screen
         * offers a root and this is started in it: the analyser resolves
         * `./envy-ast-profile.json`, `./.envy-ast/config.json` and every record's
         * anchor against the directory it is started in, so the root is where all
         * of them are read and written.
         *
         * @param analyser Where envy-ast.exe is.
         * @param database Path to compile_commands.json.
         * @param root     The project root, absolute; the database's own
         *                 directory when nothing better is known.
         */
        void StartDatabase(const Analyser& analyser, const std::filesystem::path& database,
                           const std::filesystem::path& root);

        /**
         * @brief Read a Visual Studio project or solution, then analyse it.
         *
         * Two commands, not one: `envy-ast import` derives a compilation database
         * and writes it, and `envy-ast analyse` reads it back. The CLI keeps them
         * apart deliberately — a derived file list is believed only after it has
         * been looked at, because a wrong one does not quieten the whole-program
         * rules but inverts them. The interface honours that by running both and
         * **showing the importer's own output**, warnings and all, above the
         * analysis: what could not be followed is the part worth reading.
         *
         * @param analyser Where envy-ast.exe is.
         * @param project  Path to a .sln or a .vcxproj.
         */
        void StartProject(const Analyser& analyser, const std::filesystem::path& project);

        /**
         * @brief Run the last command again, with the records as they now stand.
         *
         * The first command of the run, so that a project repeats its import as
         * well as its analysis: re-analysing a database derived from a project
         * that has since changed would report on a file list that is no longer
         * the build's. The one flag not replayed verbatim is `--deviations=`,
         * which is taken again from the project — a reviewer presses this
         * *because* they have just written one.
         *
         * @param analyser Where envy-ast.exe is.
         */
        void Repeat(const Analyser& analyser);

        /**
         * @brief Run the last command again, asking for the evidence document too.
         *
         * **A new run, not an export of the one on screen**: the document states
         * the figures of the run that wrote it, so the page is reloaded from what
         * this run writes, exactly as after Repeat(). It is Repeat() with
         * `evidence,pdf` added to the formats and the reader's three statements
         * added as flags -- the records and the plan are taken again for the
         * reason Repeat() gives, and a project repeats its import.
         *
         * @param analyser Where envy-ast.exe is.
         * @param issue    What the reader stated; nothing in it is filled in here.
         */
        void StartEvidence(const Analyser& analyser, const EvidenceIssue& issue);

        /**
         * @brief The command StartEvidence() would run, as the child would receive it.
         *
         * Quoted by `Process::CommandLineText`, the same quoter the child is
         * started with, so the line a reader is shown before the run is the line
         * that runs. Two lines for a project, whose import runs again first.
         *
         * @param issue What the reader has stated so far.
         * @return The command; empty when there is no run to repeat.
         */
        std::string EvidenceCommand(const EvidenceIssue& issue) const;

        /**
         * @brief Delete the last evidence document, and say whether it is gone.
         *
         * Asked **before** StartEvidence(), and the run is not started when it
         * answers no. The window reads the document's existence after the run as
         * the run's answer, and that is sound only if no earlier document can
         * survive into it -- which one can, on Windows, when it is open in a
         * viewer that holds the file without sharing deletion (Adobe Acrobat
         * does). The analyser cannot delete it either, so the run would exit 3
         * beside the earlier issue's document, and this window would open that
         * as the incomplete run's own. Nothing else of the run on screen is
         * touched here, so a refusal leaves the page as it was.
         *
         * @param survivor Set to the file that could not be deleted, when one could not.
         * @return true when neither evidence file is left in the report directory.
         */
        bool ClearEvidence(std::filesystem::path& survivor) const;

        /** @brief Stop a run in flight and keep whatever it had said. */
        void Cancel();

    public: // Frame
        /** @brief Move the analyser's output into this object. Once a frame. */
        void Pump();

    public: // What happened
        /** @brief Where the run has got to. */
        RunState State() const
        {
            return state;
        }

        /** @brief Everything the analyser has written so far, as UTF-8. */
        const std::string& Output() const
        {
            return output;
        }

        /** @brief The command line that was run, quoted as the child received it. */
        const std::string& CommandLine() const
        {
            return command_line;
        }

        /**
         * @brief What the run was told to do.
         *
         * Taken when it started, so it describes the run being looked at rather
         * than what the next one would be given.
         *
         * @return The configuration; `input` is Input::None before anything ran.
         */
        const Configuration& Configured() const
        {
            return config;
        }

        /**
         * @brief The directory the run treats as the project's own.
         *
         * Where a deviations file is looked for, so it is also the only place
         * one may be written: a record beside a directory the analyser is never
         * pointed at is a record no run will ever read.
         *
         * @return The directory; empty before anything has been started.
         */
        const std::filesystem::path& ProjectRoot() const
        {
            return project_root;
        }

        /**
         * @brief Where the run was told to write its reports.
         *
         * The interface reads its figures out of the files named here and never
         * out of the child's console output: stdout and stderr share one pipe,
         * so a warning can arrive in the middle of a document.
         *
         * @return The directory; empty when one could not be made.
         */
        const std::filesystem::path& ReportDir() const
        {
            return report_dir;
        }

        /**
         * @brief How many translation units the run has finished.
         *
         * The analyser's own figure, read off the `progress:` lines `--progress`
         * makes it print. **Not counted here**: this window does not know what a
         * translation unit is, and a number it worked out for itself would be
         * the first analysis decision made in the wrong process.
         *
         * @return The count; 0 before the first unit finishes.
         */
        uint32_t UnitsDone() const
        {
            return units_done;
        }

        /** @brief How many the run has in total; 0 until the analyser has said. */
        uint32_t UnitsTotal() const
        {
            return units_total;
        }

        /** @brief The unit most recently finished, as the analyser named it. */
        const std::string& CurrentUnit() const
        {
            return current_unit;
        }

        /** @brief Why the run could not start; empty unless State() is Failed. */
        const std::string& Problem() const
        {
            return problem;
        }

        /** @brief The analyser's exit code. Meaningful once State() is Finished. */
        int32_t ExitCode() const
        {
            return code;
        }

        /**
         * @brief What the exit code means, in one sentence.
         *
         * Exit 1 is NOT a failure of the tool: it is the compliance verdict, and
         * an interface that drew it in red beside "error" would be teaching its
         * reader the wrong thing about their own build.
         *
         * @return A sentence, never null.
         */
        const char* Verdict() const;

        /**
         * @brief Whether the exit code reports a broken run rather than a verdict.
         * @return true for 2, 3 and 5; false for 0 and 1.
         */
        bool Broken() const;

        /**
         * @brief The last few lines of what the analyser said.
         *
         * Shown when a run does not produce a page, and only then. The whole of
         * the output is written to `last-run.log` beside the reports: a window
         * is not a terminal, and putting tens of thousands of finding lines
         * through one text call every frame is what makes a large run crawl.
         *
         * @param lines How many lines to keep.
         * @return The tail, or an empty string when it said nothing.
         */
        std::string Tail(size_t lines) const;

    private: // Running
        /**
         * @brief The body of Repeat() and StartEvidence(), whichever mode is set.
         * @param analyser Where envy-ast.exe is.
         */
        void Again(const Analyser& analyser);

        /**
         * @brief StartProject() without forgetting whether the evidence was asked for.
         * @param analyser Where envy-ast.exe is.
         * @param project  Path to a .sln or a .vcxproj.
         */
        void ImportProject(const Analyser& analyser, const std::filesystem::path& project);

        /**
         * @brief The last run's opening command, rebuilt for another run.
         *
         * Everything the run was given verbatim except what is taken again: the
         * records, the plan, the formats and the evidence flags. Const, so that
         * the dialog can show exactly what Again() will run.
         *
         * @param issue What the reader stated, or null for a plain re-analysis.
         * @return The arguments.
         */
        std::vector<std::string> Replay(const EvidenceIssue* issue) const;

        /**
         * @brief The flags every analysis run ends with: formats, output, plan, records.
         *
         * Pure: it reads the members ReportFlags() has settled and changes none
         * of them, which is what lets a command be shown before it is run.
         *
         * @param issue What the reader stated, or null when no evidence is wanted.
         * @return The flags.
         */
        std::vector<std::string> ReportArguments(const EvidenceIssue* issue) const;

        /**
         * @brief Delete what the previous run wrote into the report directory.
         *
         * The two reports always, and the two evidence files when this run asks
         * for them. The analyser deletes stale evidence itself, early -- measured,
         * before it refuses a date that does not exist or a deviations file that
         * does not parse -- but this window reads the document's existence as the
         * run's answer, and that answer should not rest on how far another process
         * got before it stopped.
         */
        void Empty() const;

        /** @brief Which of a run's commands is in flight. */
        enum class Stage
        {
            Single,   ///< One command, which is the whole run.
            Importing ///< `import`, to be followed by `analyse` when it succeeds.
        };

        /**
         * @brief Start the analyser with an argument list already built.
         * @param analyser  Where envy-ast.exe is.
         * @param arguments The arguments.
         * @param fresh     Whether to clear what an earlier command said.
         */
        void Run(const Analyser& analyser, const std::vector<std::string>& arguments,
                 bool fresh = true);

        /**
         * @brief Start the analysis that follows a successful import.
         * @return true when it was started.
         */
        bool FollowImport();

        /**
         * @brief Where this run's files go: the project's own `.envy-ast/ui/`.
         *
         * The derived compilation database, the two reports and the log of what
         * the analyser said, all in one place beside the code they are about.
         * Falls back to a directory under the system's temporary location when
         * the project cannot be written to, which is a real case rather than a
         * theoretical one.
         *
         * @param root The project the run is about.
         * @return The directory, created if needed; empty on failure.
         */
        static std::filesystem::path WorkDir(const std::filesystem::path& root);

        /**
         * @brief Ask for the reports, and clear whatever an earlier run left.
         * @param root The project the run is about.
         * @return The flags to append; empty when no directory could be made.
         */
        std::vector<std::string> ReportFlags(const std::filesystem::path& root);

        /**
         * @brief Take what the child has said, keeping the progress out of it.
         * @param text What arrived, which may end mid-line.
         */
        void Absorb(const std::string& text);

        /**
         * @brief Read one `progress:` line the analyser printed.
         * @param line The line, newline and all.
         */
        void ReadProgress(const std::string& line);

        /**
         * @brief The project's deviation records, where the file is there.
         *
         * The path rather than the flag, because two callers want two different
         * things out of one question: one builds `--deviations=` from it and the
         * other records what the run was given. Asking the filesystem in one
         * place is what keeps those two answers the same.
         *
         * @param root The project root.
         * @return The path, or empty when no records have been written.
         */
        static std::filesystem::path DeviationFile(const std::filesystem::path& root);

        /**
         * @brief The flag naming the project's deviation records, if it has any.
         * @param root The project root.
         * @return The flag, or an empty string when no records have been written.
         */
        static std::string DeviationFlag(const std::filesystem::path& root);

        /** @brief Write everything the analyser said to `last-run.log`. */
        void WriteLog();

    private:                                // State
        Process     process;                ///< The child.
        RunState    state = RunState::Idle; ///< Where it has got to.
        std::string output;                 ///< What it has said.
        std::string command_line;           ///< What was run.
        std::string problem;                ///< Why it could not start.
        int32_t     code = -1;              ///< Its exit code.
        std::string unusual;                ///< Sentence naming an exit code outside the set.

        std::filesystem::path report_dir; ///< Where it was told to write its reports.

        Stage                 stage = Stage::Single; ///< Which command is in flight.
        std::filesystem::path project_root;          ///< What the run is about.
        std::string           plan;                  ///< The plan to judge it against.
        Configuration         config;                ///< What the run was told to do.

        /* Whether the run being started asks for the evidence, and what the
           reader stated for it. Settled by Repeat() and StartEvidence() and
           cleared by every fresh start, so a new project never inherits an
           issue somebody typed for the last one. */
        bool          asked = false; ///< The evidence is wanted.
        EvidenceIssue stated;        ///< What the reader stated for it.

        /* The progress the analyser reported, and the tail of a line that has
           not arrived whole yet. Progress lines are taken OUT of `output`: they
           are for this window, and thirty-three of them in the last lines of a
           failed run would push out the sentence that says what went wrong. */
        std::string              pending;          ///< A line still arriving.
        std::string              current_unit;     ///< The unit most recently finished.
        uint32_t                 units_done  = 0U; ///< How many are done.
        uint32_t                 units_total = 0U; ///< How many there are.
        std::vector<std::string> first_arguments;  ///< The run's opening command, for Repeat().
        Analyser                 tool;             ///< Kept, so the second command can start.
        std::filesystem::path    derived;          ///< The database `import` was told to write.
    };
} // namespace envy_ast::ui
