/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: evidence.hpp
* Description: The compliance evidence model — every figure the evidence report
*              states, computed once and verified before anything is written —
*              and its machine rendering, envy-ast-evidence.json.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      State MISRA C:2025's
*                                    published size beside
*                                    the catalog's
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <cstddef>
#include <cstdint>

#include <string>
#include <tuple>
#include <vector>

#include <analyzer/analyzer.hpp>
#include <catalog/catalog.hpp>
#include <profile/profile.hpp>
#include <report/report.hpp>
#include <violation/violation.hpp>

namespace envy_ast
{
    /*
     *   One file the evidence rests on, before it is named for the document.
     *
     *   `path` is how the run reached it; the evidence names it relative to the
     *   working directory, and a plan shipped with envy-ast by `shipped:<name>`
     *   rather than by where it is installed.
     */
    struct InputFile
    {
        std::string role; // "compilation-database" | "configuration" | "plan" | "deviations"
        std::string path; // as the run read it
        std::string shipped_name; // the shipped plan's name; empty for a project's file
        std::string sha256;       // lower-case hexadecimal
    };

    /**
     * @brief  Hash every input file the run read, in the evidence's fixed order.
     * @param  compile_db  The compilation database, or empty for a run over sources.
     * @param  config_path The analyser configuration; skipped when it does not exist.
     * @param  profile     The merged plan: its chain and its --deviations file.
     * @param  out         Receives the files: database, configuration, each plan in
     *                     the chain base first, deviations file.
     * @param  problem     Names the file that could not be read.
     * @return false when a file the run read cannot be read again to hash it.
     */
    bool collect_input_files(const std::string& compile_db, const std::string& config_path,
                             const Profile& profile, std::vector<InputFile>& out,
                             std::string& problem);

    /**
     * @brief  What the SARIF says about the run's inputs and its records.
     * @param  files   The run's input files, as collect_input_files gives them.
     * @param  profile The merged plan, one record source per position in it.
     * @return The artifacts and the record sources write_sarif emits.
     */
    SarifProvenance sarif_provenance(const std::vector<InputFile>& files,
                                     const Profile&                profile);

    /*
     *   A guideline the run checked, and gives a level, over only part of what it
     *   covers -- in envy-ast's own words, as the evidence states it.
     *
     *   Not a withheld guideline: that is Not checked (withheld_in_part, below). This
     *   one stands at its level, and the evidence says what the level is a statement
     *   about -- in the scope (E.4), on the guideline's own status, and in E.5, which
     *   counts it apart from the guidelines checked in full. Rule 2.5: without
     *   --unused-header-macros, or on a single unit, a macro a project header defines
     *   is not asked. MISRA C++ Rules 6.4.3 and 28.6.2, on every run holding C++: what
     *   nothing instantiates of a template is not asked.
     */
    struct CheckedInPart
    {
        std::string rule_id;
        std::string checked;     // "each unit's main-file macros"
        std::string not_checked; // what is left, and why
    };

    /*
     *   What the run covered (the design's E.4). Filled by the caller from the
     *   command line and the analysis. Whether the run was incremental, and how
     *   many threads it used, are deliberately absent: the output does not
     *   depend on them.
     */
    struct EvidenceScope
    {
        uint32_t                 c_units        = 0U;
        uint32_t                 cpp_units      = 0U;
        uint32_t                 skipped_units  = 0U; // written in neither language
        uint32_t                 parse_failures = 0U;
        std::vector<std::string> faulted_units;       // as the run named them
        std::vector<std::string> excludes;            // --exclude, exactly as given
        std::vector<std::string> no_report;           // --no-report, exactly as given
        bool                     single_unit = false; // the run held fewer than two units
        std::vector<std::string> withheld_rules;      // withheld for the run's shape

        // Of withheld_rules, those the run withheld only in part, each with the part
        // it answered and reported (partly_answered_program_rules()).
        std::vector<PartlyAnsweredRule> withheld_in_part;

        // The rules a run holding a unit the compiler could not build whole withholds in
        // part, each with the part it still answered and reported
        // (recovered_tree_rules()): filled for a standard only when a unit of its
        // language recovered from an error. Not checked, like the two lists above, since
        // a guideline withheld on a run is given no level.
        std::vector<PartlyAnsweredRule> withheld_in_recovered;

