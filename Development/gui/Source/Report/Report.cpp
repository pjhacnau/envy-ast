/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Report.cpp
* Description: Reading `envy-ast.sarif` and `envy-ast-metrics.json` back.
*
* Comment:
*   The wire structures below are the CLI's report format written out as C++.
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

#include "Report.hpp"

#include <glaze/glaze.hpp>

#include <cstdio>
#include <fstream>
#include <unordered_map>

namespace envy_ast::ui
{
    /*
     *   The report formats, as they are on the wire.
     *
     *   Member names are the JSON keys. Nothing here is used outside this file:
     *   the interface reads the types in Report.hpp, which are shaped for the
     *   screen rather than for the document.
     *
     *   NOT inside an anonymous namespace, and that is not an oversight. glaze
     *   reflects a structure's field names through a variable template
     *   specialised on the type, and a type with internal linkage cannot name
     *   one: MSVC rejects it as declared but not defined. These names are
     *   therefore file-local by convention rather than by linkage.
     */
    namespace wire
    {
        struct Text
        {
            std::string text;
        };

        struct Configuration
        {
            std::string level;
        };

        struct RuleProperties
        {
            std::string              category;
            std::vector<std::string> editions;
            std::string              standardReference;
            std::string              originalCategory;
        };

        struct RuleDescriptor
        {
            std::string    id;
            Text           shortDescription;
            Configuration  defaultConfiguration;
            RuleProperties properties;
        };

        struct Driver
        {
            std::string                 name;
            std::string                 version;
            std::vector<RuleDescriptor> rules;
        };

        struct Tool
        {
            Driver driver;
        };

        struct ArtifactLocation
        {
            std::string uri;
        };

        struct Region
        {
            uint32_t startLine   = 0U;
            uint32_t startColumn = 0U;
        };

        struct PhysicalLocation
        {
            ArtifactLocation artifactLocation;
            Region           region;
        };

        struct Location
        {
            PhysicalLocation physicalLocation;
        };

        struct SuppressionProperties
        {
            std::string source;
            uint32_t    index = 0U;
            std::string plan;
        };

        struct Suppression
        {
            std::string           kind;
            std::string           status;
            std::string           justification;
            SuppressionProperties properties;
        };

        struct Result
        {
            std::string              ruleId;
            int32_t                  ruleIndex = -1;
            std::string              level;
            Text                     message;
            std::vector<Location>    locations;
            std::vector<Suppression> suppressions;
        };

        struct RunProperties
        {
            std::string guidelineRecategorizationPlan;
        };

        struct Run
        {
            Tool                tool;
            std::vector<Result> results;
            RunProperties       properties;
        };

        struct Sarif
        {
            std::string      version;
            std::vector<Run> runs;
        };

        struct MetricsSummaryDoc
        {
            uint64_t files            = 0U;
            uint64_t functions        = 0U;
            uint64_t bytes            = 0U;
            uint64_t lines            = 0U;
            uint64_t code_lines       = 0U;
            uint64_t cyclomatic_total = 0U;
            uint64_t cyclomatic_max   = 0U;
            double   cyclomatic_mean  = 0.0;
        };

        struct MetricsFile
        {
            std::string file;
            uint64_t    bytes            = 0U;
            uint64_t    lines            = 0U;
            uint64_t    code_lines       = 0U;
            uint64_t    functions        = 0U;
            uint64_t    cyclomatic_total = 0U;
            uint64_t    cyclomatic_max   = 0U;
        };

        struct MetricsFunction
        {
            std::string file;
            std::string name;
            uint32_t    line       = 0U;
            uint32_t    lines      = 0U;
            uint32_t    parameters = 0U;
            uint32_t    cyclomatic = 0U;
        };

        struct Metrics
        {
            std::string                  schema;
            MetricsSummaryDoc            summary;
            std::vector<MetricsFile>     files;
            std::vector<MetricsFunction> functions;
        };
    } // namespace wire

    namespace
    {
        /** @brief Ignore keys this viewer does not model; see the file comment. */
        constexpr glz::opts kLenient{ .error_on_unknown_keys = false };

