/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: profile.hpp
* Description: The guideline re-categorization plan — what a project calls a
*              profile, and what MISRA Compliance 2020 §5.1 calls a plan.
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

#include <cstddef>
#include <cstdint>

#include <string>
#include <vector>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

namespace envy_ast
{
    /*
     *   Who approved a deviation, and when. An unapproved record is a *proposal*:
     *   Compliance 2020 wants a deviation agreed, not merely written, so a record
     *   with no approver is reported as proposed and does not stop the build
     *   failing. That is what lets envy-ast ship deviation records in a built-in
     *   profile without silently weakening anyone's build.
     */
    struct Approval
    {
        std::string by;
        std::string date;
    };

    /*
     *   The parties to the plan, and the date they agreed it. Documentation only —
     *   nothing in the tool reads it — but it is what makes the file the compliance
     *   artefact rather than a config, so it is part of the schema.
     */
    struct Agreement
    {
        std::string supplier;
        std::string acquirer;
        std::string date;
    };

    /*
     *   One guideline moved to a different category, project-wide.
     */
    struct Recategorization
    {
        std::string guideline; // "Rule 5.1", "Dir 4.6", or a envy-ast ID
        std::string to;        // "Mandatory" | "Required" | "Advisory" | "Disapplied"
        std::string rationale; // required when moving to Disapplied
    };

    /*
     *   Where a deviation points when it is about **one finding** rather than a file
     *   or a tree.
     *
     *   `scope` is a path or a glob, which is the right shape for "this vendor
     *   directory addresses hardware". It is the wrong shape for "this one line is a
     *   false positive": deviating the whole file to excuse one line sweeps every
     *   other finding in it under the same rug, and a compliance argument that
     *   over-covers is worth as little as one that under-covers.
     *
     *   **Matching is on file and line, and `text` is a check rather than a key.**
     *   Two identical lines in one file would make text alone ambiguous, and an
     *   ambiguous deviation over-covers. So the line number identifies, and the text
     *   — when the record carries it — must still be what is on that line. If it is
     *   not, the record is **stale**: it is not applied, and the run says so. That is
     *   the whole design. A line number rots the moment somebody inserts a line above
     *   it, and the alternative to rotting loudly is covering the wrong line silently.
     */
    struct DeviationAnchor
    {
        std::string file;      // the source file, as a path — never a glob
        uint32_t    line = 0U; // 1-based
        std::string text;      // the source line as it was, trimmed; optional
    };

    /*
     *   A scoped, justified permission to violate one guideline. The findings it
     *   covers stay in the report and stay counted — they are the evidence an
     *   auditor asks for — and only the exit code stops treating them as failures.
     *
     *   A record targets **either** a scope or an anchor, never both: one says "these
     *   files", the other "this line", and a record that said both would be asking two
     *   questions with one answer.
     */
    struct Deviation
    {
        std::string     guideline;   // "Rule 11.4", "Dir 4.3", or a envy-ast ID
        std::string     scope;       // path or glob; empty means the whole project
        DeviationAnchor anchor;      // one finding; empty `file` means none
        std::string     rationale;   // required — an empty string is not documentation
        std::string     precautions; // what keeps the deviation safe
        Approval        approved;
    };

    /*
     *   A whole plan, as read from JSON. `extends` names a built-in profile to start
     *   from and is what makes a saved plan short: the diff a reviewer reads is the
     *   project's own decisions rather than three hundred inherited lines.
     *   Resolution is one level deep and a built-in name only — no chains, so no
     *   cycles to detect.
     */
    struct Profile
    {
        std::string                   schema; // "$schema" on the wire
        std::string                   name;
        std::string                   extends;  // a built-in profile name, or empty
        std::string                   standard; // "MISRA C:2025", documentation
        Agreement                     agreed;
        std::vector<Recategorization> recategorize;
        std::vector<Deviation>        deviations;

        // How many entries at the front of each list came from `extends`.
        //
        // Deliberately absent from glz::meta, so they are neither read nor written:
        // they are bookkeeping from resolve_inheritance, not part of the file.
        //
        // They exist because `standard` describes the decisions *this* plan makes.
        // A project that declares itself MISRA C and extends a plan covering both
        // standards must not be told its base named a C++ guideline — the base was
        // validated when it was written, and the inherited entries are inert on a
        // project with no C++ in it.
        std::size_t inherited_recategorizations = 0U;
        std::size_t inherited_deviations        = 0U;