        // The rules a run holding a unit it did not analyse withholds -- refused for its
        // directory, its source missing, faulted -- each with the part it still answered
        // and reported (not_analysed_rules()), an empty part for one it answered nothing
        // of: filled for a standard only when a unit that can name its entities was not
        // analysed. Not checked, like the lists above.
        std::vector<PartlyAnsweredRule> withheld_not_analysed;

        // Guidelines checked, and given a level, over part of what they cover.
        std::vector<CheckedInPart> checked_in_part;

        std::string boolean_type;
        bool        direct_sources = false; // sources named, no database
    };

    /*
     *   Everything the model is computed from. The references are the run's own
     *   objects, read and never changed.
     */
    struct EvidenceInputs
    {
        EvidenceInputs(const Catalog& catalog_in, const Profile& profile_in,
                       const DeviationOutcome& outcome_in, const Violations& violations_in,
                       const AnalysisResult& result_in, const ComplianceSummary& summary_in);

        const Catalog&           catalog; // after the plan was applied
        const Profile&           profile; // merged: inherited, the plan's own, the file's
        const DeviationOutcome&  outcome;
        const Violations&        violations; // as apply_deviations left them
        const AnalysisResult&    result;
        const ComplianceSummary& summary;

        EvidenceScope            scope;
        std::vector<InputFile>   files;        // collect_input_files, in its order
        std::vector<std::string> invocation;   // the arguments after `analyse`, as given
        std::string              project_name; // --project-name, or empty for not stated
        std::string              revision;     // --revision, or empty for not stated
    };

    /*
     *   The four levels, and Not checked, which is not a level.
     */
    enum class GuidelineLevel : uint8_t
    {
        Compliant,
        Deviations,
        Violations,
        Disapplied,
        NotChecked
    };

    /*
     *   Why a guideline is Not checked on this run.
     */
    enum class NotCheckedCause : uint8_t
    {
        None,       // it is checked
        Undetected, // this installation has no detector for it
        Withheld    // it has one, and the run's shape withheld it
    };

    /*
     *   One catalogued guideline, as this run stands against it. `findings` is
     *   under the plan; `published_findings` is the same guideline under the
     *   category the standard publishes, which for a guideline the plan
     *   disapplies is what the analyser counted and withheld, and for one the
     *   standard withdrew is zero.
     */
    struct GuidelineStatus
    {
        std::string      rule_id;
        std::string      guideline; // "Rule 15.6", never the standard's wording
        GuidelineChapter chapter;
        std::string      chapter_label;
        std::string      published_category;
        std::string      plan_category;
        Method           method = Method::NotChecked;
        std::string      analysis; // the catalog's classification, verbatim

        GuidelineLevel  level       = GuidelineLevel::Compliant;
        NotCheckedCause not_checked = NotCheckedCause::None;
        std::string     reason_class; // for an undetected guideline
        std::string     reason;       // envy-ast's words, for an undetected guideline, one
                                      // withheld only in part, or one checked only in part

        // Withheld only in part: its findings are those of the part the run answered,
        // and are counted although the guideline is Not checked.
        bool withheld_in_part = false;

        // Checked only in part (EvidenceScope::checked_in_part): it stands at its level,
        // and `reason` says which part the level is about. Its `method` is still how
        // the installation checks the guideline when the whole of it is asked.
        bool checked_in_part = false;

        uint32_t published_findings = 0U;
        uint32_t findings           = 0U;
        uint32_t excused            = 0U; // an approved record covers it
        uint32_t proposed_only      = 0U; // only an unapproved record covers it
        uint32_t uncovered          = 0U;

        std::vector<std::string> records; // tokens of the records governing its findings
    };

    /*
     *   A column of Statement 1: Mandatory, Required, Advisory. Signed, because a
     *   re-categorization line moves findings out of one column into another.
     */
    struct CategoryCounts
    {
        int64_t mandatory = 0;
        int64_t required  = 0;
        int64_t advisory  = 0;

        /**
         * @brief  The row's total across the three columns.
         * @return mandatory + required + advisory.
         */
        int64_t total() const;
    };

    /*
     *   One line of Statement 1 for a re-categorization that changed a count.
     */
    struct MoveLine
    {
        std::string    rule_id;
        std::string    guideline;
        std::string    from; // the published category
        std::string    to;   // the category under the plan
        CategoryCounts change;
        std::size_t    entry = 0U; // the Schedule A entry that decided it
    };

