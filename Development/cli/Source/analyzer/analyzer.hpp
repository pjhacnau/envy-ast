/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: analyzer.hpp
* Description: Clang tooling driver — parse translation units and run rules.
*
* Comment: All compile flags come from the compilation database; envy-ast never
*          infers them by scanning the filesystem.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Parse a unit for the
*                                    target its compiler's
*                                    name states; refuse
*                                    driver errors
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <cstdint>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include <catalog/catalog.hpp>
#include <metrics/metrics.hpp>
#include <violation/violation.hpp>

namespace envy_ast
{
    /*
     *   The outcome of one analysis run: the collected violations plus enough
     *   bookkeeping for the CLI to choose an exit code.
     */
    /*
     *   A translation unit the analyser could not finish, and the platform fault
     *   code that stopped it. Recorded rather than fatal: a run that names the one
     *   file it could not read is worth having; a process that vanishes is not.
     *
     *   Or an allocation it made that failed, which is not a defect and is said
     *   so: the fault code is then zero.
     */
    struct FaultedUnit
    {
        std::string file;
        uint32_t    fault = 0U;
        std::string phase;                 // what it was doing, for a bug report
        bool        cpp           = false; // it was a C++ unit, so the C++ count loses it
        bool        out_of_memory = false; // it ran out of memory rather than faulted
    };

    /*
     *   How one translation unit's analysis ended under the fault guard.
     */
    enum class GuardedOutcome
    {
        Completed,  // it ran to its end
        Faulted,    // a hardware fault, or an exception nothing caught: a defect
        OutOfMemory // an allocation it made failed: not a defect
    };

    /**
     * @brief  Run one translation unit's analysis so that a failure inside it costs
     *         that unit and nothing more.
     * @param  work  The unit's analysis.
     * @param  fault Set to the platform fault code when it faulted, zero otherwise.
     * @return How it ended.
     *
     * The fault guard (run_guarded) and one thing more: **an allocation that fails
     * while the unit is analysed costs the unit**, as before the fatal-error
     * handlers were installed -- the new handler throws std::bad_alloc on this
     * thread while this runs, and the run goes on with every other unit, where
     * anywhere else the same failure ends the run with exit 3. Best effort, as the
     * guard is: Clang is built without exceptions, so what its frames held is not
     * released.
     */
    GuardedOutcome run_unit_guarded(const std::function<void()>& work, uint32_t& fault);

    /**
     * @brief  Whether an allocation that fails on this thread now costs one
     *         translation unit rather than the run.
     * @return true while this thread runs a unit's analysis under run_unit_guarded.
     *
     * Asked by the new handler the command line installs (install_fatal_error_handlers):
     * true, and it throws std::bad_alloc for run_unit_guarded to catch; false, and
     * it ends the run with the one out-of-memory error and exit 3.
     */
    bool allocation_failure_costs_one_unit();

    /*
     *   A translation unit that was not handed to Clang, because a directory one of
     *   its compile commands names cannot be made the working directory the unit is
     *   parsed in. Clang does not return such a failure, it ends the process, so the
     *   analyser asks first, the same way, and counts the unit as one that failed to
     *   parse: the run does not complete, exit 3.
     */
    struct UnenterableUnit
    {
        std::string file;      // the source, as the run names it
        std::string directory; // the directory, as its command gives it
        std::string reason;    // why it cannot be entered, as the system says
    };

    /*
     *   A translation unit not parsed because the compiler driver reported an error of
     *   one of its command lines -- an option the target does not have, a value an
     *   option does not take. Clang's tooling layer would parse it anyway, dropping
     *   what the driver rejected: a Cortex-M unit parsed for the host loses its '-mcpu='
     *   and is analysed as code for a machine the build does not target. So the unit is
     *   refused before it is read, counted as one that failed to parse, and named with
     *   what the driver said: the run does not complete, exit 3.
     */
    struct RefusedUnit
    {
        std::string              file;   // the source, as the run names it
        std::vector<std::string> errors; // each error as the driver worded it
    };