        // Where the records came from, kept after the merge.
        //
        // Also absent from glz::meta, and for a stronger reason than the two counts
        // above: the wire format is strict, so a member reflected by accident would
        // become a key every customer's plan could carry. Nothing is added to
        // Deviation or DeviationAnchor for the same reason — both are reflected.
        //
        // `path` is the file this plan was read from, as the caller named it.
        // `base_path` is the file `extends` resolved to, empty when there is none.
        // `shipped_name` names the built-in involved: the plan's own name when the
        // plan IS a shipped profile, `extends` when it inherits from one. The two
        // cannot both apply, since a shipped profile extends nothing
        // (resolve_inheritance refuses one that does), so `extends` says which.
        // `deviations_path` is the --deviations file merged in, empty for none.
        // `plan_deviations_end` is where that file's records begin in `deviations`;
        // it stays at its maximum until a file is merged, which makes every record
        // after the inherited ones the plan's own.
        std::string path;
        std::string base_path;
        std::string shipped_name;
        std::string deviations_path;
        std::size_t plan_deviations_end = static_cast<std::size_t>(-1);
    };

    /*
     *   Which document a record in a merged plan was written in.
     *
     *   A record's number in a compliance document is counted within its source
     *   rather than across the merge, so that a shipped plan gaining a record does
     *   not renumber every record a project wrote after it.
     */
    enum class RecordOrigin
    {
        Inherited,     // from the shipped plan `extends` names
        Plan,          // the project's own plan
        DeviationsFile // the file named by --deviations
    };

    /**
     * @brief  Which document the record at a position in the merged plan came from.
     * @param  profile The plan, with `extends` and any --deviations file merged in.
     * @param  index   A position in profile.deviations.
     * @return Its origin.
     */
    RecordOrigin origin_of(const Profile& profile, std::size_t index);

    /**
     * @brief  A record's position within the document it came from.
     * @param  profile The merged plan.
     * @param  index   A position in profile.deviations.
     * @return The 0-based position among the records of the same origin.
     */
    std::size_t index_within_origin(const Profile& profile, std::size_t index);

    /**
     * @brief  Append a --deviations file's records to a plan, remembering where they
     *         begin.
     * @param  profile Modified in place: the records go last, and therefore win.
     * @param  path    The file they were read from, as the caller named it.
     * @param  records The file's records.
     *
     * The one place the merge is written, so that the provenance it records —
     * `deviations_path` and `plan_deviations_end` — is what the tests exercise
     * rather than a restatement of it.
     */
    void merge_deviations_file(Profile& profile, const std::string& path,
                               const std::vector<Deviation>& records);

    /*
     *   What validation found. Errors mean the plan is refused and nothing is
     *   analysed (exit 2): a customer must not be able to build an uncertifiable
     *   configuration by accident. Warnings mean the plan is usable but something
     *   in it does nothing — the same reasoning as the unknown-rule-ID warning
     *   a disabled-rule list already carries.
     */
    struct ProfileDiagnostics
    {
        std::vector<std::string> errors;
        std::vector<std::string> warnings;
    };

    /*
     *   How a run's findings stand against the plan, and what the exit code is
     *   computed from.
     *
     *   Mandatory, deviated, required and advisory partition the reported findings:
     *   every finding is counted in exactly one. Mandatory comes first and
     *   unconditionally, because MISRA permits no deviation against a Mandatory
     *   guideline, so no record can cover one. Advisory never fails the build — a
     *   compliance argument does not turn on it. Disapplied never appears at all,
     *   because such a finding is never reported.
     *
     *   `proposed` is not one of the four: it counts, across them, the findings
     *   carrying a deviation record nobody has approved. Those still fail the build
     *   if their guideline does, and the count is what tells a reviewer how much of
     *   the plan is waiting for a signature.
     */
    struct ComplianceSummary
    {
        uint32_t mandatory = 0U; // always a failure
        uint32_t required  = 0U; // a failure, no approved deviation covers it
        uint32_t deviated  = 0U; // covered by an approved deviation
        uint32_t advisory  = 0U; // reported, never a failure
        uint32_t proposed  = 0U; // overlay: a record exists but is unapproved

        /**
         * @brief  Whether this run satisfies the plan.
         * @return true when nothing Mandatory and nothing uncovered-Required was found.
         */
        bool is_compliant() const;
    };