    /*
     *   Statement 1 for one standard: the findings, from the published categories
     *   to what fails the plan.
     */
    struct FindingsStatement
    {
        CategoryCounts        published;
        std::vector<MoveLine> moves;
        CategoryCounts        plan;
        CategoryCounts        excused; // by approved records; Mandatory is always 0
        uint32_t              advisory          = 0U; // unexcused Advisory, not failing
        uint32_t              failing_mandatory = 0U;
        uint32_t              failing_required  = 0U;
        uint32_t              memo_proposed     = 0U; // carrying a proposal, excusing nothing
        uint32_t              memo_mandatory    = 0U; // Mandatory, no record can excuse
    };

    /*
     *   Statement 3: one row per category under the plan, one column per level
     *   and Not checked. `permitted` says which cells a category may hold; a
     *   count anywhere else, and an unchecked Mandatory or Required guideline,
     *   blocks a claim.
     */
    struct StatusMatrix
    {
        static constexpr std::size_t rows    = 4U; // Mandatory, Required, Advisory, Disapplied
        static constexpr std::size_t columns = 5U; // the four levels, then Not checked

        uint32_t cells[rows][columns] = {};

        /**
         * @brief  Whether a category may stand at a level in a compliance claim.
         * @param  row    0..3: Mandatory, Required, Advisory, Disapplied.
         * @param  column 0..3: Compliant, Deviations, Violations, Disapplied.
         * @return true for a permitted pairing. Not checked is never a level.
         */
        static bool permitted(std::size_t row, std::size_t column);
    };

    /*
     *   Schedule D: every guideline that is not plain Compliant, in the groups an
     *   assessor acts on them in.
     */
    struct ExceptionGroups
    {
        std::vector<std::string> unchecked_mandatory_required; // D.1
        std::vector<std::string> mandatory_violations;         // D.2
        std::vector<std::string> required_violations;          // D.3
        std::vector<std::string> advisory_violations;          // D.4
        std::vector<std::string> deviations;                   // D.5
        std::vector<std::string> disapplied;                   // D.6
        std::vector<std::string> unchecked_advisory;           // D.7

        /**
         * @brief  How many guidelines the groups hold together.
         * @return The sum of the seven sizes.
         */
        std::size_t size() const;
    };

    /*
     *   How the guidelines of one standard are checked (the design's E.5).
     *
     *   The first four partition the catalog by how the installation checks each
     *   guideline, read off its classification. The last two are what this run left
     *   out of the first three -- the guidelines it withheld, and those it checked
     *   only in part -- so that E.5 never states one of them as checked in full where
     *   the run did not ask the whole of it.
     */
    struct MethodCounts
    {
        uint32_t full           = 0U;
        uint32_t decidable_part = 0U;
        uint32_t not_stated     = 0U;
        uint32_t not_checked    = 0U;
        uint32_t withheld       = 0U; // of the three above, withheld on this run
        uint32_t in_part        = 0U; // of the three above, checked only in part
    };

    /*
     *   Everything the evidence says about one standard the run read.
     */
    struct StandardEvidence
    {
        RuleLanguage language = RuleLanguage::C;
        std::string  name; // "MISRA C:2025", cited by name and edition
        uint32_t     catalogued = 0U;
        uint32_t     detected   = 0U;
        uint32_t     units      = 0U; // translation units read in this language

        // What the standard publishes, and the guidelines it publishes that the catalog
        // does not hold (published_scope): a document that gave `catalogued` as the
        // standard's size would claim coverage of guidelines nothing here reads.
        uint32_t                 published = 0U;
        std::vector<std::string> uncatalogued;

        FindingsStatement statement;
        StatusMatrix      matrix;
        uint32_t          illegal_counts = 0U; // guidelines at a level their category forbids
        uint32_t          claim_blockers = 0U; // those, plus unchecked Mandatory or Required
        bool              satisfies = false;   // nothing Mandatory, nothing uncovered Required
        bool              claimed   = false;   // Claimed rather than Observed

        ExceptionGroups              exceptions;
        uint32_t                     compliant = 0U;
        MethodCounts                 methods;
        std::vector<GuidelineStatus> guidelines; // catalog order
    };

    /*
     *   Where Statement 2 puts a record.
     */
    enum class RecordStatus : uint8_t
    {
        Matched,  // it covered at least one finding, and nothing it found had changed
        Stale,    // a line it names no longer holds the text it recorded
        Unmatched // it covered nothing
    };

    /*
     *   Why a record covered nothing — the design's indented lines of Statement 2.
     */
    enum class UnmatchedReason : uint8_t
    {
        None,
        NoUnitOfLanguage,     // no unit of its guideline's language was read
        NoFindingOfGuideline, // its guideline has no finding in this run
        AnchorFileAbsent,     // the file its anchor names is not there
        NotWhereItPoints      // the guideline has findings, none where it points
    };

