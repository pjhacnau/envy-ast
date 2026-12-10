/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: catalog.hpp
* Description: The rule catalog — the facts envy-ast knows about each rule.
*
* Comment: Rules are C++ code, not data; this catalog is only the metadata about
*          them.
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
#include <vector>

namespace envy_ast
{
    /*
     *   Which standard a catalog entry states. envy-ast runs one rule set per
     *   translation unit — the C rules were written against a C syntax tree and say
     *   nothing true about a C++ one — so every finding is checked against the
     *   language of the unit it was found in (see RuleReporter).
     */
    enum class RuleLanguage : uint8_t
    {
        C,
        CPlusPlus
    };

    /*
     *   One entry of the rule catalog. `description` is authored for envy-ast from
     *   an understanding of the rule; it is never copied or closely paraphrased
     *   from the standard. The member names are the JSON keys glaze reads from
     *   rules.json, so they must not be renamed casually.
     */
    struct RuleInfo
    {
        std::string              id;           // "R001"
        std::string              standard_ref; // "MISRA C:2025 Rule 15.6"
        std::string              category;     // "Required" | "Advisory" | …
        std::string              analysis;     // "Decidable, Single Translation Unit" | …
        std::vector<std::string> editions;     // e.g. { "C:2012", "C:2025" }
        std::string              description;  // Original envy-ast wording

        // The category the standard itself assigns, kept only when a guideline
        // re-categorization plan has moved `category` away from it; empty otherwise.
        //
        // Not read from rules.json — the catalog on disk states the standard, and a
        // second field there could disagree with it. It is written by
        // recategorize(), so a report can say "Mandatory (the standard says
        // Required)" without holding the plan.
        std::string original_category;
    };

    /**
     * @brief  Whether envy-ast has a detector for this guideline.
     * @param  rule_id A envy-ast rule ID, e.g. "R042".
     * @return true when some detector reports it.
     *
     * **The catalog and the detectors are different sets, and the difference is the
     * honest answer to "what does this tool check".** 391 guidelines are catalogued
     * and 375 have a detector: the rest are declined, unreachable on this toolchain,
     * or want an analysis the analyser does not perform, and `not_checked_reason`
     * says which of the three each is. Cataloguing a guideline is a
     * statement about the standard; detecting one is a statement about the product,
     * and a qualification conversation is about the second.
     *
     * The set cannot live in `rules.json`, because whether a detector exists is a
     * property of `Development/cli/Source/rules/` rather than of the catalog. It is
     * derived by scanning the detectors for the IDs they report and generated into
     * `detected_rules.inc`, which is regenerated whenever a detector is added.
     */
    bool is_detected(const std::string& rule_id);

    /*
     *   How a guideline is checked by this installation. The evidence prints it
     *   beside every guideline, so the four answers are kept apart where one of
     *   them would have overstated what the analyser does.
     */
    enum class Method : uint8_t
    {
        Full,          // detected, and the standard classes it as decidable
        DecidablePart, // detected, and the standard classes it as undecidable
        NotStated,     // detected, and the standard gives no classification
        NotChecked     // no detector exists
    };

    /**
     * @brief  How this installation checks a guideline.
     * @param  rule A catalog entry.
     * @return NotChecked when no detector reports it; DecidablePart when the
     *         standard classes it as undecidable; NotStated when the catalog carries
     *         no classification at all; Full otherwise.
     *
     * **An empty classification is not Full.** The directives carry none, and a
     * detected directive answered Full would assert a complete coverage nobody has
     * stated. And an undecidable guideline is answered only where a single tree
     * proves it, so its detector covers the decidable part of it and no more. The
     * classification text itself travels verbatim in the evidence; this is the
     * reading of it.
     */
    Method method_of(const RuleInfo& rule);

