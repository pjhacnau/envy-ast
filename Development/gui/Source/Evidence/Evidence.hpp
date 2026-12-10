/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Evidence.hpp
* Description: Asking the analyser for the compliance evidence, and handing the
*              document it wrote to the system's own viewer.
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

#pragma once

#include <Analysis.hpp>
#include <Palette.hpp>
#include <Window.hpp>

#include <cstdint>
#include <filesystem>
#include <string>

namespace envy_ast::ui
{
    /*
     *   The evidence report's two dialogs.
     *
     *   Owned by the intake screen, beside the run whose command line it
     *   decides — the precedent the standard-and-plan window set — and asked
     *   for from the project page, where the reader is when they want it.
     */
    class Evidence
    {
    public: // Asking
        /**
         * @brief Open the dialog that asks for the date, the issue, the project's
         *        name and the revision.
         *
         * The four fields start empty every time.
         *
         * @param run What the run on screen was told, for what the dialog says
         *            about how it was taken in.
         */
        void Ask(const Configuration& run);

        /**
         * @brief Draw that dialog, when it is open.
         * @param dark   Whether the dark theme is active.
         * @param window Host window, for the fixed-width face; may be null.
         * @param run    The run to repeat, for the command it will be and the
         *               plan it will be judged against.
         * @param issue  Set to what the reader stated when they pressed Produce.
         * @return true on the frame the reader asked for the run.
         */
        bool DrawAsk(bool dark, Window* window, const Analysis& run, EvidenceIssue& issue);

    public: // Answering
        /**
         * @brief Say what an evidence run produced, and open the document if it did.
         *
         * Called once, when the run has finished or failed to start. The page
         * has already been reloaded from what the run wrote by then, so the
         * document opens over figures that are its own.
         *
         * @param run The run.
         */
        void Finished(const Analysis& run);

        /**
         * @brief Say that no run was started, because the last document is still there.
         *
         * Called instead of starting the run when `Analysis::ClearEvidence`
         * answers no. Nothing of the run on screen has been touched by then.
         *
         * @param survivor The evidence file that could not be deleted.
         */
        void Refused(const std::filesystem::path& survivor);

        /**
         * @brief Draw that answer, while it is up.
         * @param dark   Whether the dark theme is active.
         * @param window Host window, for the fixed-width face; may be null.
         */
        void DrawOutcome(bool dark, Window* window);

    private: // Checking what was typed
        /**
         * @brief Whether an issue number is one the analyser would take.
         *
         * Empty is allowed and means *not stated*. Otherwise the analyser's own
         * reading: digits only, no leading zero, at most nine of them. Checked
         * here only so that a typing slip is caught before the run rather than
         * as a refused command; the analyser remains the one that decides.
         *
         * @param text What was typed.
         * @return true when it may be passed.
         */
        static bool IssueNumber(const std::string& text);

        /**
         * @brief Open the document, and say how that went.
         * @return true when the system took it.
         */
        bool OpenDocument();

        /**
         * @brief Hand a file or a folder to the system, and say how that went.
         * @param path   What to open.
         * @param what   What it is, for the sentence if it fails.
         * @return true when the system took it.
         */
        bool OpenPath(const std::filesystem::path& path, const char* what);

        /**
         * @brief Read what the evidence document says about itself.
         *
         * Its identity, whether the run completed, the verdict and how many
         * deviation records it read — each a field the analyser wrote, read
         * and never worked out here. Anything that cannot be read is left out
         * of the answer rather than guessed at.
         *
         * @param file The evidence JSON.
         */
        void ReadSummary(const std::filesystem::path& file);

        /**
         * @brief A file as the answer names it: relative to the project.
         * @param path The file.
         * @return The relative spelling, or the whole path where the file is
         *         not under the project.
         */
        std::string Near(const std::filesystem::path& path) const;

        /**
         * @brief The answer's heading: a mark in the state's colour, and the headline.
         * @param dark   Whether the dark theme is active.
         * @param window Host window, for the faces and the scale; may be null.
         * @param wrap   Where its prose wraps.
         */
        void DrawHeading(bool dark, Window* window, float wrap);

        /**
         * @brief What the run wrote, one labelled line each.
         * @param window Host window, for the faces; may be null.
         * @param wrap   Where a value wraps.
         */
        void DrawFacts(Window* window, float wrap);

        /**
         * @brief The row of actions under the answer.
         * @param dark   Whether the dark theme is active.
         * @param window Host window, for the scale; may be null.
         */
        void DrawActions(bool dark, Window* window);

    private:                  // The question
        bool asking  = false; ///< The dialog that asks is open.
        bool imports = false; ///< The run was taken in as a .sln or .vcxproj.

        std::string   subject;       ///< What was taken in, by its file name.
        EvidenceIssue typed;         ///< What the reader has typed so far.
        EvidenceIssue previewed;     ///< What `command` was built from.
        std::string   command;       ///< The command it will run, verbatim.
        bool          built = false; ///< Whether `command` has been built at all.

    private:                  // The answer
        bool showing = false; ///< The dialog that answers is open.
        bool exists  = false; ///< A document was written.

        Accent      accent = Accent::Idle; ///< How the headline is coloured.
        std::string headline;              ///< What happened, in a few words.
        std::string detail;                ///< What it means, and what the reader can do.
        std::string opened;                ///< Whether the viewer took it, said.
        bool        opened_bad = false;    ///< Whether that was a refusal.

        std::string           root;     ///< The project root, as UTF-8, for naming files.
        std::filesystem::path document; ///< Where the PDF is, when it is.
        std::filesystem::path data;     ///< Where its JSON twin is, when it is.
        std::filesystem::path log;      ///< Where the analyser's own words are.
        std::filesystem::path blocking; ///< The earlier document nobody could delete.

        EvidenceIssue issued;               ///< What the run was told to state.
        bool          summary_read = false; ///< Whether the evidence JSON was read.
        std::string   document_id;          ///< The identity the document carries.
        bool          complete  = false;    ///< Whether it says the run completed.
        bool          satisfies = false;    ///< Whether it says the plan is satisfied.
        uint32_t      records   = 0U;       ///< Deviation records the run read.
        uint32_t      approved  = 0U;       ///< Of those, how many are approved.
        uint32_t      proposed  = 0U;       ///< And how many are proposals.
    };
} // namespace envy_ast::ui