    struct AnalysisResult
    {
        Violations violations;
        uint32_t   translation_units    = 0U;    // C and C++ units the run set out to read
        uint32_t   cpp_units            = 0U;    // of those, units of C++
        uint32_t   skipped_units        = 0U;    // units skipped: neither C nor C++
        uint32_t   parse_failures       = 0U;    // units that failed to parse
        bool       database_error       = false; // compilation database unreadable
        bool       no_supported_sources = false; // the database lists no C or C++ at all

        // Of the units analysed, those of each language whose parse reported an error of
        // the language or a fatal one. On a run holding one, Rules 17.4, 2.7 and 2.8,
        // and their MISRA C++ twins, are asked only where nothing the compiler dropped
        // can have cost them a use (recovered_tree_rules()), and the evidence says so.
        uint32_t recovered_c_units   = 0U;
        uint32_t recovered_cpp_units = 0U;

        // Units of each language whose tree the rules never read: refused for the
        // directory a command names, a source missing, a unit that faulted, a command
        // line that contradicts itself -- every unit of whose commands any did not hand
        // the rules a tree. None of its references is in the fact set, so on a run
        // holding one the rules that conclude from a reference nowhere to be seen stand
        // down for what it may name (not_analysed_rules(), mark_lost_uses), and the
        // evidence says so. Faulted units are counted here as well as in faulted_units,
        // refused ones as well as in unenterable_units or refused_units. The units a run
        // READ are translation_units less these, per language.
        uint32_t not_analysed_c_units   = 0U;
        uint32_t not_analysed_cpp_units = 0U;

        // Of the C++ units analysed, those whose build silenced some of the compiler's
        // lifetime warnings MISRA C++ Rule 6.8.1 reads and not the whole family they
        // belong to, so that what the silenced ones say was not asked there and the
        // evidence states the guideline checked in part.
        uint32_t lifetime_partial_cpp_units = 0U;

        // Why the database could not be read, when envy-ast can say; empty otherwise.
        std::string database_problem;

        // Whole-program rules that had findings but were withheld, because the run held
        // fewer than two translation units and they answer from the absence of a
        // reference — see incomplete_program_rules(). Empty on any ordinary run. The CLI
        // says so on stderr rather than letting the gap pass unmentioned.
        std::vector<std::string> withheld_rules;

        // Rule 2.5's header half (--unused-header-macros) had findings and was withheld,
        // the run holding fewer than two units: whether another unit uses a header's
        // macro is exactly what one unit cannot show. False on any other run, and on
        // every run that does not ask for the header half.
        bool header_macros_withheld = false;

        // The same two statements for a run holding a unit it did not analyse, of two
        // units or more: the rules of not_analysed_rules() that stood down for what such
        // a unit may name and so withheld a finding the plan did not disapply -- measured
        // by asking them once more without that standing down -- and whether Rule 2.5's
        // header half, which is not asked on such a run, had such a finding. The CLI says
        // so on stderr. Empty and false on a run every unit of which was read.
        std::vector<std::string> not_analysed_withheld_rules;
        bool                     not_analysed_header_macros_withheld = false;

        // Findings of guidelines the PLAN disapplies, counted per rule ID and then
        // removed from `violations`. They are part of what the run found under the
        // categories the standard publishes — the first line of the evidence report
        // — so they are counted in the same run rather than by a second one under
        // --profile=strict. They are never reported: not in the SARIF, not on
        // stdout, not in the exit code.
        //
        // Counted after the cross-unit collapse and after --no-report, so a count
        // means the same thing as a finding would have: one place, in code the
        // project answers for. A guideline the STANDARD withdrew is not here at all
        // — its findings are neither counted nor reported — and neither is a rule
        // withheld because the run held one unit, which is withheld for the run's
        // shape rather than by the plan.
        std::map<std::string, uint32_t> withheld_by_plan;