    /**
     * @brief  Whether a deviation record has been agreed, not merely written.
     * @param  deviation The record.
     * @return true when it names an approver.
     *
     * The distinction matters because envy-ast ships deviation records in its built-in
     * profiles: they are starting points a project reviews and signs. An unapproved
     * record documents the intent and tags the finding; only an approved one stops
     * that finding failing the build.
     */
    bool is_approved(const Deviation& deviation);

    /**
     * @brief  The names of the profiles shipped with the product.
     * @return { "strict", "embedded", "desktop" }, in the order help should list them.
     */
    std::vector<std::string> builtin_profile_names();

    /**
     * @brief  Where the profiles shipped with envy-ast were found.
     * @return The directory, or empty when the installation has none.
     *
     * Exposed so the CLI can report it: a package that resolved this to a build
     * tree works on the machine that built it and nowhere else, and that is only
     * cheap to notice before the package leaves.
     */
    std::string builtin_profile_directory_path();

    /**
     * @brief  Turn a --profile argument into a file to read.
     * @param  argument A path, or the name of a built-in profile.
     * @return The path to read, or an empty string if the argument resolves to nothing.
     *
     * A path wins: anything holding a separator or ending ".json" is read as a file,
     * so a project's own plan can be named whatever it likes. Otherwise the argument
     * is a built-in name and resolves beside the executable. Nothing matched is a
     * usage error for the caller to report — a profile that silently does not exist
     * is the failure mode the unknown-rule-ID warning already guards against.
     */
    std::string resolve_profile_argument(const std::string& argument);

    /**
     * @brief  The plan a project commits, picked up without a flag.
     * @return "./envy-ast-profile.json".
     *
     * Auto-loaded from the project root, which means CI does not
     * need the flag: the plan travels with the code, which is where a compliance
     * artefact belongs.
     */
    std::string project_profile_path();

    /**
     * @brief  Read a plan from JSON.
     * @param  path  File to read.
     * @param  out   Populated on success.
     * @param  error Set to a readable reason on failure.
     * @return true if the file was read and parsed.
     *
     * Unknown keys are an error rather than being ignored: a plan that says
     * "deviation" where it meant "deviations" would otherwise be silently empty,
     * and silence is the one outcome this whole mechanism exists to prevent.
     *
     * Records where it was read from in `path`, and in `shipped_name` the built-in
     * it is, when the file is one of the shipped profiles however it was named.
     */
    bool load_profile(const std::string& path, Profile& out, std::string& error);

    /**
     * @brief  Fold a built-in base into a plan that extends one.
     * @param  profile Modified in place; `extends` still names the base afterwards,
     *                 because that is what the report header has to say.
     * @param  diag    Errors when `extends` does not name a loadable built-in.
     * @return true if nothing was refused.
     *
     * The base's entries come first and the plan's own follow, so the project's
     * decisions are the ones that win: a later re-categorization of the same
     * guideline replaces the inherited one, and a later deviation on the same
     * guideline and scope replaces the inherited record — which is how a project
     * signs a shipped, unsigned deviation.
     *
     * Records the base's file in `base_path` and its name in `shipped_name`, so the
     * merged plan can still say where each of its entries was written.
     */
    bool resolve_inheritance(Profile& profile, ProfileDiagnostics& diag);

    /**
     * @brief  Check a plan against what MISRA permits, before anything is analysed.
     * @param  profile The plan, with any `extends` already folded in.
     * @param  catalog The catalog as the standard ships it, un-recategorized.
     * @param  diag    Errors and warnings, appended.
     * @return true when the plan may be applied.
     *
     * This is the part that earns the name. Re-categorization is legal in one
     * direction only — a Required guideline can never be switched off, and only an
     * Advisory one may be Disapplied — so a plan that drops Required guidelines
     * produces a configuration the customer cannot certify against. Refusing it is
     * the difference between a compliance tool and a linter with presets.
     */
    bool validate_profile(const Profile& profile, const Catalog& catalog,
                          ProfileDiagnostics& diag);

    /**
     * @brief  Apply the plan's re-categorizations to the catalog.
     * @param  profile The validated plan.
     * @param  catalog Modified in place.
     * @return How many guidelines changed category.
     *
     * Everything downstream then reads the revised category without knowing a plan
     * exists: the severity, the disapplied gate in both reporting layers (so a
     * guideline moved to Disapplied is never reported, and one moved *off*
     * Disapplied is re-applied), the SARIF descriptors and the exit code.
     */
    uint32_t apply_profile(const Profile& profile, Catalog& catalog);

