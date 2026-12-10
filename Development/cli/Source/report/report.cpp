/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: report.cpp
* Description: SARIF (via glaze) and self-contained HTML report writers.
*
* Comment: The Sarif* structs are serialization DTOs that mirror the SARIF 2.1.0
*          JSON schema.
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

#include "report.hpp"

#include <metrics/metrics.hpp>

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glaze/glaze.hpp>

#include <catalog/catalog.hpp>
#include <version/version.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    /*
     *   SARIF 2.1.0 data-transfer objects (the subset envy-ast emits). Member names
     *   deliberately match SARIF's JSON keys, including camelCase, because this is
     *   the serialization boundary. The optional "$schema" key is omitted.
     *
     *   These live in a named namespace, not an anonymous one: glaze's reflection
     *   requires the reflected type to have external linkage (an anonymous-namespace
     *   type triggers MSVC C7631 in glaze's get_name machinery).
     */
    namespace sarif
    {
        struct SarifArtifactLocation
        {
            std::string uri;
        };

        struct SarifRegion
        {
            uint32_t startLine   = 0U;
            uint32_t startColumn = 0U;
        };

        struct SarifPhysicalLocation
        {
            SarifArtifactLocation artifactLocation;
            SarifRegion           region;
        };

        struct SarifLocation
        {
            SarifPhysicalLocation physicalLocation;
        };

        struct SarifMessage
        {
            std::string text;
        };

        // A place a result is related to, besides its own: the macro definitions and the
        // expansion a finding came through (Violation::related). SARIF's own field for
        // it; `id` numbers them within the result, as the format asks.
        struct SarifRelatedLocation
        {
            uint32_t              id = 0U;
            SarifPhysicalLocation physicalLocation;
            SarifMessage          message;
        };

        // Where the record behind a suppression was written. `index` counts within
        // `source`, so that a shipped plan gaining a record renumbers nothing a
        // project wrote; `plan` names the shipped plan an inherited record came from.
        struct SarifSuppressionProperties
        {
            std::string                source;
            uint32_t                   index = 0U;
            std::optional<std::string> plan;
        };

        // A deviated finding, as SARIF already models one. `kind` is "external"
        // because the justification lives in a file outside the source; `status` is
        // "accepted" for an agreed deviation and "underReview" for a record nobody
        // has signed yet. The vocabulary is SARIF's own and maps cleanly onto what
        // Compliance 2020 means by a deviation, which is why the format is used
        // rather than a envy-ast property bag.
        struct SarifSuppression
        {
            std::string kind;
            std::string status;
            std::string justification;

            // Which record this is, in the property bag SARIF gives every object for
            // exactly this: where the record was written and its number there.
            // Absent only when the run's provenance does not know the record, which
            // no run of the CLI produces.
            std::optional<SarifSuppressionProperties> properties;
        };

        struct SarifResult
        {
            std::string                ruleId;
            int32_t                    ruleIndex = -1; // index into driver.rules; -1 if none
            std::string                level;
            SarifMessage               message;
            std::vector<SarifLocation> locations;

            // Optional for the reason suppressions is: most findings came through no
            // macro, and an empty array on each would say nothing.
            std::optional<std::vector<SarifRelatedLocation>> relatedLocations;

            // Optional so a finding no deviation covers costs nothing on the wire:
            // glaze omits a null member, and an empty array on every one of 67 000
            // results would add megabytes that say what the absent field already
            // says to every SARIF consumer.
            std::optional<std::vector<SarifSuppression>> suppressions;
        };

        // A multiformatMessageString on the wire ({ "text": "..." }); named apart from
        // SarifMessage to keep the rule-metadata and result-message roles distinct.
        struct SarifText
        {
            std::string text;
        };

        struct SarifReportingConfiguration
        {
            std::string level; // default severity: "error" | "warning" | "note"
        };

        // envy-ast-specific rule metadata. Carries only facts and the original envy-ast
        // description (never MISRA prose); the standard is referenced by number.
        struct SarifRuleProperties
        {
            std::string              category;          // "Mandatory" | "Required" | "Advisory"
            std::vector<std::string> editions;          // e.g. { "C:2012", "C:2025" }
            std::string              standardReference; // "MISRA C:2025 Rule 15.6"

            // The category the standard itself assigns, present only where a
            // re-categorization plan moved the guideline away from it.
            std::optional<std::string> originalCategory;
        };

        struct SarifReportingDescriptor
        {
            std::string                 id;
            SarifText                   shortDescription;
            SarifReportingConfiguration defaultConfiguration;
            SarifRuleProperties         properties;
        };

        struct SarifDriver
        {
            std::string                           name;
            std::string                           version;
            std::vector<SarifReportingDescriptor> rules;
        };

        struct SarifTool
        {
            SarifDriver driver;
        };

        // Which guideline re-categorization plan the findings were judged against.
        // MISRA Compliance 2020 makes the plan part of the compliance evidence, so a
        // report that does not name it cannot be read on its own.
        struct SarifRunProperties
        {
            std::string guidelineRecategorizationPlan;
        };

        // One input the run read. `uriBaseId` is present only for a plan shipped
        // with envy-ast, named under ENVY_AST_PROFILES so that the installation's
        // path stays out of the report and out of its digest.
        struct SarifInputLocation
        {
            std::string                uri;
            std::optional<std::string> uriBaseId;
        };

        // SARIF's `hashes` is keyed by algorithm name, and "sha-256" is not an
        // identifier, so the key is given in the glz::meta below.
        struct SarifArtifactHashes
        {
            std::string sha256;
        };

        struct SarifArtifactProperties
        {
            std::string role;
        };

        struct SarifArtifact
        {
            SarifInputLocation      location;
            SarifArtifactHashes     hashes;
            SarifArtifactProperties properties;
        };

        struct SarifRun
        {
            SarifTool                         tool;
            std::vector<SarifArtifact>        artifacts;
            std::vector<SarifResult>          results;
            std::optional<SarifRunProperties> properties;
        };

        struct SarifLog
        {
            std::string           version;
            std::vector<SarifRun> runs;
        };
    } // namespace sarif
} // namespace envy_ast