    /*
     *   One deviation record, as the run found it (Schedule B).
     */
    struct RecordEvidence
    {
        std::string  token; // "<source>/<index>", e.g. "plan/0"
        RecordOrigin origin          = RecordOrigin::Plan;
        std::size_t  index_in_origin = 0U;
        std::string  shipped_plan; // the shipped plan an inherited record came from
        std::string  document;     // where it is written: a relative path or shipped:<name>

        std::string rule_id;
        std::string guideline;
        std::string category; // the guideline's category under the plan

        std::string kind; // "anchored" | "scoped" | "whole-project"
        std::string scope;
        std::string anchor_file;
        uint32_t    anchor_line = 0U;

        bool        approved = false;
        std::string approved_by;
        std::string approval_date;       // dd-mm-yyyy when readable
        std::string approval_date_state; // "valid" | "missing" | "unreadable"
        std::string approval_date_as_written;

        std::string rationale;
        std::string precautions;

        RecordStatus    status  = RecordStatus::Unmatched;
        UnmatchedReason reason  = UnmatchedReason::None;
        bool            matched = false;
        bool            stale   = false;
        std::string     recorded_text;
        std::string     current_text;

        std::vector<std::size_t> findings;   // positions in ComplianceEvidence::traced
        std::vector<std::size_t> overridden; // matched, and a later record took them
        uint32_t                 excused            = 0U;
        uint32_t                 guideline_findings = 0U;
        GuidelineLevel           guideline_level    = GuidelineLevel::Compliant;

        // Its place in Schedule B, 1-based: the "B.n" every Note and token cites,
        // set by build_evidence from register_order() and written to the JSON.
        std::size_t position = 0U;
    };

    /*
     *   Statement 2: the records by what they did and by where they came from.
     */
    struct RecordRow
    {
        uint32_t approved = 0U;
        uint32_t proposed = 0U;

        /**
         * @brief  The row's total.
         * @return approved + proposed.
         */
        uint32_t total() const;
    };

    struct RecordSourceCount
    {
        std::string source;   // "inherited" | "plan" | "deviations"
        std::string document; // shipped:<name> or a relative path
        uint32_t    total    = 0U;
        uint32_t    approved = 0U;
    };

    struct RecordStatement
    {
        RecordRow matched;
        RecordRow stale;
        RecordRow unmatched;
        RecordRow total;

        uint32_t unmatched_no_unit          = 0U;
        uint32_t unmatched_no_finding       = 0U;
        uint32_t unmatched_anchor_absent    = 0U;
        uint32_t unmatched_not_where_points = 0U;

        std::vector<RecordSourceCount> by_source;

        uint32_t findings_with_record = 0U; // Schedule C.2
        uint32_t excused              = 0U; // Statement 1's excused line
        uint32_t not_excused          = 0U; // carrying a record, excused by none
    };

    /*
     *   One finding named in Schedule C: every Mandatory finding (C.1) and every
     *   finding that carries a record (C.2).
     */
    struct TracedFinding
    {
        std::string rule_id;
        std::string guideline;
        std::string file; // relative to the working directory
        uint32_t    line   = 0U;
        uint32_t    column = 0U;
        std::string text; // the line as it stands, trimmed
        bool        in_macro_definition = false;
        std::string record; // the governing record's token, or empty
        std::string state;  // "excused" | "proposed" | "not-excused" | "" (no record)
    };

    /*
     *   Schedule A: one entry of the plan's re-categorizations, inherited ones
     *   included.
     */
    struct MoveEntry
    {
        std::string source; // "inherited" | "plan"
        std::size_t index = 0U;
        std::string shipped_plan;
        std::string document; // where it is written: a relative path or shipped:<name>
        std::string rule_id;
        std::string guideline;
        std::string from; // published
        std::string to;
        std::string rationale;
        bool        effective          = true; // no later entry names the same guideline
        bool        standard_read      = true; // its standard was read by this run
        uint32_t    published_findings = 0U;
        uint32_t    plan_findings      = 0U;
    };

    /*
     *   One row of E.2: an input or output the evidence rests on.
     */
    struct DigestRow
    {
        std::string role;
        std::string name;
        std::string sha256;
    };

    /*
     *   The whole model.
     */
    struct ComplianceEvidence
    {
        bool complete = true; // no unit failed to parse or faulted