        // Units that faulted and were skipped. Their partial facts are discarded
        // entirely: half a unit's declarations would have the whole-program rules
        // reason about a program that does not exist.
        std::vector<FaultedUnit> faulted_units;

        // Units not handed to Clang because a directory their commands name cannot be
        // entered, in the order of their files. Each is counted in parse_failures too.
        std::vector<UnenterableUnit> unenterable_units;

        // Units not parsed because the compiler driver reported an error of their command
        // line, in the order of their files. Each is counted in parse_failures too.
        std::vector<RefusedUnit> refused_units;

        // How many units were served from the result cache and how many were parsed.
        // Both zero on a run that is not caching, which is every run without
        // --incremental. Reported so that a customer can see the cache working — and,
        // more usefully, see it *not* working: a hit rate of zero on an unchanged tree
        // means something in the key is moving that should not be.
        uint32_t cache_hits   = 0U;
        uint32_t cache_misses = 0U;

        // How the guideline re-categorization plan this run used should be named in a
        // report — "embedded", "board-boot (extends embedded)" — or empty for no plan.
        //
        // Carried on the result rather than recomputed at render time: the report
        // header is what tells an auditor which plan the findings were judged against,
        // and by then the run is over. The revised categories themselves are already in
        // the catalog the report renders from.
        std::string profile_name;

        // What the run measured: one entry per function definition and one per
        // file the project owns. Carried with the violations rather than beside
        // them so that every consumer reads one artefact and cannot end up with
        // figures from two different runs.
        Metrics metrics;
    };

    /**
     * @brief  Analyse every translation unit listed in a compilation database.
     * @param  compile_commands_path Path to a compile_commands.json file.
     * @param  catalog               Rule catalog (shared read-only across TU threads).
     * @param  exclude_globs         Source-path globs to skip entirely.
     * @param  no_report_globs       Path globs that are analysed but not reported on.
     *
     * The two are different questions and must not be confused. A unit matched by
     * @p exclude_globs is not part of the program: it is never parsed, so it
     * contributes no declarations and no references, and the whole-program rules judge
     * a program without it. A path matched by @p no_report_globs *is* part of the
     * program — it is parsed and its facts count — but findings located in it are
     * dropped. Vendor code delivered with a project is the case that needs the second:
     * excluding it would make 2.3, 2.8 and 8.7 report the application's own types and
     * symbols as unused, because the code that uses them would be missing.
     * @param  boolean_type    The project's Boolean typedef, or empty for none.
     * @param  jobs            How many translation units to parse at once, or 0 to
     *                         use the machine's hardware concurrency.
     *
     * Measured on musl's 1 315 units (6 physical cores, 12 logical): 4 jobs 7.0 s,
     * 6 jobs 5.9 s, 8 jobs 5.4 s, 12 jobs 4.8 s, 16 jobs 4.8 s. Parsing scales well
     * past the physical core count — hyper-threading is worth 18 % here — and nothing
     * is gained by oversubscribing, so the default is the right one and this exists to
     * let a caller ask for *less*: a run inside `make -jN`, or a shared CI runner where
     * taking every core is antisocial.
     * @param  cache_dir       The .envy-ast directory to cache per-unit results in, or
     *                         empty to analyse every unit afresh. What is cached is
     *                         each unit's findings *and* its whole-program facts --
     *                         Rule 2.5's header facts among them under
     *                         --unused-header-macros -- keyed on the source, the
     *                         compile command, every header read, the catalog, the
     *                         Boolean typedef, whether the run asks
     *                         --unused-header-macros and the binary itself — see
     *                         cache.hpp. A file the database compiles more than once is
     *                         never cached.
     * @param  progress        Report each unit on stderr as it is finished.
     * @param  unused_header_macros Ask Rule 2.5 of the macros the project's HEADERS
     *                         define, over the whole program (--unused-header-macros).
     *                         Off, the rule is answered per unit for each main file's
     *                         macros, as it always has been -- per FILE where the
     *                         database compiles one more than once, a macro one of its
     *                         commands uses being used.
     * @return Violations and run statistics; database_error set if the DB won't load.
     *
     * Translation units are analysed in parallel; each has an independent Clang
     * AST, and the catalog is only read, so no per-TU state is shared.
     */
    AnalysisResult analyze_compilation_database(const std::string& compile_commands_path,
                                                const Catalog&     catalog,
                                                const std::vector<std::string>& exclude_globs,
                                                const std::vector<std::string>& no_report_globs,
                                                const std::string& boolean_type = std::string(),
                                                const std::string& cache_dir    = std::string(),
                                                uint32_t jobs = 0U, bool progress = false,
                                                bool unused_header_macros = false);

