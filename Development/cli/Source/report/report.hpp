/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: report.hpp
* Description: HTML and SARIF report generation.
*
* Comment: Exported reports are the stable public contract. SARIF is the CI
*          integration path; HTML is for human review.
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
#include <violation/violation.hpp>

namespace envy_ast
{
    /*
     *   One file the run read, as the SARIF lists it in
     *   `run.artifacts[]`.
     *
     *   A file the customer holds is named by its absolute path, like every result
     *   is. A plan shipped with envy-ast is named by its file name under the
     *   `ENVY_AST_PROFILES` base instead, so that the installation's path never
     *   enters the SARIF, nor its digest, nor the evidence document ID that rests
     *   on that digest.
     */
    struct SarifInputArtifact
    {
        std::string role; // "compilation-database" | "configuration" | "plan" | "deviations"
        std::string uri;  // absolute and '/'-separated, or a file name under the base
        std::string uri_base_id; // "ENVY_AST_PROFILES" for a shipped plan, empty otherwise
        std::string sha256;      // lower-case hexadecimal
    };

    /*
     *   Which document the record behind a suppression was written in, and its
     *   number there.
     *
     *   Counted within its source, never across the merged list: a position in the
     *   merge moves for every project the day a release adds one record to the
     *   shipped `embedded` plan, and a reference a review quoted would then name
     *   another record.
     */
    struct SarifRecordSource
    {
        std::string source;     // "inherited" | "plan" | "deviations"
        uint32_t    index = 0U; // 0-based, within the source
        std::string plan;       // the shipped plan an inherited record came from
    };

    /*
     *   What the SARIF says about where its findings' judgement came from: the
     *   inputs, hashed, and one source per record of the merged plan, indexed by
     *   Violation::deviation_record. Both are additive to the format.
     */
    struct SarifProvenance
    {
        std::vector<SarifInputArtifact> artifacts;
        std::vector<SarifRecordSource>  records;
    };

    /**
     * @brief  Write a file whole or not at all.
     * @param  out_dir   Destination directory (created if needed).
     * @param  file_name The name to write under it.
     * @param  content   The whole file, already rendered.
     * @return true when the file is in place with exactly @p content.
     *
     * Written to `<file_name>.partial` beside the destination and renamed over it,
     * so a reader never sees half a report: a half-written SARIF and a complete one
     * look alike to a pipeline that only asks whether the file exists. A failed
     * write removes the temporary file and leaves any earlier file where it was.
     */
    bool write_file_atomic(const std::string& out_dir, const std::string& file_name,
                           const std::string& content);

    /**
     * @brief  Write a SARIF 2.1.0 report to <out_dir>/envy-ast.sarif.
     * @param  violations Violations to render.
     * @param  catalog    Rule catalog, for the per-rule reporting descriptors.
     * @param  out_dir    Destination directory (created if needed).
     * @param  plan       Name of the guideline re-categorization plan the run used,
     *                    or empty when it used none.
     * @return true on success.
     *
     * A deviated finding is rendered as a SARIF suppression — the format has the
     * field, and it says exactly what a deviation is: reported, justified, and not
     * counted as a failure. An approved deviation is "accepted"; an unapproved one
     * is "underReview", because a record nobody has signed is a proposal.
     *
     * @param  provenance The run's inputs, hashed, and where each record of the
     *                    merged plan was written. The artifacts are emitted on every
     *                    run; a suppression names its record's source and index
     *                    whenever @p provenance has an entry for it.
     */
    bool write_sarif(const Violations& violations, const Catalog& catalog,
                     const std::string& out_dir, const std::string& plan = std::string(),
                     const SarifProvenance& provenance = SarifProvenance());

    /**
     * @brief  Write a self-contained HTML report to <out_dir>/envy-ast.html.
     * @param  violations Violations to render.
     * @param  catalog    Rule catalog, for the rule legend.
     * @param  out_dir    Destination directory (created if needed).
     * @param  plan       Name of the guideline re-categorization plan the run used,
     *                    or empty when it used none.
     * @return true on success.
     */
    bool write_html(const Violations& violations, const Catalog& catalog,
                    const std::string& out_dir, const std::string& plan = std::string());

    /**
     * @brief  Write the code metrics to <out_dir>/envy-ast-metrics.json.
     * @param  metrics What the run measured.
     * @param  out_dir Destination directory (created if needed).
     * @return true on success.
     *
     * **Metrics are deliberately not carried in SARIF.** That format describes the
     * results of an analysis and has no notion of a measurement, so they could only
     * travel in a property bag that every existing consumer ignores — a contract
     * nobody reads and we would still have to keep. They get an artefact of their
     * own instead, and it is a public contract like the other two: `.envy-ast/` is
     * internal and its layout may change, so without this a customer has no stable
     * way to get metrics out in CI.
     *
     * The summary is computed here rather than left to the reader, because the GUI
     * computes nothing and two consumers that each derive their own totals will
     * eventually disagree about them.
     */
    bool write_metrics(const Metrics& metrics, const std::string& out_dir);

} // namespace envy_ast
