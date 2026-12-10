/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: cache.hpp
* Description: The per-translation-unit result cache behind `analyse
*              --incremental`.
*
* Comment: Every run re-parses every unit, changed or not, and for the CI use
*          this tool is built for that is the largest piece of wasted work — it
*          grows with the customer's codebase rather than with ours.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <cstdint>

#include <string>
#include <vector>

#include <catalog/catalog.hpp>
#include <metrics/metrics.hpp>
#include <rules/rules.hpp>
#include <violation/violation.hpp>

namespace envy_ast
{
    /*
     *   A header a translation unit read, and what it held when it was read.
     */
    struct CachedHeader
    {
        std::string path;
        std::string digest;
    };

    /*
     *   Everything one translation unit produced, and the headers it produced it
     *   from. The outputs are exactly what the per-unit pass fills in: the findings,
     *   the two fact sets the whole-program phase merges, Rule 2.5's header facts on a
     *   run asking for them, and the metrics.
     */
    struct CachedUnit
    {
        std::string               source; // the unit this answers for, for diagnosis
        std::vector<CachedHeader> headers;
        Violations                violations;
        SymbolFacts               facts;
        UsageFacts                usage;
        uint32_t                  parse_failures = 0U; // 0 or 1

        // The parse reported an error of the language or a fatal one, so the rules that
        // answer from what a function lacks were asked only where the compiler built
        // the tree whole -- which the evidence states of the run. Cached because a
        // reused unit's evidence must say what the fresh run's did.
        bool recovered_tree = false;

        // The build silenced part of the lifetime warnings MISRA C++ Rule 6.8.1 reads,
        // which the evidence states of the run. Cached for the same reason as the flag
        // above.
        bool lifetime_partly_silenced = false;

        // Rule 2.5's header half, on a run asking --unused-header-macros; empty on any
        // other. A fact the whole-program phase reads like the two above, so a reused
        // unit that left it behind would have the phase judge a program missing that
        // unit's uses -- and report as unused a macro the reused unit expands.
        HeaderMacroFacts header_macros;

        // The unit's measurements. Cached for the same reason the facts are:
        // a reused unit that returns its findings but not its metrics makes the
        // second run report a *partial* set, and silently, since no total is
        // cross-checked against anything.
        Metrics metrics;
    };

    /*
     *   The cache itself: a directory of one entry per translation unit, each named
     *   by the key that answers for it.
     *
     *   Closed unless open() is called, and a closed cache answers "miss" to
     *   everything and stores nothing — which is what an ordinary run does, since the
     *   cache is opt-in.
     */
    class UnitCache
    {
    public:
        UnitCache() = default;

    public:
        /**
         * @brief Open the cache for one run.
         * @param envy_ast_dir      The project's .envy-ast directory.
         * @param run_fingerprint What is common to every unit of this run — see
         *                        fingerprint_of_run().
         */
        void open(const std::string& envy_ast_dir, const std::string& run_fingerprint);

        /**
         * @brief Whether entries will actually be looked up and written.
         * @return True once open() has been called with a usable directory.
         */
        bool is_open() const;

        /**
         * @brief The key that answers for one translation unit.
         * @param source  The unit's path.
         * @param command Its compile command, verbatim, as the database gives it.
         * @return        A hex digest, or an empty string when the source is unreadable.
         */
        std::string key_for(const std::string&              source,
                            const std::vector<std::string>& command) const;

        /**
         * @brief Read the entry for a key, if it is still good.
         * @param key   The key from key_for().
         * @param entry Filled in on a hit.
         * @return      True only when the entry exists *and* every header it names
         *              still holds what it held; a changed header is a miss.
         */
        bool load(const std::string& key, CachedUnit& entry) const;

        /**
         * @brief Write the entry for a key.
         * @param key   The key from key_for().
         * @param entry What the unit produced, and the headers it read.
         */
        void save(const std::string& key, const CachedUnit& entry) const;

        /**
         * @brief Delete every entry this run did not use.
         * @param keys The keys looked up during the run.
         *
         * Without it the directory keeps an entry for every version of every file
         * that has ever been analysed here. With it the cache is the size of the
         * program, which is the only size worth carrying.
         */
        void sweep(const std::vector<std::string>& keys) const;

    private:
        std::string directory;
        std::string fingerprint;
        bool        opened = false;
    };

    /**
     * @brief  The content of a file, hashed.
     * @param  path The file to read.
     * @return A hex digest, or an empty string when the file cannot be read.
     *
     * Exposed because the analyser records a digest per header as it writes an
     * entry, and the two must be computed the same way as the ones load() checks.
     */
    std::string digest_of_source_file(const std::string& path);

    /**
     * @brief  What is common to every unit of one run, hashed.
     * @param  catalog        The rule catalog the run will use.
     * @param  boolean_type   The project's Boolean typedef, or empty.
     * @param  unused_header_macros Whether the run asks Rule 2.5's header half: a unit
     *                        analysed without it carries none of the facts the half
     *                        reads, so the two runs must not share an entry.
     * @return A hex digest that changes whenever any of them does.
     *
     * The analyser's own version is folded in, so a new binary invalidates
     * everything: a detector change is exactly the case where a stale answer would
     * be silently wrong.
     */
    std::string fingerprint_of_run(const Catalog& catalog, const std::string& boolean_type,
                                   bool unused_header_macros);
} // namespace envy_ast
