/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: cli.cpp
* Description: Argument parsing, command dispatch and exit codes.
*
* Comment: Help goes to stdout and exits 0; usage errors go to stderr and exit
*          2.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Build metadata for both
*                                    executables, and Info
*                                    on the settings page
* 05.12.2026    Iaroslav Zaikin      Parse a unit for the
*                                    target its compiler's
*                                    name states; refuse
*                                    driver errors
* 05.12.2026    Iaroslav Zaikin      Report a macro's
*                                    use-site violations at
*                                    each use, and name the
*                                    macro chain
* 05.12.2026    Iaroslav Zaikin      State MISRA C:2025's
*                                    published size beside
*                                    the catalog's
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast; help usage
*                                    realigned
********************************************************************************
*/

#include "cli.hpp"

#include <cstddef>
#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <glaze/glaze.hpp>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/raw_ostream.h>

#include <analyzer/analyzer.hpp>
#include <catalog/catalog.hpp>
#include <config/config.hpp>
#include <date/date.hpp>
#include <digest/digest.hpp>
#include <evidence/evidence.hpp>
#include <import/import.hpp>
#include <install/install.hpp>
#include <pathcheck/pathcheck.hpp>
#include <pdf/pdf.hpp>
#include <platform/platform.hpp>
#include <profile/profile.hpp>
#include <render/render.hpp>
#include <report/report.hpp>
#include <version/version.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    /*
     *   The exported shape of `rules`, deliberately separate from RuleInfo.
     *
     *   RuleInfo may be reorganised; this is a contract, and `schema` is what lets
     *   a consumer tell one version of it from another without guessing from the
     *   fields present. The same convention `envy-ast-metrics.json` already follows.
     */
    /*
     *   The exported shape of `describe`.
     *
     *   Every field is an answer the CALLER CANNOT WORK OUT FOR ITSELF, and that is the
     *   test each one had to pass. A viewer knows the path it typed, what the file is
     *   called and which of the four kinds it is -- those are filename tests and none of
     *   them is here. What it cannot do is read a compilation database the way Clang's
     *   own reader does, decide which language a unit is written in when the build says
     *   `-x c++` on a `.c`, or follow an MSBuild project's property sheets.
     *
     *   The reason it must not try: a wrong file list does not
     *   degrade the whole-program rules, it INVERTS them -- Rule 8.9's nineteen real
     *   findings become zero and Rule 8.6 gains one that no real link produces. A file
     *   list is not a thing to be worked out in two places.
     */
    namespace describe_out
    {
        struct UnitsOut
        {
            uint32_t total   = 0U;
            uint32_t c       = 0U;
            uint32_t cpp     = 0U;
            uint32_t skipped = 0U;
        };

        /*
         *   Present only for a .vcxproj or a .sln. What `import` would do if asked,
         *   reported before it is asked rather than after -- which is the whole value
         *   of describing an MSBuild project. A project whose real settings live in a
         *   property sheet nobody followed yields a database that is syntactically
         *   perfect and describes nothing, and `unresolved_imports` is where that shows.
         */
        struct MsbuildOut
        {
            std::string              configuration;
            std::string              platform;
            std::vector<std::string> available;
            std::vector<std::string> projects;
            std::vector<std::string> followed_imports;
            std::vector<std::string> unresolved_imports;
        };

        struct DescribeDocument
        {
            std::string schema = "envy-ast-describe/1";

            // The subject, echoed. It carries nothing the caller lacks -- and a document
            // that does not name what it describes cannot be filed, pasted into a report,
            // or matched to the right project when two of them are described at once.
            std::string input;

            bool        readable = false;
            std::string problem;

            UnitsOut units;

            /*
             *   The directory a caller should treat as this project's own: for a
             *   database the deepest directory holding every entry's source, for a
             *   folder the folder, for a single file the directory it is in, for a
             *   .vcxproj or .sln the directory the project file is in. Absolute,
             *   normal, `/`-separated; empty when the database cannot be read or its
             *   sources share no directory. A database is the case it exists for:
             *   CMake writes one into `build/`, and a project root taken from where
             *   the database sits puts committed records where a clean build deletes
             *   them. The analyser's own root is still the directory it is started
             *   in; this says which directory that ought to be.
             */
            std::string source_root;

            // Empty for anything that is not an MSBuild project; glaze writes the members
            // either way, and a reader tells the cases apart by `projects` being empty.
            MsbuildOut msbuild;

            /*
             *   Warnings ABOUT THE PROJECT, which are content of the description rather
             *   than diagnostics about the command -- so they belong in the document and
             *   not only on standard error. A warning about the COMMAND (an unknown flag,
             *   a path that is not there) is the other kind and goes to stderr, where
             *   the machine-readable contract puts it.
             */
            std::vector<std::string> warnings;
        };
    } // namespace describe_out

    namespace rules_out
    {
        struct RuleOut
        {
            std::string              id;
            std::string              standard_ref;
            std::string              category;
            std::string              analysis;
            std::vector<std::string> editions;
            std::string              description;

            // Present only where the run's plan moved the guideline, so a reader
            // can tell the project's decision from the standard's own text.
            std::string original_category;
        };

        struct RulesDocument
        {
            std::string              schema = "envy-ast-rules/1";
            std::string              profile;
            std::vector<std::string> standards;
            uint32_t                 count = 0U;
            std::vector<RuleOut>     rules;
        };
    } // namespace rules_out

    namespace
    {
        constexpr int exit_ok         = 0; // ran, no violations
        constexpr int exit_violations = 1; // ran, violations found
        constexpr int exit_usage      = 2; // bad flags / missing argument
        constexpr int exit_error      = 3; // tool failed to complete
        // 4 and 5 are deliberately unassigned.

        /*
         *   What a run that ended on something nothing caught says on a process that
         *   is not UTF-8, where a name outside ASCII is the likelier cause than a
         *   defect: the backstop in run_cli and a fatal error in Clang/LLVM alike. One
         *   wording, so the two cannot drift apart. The executable's own file name is
         *   not among the places it names: a run that gets this far is installed under
         *   a path of ASCII characters, the file name included, or it stopped before
         *   it started (refuse_unreadable_installation).
         */
        constexpr const char* legacy_cause_note =
            "note: this Windows does not run envy-ast in UTF-8, which it does from Windows 10 "
            "version 1903, so a name outside ASCII that the run read -- an argument, the "
            "working directory, a path in the compilation database or in a file it read -- "
            "may be the cause; the run did not complete.\n";

        /*
         *   **A fatal error inside Clang/LLVM ends the run with exit 3**, the user's
         *   answer of 2026-10-22. LLVM reports one by ending the process: with no
         *   handler it prints "LLVM ERROR: ..." and aborts or calls exit(1) --
         *   measured 0xC0000409 (127 as Git's bash reports it) for ClangTool's
         *   "Cannot chdir into ...", the same for out of memory in LLVM's own
         *   allocators, and 1 for the "IO failure on output stream" a static
         *   destructor raises when stderr could not be written -- none of them in
         *   the exit-code table, and 1 is the compliance verdict. The last no
         *   longer reaches it: a run that is over clears what LLVM's two streams
         *   recorded of a failed write and keeps its own exit code
         *   (clear_stream_failures).
         *
         *   The handler never returns: LLVM calls exit(1) after a handler that does.
         *   It ends the process with std::_Exit, so that no static destructor runs
         *   while worker threads are still parsing, and it says one thing however
         *   many threads fail at once: the first to arrive claims the message, and
         *   any other waits for the process to end. It writes through stdio with
         *   strings it does not build, so that the out-of-memory one allocates
         *   nothing, as LLVM requires of a bad-alloc handler.
         */
        std::atomic<bool> fatal_error_claimed{ false };

        /*
         *   Set as run_cli returns, every report and every line of the run's own
         *   stdout written. **LLVM can still report a fatal error after that**, from
         *   a static destructor -- "IO failure on output stream" from llvm::errs()'s
         *   when stderr could not be written, until clear_stream_failures cleared
         *   what the stream recorded, and anything a destructor raises -- and
         *   std::_Exit discards what the C runtime still holds of stdout, which
         *   exit() would have flushed after the destructors. Measured, a run whose
         *   stderr was closed and whose compiler wrote a warning ended with an empty
         *   stdout, its findings, summary and verdict gone, where before the handler
         *   it was whole. So once the run is over the handler flushes stdout first.
         *   Not before: a worker thread may still be writing, and a run that stops
         *   part way leaves stdout as it always did.
         */
        std::atomic<bool> run_returned{ false };

        [[noreturn]] void end_on_fatal_error(const char* headline, const char* reason,
                                             const char* note)
        {
            if (fatal_error_claimed.exchange(true))
            {
                // Another thread is saying why the run stopped, and is about to end
                // the process: a second message would only repeat or contradict it.
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::hours(1));
                }
            }

            if (run_returned.load())
            {
                std::fflush(stdout);
            }

            std::fflush(stderr);
            std::fputs(headline, stderr);
            std::fputs((reason != nullptr) ? reason : "(no reason given)", stderr);
            std::fputs("\n", stderr);
            std::fputs(note, stderr);
            std::fflush(stderr);
            std::_Exit(exit_error);
        }

        void on_llvm_fatal_error(void* /*user_data*/, const char* reason, bool /*crash_diag*/)
        {
            end_on_fatal_error(
                "error: envy-ast stopped on a fatal error Clang/LLVM reported: ", reason,
                process_code_page_is_utf8()
                    ? "note: the message is Clang/LLVM's own and says what it "
                      "could not do; the run did not complete.\n"
                    : legacy_cause_note);
        }

        constexpr const char* out_of_memory_note =
            "note: the run did not complete; fewer units analysed at once -- analyse "
            "--jobs=<n> -- need less memory.\n";

        void on_llvm_bad_alloc(void* /*user_data*/, const char* reason, bool /*crash_diag*/)
        {
            end_on_fatal_error("error: envy-ast ran out of memory: ", reason, out_of_memory_note);
        }

        /*
         *   operator new, failing. **While a thread analyses a unit under the fault
         *   guard the allocation costs that unit, as it always did**: std::bad_alloc,
         *   which run_unit_guarded catches and the run names as a unit that ran out
         *   of memory, every other unit analysed and every report written. Anywhere
         *   else nothing catches it as what it is -- the backstop called it a defect
         *   in envy-ast, and a worker thread past the guard ended the process with
         *   0xC0000409 -- so the run ends here, with the one out-of-memory error and
         *   exit 3, as LLVM's own allocators end it.
         */
        void on_allocation_failure()
        {
            if (allocation_failure_costs_one_unit())
            {
                throw std::bad_alloc();
            }

            end_on_fatal_error("error: envy-ast ran out of memory: ", "Allocation failed",
                               out_of_memory_note);
        }

        const std::string envy_ast_dir()
        {
            return (fs::path(".") / ".envy-ast").string();
        }

        /*
         *   Which file extensions name a translation unit for --recursive.
         *
         *   Deliberately short, and deliberately not every extension Clang's driver
         *   knows. A directory walk has to guess what the build compiles, and the cost
         *   of guessing wrong is not a missed file but a *manufactured* one: a source
         *   the build never compiles still contributes declarations to the whole-program
         *   phase, where it can make Rule 8.6 report a definition that does not collide
         *   in any real link. Headers are excluded for the same reason — a header is
         *   read as part of a unit, never as one.
         */
        bool names_translation_unit(const fs::path& path)
        {
            const std::string extension = path.extension().string();

            return (extension == ".c") || (extension == ".cpp") || (extension == ".cc") ||
                   (extension == ".cxx") || (extension == ".c++");
        }

        /*
         *   Turn what the user named on the command line into a list of translation
         *   units. A file is taken as given; a directory is walked only under
         *   --recursive, because silently expanding a directory is the behaviour the
         *   compilation-database rule exists to prevent.
         *
         *   Order is sorted, so two runs over the same tree produce the same report:
         *   directory iteration order is a filesystem property, and a finding set that
         *   depends on it is not a baseline.
         */
        bool collect_translation_units(const std::vector<std::string>& inputs, bool recursive,
                                       std::vector<std::string>& out, std::string& problem)
        {
            std::error_code ec;

            for (const std::string& input : inputs)
            {
                const fs::path path = fs::absolute(fs::path(input), ec).lexically_normal();

                if (ec || !fs::exists(path, ec))
                {
                    problem = "'" + input + "' does not exist.";
                    return false;
                }

                if (fs::is_directory(path, ec))
                {
                    if (!recursive)
                    {
                        problem = "'" + input +
                                  "' is a directory; pass --recursive to walk it for sources.";
                        return false;
                    }

                    for (fs::recursive_directory_iterator it(path, ec), end; it != end;
                         it.increment(ec))
                    {
                        if (ec)
                        {
                            problem = "could not read '" + input + "'.";
                            return false;
                        }

                        // .envy-ast holds this tool's own state, never the project's source.
                        if (it->is_directory(ec) && (it->path().filename() == ".envy-ast"))
                        {
                            it.disable_recursion_pending();
                            continue;
                        }

                        if (it->is_regular_file(ec) && names_translation_unit(it->path()))
                        {
                            out.push_back(it->path().lexically_normal().string());
                        }
                    }
                }
                else
                {
                    // A file named outright is taken at its word, extension or not: the
                    // user said this is a unit, and --recursive's guessing rule does not
                    // apply to a name they typed.
                    out.push_back(path.string());
                }
            }

            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return true;
        }

        int usage_error(const std::string& message, const std::string& hint)
        {
            std::cerr << "error: " << message << "\n";
            if (!hint.empty())
            {
                std::cerr << hint << "\n";
            }
            return exit_usage;
        }

        /*
         *   A long option as written. "--format=sarif" splits into a key and a value;
         *   "--incremental" has a key and no value.
         *
         *   **A value is taken only from the '=' form, and that is a correctness
         *   decision, not a matter of taste.** Reading the value from the *next*
         *   argument cannot tell a missing value from the flag that follows it, so
         *
         *       envy-ast analyse --compile-db --incremental
         *
         *   silently analyses a compilation database named "--incremental". Nothing
         *   stops; the run simply reports about a program that does not exist. Every
         *   flag below that once accepted a separated value now refuses it and says
         *   what to write instead, so the mistake is loud rather than invisible.
         *
         *   The short compiler-mirroring flags are the deliberate exception: -I, -D
         *   and their attached forms are spelled the way every build script in the
         *   world spells them, and "-I=dir" would be wrong rather than merely unusual.
         */
        struct Option
        {
            std::string key;
            std::string value;
            bool        has_value = false;
        };

        Option split_option(const std::string& arg)
        {
            Option            option;
            const std::size_t equals = arg.find('=');

            if (equals == std::string::npos)
            {
                option.key = arg;
                return option;
            }

            option.key       = arg.substr(0U, equals);
            option.value     = arg.substr(equals + 1U);
            option.has_value = true;

            return option;
        }

        /*
         *   One wording for "this option needs a value", so that every flag says it
         *   the same way and names the form to use. A user who typed the separated
         *   form is told what to type instead of merely being refused.
         */
        int needs_value(const std::string& key, const char* placeholder, const char* command)
        {
            return usage_error("'" + key + "' takes its value with '=': write " + key + "=<" +
                                   placeholder + ">.",
                               "Try 'envy-ast help " + std::string(command) + "'.");
        }

        /*
         *   The mirror image: a switch given a value it has no use for. Reported
         *   rather than ignored, because "--incremental=false" reads to everyone as
         *   turning the thing off and would otherwise turn it on.
         */
        int takes_no_value(const std::string& key, const char* command)
        {
            return usage_error("'" + key + "' is a switch and takes no value.",
                               "Try 'envy-ast help " + std::string(command) + "'.");
        }

        bool wants_help(const std::vector<std::string>& args)
        {
            for (const std::string& arg : args)
            {
                if (arg == "-h" || arg == "--help")
                {
                    return true;
                }
            }
            return false;
        }

        std::vector<std::string> split_csv(const std::string& text)
        {
            std::vector<std::string> parts;
            std::string              current;
            for (const char c : text)
            {
                if (c == ',')
                {
                    if (!current.empty())
                    {
                        parts.push_back(current);
                    }
                    current.clear();
                }
                else
                {
                    current += c;
                }
            }
            if (!current.empty())
            {
                parts.push_back(current);
            }
            return parts;
        }

        // --exclude and --no-report take either a glob or a plain path. The two are
        // reconciled here rather than in the analyzer, which is handed globs and
        // nothing else, and this is also the right place for the warning: a filter
        // that quietly matches nothing is the failure mode the whole conversion
        // exists to remove, so a path that is not on disk says so.
        std::vector<std::string> resolve_path_filters(const std::vector<std::string>& arguments,
                                                      const std::string&              flag)
        {
            std::vector<std::string> globs;
            globs.reserve(arguments.size());

            bool            literal = false;
            std::error_code ec;

            for (const std::string& argument : arguments)
            {
                literal = (argument.find('*') == std::string::npos) &&
                          (argument.find('?') == std::string::npos);

                if (literal && !argument.empty() && !fs::exists(fs::path(argument), ec))
                {
                    std::cerr << "warning: " << flag << " '" << argument
                              << "' is not an existing file or directory, so it matches "
                                 "nothing.\n";
                }

                globs.push_back(path_filter_to_glob(argument));
            }

            return globs;
        }

        // Which guideline re-categorization plan this run is judged against, and where
        // it came from. An empty path means no plan: the standard exactly as written,
        // which is what `strict` also is.
        //
        // The flag wins; with no flag the project root is checked for
        // envy-ast-profile.json. Auto-loading it means CI does not need the flag — the
        // plan is committed with the code, which is where a compliance artefact
        // belongs, and since 2026-09-03 it is the *only* thing that selects rules.
        std::string choose_profile_path(const std::string& flag_value, bool& usage_failed)
        {
            usage_failed = false;

            if (flag_value.empty())
            {
                std::error_code   ec;
                const std::string project = project_profile_path();

                return fs::exists(fs::path(project), ec) ? project : std::string();
            }

            const std::string resolved = resolve_profile_argument(flag_value);

            if (resolved.empty())
            {
                std::string hint = "Shipped profiles:";
                for (const std::string& name : builtin_profile_names())
                {
                    hint += " " + name;
                }
                hint += "\nOr give a path to the project's own plan.";

                static_cast<void>(usage_error("--profile '" + flag_value +
                                                  "' is neither a shipped profile nor a "
                                                  "path.",
                                              hint));
                usage_failed = true;
            }

            return resolved;
        }

        // Read, inherit-resolve and validate a plan. Everything it prints is addressed
        // to whoever wrote the plan, so it names the file and quotes the guideline as
        // they wrote it.
        bool prepare_profile(const std::string& path, const Catalog& catalog, Profile& profile)
        {
            std::string error;
            if (!load_profile(path, profile, error))
            {
                std::cerr << "error: could not read the profile '" << path << "': " << error
                          << "\n";
                return false;
            }

            ProfileDiagnostics diagnostics;
            const bool         inherited = resolve_inheritance(profile, diagnostics);
            const bool valid = inherited && validate_profile(profile, catalog, diagnostics);

            for (const std::string& warning : diagnostics.warnings)
            {
                std::cerr << "warning: " << warning << "\n";
            }

            for (const std::string& message : diagnostics.errors)
            {
                std::cerr << "error: " << message << "\n";
            }

            if (!valid)
            {
                std::cerr << "note: the profile '" << path
                          << "' is not a conforming guideline re-categorization plan, so "
                             "nothing was analysed.\n";
            }

            return valid;
        }

        // Add whatever the command line gave that the stored list does not already have,
        // preserving order and never duplicating. Returns whether anything was added.
        bool remember_path_filters(std::vector<std::string>&       stored,
                                   const std::vector<std::string>& given)
        {
            bool added = false;

            for (const std::string& value : given)
            {
                if (std::find(stored.begin(), stored.end(), value) == stored.end())
                {
                    stored.push_back(value);
                    added = true;
                }
            }

            return added;
        }

        /*
         *   The one exit 3 every command shares: on a process that is not UTF-8, an
         *   installation whose path holds a character outside ASCII stops it before it
         *   starts (refuse_unreadable_installation). Every command's help lists the
         *   exit codes it can return, so each says it -- as a line of its own where
         *   the command has no other exit 3, and under the command's own exit 3 where
         *   it has one. One wording, so the two cannot drift apart.
         */
        constexpr const char* installation_exit_line =
            "  3  On a Windows older than 10 version 1903, envy-ast installed under\n"
            "     a path holding a character outside ASCII: no command runs.\n";
        constexpr const char* installation_exit_note =
            "     And on a Windows older than 10 version 1903, envy-ast installed\n"
            "     under a path holding a character outside ASCII: no command runs.\n";

        /*
         *   The units a run could not parse because a directory their commands name
         *   cannot be entered: one error per directory -- the directory, why, and the
         *   first unit with a count of the rest, since a database left by a deleted
         *   build tree names one directory for every unit it holds -- and one note.
         *   On a process that is not UTF-8 a name outside ASCII in the directory is
         *   the likelier cause, and the note says that instead.
         */
        void report_unenterable_units(const std::vector<UnenterableUnit>& units)
        {
            std::size_t at            = 0U;
            std::size_t next          = 0U;
            bool        outside_ascii = false;

            if (units.empty())
            {
                return;
            }

            while (at < units.size())
            {
                next = at + 1U;

                while ((next < units.size()) && (units[next].directory == units[at].directory))
                {
                    ++next;
                }

                std::cerr << "error: the directory " << (next - at)
                          << " translation unit(s) are compiled in cannot be entered:\n"
                          << "           " << units[at].directory << "\n"
                          << "       " << units[at].reason
                          << "; not analysed, so the run did not complete. The first is:\n"
                          << "           " << units[at].file;

                if ((next - at) > 1U)
                {
                    std::cerr << " (and " << (next - at - 1U) << " more)";
                }

                std::cerr << "\n";

                outside_ascii = outside_ascii || spelling_traits(units[at].directory).non_ascii;
                at            = next;
            }

            if (outside_ascii && !process_code_page_is_utf8())
            {
                std::cerr << "note: this Windows does not run envy-ast in UTF-8, which it does "
                             "from Windows 10 version 1903, so a name outside ASCII in such a "
                             "directory may be why it cannot be entered.\n";
            }
            else
            {
                std::cerr << "note: a compilation database names the directory each unit is "
                             "compiled in, and one written on another machine, or by a build "
                             "tree since moved or deleted, names one that is not here.\n";
            }
        }

        /*
         *   The units a run refused because the compiler driver reported an error of their
         *   command line: one error naming how many, each unit with what the driver said of
         *   it, and one note on where a unit's target comes from -- which is what "an option
         *   unsupported for target 'x86_64-pc-windows-msvc'" on a firmware unit is about.
         *   Printed once the run is over rather than as each worker meets it, so that no
         *   two units' lines interleave.
         */
        void report_refused_units(const std::vector<RefusedUnit>& units)
        {
            if (units.empty())
            {
                return;
            }

            std::cerr << "error: the compiler driver rejected the command line of "
                      << units.size()
                      << " translation unit(s); not analysed, so the run did not complete:\n";

            for (const RefusedUnit& unit : units)
            {
                std::cerr << "  " << unit.file << "\n";

                for (const std::string& error : unit.errors)
                {
                    std::cerr << "    " << error << "\n";
                }
            }

            std::cerr
                << "note: a unit is parsed for the target its command states -- with "
                   "'--target=', or by a compiler named for one, as arm-none-eabi-gcc is -- "
                   "and for the machine envy-ast runs on when it states none. What the "
                   "driver rejects it would drop, and the unit parsed without it is not the "
                   "one the build compiles.\n";
        }

        void print_global_help()
        {
            std::cout << version::product() << " " << version::tool()
                      << " - static analyser for C/C++ coding-standard compliance.\n\n"
                         "Usage:\n"
                         "  envy-ast <command> [flags]\n\n"
                         "Commands:\n"
                         "  init       Initialise envy-ast in a project (creates .envy-ast/).\n"
                         "  analyse    Analyse a compilation database or named sources.\n"
                         "  describe   Say what a project is, without analysing it.\n"
                         "  import     Derive a compilation database from a .vcxproj/.sln.\n"
                         "  rules      List the guidelines this installation checks.\n"
                         "  help       Show help for a command.\n\n"
                         "Global flags:\n"
                         "  -h, --help     Show this help.\n"
                         "  -v, --version  Show what this build is, then where the parts of\n"
                         "                 its installation were found. The build comes\n"
                         "                 first, one fact a line, ended by an empty line:\n"
                         "                   envy-ast <version>\n"
                         "                   Clang/LLVM <version>\n"
                         "                   Built: <YYYY-MM-DD, in UTC>\n"
                         "                   Commit: <git commit>[ (modified)], or unknown\n"
                         "                   Platform: <system> <architecture>\n"
                         "                   Compiler: <compiler> <version>\n"
                         "                 (modified): a tracked file differed from it.\n\n"
                         "Run 'envy-ast help <command>' for details.\n";
        }

        void print_init_help()
        {
            std::cout
                << "envy-ast init - initialise envy-ast in a project directory.\n\n"
                   "Usage:\n"
                   "  envy-ast init [<path>] [--force]\n\n"
                   "Arguments:\n"
                   "  <path>      Target project directory (default: current directory).\n\n"
                   "Flags:\n"
                   "  --force     Re-initialise, overwriting existing configuration.\n"
                   "  -h, --help  Show this help.\n\n"
                   "Exit codes:\n"
                   "  0  Initialised successfully.\n"
                   "  2  Usage error.\n"
                   "  3  Already initialised (without --force), or write failure.\n"
                << installation_exit_note;
        }

        void print_analyse_help()
        {
            std::cout
                << "envy-ast analyse - parse translation units and evaluate rules.\n\n"
                   "Usage:\n"
                   "  envy-ast analyse --compile-db=<path> [options]\n"
                   "  envy-ast analyse <path>... [-r] [--std=<std>]... "
                   "[--target=<triple>]\n"
                   "             [-I <dir>] [-D <macro>] [-- <clang flag>...] [options]\n\n"
                   "  The first form is the one to prefer: a compilation database states\n"
                   "  the flags for every translation unit separately, which is what C\n"
                   "  and C++ actually need. The second form is for a quick look at code\n"
                   "  that builds with one set of flags -- see 'Naming sources directly'\n"
                   "  below for what it cannot do.\n\n"
                   "Option style:\n"
                   "  A long option takes its value with '=': --format=sarif, not\n"
                   "  --format sarif. The separated form is refused rather than\n"
                   "  guessed at, because it cannot tell a missing value from the\n"
                   "  flag that follows it -- '--compile-db --incremental' would\n"
                   "  otherwise analyse a database called '--incremental'. The\n"
                   "  compiler flags -I and -D keep their usual spelling.\n\n"
                   "Flags:\n"
                   "  --compile-db=<path>  Path to compile_commands.json. Cannot be\n"
                   "                       combined with source paths or compiler flags.\n"
                   "                       Each unit is parsed for the target its command\n"
                   "                       states: '--target=', or a compiler named for\n"
                   "                       one, such as arm-none-eabi-gcc.\n"
                   "  -r, --recursive      Walk directories named on the command line for\n"
                   "                       .c/.cpp/.cc/.cxx/.c++ sources. Without it a\n"
                   "                       directory is an error rather than a guess.\n"
                   "  --std=<std>          Language standard, e.g. c11, c++17. Repeatable\n"
                   "                       ONCE PER LANGUAGE: which language a standard names\n"
                   "                       is written into its own value, so a tree holding\n"
                   "                       both is spelled\n"
                   "                         --std=c11 --std=c++17\n"
                   "                       and every unit is parsed at the one for its own\n"
                   "                       language. That matters more than it looks. A\n"
                   "                       -std=c11 reaching a .cpp does not mislabel the "
                   "unit:\n"
                   "                       it makes the parser read C++ as C, and what comes\n"
                   "                       back is MISRA C findings about correct C++ -- a\n"
                   "                       confident wrong answer rather than a weaker one.\n"
                   "                       A language the command line never mentions is "
                   "parsed\n"
                   "                       at the compiler default and warned about. Two\n"
                   "                       standards for the SAME language is a usage error,\n"
                   "                       not last-one-wins.\n"
                   "                       The single-dash '-std=' is REFUSED here and\n"
                   "                       names this flag instead: forwarded to the\n"
                   "                       parser it would reach both languages, which is\n"
                   "                       the mistake above. Everything after '--' is\n"
                   "                       still passed through unchanged.\n"
                   "  --target=<triple>    Target triple, e.g. arm-none-eabi.\n"
                   "  -I <dir>             Add an include directory (repeatable).\n"
                   "  --include=<dir>      The same, in the long form.\n"
                   "  -D <macro>           Define a macro (repeatable).\n"
                   "  --define=<macro>     The same, in the long form.\n"
                   "  -- <clang flag>...   Everything after '--' goes to the parser\n"
                   "                       unchanged, for any flag not listed above.\n"
                   "  --profile=<name|path>\n"
                   "                       The guideline re-categorization plan to judge\n"
                   "                       this run against: either the name of a plan\n"
                   "                       shipped with envy-ast, or the path to the\n"
                   "                       project's own. Without this flag an\n"
                   "                       'envy-ast-profile.json' in the project root is\n"
                   "                       used if there is one; '--profile=strict' is the\n"
                   "                       explicit way to ignore it.\n"
                   "  --exclude=<path|glob>\n"
                   "                       Leave matching sources out of the program\n"
                   "                       entirely: they are never parsed, so they add\n"
                   "                       nothing to the whole-program rules "
                   "(repeatable).\n"
                   "  --no-report=<path|glob>\n"
                   "                       Analyse matching paths, but report nothing\n"
                   "                       found in them (repeatable). This is the one\n"
                   "                       for vendor code shipped with the project:\n"
                   "                       its declarations and uses still count, so\n"
                   "                       rules about unused types stay correct.\n"
                   "  --boolean-type=<name>\n"
                   "                       Name the typedef this project uses as its\n"
                   "                       Boolean type (e.g. bool_t). C90 has no\n"
                   "                       Boolean type and C99's 'bool' is a macro, so\n"
                   "                       a project that emulates one has to say which\n"
                   "                       typedef it is; without this only '_Bool'\n"
                   "                       counts and the essential-type rules treat an\n"
                   "                       emulated Boolean as a small number.\n"
                   "  --unused-header-macros\n"
                   "                       Ask Rule 2.5 of the macros the project's HEADERS\n"
                   "                       define as well, over the whole program: one is\n"
                   "                       reported when no unit expands, tests or removes\n"
                   "                       its name. Off by default, because a vendor's\n"
                   "                       headers define macros by the thousand; without\n"
                   "                       it the rule is answered for the macros each\n"
                   "                       unit's main file defines, and the evidence says\n"
                   "                       so. A system header (-isystem) is never asked;\n"
                   "                       a header under --no-report is asked and its\n"
                   "                       findings dropped, as any finding there is --\n"
                   "                       which is how a project keeps its vendor headers\n"
                   "                       out. A run of one unit withholds the header half,\n"
                   "                       and so does one holding a unit it did not\n"
                   "                       analyse, which may use any macro by its name.\n"
                   "  --save               Write this run's --exclude, --no-report and\n"
                   "                       --boolean-type settings into\n"
                   "                       .envy-ast/config.json, so later runs need not\n"
                   "                       repeat them. Without it the flags apply to\n"
                   "                       this run only — deliberately, so that\n"
                   "                       analysing a vendor tree and an application\n"
                   "                       separately does not accumulate both filters.\n"
                   "  --progress           Report each translation unit as it is finished,\n"
                   "                       on stderr, as 'progress: <done>/<total> <file>'.\n"
                   "                       For a tool driving this one; off by default, so\n"
                   "                       that a build log is not filled with it.\n"
                   "  --incremental        Reuse the results of translation units that\n"
                   "                       have not changed since the last run, from a\n"
                   "                       cache under .envy-ast/. A unit is reused only\n"
                   "                       when its source, every header it read, its\n"
                   "                       compile command, the rule catalog, the\n"
                   "                       disabled rules, --unused-header-macros and\n"
                   "                       this executable are all unchanged, so the\n"
                   "                       findings are identical either way.\n"
                   "                       Compilation-database runs only; the run\n"
                   "                       reports how many units it reused.\n"
                   "  --format=<list>      Write the report(s): html, sarif, metrics,\n"
                   "                       evidence, pdf (comma-separated). Needs --out.\n"
                   "                       This is the only way to get a report, and\n"
                   "                       naming every format you want here costs one\n"
                   "                       run rather than one per format.\n"
                   "                       The report is written BEFORE the exit code\n"
                   "                       is returned, so a run that fails the plan\n"
                   "                       still leaves its report behind -- a CI step\n"
                   "                       that exits non-zero ends the job, and that\n"
                   "                       is exactly the run whose report you want.\n"
                   "                       Each report is written whole or not at all.\n"
                   "                       'evidence' writes envy-ast-evidence.json, the\n"
                   "                       compliance evidence: every guideline's status,\n"
                   "                       every deviation record's outcome, and the\n"
                   "                       digests of what the run rested on. It needs\n"
                   "                       'sarif' in the same list, because it carries\n"
                   "                       the SARIF's digest; 'pdf' (the document for\n"
                   "                       signature, envy-ast-evidence.pdf) needs both.\n"
                   "                       A run naming either first deletes the last\n"
                   "                       run's evidence from --out, writes it after\n"
                   "                       every other report, and leaves both files or\n"
                   "                       neither. The PDF is set in the fonts shipped\n"
                   "                       in fonts/ beside this executable.\n"
                   "  --out=<dir>          Where --format writes. Created if needed.\n"
                   "  --project-name=<text>\n"
                   "                       The project's name, as you state it; printed\n"
                   "                       on the evidence. Needs 'evidence'. Nothing\n"
                   "                       guesses one: without it the document says the\n"
                   "                       name is not stated.\n"
                   "  --revision=<text>    The revision of the source analysed, as you\n"
                   "                       state it; printed on the evidence. Needs\n"
                   "                       'evidence'. Nothing reads version control.\n"
                   "  --issue=<n>          The issue number of the evidence document, a\n"
                   "                       positive whole number. Needs 'pdf'.\n"
                   "  --report-date=<dd-mm-yyyy>\n"
                   "                       The date the evidence document is issued on.\n"
                   "                       Needs 'pdf'. Without it, today's local date.\n"
                   "                       The evidence names every path relative to the\n"
                   "                       directory the run is started in, which is the\n"
                   "                       project root; there is no option naming another.\n"
                   "  --deviations=<path>  A further file of deviation records, in the\n"
                   "                       same shape a profile uses. For a project whose\n"
                   "                       negotiated plan is short and whose per-finding\n"
                   "                       records are many: the plan stays reviewable\n"
                   "                       while these churn beside it. Merged after the\n"
                   "                       plan's own, so a record here wins.\n"
                   "  --jobs=<n>           Parse at most n translation units at once.\n"
                   "                       Defaults to the machine\'s core count, which is\n"
                   "                       the fastest setting -- this is for asking for\n"
                   "                       LESS: a run inside \'make -jN\', or a shared CI\n"
                   "                       runner where taking every core is antisocial.\n"
                   "                       Compilation-database runs only.\n"
                   "  -h, --help           Show this help.\n\n"
                   "Naming sources directly:\n"
                   "  Several files given together are analysed as one program, so the\n"
                   "  whole-program rules run exactly as they do from a compilation\n"
                   "  database. Two things this form cannot do, both silent:\n"
                   "   * One command line for every file. Where a project's units need\n"
                   "     different flags - a per-directory define, a generated include\n"
                   "     path - the findings are wrong rather than merely missing, and\n"
                   "     nothing here can detect that. Use a compilation database.\n"
                   "   * --recursive has to guess which files the build compiles, and a\n"
                   "     wrong guess makes the whole-program rules wrong rather than\n"
                   "     merely noisy. Measured on Lua: the walk picks up an\n"
                   "     amalgamation that #includes every other source, which loses 19\n"
                   "     genuine Rule 8.9 findings and manufactures a Rule 8.6 one.\n"
                   "     Nothing reports an error when that happens.\n"
                   "  Analysing one file alone withholds the rules that answer from the\n"
                   "  absence of a reference in another file (2.3, 2.4, 2.8, 8.7, 8.9);\n"
                   "  they would otherwise call every symbol the rest of the program uses\n"
                   "  unused. A warning names them when it happens. Of 2.8 only the half\n"
                   "  about an object with linkage is withheld: an object declared in a\n"
                   "  block is still reported, and the evidence counts those findings\n"
                   "  under a guideline it marks not checked.\n\n"
                   "Path filters:\n"
                   "  --exclude and --no-report each take either a wildcard glob ('*'\n"
                   "  matches any run of characters, separators included; '?' matches\n"
                   "  one) or a plain path. A path naming a directory covers everything\n"
                   "  beneath it at any depth; a path naming a file covers that file.\n"
                   "  Either separator works. A path that is not on disk warns.\n\n"
                   "Ignoring rules:\n"
                   "  Rule selection is the profile's job -- see below. The\n"
                   "  '.envy-astignore' file was withdrawn: a plan may Disapply only an\n"
                   "  Advisory guideline, which is what MISRA permits, while an ignore\n"
                   "  list could silence a Required one with no rationale recorded\n"
                   "  anywhere. A tool whose exit code is a compliance verdict should\n"
                   "  not offer a way to make that verdict true by deleting the\n"
                   "  evidence.\n\n"
                   "Profiles:\n"
                   "  A profile is a MISRA guideline re-categorization plan, not a\n"
                   "  bundle of rule IDs. It re-categorizes guidelines - upward only,\n"
                   "  so a Required guideline can never be switched off and only an\n"
                   "  Advisory one may be Disapplied - and it records deviations:\n"
                   "  scoped, justified permissions to violate a guideline. A deviated\n"
                   "  finding stays in the report and stays counted, because that is\n"
                   "  the evidence an auditor asks for; an approved deviation stops it\n"
                   "  failing the build, an unapproved one does not.\n"
                   "  Shipped plans, all of them starting points to edit and to sign:\n"
                   "    strict    The standard as written. No re-categorization at all.\n"
                   "    embedded  Raises Rule 11.8, and records unsigned deviations for\n"
                   "              the pointer conversions register access needs.\n"
                   "    desktop   Disapplies the Advisory guidelines a hosted program has\n"
                   "              reason to, with the reasoning written in.\n\n"
                   "Exit codes:\n"
                   "  0  Analysis ran; the run satisfies the plan.\n"
                   "  1  Analysis ran; a Mandatory guideline was violated, or a\n"
                   "     Required one with no approved deviation covering it.\n"
                   "     Advisory findings are reported but never fail the build.\n"
                   "  2  Usage error, or a plan naming a re-categorization MISRA does\n"
                   "     not permit.\n"
                   "  3  Compilation database unreadable, a translation unit failed to\n"
                   "     parse or had its command line rejected by the compiler driver,\n"
                   "     a report could not be written, or the evidence did not add up.\n"
                   "     A run that failed to parse a unit still writes the evidence it\n"
                   "     was asked for, marked \"complete\": false and carrying no verdict.\n"
                << installation_exit_note;
        }

        void print_import_help()
        {
            std::cout << "envy-ast import - derive a compilation database from an MSBuild\n"
                         "                project or solution.\n\n"
                         "Usage:\n"
                         "  envy-ast import <path.vcxproj|path.sln> [--config=<name>]\n"
                         "            [--platform=<name>] [--out=<path>]\n\n"
                         "Flags:\n"
                         "  --config=<name>      Configuration to take settings from, e.g.\n"
                         "                       Release. Defaults to the first Release the\n"
                         "                       project offers, or its first configuration.\n"
                         "  --platform=<name>    Platform to take settings from, e.g. x64.\n"
                         "  --out=<path>         Where to write the database. Defaults to\n"
                         "                       'compile_commands.json' beside the project.\n"
                         "  -h, --help           Show this help.\n\n"
                         "Why this writes a file instead of analysing:\n"
                         "  So that what was derived can be read before it is believed. A\n"
                         "  wrong file list does not make the whole-program rules quieter,\n"
                         "  it makes them wrong -- on Lua a bad list loses 40 genuine\n"
                         "  findings and manufactures one. Open the database, check the\n"
                         "  file count and the include paths, then run:\n"
                         "    envy-ast analyse --compile-db=compile_commands.json\n\n"
                         "What is read, and what is not:\n"
                         "  Read: ClCompile sources, AdditionalIncludeDirectories (-I),\n"
                         "  ExternalIncludeDirectories (-isystem), PreprocessorDefinitions,\n"
                         "  LanguageStandard(_C), AdditionalOptions (/D /I /U only), the\n"
                         "  properties the project defines, and per-file overrides of any\n"
                         "  of these.\n"
                         "  Imported .props files ARE followed, in document order, so a\n"
                         "  property sheet holding your real settings is read. Nested sheets,\n"
                         "  paths built from properties, and $(MSBuildThisFileDirectory) all\n"
                         "  work; cycles and missing files are reported rather than followed.\n"
                         "  NOT read: anything else MSBuild can do -- targets, tasks, item\n"
                         "  transforms, property functions. This is a reader, not an\n"
                         "  evaluator. Whatever it could not follow is named on stderr, and\n"
                         "  that list is the difference between a database that describes\n"
                         "  your build and one that merely parses.\n\n"
                         "Third-party headers:\n"
                         "  MSVC puts every include path in /I, so unless the project sets\n"
                         "  ExternalIncludeDirectories, vendor headers arrive as your own\n"
                         "  code and get reported on. The follow-up is:\n"
                         "    envy-ast analyse --compile-db=<db> --no-report=\"*/vendor/*\"\n"
                         "  Measured on envy-ast itself: with vendor headers as -I a probe\n"
                         "  reports 55 133 findings instead of 1 003, 98 % of them inside\n"
                         "  headers the project did not write.\n\n"
                         "Exit codes:\n"
                         "  0  A database was written.\n"
                         "  2  Usage error: the path is not there, the file is not a\n"
                         "     project, the configuration does not exist, or nothing in\n"
                         "     it is compiled. Every way importing fails is a statement\n"
                         "     about the input, so none of them is exit 3.\n"
                         "  3  The database could not be written.\n"
                      << installation_exit_note;
        }

        void print_rules_help()
        {
            // The figures come from the compiled sets rather than from literals: a
            // literal here said 366 from 2026-09-05, when the 367th detector was
            // built, until 2026-09-25.
            const size_t detected    = detected_count();
            const size_t not_checked = not_checked_count();

            std::cout
                << "envy-ast rules - list the guidelines this installation checks.\n\n"
                   "Usage:\n"
                   "  envy-ast rules [--format=json] [--profile=<name|path>]\n\n"
                   "  Prints what envy-ast actually detects, not what it has catalogued.\n"
                   "  The two differ: "
                << (detected + not_checked) << " guidelines are catalogued and " << detected
                << " have a\n"
                   "  detector; the rest are declined, unreachable on this toolchain, or\n"
                   "  want an analysis the analyser does not perform. Answering the\n"
                   "  catalogued number to 'what does this tool check' would overstate\n"
                   "  it by "
                << not_checked
                << ".\n\n"
                   "  Nor is the catalog the whole of the standards. MISRA C:2025\n"
                   "  publishes "
                << published_scope(RuleLanguage::C).published << " guidelines, and "
                << published_scope(RuleLanguage::C).uncatalogued.size()
                << " of its directives are not\n"
                   "  catalogued at all: process or documentation directives no source\n"
                   "  file can answer, and directives that ask for whole-program value,\n"
                   "  taint or concurrency analysis. MISRA C++:2023 publishes "
                << published_scope(RuleLanguage::CPlusPlus).published
                << ",\n"
                   "  all catalogued.\n\n"
                   "Flags:\n"
                   "  --format=json    Machine-readable, on stdout. Without it, a table\n"
                   "                   for a person.\n"
                   "  --profile=<name|path>\n"
                   "                   Show the categories THIS project judges by. Where\n"
                   "                   a plan moved a guideline, the standard's own\n"
                   "                   category comes too, so a reader can tell the\n"
                   "                   project's decision from the standard's text.\n"
                   "  -h, --help       Show this help.\n\n"
                   "For a machine:\n"
                   "  With --format=json, stdout carries the JSON and nothing else;\n"
                   "  every diagnostic goes to stderr. Check the exit code before\n"
                   "  parsing: a refused command prints nothing on stdout.\n\n"
                   "Exit codes:\n"
                   "  0  Printed.\n"
                   "  2  Usage error.\n"
                   "  3  The rule catalog could not be read.\n"
                << installation_exit_note;
        }

        void print_describe_help()
        {
            std::cout
                << "envy-ast describe - say what this project is, without analysing it.\n\n"
                   "Usage:\n"
                   "  envy-ast describe <path> [--format=json] [-r]\n"
                   "  envy-ast describe <project.vcxproj|solution.sln> [--config=<name>]\n"
                   "                                             [--platform=<name>]\n\n"
                   "  <path> is a compile_commands.json, a .vcxproj, a .sln, a source\n"
                   "  file, or a directory. Nothing is parsed and nothing is written:\n"
                   "  the command reports how many translation units there are and\n"
                   "  which languages they are written in, which are the two things a\n"
                   "  caller outside this process cannot work out for itself.\n\n"
                   "  The language of a unit is decided the way analyse decides it - a\n"
                   "  '-x' flag when the build states one, and otherwise Clang's own\n"
                   "  driver table. A build that compiles a .c as C++ is therefore read\n"
                   "  correctly, which no test of the extension would manage.\n\n"
                   "  It also names the source root: for a database, the deepest\n"
                   "  directory holding every entry's source file, each resolved\n"
                   "  against its entry's 'directory'; for a folder, the folder; for a\n"
                   "  source file, a .vcxproj or a .sln, the directory it is in. Empty\n"
                   "  when a database cannot be read or its sources share no\n"
                   "  directory. It is the directory a project's records are best\n"
                   "  kept in - analyse itself still treats the directory it is\n"
                   "  started in as the project root.\n\n"
                   "Flags:\n"
                   "  --format=json    Machine-readable, on stdout. Without it, a few\n"
                   "                   lines for a person.\n"
                   "  -r, --recursive  Walk a directory for translation units. Without\n"
                   "                   it a directory is a usage error, for the reason\n"
                   "                   analyse gives: a guessed file list is a different\n"
                   "                   program from the one that is built.\n"
                   "  --config=<name>  Which MSBuild configuration to read, e.g. Release.\n"
                   "  --platform=<name>\n"
                   "                   Which MSBuild platform to read, e.g. x64.\n"
                   "  -h, --help       Show this help.\n\n"
                   "For a machine:\n"
                   "  With --format=json, stdout carries the JSON and nothing else;\n"
                   "  every diagnostic goes to stderr. Check the exit code before\n"
                   "  parsing: a refused command prints nothing on stdout.\n\n"
                   "Exit codes:\n"
                   "  0  A description was produced, INCLUDING a negative one. 'This\n"
                   "     database cannot be read' and 'this project has no C in it' are\n"
                   "     the answers asked for, not failures to answer.\n"
                   "  2  Usage error: no path, a path that is not there, a directory\n"
                   "     without -r, an unknown flag.\n"
                << installation_exit_line;
        }

        /*
         *   R  ·  envy-ast describe -- what the analyser makes of a path.
         *
         *   Modelled on cmd_rules and NOT on cmd_analyse, deliberately: the identical
         *   "C++ catalog not loaded" note goes to stderr in one and to stdout in the
         *   other, and a note on stdout is a document a parser rejects. Everything this
         *   command says about the COMMAND goes to stderr; everything it says about the
         *   PROJECT goes in the document, where a caller reading one pipe still gets it.
         *
         *   It parses nothing and writes nothing. Both are load-bearing rather than
         *   economical -- the justification for the command is that it answers a question
         *   about a project without doing the thing the viewer is forbidden to do, and a
         *   describe that opened a syntax tree would be an analysis with another name.
         */
        /*
         *   Every path in the describe document is spelled one way.
         *
         *   `import` reports the paths it read in the platform's own separator and
         *   `std::filesystem` gives a forward-slashed form on request, so a document
         *   built from both carries two spellings of the same kind of thing. A contract
         *   with mixed separators is one a consumer has to normalise before it can
         *   compare anything, which is work this side should have done.
         */
        std::vector<std::string> forward_slashed(const std::vector<std::string>& paths)
        {
            std::vector<std::string> out;

            out.reserve(paths.size());

            for (const std::string& path : paths)
            {
                out.push_back(fs::path(path).generic_string());
            }

            return out;
        }

        int cmd_describe(const std::vector<std::string>& args)
        {
            if (wants_help(args))
            {
                print_describe_help();

                return exit_ok;
            }

            bool                     as_json   = false;
            bool                     recursive = false;
            std::string              configuration;
            std::string              platform;
            std::vector<std::string> inputs;

            for (const std::string& arg : args)
            {
                const Option option = split_option(arg);

                if (option.key == "--format")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "json", "describe");
                    }

                    if (option.value != "json")
                    {
                        return usage_error("unknown format \'" + option.value +
                                               "\'. The only machine format is json.",
                                           "Try \'envy-ast help describe\'.");
                    }

                    as_json = true;
                }
                else if ((option.key == "-r") || (option.key == "--recursive"))
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "describe");
                    }

                    recursive = true;
                }
                else if (option.key == "--config")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "name", "describe");
                    }

                    configuration = option.value;
                }
                else if (option.key == "--platform")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "name", "describe");
                    }

                    platform = option.value;
                }
                else if (!arg.empty() && (arg.front() == '-'))
                {
                    return usage_error("unknown flag \'" + arg + "\' for \'describe\'.",
                                       "Try \'envy-ast help describe\'.");
                }
                else
                {
                    inputs.push_back(arg);
                }
            }

            if (inputs.empty())
            {
                return usage_error("describe needs a path.",
                                   "envy-ast describe <path>\nTry \'envy-ast help describe\'.");
            }

            if (inputs.size() > 1U)
            {
                return usage_error("describe takes one path.",
                                   "Describe them one at a time.\nTry \'envy-ast help "
                                   "describe\'.");
            }

            std::error_code ec;
            const fs::path  given =
                fs::absolute(fs::path(inputs.front()), ec).lexically_normal();

            if (ec || !fs::exists(given, ec))
            {
                return usage_error("\'" + inputs.front() + "\' does not exist.",
                                   "Try \'envy-ast help describe\'.");
            }

            describe_out::DescribeDocument document;

            document.input = given.generic_string();

            // Lowercased because Windows does not care about the case of an extension
            // and a project named .VCXPROJ is the same project.
            std::string extension = given.extension().string();

            std::transform(extension.begin(), extension.end(), extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            const bool msbuild = (extension == ".vcxproj") || (extension == ".sln");

            // The EXTENSION and not the name: `--compile-db=` takes any path, and a
            // project that calls its database something else is describing the same
            // thing. Nothing named .json is a translation unit, so the test costs
            // nothing on the other side.
            const bool database = (extension == ".json");

            if (msbuild)
            {
                /*
                 *   import_msbuild derives the whole answer in memory;
                 *   write_compilation_database is a separate call and is deliberately not
                 *   made. A describe that wrote a compile_commands.json beside somebody's
                 *   project would repeat an old defect, where a replayed command wrote a
                 *   database into a reader's tree.
                 */
                const ImportResult imported =
                    import_msbuild(given.string(), configuration, platform);

                document.msbuild.configuration    = imported.configuration;
                document.msbuild.platform         = imported.platform;
                document.msbuild.available        = imported.available;
                document.msbuild.projects         = forward_slashed(imported.projects);
                document.msbuild.followed_imports = forward_slashed(imported.followed_imports);
                document.msbuild.unresolved_imports = imported.unresolved_imports;
                document.warnings                   = imported.warnings;

                // The project's directory, whether or not the import succeeds: it is
                // a fact about where the project file is, not about what it holds.
                document.source_root = given.parent_path().generic_string();

                if (imported.failed)
                {
                    document.problem = imported.error;
                }
                else
                {
                    document.readable = true;

                    std::vector<std::string> named;
                    named.reserve(imported.units.size());

                    for (const ImportedUnit& unit : imported.units)
                    {
                        named.push_back(unit.file);
                    }

                    const UnitSurvey survey = survey_sources(named);

                    document.units.total   = survey.total;
                    document.units.c       = survey.c;
                    document.units.cpp     = survey.cpp;
                    document.units.skipped = survey.skipped;
                }
            }
            else if (database)
            {
                const UnitSurvey survey = survey_compilation_database(given.string());

                document.readable      = survey.readable;
                document.problem       = survey.problem;
                document.source_root   = survey.source_root;
                document.units.total   = survey.total;
                document.units.c       = survey.c;
                document.units.cpp     = survey.cpp;
                document.units.skipped = survey.skipped;
            }
            else
            {
                std::vector<std::string> units;
                std::string              problem;

                if (!collect_translation_units(inputs, recursive, units, problem))
                {
                    return usage_error(problem, "Try \'envy-ast help describe\'.");
                }

                const UnitSurvey survey = survey_sources(units);

                document.readable      = true;
                document.units.total   = survey.total;
                document.units.c       = survey.c;
                document.units.cpp     = survey.cpp;
                document.units.skipped = survey.skipped;

                const bool folder = fs::is_directory(given, ec);
                fs::path   where  = folder ? given : given.parent_path();

                // `dir/` normalises to itself, trailing separator and all; the
                // directory is named without it, as every other root here is.
                if (!where.has_filename() && where.has_relative_path())
                {
                    where = where.parent_path();
                }

                document.source_root = where.generic_string();

                if (folder)
                {
                    // The same warning the -r run itself prints, and for the same reason:
                    // the list came from a walk rather than from the build, so it is a
                    // guess at the program rather than a statement of it.
                    document.warnings.emplace_back(
                        "this file list came from walking the directory, not from a build; "
                        "a unit the build does not compile, or one it compiles and this "
                        "walk did not find, makes the whole-program rules answer about a "
                        "program that does not exist");
                }
            }

            if (as_json)
            {
                std::string buffer;

                if (glz::write_json(document, buffer))
                {
                    std::cerr << "error: the description could not be rendered.\n";

                    return exit_error;
                }

                std::cout << buffer;

                return exit_ok;
            }

            std::cout << document.input << "\n\n";

            if (!document.readable)
            {
                std::cout << "  Not readable: " << document.problem << "\n";
            }
            else
            {
                std::cout << "  " << document.units.total
                          << " translation unit(s): " << document.units.c << " C, "
                          << document.units.cpp << " C++";

                if (document.units.skipped != 0U)
                {
                    std::cout << ", " << document.units.skipped << " skipped (neither)";
                }

                std::cout << "\n";
            }

            if (!document.source_root.empty())
            {
                std::cout << "  source root: " << document.source_root << "\n";
            }

            if (!document.msbuild.projects.empty())
            {
                std::cout << "  configuration " << document.msbuild.configuration << "|"
                          << document.msbuild.platform << ", "
                          << document.msbuild.projects.size() << " project(s), "
                          << document.msbuild.followed_imports.size()
                          << " property sheet(s) followed\n";
            }

            for (const std::string& warning : document.warnings)
            {
                std::cout << "  warning: " << warning << "\n";
            }

            for (const std::string& unresolved : document.msbuild.unresolved_imports)
            {
                std::cout << "  not followed: " << unresolved << "\n";
            }

            return exit_ok;
        }

        int cmd_rules(const std::vector<std::string>& args)
        {
            if (wants_help(args))
            {
                print_rules_help();
                return exit_ok;
            }

            bool        as_json = false;
            std::string profile_argument;

            for (const std::string& arg : args)
            {
                const Option option = split_option(arg);

                if (option.key == "--format")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "json", "rules");
                    }

                    if (option.value != "json")
                    {
                        return usage_error("unknown format \'" + option.value +
                                               "\'. The only machine format is json.",
                                           "Try \'envy-ast help rules\'.");
                    }

                    as_json = true;
                }
                else if (option.key == "--profile")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "name|path", "rules");
                    }

                    profile_argument = option.value;
                }
                else
                {
                    return usage_error("unknown flag \'" + arg + "\' for \'rules\'.",
                                       "Try \'envy-ast help rules\'.");
                }
            }

            Catalog catalog;

            if (!catalog.load_from_file(default_catalog_path()))
            {
                std::cerr << "error: the rule catalog could not be loaded (rules.json is "
                             "missing or malformed).\n";
                return exit_error;
            }

            const std::string cpp_catalog = default_cpp_catalog_path();

            if (!cpp_catalog.empty() && !catalog.append_from_file(cpp_catalog))
            {
                // stderr, not stdout: with --format=json the standard output is the
                // document and nothing else may be written to it.
                std::cerr << "note: the C++ rule catalog (rules_cpp.json) was not loaded; "
                             "this list covers MISRA C only.\n";
            }

            /*
             *   The plan is applied to a copy, exactly as `analyse` applies it, so the
             *   categories printed are the ones this project judges by. Without it the
             *   list states the standard, which is a different and equally true answer
             *   to a different question.
             */
            Profile     profile;
            std::string plan_name;

            if (!profile_argument.empty())
            {
                bool              usage_failed = false;
                const std::string profile_path =
                    choose_profile_path(profile_argument, usage_failed);

                if (usage_failed)
                {
                    return exit_usage;
                }

                if (!prepare_profile(profile_path, catalog, profile))
                {
                    return exit_usage;
                }

                static_cast<void>(apply_profile(profile, catalog));
                plan_name = plan_label(profile);
            }

            /*
             *   **Only what is detected.** The catalog is a statement about the
             *   standard; this command answers what the product does, and the two
             *   differ by the guidelines declined outright, the two unreachable on the
             *   Microsoft C runtime and those wanting an analysis the analyser does not
             *   perform (catalog/undetected_reasons.inc). Printing the catalogued set
             *   here would overstate the product in the one conversation where that
             *   must not happen.
             */
            rules_out::RulesDocument document;

            document.profile = plan_name;

            std::vector<std::string> standards;
            rules_out::RuleOut       entry;

            for (const RuleInfo& rule : catalog.rules())
            {
                if (!is_detected(rule.id))
                {
                    continue;
                }

                entry                   = rules_out::RuleOut();
                entry.id                = rule.id;
                entry.standard_ref      = rule.standard_ref;
                entry.category          = rule.category;
                entry.analysis          = rule.analysis;
                entry.editions          = rule.editions;
                entry.description       = rule.description;
                entry.original_category = rule.original_category;

                const std::size_t space = rule.standard_ref.find(" Rule ");
                const std::size_t other = rule.standard_ref.find(" Dir ");
                const std::size_t cut   = (space != std::string::npos) ? space : other;

                if (cut != std::string::npos)
                {
                    const std::string standard = rule.standard_ref.substr(0U, cut);

                    if (std::find(standards.begin(), standards.end(), standard) ==
                        standards.end())
                    {
                        standards.emplace_back(standard);
                    }
                }

                document.rules.emplace_back(std::move(entry));
            }

            document.standards = standards;
            document.count     = static_cast<uint32_t>(document.rules.size());

            if (as_json)
            {
                std::string buffer;

                if (glz::write_json(document, buffer))
                {
                    std::cerr << "error: the rule list could not be rendered.\n";
                    return exit_error;
                }

                // Written through std::cout with no trailing formatting of its own: the
                // document is the whole of standard output.
                std::cout << buffer;
                return exit_ok;
            }

            // The human form. Deliberately terse -- the descriptions are what
            // --format=json is for, and a table carrying 375 paragraphs is unreadable.
            std::cout << "envy-ast detects " << document.count << " guideline(s)";

            if (!plan_name.empty())
            {
                std::cout << ", categorized by the plan '" << plan_name << "'";
            }

            std::cout << ".\n\n";

            for (const rules_out::RuleOut& one : document.rules)
            {
                std::cout << one.id << "  " << one.category;

                if (!one.original_category.empty())
                {
                    std::cout << " (the standard says " << one.original_category << ")";
                }

                std::cout << "  " << one.standard_ref << "\n";
            }

            return exit_ok;
        }

        int cmd_init(const std::vector<std::string>& args)
        {
            if (wants_help(args))
            {
                print_init_help();
                return exit_ok;
            }

            std::string project   = ".";
            bool        have_path = false;
            bool        force     = false;

            for (const std::string& arg : args)
            {
                const Option option = split_option(arg);

                if (option.key == "--force")
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "init");
                    }

                    force = true;
                }
                else if (!arg.empty() && arg[0] == '-')
                {
                    return usage_error("unknown flag '" + arg + "' for 'init'.",
                                       "Try 'envy-ast help init'.");
                }
                else if (!have_path)
                {
                    project   = arg;
                    have_path = true;
                }
                else
                {
                    return usage_error("unexpected argument '" + arg + "'.",
                                       "Try 'envy-ast help init'.");
                }
            }

            const std::string dir = (fs::path(project) / ".envy-ast").string();
            const fs::path    cfg = fs::path(dir) / "config.json";
            if (fs::exists(cfg) && !force)
            {
                std::cerr << "error: envy-ast is already initialised in '" << project
                          << "' (use --force to overwrite).\n";
                return exit_error;
            }
            if (!write_config(dir, default_config()))
            {
                std::cerr << "error: failed to write configuration to '" << dir << "'.\n";
                return exit_error;
            }
            std::cout << "Initialised envy-ast in " << dir << "\n";
            return exit_ok;
        }

        /*
         *   A run asking for the evidence deletes the last
         *   run's before anything else can end this one.
         *
         *   Read off the raw arguments, because it has to happen before the catalog
         *   is loaded -- a catalog that fails to load ends the run with exit 3 before
         *   any option is parsed, and the previous run's document would otherwise sit
         *   beside that failure looking like its result (the viewer trusts a file's
         *   existence). For the same reason it is called from run_cli, before the
         *   command itself. Only the '=' spellings are honoured; anything else is
         *   refused by the full parse later, which by then has nothing of this run's
         *   to leave behind.
         *
         *   **A file that cannot be deleted ends the run here, with exit 3.** On
         *   Windows a document held open by a viewer that does not share deletion
         *   survives `remove`, and a run carrying on beside it would end -- failing
         *   to rename its own PDF over the held one -- with exit 3 and the previous
         *   issue's document in --out: exactly the pairing only an incomplete
         *   run's own evidence may produce. Refused here, before
         *   anything else is written, the run leaves the other reports untouched
         *   and says which file is in the way.
         *
         *   @return The exit code to end the run with, or -1 to carry on.
         */
        int remove_stale_evidence(const std::vector<std::string>& args)
        {
            std::string formats;
            std::string out;
            Option      option;

            for (const std::string& arg : args)
            {
                if (arg == "--")
                {
                    break;
                }

                option = split_option(arg);

                if ((option.key == "--format") && option.has_value)
                {
                    formats = option.value;
                }
                else if ((option.key == "--out") && option.has_value)
                {
                    out = option.value;
                }
            }

            const std::vector<std::string> named = split_csv(formats);

            if (out.empty() ||
                ((std::find(named.begin(), named.end(), "evidence") == named.end()) &&
                 (std::find(named.begin(), named.end(), "pdf") == named.end())))
            {
                return -1;
            }

            const char* const names[] = { "envy-ast-evidence.json", "envy-ast-evidence.pdf" };

            fs::path        file;
            fs::file_status status;
            std::error_code ec;

            for (const char* name : names)
            {
                file = fs::path(out) / name;

                fs::remove(file, ec);

                // Asked again rather than read off remove's error: what matters is
                // whether the file is still there. Only "not found" says it is gone
                // -- status sets the error for that answer too -- and a status that
                // cannot be read at all is counted as a file that may be there.
                status = fs::status(file, ec);

                if (status.type() != fs::file_type::not_found)
                {
                    std::cerr << "error: the previous run's evidence '" << file.string()
                              << "' could not be deleted; it is probably open in another "
                                 "program. This run would leave it beside its own result, so "
                                 "it stops here. Close it and run again.\n";
                    return exit_error;
                }
            }

            return -1;
        }

        /*
         *   `--issue=`: a positive whole number, read strictly. "01" is refused with
         *   "0" and "x": a number printed beside a signature is not interpreted.
         */
        bool parse_issue(const std::string& text, uint32_t& issue)
        {
            issue = 0U;

            if (text.empty() || (text.size() > 9U) || (text.front() == '0') ||
                (text.find_first_not_of("0123456789") != std::string::npos))
            {
                return false;
            }

            issue = static_cast<uint32_t>(std::stoul(text));

            return issue > 0U;
        }

        /*
         *   `--report-date=` has the shape dd-mm-yyyy: two digits, a dash, two, a dash,
         *   four. Asked apart from whether it is a real date so that the refusal can
         *   say which of the two it is.
         */
        bool has_dmy_shape(const std::string& text)
        {
            std::size_t i = 0U;

            if (text.size() != 10U)
            {
                return false;
            }

            for (i = 0U; i < text.size(); ++i)
            {
                if ((i == 2U) || (i == 5U))
                {
                    if (text[i] != '-')
                    {
                        return false;
                    }
                }
                else if ((text[i] < '0') || (text[i] > '9'))
                {
                    return false;
                }
            }

            return true;
        }

        /*
         *   The PDF rendering of the evidence (Phases 6 and 7: the whole document,
         *   from the model and the JSON's digest).
         *
         *   Rendered in memory, before either evidence file is written: a document
         *   that cannot be set -- a label no face can draw, a line that does not add
         *   up, text that does not fit -- fails HERE, and the run exits 3 with
         *   neither file on disk.
         *
         *   ENVY_AST_EVIDENCE_TRACE=<file> writes the box registry the page was
         *   checked against: one line per placed run of text. Diagnostic, in the
         *   spirit of the viewer's ENVY_AST_UI_PROBE, and what the tests read instead
         *   of parsing the PDF; failing to write it costs a warning and nothing else.
         */
        bool render_evidence_pdf(const ComplianceEvidence& evidence, const Date& issue_date,
                                 uint32_t issue, const std::string& json, std::string& pdf,
                                 std::string& problem)
        {
            EvidencePdfInputs inputs;
            EvidencePdf       rendered;

            inputs.evidence        = &evidence;
            inputs.json_sha256     = sha256_hex_of_text(json);
            inputs.issue_date      = issue_date;
            inputs.issue           = issue;
            inputs.fonts_directory = pdf::fonts_directory();

            if (!compose_evidence_pdf(inputs, rendered, problem))
            {
                return false;
            }

            pdf = std::move(rendered.bytes);

            const char* const trace = std::getenv("ENVY_AST_EVIDENCE_TRACE");

            if ((trace != nullptr) && (*trace != '\0'))
            {
                std::ofstream file(trace, std::ios::binary | std::ios::trunc);

                file << rendered.trace;

                if (!file)
                {
                    std::cerr << "warning: could not write the layout trace to '" << trace
                              << "'.\n";
                }
            }

            return true;
        }

        /*
         *   The faces a pdf run will load, checked before any source is read. They
         *   ship in fonts/ beside the executable and nowhere else, and their
         *   absence is exit 3, naming where they were looked for.
         */
        int check_evidence_fonts()
        {
            const std::string directory = pdf::fonts_directory();
            const fs::path    expected =
                fs::path(installation_directory().empty() ? std::string(".")
                                                          : installation_directory()) /
                "fonts";
            std::error_code ec;

            if (directory.empty())
            {
                std::cerr << "error: the evidence PDF needs its fonts, and '"
                          << expected.string()
                          << "' does not exist. They ship beside the executable and are looked "
                             "for nowhere else.\n";
                return exit_error;
            }

            for (const std::string& file : pdf::shipped_font_files())
            {
                if (!fs::is_regular_file(fs::path(directory) / file, ec))
                {
                    std::cerr << "error: the evidence PDF needs '"
                              << (fs::path(directory) / file).string()
                              << "', which does not exist.\n";
                    return exit_error;
                }
            }

            return exit_ok;
        }

        int cmd_analyse(const std::vector<std::string>& args)
        {
            if (wants_help(args))
            {
                print_analyse_help();
                return exit_ok;
            }

            // Load the rule catalog from rules.json up front; fail loudly rather than
            // emit blank-metadata findings if it is missing or malformed.
            Catalog catalog;
            if (!catalog.load_from_file(default_catalog_path()))
            {
                std::cerr << "error: the rule catalog could not be loaded (rules.json is "
                             "missing or malformed).\n";
                return exit_error;
            }

            // The MISRA C++:2023 half, appended into the same catalog: one ID space, so
            // a lookup by rule ID stays a single lookup and a rule ID keeps meaning
            // one thing. Its absence is *not* an error — it is a C-only entitlement, and
            // a C project analysed without it behaves exactly as before. A C++ unit
            // analysed without it produces findings the metadata check would then have
            // to explain, so say so once rather than leave it to be inferred.
            const std::string cpp_catalog = default_cpp_catalog_path();
            if (!cpp_catalog.empty() && !catalog.append_from_file(cpp_catalog))
            {
                std::cout << "note: the C++ rule catalog (rules_cpp.json) was not loaded; "
                             "C++ translation units will produce no findings.\n";
            }

            std::string              compile_db;
            std::string              boolean_type;
            std::string              profile_argument;
            std::string              deviations_path;
            std::string              formats_argument;
            uint32_t                 jobs = 0U;
            std::string              report_dir;
            bool                     save                 = false;
            bool                     recursive            = false;
            bool                     incremental          = false;
            bool                     progress             = false;
            bool                     unused_header_macros = false;
            std::string              project_name;
            std::string              revision;
            std::string              issue_argument;
            std::string              report_date_argument;
            bool                     issue_given        = false;
            bool                     report_date_given  = false;
            bool                     revision_given     = false;
            bool                     project_name_given = false;
            std::vector<std::string> excludes;
            std::vector<std::string> no_report;
            std::vector<std::string> source_inputs; // paths named directly
            std::vector<std::string> clang_args;    // flags forwarded to the parser
            LanguageStandards        standards;     // one per language; see --std below

            for (std::size_t i = 0U; i < args.size(); ++i)
            {
                const std::string& arg = args[i];

                // Everything after a bare '--' is the compiler's, not ours. This is what
                // keeps the flag list below from having to grow forever: the common flags
                // are spelled out for discoverability, and anything else Clang accepts
                // goes through here untouched.
                if (arg == "--")
                {
                    for (std::size_t rest = i + 1U; rest < args.size(); ++rest)
                    {
                        clang_args.push_back(args[rest]);
                    }
                    break;
                }

                const Option option = split_option(arg);

                if ((arg == "-r") || (option.key == "--recursive"))
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "analyse");
                    }

                    recursive = true;
                }
                else if (arg == "-I")
                {
                    // The compiler spelling, kept exactly: every build script writes
                    // it this way, and it is the one place a separated value is right.
                    if (i + 1U >= args.size())
                    {
                        return usage_error("-I requires a directory.",
                                           "Try 'envy-ast help analyse'.");
                    }

                    clang_args.push_back("-I" + args[++i]);
                }
                else if (arg.rfind("-I", 0U) == 0U)
                {
                    clang_args.push_back(arg);
                }
                else if (option.key == "--include")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "dir", "analyse");
                    }

                    clang_args.push_back("-I" + option.value);
                }
                else if (arg == "-D")
                {
                    if (i + 1U >= args.size())
                    {
                        return usage_error("-D requires a macro definition.",
                                           "Try 'envy-ast help analyse'.");
                    }

                    clang_args.push_back("-D" + args[++i]);
                }
                else if (arg.rfind("-D", 0U) == 0U)
                {
                    clang_args.push_back(arg);
                }
                else if (option.key == "--define")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "macro", "analyse");
                    }

                    clang_args.push_back("-D" + option.value);
                }
                else if (arg.rfind("-std=", 0U) == 0U)
                {
                    // Refused, and it is the only compiler spelling that is.
                    //
                    // -I and -D pass through because they mean the same thing for
                    // every unit. A standard does not: forwarded as a compiler
                    // flag it reaches the C++ files as well, the parser reads C++
                    // AS C, and MISRA C rules then report on correct C++ -- a
                    // confident wrong answer rather than a weaker one. Measured:
                    // R017, R034, R054, R082 on a three-line C++ file, one of
                    // them Mandatory.
                    //
                    // --std says the same thing per language and is the whole
                    // point, so this is a redirection rather than a prohibition.
                    return usage_error(
                        "write --std=" + arg.substr(5U) + " rather than " + arg +
                            ". The two differ: --std is per language, so a tree holding both "
                            "is spelled --std=c11 --std=c++17 and every unit is parsed at the "
                            "one for its own language. Passed through as a compiler flag a C "
                            "standard reaches the C++ files too, and the parser then reads C++ "
                            "as C -- which reports MISRA C findings about correct C++. If that "
                            "really is what you want, everything after '--' is handed to the "
                            "parser unchanged.",
                        "Try 'envy-ast help analyse'.");
                }
                else if (option.key == "--std")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "standard", "analyse");
                    }

                    // Which language a standard names is written into the value,
                    // and is read rather than guessed at: there is no C standard
                    // whose name contains "++" and no C++ standard whose name does
                    // not. So one flag states both, and a mixed tree is spelled
                    // --std=c11 --std=c++17.
                    //
                    // It does not accumulate within a language. Giving two C
                    // standards is a mistake, and last-one-wins would carry it
                    // silently into a report -- the same reason a value-less
                    // option is refused rather than assumed.
                    const bool   for_cpp = option.value.find("++") != std::string::npos;
                    std::string& slot    = for_cpp ? standards.cxx : standards.c;

                    if (!slot.empty())
                    {
                        return usage_error(
                            "--std was given twice for the same language: '" + slot +
                                "' and '" + option.value +
                                "'. One standard per language; a tree holding both "
                                "takes both, as --std=c11 --std=c++17.",
                            "Try 'envy-ast help analyse'.");
                    }

                    slot = option.value;
                }
                else if (option.key == "--target")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "triple", "analyse");
                    }

                    clang_args.push_back("--target=" + option.value);
                }
                else if (!arg.empty() && (arg.front() != '-'))
                {
                    source_inputs.push_back(arg);
                }
                else if (option.key == "--compile-db")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "path", "analyse");
                    }

                    compile_db = option.value;
                }
                else if (option.key == "--exclude")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "path|glob", "analyse");
                    }

                    excludes.push_back(option.value);
                }
                else if (option.key == "--no-report")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "path|glob", "analyse");
                    }

                    no_report.push_back(option.value);
                }
                else if (option.key == "--format")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "list", "analyse");
                    }

                    formats_argument = option.value;
                }
                else if (option.key == "--out")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "dir", "analyse");
                    }

                    report_dir = option.value;
                }
                else if (option.key == "--deviations")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "path", "analyse");
                    }

                    deviations_path = option.value;
                }
                else if (option.key == "--profile")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "name|path", "analyse");
                    }

                    profile_argument = option.value;
                }
                else if (option.key == "--boolean-type")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "typedef", "analyse");
                    }

                    boolean_type = option.value;
                }
                else if (option.key == "--jobs")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "count", "analyse");
                    }

                    // Parsed strictly: "--jobs=eight" and "--jobs=0" are mistakes worth
                    // naming, not requests to be interpreted. std::stoul would accept
                    // "8x" and a negative would wrap to something enormous.
                    if (option.value.find_first_not_of("0123456789") != std::string::npos)
                    {
                        return usage_error("--jobs takes a positive whole number.",
                                           "Try \'envy-ast help analyse\'.");
                    }

                    const unsigned long requested = std::stoul(option.value);

                    if ((requested == 0UL) || (requested > 1024UL))
                    {
                        return usage_error("--jobs must be between 1 and 1024.",
                                           "Try \'envy-ast help analyse\'.");
                    }

                    jobs = static_cast<uint32_t>(requested);
                }
                else if (option.key == "--incremental")
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "analyse");
                    }

                    incremental = true;
                }
                else if (option.key == "--progress")
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "analyse");
                    }

                    progress = true;
                }
                else if (option.key == "--unused-header-macros")
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "analyse");
                    }

                    unused_header_macros = true;
                }
                else if (option.key == "--save")
                {
                    if (option.has_value)
                    {
                        return takes_no_value(option.key, "analyse");
                    }

                    save = true;
                }
                else if (option.key == "--project-name")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "text", "analyse");
                    }

                    project_name       = option.value;
                    project_name_given = true;
                }
                else if (option.key == "--revision")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "text", "analyse");
                    }

                    revision       = option.value;
                    revision_given = true;
                }
                else if (option.key == "--issue")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "n", "analyse");
                    }

                    issue_argument = option.value;
                    issue_given    = true;
                }
                else if (option.key == "--report-date")
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key, "dd-mm-yyyy", "analyse");
                    }

                    report_date_argument = option.value;
                    report_date_given    = true;
                }
                else
                {
                    return usage_error("unknown flag '" + arg + "' for 'analyse'.",
                                       "Try 'envy-ast help analyse'.");
                }
            }

            // The two ways in are alternatives, not layers. A compilation database
            // already states the flags for every unit, so a -I or --std beside it would
            // either be ignored or silently disagree with the build — both worse than
            // saying so.
            if (!compile_db.empty() && !source_inputs.empty())
            {
                return usage_error("--compile-db and a source path are alternatives; "
                                   "give one or the other.",
                                   "Try 'envy-ast help analyse'.");
            }

            // --std is checked here as well as through clang_args, because it stopped
            // travelling in clang_args when it became per-language: without this line
            // '--compile-db=x --std=c11' would be accepted and the standard ignored,
            // which is the quiet kind of wrong this guard exists to prevent.
            if (!compile_db.empty() &&
                (!clang_args.empty() || !standards.c.empty() || !standards.cxx.empty()))
            {
                return usage_error("compiler flags cannot be combined with --compile-db, "
                                   "which already carries the flags for every unit.",
                                   "Try 'envy-ast help analyse'.");
            }

            if (compile_db.empty() && source_inputs.empty())
            {
                return usage_error("nothing to analyse: give a source path, or "
                                   "--compile-db=<path>.",
                                   "Try 'envy-ast help analyse'.");
            }

            std::vector<std::string> source_files;
            if (!source_inputs.empty())
            {
                std::string problem;
                if (!collect_translation_units(source_inputs, recursive, source_files, problem))
                {
                    return usage_error(problem, "Try 'envy-ast help analyse'.");
                }

                if (source_files.empty())
                {
                    return usage_error("no C or C++ sources found under the given path(s).",
                                       "Try 'envy-ast help analyse'.");
                }
            }

            // The guideline re-categorization plan, resolved and checked before any
            // source is read: a plan MISRA does not permit is a usage error, and
            // reporting it after a three-second analysis would be reporting it late.
            Profile profile;
            bool    profile_usage_failed = false;
            // Checked here rather than after the analysis: a run that is going to
            // refuse to write its report should refuse before spending the parse,
            // which on a large project is minutes.
            const std::vector<std::string> report_formats = split_csv(formats_argument);

            for (const std::string& format : report_formats)
            {
                if ((format != "html") && (format != "sarif") && (format != "metrics") &&
                    (format != "evidence") && (format != "pdf"))
                {
                    return usage_error("unknown format '" + format +
                                           "'. Expected html, sarif, metrics, evidence or pdf.",
                                       "Try 'envy-ast help analyse'.");
                }
            }

            if (!report_formats.empty() && report_dir.empty())
            {
                return usage_error("--format also needs --out=<dir>.",
                                   "Try 'envy-ast help analyse'.");
            }

            if (report_formats.empty() && !report_dir.empty())
            {
                return usage_error("--out has nothing to write without --format.",
                                   "Try 'envy-ast help analyse'.");
            }

            const auto names_format = [&report_formats](const char* format)
            {
                return std::find(report_formats.begin(), report_formats.end(), format) !=
                       report_formats.end();
            };

            const bool wants_sarif    = names_format("sarif");
            const bool wants_evidence = names_format("evidence");
            const bool wants_pdf      = names_format("pdf");

            /*
             *   The evidence refusals, all before a source is read.
             *
             *   Name every format you want in one run: the evidence is identified by
             *   the SARIF's digest, so a document whose SARIF was never written
             *   identifies nothing, and the PDF is the rendering of the JSON a machine
             *   checks it against. The issue options describe an issue of the PDF, and
             *   the project's name and the revision are printed on the evidence and
             *   nowhere else.
             */
            if ((wants_evidence || wants_pdf) && !wants_sarif)
            {
                return usage_error("'" + std::string(wants_evidence ? "evidence" : "pdf") +
                                       "' needs 'sarif' in the same --format: the evidence "
                                       "carries the SARIF's digest. Write "
                                       "--format=sarif,evidence" +
                                       std::string(wants_pdf ? ",pdf" : "") + ".",
                                   "Try 'envy-ast help analyse'.");
            }

            if (wants_pdf && !wants_evidence)
            {
                return usage_error("'pdf' needs 'evidence' in the same --format: the PDF is "
                                   "the rendering of envy-ast-evidence.json. Write "
                                   "--format=sarif,evidence,pdf.",
                                   "Try 'envy-ast help analyse'.");
            }

            if (report_date_given && !wants_pdf)
            {
                return usage_error("--report-date needs 'pdf' in --format: it is the date of "
                                   "an issue of the PDF, and nothing else carries one.",
                                   "Try 'envy-ast help analyse'.");
            }

            if (issue_given && !wants_pdf)
            {
                return usage_error("--issue needs 'pdf' in --format: it numbers an issue of "
                                   "the PDF, and nothing else carries one.",
                                   "Try 'envy-ast help analyse'.");
            }

            if (revision_given && !wants_evidence)
            {
                return usage_error("--revision needs 'evidence' in --format: it is printed on "
                                   "the evidence and nowhere else.",
                                   "Try 'envy-ast help analyse'.");
            }

            if (project_name_given && !wants_evidence)
            {
                return usage_error("--project-name needs 'evidence' in --format: it is printed "
                                   "on the evidence and nowhere else.",
                                   "Try 'envy-ast help analyse'.");
            }

            Date issue_date;

            if (report_date_given)
            {
                if (!has_dmy_shape(report_date_argument))
                {
                    return usage_error("--report-date '" + report_date_argument +
                                           "' is not a date in the form dd-mm-yyyy; write, "
                                           "for example, --report-date=23-09-2026.",
                                       "Try 'envy-ast help analyse'.");
                }

                if (!parse_report_date(report_date_argument, issue_date))
                {
                    return usage_error("--report-date '" + report_date_argument +
                                           "' is not a real calendar date.",
                                       "Try 'envy-ast help analyse'.");
                }
            }

            uint32_t issue = 0U;

            if (issue_given && !parse_issue(issue_argument, issue))
            {
                return usage_error("--issue '" + issue_argument +
                                       "' is not a positive whole number; write, for "
                                       "example, --issue=1.",
                                   "Try 'envy-ast help analyse'.");
            }

            // The issue date, read once and only when a PDF will carry it: the JSON
            // carries no date, so a run without `pdf` reads no clock.
            if (wants_pdf && !report_date_given &&
                !local_date(issue_date.year, issue_date.month, issue_date.day))
            {
                std::cerr << "error: the local date could not be read for the evidence "
                             "document; name it with --report-date=dd-mm-yyyy.\n";
                return exit_error;
            }

            // The fonts, before any source is read.
            if (wants_pdf)
            {
                const int fonts = check_evidence_fonts();

                if (fonts != exit_ok)
                {
                    return fonts;
                }
            }

            const std::string profile_path =
                choose_profile_path(profile_argument, profile_usage_failed);

            if (profile_usage_failed)
            {
                return exit_usage;
            }

            if (!profile_path.empty())
            {
                if (!prepare_profile(profile_path, catalog, profile))
                {
                    return exit_usage;
                }

                // Applied to the catalog, and that is the whole mechanism: from here on
                // the severity mapping, the disapplied gate in both reporting layers,
                // the SARIF descriptors and the exit code all read the revised category
                // without knowing a plan exists.
                const uint32_t moved = apply_profile(profile, catalog);

                uint32_t approved = 0U;
                for (const Deviation& deviation : profile.deviations)
                {
                    if (is_approved(deviation))
                    {
                        ++approved;
                    }
                }

                std::cout << "Guideline re-categorization plan: " << plan_label(profile) << " ("
                          << profile_path << ")\n";
                std::cout << "Re-categorized " << moved << " guideline(s); "
                          << profile.deviations.size() << " deviation record(s), " << approved
                          << " approved.\n";
            }

            /*
             *   A separate file of deviation records, merged into the plan.
             *
             *   **One schema, optionally two files.** The negotiated plan is a short
             *   document two organisations agreed at project start and change rarely;
             *   per-finding records may be hundreds and change every sprint. Keeping
             *   them apart lets the first stay reviewable without stopping the second.
             *   They are the same records, validated by the same code, so there is one
             *   concept and not two.
             *
             *   Appended after the plan's own, which puts them last and therefore
             *   winning — the same precedence that lets a project's signed record
             *   replace an inherited unsigned one.
             *
             *   It works with no plan at all: deviations are the commoner artefact, and
             *   a project may have records to make before it has a plan to make them in.
             */
            if (!deviations_path.empty())
            {
                Profile     extra;
                std::string error;

                if (!load_profile(deviations_path, extra, error))
                {
                    return usage_error("could not read the deviations file '" +
                                           deviations_path + "': " + error,
                                       "Try 'envy-ast help analyse'.");
                }

                if (!extra.recategorize.empty())
                {
                    return usage_error("the deviations file '" + deviations_path +
                                           "' re-categorizes guidelines; that belongs in the "
                                           "plan, where it can be read as one document.",
                                       "Try 'envy-ast help analyse'.");
                }

                // Remembering where the file's records begin, so the merged plan can
                // still say which document each record was written in.
                merge_deviations_file(profile, deviations_path, extra.deviations);

                ProfileDiagnostics diagnostics;

                /*
                 *   The records, and only the records.
                 *
                 *   `apply_profile` has already moved the catalog, so a plan
                 *   entry validated again here is read from where the plan put
                 *   the guideline rather than from where the standard did: a
                 *   legal Required -> Mandatory entry comes back as
                 *   Mandatory -> Mandatory and is refused. The moves were
                 *   validated when the plan was loaded and the deviations file
                 *   is refused outright if it carries any, so there is nothing
                 *   left to check about them and one live way to get it wrong.
                 *   The records are checked against the applied categories,
                 *   which is the right catalog to judge them by.
                 */
                Profile records = profile;

                records.recategorize.clear();

                if (!validate_profile(records, catalog, diagnostics))
                {
                    for (const std::string& message : diagnostics.errors)
                    {
                        std::cerr << "error: " << message << "\n";
                    }

                    return usage_error("the deviations in '" + deviations_path +
                                           "' are not conforming records.",
                                       "Try 'envy-ast help analyse'.");
                }

                for (const std::string& warning : diagnostics.warnings)
                {
                    std::cerr << "warning: " << warning << "\n";
                }
            }

            const std::string dir = envy_ast_dir();
            std::string       config_problem;
            Config            config = read_config(dir, config_problem);

            // Said out loud rather than absorbed: a project whose configuration did not
            // parse is analysed with different settings from the ones it wrote down.
            if (!config_problem.empty())
            {
                std::cerr << "warning: " << config_problem
                          << "; this run uses the default settings.\n";
            }

            /*
             *   Remove what an older version stored here.
             *
             *   Until `report` was withdrawn, every run wrote `results.json` and
             *   `catalog.json` into this directory so that a later, separate `report`
             *   invocation could render from them. Nothing reads them now — and
             *   `catalog.json` was the whole rule catalog, descriptions and all, in
             *   plain text, which quietly defeated the catalog encryption it sat
             *   beside. Deleting it here is what makes upgrading close that hole:
             *   leaving it would keep the leak alive on every machine that ever ran
             *   an older build.
             */
            std::error_code stale_ec;
            std::filesystem::remove(fs::path(dir) / "catalog.json", stale_ec);
            std::filesystem::remove(fs::path(dir) / "results.json", stale_ec);

            // Settings given on the command line apply to this run, and are written into
            // config.json only when --save asks. Recording them automatically was tried
            // and is wrong: a filter meant for one run becomes permanent silently, and
            // two runs over the same project with *different* filters accumulate both.
            // That is not hypothetical — analysing a vendor tree and the application
            // separately is the reference workflow here, and automatic recording made
            // the second run suppress everything.
            if (!boolean_type.empty())
            {
                config.boolean_type = boolean_type;
            }

            std::vector<std::string> stored_excludes  = config.exclude_paths;
            std::vector<std::string> stored_no_report = config.no_report_paths;
            remember_path_filters(stored_excludes, excludes);
            remember_path_filters(stored_no_report, no_report);

            if (save)
            {
                config.exclude_paths   = stored_excludes;
                config.no_report_paths = stored_no_report;

                if (!write_config(dir, config))
                {
                    std::cerr << "error: could not save settings to '" << dir << "'.\n";
                    return exit_error;
                }
                std::cout << "Saved settings to " << (fs::path(dir) / "config.json").string()
                          << "\n";
            }

            std::vector<std::string> all_excludes =
                resolve_path_filters(stored_excludes, "--exclude");

            // Paths that are part of the program but not the project's to answer for.
            // Kept separate from the excludes above on purpose: these units are still
            // parsed, so the whole-program rules see a complete program.
            std::vector<std::string> all_no_report =
                resolve_path_filters(stored_no_report, "--no-report");

            AnalysisResult result;
            if (compile_db.empty())
            {
                std::cout << "Analysing " << source_files.size()
                          << " source file(s) with one command line for all.\n";

                // Measured on Lua, and the reason this says more than "some extra
                // files": a walk of that tree picks up an amalgamation that #includes
                // every other source, and the whole-program rules then answer about a
                // program that never links. Nineteen genuine Rule 8.9 findings vanish
                // and a Rule 8.6 finding appears that does not exist. Neither shows up
                // as an error, which is exactly why it is said out loud.
                if (recursive)
                {
                    std::cerr << "warning: --recursive guessed this file list; the "
                                 "whole-program rules are only as good as it is.\n"
                              << "note: a source the build never compiles still "
                                 "contributes declarations, and one that #includes other "
                                 "sources makes them look defined twice. A compilation "
                                 "database states the real list.\n";
                }

                result = analyze_sources(source_files, clang_args, catalog, all_excludes,
                                         all_no_report, config.boolean_type, standards,
                                         progress, unused_header_macros);

                // A standard that was not given is not an error -- the compiler's
                // own default for that language is a reasonable answer, and for a
                // single-language tree there is nothing to say. But a tree that
                // holds a language the command line never mentioned is worth a
                // line, because the standard changes what the rules see and the
                // report will not say which one was used.
                const uint32_t c_units = result.translation_units - result.cpp_units;

                if ((result.cpp_units > 0U) && standards.cxx.empty() && !standards.c.empty())
                {
                    std::cerr << "warning: " << result.cpp_units
                              << " translation unit(s) are C++ and no C++ standard was "
                                 "given; they were parsed at the compiler's default. "
                                 "Add --std=c++17 (or another) to say which.\n";
                }

                if ((c_units > 0U) && standards.c.empty() && !standards.cxx.empty())
                {
                    std::cerr << "warning: " << c_units
                              << " translation unit(s) are C and no C standard was given; "
                                 "they were parsed at the compiler's default. Add "
                                 "--std=c11 (or another) to say which.\n";
                }
            }
            else
            {
                result = analyze_compilation_database(
                    compile_db, catalog, all_excludes, all_no_report, config.boolean_type,
                    incremental ? dir : std::string(), jobs, progress, unused_header_macros);
            }

            // Deviated findings are tagged, never removed: they are the evidence a
            // compliance argument is made of, so they stay in the report and stay
            // counted, and only the exit code stops treating them as failures. Kept
            // past the block that applies it: the evidence reads every record's
            // outcome, the inherited ones included.
            DeviationOutcome deviations;

            if (!profile_path.empty() || !deviations_path.empty())
            {
                deviations = apply_deviations(profile, catalog, result.violations);

                result.profile_name = plan_label(profile);

                /*
                 *   **A record that covered nothing is reported, and that is the point
                 *   of anchoring at all.**
                 *
                 *   A plan is compliance evidence. A record whose line has moved, or
                 *   whose finding is fixed, or that was written against code no longer
                 *   in the project, looks from the outside exactly like one that is
                 *   working — the file is there, the rationale is there, the approval
                 *   is there. Left unsaid, the argument decays and the customer learns
                 *   it from an auditor.
                 *
                 *   It is a warning rather than an error: a deviation covering nothing
                 *   makes a run *stricter*, never weaker, so it must not fail a build
                 *   on its own. Only the plan's own author can decide whether the right
                 *   answer is to re-anchor it or to delete it.
                 */
                for (const std::string& record : deviations.stale)
                {
                    std::cerr << "warning: deviation " << record << "\n";
                }

                for (std::size_t at = 0U; at < deviations.unmatched.size(); ++at)
                {
                    std::cerr << "warning: deviation " << deviations.unmatched[at]
                              << " matched no finding in this run.\n";

                    if ((at < deviations.unmatched_notes.size()) &&
                        !deviations.unmatched_notes[at].empty())
                    {
                        std::cerr << "note: " << deviations.unmatched_notes[at] << "\n";
                    }
                }

                const std::size_t idle = deviations.stale.size() + deviations.unmatched.size();

                if (idle > 0U)
                {
                    std::cerr << "note: " << idle
                              << " deviation record(s) covered nothing. A record that no "
                                 "longer corresponds to the code is evidence that has "
                                 "stopped being true.\n";
                }
            }

            if (result.database_error)
            {
                std::cerr << "error: could not read compilation database '" << compile_db
                          << (result.database_problem.empty()
                                  ? std::string("'.")
                                  : ("': " + result.database_problem + "."))
                          << "\n";
                return exit_error;
            }
            // A database that lists sources but not one envy-ast reads. This is a usage
            // error rather than an empty result: answering with a clean report of
            // nothing found would say the project is fine when in truth it was never
            // read.
            if (result.no_supported_sources)
            {
                std::cerr << "error: no C or C++ translation units in '"
                          << (compile_db.empty() ? std::string("the given path(s)")
                                                 : compile_db)
                          << "'; " << result.skipped_units
                          << " unit(s) are written in another language.\n"
                          << "note: envy-ast analyses C (MISRA C:2025) and C++ "
                             "(MISRA C++:2023).\n";
                return exit_usage;
            }

            /*
             *   A unit the analyser could not finish is named, loudly, and the run
             *   carries on. That is deliberate product behaviour rather than
             *   leniency: envy-ast is pointed at code its author has never seen, so
             *   the useful answer to a defect is every other finding plus the name
             *   of the file to report — never an empty console and a dead process.
             *
             *   It is still a defect. The message says so, because a warning that
             *   reads like a supported mode is a warning nobody forwards.
             *
             *   **And it is one on a process that is not UTF-8 too**, where the
             *   backstop in run_cli no longer says so: a unit faults inside the
             *   guarded call, where envy-ast's own code -- the rule layers, the
             *   metrics, the frontend action -- converts no name to a
             *   std::filesystem::path, and Clang converts the names it opens itself,
             *   a name it cannot read being a file not found and a parse failure,
             *   never a fault. Measured: a finding in a header under a directory
             *   named outside ASCII, fresh and cached, in code pages 1252 and 1251,
             *   reaches no fault.
             *
             *   **A unit that ran out of memory is not a defect, and is not called
             *   one**: it is skipped the same way, every other unit analysed, and the
             *   note says what helps. Told apart from a fault by run_unit_guarded,
             *   which caught the allocation's std::bad_alloc.
             */
            if (!result.faulted_units.empty())
            {
                bool any_fault         = false;
                bool any_out_of_memory = false;

                std::cerr << "warning: " << result.faulted_units.size()
                          << " translation unit(s) could not be analysed and were skipped:"
                          << "\n";
                for (const FaultedUnit& unit : result.faulted_units)
                {
                    std::cerr << "  " << unit.file << "\n";

                    if (unit.out_of_memory)
                    {
                        std::cerr << "    ran out of memory during " << unit.phase << "\n";
                        any_out_of_memory = true;
                    }
                    else
                    {
                        std::cerr << "    faulted during " << unit.phase << " (0x" << std::hex
                                  << unit.fault << std::dec << ")\n";
                        any_fault = true;
                    }
                }

                if (any_fault && !any_out_of_memory)
                {
                    std::cerr << "note: this is a defect in envy-ast, not in your code. "
                                 "Everything else was analysed; please report the file "
                                 "above.\n";
                }
                else if (any_fault)
                {
                    std::cerr << "note: a unit that faulted is a defect in envy-ast, not in your "
                                 "code; please report it. Everything else was analysed.\n";
                }

                if (any_out_of_memory)
                {
                    std::cerr << "note: a unit that ran out of memory is not a defect in your "
                                 "code or in envy-ast; fewer units analysed at once -- analyse "
                                 "--jobs=<n> -- need less memory. Everything else was "
                                 "analysed.\n";
                }
            }

            // A unit whose directory cannot be entered was not handed to Clang, which
            // would have ended the whole run for it. Counted as a parse failure, so
            // the run exits 3, and named here, once per directory.
            report_unenterable_units(result.unenterable_units);

            // And a unit whose command line the driver rejected was not parsed, rather
            // than parsed with what the driver rejected dropped. Counted as a parse
            // failure the same way, and named with what the driver said.
            report_refused_units(result.refused_units);

            // **A run of one unit is not a program, and some rules can only be answered
            // by a program.** Those are withheld rather than reported (a symbol the rest
            // of the program uses would look unused), and withholding them silently
            // would leave the user believing a clean result they did not get.
            if (!result.withheld_rules.empty())
            {
                std::cerr << "warning: this run holds " << result.translation_units
                          << " translation unit, so " << result.withheld_rules.size()
                          << " whole-program rule(s) had findings that were withheld:";
                for (const std::string& rule_id : result.withheld_rules)
                {
                    std::cerr << " " << rule_id;
                }
                std::cerr << ".\n"
                          << "note: these answer from the absence of a reference in another "
                             "file, which one unit cannot show. Analyse the whole program "
                             "together to get them.\n";
            }

            // The same for Rule 2.5's header half, which answers from the absence of a
            // use in another unit. Only the header half: the macros the unit's own main
            // file defines were asked as on any run.
            if (result.header_macros_withheld)
            {
                std::cerr << "warning: this run holds " << result.translation_units
                          << " translation unit, so --unused-header-macros had findings "
                             "that were withheld: R055, for the macros its headers define.\n"
                          << "note: whether another unit uses a header's macro is what one "
                             "unit cannot show. Analyse the whole program together to get "
                             "them.\n";
            }

            // And the same two statements for a run holding a unit it did not analyse:
            // the rules that answer from the absence of a reference stood down for what
            // such a unit may name, and Rule 2.5's header half was not asked. Named for a
            // finding the plan did not disapply, as above.
            const uint32_t not_analysed =
                result.not_analysed_c_units + result.not_analysed_cpp_units;

            if (!result.not_analysed_withheld_rules.empty())
            {
                std::cerr << "warning: " << not_analysed
                          << " translation unit(s) were not analysed, so "
                          << result.not_analysed_withheld_rules.size()
                          << " whole-program rule(s) had findings that were withheld:";
                for (const std::string& rule_id : result.not_analysed_withheld_rules)
                {
                    std::cerr << " " << rule_id;
                }
                std::cerr << ".\n"
                          << "note: these answer from the absence of a reference, and a unit "
                             "the run did not read may refer to anything a header declares "
                             "and to a C object or function of external linkage. Analyse "
                             "every unit to get them.\n";
            }

            if (result.not_analysed_header_macros_withheld)
            {
                std::cerr << "warning: " << not_analysed
                          << " translation unit(s) were not analysed, so "
                             "--unused-header-macros had findings that were withheld: R055, "
                             "for the macros its headers define.\n"
                          << "note: a unit the run did not read may use any macro by its "
                             "name. Analyse every unit to get them.\n";
            }

            // The catalog this run's report describes: only the standards it actually
            // read. SARIF emits a descriptor for every catalogued rule, so with both
            // catalogs loaded a C-only project would ship 179 MISRA C++ descriptors it
            // can never produce a result for — and the exported report is a stable
            // public contract, not a place to leak what the tool happens to know.
            // Built only when something will render from it. It is a full copy of every
            // RuleInfo the run used — 391 entries with their description strings — and a
            // run without --format has no reader for it.
            std::vector<RuleInfo> snapshot;

            if (!report_formats.empty())
            {
                snapshot.reserve(catalog.rules().size());

                for (const RuleInfo& rule : catalog.rules())
                {
                    const bool is_cpp_rule = (language_of(rule) == RuleLanguage::CPlusPlus);
                    const bool wanted = is_cpp_rule
                                            ? (result.cpp_units > 0U)
                                            : (result.translation_units > result.cpp_units);

                    if (wanted)
                    {
                        snapshot.push_back(rule);
                    }
                }
            }

            const Catalog snapshot_catalog(std::move(snapshot));

            for (const Violation& v : result.violations)
            {
                std::cout << v.file << ":" << v.line << ":" << v.column << ": " << v.severity
                          << ": " << v.message << " [" << v.rule_id << "]\n";
            }
            // The count is of units actually READ, not units attempted: a unit not
            // analysed -- faulted, its directory or its source missing, its command line
            // refused -- contributed nothing, and saying otherwise would overstate the
            // coverage the run achieved. Each of those is counted among the parse
            // failures or named as faulted instead.
            const uint32_t cpp_read = result.cpp_units - result.not_analysed_cpp_units;
            const uint32_t analysed = result.translation_units - result.not_analysed_c_units -
                                      result.not_analysed_cpp_units;

            std::cout << "\nAnalysed " << analysed << " translation unit(s); "
                      << result.violations.size() << " violation(s); " << result.parse_failures
                      << " parse failure(s).\n";

            // Said plainly rather than left to be inferred from a unit count: a customer
            // whose project mixes the two languages must know which half was read with
            // which rule set, and which units were not read at all.
            if (cpp_read > 0U)
            {
                std::cout << "Of those, " << cpp_read
                          << " translation unit(s) were analysed as C++ (MISRA C++:2023); "
                          << "the rest as C (MISRA C:2025).\n";
            }

            if (result.skipped_units > 0U)
            {
                std::cout << "Skipped " << result.skipped_units
                          << " translation unit(s) written in neither C nor C++.\n";
            }

            // Said out loud, because the useful reading of it is the *bad* one: a hit
            // rate of zero on a tree nobody has touched means something in the key is
            // moving that should not be, and silence would leave that to be guessed at.
            if (incremental)
            {
                std::cout << "Cache: " << result.cache_hits << " unit(s) reused, "
                          << result.cache_misses << " analysed afresh.\n";
            }

            // What the findings mean, which is not the same question as how many there
            // are. The exit code is a compliance verdict: a Mandatory guideline
            // violated, or a Required one with no approved deviation covering it. An
            // Advisory finding is reported and argued about, never a build failure —
            // that is what the standard's categories are for, and it is what makes
            // "on, and deviated" a usable state rather than a build that fails forever.
            const ComplianceSummary compliance = summarize_compliance(result.violations);

            // Two lines, because they answer two questions. The first is what the run
            // *found*; the second is what the reader must still do about it. A deviated
            // finding belongs in the first and not the second — that is the whole point
            // of recording a deviation, and printing one number that mixes them puts a
            // project back where "on, and deviated" was indistinguishable from "on".
            std::cout << "Compliance: " << compliance.mandatory << " Mandatory, "
                      << compliance.required << " Required, " << compliance.advisory
                      << " Advisory";

            if (compliance.deviated > 0U)
            {
                std::cout << "; " << compliance.deviated << " deviated";
            }

            std::cout << ".\n";

            if (compliance.proposed > 0U)
            {
                std::cout << compliance.proposed
                          << " finding(s) carry a deviation record nobody has approved; "
                             "until it is approved it does not cover them.\n";
            }

            const uint32_t to_answer_for = compliance.mandatory + compliance.required;

            if (to_answer_for == 0U)
            {
                std::cout << "This run satisfies the plan: nothing left to fix or to "
                             "deviate.\n";
            }
            else
            {
                std::cout << "This run does not satisfy the plan: " << to_answer_for
                          << " finding(s) must be fixed or covered by an approved "
                             "deviation.\n";
            }

            /*
             *   **The report is written before the verdict is returned, and that
             *   ordering is the whole reason this flag exists.**
             *
             *   In CI a step that exits non-zero ends the job, so `analyse` followed
             *   by `report` on the next line does not produce a report for exactly
             *   the run that needs one — the failing one. Working around it costs a
             *   customer either the verdict (`|| true`) or knowledge they should not
             *   need (`if: always()`).
             *
             *   Naming every format wanted in one run is therefore the whole of the
             *   contract: there is no second command to render a further one, and
             *   nothing is stored for one to read.
             */
            /*
             *   What the run read, hashed: listed in the SARIF on every run and
             *   named in the evidence. Taken here, after --save, so that a
             *   configuration this run wrote is hashed as it now is.
             *
             *   An input that cannot be read back costs the evidence and nothing
             *   else: the SARIF lists the inputs it could hash and is written as
             *   before, and only a run that asked for evidence exits 3 for it -- the
             *   same rule as a statement that does not add up, below.
             */
            std::vector<InputFile> input_files;
            SarifProvenance        provenance;
            ComplianceEvidence     evidence;
            bool                   evidence_failed = false;

            if (wants_sarif || wants_evidence)
            {
                std::string input_problem;

                if (!collect_input_files(compile_db, (fs::path(dir) / "config.json").string(),
                                         profile, input_files, input_problem))
                {
                    if (wants_evidence)
                    {
                        std::cerr << "error: " << input_problem
                                  << ". Neither evidence file will be written, since the "
                                     "evidence names every input by its digest.\n";
                        evidence_failed = true;
                    }
                    else
                    {
                        std::cerr << "warning: " << input_problem
                                  << "; the SARIF lists only the inputs read before it.\n";
                    }
                }

                provenance = sarif_provenance(input_files, profile);
            }

            /*
             *   The evidence model, built and verified before any report is written. A
             *   statement that does not add up is not rendered: the other reports are
             *   still written, neither evidence file is, and the run exits 3.
             */
            if (wants_evidence && !evidence_failed)
            {
                EvidenceInputs inputs(catalog, profile, deviations, result.violations, result,
                                      compliance);

                // Units READ, per language, as the summary line counts them: a unit not
                // analysed contributed nothing, so it is counted in neither language --
                // named in the scope where it faulted, counted among the parse failures
                // otherwise. Counted where it once was, a run
                // whose every C unit was missing stated MISRA C with every guideline it
                // detects Compliant; a standard none of whose units was read is not one
                // the run read, and the document does not hold it.
                for (const FaultedUnit& unit : result.faulted_units)
                {
                    inputs.scope.faulted_units.push_back(unit.file);
                }

                inputs.scope.c_units =
                    result.translation_units - result.cpp_units - result.not_analysed_c_units;
                inputs.scope.cpp_units      = result.cpp_units - result.not_analysed_cpp_units;
                inputs.scope.skipped_units  = result.skipped_units;
                inputs.scope.parse_failures = result.parse_failures;

                inputs.scope.excludes    = stored_excludes;
                inputs.scope.no_report   = stored_no_report;
                inputs.scope.single_unit = result.translation_units < 2U;

                // Withheld for the run's SHAPE, whether or not it had findings: on
                // one unit these rules cannot be answered at all, so the evidence
                // marks them not checked rather than Compliant.
                if (inputs.scope.single_unit)
                {
                    inputs.scope.withheld_rules   = incomplete_program_rules();
                    inputs.scope.withheld_in_part = partly_answered_program_rules();
                }

                // And for the run's units: where the compiler could not build one whole,
                // the rules answering from what a function lacks were asked only where it
                // did, so the evidence has them Not checked rather than Compliant.
                const auto withhold_where_recovered =
                    [&catalog, &inputs](const std::vector<PartlyAnsweredRule>& parts)
                {
                    for (const PartlyAnsweredRule& part : parts)
                    {
                        if (catalog.find(part.rule_id) != nullptr)
                        {
                            inputs.scope.withheld_in_recovered.push_back(part);
                        }
                    }
                };

                // A unit of the other language that recovered withholds what it can name: a
                // C++ unit names a C object through C language linkage, so Rule 2.8 stands
                // down for every object of external linkage on such a run too
                // (recovered_elsewhere_rules) -- on a run that read a unit of the standard
                // at all. The catalog holds both standards' rules whatever the run read, so
                // it cannot say that; the unit counts can, and a guideline withheld of a
                // standard the evidence does not carry is a document that does not add up
                // (measured on spdlog with a broken unit).
                if (result.recovered_c_units > 0U)
                {
                    withhold_where_recovered(recovered_tree_rules(false));
                }
                else if ((result.recovered_cpp_units > 0U) && (inputs.scope.c_units > 0U))
                {
                    withhold_where_recovered(recovered_elsewhere_rules(false));
                }

                if (result.recovered_cpp_units > 0U)
                {
                    withhold_where_recovered(recovered_tree_rules(true));
                }
                else if ((result.recovered_c_units > 0U) && (inputs.scope.cpp_units > 0U))
                {
                    withhold_where_recovered(recovered_elsewhere_rules(true));
                }

                // And where a unit was not analysed -- refused for its directory, its
                // source missing, faulted: the rules that conclude from a reference
                // nowhere to be seen stood down for what it may name, a header's
                // declarations and a C object or function of external linkage, which a
                // C++ unit names through C language linkage (not_analysed_rules). Said
                // of a standard the evidence carries, as above: a unit not analysed is
                // counted in neither language, so a standard none of whose units was
                // read is not one the document holds.
                const auto withhold_where_not_analysed =
                    [&catalog, &inputs](const std::vector<PartlyAnsweredRule>& parts)
                {
                    for (const PartlyAnsweredRule& part : parts)
                    {
                        if (catalog.find(part.rule_id) != nullptr)
                        {
                            inputs.scope.withheld_not_analysed.push_back(part);
                        }
                    }
                };

                if (inputs.scope.c_units > 0U)
                {
                    if (result.not_analysed_c_units > 0U)
                    {
                        withhold_where_not_analysed(not_analysed_rules(false, true));
                    }
                    else if (result.not_analysed_cpp_units > 0U)
                    {
                        withhold_where_not_analysed(not_analysed_rules(false, false));
                    }
                }

                if ((inputs.scope.cpp_units > 0U) && (result.not_analysed_cpp_units > 0U))
                {
                    withhold_where_not_analysed(not_analysed_rules(true, true));
                }

                // Rule 2.5 is checked on every run for the macros each unit's main file
                // defines, and for a project header's only under --unused-header-macros
                // on a run of two units or more -- so the evidence says which part its
                // level is about whenever the headers' were not asked.
                //
                // Nor on a run holding a unit it did not analyse, which may use any macro by
                // its name, so the header half was not asked.
                const bool unit_not_analysed =
                    (result.not_analysed_c_units > 0U) || (result.not_analysed_cpp_units > 0U);

                if ((inputs.scope.c_units > 0U) && (catalog.find("R055") != nullptr) &&
                    (!unused_header_macros || inputs.scope.single_unit || unit_not_analysed))
                {
                    inputs.scope.checked_in_part.push_back(CheckedInPart{
                        "R055", "each unit's main-file macros",
                        !unused_header_macros
                            ? "a header's macros, asked only with --unused-header-macros"
                        : inputs.scope.single_unit
                            ? "a header's macros, which one unit cannot show unused"
                            : "a header's macros, which a unit not analysed may use" });
                }

                // MISRA C++ Rules 6.4.3 and 28.6.2 are questions about a template's code,
                // and are asked of what the units instantiate: a member nothing uses is not
                // instantiated, and on a target that delays parsing templates one nothing
                // instantiates has no body to read. Checked, and given a level, over that
                // part on every run holding C++. Rule 6.4.3's part names what the detector
                // passes over inside instantiated code as well, so that the level is not
                // read as covering it (75.1.1's narrowings).
                if ((inputs.scope.cpp_units > 0U) && (catalog.find("R336") != nullptr))
                {
                    inputs.scope.checked_in_part.push_back(CheckedInPart{
                        "R336", "unqualified names in instantiated classes",
                        "a qualifier's first name, an out-of-line signature, a member class's "
                        "bases, a name an outer base or block binds, a template named without "
                        "arguments, a value member named as a type, or code nothing "
                        "instantiates" });
                }

                // MISRA C++ Rules 7.0.5 and 7.0.6 judge a template through its
                // instantiations, at the pattern's place, and the pattern itself nowhere --
                // even where the build parsed it -- because a type or a value there may
                // depend on a parameter; and a generic lambda's body is instantiated where
                // no per-node rule reads it. So what nothing instantiates goes unchecked,
                // and the level is about the rest (R351-evidence and R352-evidence).
                for (const char* const rule_id : { "R351", "R352" })
                {
                    if ((inputs.scope.cpp_units > 0U) && (catalog.find(rule_id) != nullptr))
                    {
                        inputs.scope.checked_in_part.push_back(CheckedInPart{
                            rule_id, "instantiated templates and all other code",
                            "a template nothing instantiates, or a generic lambda's body" });
                    }
                }

                if ((inputs.scope.cpp_units > 0U) && (catalog.find("R474") != nullptr))
                {
                    inputs.scope.checked_in_part.push_back(CheckedInPart{
                        "R474", "instantiated templates and all other code",
                        "a template nothing instantiates, unless the build parsed it" });
                }

                // MISRA C++ Rule 6.8.1 reads the compiler's own dangling warnings for a
                // temporary referred to past its statement and for a return of one. Where
                // a unit's build silenced some of them and not the whole family, nothing
                // is turned on and what they would have said is not asked there, so the
                // level is about the rest. A pragma in the source that silences one is
                // not seen.
                if ((result.lifetime_partial_cpp_units > 0U) &&
                    (catalog.find("R341") != nullptr))
                {
                    inputs.scope.checked_in_part.push_back(CheckedInPart{
                        "R341",
                        "what does not rest on the compiler's dangling warnings, and the rest "
                        "where a unit's build shows them",
                        "a temporary reached or returned after its statement, in a unit whose "
                        "build silenced some of those warnings" });
                }

                inputs.scope.boolean_type   = config.boolean_type;
                inputs.scope.direct_sources = compile_db.empty();

                inputs.files        = input_files;
                inputs.invocation   = args;
                inputs.project_name = project_name;
                inputs.revision     = revision;

                std::string evidence_problem;

                if (!build_evidence(inputs, evidence, evidence_problem))
                {
                    std::cerr << "error: the compliance evidence does not add up: "
                              << evidence_problem
                              << ". Neither evidence file was written; this is a defect in "
                                 "envy-ast, please report it.\n";
                    evidence_failed = true;
                }

                // Once, however many there are: a database naming its sources
                // outside the directory the run was started in would otherwise print
                // a line per file.
                if (!evidence.outside_root.empty())
                {
                    std::size_t shown = 0U;

                    std::cerr << "warning: the evidence names " << evidence.outside_root.size()
                              << " path(s) by file name only, because they are outside the "
                                 "project root, which is the directory this run was started "
                                 "in:";

                    for (shown = 0U; (shown < evidence.outside_root.size()) && (shown < 3U);
                         ++shown)
                    {
                        std::cerr << " '" << evidence.outside_root[shown] << "'";
                    }

                    if (evidence.outside_root.size() > 3U)
                    {
                        std::cerr << " and " << (evidence.outside_root.size() - 3U) << " more";
                    }

                    std::cerr << ".\nnote: start the run in the project's own directory to "
                                 "have them named relative to it.\n";
                }
            }

            bool        wrote     = false;
            const char* file_name = nullptr;

            // Every other report first: the evidence carries the SARIF's digest, and a
            // failure to write any report must leave no evidence behind it.
            for (const std::string& format : report_formats)
            {
                if ((format == "evidence") || (format == "pdf"))
                {
                    continue;
                }

                if (format == "html")
                {
                    wrote     = write_html(result.violations, snapshot_catalog, report_dir,
                                           result.profile_name);
                    file_name = "envy-ast.html";
                }
                else if (format == "sarif")
                {
                    wrote     = write_sarif(result.violations, snapshot_catalog, report_dir,
                                            result.profile_name, provenance);
                    file_name = "envy-ast.sarif";
                }
                else
                {
                    wrote     = write_metrics(result.metrics, report_dir);
                    file_name = "envy-ast-metrics.json";
                }

                // Failing to write is the tool failing, not the code failing, so it
                // is exit 3 and never the compliance verdict. CI must be able to
                // tell "your code has findings" from "envy-ast could not do its job".
                if (!wrote)
                {
                    std::cerr << "error: failed to write " << format << " report to '"
                              << report_dir << "'.\n";
                    return exit_error;
                }

                std::cout << "Wrote " << format << " report to "
                          << (fs::path(report_dir) / file_name).string() << "\n";
            }

            /*
             *   The evidence last, and both files or neither (clauses 2 and 3). Both
             *   are rendered in memory before either is written, so a document that
             *   cannot be set fails before anything is on disk; and if the PDF cannot
             *   be written after the JSON was, the JSON is removed.
             */
            if (evidence_failed)
            {
                return exit_error;
            }

            if (wants_evidence)
            {
                const fs::path sarif_path = fs::path(report_dir) / "envy-ast.sarif";
                std::string    sarif_digest;

                if (!sha256_hex_of_file(sarif_path.string(), sarif_digest))
                {
                    std::cerr << "error: could not read '" << sarif_path.string()
                              << "' back to take its digest; neither evidence file was "
                                 "written.\n";
                    return exit_error;
                }

                finalize_evidence(evidence, sarif_digest);

                const std::string json = render_evidence_json(evidence);
                std::string       pdf;
                std::string       pdf_problem;

                if (json.empty())
                {
                    std::cerr << "error: the evidence could not be serialised; neither "
                                 "evidence file was written.\n";
                    return exit_error;
                }

                if (wants_pdf &&
                    !render_evidence_pdf(evidence, issue_date, issue, json, pdf, pdf_problem))
                {
                    std::cerr << "error: " << pdf_problem
                              << ". Neither evidence file was written.\n";
                    return exit_error;
                }

                if (!write_file_atomic(report_dir, "envy-ast-evidence.json", json))
                {
                    std::cerr << "error: failed to write evidence report to '" << report_dir
                              << "'.\n";
                    return exit_error;
                }

                if (wants_pdf && !write_file_atomic(report_dir, "envy-ast-evidence.pdf", pdf))
                {
                    std::error_code remove_ec;
                    fs::remove(fs::path(report_dir) / "envy-ast-evidence.json", remove_ec);

                    // Said only when it is so. The previous run's files were deleted
                    // before the catalog loaded, but a file can still be in the way --
                    // put there since, or not removable -- and this sentence is read by
                    // somebody deciding whether a document on disk is this run's.
                    std::error_code json_ec;
                    std::error_code pdf_ec;

                    const bool json_left =
                        fs::status(fs::path(report_dir) / "envy-ast-evidence.json", json_ec)
                            .type() != fs::file_type::not_found;
                    const bool pdf_left =
                        fs::status(fs::path(report_dir) / "envy-ast-evidence.pdf", pdf_ec)
                            .type() != fs::file_type::not_found;

                    std::cerr << "error: failed to write the evidence PDF to '" << report_dir
                              << "'";

                    if (!json_left && !pdf_left)
                    {
                        std::cerr << "; the JSON was removed with it, so neither evidence "
                                     "file is left.\n";
                    }
                    else
                    {
                        std::cerr << ". An evidence file is still in that directory and is "
                                     "NOT this run's: delete it before reading the directory "
                                     "as this run's result.\n";
                    }

                    return exit_error;
                }

                std::cout << "Wrote evidence report to "
                          << (fs::path(report_dir) / "envy-ast-evidence.json").string() << "\n";

                if (wants_pdf)
                {
                    std::cout << "Wrote pdf report to "
                              << (fs::path(report_dir) / "envy-ast-evidence.pdf").string()
                              << "\n";
                }
            }

            // A unit that faulted is the tool failing at its job, exactly as a parse
            // failure is, so the run did not complete and must not report success.
            // CI has to be able to tell "your code has findings" from "envy-ast could
            // not read all of it".
            if ((result.parse_failures > 0U) || !result.faulted_units.empty())
            {
                return exit_error;
            }

            if (!compliance.is_compliant())
            {
                return exit_violations;
            }

            return exit_ok;
        }

        int cmd_import(const std::vector<std::string>& args)
        {
            if (wants_help(args))
            {
                print_import_help();
                return exit_ok;
            }

            std::string project;
            std::string configuration;
            std::string platform;
            std::string out_path;

            // The old hand-rolled reader here accepted a separated value and, when
            // the flag was the last argument, quietly stored an empty one. Both are
            // gone with the '=' form: a value is present or the option is refused.
            for (const std::string& arg : args)
            {
                const Option option = split_option(arg);

                if ((option.key == "--config") || (option.key == "--platform") ||
                    (option.key == "--out"))
                {
                    if (!option.has_value)
                    {
                        return needs_value(option.key,
                                           (option.key == "--out") ? "path" : "name", "import");
                    }

                    if (option.key == "--config")
                    {
                        configuration = option.value;
                    }
                    else if (option.key == "--platform")
                    {
                        platform = option.value;
                    }
                    else
                    {
                        out_path = option.value;
                    }

                    continue;
                }

                if (!arg.empty() && (arg.front() == '-'))
                {
                    return usage_error("unknown flag '" + arg + "' for 'import'.",
                                       "Try 'envy-ast help import'.");
                }

                if (!project.empty())
                {
                    return usage_error("import takes one project or solution, not several.",
                                       "Try 'envy-ast help import'.");
                }
                project = arg;
            }

            if (project.empty())
            {
                return usage_error("missing the project to import.",
                                   "Try 'envy-ast help import'.");
            }

            const ImportResult result = import_msbuild(project, configuration, platform);

            if (result.failed)
            {
                std::cerr << "error: " << result.error << "\n";

                // Naming the configurations the project does have is the useful half
                // of refusing one it does not.
                if (!result.available.empty())
                {
                    std::cerr << "note: this project offers:";
                    for (const std::string& entry : result.available)
                    {
                        std::cerr << " " << entry;
                    }
                    std::cerr << "\n";
                }

                // **Every way importing can fail is a statement about the input**: the
                // path is not there, the file is not a project, the configuration does
                // not exist, nothing in it is compiled. None of them is the tool
                // failing, so none of them is exit 3 — that is reserved for the write
                // below, which is the only step that can fail on its own account.
                return exit_usage;
            }

            std::string target = out_path;
            if (target.empty())
            {
                target =
                    (fs::absolute(fs::path(project)).parent_path() / "compile_commands.json")
                        .lexically_normal()
                        .string();
            }

            if (!write_compilation_database(result, target))
            {
                std::cerr << "error: could not write '" << target << "'.\n";
                return exit_error;
            }

            std::cout << "Imported " << result.units.size() << " translation unit(s) from "
                      << result.projects.size() << " project(s), configuration "
                      << result.configuration << "|" << result.platform << ".\n"
                      << "Wrote " << target << "\n";

            // **The diagnostics are the point of the command, not an afterthought.**
            // A database that parses and describes the wrong program is the failure
            // this whole module exists to avoid, and these are the only signs of it.
            if (!result.unresolved_imports.empty())
            {
                std::cerr << "warning: " << result.unresolved_imports.size()
                          << " import(s) were not followed, so any settings they carry are "
                             "missing from this database:\n";
                for (const std::string& entry : result.unresolved_imports)
                {
                    std::cerr << "  " << entry << "\n";
                }
                std::cerr << "note: check the include paths and defines below against what "
                             "your build really uses.\n";
            }

            for (const std::string& warning : result.warnings)
            {
                std::cerr << "warning: " << warning << "\n";
            }

            std::cout << "Next: envy-ast analyse --compile-db=" << target << "\n";

            return exit_ok;
        }

        // A `--profile=` value naming a file rather than a shipped plan, read off its
        // spelling as the evidence's canonical invocation reads it.
        bool names_plan_file(const std::string& value)
        {
            return (value.find('/') != std::string::npos) ||
                   (value.find('\\') != std::string::npos) ||
                   ((value.size() > 5U) &&
                    (value.compare(value.size() - 5U, 5U, ".json") == 0));
        }

        /*
         *   The paths a command was given, read off its arguments before it runs:
         *   which arguments are paths, per command. A scan for the warning only: it
         *   refuses nothing and decides nothing -- the command's own parse does both
         *   -- and an argument it misreads costs at most a line of that warning. What
         *   follows `--` is the compiler's and is not read. Every `--exclude=` of
         *   `analyse` is returned as well, so that a source the run excludes is not
         *   counted as one it uses.
         */
        void gather_argument_paths(const std::string&              command,
                                   const std::vector<std::string>& args, PathCheck& paths,
                                   std::string& compile_db, std::vector<std::string>& named,
                                   std::vector<std::string>& excludes, bool& recursive)
        {
            std::size_t i = 0U;
            Option      option;

            for (i = 0U; i < args.size(); ++i)
            {
                const std::string& arg = args[i];

                if (arg == "--")
                {
                    break;
                }

                option = split_option(arg);

                if (command == "analyse")
                {
                    if ((arg == "-I") && ((i + 1U) < args.size()))
                    {
                        paths.add("an include directory", args[++i]);
                    }
                    else if ((arg == "-D") && ((i + 1U) < args.size()))
                    {
                        ++i;
                    }
                    else if ((arg.size() > 2U) && (arg.compare(0U, 2U, "-I") == 0))
                    {
                        paths.add("an include directory", arg.substr(2U));
                    }
                    else if ((arg == "-r") || (option.key == "--recursive"))
                    {
                        recursive = true;
                    }
                    else if (!arg.empty() && (arg.front() != '-'))
                    {
                        named.push_back(arg);
                        paths.add("a source path on the command line", arg);
                    }
                    else if (!option.has_value)
                    {
                        continue;
                    }
                    else if (option.key == "--compile-db")
                    {
                        compile_db = option.value;
                        paths.add("the compilation database", option.value);
                    }
                    else if (option.key == "--out")
                    {
                        paths.add("the --out directory", option.value);
                    }
                    else if (option.key == "--deviations")
                    {
                        paths.add("the --deviations file", option.value);
                    }
                    else if ((option.key == "--profile") && names_plan_file(option.value))
                    {
                        paths.add("the --profile file", option.value);
                    }
                    else if (option.key == "--include")
                    {
                        paths.add("an include directory", option.value);
                    }
                    else if (((option.key == "--exclude") || (option.key == "--no-report")) &&
                             (option.value.find_first_of("*?") == std::string::npos))
                    {
                        paths.add("the " + option.key + " path", option.value);
                    }

                    if (option.has_value && (option.key == "--exclude"))
                    {
                        excludes.push_back(option.value);
                    }
                }
                else if ((command == "describe") || (command == "import") ||
                         (command == "init"))
                {
                    if (!arg.empty() && (arg.front() != '-'))
                    {
                        paths.add((command == "describe") ? "the path described"
                                  : (command == "import") ? "the project imported"
                                                          : "the project directory",
                                  arg);
                    }
                    else if ((command == "import") && option.has_value &&
                             (option.key == "--out"))
                    {
                        paths.add("the --out file", option.value);
                    }
                }
                else if ((command == "rules") && option.has_value &&
                         (option.key == "--profile") && names_plan_file(option.value))
                {
                    paths.add("the --profile file", option.value);
                }
            }
        }

        /*
         *   Every path this run uses, checked before it does anything, and the one
         *   warning about those holding a space or a character outside ASCII: the
         *   paths on the command line, the working directory, and for `analyse`
         *   what it will read -- the directories and sources its compilation
         *   database names, or the sources a walk of the named paths finds; the
         *   first is named and the rest counted. A source the run excludes, by
         *   `--exclude=` or by the configuration, is not one it uses and is not
         *   counted, and two spellings of one path count once.
         *
         *   Not the installation directory, the user's decision of 2026-10-18: the
         *   project does not own it, nobody running the analyser can act on a
         *   warning about it, and under `C:\Program Files\` it would open every run,
         *   `--version` and `help` among them -- a warning that teaches its reader
         *   to pass over the next one. Where the executable's path cannot be read at
         *   all -- a process that is not UTF-8, a name outside ASCII in its file
         *   name or a directory above it -- run_cli has already stopped, with an
         *   error of its own, before this is reached.
         *
         *   Said on every Windows, even where it works: envy-ast reads such a name
         *   correctly wherever Windows runs it in UTF-8, and another tool in the
         *   same build may not. A Windows older than 10 version 1903 ignores the
         *   manifest that asks for UTF-8, and there the same warning says such a
         *   name will fail -- or, where every path is plain, says what it always
         *   said, once, but for the installation directory, since a name the run
         *   meets later can still fail. Nothing here can stop the run.
         */
        void warn_about_paths(const std::vector<std::string>& args)
        {
            PathCheck                paths;
            std::string              compile_db;
            std::vector<std::string> named;
            std::vector<std::string> sources;
            std::vector<std::string> excludes;
            std::vector<std::string> globs;
            std::string              problem;
            std::error_code          ec;
            bool                     recursive = false;

            try
            {
                if (!args.empty())
                {
                    gather_argument_paths(
                        args[0], std::vector<std::string>(args.begin() + 1, args.end()), paths,
                        compile_db, named, excludes, recursive);
                }

                // What the analysis excludes, merged as `analyse` merges it -- the
                // configuration's filters, then the command line's -- and made globs the
                // same way. Said nothing about here: `analyse` warns where it reads them.
                if (!args.empty() && (args[0] == "analyse"))
                {
                    std::vector<std::string> filters =
                        read_config(envy_ast_dir(), problem).exclude_paths;

                    remember_path_filters(filters, excludes);

                    for (const std::string& filter : filters)
                    {
                        globs.push_back(path_filter_to_glob(filter));
                    }

                    paths.exclude(globs);
                    problem.clear();
                }

                const fs::path here = fs::current_path(ec);

                if (!ec)
                {
                    paths.add("the working directory", here);
                }

                if (!compile_db.empty())
                {
                    paths.add_database(compile_db);
                }
                else if (!named.empty() &&
                         collect_translation_units(named, recursive, sources, problem))
                {
                    for (const std::string& source : sources)
                    {
                        paths.add_source("a source", source);
                    }
                }
            }
            catch (const std::exception&)
            {
                // Whatever was gathered is still said; the run itself is not stopped.
            }

            paths.report(std::cerr, process_code_page_is_utf8());
        }

        // Every command, dispatched. run_cli is this behind the backstop.
        int dispatch(int argc, char** argv)
        {
            const std::vector<std::string> args(argv + 1, argv + argc);

            // Every narrow string here is read as UTF-8. The paths the run uses are
            // checked once, before anything is read, and a name holding a space or a
            // character outside ASCII is said -- on a Windows older than 10 version
            // 1903, which ignores the manifest asking for UTF-8, with what fails there.
            warn_about_paths(args);

            if (args.empty())
            {
                print_global_help();
                return exit_ok;
            }

            const std::string& first = args[0];

            if (first == "-h" || first == "--help")
            {
                print_global_help();

                return exit_ok;
            }

            if (first == "-v" || first == "--version")
            {
                // All from the build, and a contract rather than prose: the release step
                // reads the first line, "envy-ast <version>", to name the package, and
                // the viewer reads every line before the empty one to show this build
                // on its settings page -- by its prefix, so a line added later breaks
                // neither. The global help states the format; change both or neither.
                std::cout << version::product() << " " << version::tool() << "\n"
                          << "Clang/LLVM " << version::clang() << "\n"
                          << "Built: " << version::built() << "\n"
                          << "Commit: " << version::commit() << "\n"
                          << "Platform: " << version::platform() << "\n"
                          << "Compiler: " << version::compiler() << "\n";

                /*
                 *   Where each shipped component was found, and it earns its place
                 *   here rather than being a debugging aid. A package that reaches
                 *   back into a build tree looks perfect until it is copied to
                 *   another machine, at which point it fails in a way nothing in the
                 *   output explains. Printing the origin makes that visible on the
                 *   machine that built it, which is the only machine where it is
                 *   cheap to fix.
                 */
                std::cout << "\nInstallation: "
                          << (installation_directory().empty() ? std::string("(unknown)")
                                                               : installation_directory())
                          << "\n";

                const std::vector<std::pair<std::string, std::string>> components = {
                    { "rules.json", default_catalog_path() },
                    { "rules_cpp.json", default_cpp_catalog_path() },
                    { "profiles", builtin_profile_directory_path() },
                    { "resource", clang_resource_directory() }
                };

                bool incomplete = false;
                for (const std::pair<std::string, std::string>& component : components)
                {
                    std::cout << "  " << component.first << ": "
                              << (component.second.empty() ? std::string("NOT FOUND")
                                                           : component.second)
                              << "\n";
                    if (component.second.empty())
                    {
                        incomplete = true;
                    }
                }

                // The evidence PDF's faces: needed by one format only, so their absence
                // is stated rather than counted against analysing anything. Looked for
                // beside the executable and nowhere else, so this line is the one place
                // a package that lost them shows it before a run does.
                const std::string fonts = pdf::fonts_directory();
                std::cout << "  fonts: "
                          << (fonts.empty()
                                  ? std::string("not found (needed only by --format=pdf)")
                                  : fonts)
                          << "\n";

                if (incomplete)
                {
                    std::cerr << "\nwarning: this installation is incomplete; the components "
                                 "marked NOT FOUND are needed to analyse anything.\n";
                }

                return exit_ok;
            }

            if (first == "help")
            {
                if (args.size() < 2U)
                {
                    print_global_help();

                    return exit_ok;
                }

                const std::string& topic = args[1];

                if (topic == "init")
                {
                    print_init_help();

                    return exit_ok;
                }

                if (topic == "analyse")
                {
                    print_analyse_help();

                    return exit_ok;
                }

                if (topic == "describe")
                {
                    print_describe_help();

                    return exit_ok;
                }

                if (topic == "rules")
                {
                    print_rules_help();

                    return exit_ok;
                }

                if (topic == "import")
                {
                    print_import_help();

                    return exit_ok;
                }

                // `envy-ast help --help` is the flag form of `envy-ast help help`,
                // and was an unknown command until 2026-10-22.
                if ((topic == "help") || (topic == "-h") || (topic == "--help"))
                {
                    print_global_help();

                    return exit_ok;
                }

                if (topic == "report")
                {
                    return usage_error("the 'report' command was withdrawn.",
                                       "See 'envy-ast help analyse' — --format writes the "
                                       "reports.");
                }

                return usage_error("unknown command '" + topic + "'.", "Try 'envy-ast help'.");
            }

            const std::vector<std::string> rest(args.begin() + 1, args.end());

            // Before the command, so that a run that fails leaves no earlier evidence
            // behind (clause 1 -- "as its first act").
            if ((first == "analyse") && !wants_help(rest))
            {
                const int stale = remove_stale_evidence(rest);

                if (stale >= 0)
                {
                    return stale;
                }
            }

            if (first == "init")
            {
                return cmd_init(rest);
            }

            if (first == "analyse")
            {
                return cmd_analyse(rest);
            }

            if (first == "describe")
            {
                return cmd_describe(rest);
            }

            if (first == "rules")
            {
                return cmd_rules(rest);
            }

            if (first == "import")
            {
                return cmd_import(rest);
            }

            // A command that was withdrawn is worth naming, because the person typing it
            // has a script from before it went and needs to know what replaced it — an
            // "unknown command" alone would send them looking for a typo.
            if (first == "report")
            {
                return usage_error("the 'report' command was withdrawn.",
                                   "Reports are written by the run that produces them: "
                                   "envy-ast analyse --compile-db=<path> --format=<list> "
                                   "--out=<dir>.\nTry 'envy-ast help analyse'.");
            }

            return usage_error("unknown command '" + first + "'.", "Try 'envy-ast help'.");
        }
    } // namespace

    void install_fatal_error_handlers()
    {
        static std::once_flag installed;

        // LLVM keeps one handler of each kind and asserts that none is installed
        // twice; the flag makes a second call, from a test or from run_cli again,
        // harmless. Never removed, ScopedFatalErrorHandler's way: LLVM raises "IO
        // failure on output stream" from a static destructor, after run_cli has
        // returned -- measured, a run whose unit did not compile, its stderr closed,
        // ended with exit 1 rather than 3.
        //
        // **And operator new is given a handler of its own** (on_allocation_failure).
        // Measured under a job's memory limit before the handlers: out of memory
        // surfaced as std::bad_alloc three ways -- caught inside a unit's analysis by
        // the fault guard, named "a defect in envy-ast" and skipped while every other
        // unit was analysed; caught by run_cli's backstop and named a defect too; and
        // thrown in a worker thread past anything that catches, which ended the
        // process with 0xC0000409 -- none of them a defect, and the last outside
        // exit-code table. Inside a unit the allocation still costs the unit,
        // now named as out of memory; anywhere else it ends the run with the one
        // out-of-memory error and exit 3. LLVM's own new handler, which this first
        // installed, ended the run wherever an allocation failed, and so took away the
        // isolation of a unit that ran out of memory.
        std::call_once(installed,
                       []
                       {
                           llvm::install_fatal_error_handler(&on_llvm_fatal_error, nullptr);
                           llvm::install_bad_alloc_error_handler(&on_llvm_bad_alloc, nullptr);
                           std::set_new_handler(&on_allocation_failure);
                       });
    }

    namespace
    {
        int run_behind_backstop(int argc, char** argv)
        {
            /*
             *   The backstop behind every boundary check, and not a substitute for one.
             *   An exception nothing else caught used to end the process with
             *   0xC0000409 and not a word: an exit code that is neither 1 nor 3, which
             *   CI reads as a crash of the job rather than of the tool. The one found
             *   was a std::filesystem::path built from bytes that are not UTF-8 under
             *   the UTF-8 process code page; the files those bytes come from are
             *   refused where they are read now, and this is for the next such path.
             *   Exit 3: the run did not complete.
             *
             *   **On a process that is not UTF-8 it is not called a defect**. There a path
             *   built from a name outside ASCII throws -- measured: a project in a Cyrillic
             *   directory, analysed or described, stopped here with "No mapping for the
             *   Unicode character" -- and the cause is the name and the Windows, which the
             *   note says, not envy-ast. On a UTF-8 process every name is read, and an
             *   exception reaching this point is a defect.
             */
            try
            {
                /*
                 *   The run's first act, before the path warning, the catalogs, the plan
                 *   or the database: a process that is not UTF-8, whose executable's path
                 *   holds a character outside ASCII -- its own file name or a directory
                 *   above it -- cannot read the path every shipped file is looked for
                 *   under, and no command can run: the user's decision of 2026-10-18, and
                 *   since their answer of 2026-10-22 the executable's own file name as
                 *   well as its directory -- a copy renamed in Cyrillic had run until an
                 *   incremental run's cache converted its path and stopped at the
                 *   backstop. One error naming the path, the reason and the remedy, and
                 *   exit 3, for every command, help and --version among them: the error is
                 *   the answer those two exist to give when an installation is broken, and
                 *   it is the only one the run can give. The path warning is not printed
                 *   beside it, so a run never prints two.
                 */
                if (refuse_unreadable_installation(std::cerr, executable_path(),
                                                   process_code_page_is_utf8()))
                {
                    return exit_error;
                }

                return dispatch(argc, argv);
            }
            catch (const std::exception& failure)
            {
                std::cerr << "error: envy-ast stopped on a failure it did not expect: "
                          << failure.what() << "\n";

                if (process_code_page_is_utf8())
                {
                    std::cerr
                        << "note: this is a defect in envy-ast, not in your code; the run did "
                           "not complete.\n";
                }
                else
                {
                    std::cerr << legacy_cause_note;
                }

                return exit_error;
            }
        }

        /*
         *   **A run that is over keeps its own exit code when nothing could read what
         *   Clang wrote**, the user's answer 5 of 2026-10-22. Clang writes its
         *   diagnostics through llvm::errs(), and the driver writes what a command
         *   asks it to print -- `-print-search-dirs`, `--help` -- through
         *   llvm::outs(). Where the stream could not be written, closed or a broken
         *   pipe, it records the failure, and its static destructor reports it after
         *   main has returned: "IO failure on output stream", which the handler ends
         *   with exit 3. Measured: a run satisfying the plan, exit 0 with stderr
         *   open, and one failing it, exit 1, each ended with 3 with stderr closed --
         *   every report written and the evidence stating 0 or 1. So both streams are
         *   flushed and their failure cleared here, and the destructors find nothing
         *   to report: the process ends with the code the run returned, the one its
         *   evidence states, 3 included where the run was incomplete for another
         *   reason. Every fatal error raised while the run is going still ends it
         *   with 3.
         *
         *   stdout is flushed first, on purpose: llvm::outs(), constructed here when
         *   nothing in the run used it, sets the C runtime's stdout to binary
         *   (sys::ChangeStdoutMode), and anything still buffered would then be
         *   written without its line ends translated.
         */
        void clear_stream_failures()
        {
            std::cout.flush();
            std::fflush(stdout);
            llvm::outs().flush();
            llvm::outs().clear_error();
            llvm::errs().flush();
            llvm::errs().clear_error();
        }
    } // namespace

    int run_cli(int argc, char** argv)
    {
        // Before anything can reach Clang or LLVM, and outside the backstop below:
        // a fatal error there is not an exception, and ends the process wherever it
        // is raised.
        install_fatal_error_handlers();

        const int code = run_behind_backstop(argc, argv);

        // The run is over and its output written: a fatal error LLVM reports from
        // here on -- from a static destructor -- keeps it (run_returned); and a
        // write to a stream nobody could read is not one, the run's own exit code
        // standing (clear_stream_failures).
        run_returned.store(true);
        clear_stream_failures();

        return code;
    }
} // namespace envy_ast
