/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: violation.hpp
* Description: The envy_ast::Violation finding type and its collection.
*
* Comment: One Violation is one rule broken at one source location. This is the
*          user-facing and internal term for a diagnostic.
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

#pragma once

#include <cstdint>

#include <string>
#include <vector>

namespace envy_ast
{
    /*
     *   A place a finding is related to, besides its own: where a macro that produced
     *   the construct is defined, or where it was expanded. SARIF carries these as a
     *   result's relatedLocations; the message says what each place is.
     */
    struct RelatedLocation
    {
        std::string file;        // Source file path, spelled as Violation::file is
        uint32_t    line   = 0U; // 1-based line
        uint32_t    column = 0U; // 1-based column
        std::string message;     // Original envy-ast wording: what this place is
    };

    /*
     *   A single finding: one rule broken at one source location. Every field
     *   appears in every output format. `message` is
     *   always original envy-ast wording — never text from the referenced standard.
     */
    struct Violation
    {
        std::string rule_id;      // envy-ast rule ID, e.g. "R001"
        std::string standard_ref; // External reference, number only
        std::string category;     // "Mandatory" | "Required" | "Advisory"
        std::string severity;     // envy-ast severity, e.g. "warning"
        std::string file;         // Source file path
        uint32_t    line   = 0U;  // 1-based line
        uint32_t    column = 0U;  // 1-based column
        std::string message;      // Original envy-ast wording

        // The same file, canonically — the identity behind the spelling in `file`.
        //
        // Reporting scope is "every file the project owns", so a finding in a header
        // is produced once per translation unit that includes it and has to be
        // collapsed to one. Two units can spell one header differently (a relative
        // path, a different include root), so the spelling cannot answer "is this the
        // same place?" — which is the lesson Rule 8.5 taught the whole-program engine,
        // where SymbolFact::file_key exists for the same reason.
        //
        // Internal: `file` is what a reader is shown and what --no-report matches
        // against; this is only ever compared.
        std::string file_key;

        // Whether a guideline re-categorization plan's deviation record covers this
        // finding: "approved" when the record has been agreed, "proposed" when one
        // exists but nobody has signed it, empty when none applies.
        //
        // A deviated finding is *not* removed. Compliance 2020 wants the deviations
        // listed — they are the evidence an auditor asks for — so the finding stays in
        // the report and stays counted, and only the exit code stops treating it as a
        // failure. That is the difference between a compliance tool and a linter:
        // "off" loses the argument, "on" without deviations makes the build fail
        // forever, and this is the missing third state.
        //
        // Approved and proposed are kept apart because envy-ast *ships* deviation
        // records in its built-in profiles. They are starting points to be reviewed
        // and signed, so an unsigned one must document the intent without quietly
        // weakening the build.
        std::string deviation;

        // The record's rationale, carried with the finding so a report can show why
        // the violation is permitted without re-reading the plan. SARIF puts it in a
        // suppression's justification.
        std::string deviation_rationale;

        // WHICH record governs this finding: its position in the merged plan's
        // `deviations` — inherited records first, then the plan's own, then those of
        // the --deviations file — or -1 when no record covers it.
        //
        // Set in the same statement as `deviation`, under the same last-wins rule, so
        // the two cannot disagree: a record that also matched but lost to a later one
        // is listed by apply_deviations as having been overridden, and is never named
        // here. Before it, a report could say a finding was deviated but not by what,
        // and a document had to link a finding to a record by guideline, which is
        // wrong the moment one guideline carries two records.
        //
        // Never written into the cache in any other state: deviations are applied
        // after the analysis, and the cache key carries the binary's own identity, so
        // an entry from before this member existed is not read back.
        int32_t deviation_record = -1;

        // The macro expansion behind the finding, when one is: each macro the construct
        // came through, at the place in its definition the construct was written, from
        // the outermost inwards -- and, for a finding reported where its tokens were
        // written rather than where they were used, the place the macro was expanded.
        // Empty for a finding no macro was involved in. See RuleReporter for which of
        // the two places is the finding's own.
        std::vector<RelatedLocation> related;

        // For a finding reported where a macro is USED, the place in the macro its
        // construct was written, canonically: "path:line:column". Empty otherwise.
        //
        // Internal, and part of every key that collapses copies of one finding. One
        // expansion can form two violations of one guideline -- MIN2 inside CLAMP_HIGH
        // makes three dead operations of one statement -- and all of them are reported
        // at the one place the macro is used, with one message. Without this they were
        // one finding, and a deviation argued for one would have covered the others
        // unread. Canonical, like file_key, so that two units spelling the header
        // differently still collapse their copies.
        std::string written_at;
    };

    using Violations = std::vector<Violation>;

    /**
     * @brief  Whether one violation sorts before another.
     * @param  lhs Left-hand finding.
     * @param  rhs Right-hand finding.
     * @return true when lhs comes first.
     *
     * Exposed so that a caller can *check* the order without repeating the key. The
     * analyzer sorts once and then only removes elements, and asks this whether the
     * survivors are still ordered rather than sorting a second time; two copies of the
     * key would be two things to keep in step.
     */
    bool violation_precedes(const Violation& lhs, const Violation& rhs);

    /**
     * @brief Order violations deterministically, independent of parallelism.
     * @param violations Collection sorted in place by (file, line, column, rule_id).
     *
     * Stable ordering is required so CI diffs stay meaningful.
     */
    void sort_violations(Violations& violations);
} // namespace envy_ast