    /*
     *   What one deviation record did in a run.
     *
     *   The stderr prose names only the project's own records that covered nothing,
     *   and cannot say which finding a record governs; a signable document needs
     *   every record and that link. This carries both, and nothing prints it yet.
     */
    struct RecordOutcome
    {
        std::size_t  index           = 0U; // position in the merged Profile::deviations
        std::size_t  index_in_origin = 0U; // position within its own document
        std::string  rule_id;              // the catalogued guideline; empty if none resolved
        RecordOrigin origin   = RecordOrigin::Plan;
        bool         approved = false;

        // Positions in the run's violations. `governing`: the findings this record
        // covers and whose tag it set, being the last record to match them.
        // `overridden`: findings it matched but a later record took, last wins. A
        // finding is in exactly one record's `governing`, and in the `overridden` of
        // every earlier record that matched it.
        std::vector<uint32_t> governing;
        std::vector<uint32_t> overridden;

        // Independent, because a record can be both: an anchor naming a directory
        // matches one file whose line still holds the recorded text and finds
        // another whose line does not.
        bool matched = false; // it covered at least one finding, won or lost
        bool stale   = false; // it found its line, and the line had changed

        // The text the anchor recorded, and — once the record has been found stale —
        // what the line held instead, the first time it was found so.
        std::string recorded_text;
        std::string current_text;
    };

    /*
     *   What applying a plan's deviations did, and what it could not do.
     *
     *   The second half is the half that matters. A record whose anchor names a line
     *   that has changed, or a file that is no longer there, or that simply covers
     *   nothing this run found, is **evidence that has stopped corresponding to the
     *   code** — and it looks exactly like a record that is working. Silence there
     *   means a customer's compliance argument decays and nobody is told; they learn
     *   it from an auditor instead.
     */
    struct DeviationOutcome
    {
        uint32_t tagged = 0U; // findings a record covered

        // One line per record that applied to nothing, already worded for a reader.
        std::vector<std::string> unmatched;

        // Beside each of `unmatched`, by position: why the record may have stopped
        // matching, when that can be said -- an anchor at a macro's definition, for a
        // guideline reported where the macro is used. Empty where nothing can be said.
        std::vector<std::string> unmatched_notes;

        // Records whose anchor found the line but not the text that was recorded
        // against it. Kept apart from `unmatched` because the cause is different and
        // so is the fix: the code moved on, and the record has to be re-made against
        // what is there now.
        std::vector<std::string> stale;

        // The same outcome as structure, for EVERY record — the inherited ones
        // included, which the two lists above pass over on purpose so that a shipped
        // plan's records do not bury the project's own on stderr. A document has to
        // say what each of them did, so this list skips nothing. One entry per
        // position in Profile::deviations, in that order.
        std::vector<RecordOutcome> records;
    };

    /**
     * @brief  Tag the findings the plan's deviation records cover.
     * @param  profile    The validated plan.
     * @param  catalog    The catalog, for resolving guideline references.
     * @param  violations Modified in place.
     * @return What was covered, every record that covered nothing, and the outcome
     *         of every record, inherited ones included.
     *
     * Each covered finding's `deviation_record` names the record that governs it.
     * The positions in the outcome's `governing` and `overridden` lists are
     * positions in `violations` as it stands on return, so they hold only while
     * nothing reorders or removes a finding afterwards.
     *
     * Findings are tagged, never removed. A deviated finding is the evidence an
     * auditor wants to see, so it stays in the report and stays counted; what
     * changes is that an *approved* record stops it failing the build.
     */
    DeviationOutcome apply_deviations(const Profile& profile, const Catalog& catalog,
                                      Violations& violations);

    /**
     * @brief  Count a run's findings by what they mean for compliance.
     * @param  violations The reported findings, already tagged by apply_deviations.
     * @return The four mutually exclusive counts.
     */
    ComplianceSummary summarize_compliance(const Violations& violations);

    /**
     * @brief  How a report should name the plan it was produced under.
     * @param  profile The plan.
     * @return e.g. "board-boot (extends embedded)", or an empty string for no plan.
     */
    std::string plan_label(const Profile& profile);
} // namespace envy_ast
