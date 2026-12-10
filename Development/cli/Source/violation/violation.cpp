/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: violation.cpp
* Description: Deterministic ordering for envy_ast::Violation collections.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Report a macro's
*                                    use-site violations at
*                                    each use, and name the
*                                    macro chain
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "violation.hpp"

#include <algorithm>
#include <tuple>

namespace envy_ast
{
    bool violation_precedes(const Violation& lhs, const Violation& rhs)
    {
        // The message is part of the key, not decoration. Two
        // findings of one rule at one location differ only in what
        // they say — Rule 8.3 names the parameter, Rule 5.9 names
        // the other declaration — and a stable sort would then
        // leave them in whatever order the worker threads
        // happened to produce them. The exported report is a
        // public contract; its order must not depend on
        // scheduling, and the result cache made that visible by
        // changing the order a unit's findings arrive in.
        if (std::tie(lhs.file, lhs.line, lhs.column, lhs.rule_id, lhs.message) !=
            std::tie(rhs.file, rhs.line, rhs.column, rhs.rule_id, rhs.message))
        {
            return std::tie(lhs.file, lhs.line, lhs.column, lhs.rule_id, lhs.message) <
                   std::tie(rhs.file, rhs.line, rhs.column, rhs.rule_id, rhs.message);
        }

        // And the macro expansion behind the finding, last. Two copies of one finding
        // can come from different expansions -- a use site that reached one header line
        // through two macros, or a constant written in a macro body and expanded in
        // two units -- and the collapse after the sort keeps the first copy, related
        // locations and all. Ordered here, that copy is the same on every run. Where in
        // a macro a use-site finding was written comes first: two of those are two
        // findings, not copies, and are kept apart (Violation::written_at).
        if (lhs.written_at != rhs.written_at)
        {
            return lhs.written_at < rhs.written_at;
        }

        return std::lexicographical_compare(
            lhs.related.begin(), lhs.related.end(), rhs.related.begin(), rhs.related.end(),
            [](const RelatedLocation& a, const RelatedLocation& b)
            {
                return std::tie(a.file, a.line, a.column, a.message) <
                       std::tie(b.file, b.line, b.column, b.message);
            });
    }

    void sort_violations(Violations& violations)
    {
        /*
         *   std::sort, not std::stable_sort.
         *
         *   Stability would only matter if two findings could tie, and the key is total
         *   for anything that survives: two findings equal on file, line, column, rule
         *   and message are the same finding seen from two translation units, and the
         *   collapse that follows keeps one of them. Every other field they carry is
         *   derived from the rule id, except the macro expansion behind it, which the key
         *   orders last -- so which copy survives is decided by the key, not the threads.
         *
         *   stable_sort allocates a buffer the size of the input for a guarantee nothing
         *   here needs. Measured on musl 45 739 findings: 867 ms to 607 ms for one word.
         *
         *   Ranking the file and rule strings into integers was tried on top of this and
         *   removed again: it bought 88 ms for ninety lines, because permuting a struct
         *   holding seven std::strings costs about what the string comparisons did.
         */
        std::sort(violations.begin(), violations.end(), violation_precedes);
    }
} // namespace envy_ast