    /*
     *   Why a catalogued guideline has no detector — whose question it is.
     */
    enum class NotCheckedClass : uint8_t
    {
        Declined,       // a settled decision about the product
        Unreachable,    // does not compile against the Microsoft C runtime
        NeedsCapability // it wants an analysis the analyser does not perform
    };

    /*
     *   One row of undetected_reasons.inc: why a guideline is not checked, in
     *   envy-ast's own words. Never the guideline's wording.
     */
    struct UndetectedReason
    {
        const char*     id;           // "R203"
        NotCheckedClass reason_class; // whose question it is
        const char*     reason;       // one or two sentences, envy-ast's wording
    };

    /**
     * @brief  The reason a guideline is not checked by this installation.
     * @param  id A envy-ast rule ID, e.g. "R203".
     * @return The row for @p id, or nullptr when it has none — which, for a
     *         catalogued guideline, means it is detected.
     *
     * **A statement about the installation, held beside the detected set rather
     * than in the catalog**, for the reason `is_detected` gives.
     * The rows name exactly the catalogs minus the detected set, so a detector added
     * without deleting its row is a defect rather than a reason printed beside a guideline that
     * is checked.
     */
    const UndetectedReason* not_checked_reason(const std::string& id);

    /**
     * @brief  How many guidelines this installation detects.
     * @return The size of the generated detected set.
     *
     * Help text states this figure rather than a literal, because a literal went
     * stale once already: it said 366 from 2026-09-05, when the 367th detector was
     * built, until 2026-09-25.
     */
    size_t detected_count();

    /**
     * @brief  How many catalogued guidelines this installation does not detect.
     * @return The number of rows in undetected_reasons.inc.
     *
     * The rows are exactly the catalogued guidelines minus the detected ones, so the
     * two counts sum to the catalog.
     */
    size_t not_checked_count();

    /*
     *   How much of a standard the catalog holds. The catalog is not the standard: a
     *   guideline it holds without a detector is DECLINED, with a reason in
     *   undetected_reasons.inc, and is still counted among the catalogued; a guideline
     *   the standard publishes and the catalog does not hold at all is UNCATALOGUED,
     *   and is counted nowhere but here.
     *
     *   MISRA C:2025 publishes 223 guidelines, 22 directives and 201 rules. The
     *   catalog holds every rule and 11 of the directives; the other 11 are process or
     *   documentation directives no source file can answer, or ask for whole-program
     *   value, taint or concurrency analysis the analyser does not perform. So "202 of
     *   212" is a share of the catalog, and a report that gives the catalogued figure
     *   as the standard's overstates its coverage by 11. MISRA C++:2023 publishes 179,
     *   all of them catalogued.
     */
    struct PublishedScope
    {
        uint32_t                 published = 0U; // guidelines the standard publishes
        std::vector<std::string> uncatalogued;   // those not catalogued, as "Dir 1.1"
        std::string              why;            // why not, in envy-ast's words
    };

    /**
     * @brief  What a standard publishes, against what the catalog holds of it.
     * @param  standard The standard, by its language.
     * @return Its scope; `published` is the catalogued count plus `uncatalogued`.
     */
    const PublishedScope& published_scope(RuleLanguage standard);

    /*
     *   A chapter of a standard, as its guideline listing groups it. A C directive
     *   is numbered in a series of its own, so "Dir 4.6" is in directive group 4
     *   and has nothing to do with chapter 4; a C++ directive is numbered within
     *   its chapter, so "Dir 5.7.2" is in chapter 5 and is never a directive group.
     */
    struct GuidelineChapter
    {
        bool     directive_group = false;
        uint32_t number          = 0U;
    };

    /**
     * @brief  The chapter a catalog entry belongs to.
     * @param  rule    A catalog entry.
     * @param  chapter Receives the chapter.
     * @return false when the reference is not in the "MISRA <standard> <Rule|Dir>
     *         <n>.…" shape, leaving @p chapter untouched.
     */
    bool chapter_of(const RuleInfo& rule, GuidelineChapter& chapter);