template <> struct glz::meta<envy_ast::sarif::SarifArtifactHashes>
{
    using T = envy_ast::sarif::SarifArtifactHashes;

    static constexpr auto value = object("sha-256", &T::sha256);
};

namespace envy_ast
{
    namespace
    {
        /*
         *   How the SARIF is written: as glaze writes JSON by default, but with every
         *   control character escaped. By default glaze writes U+0001 to U+001F other
         *   than the five with a short form as raw bytes, which is not JSON, and a
         *   suppression's justification is a record's rationale, the reader's own
         *   text: a rationale holding one made a report no consumer would parse.
         */
        struct SarifJsonOpts : glz::opts
        {
            bool escape_control_characters = true;
        };

        constexpr SarifJsonOpts sarif_json_opts{};

        std::string to_uri(const std::string& path)
        {
            std::string uri = path;
            for (char& c : uri)
            {
                if (c == '\\')
                {
                    c = '/';
                }
            }
            return uri;
        }

        bool write_text_file(const std::string& out_dir, const std::string& file_name,
                             const std::string& content)
        {
            return write_file_atomic(out_dir, file_name, content);
        }

        std::string html_escape(const std::string& text)
        {
            std::string out;
            out.reserve(text.size());
            for (const char c : text)
            {
                switch (c)
                {
                case '&':
                    out += "&amp;";
                    break;
                case '<':
                    out += "&lt;";
                    break;
                case '>':
                    out += "&gt;";
                    break;
                case '"':
                    out += "&quot;";
                    break;
                case '\'':
                    out += "&#39;";
                    break;
                default:
                    out += c;
                    break;
                }
            }
            return out;
        }

        // Split a path into (directory-with-separator, basename) for display.
        std::pair<std::string, std::string> split_path(const std::string& path)
        {
            const size_t slash = path.find_last_of("/\\");
            if (slash == std::string::npos)
            {
                return { std::string(), path };
            }
            return { path.substr(0U, slash + 1U), path.substr(slash + 1U) };
        }

        bool is_ident_start(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        }

        bool is_ident_char(char c)
        {
            return is_ident_start(c) || (c >= '0' && c <= '9');
        }

        const std::unordered_set<std::string>& c_keywords()
        {
            static const std::unordered_set<std::string> kw = {
                "auto",       "break",    "case",     "char",   "const",   "continue",
                "default",    "do",       "double",   "else",   "enum",    "extern",
                "float",      "for",      "goto",     "if",     "inline",  "int",
                "long",       "register", "restrict", "return", "short",   "signed",
                "sizeof",     "static",   "struct",   "switch", "typedef", "union",
                "unsigned",   "void",     "volatile", "while",  "_Bool",   "_Complex",
                "_Imaginary", "bool",     "true",     "false",  "NULL"
            };
            return kw;
        }

        // Read a text file into lines (a trailing CR is stripped). Returns an empty
        // vector if the file cannot be opened.
        std::vector<std::string> read_file_lines(const std::string& path)
        {
            std::vector<std::string> lines;
            std::ifstream            in(path, std::ios::binary);
            if (!in)
            {
                return lines;
            }
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                {
                    line.pop_back();
                }
                lines.push_back(line);
            }
            return lines;
        }

        void append_token(std::string& out, const char* cls, const std::string& text)
        {
            if (text.empty())
            {
                return;
            }
            if (cls == nullptr)
            {
                out += html_escape(text);
            }
            else
            {
                out += "<span class=\"t-";
                out += cls;
                out += "\">";
                out += html_escape(text);
                out += "</span>";
            }
        }

