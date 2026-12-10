/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: catalog.cpp
* Description: The Catalog class — loads and serves the rule metadata.
*
* Comment: The catalog is *data*, kept out of the binary so it can be revised
*          without a rebuild.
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

#include "catalog.hpp"

#include <filesystem>
#include <system_error>
#include <vector>

#include <digest/digest.hpp>
#include <install/install.hpp>

namespace fs = std::filesystem;

#include <cctype>
#include <cstddef>

#include <fstream>
#include <iterator>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <glaze/glaze.hpp>

namespace envy_ast
{
    namespace
    {
        // ASCII lowering, for comparing a human-typed guideline reference against the
        // catalog's spelling. Guideline references are ASCII by construction.
        std::string lowered(const std::string& text)
        {
            std::string out;
            out.reserve(text.size());

            for (const char c : text)
            {
                out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }

            return out;
        }
    } // namespace

    bool is_disapplied(const RuleInfo& rule)
    {
        return rule.category == "Disapplied";
    }

    const std::string& published_category(const RuleInfo& rule)
    {
        return rule.original_category.empty() ? rule.category : rule.original_category;
    }

    bool withdrawn_by_standard(const RuleInfo& rule)
    {
        return (published_category(rule) == "Disapplied") && is_disapplied(rule);
    }

    std::string guideline_of(const RuleInfo& rule)
    {
        // "MISRA C:2025 Rule 15.6" -> "Rule 15.6". The standard's name is one token
        // ("C:2025", "C++:2023"), so the guideline starts after the second space.
        const std::size_t first = rule.standard_ref.find(' ');
        if (first == std::string::npos)
        {
            return rule.standard_ref;
        }

        const std::size_t second = rule.standard_ref.find(' ', first + 1U);
        if (second == std::string::npos)
        {
            return rule.standard_ref;
        }

        return rule.standard_ref.substr(second + 1U);
    }

    RuleLanguage language_of(const RuleInfo& rule)
    {
        // "MISRA C++:2023 Rule 8.2.5" against "MISRA C:2025 Rule 8.4" — the standard
        // is already named in the reference, so nothing else has to store it.
        return (rule.standard_ref.rfind("MISRA C++", 0U) == 0U) ? RuleLanguage::CPlusPlus
                                                                : RuleLanguage::C;
    }

    Catalog::Catalog(std::vector<RuleInfo> rules) : entries(std::move(rules))
    {
    }

    bool Catalog::load_from_file(const std::string& path)
    {
        entries.clear();
        loaded_sources.clear();
        return append_from_file(path);
    }

    bool Catalog::append_from_file(const std::string& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input)
        {
            return false;
        }

        const std::string buffer((std::istreambuf_iterator<char>(input)),
                                 std::istreambuf_iterator<char>());

        std::vector<RuleInfo> loaded;
        if (glz::read_json(loaded, buffer))
        {
            return false; // malformed JSON — leave what was already loaded alone
        }

        if (loaded.empty())
        {
            return false;
        }

        // The digest of the text parsed, which the evidence names the catalog
        // by.
        CatalogSource source;
        source.file_name = fs::path(path).filename().string();
        source.language  = language_of(loaded.front());
        source.sha256    = sha256_hex_of_text(buffer);
        loaded_sources.push_back(std::move(source));

