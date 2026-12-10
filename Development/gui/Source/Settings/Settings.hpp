/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Settings.hpp
* Description: Everything the run was configured with, and the command a
*              pipeline would use to repeat it.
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

#pragma once

#include <Analysis.hpp>
#include <Platform.hpp>
#include <Window.hpp>

#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   The settings page.
     *
     *   Holds a copy of the configuration rather than a reference to the run:
     *   the page describes the run it was opened on, and a reference would let a
     *   re-analysis rewrite the page under a reader who is still reading it.
     */
    class Settings
    {
    public: // Geometry
        /**
         * @brief How wide the navigation column is on a page of a given width.
         *
         * Static, and asked by the project page as well as by this one: the bar
         * above draws its divider at this x, and a bar and a panel that nearly
         * line up read worse than two that plainly do not.
         *
         * @param region How much room the page has across.
         * @return The width, clamped for a small window.
         */
        static float NavWidth(float region);

    public: // Frame
        /**
         * @brief Attach the host window (fonts).
         * @param host The window drawing this screen.
         */
        void AttachWindow(Window* host);

        /**
         * @brief Take a finished run.
         *
         * What it returned is deliberately not among these: the verdict is the
         * project bar's, stated once and in colour, and a page that held a copy
         * of it would be a second place for it to be wrong.
         *
         * @param configuration What it was told to do.
         * @param ran           The command line that ran, verbatim.
         */
        void Show(const Configuration& configuration, const std::string& ran);

        /** @brief Forget the run. */
        void Clear();

        /**
         * @brief Draw the page into the current cursor position.
         * @param dark   Whether the dark theme is active.
         * @param width  How wide the page is, including its navigation column.
         * @param height How tall it is.
         */
        void Draw(bool dark, float width, float height);

        /**
         * @brief Whether the reader asked for the compliance evidence report.
         *
         * Consumed by the caller. This page only asks: the dialog is the intake
         * screen's, beside the run whose command line it decides.
         *
         * @return true when it was asked for.
         */
        bool TakeEvidenceRequest();

    private: // Sections
        /**
         * @brief The page itself.
         * @param dark  Whether the dark theme is active.
         * @param width How wide the page is, the column excluded.
         * @param height How tall it is.
         */
        void DrawPage(bool dark, float width, float height);

        /**
         * @brief The table of what the run was told.
         * @param dark Whether the dark theme is active.
         * @param wrap How wide a row may run.
         */
        void DrawTable(bool dark, float wrap);

        /**
         * @brief One row of it.
         * @param dark   Whether the dark theme is active.
         * @param label  What the setting is.
         * @param values Its value, one entry a line; empty draws `absent`.
         * @param absent What to say when there is no value, drawn dimmed.
         * @param note   A sentence under it, or null.
         * @param wrap   How wide the row may run.
         */
        void DrawRow(bool dark, const char* label, const std::vector<std::string>& values,
                     const char* absent, const char* note, float wrap);

        /**
         * @brief A section heading, in the manner of the design.
         * @param text What the section is.
         * @param note A remark beside it, or null.
         * @param wrap How wide the heading's row is, for the button at its end.
         * @param id   Unique id for that button, or null for no button.
         * @return true when the copy button was pressed.
         */
        bool DrawHeading(const char* text, const char* note, float wrap, const char* id);

        /**
         * @brief A command, in a block of its own.
         * @param id   Unique control id.
         * @param text The command.
         * @param wrap How wide the block is.
         */
        void DrawCommand(const char* id, const std::string& text, float wrap);

        /**
         * @brief The evidence report: what it is, and the way to ask for it.
         * @param wrap How wide the block is.
         */
        void DrawEvidence(float wrap);

        /**
         * @brief What each exit code means.
         * @param dark Whether the dark theme is active.
         * @param wrap How wide the block is.
         */
        void DrawExitCodes(bool dark, float wrap);

        /**
         * @brief Info: what each of the two programs says about its own build.
         *
         * Two blocks, kept apart because the two executables are built
         * separately and may differ. The viewer's are the values its own build
         * generated; the analyser's are read from `envy-ast --version`
         * and never worked out here.
         *
         * @param dark Whether the dark theme is active.
         * @param wrap How wide the section is.
         */
        void DrawInfo(bool dark, float wrap);

        /**
         * @brief The title of one block of Info, and a remark beside it.
         * @param title Which program.
         * @param note  Where its facts come from.
         */
        void DrawBlockTitle(const char* title, const char* note);

        /**
         * @brief A button carrying the copy glyph and the word.
         *
         * Drawn rather than typed, for the reason the caption buttons and the
         * tree's icons are: the glyph is not in an interface font, and a font
         * that lacks one renders a replacement box.
         *
         * @param id Unique control id.
         * @return true when it was pressed.
         */
        bool DrawCopyButton(const char* id);

    private: // What to say
        /**
         * @brief A path as the page should print it: relative to the project.
         *
         * An absolute path is what the run was given and what `last-run.log`
         * records; it is not what a pipeline should carry, and it is not what a
         * reader recognises. Where the path does not lie under the project the
         * absolute one is printed, because a wrong short answer is worse than a
         * long right one.
         *
         * @param path The path.
         * @return The text, forward-slashed, as UTF-8.
         */
        std::string Where(const std::filesystem::path& path) const;

        /**
         * @brief The same, for a path the page names rather than passes on.
         *
         * A directory relative to itself is ".", which is the correct argument
         * for a step that runs from there and says nothing to a reader. This one
         * falls back to the directory's own name.
         *
         * @param path The path.
         * @return The text, as UTF-8.
         */
        std::string Named(const std::filesystem::path& path) const;

        /**
         * @brief How the input was read, as a noun phrase and a path.
         * @return The value line.
         */
        std::string InputLine() const;

        /** @brief The sentence under it. */
        const char* InputNote() const;

        /**
         * @brief The command a pipeline would run.
         *
         * Built once, when the page is given a run, because it is a statement
         * about that run and not about this frame.
         *
         * @return The command, which is two lines for a solution or a project.
         */
        std::string Pipeline() const;

        /** @brief Put text on the clipboard and say so. */
        void Copy(const std::string& text, const char* what);

    private: // The analyser's build
        /*
         *   What `envy-ast --version` says about the build it belongs to.
         *
         *   Each field is the rest of the line its prefix opens, exactly as the
         *   analyser printed it -- the format its global help states. Empty where
         *   the analyser printed no such line, which an older one does not.
         */
        struct AnalyserBuild
        {
            std::string version;  ///< "envy-ast <version>".
            std::string clang;    ///< "Clang/LLVM <version>".
            std::string built;    ///< "Built: <date>", in UTC.
            std::string commit;   ///< "Commit: <hash>[ (modified)]", or "unknown".
            std::string platform; ///< "Platform: <system> <architecture>".
            std::string compiler; ///< "Compiler: <compiler> <version>".
        };

        /**
         * @brief Ask the analyser about its build, and collect the answer.
         *
         * Called once a frame while the page is drawn. The first call starts
         * `envy-ast --version` with its two streams apart; the rest take
         * what it wrote until it has exited, and then read it once.
         */
        void PumpInfo();

        /** @brief Read the finished `--version`'s standard output into info_build. */
        void ReadInfo();

        /** @brief Stop a `--version` in flight and forget its answer, to ask again. */
        void ResetInfo();

    private:                      // State
        Window* window = nullptr; ///< Host window; null until attached.

        Configuration config;   ///< What the run was told to do.
        std::string   ran;      ///< The command line that ran, verbatim.
        std::string   pipeline; ///< The equivalent for a pipeline.

        std::string notice; ///< What just happened, said on the page.

        bool evidence = false; ///< The evidence report was asked for.

        Process       info_child;         ///< `envy-ast --version`, while it runs.
        Analyser      info_analyser;      ///< The analyser it was asked of.
        bool          info_asked = false; ///< Whether it was started.
        bool          info_done  = false; ///< Whether the answer is in.
        std::string   info_output;        ///< Its standard output, accumulated.
        std::string   info_problem;       ///< Why it could not be read; empty when it was.
        AnalyserBuild info_build;         ///< What it said.
    };
} // namespace envy_ast::ui