        // Minimal C syntax highlighter for one source line. `in_block` carries the
        // /* ... */ state across lines. Not a full lexer — just enough to colour a
        // short report fragment. All emitted text is HTML-escaped.
        std::string highlight_c_line(const std::string& line, bool& in_block)
        {
            std::string  out;
            const size_t n = line.size();
            size_t       i = 0U;

            if (!in_block)
            {
                size_t f = 0U;
                while (f < n && (line[f] == ' ' || line[f] == '\t'))
                {
                    ++f;
                }
                if (f < n && line[f] == '#')
                {
                    append_token(out, nullptr, line.substr(0U, f));
                    append_token(out, "pre", line.substr(f));
                    return out;
                }
            }

            while (i < n)
            {
                const char c = line[i];

                if (in_block)
                {
                    const size_t end = line.find("*/", i);
                    if (end == std::string::npos)
                    {
                        append_token(out, "com", line.substr(i));
                        i = n;
                    }
                    else
                    {
                        append_token(out, "com", line.substr(i, end + 2U - i));
                        i        = end + 2U;
                        in_block = false;
                    }
                    continue;
                }

                if (c == '/' && i + 1U < n && line[i + 1U] == '/')
                {
                    append_token(out, "com", line.substr(i));
                    i = n;
                    continue;
                }
                if (c == '/' && i + 1U < n && line[i + 1U] == '*')
                {
                    const size_t end = line.find("*/", i + 2U);
                    if (end == std::string::npos)
                    {
                        append_token(out, "com", line.substr(i));
                        in_block = true;
                        i        = n;
                    }
                    else
                    {
                        append_token(out, "com", line.substr(i, end + 2U - i));
                        i = end + 2U;
                    }
                    continue;
                }
                if (c == '"' || c == '\'')
                {
                    const char quote = c;
                    size_t     j     = i + 1U;
                    while (j < n)
                    {
                        if (line[j] == '\\' && j + 1U < n)
                        {
                            j += 2U;
                            continue;
                        }
                        if (line[j] == quote)
                        {
                            ++j;
                            break;
                        }
                        ++j;
                    }
                    append_token(out, "str", line.substr(i, j - i));
                    i = j;
                    continue;
                }
                if (c >= '0' && c <= '9')
                {
                    size_t j = i + 1U;
                    while (j < n && (is_ident_char(line[j]) || line[j] == '.'))
                    {
                        ++j;
                    }
                    append_token(out, "num", line.substr(i, j - i));
                    i = j;
                    continue;
                }
                if (is_ident_start(c))
                {
                    size_t j = i + 1U;
                    while (j < n && is_ident_char(line[j]))
                    {
                        ++j;
                    }
                    const std::string word = line.substr(i, j - i);
                    append_token(out, c_keywords().count(word) ? "kw" : nullptr, word);
                    i = j;
                    continue;
                }
                if (c == ' ' || c == '\t')
                {
                    size_t j = i + 1U;
                    while (j < n && (line[j] == ' ' || line[j] == '\t'))
                    {
                        ++j;
                    }
                    append_token(out, nullptr, line.substr(i, j - i));
                    i = j;
                    continue;
                }

                // A run of operator/punctuation characters, stopping before anything
                // that begins another token kind (so '/' can still open a comment).
                size_t j = i;
                while (j < n)
                {
                    const char d = line[j];
                    if (is_ident_start(d) || (d >= '0' && d <= '9') || d == ' ' || d == '\t' ||
                        d == '"' || d == '\'' || d == '/')
                    {
                        break;
                    }
                    ++j;
                }
                if (j == i)
                {
                    append_token(out, "pun", std::string(1U, c));
                    ++i;
                }
                else
                {
                    append_token(out, "pun", line.substr(i, j - i));
                    i = j;
                }
            }
            return out;
        }
    } // namespace

    bool write_file_atomic(const std::string& out_dir, const std::string& file_name,
                           const std::string& content)
    {
        std::error_code ec;
        fs::create_directories(out_dir, ec);

        const fs::path path      = fs::path(out_dir) / file_name;
        const fs::path temporary = fs::path(out_dir) / (file_name + ".partial");
        bool           written   = false;

        {
            std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);

            if (stream)
            {
                stream.write(content.data(), static_cast<std::streamsize>(content.size()));
                stream.flush();
                written = static_cast<bool>(stream);
            }
        }

        if (written)
        {
            // Replaces an existing file in one step; there is no moment at which
            // the destination holds part of either version.
            fs::rename(temporary, path, ec);
            written = !ec;
        }

        if (!written)
        {
            fs::remove(temporary, ec);
        }

        return written;
    }

    bool write_sarif(const Violations& violations, const Catalog& catalog,
                     const std::string& out_dir, const std::string& plan,
                     const SarifProvenance& provenance)
    {
        using namespace sarif;

        SarifLog log;
        log.version = "2.1.0"; // version-literal: not the product version -- SARIF's

        SarifRun run;
        run.tool.driver.name    = version::product();
        run.tool.driver.version = version::tool();

        if (!plan.empty())
        {
            SarifRunProperties properties;
            properties.guidelineRecategorizationPlan = plan;
            run.properties                           = std::move(properties);
        }

        // Emit a full descriptor for every catalogued rule and remember its position,
        // so each result can point at it by ruleIndex rather than repeating metadata.
        std::map<std::string, int32_t> rule_index;
        for (const RuleInfo& rule : catalog.rules())
        {
            SarifReportingDescriptor descriptor;
            descriptor.id                           = rule.id;
            descriptor.shortDescription.text        = rule.description;
            descriptor.defaultConfiguration.level   = Catalog::severity_for(rule.category);
            descriptor.properties.category          = rule.category;
            descriptor.properties.editions          = rule.editions;
            descriptor.properties.standardReference = rule.standard_ref;

            // Present only where a plan moved the guideline, so a reader can tell the
            // project's decision from the standard's own text without holding the plan.
            if (!rule.original_category.empty())
            {
                descriptor.properties.originalCategory = rule.original_category;
            }

            rule_index[rule.id] = static_cast<int32_t>(run.tool.driver.rules.size());
            run.tool.driver.rules.push_back(std::move(descriptor));
        }

        // The inputs, always: a SARIF is the CI contract, and a finding read without
        // the plan and records it was judged against cannot be checked by anyone.
        for (const SarifInputArtifact& input : provenance.artifacts)
        {
            SarifArtifact artifact;
            artifact.location.uri = input.uri;

            if (!input.uri_base_id.empty())
            {
                artifact.location.uriBaseId = input.uri_base_id;
            }

            artifact.hashes.sha256   = input.sha256;
            artifact.properties.role = input.role;

            run.artifacts.push_back(std::move(artifact));
        }

        for (const Violation& violation : violations)
        {
            SarifResult result;
            result.ruleId       = violation.rule_id;
            const auto found    = rule_index.find(violation.rule_id);
            result.ruleIndex    = (found != rule_index.end()) ? found->second : -1;
            result.level        = violation.severity;
            result.message.text = violation.message;

            SarifLocation location;
            location.physicalLocation.artifactLocation.uri = to_uri(violation.file);
            location.physicalLocation.region.startLine     = violation.line;
            location.physicalLocation.region.startColumn   = violation.column;
            result.locations.push_back(std::move(location));

            // The macro chain: where each macro the construct came through wrote it, and
            // where a macro was expanded. The finding's own place is the one a deviation
            // anchors to; these say how the construct got there.
            if (!violation.related.empty())
            {
                std::vector<SarifRelatedLocation> related;

                related.reserve(violation.related.size());

                for (const RelatedLocation& place : violation.related)
                {
                    SarifRelatedLocation entry;
                    entry.id = static_cast<uint32_t>(related.size());
                    entry.physicalLocation.artifactLocation.uri = to_uri(place.file);
                    entry.physicalLocation.region.startLine     = place.line;
                    entry.physicalLocation.region.startColumn   = place.column;
                    entry.message.text                          = place.message;
                    related.push_back(std::move(entry));
                }

                result.relatedLocations = std::move(related);
            }

            // A deviated finding is reported, not withheld — the deviations are the
            // evidence a compliance argument is made of — and SARIF's suppression is
            // exactly the field for "reported, justified, not a failure".
            if (!violation.deviation.empty())
            {
                SarifSuppression suppression;
                suppression.kind = "external"; // the justification is in the plan
                suppression.status =
                    (violation.deviation == "approved") ? "accepted" : "underReview";
                suppression.justification = violation.deviation_rationale;

                if ((violation.deviation_record >= 0) &&
                    (static_cast<std::size_t>(violation.deviation_record) <
                     provenance.records.size()))
                {
                    const SarifRecordSource& record =
                        provenance
                            .records[static_cast<std::size_t>(violation.deviation_record)];

                    SarifSuppressionProperties properties;
                    properties.source = record.source;
                    properties.index  = record.index;

                    if (!record.plan.empty())
                    {
                        properties.plan = record.plan;
                    }

                    suppression.properties = std::move(properties);
                }

                result.suppressions = std::vector<SarifSuppression>{ std::move(suppression) };
            }

            run.results.push_back(std::move(result));
        }
        log.runs.push_back(std::move(run));

        std::string buffer;
        if (glz::write<sarif_json_opts>(log, buffer))
        {
            return false;
        }
        return write_text_file(out_dir, "envy-ast.sarif", buffer);
    }

    // Named, not anonymous: glaze reflects on the type, which requires external
    // linkage — the same reason the sarif structures above are in a named namespace.
    namespace metrics_out
    {
        /*
         *   The exported shape, kept apart from the internal one on purpose: the
         *   structures in metrics.hpp may be reorganised, and this is a contract.
         *   `file_key` is internal — an identity used to collapse a header measured by
         *   several units — and is not exported.
         */
        struct MetricsFileOut
        {
            std::string file;
            uint64_t    bytes            = 0U;
            uint32_t    lines            = 0U;
            uint32_t    code_lines       = 0U;
            uint32_t    functions        = 0U;
            uint32_t    cyclomatic_total = 0U;
            uint32_t    cyclomatic_max   = 0U;
        };

        struct MetricsFunctionOut
        {
            std::string file;
            std::string name;
            uint32_t    line       = 0U;
            uint32_t    lines      = 0U;
            uint32_t    parameters = 0U;
            uint32_t    cyclomatic = 0U;
        };

        struct MetricsSummaryOut
        {
            uint32_t files            = 0U;
            uint32_t functions        = 0U;
            uint64_t bytes            = 0U;
            uint32_t lines            = 0U;
            uint32_t code_lines       = 0U;
            uint32_t cyclomatic_total = 0U;
            uint32_t cyclomatic_max   = 0U;
            double   cyclomatic_mean  = 0.0;
        };

        struct MetricsOut
        {
            std::string                     schema = "envy-ast-metrics/1";
            MetricsSummaryOut               summary;
            std::vector<MetricsFileOut>     files;
            std::vector<MetricsFunctionOut> functions;
        };
    } // namespace metrics_out

    bool write_metrics(const Metrics& metrics, const std::string& out_dir)
    {
        using namespace metrics_out;

        MetricsOut out;

        MetricsFileOut     file_out;
        MetricsFunctionOut function_out;

        for (const FileMetric& file : metrics.files)
        {
            file_out                  = MetricsFileOut();
            file_out.file             = to_uri(file.file);
            file_out.bytes            = file.bytes;
            file_out.lines            = file.lines;
            file_out.code_lines       = file.code_lines;
            file_out.functions        = file.functions;
            file_out.cyclomatic_total = file.cyclomatic_total;
            file_out.cyclomatic_max   = file.cyclomatic_max;

            out.summary.bytes += file.bytes;
            out.summary.lines += file.lines;
            out.summary.code_lines += file.code_lines;

            out.files.push_back(std::move(file_out));
        }

        for (const FunctionMetric& function : metrics.functions)
        {
            function_out            = MetricsFunctionOut();
            function_out.file       = to_uri(function.file);
            function_out.name       = function.name;
            function_out.line       = function.line;
            function_out.lines      = function.lines;
            function_out.parameters = function.parameters;
            function_out.cyclomatic = function.cyclomatic;

            out.summary.cyclomatic_total += function.cyclomatic;

            out.summary.cyclomatic_max =
                std::max(out.summary.cyclomatic_max, function.cyclomatic);

            out.functions.push_back(std::move(function_out));
        }

        out.summary.files     = static_cast<uint32_t>(metrics.files.size());
        out.summary.functions = static_cast<uint32_t>(metrics.functions.size());

        if (!metrics.functions.empty())
        {
            out.summary.cyclomatic_mean = static_cast<double>(out.summary.cyclomatic_total) /
                                          static_cast<double>(metrics.functions.size());
        }

        std::string buffer;
        if (glz::write_json(out, buffer))
        {
            return false;
        }

        return write_text_file(out_dir, "envy-ast-metrics.json", buffer);
    }

    bool write_html(const Violations& violations, const Catalog& catalog,
                    const std::string& out_dir, const std::string& plan)
    {
        // Aggregate for the summary, the severity bar and the rule legend.
        std::set<std::string>           files;
        std::map<std::string, uint32_t> by_severity;
        std::set<std::string>           fired_rules;
        uint32_t                        deviated = 0U;
        for (const Violation& v : violations)
        {
            files.insert(v.file);
            by_severity[v.severity] += 1U;
            fired_rules.insert(v.rule_id);

            if (!v.deviation.empty())
            {
                ++deviated;
            }
        }

        std::string body;
        body.reserve(6144U + violations.size() * 320U);

        body += "<!doctype html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
                "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
                "<title>envy-ast Compliance Report</title>\n<style>\n";
        body += R"CSS(:root{
  --bg:#0d1117;--fg:#e6edf3;--muted:#9198a1;--border:#3d444d;--subtle:#161b22;--accent:#4493f8;
  --err-fg:#ff7b72;--err-bg:#25171c;--warn-fg:#d29922;--warn-bg:#221c10;--note-fg:#79c0ff;--note-bg:#12233b;--ok:#3fb950;
  --code-bg:#010409;--hl-bg:#1b2333;--lno:#6e7681;
  --t-kw:#ff7b72;--t-str:#a5d6ff;--t-com:#8b949e;--t-num:#79c0ff;--t-pre:#d2a8ff;--t-pun:#c9d1d9;
}
:root[data-theme="light"]{
  --bg:#ffffff;--fg:#1f2328;--muted:#59636e;--border:#d1d9e0;--subtle:#f6f8fa;--accent:#0969da;
  --err-fg:#cf222e;--err-bg:#ffebe9;--warn-fg:#9a6700;--warn-bg:#fff8c5;--note-fg:#0550ae;--note-bg:#ddf4ff;--ok:#1a7f37;
  --code-bg:#f6f8fa;--hl-bg:#fff8c5;--lno:#8c959f;
  --t-kw:#cf222e;--t-str:#0a3069;--t-com:#6e7781;--t-num:#0550ae;--t-pre:#6639ba;--t-pun:#1f2328;
}
*{box-sizing:border-box;}
body{margin:0;background:var(--bg);color:var(--fg);line-height:1.5;font-size:15px;
  font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,Helvetica,Arial,sans-serif;-webkit-font-smoothing:antialiased;}
