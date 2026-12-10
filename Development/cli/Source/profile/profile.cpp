/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: profile.cpp
* Description: Reading, validating and applying a guideline re-categorization
*              plan.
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

#include "profile.hpp"

#include <install/install.hpp>

#include <cstddef>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <glaze/glaze.hpp>

#include <config/config.hpp>
#include <sourcetext/sourcetext.hpp>

namespace fs = std::filesystem;

// "$schema" is not a legal member name, and the key is worth keeping: it is what
// points an editor at the schema and what tells a reviewer the file is a plan
// rather than an arbitrary JSON blob. Naming the members explicitly also fixes the
// wire format against a future member rename, which matters more here than
// elsewhere because this file is committed by customers.
template <> struct glz::meta<envy_ast::Profile>
{
    using T = envy_ast::Profile;

    static constexpr auto value = object("$schema", &T::schema,            //
                                         "name", &T::name,                 //
                                         "extends", &T::extends,           //
                                         "standard", &T::standard,         //
                                         "agreed", &T::agreed,             //
                                         "recategorize", &T::recategorize, //
                                         "deviations", &T::deviations);
};

namespace envy_ast
{
    namespace
    {
        // The categories a plan may name, worst-case first so a message can list them
        // in the order the standard's own table does.
        const char* const category_names[] = { "Mandatory", "Required", "Advisory",
                                               "Disapplied" };

        bool is_known_category(const std::string& category)
        {
            for (const char* const name : category_names)
            {
                if (category == name)
                {
                    return true;
                }
            }

            return false;
        }

        std::string category_list()
        {
            std::string list;

            for (const char* const name : category_names)
            {
                if (!list.empty())
                {
                    list += ", ";
                }
                list += name;
            }

            return list;
        }

        /*
         *   Compliance 2020 §5.1's re-categorization table, written out rather than
         *   derived from an ordering, because the table is not an ordering: Advisory may
         *   be Disapplied, which is the one move that is not upward, and Mandatory may
         *   not move at all.
         *
         *   Disapplied is not a category the standard normally assigns, but MISRA C:2025
         *   ships Rule 15.5 that way — so a plan re-applying it is a legal, and upward,
         *   decision this table has to allow.
         */
        bool may_move(const std::string& from, const std::string& to)
        {
            if (from == "Mandatory")
            {
                return false; // no deviation, no re-categorization, nothing
            }

            if (from == "Required")
            {
                return (to == "Required") || (to == "Mandatory");
            }

            if (from == "Advisory")
            {
                return (to == "Advisory") || (to == "Required") || (to == "Mandatory") ||
                       (to == "Disapplied");
            }

            if (from == "Disapplied")
            {
                return true; // every move away from a withdrawn guideline is upward
            }

            return false;
        }

        // The directory the shipped profiles live in. Baked in at build time exactly
        // as rules.json is; finding it beside the executable is the same shipping
        // problem, solved once for both.
        std::string builtin_profile_directory()
        {
#ifdef ENVY_AST_PROFILES_DIR
            return shipped_path("profiles", ENVY_AST_PROFILES_DIR);
#else
            return shipped_path("profiles", std::string());
#endif
        }

        bool is_builtin_name(const std::string& name)
        {
            const std::vector<std::string> names = builtin_profile_names();

            return std::find(names.begin(), names.end(), name) != names.end();
        }

        // Which shipped profile a file is, whatever the path that named it: the
        // built-in name or a path straight into the installation's profiles
        // directory are the same document, and a report must name it the same way.
        // Asked of the filesystem rather than compared as text, since a name and a
        // path to the same file share no spelling to compare.
        std::string shipped_name_of(const std::string& path)
        {
            const std::string directory = builtin_profile_directory();
            std::error_code   ec;

            if (directory.empty())
            {
                return std::string();
            }

            for (const std::string& name : builtin_profile_names())
            {
                if (fs::equivalent(fs::path(path), fs::path(directory) / (name + ".json"), ec))
                {
                    return name;
                }
            }

            return std::string();
        }

        std::string read_whole_file(const std::string& path, bool& ok)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                ok = false;
                return std::string();
            }

