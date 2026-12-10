/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: metrics.hpp
* Description: Code metrics — size, function count and cyclomatic complexity.
*
* Comment: Metrics are computed by the CLI, never by the GUI, and are stored
*          beside the violations so that every consumer reads the same numbers.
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

namespace clang
{
    class ASTContext;
} // namespace clang

namespace envy_ast
{
    /*
     *   One function definition, and what it costs to read.
     *
     *   Definitions only: a declaration has no body, so it has no complexity and no
     *   extent. A function declared in a header and defined in one .c file is one
     *   entry, at the definition.
     */
    struct FunctionMetric
    {
        std::string file;            // where the definition is written
        std::string name;            // qualified name, as a reader would say it
        uint32_t    line       = 0U; // 1-based line of the definition
        uint32_t    lines      = 0U; // lines the definition spans, brace to brace
        uint32_t    parameters = 0U;
        uint32_t    cyclomatic = 1U; // see the note below — never less than 1

        // The same file canonically, for collapsing one definition seen by several
        // translation units. An inline function in a header is parsed once per unit
        // that includes it, and two units may spell that header differently — the
        // same reason Violation carries file_key.
        std::string file_key;
    };

    /*
     *   One source file the project owns.
     *
     *   `lines` counts every physical line; `code_lines` counts the lines that carry
     *   at least one real token, which is what "lines of code" is usually taken to
     *   mean. Both are given rather than one, because the ratio is the interesting
     *   part and neither number alone can be turned into the other.
     */
    struct FileMetric
    {
        std::string file;
        uint64_t    bytes            = 0U; // physical size
        uint32_t    lines            = 0U; // physical lines
        uint32_t    code_lines       = 0U; // lines holding at least one token
        uint32_t    functions        = 0U; // definitions written in this file
        uint32_t    cyclomatic_total = 0U; // summed over those definitions
        uint32_t    cyclomatic_max   = 0U; // the worst one in the file

        std::string file_key;
    };

    /*
     *   Everything one run measured.
     */
    struct Metrics
    {
        std::vector<FileMetric>     files;
        std::vector<FunctionMetric> functions;
    };

    /**
     * @brief  Measure one translation unit.
     * @param  context The parsed unit.
     * @param  out     Appended to; never cleared, so a caller may accumulate.
     *
     * Reporting scope matches the rules': every file that is not a system header.
     * A header's inline function is therefore measured once per unit that includes
     * it, and the duplicates are collapsed later by merge_metrics().
     *
     * **Template instantiations are not measured.** An instantiation is generated,
     * not written, and its nodes carry the pattern's source locations — so counting
     * them would report one written function many times, with a complexity that
     * varies by argument. The pattern is measured once, like any other definition.
     *
     * ### What cyclomatic complexity counts here
     *
     * One, plus one for each of: `if`; `for`, `while`, `do`; each `case` label
     * (`default` adds nothing, being the fall-through, not a decision); each `&&`
     * and `||`, which are decisions because they short-circuit; each `?:`; and each
     * `catch` handler. A `goto` adds nothing — McCabe over a real CFG would count
     * the edge, but no shipping tool does, and a figure nobody can compare is worth
     * less than a conventional one.
     */
    void collect_metrics(clang::ASTContext& context, Metrics& out);

    /**
     * @brief  Merge per-unit measurements into one set, collapsing duplicates.
     * @param  parts One entry per translation unit, in any order.
     * @param  out   The merged, deduplicated and deterministically ordered result.
     *
     * Two units that include the same header each measure it, so the merge is where
     * a header stops being counted once per includer. A file's totals are recomputed
     * from the surviving functions rather than summed across units, since summing
     * would multiply a header's functions by the number of units that read it.
     */
    void merge_metrics(const std::vector<Metrics>& parts, Metrics& out);

    /**
     * @brief  Drop measurements of files a report should not mention.
     * @param  metrics    Filtered in place.
     * @param  path_globs The --no-report globs, already resolved to globs.
     *
     * The same question the violations answer: a path that is part of the program
     * but not the customer's to answer for is measured — its functions are real and
     * its facts count — and then left out of what is reported.
     */
    void filter_metrics(Metrics& metrics, const std::vector<std::string>& path_globs);
} // namespace envy_ast
