/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Report.hpp
* Description: What one analyser run said, read back from the files it wrote.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: the covering
*                                    deviation record,
*                                    relative paths,
*                                    evidence answer redrawn
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   How far a deviation record has got against one finding.
     *
     *   Three states and not two, because the analyser reports three and the
     *   difference is the whole point of the mechanism: a record with no
     *   approver is a *proposal*, it excuses nothing, and the finding still
     *   fails the build. SARIF carries that as `suppression.status` —
     *   "accepted" against an approved record and "underReview" against a
     *   proposed one — and reading only whether the array is empty makes a
     *   proposal indistinguishable from an agreement.
     */
    enum class Coverage
    {
        None,     ///< No deviation record names this finding.
        Proposed, ///< One does, and nobody has approved it.
        Approved  ///< One does, and it is agreed.
    };

    /** @brief What the standard says about a guideline, after the plan is applied. */
    enum class Category
    {
        Mandatory,  ///< No deviation is permitted against it.
        Required,   ///< A deviation may cover it, with a written rationale.
        Advisory,   ///< Reported and argued about; never fails a build.
        Disapplied, ///< The standard itself withdrew it; not reported.
        Unknown     ///< The report named no category for this rule.
    };

    /*
     *   One rule descriptor, as the report describes it.
     *
     *   SARIF carries the category and the standard reference on the descriptor
     *   and never on the finding, so a finding is joined to this by rule ID.
     */
    struct Guideline
    {
        std::string id;                           ///< "R001".
        std::string reference;                    ///< "MISRA C:2025 Rule 15.6".
        std::string description;                  ///< envy-ast's own wording.
        Category    category = Category::Unknown; ///< As judged, after any plan.
        Category    original = Category::Unknown; ///< The standard's own, when a plan moved it.
        bool        recategorized = false;        ///< Whether `original` is meaningful.
    };

    /*
     *   One finding, located.
     *
     *   `path` is exactly what the analyser wrote: an absolute path with forward
     *   slashes and no scheme. It is the key everything on the project page
     *   scopes by, so it is kept verbatim rather than normalised into something
     *   that might stop matching.
     */
    struct Finding
    {
        std::string rule_id;                      ///< "R001".
        std::string message;                      ///< What the analyser said, in full.
        std::string path;                         ///< Forward-slashed absolute path.
        uint32_t    line     = 0U;                ///< 1-based.
        uint32_t    column   = 0U;                ///< 1-based.
        uint32_t    rule     = kNoGuideline;      ///< Index into Guidelines(), or kNoGuideline.
        Category    category = Category::Unknown; ///< Copied from the descriptor, for sorting.
        Coverage    covered  = Coverage::None;    ///< How far a deviation record has got.
        std::string rationale; ///< The record's justification, when it carries one.

        /* Which record covered it, as the analyser numbered it: "deviations",
           "plan" or "inherited", and the record's 0-based place in that
           document. Empty when the report does not say. */
        std::string record_source;     ///< The document the record was written in.
        uint32_t    record_index = 0U; ///< Its place there.
        std::string record_plan;       ///< The shipped plan an inherited record came from.

        /** @brief No descriptor was found for this finding's rule. */
        static constexpr uint32_t kNoGuideline = 0xFFFFFFFFU;
    };

    /** @brief The metrics of one file, as the analyser measured it. */
    struct FileMetrics
    {
        std::string file;                  ///< Forward-slashed absolute path.
        uint64_t    bytes            = 0U; ///< Size on disk.
        uint64_t    lines            = 0U; ///< Physical lines.
        uint64_t    code_lines       = 0U; ///< Lines that are not blank or comment.
        uint64_t    functions        = 0U; ///< Functions defined in it.
        uint64_t    cyclomatic_total = 0U; ///< Summed over its functions.
        uint64_t    cyclomatic_max   = 0U; ///< Its worst function.
    };

    /** @brief The metrics of one function. */
    struct FunctionMetrics
    {
        std::string file;            ///< Where it is.
        std::string name;            ///< As declared.
        uint32_t    line       = 0U; ///< Where it starts.
        uint32_t    lines      = 0U; ///< How long it is.
        uint32_t    parameters = 0U; ///< How many it takes.
        uint32_t    cyclomatic = 0U; ///< Its complexity.
    };

    /** @brief The whole run's metrics, computed by the analyser and not here. */
    struct MetricsSummary
    {
        uint64_t files            = 0U;  ///< Files measured.
        uint64_t functions        = 0U;  ///< Functions measured.
        uint64_t bytes            = 0U;  ///< Total size.
        uint64_t lines            = 0U;  ///< Total physical lines.
        uint64_t code_lines       = 0U;  ///< Total lines of code.
        uint64_t cyclomatic_total = 0U;  ///< Summed over every function.
        uint64_t cyclomatic_max   = 0U;  ///< The worst function in the run.
        double   cyclomatic_mean  = 0.0; ///< Mean per function.
    };

    /*
     *   What the analyser said, in the form the project page reads it.
     *
     *   Load() is total: it never throws, and a document that is missing or
     *   malformed leaves the object empty with Problem() saying which one and
     *   why. A half-read report is never presented as a whole one.
     */
    class Report
    {
    public: // Reading
        /**
         * @brief Read `envy-ast.sarif` and `envy-ast-metrics.json` from a directory.
         * @param directory Where the run was told to write its reports.
         * @return true when the SARIF was read; metrics are optional and may be absent.
         */
        bool Load(const std::filesystem::path& directory);

        /** @brief Forget everything, as though nothing had been read. */
        void Clear();

    public: // What was read
        /** @brief Whether a report has been read. */
        bool Loaded() const
        {
            return loaded;
        }

        /** @brief Why a report could not be read; empty when one was. */
        const std::string& Problem() const
        {
            return problem;
        }

        /** @brief Every finding, in the order the analyser reported them. */
        const std::vector<Finding>& Findings() const
        {
            return findings;
        }

        /** @brief Every rule the report described, whether or not it fired. */
        const std::vector<Guideline>& Guidelines() const
        {
            return guidelines;
        }

        /**
         * @brief The descriptor a finding names.
         * @param finding The finding.
         * @return The guideline, or null when the report described none.
         */
        const Guideline* GuidelineFor(const Finding& finding) const;

        /** @brief The plan the run was judged against; empty when none was given. */
        const std::string& Plan() const
        {
            return plan;
        }

    public: // Metrics
        /** @brief Whether a metrics document was read. */
        bool HasMetrics() const
        {
            return metrics_read;
        }

        /** @brief The whole run's figures, as the analyser computed them. */
        const MetricsSummary& Summary() const
        {
            return summary;
        }

        /** @brief Per-file figures, in the order the analyser wrote them. */
        const std::vector<FileMetrics>& Files() const
        {
            return files;
        }

        /** @brief Per-function figures. */
        const std::vector<FunctionMetrics>& Functions() const
        {
            return functions;
        }

        /**
         * @brief The figures for one file.
         * @param path A forward-slashed absolute path, as the report spells it.
         * @return The entry, or null when the analyser measured no such file.
         */
        const FileMetrics* FileFor(const std::string& path) const;

        /**
         * @brief The most complex function the analyser measured in one file.
         * @param path A forward-slashed absolute path.
         * @return The entry, or null when it measured none.
         */
        const FunctionMetrics* WorstFunctionIn(const std::string& path) const;

    public: // Naming
        /**
         * @brief Name a category for the interface.
         * @param category The category.
         * @return A capitalised noun, never null.
         */
        static const char* Name(Category category);

        /**
         * @brief Read a category from the word the report used.
         * @param text The word, e.g. "Required".
         * @return The category; Unknown when the word is not one.
         */
        static Category CategoryFromText(const std::string& text);

        /**
         * @brief Which of two categories a reviewer should see first.
         * @param left  One category.
         * @param right The other.
         * @return true when `left` is the more severe.
         */
        static bool MoreSevere(Category left, Category right);

    public: // The names the CLI writes
        /** @brief The SARIF document `analyse --format=sarif` writes. */
        static constexpr const char* kSarifName = "envy-ast.sarif";

        /** @brief The metrics document `analyse --format=metrics` writes. */
        static constexpr const char* kMetricsName = "envy-ast-metrics.json";

    private: // Reading
        /**
         * @brief Read one file whole.
         * @param path What to read.
         * @param into Where to put it.
         * @return true when it was read.
         */
        static bool ReadWholeFile(const std::filesystem::path& path, std::string& into);

        /**
         * @brief Read the SARIF document.
         * @param path Where it is.
         * @return true when it was read and understood.
         */
        bool LoadSarif(const std::filesystem::path& path);

        /**
         * @brief Read the metrics document.
         * @param path Where it is.
         * @return true when it was read and understood.
         */
        bool LoadMetrics(const std::filesystem::path& path);

    private:                              // State
        bool        loaded       = false; ///< Whether a SARIF was read.
        bool        metrics_read = false; ///< Whether a metrics document was read.
        std::string problem;              ///< Why not, when not.
        std::string plan;                 ///< The re-categorization plan named by the run.

        std::vector<Guideline> guidelines; ///< Rule descriptors, indexed by the findings.
        std::vector<Finding>   findings;   ///< Every finding.

        MetricsSummary               summary;   ///< The run's own figures.
        std::vector<FileMetrics>     files;     ///< Per file.
        std::vector<FunctionMetrics> functions; ///< Per function.
    };
} // namespace envy_ast::ui