            ok = true;
            return std::string((std::istreambuf_iterator<char>(stream)),
                               std::istreambuf_iterator<char>());
        }

        // How a plan refers to a guideline, for a message. The reference as written is
        // what the author will search their file for, so it leads; the resolved envy-ast
        // ID follows, because that is what the finding will carry.
        std::string describe(const std::string& reference, const RuleInfo* rule)
        {
            std::string text = "'" + reference + "'";

            if ((rule != nullptr) && (guideline_of(*rule) != reference))
            {
                text += " (" + guideline_of(*rule) + ", " + rule->id + ")";
            }
            else if (rule != nullptr)
            {
                text += " (" + rule->id + ")";
            }

            return text;
        }
    } // namespace

    bool ComplianceSummary::is_compliant() const
    {
        return (mandatory == 0U) && (required == 0U);
    }

    bool is_approved(const Deviation& deviation)
    {
        return !deviation.approved.by.empty();
    }

    std::string builtin_profile_directory_path()
    {
        return builtin_profile_directory();
    }

    std::vector<std::string> builtin_profile_names()
    {
        return { "strict", "embedded", "desktop" };
    }

    std::string resolve_profile_argument(const std::string& argument)
    {
        if (argument.empty())
        {
            return std::string();
        }

        // A path wins, so a project's own plan may be named whatever it likes and
        // stored wherever it likes. Anything else is a built-in name.
        const bool looks_like_path =
            (argument.find('/') != std::string::npos) ||
            (argument.find('\\') != std::string::npos) ||
            ((argument.size() > 5U) &&
             (argument.compare(argument.size() - 5U, 5U, ".json") == 0));

        if (looks_like_path)
        {
            return argument;
        }

        if (!is_builtin_name(argument))
        {
            return std::string(); // the caller lists the built-in names
        }

        const std::string directory = builtin_profile_directory();
        if (directory.empty())
        {
            return std::string();
        }

        return (fs::path(directory) / (argument + ".json")).string();
    }

    std::string project_profile_path()
    {
        return (fs::path(".") / "envy-ast-profile.json").string();
    }

    bool load_profile(const std::string& path, Profile& out, std::string& error)
    {
        bool              readable = false;
        const std::string buffer   = read_whole_file(path, readable);

        if (!readable)
        {
            // The caller names the path; repeating it here would print it twice.
            error = "no such file, or it could not be opened";
            return false;
        }

        // Checked before a byte is parsed: a record's anchor and a plan's paths
        // become std::filesystem paths, which under the UTF-8 process code page
        // throw on anything else.
        error = utf8_problem(buffer);
        if (!error.empty())
        {
            return false;
        }

        Profile              parsed;
        const glz::error_ctx ec = glz::read_json(parsed, buffer);
        if (ec)
        {
            // Unknown keys are errors, not noise to skip: a plan that writes
            // "deviation" where it meant "deviations" would otherwise be silently
            // empty, and silence is the one outcome this mechanism exists to prevent.
            error = glz::format_error(ec, buffer);
            return false;
        }

        // A plan with no name is still a plan, but the report header has to say
        // something, so fall back to the file's own name.
        if (parsed.name.empty())
        {
            parsed.name = fs::path(path).stem().string();
        }

        parsed.path         = path;
        parsed.shipped_name = shipped_name_of(path);

        out = std::move(parsed);
        return true;
    }

    bool resolve_inheritance(Profile& profile, ProfileDiagnostics& diag)
    {
        if (profile.extends.empty())
        {
            return true;
        }

        if (!is_builtin_name(profile.extends))
        {
            std::string message = "profile '" + profile.name + "' extends '" + profile.extends +
                                  "', which is not a profile shipped with envy-ast.";
            message += " Available:";

            for (const std::string& name : builtin_profile_names())
            {
                message += " " + name;
            }

            diag.errors.push_back(message);
            return false;
        }

        const std::string base_path = resolve_profile_argument(profile.extends);

        Profile     base;
        std::string error;
        if (base_path.empty() || !load_profile(base_path, base, error))
        {
            diag.errors.push_back("profile '" + profile.name + "' extends '" + profile.extends +
                                  "', which could not be read (" +
                                  (error.empty() ? "no path is configured for the shipped "
                                                   "profiles"
                                                 : error) +
                                  ").");
            return false;
        }

        // One level deep, a built-in name only — so there are no chains and no cycles
        // to detect. A built-in that extended another would be a envy-ast defect, and
        // is refused here rather than followed.
        if (!base.extends.empty())
        {
            diag.errors.push_back("the shipped profile '" + profile.extends +
                                  "' itself extends '" + base.extends +
                                  "'; profile inheritance is one level deep.");
            return false;
        }

        // The base's entries first, the project's own after: a later entry for the
        // same guideline replaces the inherited one, which is how a project signs a
        // shipped, unsigned deviation without deleting anything.
        const std::size_t base_recategorizations = base.recategorize.size();
        const std::size_t base_deviations        = base.deviations.size();

        std::vector<Recategorization> recategorize = std::move(base.recategorize);
        recategorize.insert(recategorize.end(),
                            std::make_move_iterator(profile.recategorize.begin()),
                            std::make_move_iterator(profile.recategorize.end()));

        std::vector<Deviation> deviations = std::move(base.deviations);
        deviations.insert(deviations.end(), std::make_move_iterator(profile.deviations.begin()),
                          std::make_move_iterator(profile.deviations.end()));

        profile.inherited_recategorizations = base_recategorizations;
        profile.inherited_deviations        = base_deviations;

        // Kept rather than discarded, so the merged plan can still say which file
        // its first entries came from. A shipped profile extends nothing, so the
        // plan itself is not one and the name that applies is the base's.
        profile.base_path    = base_path;
        profile.shipped_name = profile.extends;

        profile.recategorize = std::move(recategorize);
        profile.deviations   = std::move(deviations);

        return true;
    }

    bool validate_profile(const Profile& profile, const Catalog& catalog,
                          ProfileDiagnostics& diag)
    {
        const std::size_t errors_before = diag.errors.size();

        /*
         *   The revised category of every guideline the plan touches, so a deviation can
         *   be checked against what the plan has *made* the guideline rather than what
         *   the standard says it is.
         *
         *   WHOSE entry it was is carried with it, because two entries for one guideline
         *   mean different things depending on where each came from. Two in one file are
         *   two answers to one question and nobody wrote which; the project's own entry
         *   over an inherited one is the override `extends` exists to express.
         */
        struct Revision
        {
            std::string id;  ///< The catalogued guideline.
            std::string to;  ///< What the last entry made it.
            bool        own; ///< Whether that entry was the project's own.
        };

        std::vector<Revision> revised;
        std::error_code       ec;

        const RuleInfo* rule  = nullptr;
        std::size_t     index = 0U;

        // `standard` answers for the decisions this plan makes, not the ones it
        // inherited: a base covering both standards was validated when it was
        // written, and its entries are inert on a project with none of the other
        // language in it.
        bool own = false;

        for (const Recategorization& entry : profile.recategorize)
        {
            own = (index >= profile.inherited_recategorizations);
            ++index;

            rule = catalog.find_by_reference(entry.guideline);

            if (rule == nullptr)
            {
                diag.errors.push_back("re-categorization names " +
                                      describe(entry.guideline, nullptr) +
                                      ", which is not a catalogued guideline.");
                continue;
            }

            if (own && !profile.standard.empty() &&
                (rule->standard_ref.rfind(profile.standard, 0U) != 0U))
            {
                diag.errors.push_back("the plan declares standard '" + profile.standard +
                                      "', but re-categorizes " +
                                      describe(entry.guideline, rule) + ", which is " +
                                      rule->standard_ref + ".");
                continue;
            }

            if (!is_known_category(entry.to))
            {
                diag.errors.push_back("re-categorization of " +
                                      describe(entry.guideline, rule) + " names category '" +
                                      entry.to + "'; expected one of " + category_list() + ".");
                continue;
            }

            if (!may_move(rule->category, entry.to))
            {
                // The message says which way the standard permits, because that is the
                // fact the author is missing — not that envy-ast disagreed with them.
                std::string message =
                    "re-categorization of " + describe(entry.guideline, rule) + " from " +
                    rule->category + " to " + entry.to + " is not permitted. ";

                if (rule->category == "Mandatory")
                {
                    message += "A Mandatory guideline may not be re-categorized at all.";
                }
                else if (entry.to == "Disapplied")
                {
                    message += "Only an Advisory guideline may be Disapplied.";
                }
                else
                {
                    message += "A guideline may only be re-categorized upward.";
                }

                diag.errors.push_back(message);
                continue;
            }

            // Compliance 2020 wants the reasoning documented wherever a guideline stops
            // being enforced. An empty string is not documentation.
            if ((entry.to == "Disapplied") && entry.rationale.empty())
            {
                diag.errors.push_back("re-categorization of " +
                                      describe(entry.guideline, rule) +
                                      " to Disapplied has no rationale.");
                continue;
            }

            const auto seen =
                std::find_if(revised.begin(), revised.end(),
                             [&](const Revision& already) { return already.id == rule->id; });

            if (seen != revised.end())
            {
                if (seen->to == entry.to)
                {
                    diag.warnings.push_back("the plan re-categorizes " +
                                            describe(entry.guideline, rule) + " to " +
                                            entry.to + " more than once.");
                }
                else if (!seen->own && own)
                {
                    /*
                     *   The project's own entry over one it inherited, which is not a
                     *   contradiction but the whole point of `extends`: resolve_inheritance
                     *   says so in its own words a hundred lines above -- "a later entry
                     *   for the same guideline replaces the inherited one, which is how a
                     *   project signs a shipped, unsigned deviation without deleting
                     *   anything" -- and apply_profile has always done exactly that.
                     *
                     *   Only this function disagreed, and the cost was a project that
                     *   could not be analysed AT ALL: extend the shipped `embedded` plan,
                     *   sign off one of its six decisions differently, and the run is
                     *   refused at exit 2 before a source is read -- the shape of an old
                     *   defect, where a plan and a deviations file could not be used
                     *   together.
                     *
                     *   It is a warning rather than silence because it changes the
                     *   compliance verdict relative to the plan being extended, and an
                     *   auditor reading the run should be told which decisions this
                     *   project took back.
                     */
                    diag.warnings.push_back(
                        "the plan re-categorizes " + describe(entry.guideline, rule) + " to " +
                        entry.to + ", overriding the inherited " + seen->to + ".");
                }
                else
                {
                    // Two different answers to one question, both written in the same
                    // place. Picking either silently would make the plan mean something
                    // nobody wrote.
                    diag.errors.push_back("the plan re-categorizes " +
                                          describe(entry.guideline, rule) + " to both " +
                                          seen->to + " and " + entry.to + ".");
                }

                seen->to  = entry.to;
                seen->own = own;
                continue;
            }

            revised.push_back(Revision{ rule->id, entry.to, own });
        }

        index = 0U;

        for (const Deviation& entry : profile.deviations)
        {
            own = (index >= profile.inherited_deviations);
            ++index;

            rule = catalog.find_by_reference(entry.guideline);

            if (rule == nullptr)
            {
                diag.errors.push_back("deviation names " + describe(entry.guideline, nullptr) +
                                      ", which is not a catalogued guideline.");
                continue;
            }

            if (own && !profile.standard.empty() &&
                (rule->standard_ref.rfind(profile.standard, 0U) != 0U))
            {
                diag.errors.push_back("the plan declares standard '" + profile.standard +
                                      "', but deviates " + describe(entry.guideline, rule) +
                                      ", which is " + rule->standard_ref + ".");
                continue;
            }

            if (entry.rationale.empty())
            {
                diag.errors.push_back("the deviation against " +
                                      describe(entry.guideline, rule) + " has no rationale.");
            }

            /*
             *   A record targets a scope or an anchor, never both.
             *
             *   They answer different questions — "these files" and "this line" — and a
             *   record carrying both leaves a reader unable to say which one it meant.
             *   Refused rather than resolved by precedence, because a precedence rule
             *   here would be a rule nobody reading the plan could see.
             */
            if (!entry.anchor.file.empty() && !entry.scope.empty())
            {
                diag.errors.push_back("the deviation against " +
                                      describe(entry.guideline, rule) +
                                      " carries both a scope and an anchor; it must target "
                                      "one or the other.");
            }

            // An anchor without a line cannot identify anything, and an anchor without a
            // file is not an anchor at all.
            if (!entry.anchor.file.empty() && (entry.anchor.line == 0U))
            {
                diag.errors.push_back("the deviation against " +
                                      describe(entry.guideline, rule) + " anchors to '" +
                                      entry.anchor.file + "' without a line number.");
            }

            if (entry.anchor.file.empty() &&
                ((entry.anchor.line != 0U) || !entry.anchor.text.empty()))
            {
                diag.errors.push_back("the deviation against " +
                                      describe(entry.guideline, rule) +
                                      " has an anchor with no file.");
            }

            // Against the category the plan *leaves* the guideline in, not the one the
            // standard ships: a plan may raise a guideline to Mandatory and then, two
            // lines later, try to deviate it.
            std::string effective = rule->category;

            for (const Revision& moved : revised)
            {
                if (moved.id == rule->id)
                {
                    effective = moved.to;
                }
            }

            if (effective == "Mandatory")
            {
                std::string message = "a deviation is recorded against " +
                                      describe(entry.guideline, rule) + ", which is Mandatory";
                message += (effective == rule->category)
                               ? "."
                               : " after this plan's own re-categorization.";
                message += " MISRA permits no deviation against a Mandatory guideline.";

                diag.errors.push_back(message);
                continue;
            }

            if (effective == "Disapplied")
            {
                diag.warnings.push_back("the deviation against " +
                                        describe(entry.guideline, rule) +
                                        " does nothing: the plan disapplies that "
                                        "guideline, so it is never reported.");
            }

            // A scope that matches nothing is a deviation that quietly does not apply
            // — the same failure mode the --exclude / --no-report warning exists to
            // remove, and warned about the same way. It costs findings rather than
            // certifiability, and a plan should not break because a directory was
            // renamed.
            const bool literal_scope = !entry.scope.empty() &&
                                       (entry.scope.find('*') == std::string::npos) &&
                                       (entry.scope.find('?') == std::string::npos);

            if (literal_scope && !fs::exists(fs::path(entry.scope), ec))
            {
                diag.warnings.push_back("the deviation against " +
                                        describe(entry.guideline, rule) + " is scoped to '" +
                                        entry.scope +
                                        "', which is not an existing file or directory, so "
                                        "it covers nothing.");
            }

            if (is_approved(entry) && entry.approved.date.empty())
            {
                diag.warnings.push_back("the deviation against " +
                                        describe(entry.guideline, rule) + " is approved by '" +
                                        entry.approved.by + "' but carries no date.");
            }
        }

        return diag.errors.size() == errors_before;
    }

    RecordOrigin origin_of(const Profile& profile, std::size_t index)
    {
        if (index < profile.inherited_deviations)
        {
            return RecordOrigin::Inherited;
        }

        if (index < profile.plan_deviations_end)
        {
            return RecordOrigin::Plan;
        }

        return RecordOrigin::DeviationsFile;
    }

    std::size_t index_within_origin(const Profile& profile, std::size_t index)
    {
        const RecordOrigin origin = origin_of(profile, index);

        if (origin == RecordOrigin::Inherited)
        {
            return index;
        }

        if (origin == RecordOrigin::Plan)
        {
            return index - profile.inherited_deviations;
        }

        return index - profile.plan_deviations_end;
    }

    void merge_deviations_file(Profile& profile, const std::string& path,
                               const std::vector<Deviation>& records)
    {
        profile.deviations_path     = path;
        profile.plan_deviations_end = profile.deviations.size();

        profile.deviations.insert(profile.deviations.end(), records.begin(), records.end());
    }

    uint32_t apply_profile(const Profile& profile, Catalog& catalog)
    {
        uint32_t changed = 0U;

        const RuleInfo* rule = nullptr;

        for (const Recategorization& entry : profile.recategorize)
        {
            rule = catalog.find_by_reference(entry.guideline);

            // Validation has already refused an unknown guideline and an illegal move,
            // so anything reaching here is one the plan is entitled to make.
            if (rule == nullptr)
            {
                continue;
            }

            if (rule->category == entry.to)
            {
                continue; // the plan restates the standard; nothing to do
            }

            if (catalog.recategorize(rule->id, entry.to))
            {
                ++changed;
            }
        }

        return changed;
    }

    namespace
    {
        // How a record reads in a diagnostic. The guideline as the plan spelled it,
        // because that is what the author will search their plan for.
        std::string describe_record(const Deviation& entry)
        {
            std::string text = entry.guideline;

            if (!entry.anchor.file.empty())
            {
                text += " at " + entry.anchor.file + ":" + std::to_string(entry.anchor.line);
            }
            else if (!entry.scope.empty())
            {
                text += " scoped to " + entry.scope;
            }

            return text;
        }
    } // namespace

    DeviationOutcome apply_deviations(const Profile& profile, const Catalog& catalog,
                                      Violations& violations)
    {
        DeviationOutcome outcome;

        if (profile.deviations.empty())
        {
            return outcome;
        }

        /*
         *   One resolved record: the rule the guideline names, the scope as a glob, and
         *   whether it has been agreed. Resolved once rather than per finding — a
         *   reference lookup and a path conversion for each of 67 000 findings would
         *   dominate the run.
         */
        struct Resolved
        {
            std::string     rule_id;
            std::string     glob; // empty means the whole project
            DeviationAnchor anchor;
            bool            approved = false;
            std::string     rationale;
            std::size_t     source  = 0U; // which record this came from
            bool            matched = false;
            bool            stale   = false;
        };

        std::vector<Resolved> records;
        records.reserve(profile.deviations.size());

        // One outcome per record the plan holds, resolved or not and inherited or
        // not: the structured answer skips nothing, where the prose below skips on
        // purpose.
        outcome.records.resize(profile.deviations.size());

        const RuleInfo* rule      = nullptr;
        std::size_t     index     = 0U;
        RecordOutcome*  described = nullptr;

        for (const Deviation& entry : profile.deviations)
        {
            described                  = &outcome.records[index];
            described->index           = index;
            described->origin          = origin_of(profile, index);
            described->index_in_origin = index_within_origin(profile, index);
            described->approved        = is_approved(entry);
            described->recorded_text   = entry.anchor.text;

            rule = catalog.find_by_reference(entry.guideline);

            if (rule == nullptr)
            {
                ++index;
                continue; // validation has already refused this plan
            }

            described->rule_id = rule->id;

            Resolved record;
            record.rule_id = rule->id;
            record.glob =
                entry.scope.empty() ? std::string() : path_filter_to_glob(entry.scope);
            record.anchor    = entry.anchor;
            record.approved  = is_approved(entry);
            record.rationale = entry.rationale;
            record.source    = index;

            records.emplace_back(std::move(record));
            ++index;
        }

        SourceLines sources;

        // The records that matched the finding in hand, in plan order. The last is
        // the one that governs it and every earlier one was overridden; kept per
        // finding rather than looked up afterwards, because which record won is only
        // known while the loop that decides it is running.
        std::vector<std::size_t> matching;
        std::size_t              position = 0U;
        std::size_t              last     = 0U;
        std::size_t              k        = 0U;

        // The finding's file with any `.` and `..` resolved, because the anchor is:
        // path_filter_to_glob normalises the record's side, and a database that
        // spells `build/../src/a.c` would otherwise never meet an anchor of
        // `src/a.c` that names the same file. Worked out only for a finding a
        // record could cover, which is rare, rather than once per finding.
        std::string normal_file;

        for (position = 0U; position < violations.size(); ++position)
        {
            Violation& violation = violations[position];

            matching.clear();

            // A guideline the plan has made Mandatory admits no deviation — validation
            // refuses a plan that records one, so a finding reaching here can only be
            // covered legitimately.
            for (Resolved& record : records)
            {
                if (record.rule_id != violation.rule_id)
                {
                    continue;
                }

                if (!record.anchor.file.empty())
                {
                    /*
                     *   An anchored record covers one finding. The line number
                     *   identifies it; the recorded text, when there is any, must still
                     *   be what that line holds.
                     */
                    if (violation.line != record.anchor.line)
                    {
                        continue;
                    }

                    const std::string anchor_glob = path_filter_to_glob(record.anchor.file);

                    normal_file = fs::path(violation.file).lexically_normal().string();

                    if (!glob_match(anchor_glob, normal_file))
                    {
                        continue;
                    }

                    if (!record.anchor.text.empty() &&
                        (sources.line(violation.file, violation.line) != record.anchor.text))
                    {
                        // Found the place, but the code there is not what was argued
                        // about. Applying it anyway would excuse a line nobody read.
                        record.stale = true;

                        described = &outcome.records[record.source];

                        if (!described->stale)
                        {
                            described->stale = true;
                            described->current_text =
                                sources.line(violation.file, violation.line);
                        }

                        continue;
                    }
                }
                else if (!record.glob.empty() && !glob_match(record.glob, violation.file))
                {
                    continue;
                }

                record.matched = true;

                // A later record wins, which is what makes a project's own signed
                // record replace the shipped unsigned one it inherited. The record's
                // position is set with the tag, so the two always name one record.
                violation.deviation           = record.approved ? "approved" : "proposed";
                violation.deviation_rationale = record.rationale;
                violation.deviation_record    = static_cast<int32_t>(record.source);

                matching.push_back(record.source);
            }

            if (!violation.deviation.empty())
            {
                ++outcome.tagged;
            }

            if (!matching.empty())
            {
                last = matching.back();

                outcome.records[last].governing.push_back(static_cast<uint32_t>(position));

                for (k = 0U; (k + 1U) < matching.size(); ++k)
                {
                    outcome.records[matching[k]].overridden.push_back(
                        static_cast<uint32_t>(position));
                }
            }
        }

        for (const Resolved& record : records)
        {
            outcome.records[record.source].matched = record.matched;
        }

        /*
         *   **What covered nothing is reported.**
         *
         *   A plan is compliance evidence, and evidence that no longer corresponds to
         *   the code looks exactly like evidence that does. Inherited records are
         *   passed over: a shipped profile deliberately carries deviations for code the
         *   project may not contain, and warning about those would bury the ones that
         *   are the project's own.
         *
         *   One cause is said by name, because the record's author cannot see it: a
         *   record anchored at a line of a macro's DEFINITION, for a guideline whose
         *   findings are reported where the macro is used -- a conversion, an essential
         *   type (RuleReporter). Such a finding names its definition among its related
         *   locations, so the uses that carry it are counted, and the record's author is
         *   told to anchor one at each: a deviation is argued per instance.
         */
        const auto macro_definition_note =
            [&violations](const std::string& rule_id, const DeviationAnchor& anchor)
        {
            if (anchor.file.empty())
            {
                return std::string();
            }

            const std::string anchor_glob = path_filter_to_glob(anchor.file);
            std::size_t       uses        = 0U;

            for (const Violation& violation : violations)
            {
                if (violation.rule_id != rule_id)
                {
                    continue;
                }

                for (const RelatedLocation& place : violation.related)
                {
                    if ((place.line == anchor.line) &&
                        glob_match(anchor_glob,
                                   fs::path(place.file).lexically_normal().string()))
                    {
                        ++uses;
                        break;
                    }
                }
            }

            if (uses == 0U)
            {
                return std::string();
            }

            return "its line is in a macro's definition, and this guideline is reported where "
                   "the macro is used: " +
                   std::to_string(uses) +
                   " finding(s) name that line. A deviation is argued per instance, so anchor "
                   "a record at each.";
        };

        for (const Resolved& record : records)
        {
            if (record.matched || (record.source < profile.inherited_deviations))
            {
                continue;
            }

            const Deviation& entry = profile.deviations[record.source];

            if (record.stale)
            {
                outcome.stale.push_back(describe_record(entry) +
                                        " — the line is not what the record was written "
                                        "against");
            }
            else
            {
                outcome.unmatched.push_back(describe_record(entry));
                outcome.unmatched_notes.push_back(
                    macro_definition_note(record.rule_id, record.anchor));
            }
        }

        return outcome;
    }

    ComplianceSummary summarize_compliance(const Violations& violations)
    {
        ComplianceSummary summary;

        for (const Violation& violation : violations)
        {
            // Mandatory first and unconditionally: MISRA permits no deviation against
            // one, so a record covering it cannot exist and a tag on it cannot count.
            if (violation.category == "Mandatory")
            {
                ++summary.mandatory;
                continue;
            }

            if (violation.deviation == "approved")
            {
                ++summary.deviated;
                continue;
            }

            if (violation.deviation == "proposed")
            {
                // Documented but not agreed. It still fails the build if the guideline
                // is one that fails the build — an unsigned record is a proposal, and
                // treating it as an approval is how a shipped starting point would
                // silently weaken a customer's CI.
                ++summary.proposed;
            }

            if (violation.category == "Advisory")
            {
                ++summary.advisory;
                continue;
            }

            // Required, and anything a catalog entry failed to categorise: an
            // uncategorised finding is treated as a failure, because the safe reading
            // of "we do not know" is not "it does not matter".
            ++summary.required;
        }

        return summary;
    }

    std::string plan_label(const Profile& profile)
    {
        if (profile.name.empty())
        {
            return std::string();
        }

        if (profile.extends.empty())
        {
            return profile.name;
        }

        return profile.name + " (extends " + profile.extends + ")";
    }
} // namespace envy_ast