    /**
     * @brief  envy-ast's own label for a chapter or directive group.
     * @param  standard Which standard the chapter is of.
     * @param  chapter  The chapter, as chapter_of gives it.
     * @return A two-word label, or nullptr when the table has none.
     *
     * **Never the standard's heading**: a label names what the chapter is about in
     * envy-ast's words, and a heading copied or paraphrased would be the standard's
     * text in the evidence. The table is chapter_labels.inc.
     */
    const char* chapter_label(RuleLanguage standard, const GuidelineChapter& chapter);

    /**
     * @brief Whether a guideline is one the standard itself has withdrawn.
     * @param rule The catalogued rule.
     * @return     True when its category is Disapplied.
     *
     * MISRA Compliance 2020 §5.1 introduces Disapplied as a category and says
     * violations of a guideline in it "are disregarded altogether". MISRA C:2025
     * ships Rule 15.5 that way. Reporting such a guideline is not strictness; it is
     * a departure from the standard, so the reporting layers gate on this.
     */
    bool is_disapplied(const RuleInfo& rule);

    /**
     * @brief  The category the standard itself publishes for a guideline.
     * @param  rule The catalogued rule, before or after a plan was applied.
     * @return `original_category` when a plan moved the guideline, otherwise
     *         `category`.
     *
     * The stamp is written by Catalog::recategorize on the FIRST change only, so
     * its presence says a plan touched the guideline and its value says what the
     * standard said — which is why the answer is read from it rather than from
     * whether it is empty.
     */
    const std::string& published_category(const RuleInfo& rule);

    /**
     * @brief  Whether the standard withdrew a guideline and the plan in force left it
     *         withdrawn.
     * @param  rule The catalogued rule, after the run's plan was applied.
     * @return True when the published category is Disapplied and so is the category
     *         the run judges by.
     *
     * **Two kinds of Disapplied, and they must not be confused**. The standard's
     * own — MISRA C:2025 ships Rule 15.5 that way — is disregarded altogether:
     * its findings are neither counted nor reported. A plan's is a project
     * decision whose cost the evidence has to show: its findings are produced,
     * counted per guideline by the analyser, and then withheld from every report
     * and from the verdict. This predicate is the first kind only, and it is the
     * gate both finding producers ask. A plan that re-applies a withdrawn
     * guideline makes it answer false, so the guideline is reported under the
     * category the plan gave it.
     */
    bool withdrawn_by_standard(const RuleInfo& rule);

    /**
     * @brief  The guideline a catalog entry states, without the standard's name.
     * @param  rule A catalog entry.
     * @return "Rule 15.6", "Dir 4.6", "Rule 8.2.5" — or the whole reference if it
     *         is not in the expected "MISRA <standard> <guideline>" shape.
     *
     * This is the form a guideline re-categorization plan names a guideline in, and
     * the form an auditor reads. It is unambiguous across the two standards without
     * the prefix: MISRA C numbers a rule <chapter>.<rule> and MISRA C++ numbers one
     * <chapter>.<section>.<rule>, so no reference means one thing in C and another
     * in C++.
     */
    std::string guideline_of(const RuleInfo& rule);

    /**
     * @brief  Which standard a catalog entry belongs to, read from standard_ref.
     * @param  rule A catalog entry.
     * @return RuleLanguage::CPlusPlus for a MISRA C++ guideline, otherwise C.
     *
     * Derived rather than stored: standard_ref already names the standard, and a
     * second field could disagree with it.
     */
    RuleLanguage language_of(const RuleInfo& rule);

    /*
     *   One catalog file, as the loader parsed it.
     *
     *   The digest is of the text the loader parsed, which is what lets the
     *   evidence name a catalog by it.
     */
    struct CatalogSource
    {
        std::string  file_name; // "rules.json" or "rules_cpp.json"
        RuleLanguage language = RuleLanguage::C;
        std::string  sha256; // of the plain text parsed, lower-case hexadecimal
    };