    /**
     * @brief  The whole-program rules a run of fewer than two units cannot answer.
     * @return Their rule IDs, in catalog order.
     *
     * These conclude from the absence of a cross-unit reference, so on a one-unit run
     * every symbol the rest of the program uses looks unused. They are withheld rather
     * than reported; the other System rules need no such guard, being silent rather
     * than wrong when there is nothing to compare against.
     */
    const std::vector<std::string>& incomplete_program_rules();

    /*
     *   A rule of incomplete_program_rules() that one unit answers in part, and the part
     *   it answers -- in envy-ast's own words, as the evidence states it.
     */
    struct PartlyAnsweredRule
    {
        std::string rule_id;
        std::string answered; // "an object declared in a block"
    };

    /**
     * @brief  The rules a run of fewer than two units withholds only in part.
     * @return Each with the part one unit answers, in catalog order.
     *
     * Rule 2.8 alone: an object declared in a block can be named only inside its own
     * function, so one unit settles it, and those findings are reported; only the
     * whole-program half, an object with linkage, is withheld. The evidence still has
     * the guideline Not checked on such a run -- a withheld guideline is never given a
     * level -- and says which part was checked and what it found.
     */
    const std::vector<PartlyAnsweredRule>& partly_answered_program_rules();

    /**
     * @brief  The rules a run holding a unit the compiler could not build whole
     *         withholds in part.
     * @param  cpp The unit's language: MISRA C++ when true, MISRA C otherwise.
     * @return Each with the part such a run still answers, in catalog order.
     *
     * Clang recovers from an error by dropping what it could not build, and three
     * guidelines of each standard answer from what a function or a program lacks: Rules
     * 17.4, 2.7 and 2.8, and MISRA C++ Rules 9.6.5, 0.2.2 and 0.2.1. They stand down in
     * a function holding an error and after a fatal one, and Rules 2.8 and 0.2.1 as
     * well for an object outside a function that an error of its unit may follow and,
     * Rule 2.8, for every object of external linkage of the run; in a C++ unit holding
     * an error, Rules 0.2.1 and 0.2.2 stand down everywhere in it, an error in a class
     * template dropping uses that no diagnostic names. A guideline withheld on a run is
     * never given a level, so on a run holding such a unit the evidence has them Not
     * checked, counts what the rest found, and says which part was checked.
     */
    const std::vector<PartlyAnsweredRule>& recovered_tree_rules(bool cpp);

    /**
     * @brief  What a run holding a unit of the OTHER language the compiler could not
     *         build whole withholds of a standard none of whose units recovered.
     * @param  cpp The standard: MISRA C++ when true, MISRA C otherwise.
     * @return Each with the part such a run still answers; empty for MISRA C++.
     *
     * Rule 2.8 alone: a C++ unit names a C object through C language linkage, so a
     * C++ unit that recovered may have dropped the only use of one, and the guideline
     * stands down for every object of external linkage. Rule 0.2.1 never asks about
     * an object of external linkage, so a C unit's recovery costs MISRA C++ nothing.
     */
    const std::vector<PartlyAnsweredRule>& recovered_elsewhere_rules(bool cpp);

