/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Platform.hpp
* Description: The operating system, behind a portable interface.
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
* 09.12.2026    Iaroslav Zaikin      FontFaces: the system's
*                                    faces, named by the
*                                    platform
* ****************************************************************************
*/

#pragma once

/* Generated from the project() version and CMake's own platform detection.
   See Version.hpp.in — it is the only place any of this is written down. */
#include <Version.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /** @brief Compile-time facts, grouped where anything may read them. */
    namespace build
    {
        inline constexpr const char* app_name  = "envy-ast-ui"; ///< Executable name.
        inline constexpr const char* app_title = "envy-ast";    ///< Window caption.
        /* No subtitle naming a coding standard. The product is not one
           standard's tool, and the caption is the one place a reader would
           take a permanent claim about what it is. */
        inline constexpr const char* analyser = "envy-ast"; ///< The CLI this runs.

        inline constexpr const char* platform = ENVY_AST_UI_PLATFORM_NAME; ///< Target OS.
        inline constexpr const char* compiler = ENVY_AST_UI_COMPILER_NAME; ///< Building compiler.
        inline constexpr const char* arch     = ENVY_AST_UI_ARCH_NAME;     ///< Word size.
        inline constexpr const char* config =
            ENVY_AST_UI_BUILD_NAME; ///< Release / RelWithDebInfo.

        inline constexpr int version_major = ENVY_AST_UI_VERSION_MAJOR; ///< Major version.
        inline constexpr int version_minor = ENVY_AST_UI_VERSION_MINOR; ///< Minor version.
        inline constexpr int version_patch = ENVY_AST_UI_VERSION_PATCH; ///< Patch version.

        inline constexpr const char* version = ENVY_AST_UI_VERSION_STRING; ///< Printable "0.1.0".

        /** @brief The building compiler's version, as CMake detected it. */
        inline constexpr const char* compiler_version = ENVY_AST_UI_COMPILER_VERSION;

        /*
         *   The two facts a step of every build stamps rather than the configure:
         *   functions and not constants, because a constant here would recompile
         *   every file that includes this header each time the day or the commit
         *   changed. The platform file is the one that includes the stamp
         *   (Platform/BuildStamp.cmake), so each platform's defines these.
         */

        /**
         * @brief The day this executable was built.
         * @return The date in UTC, as YYYY-MM-DD.
         */
        const char* Date();

        /**
         * @brief The commit this executable was built from.
         * @return Its abbreviated hash, followed by " (modified)" when a tracked
         *         file differed from it; "unknown" when the build had no git or
         *         no repository.
         */
        const char* Commit();
    } // namespace build

    /*
     *   A child process, started and read while the frame loop keeps running.
     *
     *   This is how the interface obtains everything it shows: the GUI runs
     *   envy-ast.exe as a separate process and links no analysis library, so
     *   the whole of the product's output arrives through these pipes.
     *
     *   How many there are is the caller's choice and is the `Streams` question
     *   below. For a year there was one, and for an analysis run there still is:
     *   the reader wants the log in the order the analyser spoke. A command whose
     *   standard output is a DOCUMENT wants two, because a diagnostic written into
     *   the document is a document a parser rejects.
     *
     *   Two properties are load-bearing rather than convenient. It never blocks the
     *   caller: the child's output is drained by a thread of its own, because a
     *   parent that reads a pipe from its frame loop stops drawing exactly when the
     *   child is most talkative, and a parent that waits for the child to exit before
     *   reading deadlocks the moment the child writes more than the pipe buffer
     *   holds. And it starts the child with no console: a windowed parent has none to
     *   lend, so without saying so Windows would allocate one and flash it on screen.
     *
     *   The Win32 state is behind a pointer so that this header stays free of
     *   <windows.h> — the same reason the rest of this file has no conditionals.
     */
    class Process
    {
    public: // Construction
        Process();

        /** @brief Stop the child if it is still running, and join the reader. */
        ~Process();

        Process(const Process&)            = delete;
        Process& operator=(const Process&) = delete;

    public: // Kinds
        /*
         *   Whether the child's two output streams are kept apart.
         *
         *   MERGED is what an analysis run wants and what this class did for its
         *   first year. The analyser writes its progress and its warnings to
         *   standard error and its summary to standard output, and the log this
         *   window keeps is only readable if the two arrive in the order the
         *   child produced them. `Analysis::Absorb` goes further and picks the
         *   `progress:` lines out of that one stream as they pass, so the merge
         *   is a dependency there rather than a convenience.
         *
         *   SEPARATE is for a command whose standard output is a DOCUMENT.
         *   The machine-readable contract is what those commands keep -- the document
         *   on standard output and nothing else, every diagnostic on standard
         *   error -- and one pipe throws that distinction away on this side:
         *   `envy-ast rules --format=json` prints a note before its JSON when the
         *   C++ catalog is not installed, and through a merged pipe that note is
         *   the first thing a parser meets.
         */
        enum class Streams
        {
            Merged,  ///< One pipe. The order the child spoke in is preserved.
            Separate ///< Two. Standard output carries the document alone.
        };

    public: // Running
        /**
         * @brief Start a program and begin collecting its output.
         *
         * Arguments are given separately and quoted here. Windows hands a child
         * one string rather than a vector, and the quoting rules for it are not
         * the shell's — a path ending in a backslash before a closing quote is
         * the case that silently corrupts an argument, and a project directory
         * is exactly where one turns up.
         *
         * **The working directory is not a convenience.** The analyser resolves
         * its two auto-loaded inputs — `./envy-ast-profile.json` and
         * `./.envy-ast/config.json` — against the directory it is started in, so a
         * child left to inherit this window's own directory is judged against a
         * plan the project did not commit and a configuration it did not write.
         * Every path this component passes is absolute, so naming the project
         * changes nothing else.
         *
         * @param exe       The program to run.
         * @param arguments Its arguments, unquoted, as UTF-8.
         * @param working   Where to start it; the parent's own when empty.
         * @param problem   Set to why it could not start; untouched on success.
         * @param streams   Whether standard error is kept apart; merged by default,
         *                  which is what an analysis run needs.
         * @return true when the child is running.
         */
        bool Start(const std::filesystem::path& exe, const std::vector<std::string>& arguments,
                   const std::filesystem::path& working, std::string& problem,
                   Streams streams = Streams::Merged);

        /**
         * @brief Whether the child is still running.
         *
         * Reports false only once the child has exited AND its output has been
         * read to the end, so that nothing it said is lost to a race with its
         * own exit.
         *
         * @return true while it runs.
         */
        bool Running() const;

        /**
         * @brief Take everything the child has written since the last call.
         *
         * Standard output alone when the child was started with Streams::Separate,
         * and both streams interleaved when it was not.
         *
         * @return Its output as UTF-8; empty when it has said nothing new.
         */
        std::string TakeOutput();

        /**
         * @brief Take what the child has written to standard error since the last call.
         *
         * Always empty under Streams::Merged, where there is no second stream to
         * take -- the caller asked for one channel and gets one.
         *
         * @return Its diagnostics as UTF-8; empty when it has said nothing new.
         */
        std::string TakeDiagnostics();

        /**
         * @brief The child's exit code. Meaningful only once Running() is false.
         * @return The code, or -1 when it never started.
         */
        int32_t ExitCode() const;

        /** @brief Ask the child to stop, and wait for it. */
        void Stop();

    public: // Presentation
        /**
         * @brief Render an argument list as one copyable command line.
         *
         * What the interface shows a reader who wants to run the same thing from
         * a terminal, or paste it into a bug report. Quoted the same way the
         * child receives it, so the two cannot drift apart.
         *
         * @param exe       The program.
         * @param arguments Its arguments.
         * @return The command line, as UTF-8.
         */
        static std::string CommandLineText(const std::filesystem::path&    exe,
                                           const std::vector<std::string>& arguments);

    private:                          // State
        struct State;                 ///< Win32 handles, the reader thread and its buffer.
        std::unique_ptr<State> state; ///< Never null between construction and destruction.
    };

    /*
     *   Where the analyser was found, which the first screen reports.
     *
     *   Kept apart from the path itself because "missing" and "found in the build
     *   tree" are different answers and a delivered package must produce neither.
     *   The same three-way answer the CLI's install module gives about its own
     *   shipped parts, for the same reason.
     */
    enum class AnalyserOrigin
    {
        Missing,   ///< Nowhere: this installation cannot analyse anything.
        Installed, ///< Beside this executable — the shipping layout.
        BuildTree  ///< The absolute path the build recorded — a development tree.
    };

    /** @brief The analyser this interface runs, and where it came from. */
    struct Analyser
    {
        std::filesystem::path path;                             ///< Empty when missing.
        AnalyserOrigin        origin = AnalyserOrigin::Missing; ///< Which of the two places.
    };

    /*
     *   The system faces the interface is drawn in, as file names inside
     *   Platform::FontDir().
     *
     *   Each list is a fallback chain: the first face present is the one used.
     *   Which faces a system has is the system's business, so the names live
     *   with the platform and the window only loads what it is given. An empty
     *   list is a system with none of that kind: the body face stands in for a
     *   bold or a monospaced one, and without an icon face a control draws its
     *   own glyph.
     */
    struct FontFaces
    {
        std::vector<std::string> body; ///< Body text; each one carries Cyrillic.
        std::vector<std::string> bold; ///< Headings.
        std::vector<std::string> mono; ///< Code and figures.
        std::vector<std::string> icon; ///< The system's icon font.
    };

    /*
     *   The operating system, as this program uses it. Every member is static:
     *   there is one machine, and making it a class rather than a namespace keeps
     *   it consistent with the rest of the component.
     */
    class Platform
    {
    public: // Locations
        /**
         * @brief Directory holding the running executable.
         * @return The directory, or "." when it cannot be determined.
         */
        static std::filesystem::path ExeDir();

        /**
         * @brief The directory the operating system keeps its fonts in.
         *
         * envy-ast reads a system font and never copies one. The distinction is
         * a licensing one and it is easy to erase by accident: the faces this
         * reads are licensed for use by software running on the machine they
         * are installed on, and not for redistribution. Copying one into the
         * package would turn a design with no obligations into a violation,
         * and packaging would stage it without complaint.
         *
         * @return The directory, or an empty path when it cannot be found.
         */
        static std::filesystem::path FontDir();

        /**
         * @brief The faces this system offers the interface, inside FontDir().
         * @return The fallback chain for each kind of text.
         */
        static FontFaces SystemFaces();

        /**
         * @brief Resolve one of our own files against the places it may live.
         *
         * Beside the executable first, the working directory second — so the
         * program behaves the same started from Explorer and from a shell in
         * the source tree.
         *
         * @param relative Name as written in the source, e.g. "fonts".
         * @return The first candidate that exists, or the exe-relative path.
         */
        static std::filesystem::path Resolve(const std::filesystem::path& relative);

        /**
         * @brief Where the analyser is asked to write this session's reports.
         *
         * Not the project, and deliberately not `.envy-ast/`. The project is the
         * reader's own tree and a viewer has no business leaving files in it;
         * `.envy-ast/` is the analyser's, and this component does not read it. A directory of our
         * own under the system's temporary location is neither, and it is emptied before each
         * run so that a report left by an earlier one can never be shown as this one's.
         *
         * @return The directory, created if it did not exist; empty on failure.
         */
        static std::filesystem::path RunDir();

        /**
         * @brief Locate the analyser this interface runs.
         *
         * The GUI computes nothing; every result it shows comes from running
         * envy-ast.exe as a separate process. Finding it is therefore a fact
         * worth reporting on the first screen rather than discovering at the
         * moment somebody asks for an analysis.
         *
         * Beside this executable first, the build-time path second — the order
         * the CLI's install module already uses, and for the same two reasons:
         * a delivered package is self-contained and never reaches back to a
         * machine that does not exist, and a development tree keeps working
         * because nothing is beside its exe. The working directory and PATH are
         * deliberately not consulted: a envy-ast.exe that happened to be on
         * either would be a different build from the one this was tested with,
         * and nothing would say so.
         *
         * @return The analyser and where it was found.
         */
        static Analyser FindAnalyser();

    public: // Arguments
        /**
         * @brief This process's command line, as UTF-8.
         *
         * NOT main()'s argv, and the difference is not pedantic. On Windows the
         * narrow argv the C runtime builds is encoded in the system ANSI code
         * page, so a project folder named in Cyrillic arrives as bytes that are
         * not UTF-8 at all — and handing those to a UTF-8 path conversion took
         * the whole process down with an unhandled exception before this
         * existed. The real command line is UTF-16 and is read as such.
         *
         * argc and argv are still taken, because on a platform whose argv is
         * already UTF-8 they are the right answer and this seam is where that
         * is decided.
         *
         * @param argc Argument count, as main() received it.
         * @param argv Arguments, as main() received them.
         * @return The arguments as UTF-8, argument zero included.
         */
        static std::vector<std::string> CommandLine(int argc, char** argv);

    public: // Text
        /**
         * @brief Render a path as UTF-8.
         *
         * Every string inside this program is UTF-8 — it is what ImGui draws.
         * path::string() would hand back the system code page instead, which
         * silently mangles anything outside it, and a customer's source tree is
         * exactly where a non-ASCII directory name turns up.
         *
         * @param path The path.
         * @return Its UTF-8 form.
         */
        static std::string ToUtf8(const std::filesystem::path& path);

        /**
         * @brief Read one environment variable.
         *
         * Here rather than through std::getenv, which on Windows reads the
         * narrow environment: a value with a non-ASCII path in it would arrive
         * in the system code page, and MSVC flags the call as unsafe besides.
         *
         * @param name The variable, as ASCII.
         * @return Its value as UTF-8; empty when it is not set.
         */
        static std::string Environment(const char* name);

        /**
         * @brief Build a path from UTF-8 text.
         * Total: text that is not valid UTF-8 yields a path with the bad
         * sequences replaced, never an exception. A path this program cannot
         * make sense of is something to report to the reader, and a throw out
         * of a conversion helper is not a report.
         *
         * @param text The path as UTF-8.
         * @return The path.
         */
        static std::filesystem::path FromUtf8(const std::string& text);

        /**
         * @brief Whether two spellings of one path component name the same entry.
         *
         * Lexical, never a question put to the filesystem, and a property of the
         * platform rather than of the program: on Windows `Proj` and `proj` are
         * one directory, so a database written as `c:/users/me/proj` and a path
         * dropped as `C:\Users\Me\Proj` must meet where they do; on a
         * case-sensitive system they are two directories and must not. Compare
         * one component at a time — a root name, a directory name — never a
         * whole path, whose separators this does not normalise.
         *
         * @param one   A component.
         * @param other Another.
         * @return true when the platform treats the two as one name.
         */
        static bool SameName(const std::filesystem::path& one,
                             const std::filesystem::path& other);

    public: // Other programs
        /**
         * @brief Open a document with whatever program the system uses for it.
         *
         * The evidence document is a PDF, and this window draws none of it: no
         * PDF code, no fonts and no compression library are linked here, and a
         * preview drawn in the window would be a second rendering of a signable
         * document that nobody could reproduce from a terminal. What the
         * reader's own machine opens a PDF with is the reader's choice, and
         * this asks the system to make it.
         *
         * Nothing is waited for: the viewer is a separate program and outlives
         * this call.
         *
         * @param path    The document.
         * @param problem Set to why it could not be opened; untouched on success.
         * @return true when the system accepted the request.
         */
        static bool OpenWithSystem(const std::filesystem::path& path, std::string& problem);

    public: // Dialogs
        /**
         * @brief Ask the user for a folder.
         * @param title   Dialog caption.
         * @param initial Folder to start in (may be empty).
         * @return The chosen folder as UTF-8, or "" when the dialog was dismissed.
         */
        static std::string PickFolder(const std::string& title, const std::string& initial);

        /**
         * @brief Say something to a reader who has no console to read it in.
         * @param title   Dialog caption.
         * @param message The text.
         */
        static void ReportNotice(const std::string& title, const std::string& message);

        /**
         * @brief Report a failure that leaves nothing to draw it into.
         *
         * Used when the graphics bring-up did not get far enough to produce a
         * window. It must not depend on GLFW, on Vulkan or on ImGui, because
         * each of those is a thing that may be what failed.
         *
         * It is drawn with a warning icon rather than an error one, and that
         * is deliberate: a machine with no capable driver is a case a user
         * meets, not an error condition, and the
         * icon is the first thing that says which of the two this is.
         *
         * @param title   Dialog caption.
         * @param message What went wrong, and what the reader can do about it.
         */
        static void ReportFatal(const std::string& title, const std::string& message);
    };
} // namespace envy_ast::ui