    /*
     *   The set of rules envy-ast knows. Loaded from JSON (rules.json / rules_cpp.json,
     *   snapshot); load_from_file is the single seam through which the catalog
     *   enters the program.
     */
    class Catalog
    {
    public:
        Catalog() = default;
        explicit Catalog(std::vector<RuleInfo> rules);

    public:
        /**
         * @brief  Load the catalog from a JSON file, replacing any current entries.
         * @param  path Path to a rules.json-format file.
         * @return true if the file parsed and yielded at least one rule.
         */
        bool load_from_file(const std::string& path);

        /**
         * @brief  Load a further catalog file, appending to the current entries.
         * @param  path Path to a rules.json-format file.
         * @return true if the file parsed and yielded at least one rule.
         *
         * The second standard's catalog is a second file, one per standard. The
         * envy-ast ID space is shared across them (C R001-R212, C++ from R300), because
         * a rule ID is the public contract in SARIF and in a profile
         * and must mean one thing in a mixed C/C++ project. A missing file is not an
         * error here: it is a C-only installation.
         */
        bool append_from_file(const std::string& path);

        /**
         * @brief  Whether the catalog holds no rules (unloaded or failed to load).
         */
        bool is_empty() const;

        /**
         * @brief  All catalogued rules, in file order.
         */
        const std::vector<RuleInfo>& rules() const;

        /**
         * @brief  The files this catalog was loaded from, in load order, each with
         *         the digest of the plain text parsed.
         * @return Empty for a catalog built from a list of entries rather than read.
         */
        const std::vector<CatalogSource>& sources() const;

        /**
         * @brief  Look up a catalog entry by envy-ast rule ID.
         * @param  id A rule ID such as "R001".
         * @return The matching entry, or nullptr if the ID is not catalogued.
         */
        const RuleInfo* find(const std::string& id) const;

        /**
         * @brief  Look up a catalog entry the way a compliance document names one.
         * @param  reference "Rule 5.1", "Dir 4.6", "MISRA C:2025 Rule 5.1", or "R063".
         * @return The matching entry, or nullptr if nothing is referenced.
         *
         * A guideline re-categorization plan is written for an auditor, so it names
         * guidelines rather than envy-ast rule IDs; an ID is accepted too, because that
         * is what a profile already speaks. The guideline part
         * is matched case-insensitively — the file is typed by a human.
         */
        const RuleInfo* find_by_reference(const std::string& reference) const;

        /**
         * @brief  Replace a rule's category, remembering the standard's own.
         * @param  id       A rule ID such as "R096".
         * @param  category The revised category.
         * @return true if the rule is catalogued and its category now reads @p category.
         *
         * The single mutation seam in the catalog, and it exists for one caller: a
         * guideline re-categorization plan (see the profile module). Everything that
         * asks the catalog what a guideline *is* — the severity, the disapplied gate
         * in both reporting layers, the exit code — then reads the revised answer
         * without knowing a plan exists. Legality is not decided here: which moves a
         * plan may make is the profile module's business, and this call is what it
         * uses once it has decided.
         */
        bool recategorize(const std::string& id, std::string category);

        /**
         * @brief  Map a rule category to a envy-ast severity level.
         * @param  category "Mandatory", "Required", "Advisory" or "Disapplied".
         * @return "error", "warning" or "note" (SARIF-compatible levels).
         */
        static std::string severity_for(const std::string& category);

    private:
        std::vector<RuleInfo>      entries;
        std::vector<CatalogSource> loaded_sources;
    };

    /**
     * @brief  The build-time default path to rules.json (baked in via CMake).
     * @return The path, or an empty string if no default was configured.
     */
    std::string default_catalog_path();

    /**
     * @brief  The build-time default path to rules_cpp.json (baked in via CMake).
     * @return The path, or an empty string if no default was configured.
     */
    std::string default_cpp_catalog_path();
} // namespace envy_ast