    /**
     * @brief  The rules a run holding a unit it did not analyse withholds.
     * @param  cpp          The standard: MISRA C++ when true, MISRA C otherwise.
     * @param  own_language Whether a unit of that standard's language was not analysed;
     *                      false for MISRA C where only a C++ unit was not.
     * @return Each with the part such a run still answers, in catalog order; an empty
     *         part for a guideline it cannot answer at all.
     *
     * A unit whose tree the rules never read -- refused for its directory, its source
     * missing, faulted -- holds references nothing saw, so the rules that conclude from
     * a reference nowhere to be seen stand down for what it may name: anything a header
     * declares, and a C object or function of external linkage, which a C++ unit names
     * through C language linkage (mark_lost_uses). Rule 8.7 asks only of what has
     * external linkage, and answers nothing on such a run. A guideline withheld on a
     * run is never given a level, so the evidence has each Not checked, counts what the
     * rest found, and says which part was checked.
     */
    const std::vector<PartlyAnsweredRule>& not_analysed_rules(bool cpp, bool own_language);

    /**
     * @brief  Where Clang's resource headers were found for this installation.
     * @return The directory, or empty when neither location has it.
     *
     * Not decoration: without this directory a LibTooling driver mis-derives it
     * from the executable's path and silently falls back to the host toolchain's
     * headers, under which va_arg is a macro and R021 fires on every va_list
     * parameter. A run with it missing produces confident nonsense, so the CLI
     * reports it rather than letting that be the first symptom.
     */
    std::string clang_resource_directory();

    /**
     * @brief  Analyse source files named directly, with one command line for all.
     * @param  paths           The translation units to read, already discovered.
     * @param  args            Compiler arguments applied to every one of them.
     * @param  catalog         Rule catalog (shared read-only across TU threads).
     * @param  exclude_globs   Source-path globs to skip entirely.
     * @param  no_report_globs Path globs that are analysed but not reported on.
     * @return Violations and run statistics, as the database entry point returns.
     *
     * The convenience path behind `envy-ast analyse <path>...`. It runs the identical
     * pipeline — parallel per-unit parsing, then the whole-program phase over the
     * merged facts — so passing several files here analyses them as one program,
     * exactly as a compilation database listing them would.
     *
     * **What it cannot do is state different flags for different units.** A compilation
     * database carries a command line per translation unit; this carries one for all of
     * them. Where a project's units genuinely differ — a per-directory define, a
     * generated include path — the results are wrong rather than incomplete, and no
     * warning from here can detect it. That is why the database remains the input the
     * product is built around.
     */
    /*
     *   The language standard to parse each unit at, one per language.
     *
     *   A standard is the one compiler flag that cannot be shared across a mixed
     *   tree. Everything else on a single command line is merely approximate when
     *   units differ -- an include path that is wrong for some file loses findings.
     *   `-std=c11` reaching a .cpp is different in kind: Clang then parses C++ as C,
     *   and what comes back is not a weaker answer but a confident wrong one, in the
     *   other standard's rules. Measured 2026-09-07 on a three-line C++ file, which
     *   drew R017, R034, R042, R082 and R207 -- MISRA C findings, one of them
     *   Mandatory, about code that is correct.
     *
     *   Either may be empty, which means "do not say": the compiler's own default
     *   for that language is then used, which is right for it by construction.
     */
    struct LanguageStandards
    {
        std::string c;   ///< e.g. "c11"; empty to leave the C units alone.
        std::string cxx; ///< e.g. "c++17"; empty to leave the C++ units alone.
    };

    AnalysisResult analyze_sources(const std::vector<std::string>& paths,
                                   const std::vector<std::string>& args, const Catalog& catalog,
                                   const std::vector<std::string>& exclude_globs,
                                   const std::vector<std::string>& no_report_globs,
                                   const std::string&              boolean_type = std::string(),
                                   const LanguageStandards& standards = LanguageStandards(),
                                   bool progress = false, bool unused_header_macros = false);

