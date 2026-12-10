/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Welcome.hpp
* Description: The project intake screen — the first thing anybody sees.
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

#pragma once

#include <Analysis.hpp>
#include <Evidence.hpp>
#include <Standard.hpp>
#include <Options.hpp>
#include <Platform.hpp>
#include <Project.hpp>
#include <Survey.hpp>
#include <Window.hpp>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /** @brief Why a database run's project root is the directory it is. */
    enum class RootReason
    {
        None,       ///< Not a database run: the root is not this screen's question.
        Waiting,    ///< The analyser has not said where the sources are yet.
        Configured, ///< The database's directory already holds the project's own files.
        Sources,    ///< The sources' deepest common directory, as the analyser reported it.
        Enclosing,  ///< A directory above the sources already holds the project's own files.
        Checkout,   ///< The nearest version-control root above the sources.
        Meeting,    ///< The deepest directory holding both the sources and the database.
        NoCommon,   ///< The sources share no directory, so the database's is used.
        Unread,     ///< The analyser could not read the database, so its directory is used.
        Chosen      ///< The reader picked it, for this database, this session.
    };

    /** @brief The root a database run would be started in, and why. */
    struct RootOffer
    {
        std::filesystem::path path;                      ///< Empty while Waiting or None.
        RootReason            reason = RootReason::None; ///< Why it is this directory.
        std::string           holds; ///< Configured, Enclosing, Checkout: what decided it.
    };

    /*
     *   The intake screen. Holds what was dropped and nothing else: it is the
     *   caption's business to know which screen is up, and the CLI's business to
     *   know what any of it means.
     */
    class Welcome
    {
    public: // Construction
        Welcome();

    public: // Frame
        /**
         * @brief Attach the host window (fonts and the folder dialog's parent).
         * @param host The window drawing this screen.
         */
        void AttachWindow(Window* host);

        /**
         * @brief Draw the screen into the current content region.
         * @param dt   Seconds since the previous frame.
         * @param dark Whether the dark theme is active.
         */
        void Draw(float dt, bool dark);

        /**
         * @brief Draw this screen's modal dialogs.
         *
         * Separate from Draw, and called after the content pane has closed: a
         * modal opened inside a scrolling child inherits its clip rectangle and
         * its scroll, which is how a dialog ends up half drawn and unable to be
         * reached. It belongs at the top level, where nothing is clipping it.
         *
         * @param dark Whether the dark theme is active.
         */
        void DrawModal(bool dark);

    public: // Intake
        /**
         * @brief Take paths dropped on the window.
         *
         * More than one may arrive at once — the shell hands over everything
         * that was selected. The first is taken and the reader is told so,
         * rather than the rest being discarded in silence.
         *
         * @param paths The dropped paths, as UTF-8.
         */
        void Dropped(const std::vector<std::string>& paths);

        /**
         * @brief Open one path, from a drop, the dialog or the command line.
         * @param utf8_path The path, as UTF-8.
         */
        void Open(const std::string& utf8_path, bool analyse = false);

    public: // What the shell needs to route on
        /** @brief The run in flight, or the one that has just finished. */
        const Analysis& CurrentAnalysis() const
        {
            return analysis;
        }

        /** @brief What was dropped, classified. */
        const Intake& CurrentIntake() const
        {
            return intake;
        }

        /**
         * @brief Open the standard-and-plan window.
         *
         * Public because the project page asks for it too: that window is
         * reachable from both screens, and the chooser lives here
         * with the run whose command line it decides.
         */
        void OpenJudgement();

        /** @brief Run the last command again, exactly as it was run. */
        void Rerun();

        /**
         * @brief Open the dialog that asks for the evidence report.
         *
         * Public for the reason OpenJudgement() is: the project page asks for
         * it, and the dialog lives here with the run whose command line it
         * decides.
         */
        void OpenEvidence();

        /**
         * @brief Whether an evidence run was started this frame.
         *
         * Consumed by the caller, which shows the intake screen while it runs —
         * where a run in flight reports itself — exactly as for a re-analysis.
         *
         * @return true once per run started.
         */
        bool TakeEvidenceStarted();

        /**
         * @brief Say what the evidence run that just ended produced.
         *
         * Called by the shell once the run has finished and the page has been
         * reloaded from it, so that the document opens over its own figures.
         */
        void EvidenceFinished();

    public: // The project root of a database run
        /**
         * @brief The compilation database a run from this intake would read.
         * @return The dropped database, the first one the folder sweep found, or
         *         empty when this intake is not a database run.
         */
        std::filesystem::path Database() const;

        /**
         * @brief The directory a database run would be started in, and why.
         *
         * Decided by
         * **filename tests only** — this window reads no database — in this
         * order, where "the sources" is their deepest common directory, which
         * only the analyser can work out and which `envy-ast describe` reports:
         *   1. a project's own file — `envy-ast-profile.json`,
         *      `envy-ast-deviations.json` or `.envy-ast/config.json` — in the
         *      database's directory, then in the sources and the directories
         *      above them, looked for no higher than where the sources meet the
         *      database's directory (or the dropped folder) and never at a
         *      drive's root: a configured project keeps its home;
         *   2. the checkout — the nearest directory from the sources upward
         *      holding `.git` (a directory, or the file a worktree or submodule
         *      writes), `.hg` or `.svn`, looked for no higher than where the
         *      sources meet the database's directory and never at a drive's root;
         *   3. that meeting point itself, unless it is a drive's root — which is
         *      what puts `repo/` ahead of `repo/src/` for a database at
         *      `repo/` or `repo/build/` when nothing is under version control;
         *   4. the sources;
         *   5. the database's own directory, saying why.
         * A root the reader chose for this database wins over all of them, for
         * the rest of the session. There is no store across launches to keep it
         * in, and none is invented for it.
         *
         * @return The offer; `reason` is Waiting while the analyser has not said.
         */
        RootOffer OfferedRoot() const;

    private: // The project root of a database run
        /**
         * @brief The root rules 1 to 3 give, before any choice the reader made.
         * @return The offer; see OfferedRoot().
         */
        RootOffer DefaultRoot() const;

        /**
         * @brief Which of the project's own files a directory already holds.
         * @param directory Where to look; a file test and nothing more.
         * @return `envy-ast-profile.json`, `envy-ast-deviations.json` or
         *         `.envy-ast/config.json`, the first found, or empty.
         */
        static std::string MarkIn(const std::filesystem::path& directory);

        /**
         * @brief Whether a directory is the root of a version-controlled checkout.
         * @param directory Where to look; a file test and nothing more.
         * @return `.git` (a directory or a file), `.hg` or `.svn`, the first
         *         found, or empty.
         */
        static std::string CheckoutIn(const std::filesystem::path& directory);

        /**
         * @brief Where the standard-and-plan window looks for the project's own plan.
         *
         * The root the run would be started in, because that is where the
         * analyser looks for it; while that still waits on the analyser, the
         * database's directory, and for anything that is not a database run the
         * dropped path.
         *
         * @return The directory.
         */
        std::filesystem::path PlanRoot() const;

    private: // Sections
        /**
         * @brief The dashed area a folder is dropped onto, and the Browse button.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawDropZone(bool dark, float width);

        /**
         * @brief What the dropped path turned out to be.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawIntake(bool dark, float width);

        /**
         * @brief One list of candidates found by the folder sweep.
         * @param dark  Whether the dark theme is active.
         * @param label What the list is, e.g. "compilation database".
         * @param found The candidates.
         */
        void DrawCandidates(bool dark, const char* label, const std::vector<Candidate>& found);

        /**
         * @brief The standard and the plan this project will be judged against.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawJudgedAgainst(bool dark, float width);

        /**
         * @brief The project root a database run will be started in, and the
         *        control that changes it.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawRoot(bool dark, float width);

        /**
         * @brief One line when the path taken in, or the root a database run is
         *        offered, holds a space or a character outside ASCII.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawPathNotice(bool dark, float width);

        /**
         * @brief Start the database run, from the root on offer, if one is decided.
         * @return true when it started or nothing was waiting; false while the
         *         root still waits on the analyser.
         */
        bool StartDatabaseRun();

        /**
         * @brief The buttons that start an analysis.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawActions(bool dark, float width);

        /**
         * @brief The command line that was run, its output, and the verdict.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawRun(bool dark, float width);

        /**
         * @brief How far the run has got, as the analyser reports it.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawProgress(bool dark, float width);

        /**
         * @brief The line saying where the analyser is, or that it is missing.
         * @param dark  Whether the dark theme is active.
         * @param width Width of the column the screen is drawn in.
         */
        void DrawAnalyser(bool dark, float width);

    private:                          // State
        Window*     window = nullptr; ///< Host window; null until attached.
        Intake      intake;           ///< What was dropped, classified.
        std::string notice;           ///< A remark about the drop itself, may be empty.
        Analyser    analyser;         ///< Where envy-ast.exe is, resolved once.
        float       flash = 0.0f;     ///< Seconds left of the post-drop highlight.

        Options  options;  ///< The raw-source flags dialog.
        Standard judged;   ///< The standard-and-plan window, when it is up.
        Analysis analysis; ///< The run, if one has been started.
        Evidence evidence; ///< The evidence report's two dialogs.

        bool evidence_started = false; ///< An evidence run began this frame.

        /*
         *   What the analyser says the dropped path is, asked as soon as it is
         *   dropped and answered before any run.
         *
         *   Not worked out here: how many translation units a project holds, and
         *   which languages they are written in, are the analyser's answers. A
         *   screen that counted them itself would be making the first analysis
         *   decision in the wrong process, and a wrong file list does not shrink
         *   the whole-program rules, it inverts them.
         */
        Survey survey;

        /* The root the reader chose, per database, for as long as this window is
           open. Keyed by the database rather than held as one value, so that going
           back to a project already set up in this session finds its root again,
           and a second project does not inherit the first one's. */
        std::map<std::filesystem::path, std::filesystem::path> chosen_roots;

        /* `--run` on a database whose root is not decided yet: the run waits for
           the analyser's answer rather than starting from a root it would then
           contradict. */
        bool run_waiting = false;

        /* The directory the standard-and-plan window last read the project's own
           plan from. The root a database run is offered can change while that
           window is up — the analyser answers, or the reader picks another — and
           a window listing the plan beside a directory the run will not be
           started in would offer a plan the analyser never loads. */
        std::filesystem::path judged_root;

        /* The height the window needs to show the whole column, in the
           interface's units, measured by Draw and asked for by DrawModal; and
           whether Draw ran this frame, since on the project page it does not. */
        float intake_need = 0.0f;
        bool  drawn       = false;

        /* Whether one of the buttons that start an analysis has been pressed for
           this source. Until one is, the first of them beckons. */
        bool acted = false;
    };
} // namespace envy_ast::ui