.wrap{max-width:940px;margin:0 auto;padding:44px 24px 96px;}
.mono{font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,"Liberation Mono",monospace;font-size:.92em;}
.htop{display:flex;align-items:center;justify-content:space-between;gap:12px;}
.brand{display:flex;align-items:center;gap:9px;font-weight:600;font-size:14px;color:var(--muted);}
.brand .dot{width:11px;height:11px;border-radius:3px;background:var(--accent);}
.tt{display:inline-flex;align-items:center;justify-content:center;width:34px;height:34px;padding:0;border:1px solid var(--border);border-radius:9px;background:transparent;color:var(--muted);cursor:pointer;transition:background .12s ease,color .12s ease;}
.tt:hover{background:var(--subtle);color:var(--fg);}
.ic-sun,.ic-moon{width:16px;height:16px;display:block;}
.ic-moon{display:none;}
:root[data-theme="light"] .ic-sun{display:none;}
:root[data-theme="light"] .ic-moon{display:block;}
h1{font-size:28px;line-height:1.15;margin:18px 0 6px;letter-spacing:-.02em;font-weight:600;}
.lead{color:var(--muted);margin:0;}
.stats{display:flex;flex-wrap:wrap;gap:12px;margin:28px 0 0;}
.stat{border:1px solid var(--border);border-radius:12px;padding:14px 18px;min-width:104px;background:var(--subtle);}
.stat .n{font-size:24px;font-weight:600;line-height:1;letter-spacing:-.02em;}
.stat .l{color:var(--muted);font-size:12px;text-transform:uppercase;letter-spacing:.05em;margin-top:7px;}
.sevbar{display:flex;flex-wrap:wrap;gap:8px;margin-top:16px;}
.pill{display:inline-flex;align-items:center;gap:6px;border-radius:999px;padding:3px 11px;font-size:12px;font-weight:600;white-space:nowrap;}
.pill::before{content:"";width:7px;height:7px;border-radius:50%;background:currentColor;}
.sev-error{color:var(--err-fg);background:var(--err-bg);}
.sev-warning{color:var(--warn-fg);background:var(--warn-bg);}
.sev-note{color:var(--note-fg);background:var(--note-bg);}
.findings{margin-top:34px;}
.rows{border:1px solid var(--border);border-radius:14px;overflow:hidden;}
.v{border-top:1px solid var(--border);}
.v:first-child{border-top:0;}
.v>summary{display:grid;grid-template-columns:4px minmax(0,1fr) auto;cursor:pointer;list-style:none;transition:background .12s ease;}
.v>summary::-webkit-details-marker{display:none;}
.v>summary:hover{background:var(--subtle);}
.accent{background:var(--border);}
.v.error>summary .accent{background:var(--err-fg);}
.v.warning>summary .accent{background:var(--warn-fg);}
.v.note>summary .accent{background:var(--note-fg);}
.rbody{padding:14px 16px;min-width:0;}
.msg{font-weight:500;letter-spacing:-.01em;}
.meta{margin-top:7px;color:var(--muted);font-size:13px;display:flex;flex-wrap:wrap;gap:7px 14px;align-items:center;}
.file{overflow-wrap:anywhere;}
.file b{color:var(--fg);font-weight:600;}
.stdref{flex-basis:100%;}
.cp{display:inline-flex;align-items:center;justify-content:center;width:20px;height:20px;padding:0;border:1px solid var(--border);border-radius:6px;background:transparent;color:var(--muted);cursor:pointer;flex-shrink:0;transition:background .12s ease,color .12s ease,border-color .12s ease;}
.cp:hover{background:var(--subtle);color:var(--fg);}
.cp svg{width:12px;height:12px;display:block;pointer-events:none;}
.cp.ok{color:var(--ok);border-color:var(--ok);}
.side{display:flex;align-items:center;gap:9px;padding:14px 16px;}
.chev{width:14px;height:14px;color:var(--muted);transition:transform .15s ease;flex-shrink:0;}
.v[open]>summary .chev{transform:rotate(90deg);}
.rid{color:var(--muted);border:1px solid var(--border);border-radius:7px;padding:2px 8px;}
.frag{border-top:1px solid var(--border);background:var(--code-bg);}
.code{font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,"Liberation Mono",monospace;font-size:12.5px;line-height:1.6;overflow-x:auto;padding:10px 0;}
.cl{display:flex;padding:0 16px;}
.cl.hl{background:var(--hl-bg);box-shadow:inset 2px 0 0 var(--accent);}
.ln{flex:0 0 32px;text-align:right;color:var(--lno);margin-right:16px;user-select:none;-webkit-user-select:none;}
.lx{white-space:pre;}
.t-kw{color:var(--t-kw);}
.t-str{color:var(--t-str);}
.t-com{color:var(--t-com);font-style:italic;}
.t-num{color:var(--t-num);}
.t-pre{color:var(--t-pre);}
.t-pun{color:var(--t-pun);}
.na{padding:12px 16px;color:var(--muted);font-size:13px;}
.legend{margin-top:44px;border-top:1px solid var(--border);padding-top:26px;}
.legend h2{font-size:12px;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:0 0 16px;font-weight:600;}
.rule{margin-bottom:18px;}
.rule .h{display:flex;align-items:center;gap:10px;flex-wrap:wrap;}
.rule .id{font-weight:600;}
.rule .ref{color:var(--muted);font-size:13px;}
.cat{font-size:11px;text-transform:uppercase;letter-spacing:.04em;border:1px solid var(--border);border-radius:6px;padding:2px 7px;color:var(--muted);}
.was{font-size:11px;color:var(--muted);font-style:italic;}
.plan{margin:6px 0 0;color:var(--muted);font-size:13px;}
.plan b{color:var(--fg);font-weight:600;}
.dev{font-size:11px;font-weight:600;border-radius:6px;padding:2px 7px;white-space:nowrap;}
.dev.ok{color:var(--ok);border:1px solid var(--ok);}
.dev.pend{color:var(--warn-fg);border:1px solid var(--warn-fg);}
.why{margin:0;padding:10px 14px;border-left:3px solid var(--border);background:var(--subtle);color:var(--muted);font-size:13px;}
.why b{color:var(--fg);font-weight:600;}
.desc{color:var(--muted);margin-top:5px;max-width:72ch;}
.empty{text-align:center;padding:72px 0;}
.empty .big{font-size:22px;font-weight:600;color:var(--ok);}
.empty div+div{color:var(--muted);margin-top:6px;}
footer{margin-top:52px;color:var(--muted);font-size:12px;}
)CSS";
        body += "</style>\n";
        body += "<script>(function(){var r=document.documentElement;try{var "
                "t=localStorage.getItem('envy-ast-theme');"
                "if(t==='light'||t==='dark'){r.setAttribute('data-theme',t);}}catch(e){}})();</"
                "script>\n";
        body += "</head>\n<body>\n<div class=\"wrap\">\n";

        body += "<header>\n<div class=\"htop\">\n"
                "<div class=\"brand\"><span class=\"dot\"></span>envy-ast</div>\n";
        body +=
            "<button id=\"tt\" class=\"tt\" type=\"button\" aria-label=\"Toggle color theme\" "
            "title=\"Toggle light / dark\">"
            "<svg class=\"ic-sun\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" "
            "stroke-width=\"2\" "
            "stroke-linecap=\"round\" stroke-linejoin=\"round\" aria-hidden=\"true\">"
            "<circle cx=\"12\" cy=\"12\" r=\"4\"/>"
            "<path d=\"M12 2v2M12 20v2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M2 12h2M20 12h2M4.9 "
            "19.1l1.4-1.4M17.7 6.3l1.4-1.4\"/>"
            "</svg>"
            "<svg class=\"ic-moon\" viewBox=\"0 0 24 24\" fill=\"none\" "
            "stroke=\"currentColor\" stroke-width=\"2\" "
            "stroke-linecap=\"round\" stroke-linejoin=\"round\" aria-hidden=\"true\">"
            "<path d=\"M21 12.79A9 9 0 1 1 11.21 3 7 7 0 0 0 21 12.79z\"/></svg>"
            "</button>\n</div>\n";
        body += "<h1>Compliance Report</h1>\n";
        if (violations.empty())
        {
            body += "<p class=\"lead\">No violations across the analysed sources.</p>\n";
        }
        else
        {
            body += "<p class=\"lead\">" + std::to_string(violations.size()) + " violation" +
                    (violations.size() == 1U ? "" : "s") + " in " +
                    std::to_string(files.size()) + " file" + (files.size() == 1U ? "" : "s");

            // A deviated finding is in the report but is not work outstanding, and the
            // headline has to say so — otherwise a plan that correctly excuses 344
            // findings reads exactly like one that excused none.
            if (deviated > 0U)
            {
                body += ", of which " + std::to_string(deviated) + " " +
                        (deviated == 1U ? "is" : "are") + " covered by a deviation";
            }

            body += ".</p>\n";
        }

        // The plan the findings were judged against, named in the words an auditor
        // expects rather than the word a developer types. MISRA Compliance 2020 makes
        // the re-categorization plan part of the compliance evidence, so a report that
        // does not say which plan produced it cannot be read on its own.
        if (!plan.empty())
        {
            body += "<p class=\"plan\">Guideline re-categorization plan: <b>" +
                    html_escape(plan) + "</b>";

            if (deviated > 0U)
            {
                body += " &middot; " + std::to_string(deviated) + " finding" +
                        (deviated == 1U ? "" : "s") + " covered by a deviation record";
            }

            body += "</p>\n";
        }

        body += "</header>\n";

        if (violations.empty())
        {
            body += "<div class=\"empty\"><div class=\"big\">No violations</div>"
                    "<div>Every analysed translation unit is compliant.</div></div>\n";
        }
        else
        {
            body += "<div class=\"stats\">\n";
            body += "<div class=\"stat\"><div class=\"n\">" +
                    std::to_string(violations.size()) +
                    "</div><div class=\"l\">Violations</div></div>\n";
            body += "<div class=\"stat\"><div class=\"n\">" + std::to_string(files.size()) +
                    "</div><div class=\"l\">Files</div></div>\n";
            body += "<div class=\"stat\"><div class=\"n\">" +
                    std::to_string(fired_rules.size()) +
                    "</div><div class=\"l\">Rules</div></div>\n";
            body += "</div>\n";

            body += "<div class=\"sevbar\">\n";
            for (const char* sev : { "error", "warning", "note" })
            {
                const auto it = by_severity.find(sev);
                if (it != by_severity.end())
                {
                    body += "<span class=\"pill sev-" + std::string(sev) + "\">" +
                            std::to_string(it->second) + " " + sev + "</span>\n";
                }
            }
            body += "</div>\n";

            body += "<section class=\"findings\">\n<div class=\"rows\">\n";

            // Longest common directory prefix of the reported files, so paths render
            // relative to it. The copy button still carries the full absolute path.
            std::string base_prefix;
            {
                bool first = true;
                for (const std::string& f : files)
                {
                    if (first)
                    {
                        base_prefix = f;
                        first       = false;
                        continue;
                    }
                    const size_t n =
                        base_prefix.size() < f.size() ? base_prefix.size() : f.size();
                    size_t i = 0U;
                    while (i < n && base_prefix[i] == f[i])
                    {
                        ++i;
                    }
                    base_prefix.resize(i);
                }
                const size_t slash = base_prefix.find_last_of("/\\");
                base_prefix = (slash == std::string::npos) ? std::string()
                                                           : base_prefix.substr(0U, slash + 1U);
            }

            std::map<std::string, std::vector<std::string>> file_cache;
            for (const Violation& v : violations)
            {
                std::string rel = v.file;
                if (rel.size() >= base_prefix.size() &&
                    rel.compare(0U, base_prefix.size(), base_prefix) == 0)
                {
                    rel = rel.substr(base_prefix.size());
                }
                const auto [reldir, relbase] = split_path(rel);
                const std::string loc = std::to_string(v.line) + ":" + std::to_string(v.column);
                const std::string sev = html_escape(v.severity);

                auto cached = file_cache.find(v.file);
                if (cached == file_cache.end())
                {
                    cached = file_cache.emplace(v.file, read_file_lines(v.file)).first;
                }
                const std::vector<std::string>& src = cached->second;

                body += "<details class=\"v " + sev + "\">";
                body += "<summary>";
                body += "<div class=\"accent\"></div>";
                body += "<div class=\"rbody\">";
                body += "<div class=\"msg\">" + html_escape(v.message) + "</div>";
                body += "<div class=\"meta\">";
                body +=
                    "<button class=\"cp\" type=\"button\" data-path=\"" + html_escape(v.file) +
                    "\" aria-label=\"Copy full path\" title=\"Copy full path\">"
                    "<svg viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" "
                    "stroke-width=\"2\" "
                    "stroke-linecap=\"round\" stroke-linejoin=\"round\" aria-hidden=\"true\">"
                    "<rect x=\"9\" y=\"9\" width=\"13\" height=\"13\" rx=\"2\"/>"
                    "<path d=\"M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1\"/>"
                    "</svg></button>";
                body += "<span class=\"file mono\">" + html_escape(reldir) + "<b>" +
                        html_escape(relbase) + "</b></span>";
                body += "<span class=\"mono\">" + loc + "</span>";
                body += "<span class=\"pill sev-" + sev + "\">" + sev + "</span>";

                // A deviated finding is shown, not hidden. The badge says which of the
                // two states it is in, because an unapproved record is a proposal and
                // does not permit anything yet.
                if (v.deviation == "approved")
                {
                    body += "<span class=\"dev ok\">deviated</span>";
                }
                else if (v.deviation == "proposed")
                {
                    body += "<span class=\"dev pend\">deviation proposed</span>";
                }

                body += "<span class=\"stdref\">" + html_escape(v.standard_ref) + "</span>";
                body += "</div></div>";
                body += "<div class=\"side\">"
                        "<svg class=\"chev\" viewBox=\"0 0 24 24\" fill=\"none\" "
                        "stroke=\"currentColor\" "
                        "stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\" "
                        "aria-hidden=\"true\">"
                        "<path d=\"M9 6l6 6-6 6\"/></svg>";
                body += "<span class=\"rid mono\">" + html_escape(v.rule_id) + "</span></div>";
                body += "</summary>";

                body += "<div class=\"frag\">";

                // The rationale, where the reader is looking at the code it excuses.
                // That is the whole point of keeping a deviated finding in the report:
                // an auditor reads the violation and the argument for it together.
                if (!v.deviation_rationale.empty())
                {
                    body += "<p class=\"why\"><b>";
                    body += (v.deviation == "approved") ? "Approved deviation:"
                                                        : "Proposed deviation, not yet "
                                                          "approved:";
                    body += "</b> " + html_escape(v.deviation_rationale) + "</p>";
                }

                if (!src.empty() && v.line >= 1U && v.line <= src.size())
                {
                    const size_t startL =
                        (v.line > 3U) ? (static_cast<size_t>(v.line) - 3U) : 1U;
                    const size_t endL =
                        std::min<size_t>(src.size(), static_cast<size_t>(v.line) + 3U);
                    bool in_block = false;
                    body += "<div class=\"code\">";
                    for (size_t ln = startL; ln <= endL; ++ln)
                    {
                        const std::string lh = highlight_c_line(src[ln - 1U], in_block);
                        body += "<div class=\"cl";
                        if (ln == v.line)
                        {
                            body += " hl";
                        }
                        body += "\"><span class=\"ln\">" + std::to_string(ln) +
                                "</span><span class=\"lx\">" + lh + "</span></div>";
                    }
                    body += "</div>";
                }
                else
                {
                    body += "<div class=\"na\">Source not available at report time.</div>";
                }
                body += "</div></details>\n";
            }
            body += "</div>\n</section>\n";

            body += "<div class=\"legend\">\n<h2>Rules</h2>\n";
            for (const RuleInfo& rule : catalog.rules())
            {
                if (fired_rules.find(rule.id) == fired_rules.end())
                {
                    continue;
                }
                std::string editions;
                for (size_t i = 0U; i < rule.editions.size(); ++i)
                {
                    editions +=
                        (i == 0U ? std::string() : std::string(", ")) + rule.editions[i];
                }
                body += "<div class=\"rule\">\n<div class=\"h\">";
                body += "<span class=\"id\">" + html_escape(rule.id) + "</span>";
                body += "<span class=\"ref\">" + html_escape(rule.standard_ref) + "</span>";
                body += "<span class=\"cat\">" + html_escape(rule.category) + "</span>";

                // Where a plan moved the guideline, say what the standard itself says,
                // so a reader can tell the project's decision from the standard's text.
                if (!rule.original_category.empty())
                {
                    body += "<span class=\"was\">the standard says " +
                            html_escape(rule.original_category) + "</span>";
                }
                if (!editions.empty())
                {
                    body += "<span class=\"cat\">" + html_escape(editions) + "</span>";
                }
                body += "</div>\n<div class=\"desc\">" + html_escape(rule.description) +
                        "</div>\n</div>\n";
            }
            body += "</div>\n";
        }

        body += "<footer>Generated by " + version::product() + " " + version::tool() +
                " — self-contained report, no external assets.</footer>\n";
        body += "</div>\n";
        body += "<script>(function(){var "
                "r=document.documentElement,b=document.getElementById('tt');"
                "if(b){b.addEventListener('click',function(){"
                "var cur=r.getAttribute('data-theme')==='light'?'light':'dark';"
                "var next=cur==='light'?'dark':'light';r.setAttribute('data-theme',next);"
                "try{localStorage.setItem('envy-ast-theme',next);}catch(e){}});}"
                "document.addEventListener('click',function(e){"
                "var t=e.target.closest?e.target.closest('.cp'):null;if(!t){return;}"
                "e.preventDefault();e.stopPropagation();var p=t.getAttribute('data-path');"
                "var "
                "ok=function(){t.classList.add('ok');setTimeout(function(){t.classList.remove('"
                "ok');},1200);};"
                "if(navigator.clipboard&&navigator.clipboard.writeText){navigator.clipboard."
                "writeText(p).then(ok,function(){});}"
                "else{try{var "
                "a=document.createElement('textarea');a.value=p;a.style.position='fixed';a."
                "style.opacity='0';"
                "document.body.appendChild(a);a.focus();a.select();document.execCommand('copy')"
                ";document.body.removeChild(a);ok();}catch(err){}}"
                "});})();</script>\n";
        body += "</body>\n</html>\n";

        return write_text_file(out_dir, "envy-ast.html", body);
    }
} // namespace envy_ast