        entries.insert(entries.end(), std::make_move_iterator(loaded.begin()),
                       std::make_move_iterator(loaded.end()));
        return true;
    }

    bool Catalog::is_empty() const
    {
        return entries.empty();
    }

    const std::vector<RuleInfo>& Catalog::rules() const
    {
        return entries;
    }

    const std::vector<CatalogSource>& Catalog::sources() const
    {
        return loaded_sources;
    }

    const RuleInfo* Catalog::find(const std::string& id) const
    {
        for (const RuleInfo& rule : entries)
        {
            if (rule.id == id)
            {
                return &rule;
            }
        }
        return nullptr;
    }

    const RuleInfo* Catalog::find_by_reference(const std::string& reference) const
    {
        if (reference.empty())
        {
            return nullptr;
        }

        // A envy-ast rule ID first: it is exact, and it is what a profile and
        // a profile already speaks, so a plan may use one without a second syntax
        // to learn.
        const RuleInfo* by_id = find(reference);
        if (by_id != nullptr)
        {
            return by_id;
        }

        const std::string wanted = lowered(reference);

        for (const RuleInfo& rule : entries)
        {
            if (lowered(rule.standard_ref) == wanted)
            {
                return &rule; // the whole reference, standard included
            }

            if (lowered(guideline_of(rule)) == wanted)
            {
                return &rule; // "Rule 5.1" / "Dir 4.6" — the auditor's form
            }
        }

        return nullptr;
    }

    bool Catalog::recategorize(const std::string& id, std::string category)
    {
        for (RuleInfo& rule : entries)
        {
            if (rule.id != id)
            {
                continue;
            }

            // Remembered once, on the first move: a plan that extends another may
            // touch one guideline twice, and what an auditor wants beside the revised
            // category is what the *standard* says, not the intermediate step.
            if (rule.original_category.empty() && (rule.category != category))
            {
                rule.original_category = rule.category;
            }

            rule.category = std::move(category);
            return true;
        }

        return false;
    }

    std::string Catalog::severity_for(const std::string& category)
    {
        if (category == "Mandatory")
        {
            return "error";
        }
        if (category == "Advisory")
        {
            return "note";
        }

        // "Disapplied" is a C:2025 category for a guideline the standard no longer
        // expects to be enforced (Rule 15.5). envy-ast still ships the detector — it
        // remains valuable for embedded work — but reports it at the lowest level.
        if (category == "Disapplied")
        {
            return "note";
        }

        return "warning"; // Required, and a safe default.
    }

    /*
     *   The catalogs ship beside the executable and are looked for there first,
     *   falling back to the path this build recorded (install.hpp). The build-time
     *   definition is what keeps the development loop working; the search beside
     *   the executable is what lets a package run anywhere.
     */
    std::string default_catalog_path()
    {
#ifdef ENVY_AST_RULES_CATALOG
        return shipped_path("rules.json", ENVY_AST_RULES_CATALOG);
#else
        return shipped_path("rules.json", std::string());
#endif
    }

    std::string default_cpp_catalog_path()
    {
#ifdef ENVY_AST_RULES_CATALOG_CPP
        return shipped_path("rules_cpp.json", ENVY_AST_RULES_CATALOG_CPP);
#else
        return shipped_path("rules_cpp.json", std::string());
#endif
    }
    /*
     *   The generated set, sorted, so a lookup is a binary search rather than a scan
     *   of 375 strings per rule.
     */
    namespace
    {
        const std::vector<std::string>& detected_ids()
        {
            static const std::vector<std::string> ids =
#include "detected_rules.inc"
                ;

            return ids;
        }
    } // namespace

    bool is_detected(const std::string& rule_id)
    {
        const std::vector<std::string>& ids = detected_ids();

        return std::binary_search(ids.begin(), ids.end(), rule_id);
    }

    Method method_of(const RuleInfo& rule)
    {
        if (!is_detected(rule.id))
        {
            return Method::NotChecked;
        }

        // The catalog spells the classification "Undecidable, System" and
        // "Decidable, Single Translation Unit"; only its first word is read here.
        if (rule.analysis.rfind("Undecidable", 0U) == 0U)
        {
            return Method::DecidablePart;
        }

        if (rule.analysis.empty())
        {
            return Method::NotStated;
        }

        return Method::Full;
    }

    namespace
    {
        /*
         *   Hand-written, 24 rows. A scan rather than a search: the table is small,
         *   and a search would add an ordering invariant for nothing to enforce.
         */
        const UndetectedReason undetected_reasons[] =
#include "undetected_reasons.inc"
            ;

        struct ChapterLabel
        {
            RuleLanguage standard;
            bool         directive_group;
            uint32_t     number;
            const char*  label;
        };

        const ChapterLabel chapter_labels[] =
#include "chapter_labels.inc"
            ;
    } // namespace

    const UndetectedReason* not_checked_reason(const std::string& id)
    {
        for (const UndetectedReason& row : undetected_reasons)
        {
            if (id == row.id)
            {
                return &row;
            }
        }

        return nullptr;
    }

    size_t detected_count()
    {
        return detected_ids().size();
    }

    size_t not_checked_count()
    {
        return std::size(undetected_reasons);
    }

    const PublishedScope& published_scope(RuleLanguage standard)
    {
        // Counted from the standards' own guideline listings. Stated here once, so
        // that the help, the evidence and the README cannot each count differently.
        static const PublishedScope c_scope = {
            223U,
            { "Dir 1.1", "Dir 3.1", "Dir 4.1", "Dir 4.2", "Dir 4.7", "Dir 4.11", "Dir 4.13",
              "Dir 4.14", "Dir 4.15", "Dir 5.1", "Dir 5.2" },
            "process or documentation directives, which no source file can answer, and "
            "directives that ask for whole-program value, taint or concurrency analysis, "
            "which the analyser does not perform"
        };
        static const PublishedScope cpp_scope = { 179U, {}, std::string() };

        return (standard == RuleLanguage::CPlusPlus) ? cpp_scope : c_scope;
    }

    bool chapter_of(const RuleInfo& rule, GuidelineChapter& chapter)
    {
        // "Rule 8.4" / "Dir 4.6" / "Rule 8.2.5": the kind, a space, then the
        // chapter's digits up to the first dot.
        const std::string guideline = guideline_of(rule);
        const std::size_t space     = guideline.find(' ');
        bool              directive = false;
        uint32_t          number    = 0U;
        std::size_t       digits    = 0U;
        std::size_t       at        = 0U;
        char              c         = '\0';

        if (space == std::string::npos)
        {
            return false;
        }

        if (guideline.compare(0U, space, "Dir") == 0)
        {
            directive = true;
        }
        else if (guideline.compare(0U, space, "Rule") != 0)
        {
            return false;
        }

        for (at = space + 1U; at < guideline.size(); ++at)
        {
            c = guideline[at];
            if ((c < '0') || (c > '9'))
            {
                break;
            }

            number = (number * 10U) + static_cast<uint32_t>(c - '0');
            ++digits;
        }

        if ((digits == 0U) || (at >= guideline.size()) || (guideline[at] != '.'))
        {
            return false;
        }

        // A C++ directive sits in the chapter its number names; only C numbers its
        // directives in a series of their own.
        chapter.directive_group = directive && (language_of(rule) == RuleLanguage::C);
        chapter.number          = number;

        return true;
    }

    const char* chapter_label(RuleLanguage standard, const GuidelineChapter& chapter)
    {
        for (const ChapterLabel& row : chapter_labels)
        {
            if ((row.standard == standard) &&
                (row.directive_group == chapter.directive_group) &&
                (row.number == chapter.number))
            {
                return row.label;
            }
        }

        return nullptr;
    }

} // namespace envy_ast
