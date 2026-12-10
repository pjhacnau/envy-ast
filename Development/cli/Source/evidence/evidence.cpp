/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: evidence.cpp
* Description: Building the compliance evidence model, verifying it, and
*              rendering it as envy-ast-evidence.json.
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

#include "evidence.hpp"

#include <cctype>
#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <glaze/glaze.hpp>

#include <date/date.hpp>
#include <digest/digest.hpp>
#include <sourcetext/sourcetext.hpp>
#include <version/version.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    /*
     *   The exported shape of envy-ast-evidence.json, schema envy-ast-evidence/1.
     *
     *   Named rather than anonymous, because glaze reflects on these types and
     *   reflection wants external linkage. There is no `description` member
     *   anywhere below, and that is a requirement rather than an omission: the
     *   catalog's wording never reaches the evidence.
     */
    namespace evidence_out
    {
        struct CountsOut
        {
            int64_t mandatory = 0;
            int64_t required  = 0;
            int64_t advisory  = 0;
            int64_t total     = 0;
        };

        struct MoveLineOut
        {
            std::string rule_id;
            std::string guideline;
            std::string from;
            std::string to;
            CountsOut   change;
            uint32_t    entry = 0U; // position in `recategorizations`
        };

        struct StatementOut
        {
            CountsOut                published;
            std::vector<MoveLineOut> moves;
            CountsOut                plan;
            CountsOut                excused;
            int64_t                  advisory = 0;
            CountsOut                failing;
            uint32_t                 proposed_memo  = 0U;
            uint32_t                 mandatory_memo = 0U;
        };

        struct MatrixRowOut
        {
            std::string category;
            uint32_t    compliant   = 0U;
            uint32_t    deviations  = 0U;
            uint32_t    violations  = 0U;
            uint32_t    disapplied  = 0U;
            uint32_t    not_checked = 0U;
            uint32_t    total       = 0U;

            // The columns whose count blocks a claim: a level the category does not
            // permit, or Not checked on a Mandatory or Required guideline.
            std::vector<std::string> blocking;
        };

        struct MatrixOut
        {
            std::vector<MatrixRowOut> rows;
            uint32_t                  illegal_counts = 0U;
            uint32_t                  claim_blockers = 0U;
        };

        struct ChapterOut
        {
            bool        directive_group = false;
            uint32_t    number          = 0U;
            std::string label;
        };

        struct NotCheckedOut
        {
            std::string                cause; // "undetected" | "withheld"
            std::optional<std::string> reason_class;
            std::optional<std::string> reason;
        };

        struct GuidelineOut
        {
            std::string                  rule_id;
            std::string                  guideline;
            ChapterOut                   chapter;
            std::string                  published_category;
            std::string                  category;
            std::string                  method;
            std::string                  analysis;
            std::optional<std::string>   level;
            std::optional<NotCheckedOut> not_checked;

            // Checked, and given its level, over part of what it covers: which part, in
            // envy-ast's words. Written only for such a guideline.
            std::optional<std::string> checked_in_part;

            uint32_t                 published_findings = 0U;
            uint32_t                 findings           = 0U;
            uint32_t                 excused            = 0U;
            uint32_t                 proposed_only      = 0U;
            uint32_t                 uncovered          = 0U;
            std::vector<std::string> records;
        };

        struct ExceptionsOut
        {
            std::vector<std::string> unchecked_mandatory_or_required;
            std::vector<std::string> mandatory_with_violations;
            std::vector<std::string> required_with_violations;
            std::vector<std::string> advisory_with_violations;
            std::vector<std::string> deviations;
            std::vector<std::string> disapplied;
            std::vector<std::string> unchecked_advisory;
        };

        struct MethodsOut
        {
            uint32_t full           = 0U;
            uint32_t decidable_part = 0U;
            uint32_t not_stated     = 0U;
            uint32_t not_checked    = 0U;

            // Of the first three, what this run withheld and what it checked only in
            // part -- written only when there is one, so that every other document is
            // byte for byte what it was.
            std::optional<uint32_t> withheld;
            std::optional<uint32_t> in_part;
        };

        struct StandardOut
        {
            std::string               standard;
            uint32_t                  catalogued = 0U;
            uint32_t                  published  = 0U; // what the standard publishes
            std::vector<std::string>  uncatalogued;    // published, not catalogued
            uint32_t                  detected   = 0U;
            uint32_t                  units      = 0U;
            std::string               status;    // "Observed" | "Claimed"
            std::optional<bool>       satisfies; // absent when the run was incomplete
            StatementOut              findings;
            MatrixOut                 guideline_status;
            ExceptionsOut             exceptions;
            uint32_t                  compliant = 0U;
            MethodsOut                methods;
            std::vector<GuidelineOut> guidelines;
        };

        struct RecordRowOut
        {
            uint32_t approved = 0U;
            uint32_t proposed = 0U;
            uint32_t total    = 0U;
        };

        struct UnmatchedReasonsOut
        {
            uint32_t no_unit_of_language        = 0U;
            uint32_t no_finding_of_guideline    = 0U;
            uint32_t anchor_file_absent         = 0U;
            uint32_t no_finding_where_it_points = 0U;
        };

        struct SourceCountOut
        {
            std::string source;
            std::string document;
            uint32_t    total    = 0U;
            uint32_t    approved = 0U;
        };

        struct RecordStatementOut
        {
            RecordRowOut                matched;
            RecordRowOut                stale;
            RecordRowOut                unmatched;
            RecordRowOut                total;
            UnmatchedReasonsOut         unmatched_reasons;
            std::vector<SourceCountOut> by_source;
            uint32_t                    findings_with_record = 0U;
            uint32_t                    excused              = 0U;
            uint32_t                    not_excused          = 0U;
        };

        struct ApprovalOut
        {
            std::string by;
            std::string date;
            std::string date_state;
            std::string date_as_written;
        };

        struct AnchorOut
        {
            std::string                file;
            uint32_t                   line = 0U;
            std::string                text;
            std::optional<std::string> text_bytes;
        };

        struct RecordOut
        {
            std::string                token;
            std::string                position; // "B.n", as the PDF cites it
            std::string                source;
            uint32_t                   index = 0U;
            std::optional<std::string> plan;
            std::string                document;
            std::string                rule_id;
            std::string                guideline;
            std::string                category;
            std::string                kind;
            std::optional<std::string> scope;
            std::optional<AnchorOut>   anchor;
            bool                       approved = false;
            ApprovalOut                approval;
            std::string                rationale;
            std::string                precautions;
            std::string                status;
            std::optional<std::string> unmatched_reason;
            bool                       matched = false;
            bool                       stale   = false;
            std::optional<std::string> current_text;
            std::optional<std::string> current_text_bytes;
            std::vector<uint32_t>      findings;
            std::vector<uint32_t>      overridden;
            uint32_t                   excused            = 0U;
            uint32_t                   guideline_findings = 0U;
            std::optional<std::string> guideline_level;
        };

        struct FindingOut
        {
            std::string                rule_id;
            std::string                guideline;
            std::string                file;
            uint32_t                   line   = 0U;
            uint32_t                   column = 0U;
            std::string                text;
            std::optional<std::string> text_bytes;
            bool                       in_macro_definition = false;
            std::optional<std::string> record;
            std::optional<std::string> state;
        };

        struct MoveEntryOut
        {
            std::string                source;
            uint32_t                   index = 0U;
            std::optional<std::string> plan;
            std::string                document;
            std::string                rule_id;
            std::string                guideline;
            std::string                from;
            std::string                to;
            std::string                rationale;
            bool                       effective          = true;
            bool                       standard_read      = true;
            uint32_t                   published_findings = 0U;
            uint32_t                   plan_findings      = 0U;
        };

        struct UnitsOut
        {
            uint32_t c       = 0U;
            uint32_t cpp     = 0U;
            uint32_t skipped = 0U;
        };

        struct WithheldInPartOut
        {
            std::string rule_id;
            std::string answered;
        };

        struct CheckedInPartOut
        {
            std::string rule_id;
            std::string checked;
            std::string not_checked;
        };

        struct ScopeOut
        {
            UnitsOut                 units;
            uint32_t                 parse_failures = 0U;
            std::vector<std::string> faulted_units;
            std::vector<std::string> excluded;
            std::vector<std::string> not_reported;
            bool                     single_unit = false;
            std::vector<std::string> withheld_rules;

            // Of withheld_rules, those withheld only in part -- written only when there
            // is one, so that every other document is byte for byte what it was.
            std::optional<std::vector<WithheldInPartOut>> withheld_in_part;

            // The rules a unit the compiler could not build whole withholds in part --
            // written only on a run holding such a unit, as the two keys beside it are.
            std::optional<std::vector<WithheldInPartOut>> withheld_in_recovered;

            // The rules a unit the run did not analyse withholds, an empty `answered`
            // for one it answered nothing of -- written only on a run holding such a
            // unit.
            std::optional<std::vector<WithheldInPartOut>> withheld_not_analysed;

            // Guidelines checked, and given a level, over part of what they cover --
            // written only when there is one, as withheld_in_part is.
            std::optional<std::vector<CheckedInPartOut>> checked_in_part;

            std::string boolean_type;
            bool        direct_sources = false;
        };

        struct ToolOut
        {
            std::string product;
            std::string version;
            std::string clang;
        };

        struct DigestOut
        {
            std::string role;
            std::string name;
            std::string sha256;
        };

        struct VerdictOut
        {
            std::optional<bool> satisfies_plan; // absent when the run was incomplete
            uint32_t            exit_code = 0U;
        };

        // The plan's agreement, as its file states it: who supplies, who acquires,
        // and when they agreed -- the date read as a record's approval date is.
        // Empty strings where the plan records nothing, which the PDF hatches
        // rather than giving a line to sign.
        struct AgreementOut
        {
            std::string supplier;
            std::string acquirer;
            std::string date; // dd-mm-yyyy when it reads as a date
            std::string date_state;
            std::string date_as_written;
        };

        struct EvidenceDocument
        {
            std::string               schema = "envy-ast-evidence/1";
            std::string               document_id;
            bool                      complete = true;
            VerdictOut                verdict;
            std::string               plan;
            std::vector<std::string>  plan_chain;
            AgreementOut              agreement;
            std::string               project_name;
            std::string               revision;
            ToolOut                   tool;
            ScopeOut                  scope;
            std::vector<std::string>  invocation;
            std::vector<DigestOut>    digests;
            std::vector<StandardOut>  standards;
            RecordStatementOut        records_statement;
            std::vector<MoveEntryOut> recategorizations;
            std::vector<RecordOut>    records;
            std::vector<FindingOut>   mandatory_findings;
            std::vector<FindingOut>   traced_findings;
        };
    } // namespace evidence_out

    namespace
    {
        /*
         *   How the evidence JSON is written: indented, and with every control
         *   character escaped. Glaze escapes only the five that have a short form
         *   and writes U+0001 to U+001F otherwise as raw bytes, which is not JSON:
         *   a --project-name= or a --revision= holding one, or a source line or a
         *   plan's rationale holding one, made a file no reader would parse, while
         *   the run exited as if it had been written.
         */
        struct EvidenceJsonOpts : glz::opts
        {
            bool escape_control_characters = true;
        };

        constexpr EvidenceJsonOpts evidence_json_opts{ glz::opts{ .prettify = true } };

        constexpr std::size_t row_mandatory  = 0U;
        constexpr std::size_t row_required   = 1U;
        constexpr std::size_t row_advisory   = 2U;
        constexpr std::size_t row_disapplied = 3U;

        constexpr std::size_t no_position = static_cast<std::size_t>(-1);

        const char* origin_word(RecordOrigin origin)
        {
            switch (origin)
            {
            case RecordOrigin::Inherited:
                return "inherited";
            case RecordOrigin::DeviationsFile:
                return "deviations";
            case RecordOrigin::Plan:
            default:
                return "plan";
            }
        }

        std::string record_token(RecordOrigin origin, std::size_t index)
        {
            return std::string(origin_word(origin)) + "/" + std::to_string(index);
        }

        // Which row of Statement 3 a category stands in. Anything a catalog entry
        // failed to categorise reads as Required, as the compliance summary reads it.
        std::size_t category_row(const std::string& category)
        {
            if (category == "Mandatory")
            {
                return row_mandatory;
            }

            if (category == "Advisory")
            {
                return row_advisory;
            }

            if (category == "Disapplied")
            {
                return row_disapplied;
            }

            return row_required;
        }

        const char* row_name(std::size_t row)
        {
            static const char* const names[StatusMatrix::rows] = { "Mandatory", "Required",
                                                                   "Advisory", "Disapplied" };

            return names[row];
        }

        const char* column_name(std::size_t column)
        {
            static const char* const names[StatusMatrix::columns] = {
                "compliant", "deviations", "violations", "disapplied", "not_checked"
            };

            return names[column];
        }

        std::size_t level_column(GuidelineLevel level)
        {
            return static_cast<std::size_t>(level);
        }

        // Add @p count to the column of Statement 1 a category stands in. Disapplied
        // is no column: such a finding is counted nowhere in the statement.
        void add_to(CategoryCounts& counts, const std::string& category, int64_t count)
        {
            const std::size_t row = category_row(category);

            if (row == row_mandatory)
            {
                counts.mandatory += count;
            }
            else if (row == row_advisory)
            {
                counts.advisory += count;
            }
            else if (row == row_required)
            {
                counts.required += count;
            }
        }

        const char* method_word(Method method)
        {
            switch (method)
            {
            case Method::Full:
                return "full";
            case Method::DecidablePart:
                return "decidable-part";
            case Method::NotStated:
                return "not-stated";
            case Method::NotChecked:
            default:
                return "not-checked";
            }
        }

        const char* reason_class_word(NotCheckedClass reason_class)
        {
            switch (reason_class)
            {
            case NotCheckedClass::Declined:
                return "declined";
            case NotCheckedClass::Unreachable:
                return "unreachable";
            case NotCheckedClass::NeedsCapability:
            default:
                return "needs-capability";
            }
        }

        // Why a guideline withheld only in part is Not checked, and what the part the
        // run did check found: on a single unit (single, partly_answered_program_rules),
        // on a run holding a unit the compiler could not build whole (recovered,
        // recovered_tree_rules), on a run holding a unit it did not analyse (unanalysed,
        // not_analysed_rules), or any of them together. Each names the part checked; any
        // may be empty, not all three. The second and the third are said of the RUN, not
        // the unit: Rule 2.8 stands down for an object of external linkage in every unit
        // of such a run, any of them able to name it. The first two are said as they
        // were before the third existed, so that a document of a run every unit of which
        // was analysed is byte for byte what it was.
        std::string withheld_in_part_reason(const std::string& single,
                                            const std::string& recovered, uint32_t findings)
        {
            std::string reason = "withheld in part: ";

            if (!single.empty())
            {
                reason += "on a single unit only " + single + " is checked";
            }

            if (!recovered.empty())
            {
                reason += single.empty() ? "on a run holding a unit the compiler could not "
                                           "build whole only "
                                         : ", and on a run holding a unit the compiler "
                                           "could not build whole only ";
                reason += recovered + " is checked";
            }

            reason += ", with " + std::to_string(findings) +
                      ((findings == 1U) ? " finding" : " findings") + "; ";

            if (!single.empty())
            {
                reason += "the rest answers from the absence of a reference, which one unit "
                          "cannot show";
            }

            if (!recovered.empty())
            {
                reason += single.empty() ? "elsewhere what the tree lacks may be what the "
                                           "compiler dropped"
                                         : ", or from a tree the compiler may have dropped "
                                           "part of";
            }

            return reason;
        }

        std::string withheld_in_part_reason(const std::string& single,
                                            const std::string& recovered,
                                            const std::string& unanalysed, uint32_t findings)
        {
            if (single.empty() && recovered.empty())
            {
                return "withheld in part: on a run holding a unit not analysed only " +
                       unanalysed + " is checked, with " + std::to_string(findings) +
                       ((findings == 1U) ? " finding" : " findings") +
                       "; elsewhere the reference may be in a unit the run did not analyse";
            }

            std::string reason = withheld_in_part_reason(single, recovered, findings);

            if (!unanalysed.empty())
            {
                reason += "; and on a run holding a unit not analysed only " + unanalysed +
                          " is checked, since a reference to the rest may be in that unit";
            }

            return reason;
        }

        const char* status_word(RecordStatus status)
        {
            switch (status)
            {
            case RecordStatus::Matched:
                return "matched";
            case RecordStatus::Stale:
                return "stale";
            case RecordStatus::Unmatched:
            default:
                return "unmatched";
            }
        }

        const char* reason_word(UnmatchedReason reason)
        {
            switch (reason)
            {
            case UnmatchedReason::NoUnitOfLanguage:
                return "no-unit-of-language";
            case UnmatchedReason::NoFindingOfGuideline:
                return "no-finding-of-guideline";
            case UnmatchedReason::AnchorFileAbsent:
                return "anchor-file-absent";
            case UnmatchedReason::NotWhereItPoints:
                return "no-finding-where-it-points";
            case UnmatchedReason::None:
            default:
                return "";
            }
        }

        // Which standard a finding belongs to. By the catalog when it holds the
        // rule, and otherwise by the ID space, which is fixed: MISRA C is R001-R212,
        // MISRA C++ starts at R300.
        RuleLanguage finding_language(const Catalog& catalog, const std::string& rule_id)
        {
            const RuleInfo* rule = catalog.find(rule_id);

            if (rule != nullptr)
            {
                return language_of(*rule);
            }

            return (rule_id.size() == 4U) && (rule_id.compare(1U, 3U, "300") >= 0)
                       ? RuleLanguage::CPlusPlus
                       : RuleLanguage::C;
        }

        std::string forward_slashes(std::string text)
        {
            std::replace(text.begin(), text.end(), '\\', '/');

            return text;
        }

        bool has_wildcard(const std::string& text)
        {
            return (text.find('*') != std::string::npos) ||
                   (text.find('?') != std::string::npos);
        }

        // Absolute in either platform's spelling: a compiler flag's `/usr/include`
        // names a root on the machine it was written for, wherever the run is.
        bool written_absolutely(const std::string& path)
        {
            const fs::path written(path);

            return !path.empty() && (written.is_absolute() || written.has_root_name() ||
                                     written.has_root_directory());
        }

        // A relative path whose first step, once normalised, is `..`: it leaves
        // the directory it is relative to, which here is the project root.
        bool climbs_out(const std::string& path)
        {
            const fs::path normal = fs::path(path).lexically_normal();

            return !normal.empty() && (*normal.begin() == "..");
        }

        /*
         *   Every path the evidence names, named relative to the working
         *   directory.
         *
         *   The prefix test is made by the FILESYSTEM rather than by comparing
         *   spellings: a compilation database written by one tool says `C:\Users`
         *   where the working directory reads `c:\users`, and a lexical comparison
         *   would call every one of its files outside the project. So when the
         *   lexical answer is "outside", each parent of the path is asked whether
         *   it IS the root. A path that is really outside is named by its file name
         *   only, and said so on stderr by the caller.
         */
        class PathNamer
        {
        public:
            explicit PathNamer(std::vector<std::string>& outside_out) : outside(outside_out)
            {
                std::error_code ec;
                root = fs::current_path(ec).lexically_normal();
            }

        public:
            std::string name(const std::string& path)
            {
                if (path.empty())
                {
                    return std::string();
                }

                const std::map<std::string, std::string>::const_iterator found =
                    cache.find(path);

                if (found != cache.end())
                {
                    return found->second;
                }

                std::error_code ec;
                fs::path        absolute = fs::absolute(fs::path(path), ec).lexically_normal();
                std::string     named    = inside(absolute);

                if (named.empty())
                {
                    named = "outside the project root: " + absolute.filename().generic_string();
                    outside.push_back(path);
                }

                cache.emplace(path, named);

                return named;
            }

            /**
             * @brief A glob, named like a path up to its first wildcard and kept as
             *        written from there on, so that `C:/vendor/zz/*` outside the root
             *        reads `outside the project root: zz/*` rather than `*`, which
             *        would read as excluding everything.
             * @param pattern The glob as the run was given it.
             * @return The name the evidence prints.
             */
            std::string name_pattern(const std::string& pattern)
            {
                if (!has_wildcard(pattern))
                {
                    return name(pattern);
                }

                const fs::path written(pattern);
                fs::path       prefix;
                fs::path       tail;
                bool           wild = false;

                for (const fs::path& part : written)
                {
                    wild = wild || has_wildcard(part.string());

                    if (wild)
                    {
                        tail /= part;
                    }
                    else
                    {
                        prefix /= part;
                    }
                }

                const std::string rest = tail.generic_string();

                if (prefix.empty())
                {
                    return rest;
                }

                std::error_code   ec;
                const fs::path    absolute = fs::absolute(prefix, ec).lexically_normal();
                const std::string relative = inside(absolute);

                if (!relative.empty())
                {
                    return (relative == ".") ? rest : relative + "/" + rest;
                }

                outside.push_back(pattern);

                return "outside the project root: " + absolute.filename().generic_string() +
                       "/" + rest;
            }

        private:
            std::string inside(const fs::path& absolute)
            {
                const fs::path lexical = absolute.lexically_relative(root);

                if (!lexical.empty() && (*lexical.begin() != ".."))
                {
                    return lexical.generic_string();
                }

                std::error_code ec;
                fs::path        parent = absolute.parent_path();
                fs::path        above;

                while (!parent.empty())
                {
                    // Asked once per directory: the files of a project share a few
                    // hundred of them, and each question opens both directories.
                    const std::map<std::string, bool>::iterator known =
                        is_root.find(parent.string());

                    const bool same =
                        (known != is_root.end())
                            ? known->second
                            : is_root.emplace(parent.string(), fs::equivalent(parent, root, ec))
                                  .first->second;

                    if (same)
                    {
                        return absolute.lexically_relative(parent).generic_string();
                    }

                    above = parent.parent_path();

                    if (above == parent)
                    {
                        break;
                    }

                    parent = above;
                }

                return std::string();
            }

        private:
            fs::path                           root;
            std::map<std::string, std::string> cache;
            std::map<std::string, bool>        is_root; // directory -> it is the root
            std::vector<std::string>&          outside;
        };

        /*
         *   A path filter or a record's scope, which may be a glob. The evidence
         *   records a filter exactly as given, and names every path relative to
         *   the root; the two agree for a relative filter that stays
         *   inside the root, which is kept as written (with `/`). One written
         *   absolutely, or climbing out of the root with `..`, is named like any
         *   other path -- up to its first wildcard -- and one outside the root is
         *   warned about, because as written it would carry a home directory or
         *   read as naming something it does not.
         */
        std::string filter_name(const std::string& filter, PathNamer& names)
        {
            if (filter.empty())
            {
                return filter;
            }

            if (!written_absolutely(filter) && !climbs_out(filter))
            {
                return forward_slashes(filter);
            }

            return names.name_pattern(filter);
        }

        /*
         *   One compiler argument, as E.3 prints it: a path it carries is named
         *   relative to the root, whether the argument IS the path (`C:/sdk/inc`,
         *   the value of a separated `-isystem`) or carries one after `=`
         *   (`--sysroot=C:/sdk`, `-DCONFIG=C:/x/config.h`). Anything else is kept
         *   as written. A flag whose path is JOINED to it (`-IC:/inc`) is the
         *   caller's, since only the caller knows the flag.
         */
        std::string compiler_argument(const std::string& arg, PathNamer& names)
        {
            const std::size_t equals = arg.find('=');

            if (written_absolutely(arg))
            {
                return names.name(arg);
            }

            if ((equals != std::string::npos) && written_absolutely(arg.substr(equals + 1U)))
            {
                return arg.substr(0U, equals + 1U) + names.name(arg.substr(equals + 1U));
            }

            return arg;
        }

        /*
         *   The arguments after `--`, which go to Clang as they are. A path in them
         *   is a path the evidence names, so it is named relative like every other:
         *   the include family with its path separate or joined, then anything
         *   written absolutely.
         */
        void compiler_tail(const std::vector<std::string>& args, std::size_t first,
                           PathNamer& names, std::vector<std::string>& out)
        {
            // Longest first, so that `-iwithprefixbefore` is not read as
            // `-iwithprefix` followed by a path.
            static const std::vector<std::string> joined = { "-iwithprefixbefore",
                                                             "-iwithprefix",
                                                             "-idirafter",
                                                             "-isysroot",
                                                             "-isystem",
                                                             "-imacros",
                                                             "-include",
                                                             "-iprefix",
                                                             "-iquote",
                                                             "-I",
                                                             "-F" };

            static const std::set<std::string> separated = {
                "-I",           "-F",           "-isystem",           "-iquote",
                "-idirafter",   "-include",     "-imacros",           "-isysroot",
                "-iprefix",     "-iwithprefix", "-iwithprefixbefore", "--sysroot",
                "-resource-dir"
            };

            std::size_t i     = 0U;
            bool        named = false;

            for (i = first; i < args.size(); ++i)
            {
                const std::string& arg = args[i];

                if ((separated.count(arg) != 0U) && ((i + 1U) < args.size()))
                {
                    out.push_back(arg);
                    out.push_back(names.name(args[++i]));
                    continue;
                }

                named = false;

                for (const std::string& flag : joined)
                {
                    if ((arg.size() > flag.size()) && (arg.compare(0U, flag.size(), flag) == 0))
                    {
                        out.push_back(flag + names.name(arg.substr(flag.size())));
                        named = true;
                        break;
                    }
                }

                if (!named)
                {
                    out.push_back(compiler_argument(arg, names));
                }
            }
        }

        /*
         *   E.3: the command as the document prints it. The executable is `envy-ast`, a
         *   path-valued option is relative, and the options that do not change the
         *   output (--jobs, --incremental, --progress) or that say where and when the
         *   document is issued (--out, --report-date, --issue) are left out, so that
         *   two runs the evidence calls identical print one command.
         *
         *   The reader's own statements -- the project's name and the revision -- are
         *   text, never a path, and are kept exactly as given: read as a path, a name
         *   spelt `A: Brake controller` or a revision spelt `//depot/main@1234` was
         *   printed as "outside the project root" and warned about on stderr, so that
         *   E.3 contradicted the name page 1 prints.
         */
        std::vector<std::string> canonical_invocation(const std::vector<std::string>& args,
                                                      PathNamer&                      names)
        {
            static const std::set<std::string> dropped = { "--jobs",        "--incremental",
                                                           "--progress",    "--out",
                                                           "--report-date", "--issue" };

            static const std::set<std::string> texts = { "--project-name", "--revision" };

            static const std::set<std::string> paths = { "--compile-db", "--deviations",
                                                         "--include" };

            static const std::set<std::string> filters = { "--exclude", "--no-report" };

            std::vector<std::string> out = { "envy-ast", "analyse" };

            std::size_t i      = 0U;
            std::size_t equals = 0U;
            std::string key;
            std::string value;

            for (i = 0U; i < args.size(); ++i)
            {
                const std::string& arg = args[i];

                if (arg == "--")
                {
                    out.push_back(arg);
                    compiler_tail(args, i + 1U, names, out);
                    break;
                }

                if ((arg == "-I") && ((i + 1U) < args.size()))
                {
                    out.push_back(arg);
                    out.push_back(names.name(args[++i]));
                    continue;
                }

                if ((arg == "-D") && ((i + 1U) < args.size()))
                {
                    out.push_back(arg);
                    out.push_back(compiler_argument(args[++i], names));
                    continue;
                }

                if ((arg.size() > 2U) && (arg.compare(0U, 2U, "-I") == 0))
                {
                    out.push_back("-I" + names.name(arg.substr(2U)));
                    continue;
                }

                if (arg.empty() || (arg.front() != '-'))
                {
                    out.push_back(names.name(arg));
                    continue;
                }

                equals = arg.find('=');
                key    = arg.substr(0U, equals);
                value = (equals == std::string::npos) ? std::string() : arg.substr(equals + 1U);

                if (dropped.count(key) != 0U)
                {
                    continue;
                }

                if (texts.count(key) != 0U)
                {
                    out.push_back(arg);
                }
                else if ((equals != std::string::npos) && (paths.count(key) != 0U))
                {
                    out.push_back(key + "=" + names.name(value));
                }
                else if ((equals != std::string::npos) && (filters.count(key) != 0U))
                {
                    out.push_back(key + "=" + filter_name(value, names));
                }
                else if ((equals != std::string::npos) && (key == "--profile") &&
                         ((value.find('/') != std::string::npos) ||
                          (value.find('\\') != std::string::npos) ||
                          ((value.size() > 5U) &&
                           (value.compare(value.size() - 5U, 5U, ".json") == 0))))
                {
                    out.push_back(key + "=" + names.name(value));
                }
                else
                {
                    out.push_back(compiler_argument(arg, names));
                }
            }

            return out;
        }

        /*
         *   Text for the JSON, which must be UTF-8 to be JSON at all. A byte that is
         *   not part of a well-formed sequence is written as the four characters
         *   `\xNN`; the caller keeps the exact bytes beside it where the text is a
         *   source line, which is where Windows-1251 turns up.
         */
        std::string utf8_text(const std::string& text)
        {
            static const char digits[] = "0123456789ABCDEF";

            if (is_valid_utf8(text))
            {
                return text;
            }

            std::string out;
            std::size_t i      = 0U;
            std::size_t length = 0U;
            uint8_t     lead   = 0U;

            while (i < text.size())
            {
                lead = static_cast<uint8_t>(text[i]);

                if (lead < 0x80U)
                {
                    length = 1U;
                }
                else if ((lead & 0xE0U) == 0xC0U)
                {
                    length = 2U;
                }
                else if ((lead & 0xF0U) == 0xE0U)
                {
                    length = 3U;
                }
                else if ((lead & 0xF8U) == 0xF0U)
                {
                    length = 4U;
                }
                else
                {
                    length = 0U;
                }

                if ((length > 0U) && ((i + length) <= text.size()) &&
                    is_valid_utf8(std::string_view(text).substr(i, length)))
                {
                    out.append(text, i, length);
                    i += length;
                    continue;
                }

                out += "\\x";
                out += digits[(lead >> 4U) & 0x0FU];
                out += digits[lead & 0x0FU];
                ++i;
            }

            return out;
        }

        // The exact bytes of a text that is not UTF-8, as hexadecimal; nothing for
        // one that is.
        std::optional<std::string> text_bytes(const std::string& text)
        {
            static const char digits[] = "0123456789abcdef";

            if (is_valid_utf8(text))
            {
                return std::nullopt;
            }

            std::string hex;
            hex.reserve(text.size() * 2U);

            for (const char c : text)
            {
                hex += digits[(static_cast<uint8_t>(c) >> 4U) & 0x0FU];
                hex += digits[static_cast<uint8_t>(c) & 0x0FU];
            }

            return hex;
        }

        // One rule's findings, as the plan and the records left them.
        struct Tally
        {
            uint32_t              findings = 0U;
            uint32_t              excused  = 0U;
            uint32_t              proposed = 0U;
            std::set<std::size_t> records; // positions in the merged plan
        };

        bool is_excused(const Violation& violation)
        {
            return (violation.deviation == "approved") && (violation.category != "Mandatory");
        }

        std::string counts_text(const CategoryCounts& counts)
        {
            return std::to_string(counts.mandatory) + "/" + std::to_string(counts.required) +
                   "/" + std::to_string(counts.advisory);
        }

        bool fail(std::string& problem, const std::string& what)
        {
            problem = what;

            return false;
        }

        evidence_out::CountsOut counts_out(const CategoryCounts& counts)
        {
            evidence_out::CountsOut out;
            out.mandatory = counts.mandatory;
            out.required  = counts.required;
            out.advisory  = counts.advisory;
            out.total     = counts.total();

            return out;
        }

        evidence_out::FindingOut finding_out(const TracedFinding& finding)
        {
            evidence_out::FindingOut out;
            out.rule_id             = finding.rule_id;
            out.guideline           = finding.guideline;
            out.file                = utf8_text(finding.file);
            out.line                = finding.line;
            out.column              = finding.column;
            out.text                = utf8_text(finding.text);
            out.text_bytes          = text_bytes(finding.text);
            out.in_macro_definition = finding.in_macro_definition;

            if (!finding.record.empty())
            {
                out.record = finding.record;
                out.state  = finding.state;
            }

            return out;
        }
    } // namespace

    int64_t CategoryCounts::total() const
    {
        return mandatory + required + advisory;
    }

    bool StatusMatrix::permitted(std::size_t row, std::size_t column)
    {
        // MISRA Compliance's reading of a guideline compliance summary: Mandatory
        // admits only Compliant, Required also Deviations, Advisory also
        // Violations, and a Disapplied guideline only Disapplied.
        static const bool table[rows][columns] = {
            { true, false, false, false, false }, // Mandatory
            { true, true, false, false, false },  // Required
            { true, true, true, false, false },   // Advisory
            { false, false, false, true, false }  // Disapplied
        };

        return (row < rows) && (column < columns) && table[row][column];
    }

    std::size_t ExceptionGroups::size() const
    {
        return unchecked_mandatory_required.size() + mandatory_violations.size() +
               required_violations.size() + advisory_violations.size() + deviations.size() +
               disapplied.size() + unchecked_advisory.size();
    }

    uint32_t RecordRow::total() const
    {
        return approved + proposed;
    }

    bool record_in_force(const RecordEvidence& record)
    {
        return record.approved && (record.status == RecordStatus::Matched) &&
               (record.excused > 0U);
    }

    bool is_shipped_document(const std::string& document)
    {
        return document.rfind("shipped:", 0U) == 0U;
    }

    bool is_cpp_rule_id(const std::string& rule_id)
    {
        uint32_t    number = 0U;
        std::size_t i      = 0U;

        for (i = 1U; i < rule_id.size(); ++i)
        {
            if ((rule_id[i] < '0') || (rule_id[i] > '9'))
            {
                return false;
            }

            number = (number * 10U) + static_cast<uint32_t>(rule_id[i] - '0');
        }

        return number >= 300U;
    }

    std::tuple<int32_t, std::vector<uint32_t>> guideline_sort_key(const std::string& guideline)
    {
        std::vector<uint32_t> numbers;
        uint32_t              value  = 0U;
        bool                  inside = false;

        for (const char c : guideline)
        {
            if ((c >= '0') && (c <= '9'))
            {
                value  = (value * 10U) + static_cast<uint32_t>(c - '0');
                inside = true;
            }
            else if (inside)
            {
                numbers.push_back(value);
                value  = 0U;
                inside = false;
            }
        }

        if (inside)
        {
            numbers.push_back(value);
        }

        return { (guideline.rfind("Dir", 0U) == 0U) ? 0 : 1, numbers };
    }

    std::vector<std::size_t> register_order(const std::vector<RecordEvidence>& records)
    {
        using Key = std::tuple<int32_t, int32_t, std::tuple<int32_t, std::vector<uint32_t>>,
                               int32_t, std::size_t, std::size_t>;

        std::vector<Key>         order;
        std::vector<std::size_t> out;
        int32_t                  group = 0;
        std::size_t              i     = 0U;

        for (i = 0U; i < records.size(); ++i)
        {
            if (records[i].status == RecordStatus::Unmatched)
            {
                group = is_shipped_document(records[i].document) ? 4 : 3;
            }
            else if (records[i].status == RecordStatus::Stale)
            {
                group = 2;
            }
            else
            {
                group = record_in_force(records[i]) ? 0 : 1;
            }

            order.emplace_back(group, is_cpp_rule_id(records[i].rule_id) ? 1 : 0,
                               guideline_sort_key(records[i].guideline),
                               static_cast<int32_t>(records[i].origin),
                               records[i].index_in_origin, i);
        }

        std::sort(order.begin(), order.end());

        for (const Key& key : order)
        {
            out.push_back(std::get<5>(key));
        }

        return out;
    }

    const char* level_word(GuidelineLevel level)
    {
        switch (level)
        {
        case GuidelineLevel::Compliant:
            return "Compliant";
        case GuidelineLevel::Deviations:
            return "Deviations";
        case GuidelineLevel::Violations:
            return "Violations";
        case GuidelineLevel::Disapplied:
            return "Disapplied";
        case GuidelineLevel::NotChecked:
        default:
            return "";
        }
    }

    EvidenceInputs::EvidenceInputs(const Catalog& catalog_in, const Profile& profile_in,
                                   const DeviationOutcome&  outcome_in,
                                   const Violations&        violations_in,
                                   const AnalysisResult&    result_in,
                                   const ComplianceSummary& summary_in)
        : catalog(catalog_in), profile(profile_in), outcome(outcome_in),
          violations(violations_in), result(result_in), summary(summary_in)
    {
    }

    bool collect_input_files(const std::string& compile_db, const std::string& config_path,
                             const Profile& profile, std::vector<InputFile>& out,
                             std::string& problem)
    {
        out.clear();

        InputFile       file;
        std::error_code ec;

        const auto add = [&out, &file, &problem](const std::string& role,
                                                 const std::string& path,
                                                 const std::string& shipped) -> bool
        {
            file              = InputFile();
            file.role         = role;
            file.path         = path;
            file.shipped_name = shipped;

            if (!sha256_hex_of_file(path, file.sha256))
            {
                problem = "could not read '" + path + "' to take its digest";

                return false;
            }

            out.push_back(file);

            return true;
        };

        if (!compile_db.empty() && !add("compilation-database", compile_db, std::string()))
        {
            return false;
        }

        if (!config_path.empty() && fs::exists(fs::path(config_path), ec) &&
            !add("configuration", config_path, std::string()))
        {
            return false;
        }

        // The chain, base first: a plan that extends a shipped one rests on both.
        if (!profile.extends.empty() && !profile.base_path.empty() &&
            !add("plan", profile.base_path, profile.extends))
        {
            return false;
        }

        if (!profile.path.empty() &&
            !add("plan", profile.path,
                 profile.extends.empty() ? profile.shipped_name : std::string()))
        {
            return false;
        }

        if (!profile.deviations_path.empty() &&
            !add("deviations", profile.deviations_path, std::string()))
        {
            return false;
        }

        return true;
    }

    SarifProvenance sarif_provenance(const std::vector<InputFile>& files,
                                     const Profile&                profile)
    {
        SarifProvenance    provenance;
        SarifInputArtifact artifact;
        SarifRecordSource  source;
        std::error_code    ec;
        std::size_t        index  = 0U;
        RecordOrigin       origin = RecordOrigin::Plan;

        for (const InputFile& file : files)
        {
            artifact        = SarifInputArtifact();
            artifact.role   = file.role;
            artifact.sha256 = file.sha256;

            if (!file.shipped_name.empty())
            {
                artifact.uri         = fs::path(file.path).filename().generic_string();
                artifact.uri_base_id = "ENVY_AST_PROFILES";
            }
            else
            {
                artifact.uri =
                    fs::absolute(fs::path(file.path), ec).lexically_normal().generic_string();
            }

            provenance.artifacts.push_back(std::move(artifact));
        }

        for (index = 0U; index < profile.deviations.size(); ++index)
        {
            origin        = origin_of(profile, index);
            source        = SarifRecordSource();
            source.source = origin_word(origin);
            source.index  = static_cast<uint32_t>(index_within_origin(profile, index));

            if (origin == RecordOrigin::Inherited)
            {
                source.plan = profile.extends;
            }

            provenance.records.push_back(std::move(source));
        }

        return provenance;
    }

    bool build_evidence(const EvidenceInputs& inputs, ComplianceEvidence& out,
                        std::string& problem)
    {
        out = ComplianceEvidence();
        problem.clear();

        PathNamer   names(out.outside_root);
        SourceLines sources;

        const Catalog&    catalog    = inputs.catalog;
        const Profile&    profile    = inputs.profile;
        const Violations& violations = inputs.violations;

        std::error_code ec;
        std::size_t     position = 0U;
        std::size_t     index    = 0U;
        std::string     word;

        // ---- the run ------------------------------------------------------------
        out.complete =
            (inputs.scope.parse_failures == 0U) && inputs.scope.faulted_units.empty();
        out.satisfies_plan = inputs.summary.is_compliant();

        if (!out.complete)
        {
            out.exit_code = 3U;
        }
        else
        {
            out.exit_code = out.satisfies_plan ? 0U : 1U;
        }

        out.plan         = plan_label(profile);
        out.agreed       = profile.agreed;
        out.project_name = inputs.project_name;
        out.revision     = inputs.revision;

        // The agreement's date is read as a record's approval date is: printed
        // dd-mm-yyyy when it reads as one, and said to be unread when it does not.
        const DateRead agreed_on = parse_record_date(profile.agreed.date);

        switch (agreed_on.state)
        {
        case DateState::Valid:
            out.agreed_date_state = "valid";
            out.agreed_date       = format_dmy(agreed_on.date);
            break;
        case DateState::Unreadable:
            out.agreed_date_state = "unreadable";
            break;
        case DateState::Missing:
        default:
            out.agreed_date_state = "missing";
            break;
        }

        // ---- one tally per rule -------------------------------------------------
        std::map<std::string, Tally> tallies;

        for (position = 0U; position < violations.size(); ++position)
        {
            const Violation& violation = violations[position];
            Tally&           tally     = tallies[violation.rule_id];

            ++tally.findings;

            if (is_excused(violation))
            {
                ++tally.excused;
            }
            else if (violation.deviation == "proposed")
            {
                ++tally.proposed;
            }

            if (violation.deviation_record >= 0)
            {
                tally.records.insert(static_cast<std::size_t>(violation.deviation_record));
            }
        }

        // ---- which standards were read -----------------------------------------
        std::vector<RuleLanguage> read;

        for (const RuleLanguage language : { RuleLanguage::C, RuleLanguage::CPlusPlus })
        {
            const uint32_t units =
                (language == RuleLanguage::C) ? inputs.scope.c_units : inputs.scope.cpp_units;

            if ((units > 0U) && std::any_of(catalog.rules().begin(), catalog.rules().end(),
                                            [language](const RuleInfo& rule)
                                            { return language_of(rule) == language; }))
            {
                read.push_back(language);
            }
        }

        const auto was_read = [&read](RuleLanguage language)
        { return std::find(read.begin(), read.end(), language) != read.end(); };

        const std::set<std::string> withheld(inputs.scope.withheld_rules.begin(),
                                             inputs.scope.withheld_rules.end());

        std::set<std::string> recovered;
        for (const PartlyAnsweredRule& part : inputs.scope.withheld_in_recovered)
        {
            recovered.insert(part.rule_id);
        }

        std::set<std::string> unanalysed;
        for (const PartlyAnsweredRule& part : inputs.scope.withheld_not_analysed)
        {
            unanalysed.insert(part.rule_id);
        }

        // ---- Schedule A: every re-categorization entry --------------------------
        const RuleInfo* rule = nullptr;
        MoveEntry       entry;

        for (index = 0U; index < profile.recategorize.size(); ++index)
        {
            const Recategorization& move = profile.recategorize[index];

            rule  = catalog.find_by_reference(move.guideline);
            entry = MoveEntry();

            if (index < profile.inherited_recategorizations)
            {
                entry.source       = "inherited";
                entry.index        = index;
                entry.shipped_plan = profile.extends;
                entry.document     = "shipped:" + profile.extends;
            }
            else
            {
                entry.source = "plan";
                entry.index  = index - profile.inherited_recategorizations;

                // Where the entry is written, as a record names it: a plan shipped
                // with envy-ast and named directly (--profile=embedded) by its name,
                // the project's own plan by its path.
                entry.document = (profile.extends.empty() && !profile.shipped_name.empty())
                                     ? "shipped:" + profile.shipped_name
                                     : names.name(profile.path);
            }

            entry.to        = move.to;
            entry.rationale = move.rationale;

            if (rule == nullptr)
            {
                return fail(problem, "the plan re-categorizes '" + move.guideline +
                                         "', which the catalog does not hold");
            }

            entry.rule_id       = rule->id;
            entry.guideline     = guideline_of(*rule);
            entry.from          = published_category(*rule);
            entry.standard_read = was_read(language_of(*rule));

            out.moves.push_back(std::move(entry));
        }

        // A later entry for the same guideline replaces an earlier one, which is how
        // a project overrides what it inherited; only the last one is in force.
        std::map<std::string, std::size_t> effective_entry;

        for (index = 0U; index < out.moves.size(); ++index)
        {
            effective_entry[out.moves[index].rule_id] = index;
        }

        for (index = 0U; index < out.moves.size(); ++index)
        {
            out.moves[index].effective = (effective_entry[out.moves[index].rule_id] == index);
        }

        // ---- per standard -------------------------------------------------------
        std::map<std::string, GuidelineLevel> level_of;
        std::size_t                           accounted = 0U;
        ComplianceSummary                     combined;

        for (const RuleLanguage language : read)
        {
            StandardEvidence standard;
            standard.language = language;
            standard.units =
                (language == RuleLanguage::C) ? inputs.scope.c_units : inputs.scope.cpp_units;
            standard.published    = published_scope(language).published;
            standard.uncatalogued = published_scope(language).uncatalogued;

            GuidelineStatus status;

            for (const RuleInfo& entry_rule : catalog.rules())
            {
                if (language_of(entry_rule) != language)
                {
                    continue;
                }

                if (standard.name.empty())
                {
                    const std::string guideline = guideline_of(entry_rule);

                    standard.name =
                        (entry_rule.standard_ref.size() > (guideline.size() + 1U))
                            ? entry_rule.standard_ref.substr(
                                  0U, entry_rule.standard_ref.size() - guideline.size() - 1U)
                            : entry_rule.standard_ref;
                }

                ++standard.catalogued;

                if (is_detected(entry_rule.id))
                {
                    ++standard.detected;
                }

                status                    = GuidelineStatus();
                status.rule_id            = entry_rule.id;
                status.guideline          = guideline_of(entry_rule);
                status.published_category = published_category(entry_rule);
                status.plan_category      = entry_rule.category;
                status.method             = method_of(entry_rule);
                status.analysis           = entry_rule.analysis;

                if (chapter_of(entry_rule, status.chapter))
                {
                    const char* label    = chapter_label(language, status.chapter);
                    status.chapter_label = (label != nullptr) ? label : "";
                }

                const std::map<std::string, Tally>::const_iterator tally =
                    tallies.find(entry_rule.id);

                if (tally != tallies.end())
                {
                    status.findings      = tally->second.findings;
                    status.excused       = tally->second.excused;
                    status.proposed_only = tally->second.proposed;

                    for (const std::size_t record : tally->second.records)
                    {
                        if (record < profile.deviations.size())
                        {
                            status.records.push_back(
                                record_token(origin_of(profile, record),
                                             index_within_origin(profile, record)));
                        }
                    }
                }

                status.uncovered = status.findings - status.excused - status.proposed_only;

                // What the standard's own categories would have reported: what the
                // plan reported, plus what the analyser counted for the plan and kept
                // out of the report. A guideline the standard itself withdrew counts
                // nothing either way.
                if (status.published_category != "Disapplied")
                {
                    const std::map<std::string, uint32_t>::const_iterator counted =
                        inputs.result.withheld_by_plan.find(entry_rule.id);

                    status.published_findings =
                        status.findings + ((counted != inputs.result.withheld_by_plan.end())
                                               ? counted->second
                                               : 0U);
                }

                if (!is_detected(entry_rule.id))
                {
                    status.not_checked = NotCheckedCause::Undetected;

                    const UndetectedReason* reason = not_checked_reason(entry_rule.id);

                    if (reason != nullptr)
                    {
                        status.reason_class = reason_class_word(reason->reason_class);
                        status.reason       = reason->reason;
                    }
                }
                else if ((withheld.count(entry_rule.id) != 0U) ||
                         (recovered.count(entry_rule.id) != 0U) ||
                         (unanalysed.count(entry_rule.id) != 0U))
                {
                    status.not_checked = NotCheckedCause::Withheld;

                    // Rule 2.8 on one unit: the half the tree answers was checked and
                    // its findings reported, so they are counted here and the reason
                    // says which half was checked and what it found. The guideline
                    // itself is still Not checked -- the other half was withheld, and a
                    // withheld guideline is given no level. The same for the rules a
                    // unit the compiler could not build whole withholds where it
                    // dropped something.
                    std::string single_part;
                    std::string recovered_part;

                    if (withheld.count(entry_rule.id) != 0U)
                    {
                        for (const PartlyAnsweredRule& part : inputs.scope.withheld_in_part)
                        {
                            if (part.rule_id == entry_rule.id)
                            {
                                single_part = part.answered;
                            }
                        }
                    }

                    for (const PartlyAnsweredRule& part : inputs.scope.withheld_in_recovered)
                    {
                        if (part.rule_id == entry_rule.id)
                        {
                            recovered_part = part.answered;
                        }
                    }

                    // And where a unit the run did not analyse may name what it asks
                    // about: with the part still checked, or with none -- Rule 8.7,
                    // every object and function of external linkage being one such a
                    // unit may refer to.
                    std::string unanalysed_part;

                    for (const PartlyAnsweredRule& part : inputs.scope.withheld_not_analysed)
                    {
                        if (part.rule_id == entry_rule.id)
                        {
                            unanalysed_part = part.answered;
                        }
                    }

                    const bool wholly_withheld =
                        (withheld.count(entry_rule.id) != 0U) && single_part.empty();
                    const bool wholly_unanalysed =
                        (unanalysed.count(entry_rule.id) != 0U) && unanalysed_part.empty();

                    if (wholly_unanalysed && !wholly_withheld)
                    {
                        status.reason = "withheld: this guideline answers from where an "
                                        "identifier is referenced, and a unit the run did not "
                                        "analyse may refer to any it asks about";
                    }
                    else if (!wholly_withheld)
                    {
                        status.withheld_in_part = true;
                        status.reason =
                            unanalysed_part.empty()
                                ? withheld_in_part_reason(single_part, recovered_part,
                                                          status.findings)
                                : withheld_in_part_reason(single_part, recovered_part,
                                                          unanalysed_part, status.findings);
                    }
                }
                else
                {
                    // Rule 2.5 without --unused-header-macros, and MISRA C++ Rules 6.4.3
                    // and 28.6.2 on a run holding C++: checked, and given a level, over
                    // part of what each covers. Said on the guideline itself as well as
                    // in the scope, so that nothing reading its status takes the level
                    // for a statement about the whole guideline.
                    for (const CheckedInPart& part : inputs.scope.checked_in_part)
                    {
                        if (part.rule_id == entry_rule.id)
                        {
                            status.checked_in_part = true;
                            status.reason          = part.checked + ", not " + part.not_checked;
                        }
                    }
                }

                // The first that applies decides. A proposal excuses nothing, so a
                // guideline whose every finding a proposal covers is at Violations,
                // never Compliant.
                if (status.plan_category == "Disapplied")
                {
                    status.level = GuidelineLevel::Disapplied;
                }
                else if (status.not_checked != NotCheckedCause::None)
                {
                    status.level = GuidelineLevel::NotChecked;
                }
                else if ((status.excused < status.findings) ||
                         ((status.plan_category == "Mandatory") && (status.findings > 0U)))
                {
                    status.level = GuidelineLevel::Violations;
                }
                else if (status.excused > 0U)
                {
                    status.level = GuidelineLevel::Deviations;
                }
                else
                {
                    status.level = GuidelineLevel::Compliant;
                }

                level_of[status.rule_id] = status.level;

                switch (status.method)
                {
                case Method::Full:
                    ++standard.methods.full;
                    break;
                case Method::DecidablePart:
                    ++standard.methods.decidable_part;
                    break;
                case Method::NotStated:
                    ++standard.methods.not_stated;
                    break;
                case Method::NotChecked:
                default:
                    ++standard.methods.not_checked;
                    break;
                }

                // What this run left out of the three counts above, counted apart.
                if (status.not_checked == NotCheckedCause::Withheld)
                {
                    ++standard.methods.withheld;
                }

                if (status.checked_in_part)
                {
                    ++standard.methods.in_part;
                }

                const std::size_t row    = category_row(status.plan_category);
                const std::size_t column = level_column(status.level);

                ++standard.matrix.cells[row][column];

                switch (status.level)
                {
                case GuidelineLevel::NotChecked:
                    if (row == row_advisory)
                    {
                        standard.exceptions.unchecked_advisory.push_back(status.rule_id);
                    }
                    else
                    {
                        standard.exceptions.unchecked_mandatory_required.push_back(
                            status.rule_id);
                    }
                    break;
                case GuidelineLevel::Violations:
                    if (row == row_mandatory)
                    {
                        standard.exceptions.mandatory_violations.push_back(status.rule_id);
                    }
                    else if (row == row_advisory)
                    {
                        standard.exceptions.advisory_violations.push_back(status.rule_id);
                    }
                    else
                    {
                        standard.exceptions.required_violations.push_back(status.rule_id);
                    }
                    break;
                case GuidelineLevel::Deviations:
                    standard.exceptions.deviations.push_back(status.rule_id);
                    break;
                case GuidelineLevel::Disapplied:
                    standard.exceptions.disapplied.push_back(status.rule_id);
                    break;
                case GuidelineLevel::Compliant:
                default:
                    ++standard.compliant;
                    break;
                }

                // The published column this guideline stood in, in Statement 1.
                add_to(standard.statement.published, status.published_category,
                       static_cast<int64_t>(status.published_findings));

                standard.guidelines.push_back(std::move(status));
            }

            // Statement 1's move lines: one per guideline the plan moved that changed
            // a count in this run.
            MoveLine line;

            for (const GuidelineStatus& guideline : standard.guidelines)
            {
                if ((guideline.published_category == guideline.plan_category) ||
                    ((guideline.published_findings == 0U) && (guideline.findings == 0U)))
                {
                    continue;
                }

                const std::map<std::string, std::size_t>::const_iterator decided =
                    effective_entry.find(guideline.rule_id);

                if (decided == effective_entry.end())
                {
                    return fail(problem, guideline.guideline +
                                             " moved category with no plan entry naming it");
                }

                line           = MoveLine();
                line.rule_id   = guideline.rule_id;
                line.guideline = guideline.guideline;
                line.from      = guideline.published_category;
                line.to        = guideline.plan_category;
                line.entry     = decided->second;

                add_to(line.change, line.from,
                       -static_cast<int64_t>(guideline.published_findings));
                add_to(line.change, line.to, static_cast<int64_t>(guideline.findings));

                standard.statement.moves.push_back(line);
            }

            // In the order the plan states them, so a move line and its Schedule A
            // entry read in the same sequence.
            std::stable_sort(standard.statement.moves.begin(), standard.statement.moves.end(),
                             [](const MoveLine& lhs, const MoveLine& rhs)
                             { return lhs.entry < rhs.entry; });

            // The findings under the plan, read off the findings themselves rather
            // than off the guideline rows, so that the identities below compare two
            // derivations and not one derivation with itself.
            Violations subset;

            for (const Violation& violation : violations)
            {
                if (finding_language(catalog, violation.rule_id) != language)
                {
                    continue;
                }

                add_to(standard.statement.plan, violation.category, 1);

                // A finding in a category Statement 1 has no column for would drop out
                // of it silently; it reads as Required, as the summary reads it.
                if (violation.category == "Disapplied")
                {
                    standard.statement.plan.required += 1;
                }

                if (is_excused(violation))
                {
                    add_to(standard.statement.excused, violation.category, 1);
                }

                subset.push_back(violation);
            }

            accounted += subset.size();

            const ComplianceSummary own = summarize_compliance(subset);

            standard.statement.advisory          = own.advisory;
            standard.statement.failing_mandatory = own.mandatory;
            standard.statement.failing_required  = own.required;
            standard.statement.memo_proposed     = own.proposed;
            standard.statement.memo_mandatory    = own.mandatory;
            standard.satisfies                   = (own.mandatory + own.required) == 0U;

            combined.mandatory += own.mandatory;
            combined.required += own.required;
            combined.deviated += own.deviated;
            combined.advisory += own.advisory;
            combined.proposed += own.proposed;

            // ---- the identities of Statement 1 ---------------------
            const FindingsStatement& statement = standard.statement;
            CategoryCounts           reached   = statement.published;

            for (const MoveLine& move : statement.moves)
            {
                reached.mandatory += move.change.mandatory;
                reached.required += move.change.required;
                reached.advisory += move.change.advisory;
            }

            if ((reached.mandatory != statement.plan.mandatory) ||
                (reached.required != statement.plan.required) ||
                (reached.advisory != statement.plan.advisory))
            {
                return fail(problem, standard.name +
                                         ": the published findings and the plan's changes "
                                         "reach " +
                                         counts_text(reached) +
                                         " (M/R/A), but the plan reports " +
                                         counts_text(statement.plan));
            }

            if ((statement.plan.mandatory != static_cast<int64_t>(own.mandatory)) ||
                ((statement.plan.required - statement.excused.required) !=
                 static_cast<int64_t>(own.required)) ||
                ((statement.plan.advisory - statement.excused.advisory) !=
                 static_cast<int64_t>(own.advisory)) ||
                (statement.excused.total() != static_cast<int64_t>(own.deviated)) ||
                (statement.plan.total() != static_cast<int64_t>(own.mandatory + own.required +
                                                                own.deviated + own.advisory)))
            {
                return fail(problem, standard.name +
                                         ": the findings under the plan do not equal the "
                                         "compliance summary's Mandatory, Required, excused "
                                         "and Advisory buckets");
            }

            int64_t by_guideline = 0;

            for (const GuidelineStatus& guideline : standard.guidelines)
            {
                by_guideline += guideline.findings;

                // The honesty rule: a guideline this installation cannot see, or that
                // the run withheld, is never Compliant.
                if ((guideline.not_checked != NotCheckedCause::None) &&
                    (guideline.level != GuidelineLevel::NotChecked) &&
                    (guideline.level != GuidelineLevel::Disapplied))
                {
                    return fail(problem, guideline.guideline +
                                             " is not checked on this run and was given the "
                                             "level " +
                                             level_word(guideline.level));
                }

                // And it carries no finding, but for the part of one the run withheld
                // only in part: a finding counted against a guideline nothing checked
                // is a finding with no detector behind it, or one the withholding let
                // through.
                if ((guideline.level == GuidelineLevel::NotChecked) &&
                    (guideline.findings > 0U) && !guideline.withheld_in_part)
                {
                    return fail(problem, guideline.guideline +
                                             " is not checked on this run and carries " +
                                             std::to_string(guideline.findings) +
                                             " finding(s)");
                }
            }

            if (by_guideline != statement.plan.total())
            {
                return fail(problem, standard.name + ": the guidelines' findings sum to " +
                                         std::to_string(by_guideline) + ", the statement to " +
                                         std::to_string(statement.plan.total()));
            }

            // ---- E.5 ------------------------------------------------------------- The
            // four ways the installation checks a guideline make up the catalog, and
            // what this run left out of the first three -- withheld, or checked only in
            // part -- is counted apart and comes out of those three, so that E.5 cannot
            // call a guideline checked in full that the run did not ask whole.
            const MethodCounts& methods       = standard.methods;
            uint32_t            withheld_seen = 0U;
            uint32_t            in_part_seen  = 0U;

            for (const GuidelineStatus& guideline : standard.guidelines)
            {
                if (guideline.not_checked == NotCheckedCause::Withheld)
                {
                    ++withheld_seen;
                }

                if (!guideline.checked_in_part)
                {
                    continue;
                }

                if ((guideline.not_checked != NotCheckedCause::None) ||
                    (guideline.method == Method::NotChecked))
                {
                    return fail(problem, guideline.guideline +
                                             " is stated as checked in part, and the run "
                                             "does not check it");
                }

                ++in_part_seen;
            }

            if (((methods.full + methods.decidable_part + methods.not_stated +
                  methods.not_checked) != standard.catalogued) ||
                (methods.withheld != withheld_seen) || (methods.in_part != in_part_seen) ||
                ((methods.withheld + methods.in_part) >
                 (methods.full + methods.decidable_part + methods.not_stated)))
            {
                return fail(problem, standard.name +
                                         ": how the guidelines are checked does not add up "
                                         "to the catalog and to what the run left out");
            }

            // ---- Statement 3 -----------------------------------------------------
            uint32_t    matrix_total = 0U;
            std::size_t row          = 0U;
            std::size_t column       = 0U;
            uint32_t    count        = 0U;

            for (row = 0U; row < StatusMatrix::rows; ++row)
            {
                for (column = 0U; column < StatusMatrix::columns; ++column)
                {
                    count = standard.matrix.cells[row][column];
                    matrix_total += count;

                    if (count == 0U)
                    {
                        continue;
                    }

                    if (column == level_column(GuidelineLevel::NotChecked))
                    {
                        if ((row == row_mandatory) || (row == row_required))
                        {
                            standard.claim_blockers += count;
                        }

                        continue;
                    }

                    if (!StatusMatrix::permitted(row, column))
                    {
                        standard.illegal_counts += count;
                        standard.claim_blockers += count;
                    }
                }
            }

            if (matrix_total != standard.catalogued)
            {
                return fail(problem, standard.name + ": the guideline status sums to " +
                                         std::to_string(matrix_total) + ", not the " +
                                         std::to_string(standard.catalogued) + " catalogued");
            }

            if ((standard.exceptions.size() + standard.compliant) != standard.catalogued)
            {
                return fail(problem, standard.name +
                                         ": the exceptions and the Compliant guidelines do not "
                                         "make up the catalog");
            }

            uint32_t unchecked = 0U;

            for (row = 0U; row < StatusMatrix::rows; ++row)
            {
                unchecked +=
                    standard.matrix.cells[row][level_column(GuidelineLevel::NotChecked)];
            }

            standard.claimed = out.complete && standard.satisfies &&
                               (standard.illegal_counts == 0U) && (unchecked == 0U);

            out.standards.push_back(std::move(standard));
        }

        if (accounted != violations.size())
        {
            return fail(problem, std::to_string(violations.size() - accounted) +
                                     " finding(s) belong to a standard this run did not read");
        }

        if ((combined.mandatory != inputs.summary.mandatory) ||
            (combined.required != inputs.summary.required) ||
            (combined.deviated != inputs.summary.deviated) ||
            (combined.advisory != inputs.summary.advisory) ||
            (combined.proposed != inputs.summary.proposed))
        {
            return fail(problem,
                        "the standards' findings do not add up to the run's compliance "
                        "summary");
        }

        // ---- Schedule A's counts -----------------------------------------------
        for (MoveEntry& move : out.moves)
        {
            for (const StandardEvidence& standard : out.standards)
            {
                for (const GuidelineStatus& guideline : standard.guidelines)
                {
                    if (guideline.rule_id == move.rule_id)
                    {
                        move.published_findings = guideline.published_findings;
                        move.plan_findings      = guideline.findings;
                    }
                }
            }
        }

        // ---- Schedule C ---------------------------------------------------------
        std::vector<std::size_t> traced_at(violations.size(), no_position);
        TracedFinding            traced;

        for (position = 0U; position < violations.size(); ++position)
        {
            const Violation& violation = violations[position];

            if ((violation.deviation_record < 0) && (violation.category != "Mandatory"))
            {
                continue;
            }

            rule   = catalog.find(violation.rule_id);
            traced = TracedFinding();

            traced.rule_id   = violation.rule_id;
            traced.guideline = (rule != nullptr) ? guideline_of(*rule) : violation.standard_ref;
            traced.file      = names.name(violation.file);
            traced.line      = violation.line;
            traced.column    = violation.column;
            traced.text      = sources.line(violation.file, violation.line);
            traced.in_macro_definition =
                sources.in_macro_definition(violation.file, violation.line);

            if (violation.deviation_record >= 0)
            {
                index = static_cast<std::size_t>(violation.deviation_record);

                if (index >= profile.deviations.size())
                {
                    return fail(problem, "a finding names a record the plan does not hold");
                }

                traced.record = record_token(origin_of(profile, index),
                                             index_within_origin(profile, index));

                if (is_excused(violation))
                {
                    traced.state = "excused";
                }
                else if (violation.deviation == "proposed")
                {
                    traced.state = "proposed";
                }
                else
                {
                    traced.state = "not-excused";
                }
            }

            if (violation.category == "Mandatory")
            {
                out.mandatory.push_back(traced);
            }

            if (violation.deviation_record >= 0)
            {
                traced_at[position] = out.traced.size();
                out.traced.push_back(std::move(traced));
            }
        }

        // ---- Schedule B and Statement 2 -----------------------------------------
        if (inputs.outcome.records.size() != profile.deviations.size())
        {
            return fail(problem, "the run has an outcome for " +
                                     std::to_string(inputs.outcome.records.size()) +
                                     " record(s) and the plan holds " +
                                     std::to_string(profile.deviations.size()));
        }

        RecordStatement& statement = out.records_statement;
        RecordEvidence   record;
        DateRead         date;
        std::size_t      covered_total = 0U;

        for (index = 0U; index < profile.deviations.size(); ++index)
        {
            const Deviation&     deviation = profile.deviations[index];
            const RecordOutcome& outcome   = inputs.outcome.records[index];

            record                 = RecordEvidence();
            record.origin          = outcome.origin;
            record.index_in_origin = outcome.index_in_origin;
            record.token           = record_token(outcome.origin, outcome.index_in_origin);

            if (outcome.origin == RecordOrigin::Inherited)
            {
                record.shipped_plan = profile.extends;
                record.document     = "shipped:" + profile.extends;
            }
            else if (outcome.origin == RecordOrigin::DeviationsFile)
            {
                record.document = names.name(profile.deviations_path);
            }
            else if (profile.extends.empty() && !profile.shipped_name.empty())
            {
                record.document = "shipped:" + profile.shipped_name;
            }
            else
            {
                record.document = names.name(profile.path);
            }

            record.rule_id = outcome.rule_id;
            rule           = outcome.rule_id.empty() ? nullptr : catalog.find(outcome.rule_id);

            if (rule != nullptr)
            {
                record.guideline = guideline_of(*rule);
                record.category  = rule->category;
            }
            else
            {
                record.guideline = deviation.guideline;
            }

            if (!deviation.anchor.file.empty())
            {
                record.kind        = "anchored";
                record.anchor_file = filter_name(deviation.anchor.file, names);
                record.anchor_line = deviation.anchor.line;
            }
            else if (!deviation.scope.empty())
            {
                record.kind  = "scoped";
                record.scope = filter_name(deviation.scope, names);
            }
            else
            {
                record.kind = "whole-project";
            }

            record.approved                 = outcome.approved;
            record.approved_by              = deviation.approved.by;
            record.approval_date_as_written = deviation.approved.date;

            date = parse_record_date(deviation.approved.date);

            switch (date.state)
            {
            case DateState::Valid:
                record.approval_date_state = "valid";
                record.approval_date       = format_dmy(date.date);
                break;
            case DateState::Unreadable:
                record.approval_date_state = "unreadable";
                break;
            case DateState::Missing:
            default:
                record.approval_date_state = "missing";
                break;
            }

            record.rationale     = deviation.rationale;
            record.precautions   = deviation.precautions;
            record.matched       = outcome.matched;
            record.stale         = outcome.stale;
            record.recorded_text = outcome.recorded_text;
            record.current_text  = outcome.current_text;

            if (outcome.stale)
            {
                record.status = RecordStatus::Stale;
            }
            else if (outcome.matched)
            {
                record.status = RecordStatus::Matched;
            }
            else
            {
                record.status = RecordStatus::Unmatched;

                const std::map<std::string, Tally>::const_iterator tally =
                    tallies.find(outcome.rule_id);

                if ((rule != nullptr) && !was_read(language_of(*rule)))
                {
                    record.reason = UnmatchedReason::NoUnitOfLanguage;
                }
                else if ((rule == nullptr) || (tally == tallies.end()) ||
                         (tally->second.findings == 0U))
                {
                    record.reason = UnmatchedReason::NoFindingOfGuideline;
                }
                else if (!deviation.anchor.file.empty() &&
                         !fs::exists(fs::path(deviation.anchor.file), ec))
                {
                    record.reason = UnmatchedReason::AnchorFileAbsent;
                }
                else
                {
                    record.reason = UnmatchedReason::NotWhereItPoints;
                }
            }

            for (const uint32_t governed : outcome.governing)
            {
                if ((governed >= violations.size()) || (traced_at[governed] == no_position))
                {
                    return fail(problem, "record " + record.token +
                                             " governs a finding that carries no record");
                }

                record.findings.push_back(traced_at[governed]);

                if (is_excused(violations[governed]))
                {
                    ++record.excused;
                }
            }

            for (const uint32_t lost : outcome.overridden)
            {
                if ((lost < violations.size()) && (traced_at[lost] != no_position))
                {
                    record.overridden.push_back(traced_at[lost]);
                }
            }

            covered_total += record.findings.size();

            const std::map<std::string, Tally>::const_iterator tally =
                tallies.find(outcome.rule_id);

            record.guideline_findings = (tally != tallies.end()) ? tally->second.findings : 0U;

            const std::map<std::string, GuidelineLevel>::const_iterator level =
                level_of.find(outcome.rule_id);

            record.guideline_level =
                (level != level_of.end()) ? level->second : GuidelineLevel::NotChecked;

            // Statement 2.
            RecordRow& row = (record.status == RecordStatus::Matched) ? statement.matched
                             : (record.status == RecordStatus::Stale) ? statement.stale
                                                                      : statement.unmatched;

            if (record.approved)
            {
                ++row.approved;
                ++statement.total.approved;
            }
            else
            {
                ++row.proposed;
                ++statement.total.proposed;
            }

            switch (record.reason)
            {
            case UnmatchedReason::NoUnitOfLanguage:
                ++statement.unmatched_no_unit;
                break;
            case UnmatchedReason::NoFindingOfGuideline:
                ++statement.unmatched_no_finding;
                break;
            case UnmatchedReason::AnchorFileAbsent:
                ++statement.unmatched_anchor_absent;
                break;
            case UnmatchedReason::NotWhereItPoints:
                ++statement.unmatched_not_where_points;
                break;
            case UnmatchedReason::None:
            default:
                break;
            }

            word = origin_word(record.origin);

            const std::vector<RecordSourceCount>::iterator source = std::find_if(
                statement.by_source.begin(), statement.by_source.end(),
                [&word](const RecordSourceCount& counted) { return counted.source == word; });

            if (source == statement.by_source.end())
            {
                RecordSourceCount counted;
                counted.source   = word;
                counted.document = record.document;
                counted.total    = 1U;
                counted.approved = record.approved ? 1U : 0U;
                statement.by_source.push_back(std::move(counted));
            }
            else
            {
                ++source->total;

                if (record.approved)
                {
                    ++source->approved;
                }
            }

            out.records.push_back(std::move(record));
        }

        statement.findings_with_record = static_cast<uint32_t>(out.traced.size());
        statement.excused              = inputs.summary.deviated;

        for (const TracedFinding& finding : out.traced)
        {
            if (finding.state != "excused")
            {
                ++statement.not_excused;
            }
        }

        // ---- the identities of Statement 2 ------------------------
        uint32_t by_source = 0U;

        for (const RecordSourceCount& counted : statement.by_source)
        {
            by_source += counted.total;
        }

        if (((statement.matched.total() + statement.stale.total() +
              statement.unmatched.total()) != statement.total.total()) ||
            (statement.total.total() != out.records.size()) ||
            (by_source != out.records.size()) ||
            ((statement.unmatched_no_unit + statement.unmatched_no_finding +
              statement.unmatched_anchor_absent + statement.unmatched_not_where_points) !=
             statement.unmatched.total()))
        {
            return fail(problem, "the record statement's rows and columns disagree");
        }

        if ((statement.excused + statement.not_excused) != statement.findings_with_record)
        {
            return fail(problem, std::to_string(statement.excused) + " excused and " +
                                     std::to_string(statement.not_excused) +
                                     " not excused do not make the " +
                                     std::to_string(statement.findings_with_record) +
                                     " findings that carry a record");
        }

        if (covered_total != out.traced.size())
        {
            return fail(problem, "the records govern " + std::to_string(covered_total) +
                                     " finding(s), and " + std::to_string(out.traced.size()) +
                                     " carry a record");
        }

        // ---- identification, scope, invocation, digests -------------------------
        if (!profile.extends.empty())
        {
            out.plan_chain.push_back("shipped:" + profile.extends);
        }

        if (!profile.path.empty())
        {
            out.plan_chain.push_back((profile.extends.empty() && !profile.shipped_name.empty())
                                         ? "shipped:" + profile.shipped_name
                                         : names.name(profile.path));
        }

        if (!profile.deviations_path.empty())
        {
            out.plan_chain.push_back(names.name(profile.deviations_path));
        }

        out.scope = inputs.scope;

        // A guideline withheld where the compiler could not build a unit whole is one of
        // a standard the run read, and is Not checked with the part it still answered
        // said of itself: the scope alone beside a level would be E.4 and E.5 disagreeing
        // with the guideline's own entry.
        const GuidelineStatus* recovered_status = nullptr;

        for (const PartlyAnsweredRule& part : out.scope.withheld_in_recovered)
        {
            recovered_status = nullptr;

            for (const StandardEvidence& standard : out.standards)
            {
                for (const GuidelineStatus& status : standard.guidelines)
                {
                    if (status.rule_id == part.rule_id)
                    {
                        recovered_status = &status;
                    }
                }
            }

            if (recovered_status == nullptr)
            {
                return fail(problem, part.rule_id +
                                         " is stated as withheld where the compiler could not "
                                         "build a unit whole, and no standard the run read "
                                         "holds it");
            }

            if ((recovered_status->not_checked != NotCheckedCause::Withheld) ||
                !recovered_status->withheld_in_part)
            {
                return fail(problem, recovered_status->guideline +
                                         " is stated as withheld where the compiler could not "
                                         "build a unit whole, and its own status says nothing "
                                         "of it");
            }
        }

        // And one withheld where a unit was not analysed, the same way -- in part where
        // the scope names a part it still answered, wholly where it names none.
        const GuidelineStatus* unanalysed_status = nullptr;

        for (const PartlyAnsweredRule& part : out.scope.withheld_not_analysed)
        {
            unanalysed_status = nullptr;

            for (const StandardEvidence& standard : out.standards)
            {
                for (const GuidelineStatus& status : standard.guidelines)
                {
                    if (status.rule_id == part.rule_id)
                    {
                        unanalysed_status = &status;
                    }
                }
            }

            if (unanalysed_status == nullptr)
            {
                return fail(problem, part.rule_id +
                                         " is stated as withheld where a unit was not "
                                         "analysed, and no standard the run read holds it");
            }

            // A part it answered nothing of is never "in part"; one it answered something
            // of is in part, or withheld whole for another cause -- the run's single unit.
            if ((unanalysed_status->not_checked != NotCheckedCause::Withheld) ||
                (part.answered.empty() && unanalysed_status->withheld_in_part))
            {
                return fail(problem, unanalysed_status->guideline +
                                         " is stated as withheld where a unit was not "
                                         "analysed, and its own status says otherwise");
            }
        }

        // A guideline checked in part is one the run checked: it names a guideline of a
        // standard the run read, which has a detector and which nothing withheld. A
        // statement about part of a guideline the run gave no level would be a scope the
        // document does not have.
        const GuidelineStatus* in_part = nullptr;

        for (const CheckedInPart& part : out.scope.checked_in_part)
        {
            in_part = nullptr;

            for (const StandardEvidence& standard : out.standards)
            {
                for (const GuidelineStatus& status : standard.guidelines)
                {
                    if (status.rule_id == part.rule_id)
                    {
                        in_part = &status;
                    }
                }
            }

            if (in_part == nullptr)
            {
                return fail(problem, part.rule_id +
                                         " is stated as checked in part, and no standard the "
                                         "run read holds it");
            }

            if (in_part->not_checked != NotCheckedCause::None)
            {
                return fail(problem, in_part->guideline +
                                         " is stated as checked in part, and the run does not "
                                         "check it");
            }

            // And the guideline says so of itself, and E.5 counts it apart: the scope
            // alone beside a status that does not would be E.4 and E.5 disagreeing.
            if (!in_part->checked_in_part)
            {
                return fail(problem, in_part->guideline +
                                         " is stated as checked in part in the scope, and "
                                         "its own status says nothing of it");
            }
        }

        for (std::string& unit : out.scope.faulted_units)
        {
            unit = names.name(unit);
        }

        for (std::string& filter : out.scope.excludes)
        {
            filter = filter_name(filter, names);
        }

        for (std::string& filter : out.scope.no_report)
        {
            filter = filter_name(filter, names);
        }

        out.invocation = canonical_invocation(inputs.invocation, names);

        DigestRow digest;

        for (const InputFile& file : inputs.files)
        {
            digest        = DigestRow();
            digest.role   = file.role;
            digest.name   = file.shipped_name.empty() ? names.name(file.path)
                                                      : "shipped:" + file.shipped_name;
            digest.sha256 = file.sha256;
            out.digests.push_back(std::move(digest));
        }

        for (const StandardEvidence& standard : out.standards)
        {
            for (const CatalogSource& source : catalog.sources())
            {
                if (source.language == standard.language)
                {
                    digest        = DigestRow();
                    digest.role   = "catalog";
                    digest.name   = "shipped:" + source.file_name;
                    digest.sha256 = source.sha256;
                    out.digests.push_back(std::move(digest));
                }
            }
        }

        // ---- Schedule B's order, which gives every record the B.n it is cited by
        const std::vector<std::size_t> order = register_order(out.records);

        for (index = 0U; index < order.size(); ++index)
        {
            out.records[order[index]].position = index + 1U;
        }

        return true;
    }

    void finalize_evidence(ComplianceEvidence& evidence, const std::string& sarif_digest)
    {
        // Named by its file name, not by where --out put it: the evidence sits
        // beside it, and the ID should not change because a report was written to
        // another directory.
        DigestRow sarif;
        sarif.role   = "sarif";
        sarif.name   = "envy-ast.sarif";
        sarif.sha256 = sarif_digest;
        evidence.digests.push_back(std::move(sarif));

        std::string lines;

        for (const DigestRow& row : evidence.digests)
        {
            lines += row.role + "\t" + row.name + "\t" + row.sha256 + "\n";
        }

        const std::string hex = sha256_hex_of_text(lines);
        std::string       id  = "CE";
        std::size_t       i   = 0U;

        for (i = 0U; i < 12U; ++i)
        {
            if ((i % 4U) == 0U)
            {
                id += '-';
            }

            id += static_cast<char>(
                std::toupper(static_cast<unsigned char>(hex[i]))); // hex digits only
        }

        evidence.document_id = id;
    }

    std::string render_evidence_json(const ComplianceEvidence& evidence)
    {
        using namespace evidence_out;

        EvidenceDocument document;

        document.document_id = evidence.document_id;
        document.complete    = evidence.complete;

        if (evidence.complete)
        {
            document.verdict.satisfies_plan = evidence.satisfies_plan;
        }

        document.verdict.exit_code = evidence.exit_code;

        document.plan = utf8_text(evidence.plan);

        for (const std::string& name : evidence.plan_chain)
        {
            document.plan_chain.push_back(utf8_text(name));
        }

        document.agreement.supplier        = utf8_text(evidence.agreed.supplier);
        document.agreement.acquirer        = utf8_text(evidence.agreed.acquirer);
        document.agreement.date            = evidence.agreed_date;
        document.agreement.date_state      = evidence.agreed_date_state;
        document.agreement.date_as_written = utf8_text(evidence.agreed.date);

        // Both empty where the run was not told them, which the PDF hatches *not
        // stated*: the reader's own text, as it was given, and never a name guessed
        // from a directory.
        document.project_name = utf8_text(evidence.project_name);
        document.revision     = utf8_text(evidence.revision);

        document.tool.product = version::product();
        document.tool.version = version::tool();
        document.tool.clang   = version::clang();

        // Scope.
        document.scope.units.c        = evidence.scope.c_units;
        document.scope.units.cpp      = evidence.scope.cpp_units;
        document.scope.units.skipped  = evidence.scope.skipped_units;
        document.scope.parse_failures = evidence.scope.parse_failures;

        for (const std::string& unit : evidence.scope.faulted_units)
        {
            document.scope.faulted_units.push_back(utf8_text(unit));
        }

        for (const std::string& filter : evidence.scope.excludes)
        {
            document.scope.excluded.push_back(utf8_text(filter));
        }

        for (const std::string& filter : evidence.scope.no_report)
        {
            document.scope.not_reported.push_back(utf8_text(filter));
        }

        document.scope.single_unit    = evidence.scope.single_unit;
        document.scope.withheld_rules = evidence.scope.withheld_rules;

        if (!evidence.scope.withheld_in_part.empty())
        {
            std::vector<WithheldInPartOut> parts;

            for (const PartlyAnsweredRule& part : evidence.scope.withheld_in_part)
            {
                parts.push_back(WithheldInPartOut{ part.rule_id, part.answered });
            }

            document.scope.withheld_in_part = std::move(parts);
        }

        if (!evidence.scope.withheld_in_recovered.empty())
        {
            std::vector<WithheldInPartOut> parts;

            for (const PartlyAnsweredRule& part : evidence.scope.withheld_in_recovered)
            {
                parts.push_back(WithheldInPartOut{ part.rule_id, part.answered });
            }

            document.scope.withheld_in_recovered = std::move(parts);
        }

        if (!evidence.scope.withheld_not_analysed.empty())
        {
            std::vector<WithheldInPartOut> parts;

            for (const PartlyAnsweredRule& part : evidence.scope.withheld_not_analysed)
            {
                parts.push_back(WithheldInPartOut{ part.rule_id, part.answered });
            }

            document.scope.withheld_not_analysed = std::move(parts);
        }

        if (!evidence.scope.checked_in_part.empty())
        {
            std::vector<CheckedInPartOut> parts;

            for (const CheckedInPart& part : evidence.scope.checked_in_part)
            {
                parts.push_back(
                    CheckedInPartOut{ part.rule_id, part.checked, part.not_checked });
            }

            document.scope.checked_in_part = std::move(parts);
        }
        document.scope.boolean_type   = utf8_text(evidence.scope.boolean_type);
        document.scope.direct_sources = evidence.scope.direct_sources;

        for (const std::string& argument : evidence.invocation)
        {
            document.invocation.push_back(utf8_text(argument));
        }

        DigestOut digest;

        for (const DigestRow& row : evidence.digests)
        {
            digest.role   = row.role;
            digest.name   = utf8_text(row.name);
            digest.sha256 = row.sha256;
            document.digests.push_back(digest);
        }

        // Standards.
        std::size_t row    = 0U;
        std::size_t column = 0U;

        for (const StandardEvidence& standard : evidence.standards)
        {
            StandardOut out;
            out.standard   = standard.name;
            out.catalogued   = standard.catalogued;
            out.published    = standard.published;
            out.uncatalogued = standard.uncatalogued;
            out.detected   = standard.detected;
            out.units      = standard.units;
            out.status     = standard.claimed ? "Claimed" : "Observed";

            // An incomplete run has no verdict, for the run or for any standard in
            // it: a per-standard `true` beside an absent `satisfies_plan` would
            // give the consumer the verdict the run withholds.
            if (evidence.complete)
            {
                out.satisfies = standard.satisfies;
            }

            out.findings.published = counts_out(standard.statement.published);

            for (const MoveLine& move : standard.statement.moves)
            {
                MoveLineOut line;
                line.rule_id   = move.rule_id;
                line.guideline = move.guideline;
                line.from      = move.from;
                line.to        = move.to;
                line.change    = counts_out(move.change);
                line.entry     = static_cast<uint32_t>(move.entry);
                out.findings.moves.push_back(std::move(line));
            }

            out.findings.plan              = counts_out(standard.statement.plan);
            out.findings.excused           = counts_out(standard.statement.excused);
            out.findings.advisory          = standard.statement.advisory;
            out.findings.failing.mandatory = standard.statement.failing_mandatory;
            out.findings.failing.required  = standard.statement.failing_required;
            out.findings.failing.total =
                static_cast<int64_t>(standard.statement.failing_mandatory) +
                static_cast<int64_t>(standard.statement.failing_required);
            out.findings.proposed_memo  = standard.statement.memo_proposed;
            out.findings.mandatory_memo = standard.statement.memo_mandatory;

            for (row = 0U; row < StatusMatrix::rows; ++row)
            {
                MatrixRowOut line;
                line.category    = row_name(row);
                line.compliant   = standard.matrix.cells[row][0];
                line.deviations  = standard.matrix.cells[row][1];
                line.violations  = standard.matrix.cells[row][2];
                line.disapplied  = standard.matrix.cells[row][3];
                line.not_checked = standard.matrix.cells[row][4];
                line.total       = line.compliant + line.deviations + line.violations +
                                   line.disapplied + line.not_checked;

                for (column = 0U; column < StatusMatrix::columns; ++column)
                {
                    if (standard.matrix.cells[row][column] == 0U)
                    {
                        continue;
                    }

                    if ((column == 4U) ? ((row == row_mandatory) || (row == row_required))
                                       : !StatusMatrix::permitted(row, column))
                    {
                        line.blocking.push_back(column_name(column));
                    }
                }

                out.guideline_status.rows.push_back(std::move(line));
            }

            out.guideline_status.illegal_counts = standard.illegal_counts;
            out.guideline_status.claim_blockers = standard.claim_blockers;

            out.exceptions.unchecked_mandatory_or_required =
                standard.exceptions.unchecked_mandatory_required;
            out.exceptions.mandatory_with_violations = standard.exceptions.mandatory_violations;
            out.exceptions.required_with_violations  = standard.exceptions.required_violations;
            out.exceptions.advisory_with_violations  = standard.exceptions.advisory_violations;
            out.exceptions.deviations                = standard.exceptions.deviations;
            out.exceptions.disapplied                = standard.exceptions.disapplied;
            out.exceptions.unchecked_advisory        = standard.exceptions.unchecked_advisory;
            out.compliant                            = standard.compliant;

            out.methods.full           = standard.methods.full;
            out.methods.decidable_part = standard.methods.decidable_part;
            out.methods.not_stated     = standard.methods.not_stated;
            out.methods.not_checked    = standard.methods.not_checked;

            if (standard.methods.withheld > 0U)
            {
                out.methods.withheld = standard.methods.withheld;
            }

            if (standard.methods.in_part > 0U)
            {
                out.methods.in_part = standard.methods.in_part;
            }

            for (const GuidelineStatus& status : standard.guidelines)
            {
                GuidelineOut guideline;
                guideline.rule_id                 = status.rule_id;
                guideline.guideline               = status.guideline;
                guideline.chapter.directive_group = status.chapter.directive_group;
                guideline.chapter.number          = status.chapter.number;
                guideline.chapter.label           = status.chapter_label;
                guideline.published_category      = status.published_category;
                guideline.category                = status.plan_category;
                guideline.method                  = method_word(status.method);
                guideline.analysis                = status.analysis;

                if (status.level != GuidelineLevel::NotChecked)
                {
                    guideline.level = level_word(status.level);
                }

                if (status.not_checked != NotCheckedCause::None)
                {
                    NotCheckedOut not_checked;
                    not_checked.cause = (status.not_checked == NotCheckedCause::Undetected)
                                            ? "undetected"
                                            : "withheld";

                    if (!status.reason_class.empty())
                    {
                        not_checked.reason_class = status.reason_class;
                    }

                    if (!status.reason.empty())
                    {
                        not_checked.reason = status.reason;
                    }

                    guideline.not_checked = std::move(not_checked);
                }

                if (status.checked_in_part)
                {
                    guideline.checked_in_part = status.reason;
                }

                guideline.published_findings = status.published_findings;
                guideline.findings           = status.findings;
                guideline.excused            = status.excused;
                guideline.proposed_only      = status.proposed_only;
                guideline.uncovered          = status.uncovered;
                guideline.records            = status.records;

                out.guidelines.push_back(std::move(guideline));
            }

            document.standards.push_back(std::move(out));
        }

        // Statement 2.
        const RecordStatement& statement = evidence.records_statement;
        RecordStatementOut&    records   = document.records_statement;

        const auto row_out = [](const RecordRow& counted)
        {
            RecordRowOut line;
            line.approved = counted.approved;
            line.proposed = counted.proposed;
            line.total    = counted.total();

            return line;
        };

        records.matched   = row_out(statement.matched);
        records.stale     = row_out(statement.stale);
        records.unmatched = row_out(statement.unmatched);
        records.total     = row_out(statement.total);

        records.unmatched_reasons.no_unit_of_language     = statement.unmatched_no_unit;
        records.unmatched_reasons.no_finding_of_guideline = statement.unmatched_no_finding;
        records.unmatched_reasons.anchor_file_absent      = statement.unmatched_anchor_absent;
        records.unmatched_reasons.no_finding_where_it_points =
            statement.unmatched_not_where_points;

        for (const RecordSourceCount& counted : statement.by_source)
        {
            SourceCountOut source;
            source.source   = counted.source;
            source.document = utf8_text(counted.document);
            source.total    = counted.total;
            source.approved = counted.approved;
            records.by_source.push_back(std::move(source));
        }

        records.findings_with_record = statement.findings_with_record;
        records.excused              = statement.excused;
        records.not_excused          = statement.not_excused;

        // Schedule A.
        for (const MoveEntry& move : evidence.moves)
        {
            MoveEntryOut entry;
            entry.source = move.source;
            entry.index  = static_cast<uint32_t>(move.index);

            if (!move.shipped_plan.empty())
            {
                entry.plan = move.shipped_plan;
            }

            entry.document           = utf8_text(move.document);
            entry.rule_id            = move.rule_id;
            entry.guideline          = move.guideline;
            entry.from               = move.from;
            entry.to                 = move.to;
            entry.rationale          = utf8_text(move.rationale);
            entry.effective          = move.effective;
            entry.standard_read      = move.standard_read;
            entry.published_findings = move.published_findings;
            entry.plan_findings      = move.plan_findings;

            document.recategorizations.push_back(std::move(entry));
        }

        // Schedule B.
        for (const RecordEvidence& record : evidence.records)
        {
            RecordOut out;
            out.token    = record.token;
            out.position = "B." + std::to_string(record.position);
            out.source   = origin_word(record.origin);
            out.index    = static_cast<uint32_t>(record.index_in_origin);

            if (!record.shipped_plan.empty())
            {
                out.plan = record.shipped_plan;
            }

            out.document  = utf8_text(record.document);
            out.rule_id   = record.rule_id;
            out.guideline = utf8_text(record.guideline);
            out.category  = record.category;
            out.kind      = record.kind;

            if (record.kind == "scoped")
            {
                out.scope = utf8_text(record.scope);
            }

            if (record.kind == "anchored")
            {
                AnchorOut anchor;
                anchor.file       = utf8_text(record.anchor_file);
                anchor.line       = record.anchor_line;
                anchor.text       = utf8_text(record.recorded_text);
                anchor.text_bytes = text_bytes(record.recorded_text);
                out.anchor        = std::move(anchor);
            }

            out.approved                 = record.approved;
            out.approval.by              = utf8_text(record.approved_by);
            out.approval.date            = record.approval_date;
            out.approval.date_state      = record.approval_date_state;
            out.approval.date_as_written = utf8_text(record.approval_date_as_written);
            out.rationale                = utf8_text(record.rationale);
            out.precautions              = utf8_text(record.precautions);
            out.status                   = status_word(record.status);

            if (record.reason != UnmatchedReason::None)
            {
                out.unmatched_reason = reason_word(record.reason);
            }

            out.matched = record.matched;
            out.stale   = record.stale;

            if (record.stale)
            {
                out.current_text       = utf8_text(record.current_text);
                out.current_text_bytes = text_bytes(record.current_text);
            }

            for (const std::size_t finding : record.findings)
            {
                out.findings.push_back(static_cast<uint32_t>(finding));
            }

            for (const std::size_t finding : record.overridden)
            {
                out.overridden.push_back(static_cast<uint32_t>(finding));
            }

            out.excused            = record.excused;
            out.guideline_findings = record.guideline_findings;

            if (record.guideline_level != GuidelineLevel::NotChecked)
            {
                out.guideline_level = level_word(record.guideline_level);
            }

            document.records.push_back(std::move(out));
        }

        // Schedule C.
        for (const TracedFinding& finding : evidence.mandatory)
        {
            document.mandatory_findings.push_back(finding_out(finding));
        }

        for (const TracedFinding& finding : evidence.traced)
        {
            document.traced_findings.push_back(finding_out(finding));
        }

        std::string buffer;

        if (glz::write<evidence_json_opts>(document, buffer))
        {
            return std::string();
        }

        buffer += '\n';

        return buffer;
    }
} // namespace envy_ast