        // The run's own verdict, and the exit code it returns for it.
        bool     satisfies_plan = false;
        uint32_t exit_code      = 0U;

        // Identification.
        std::string              plan; // the plan's label, empty for none
        std::vector<std::string> plan_chain;
        Agreement                agreed;      // the plan's agreement, as written: the sign-off
        std::string              agreed_date; // dd-mm-yyyy when readable
        std::string              agreed_date_state; // "valid" | "missing" | "unreadable"
        std::string              project_name;      // as the run was told it, empty if not
        std::string              revision;

        std::vector<StandardEvidence> standards;
        RecordStatement               records_statement;
        std::vector<RecordEvidence>   records;     // merged-plan order
        std::vector<TracedFinding>    mandatory;   // C.1
        std::vector<TracedFinding>    traced;      // C.2
        std::vector<MoveEntry>        moves;       // Schedule A
        EvidenceScope                 scope;       // paths already relative
        std::vector<std::string>      invocation;  // E.3, canonical
        std::vector<DigestRow>        digests;     // E.2, without the JSON's own
        std::string                   document_id; // set by finalize_evidence

        // The paths, as the run named them, that lie outside the project root and
        // were therefore named by their file name only. Said on stderr by the
        // caller and never written into either file.
        std::vector<std::string> outside_root;
    };

    /**
     * @brief  Whether a record is in force: approved, matched, and excusing at
     *         least one finding. An approved record whose every match a later
     *         record took under last-wins excuses nothing, and is not.
     * @param  record The record.
     * @return true when the record excuses a finding of this run.
     */
    bool record_in_force(const RecordEvidence& record);

    /**
     * @brief  The order records take in Schedule B, which gives each its "B.n":
     *         in force, then matched and excusing nothing, then stale, then
     *         matched nothing -- the project's own before the shipped ones --
     *         and within a group by standard, guideline, origin and index.
     * @param  records The records, in merged-plan order.
     * @return Indices into records, in register order.
     */
    std::vector<std::size_t> register_order(const std::vector<RecordEvidence>& records);

    /**
     * @brief  A guideline reference ("Rule 21.3", "Dir 4.6") as a key that sorts as
     *         a reader expects: directives first, then by each number in turn.
     * @param  guideline The reference as the catalog spells it.
     * @return The sort key.
     */
    std::tuple<int32_t, std::vector<uint32_t>> guideline_sort_key(const std::string& guideline);

    /**
     * @brief  Whether a document the evidence names is one envy-ast ships.
     * @param  document A relative path, or shipped:<name>.
     * @return true for shipped:<name>.
     */
    bool is_shipped_document(const std::string& document);

    /**
     * @brief  Whether a rule ID is a MISRA C++ one: the ID space is fixed, MISRA C
     *         R001-R212 and MISRA C++ from R300.
     * @param  rule_id "R###".
     * @return true from R300 up.
     */
    bool is_cpp_rule_id(const std::string& rule_id);

    /**
     * @brief  Build the evidence model and verify every identity it states.
     * @param  inputs  What the run read and found.
     * @param  out     Receives the model.
     * @param  problem Names the first identity that failed.
     * @return false when any tie-out fails; the caller then writes
     *         no evidence file and exits 3.
     */
    bool build_evidence(const EvidenceInputs& inputs, ComplianceEvidence& out,
                        std::string& problem);

    /**
     * @brief  Add the SARIF's digest and derive the document ID.
     * @param  evidence     The model, as build_evidence left it.
     * @param  sarif_digest SHA-256 of the envy-ast.sarif the run wrote.
     *
     * The ID is `CE-` and the first twelve hexadecimal digits, upper case, of a
     * SHA-256 over one "role<TAB>name<TAB>sha256<LF>" line per digest, in E.2
     * order, printed in groups of four. The JSON is not among the lines: it
     * carries the ID.
     */
    void finalize_evidence(ComplianceEvidence& evidence, const std::string& sarif_digest);

    /**
     * @brief  The model as envy-ast-evidence.json, schema `envy-ast-evidence/1` first.
     * @param  evidence The finalized model.
     * @return The document, or an empty string when it could not be serialised.
     */
    std::string render_evidence_json(const ComplianceEvidence& evidence);

    /**
     * @brief  The word for a level, or empty for Not checked, which has none.
     * @param  level A level.
     * @return "Compliant", "Deviations", "Violations", "Disapplied" or "".
     */
    const char* level_word(GuidelineLevel level);
} // namespace envy_ast