        /**
         * @brief How severe a category is, for comparison only.
         * @param category The category.
         * @return A rank; higher is what a reviewer should see first.
         */
        int32_t severity_rank(Category category)
        {
            switch (category)
            {
            case Category::Mandatory:
                return 4;

            case Category::Required:
                return 3;

            case Category::Advisory:
                return 2;

            case Category::Disapplied:
                return 1;

            case Category::Unknown:
            default:
                return 0;
            }
        }
    } // namespace

    bool Report::ReadWholeFile(const std::filesystem::path& path, std::string& into)
    {
        into.clear();

        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
        {
            return false;
        }

        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }

        const std::uintmax_t size = std::filesystem::file_size(path, ec);
        if (!ec && (size > 0U))
        {
            into.reserve(static_cast<size_t>(size));
        }

        into.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());

        return !file.bad();
    }

    void Report::Clear()
    {
        loaded       = false;
        metrics_read = false;

        problem.clear();
        plan.clear();
        guidelines.clear();
        findings.clear();
        files.clear();
        functions.clear();

        summary = MetricsSummary();
    }

    bool Report::Load(const std::filesystem::path& directory)
    {
        Clear();

        const std::filesystem::path sarif   = directory / kSarifName;
        const std::filesystem::path metrics = directory / kMetricsName;

        if (!LoadSarif(sarif))
        {
            return false;
        }

        loaded = true;

        /* Metrics are optional on purpose: a run that was asked only for SARIF is
           a complete run, and the page says the scope is unmeasured rather than
           refusing to open. */
        metrics_read = LoadMetrics(metrics);

        return true;
    }

    bool Report::LoadSarif(const std::filesystem::path& path)
    {
        std::string buffer;
        if (!ReadWholeFile(path, buffer))
        {
            problem = "The analyser wrote no report at " + path.string() + ".";
            return false;
        }

        wire::Sarif document;
        const auto  error = glz::read<kLenient>(document, buffer);

        if (error)
        {
            problem = "The report at " + path.string() +
                      " could not be read: " + glz::format_error(error, buffer);
            return false;
        }

        if (document.runs.empty())
        {
            problem = "The report at " + path.string() + " describes no run.";
            return false;
        }

        const wire::Run& run = document.runs.front();

        plan = run.properties.guidelineRecategorizationPlan;

        guidelines.reserve(run.tool.driver.rules.size());

        std::unordered_map<std::string, uint32_t> by_id;
        by_id.reserve(run.tool.driver.rules.size() * 2U);

        for (const wire::RuleDescriptor& descriptor : run.tool.driver.rules)
        {
            Guideline guideline;

            guideline.id            = descriptor.id;
            guideline.reference     = descriptor.properties.standardReference;
            guideline.description   = descriptor.shortDescription.text;
            guideline.category      = CategoryFromText(descriptor.properties.category);
            guideline.original      = CategoryFromText(descriptor.properties.originalCategory);
            guideline.recategorized = !descriptor.properties.originalCategory.empty();

            by_id.emplace(guideline.id, static_cast<uint32_t>(guidelines.size()));
            guidelines.push_back(std::move(guideline));
        }

        findings.reserve(run.results.size());

        for (const wire::Result& result : run.results)
        {
            Finding finding;

            finding.rule_id = result.ruleId;
            finding.message = result.message.text;

            /* Whether a record is *approved* is what the analyser answers, and
               the array being non-empty does not answer it: a proposal is
               suppressed in SARIF's sense — reported, justified, still counted
               — and reads as "underReview". Taking the array's length for the
               verdict showed every proposal in this window as an agreement,
               which is the one thing a deviation record must never be mistaken
               for. */
            if (!result.suppressions.empty())
            {
                const wire::Suppression& record = result.suppressions.front();

                finding.covered =
                    (record.status == "accepted") ? Coverage::Approved : Coverage::Proposed;
                finding.rationale = record.justification;

                /* Which record it was, as the analyser numbered it: the
                   document it was written in and its place there. Absent from a
                   report written before the analyser said so, which leaves the
                   source empty and the record to be looked for by its anchor. */
                finding.record_source = record.properties.source;
                finding.record_index  = record.properties.index;
                finding.record_plan   = record.properties.plan;
            }

            if (!result.locations.empty())
            {
                const wire::PhysicalLocation& where = result.locations.front().physicalLocation;

                finding.path   = where.artifactLocation.uri;
                finding.line   = where.region.startLine;
                finding.column = where.region.startColumn;
            }

            /* ruleIndex is the report's own join and is used when it is sound;
               the ID lookup is the fallback, because the index is -1 for a rule
               the catalog snapshot did not carry. */
            if ((result.ruleIndex >= 0) &&
                (static_cast<size_t>(result.ruleIndex) < guidelines.size()))
            {
                finding.rule = static_cast<uint32_t>(result.ruleIndex);
            }
            else
            {
                const auto found = by_id.find(finding.rule_id);
                if (found != by_id.end())
                {
                    finding.rule = found->second;
                }
            }

            if (finding.rule != Finding::kNoGuideline)
            {
                finding.category = guidelines[finding.rule].category;
            }

            findings.push_back(std::move(finding));
        }

        return true;
    }

    bool Report::LoadMetrics(const std::filesystem::path& path)
    {
        std::string buffer;
        if (!ReadWholeFile(path, buffer))
        {
            return false;
        }

        wire::Metrics document;
        const auto    error = glz::read<kLenient>(document, buffer);

        if (error)
        {
            return false;
        }

        summary.files            = document.summary.files;
        summary.functions        = document.summary.functions;
        summary.bytes            = document.summary.bytes;
        summary.lines            = document.summary.lines;
        summary.code_lines       = document.summary.code_lines;
        summary.cyclomatic_total = document.summary.cyclomatic_total;
        summary.cyclomatic_max   = document.summary.cyclomatic_max;
        summary.cyclomatic_mean  = document.summary.cyclomatic_mean;

        files.reserve(document.files.size());

        for (const wire::MetricsFile& entry : document.files)
        {
            FileMetrics measured;

            measured.file             = entry.file;
            measured.bytes            = entry.bytes;
            measured.lines            = entry.lines;
            measured.code_lines       = entry.code_lines;
            measured.functions        = entry.functions;
            measured.cyclomatic_total = entry.cyclomatic_total;
            measured.cyclomatic_max   = entry.cyclomatic_max;

            files.push_back(std::move(measured));
        }

        functions.reserve(document.functions.size());

        for (const wire::MetricsFunction& entry : document.functions)
        {
            FunctionMetrics measured;

            measured.file       = entry.file;
            measured.name       = entry.name;
            measured.line       = entry.line;
            measured.lines      = entry.lines;
            measured.parameters = entry.parameters;
            measured.cyclomatic = entry.cyclomatic;

            functions.push_back(std::move(measured));
        }

        return true;
    }

    const Guideline* Report::GuidelineFor(const Finding& finding) const
    {
        if (finding.rule == Finding::kNoGuideline)
        {
            return nullptr;
        }

        if (static_cast<size_t>(finding.rule) >= guidelines.size())
        {
            return nullptr;
        }

        return &guidelines[finding.rule];
    }

    const FileMetrics* Report::FileFor(const std::string& path) const
    {
        for (const FileMetrics& entry : files)
        {
            if (entry.file == path)
            {
                return &entry;
            }
        }

        return nullptr;
    }

    const FunctionMetrics* Report::WorstFunctionIn(const std::string& path) const
    {
        const FunctionMetrics* worst = nullptr;

        for (const FunctionMetrics& entry : functions)
        {
            if (entry.file != path)
            {
                continue;
            }

            if ((worst == nullptr) || (entry.cyclomatic > worst->cyclomatic))
            {
                worst = &entry;
            }
        }

        return worst;
    }

    const char* Report::Name(Category category)
    {
        switch (category)
        {
        case Category::Mandatory:
            return "Mandatory";

        case Category::Required:
            return "Required";

        case Category::Advisory:
            return "Advisory";

        case Category::Disapplied:
            return "Disapplied";

        case Category::Unknown:
        default:
            return "Uncatalogued";
        }
    }

    Category Report::CategoryFromText(const std::string& text)
    {
        if (text == "Mandatory")
        {
            return Category::Mandatory;
        }

        if (text == "Required")
        {
            return Category::Required;
        }

        if (text == "Advisory")
        {
            return Category::Advisory;
        }

        if (text == "Disapplied")
        {
            return Category::Disapplied;
        }

        return Category::Unknown;
    }

    bool Report::MoreSevere(Category left, Category right)
    {
        return severity_rank(left) > severity_rank(right);
    }
} // namespace envy_ast::ui