    /**
     * @brief  Analyse a single source file with explicit compiler arguments.
     * @param  path    Source file to parse.
     * @param  args    Compiler arguments (e.g. { "-std=c11" }).
     * @param  catalog Rule catalog, used to fill each violation's metadata.
     * @return Violations found, in deterministic order.
     *
     * Used by the test corpus, which drives files directly without a database.
     * Single-translation-unit rules only — the whole-program rules need several
     * files (see analyze_source_files).
     */
    Violations analyze_source_file(const std::string&              path,
                                   const std::vector<std::string>& args, const Catalog& catalog,
                                   const std::string& boolean_type = std::string());

    /**
     * @brief  Analyse several source files together as one program.
     * @param  paths   Source files that form the program.
     * @param  args    Compiler arguments (e.g. { "-std=c11" }).
     * @param  catalog Rule catalog, used to fill each violation's metadata.
     * @param  unused_header_macros Ask Rule 2.5's header half, as
     *                 --unused-header-macros does (a group's '//@unused-header-macros').
     * @return Combined violations, including whole-program ("System") findings.
     *
     * Each file is parsed as its own translation unit; symbol facts are gathered
     * across all of them and the System rules run over the merged set. Used by the
     * test corpus to drive multi-file "system" cases without a database.
     */
    Violations analyze_source_files(const std::vector<std::string>& paths,
                                    const std::vector<std::string>& args,
                                    const Catalog& catalog, bool unused_header_macros = false);

    /*
     *   What a set of translation units turns out to be, WITHOUT analysing any of it.
     *
     *   Every figure here is one the analyser works out before it parses anything, and
     *   every one of them is a question a caller outside this process cannot answer for
     *   itself. Which language a unit is written in is decided by a `-x` flag when the
     *   build states one and otherwise by Clang's own driver table — so a build that
     *   compiles a `.c` as C++ is read correctly, which no extension test would manage.
     *
     *   It is what `envy-ast describe` reports, and the reason that command exists: the
     *   viewer must not open a compilation database to count it, nor adopt this module's
     *   idea of which extensions name a translation unit. A wrong file list does not
     *   degrade the whole-program rules, it inverts them, so the file list is not a
     *   thing to be worked out twice.
     */
    struct UnitSurvey
    {
        bool        readable = false; ///< Whether the input could be read at all.
        std::string problem;          ///< Why not, when it could not.

        uint32_t total   = 0U; ///< Units envy-ast would analyse.
        uint32_t c       = 0U; ///< Of those, written in C.
        uint32_t cpp     = 0U; ///< Of those, written in C++.
        uint32_t skipped = 0U; ///< Units in neither language: assembly, a resource script.

        /*
         *   The deepest directory holding every entry's source file, absolute, normal
         *   and `/`-separated; empty when the input could not be read or its files
         *   share no directory (two drives). Filled for a database only -- a caller
         *   naming its sources directly already knows where they are.
         *
         *   It is what a viewer offers as the project root of a database run, since a
         *   CMake database sits in `build/`, which is where a clean build deletes and
         *   a `.gitignore` hides. Every entry counts, those in neither language
         *   included: an assembly file is still one of the project's sources.
         */
        std::string source_root;
    };

    /**
     * @brief  Survey a compilation database without analysing it.
     * @param  compile_commands_path The database.
     * @return What it holds, or why it could not be read.
     */
    UnitSurvey survey_compilation_database(const std::string& compile_commands_path);

    /**
     * @brief  Survey translation units named directly, without analysing them.
     * @param  paths The units.
     * @return What they are. Always readable: the caller already holds the list.
     *
     * The language comes from the extension alone here, which is all there is to go
     * on: a file named on a command line carries no compile command to state a `-x`.
     */
    UnitSurvey survey_sources(const std::vector<std::string>& paths);
} // namespace envy_ast
