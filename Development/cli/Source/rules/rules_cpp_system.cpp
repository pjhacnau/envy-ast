/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_system.cpp
* Description: The MISRA C++:2023 half of the whole-program ("System") phase —
*              rules that compare declarations of one entity across the files
*              and translation units of a program.
*
* Comment: The facts are collected in rules_system.cpp, which also holds the
*          MISRA C engine; run_system_rules partitions them by language and
*          hands the C++ ones here.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <cstdint>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

#include "rules.hpp"
#include "system_rules.hpp"

namespace envy_ast
{
    namespace
    {
        std::string cpp_unused_type_message(const std::string& name)
        {
            return "'" + name +
                   "' is a type nothing in this translation unit names, and nothing "
                   "outside it can — it is declared where only this unit can see it. "
                   "Either it is left over from a change that removed its last use, or "
                   "the code that was meant to use it does not; both are worth knowing.";
        }

        std::string cpp_unused_variable_message(const std::string& name)
        {
            return "'" + name +
                   "' is a variable nothing ever reads or writes, and nothing outside "
                   "this translation unit can reach it — it has internal or no linkage. "
                   "It costs storage and reading time and buys nothing; where it was "
                   "meant to be used, the use is missing.";
        }

        std::string cpp_unused_function_message(const std::string& name)
        {
            return "'" + name +
                   "' is never called, never has its address taken, and nothing outside "
                   "the code that declares it could do either — it is static, private or "
                   "in an unnamed namespace. A function reachable from nowhere is not "
                   "part of an interface anyone can extend, so either the design has "
                   "moved past it or the call that was meant to reach it is missing.";
        }

        std::string header_definition_message(const std::string& name, bool is_function)
        {
            return std::string("'") + name + "' is " +
                   (is_function ? "a function" : "an object") +
                   " with external linkage, implemented in a header rather than declared "
                   "in one. Every translation unit that includes this header gets its own "
                   "definition, which breaks the one-definition rule: the behaviour is "
                   "undefined, and in practice the link fails or the linker picks one "
                   "definition and discards the rest. Declare it here and implement it in "
                   "one source file, or mark it inline so that all the definitions are "
                   "required to agree.";
        }

        std::string header_introduction_message(const std::string& name, bool is_function)
        {
            return std::string("'") + name + "' has external linkage, so another " +
                   "translation unit may reach it, but no header declares it — nothing " +
                   "the rest of the program includes says what its " +
                   (is_function ? "signature" : "type") +
                   " is, so nothing checks that a user agrees with this definition. Either "
                   "declare it in a header that every unit defining or using it includes, "
                   "or, if only this unit needs it, put it in an unnamed namespace and give "
                   "it internal linkage.";
        }

        std::string parameter_name_message(const std::string& name, std::size_t slot,
                                           const std::string& first, const std::string& second,
                                           bool overriding)
        {
            return "parameter " + std::to_string(slot + 1U) + " of '" + name + "' is called '" +
                   second + "' here and '" + first + "' " +
                   (overriding ? "in the function this one overrides"
                               : "in an earlier declaration") +
                   ". A parameter's name is the only documentation of what the argument "
                   "is for, so two names for one argument leave a reader to work out "
                   "which of them describes it" +
                   (overriding ? " — and in an override a new name suggests a meaning "
                                 "the base never gave it."
                               : ". Use one name, or leave the parameter unnamed.");
        }

        std::string alias_message(const std::string& name, const std::string& what,
                                  const std::string& first, const std::string& second)
        {
            return what + " of '" + name + "' is written '" + second + "' here and '" + first +
                   "' in an earlier declaration. Both name the same type, but nothing on "
                   "the page says so: a reader comparing the two declarations has to "
                   "resolve each alias before they can see that these are one entity.";
        }

        std::string declared_type_message(const std::string& name, const std::string& what,
                                          const std::string& first, const std::string& second)
        {
            return what + " of '" + name + "' is '" + second + "' here and '" + first +
                   "' in an earlier declaration. Two declarations of one entity that give "
                   "it different types are undefined behaviour, and nothing has to "
                   "diagnose it: each translation unit compiles against the type it can "
                   "see, and the linker joins them without looking.";
        }

        std::string specifier_message(const std::string& name, const std::string& specifier,
                                      bool present_here)
        {
            return "'" + name + "' is declared " + (present_here ? "" : "without ") +
                   specifier + " here and " + (present_here ? "without it" : "with it") +
                   " elsewhere. Every declaration has to agree: a caller that cannot see " +
                   specifier +
                   " is compiled on the opposite assumption from one that can, "
                   "and the two are linked together with no diagnostic required.";
        }

        std::string duplicate_definition_message(const std::string& name,
                                                 const std::string& first_file)
        {
            return "'" + name + "' is implemented here and again in '" + first_file +
                   "'. A non-inline entity may be defined once in the whole program; two "
                   "definitions are undefined behaviour, and typically a silent one — the "
                   "linker takes whichever it met first and the other is quietly discarded.";
        }

        std::string repeated_source_message(const std::string& name,
                                            const std::string& first_file)
        {
            return "the source that implements '" + name + "' appears here and again in '" +
                   first_file +
                   "'. Two copies of one implementation have to be kept identical by hand, "
                   "and nothing checks that they are; put it in one file and include that "
                   "file where it is needed.";
        }

        std::string differing_definition_message(const std::string& name,
                                                 const std::string& first_file)
        {
            return "'" + name + "' is defined here and defined differently in '" + first_file +
                   "'. Each translation unit lays the type out from the definition it "
                   "compiled, so code from one can read or write an object the other built "
                   "at the wrong offsets, and nothing in the build reports it: the behaviour "
                   "is undefined.";
        }

        std::string differing_function_message(const std::string& name,
                                               const std::string& first_file)
        {
            return "'" + name +
                   "' is an inline function defined here and defined "
                   "differently in '" +
                   first_file +
                   "'. The build keeps a single body for every call and gives no sign of "
                   "which one it kept: a unit that compiled one body can run the other, which "
                   "is undefined behaviour that nothing reports.";
        }

        std::string units_disagree_message(const SymbolFact& at, const std::string& first_unit,
                                           const std::string& second_unit)
        {
            if (at.is_function)
            {
                return "'" + at.name +
                       "' is an inline function written once, here, that two translation "
                       "units of this program compile differently: '" +
                       first_unit + "' and '" + second_unit +
                       "' do not see the same definition at this place, because the header "
                       "is read after a different macro definition, a different declaration "
                       "or a different option in each. The build keeps a single copy for every "
                       "call and gives no sign of which one it kept: a unit that compiled one "
                       "can run the other, which is undefined behaviour that nothing reports. "
                       "Every unit that includes the header has to see this definition "
                       "alike.";
            }

            return "'" + at.name +
                   "' is defined once, here, and two translation units of this program "
                   "compile the definition differently: '" +
                   first_unit + "' and '" + second_unit +
                   "' do not see the same members, bases or enumerators at this place, "
                   "because the header is read after a different macro definition, a "
                   "different declaration or a different option in each. Each unit lays the "
                   "type out from the copy it compiled, so code from one can read an object "
                   "the other built at the wrong offsets, which is undefined behaviour that "
                   "nothing in the build reports.";
        }

        // One type spelling with every scope qualifier removed: 'A::B::T' becomes 'T'.
        //
        // Rule 6.9.1 asks which *alias* a declaration used, and qualification is not an
        // alias. An out-of-class definition has no choice about it — a return type
        // written before the qualified-id is looked up in the enclosing scope, so
        // 'MacroIdentifier' in the class must be written 'PreprocessorRules::
        // MacroIdentifier' outside it. Comparing the two strings reported four
        // declarations in envy-ast's own source that cannot be written any other way.
        //
        // Two aliases that genuinely differ still differ once the scopes are off, and
        // two declarations whose *types* differ are Rule 6.2.2's business, which reads
        // canonical_type instead. Only the comparison is normalised: a finding still
        // quotes the spellings as they were written, which is what the reader has to
        // reconcile.
        std::string without_scopes(const std::string& spelling)
        {
            std::string text = spelling;
            std::size_t at   = text.find("::");

            while (at != std::string::npos)
            {
                std::size_t start = at;
                while ((start > 0U) &&
                       ((std::isalnum(static_cast<unsigned char>(text[start - 1U])) != 0) ||
                        (text[start - 1U] == '_')))
                {
                    --start;
                }

                text.erase(start, (at - start) + 2U);
                at = text.find("::", start);
            }

            return text;
        }

        // One group per entity, each ordered by source position so that whichever
        // declaration a rule chooses to report, it chooses the same one every run.
        std::unordered_map<std::string, std::vector<const SymbolFact*>>
        group_by_entity(const std::vector<const SymbolFact*>& facts)
        {
            std::unordered_map<std::string, std::vector<const SymbolFact*>> groups;

            for (const SymbolFact* fact : facts)
            {
                groups[entity_key(*fact)].push_back(fact);
            }

            for (auto& entry : groups)
            {
                std::sort(entry.second.begin(), entry.second.end(),
                          [](const SymbolFact* a, const SymbolFact* b)
                          { return is_earlier(*a, *b); });
            }

            return groups;
        }

        // R304 · 0.2.1 and R306 · 0.2.3 — a variable or a type with limited visibility
        // that nothing in the translation unit names.
        //
        // Both are classed Single Translation Unit rather than System, and the reason is
        // the definition of limited visibility itself: a variable with internal or no
        // linkage, and a type declared in block scope or an unnamed namespace, cannot be
        // named from anywhere else. So one unit's facts settle the question — and the
        // whole-program engine is simply where the "what does this unit reference" facts
        // already live.
        //
        // The advice differs from the C rules they resemble, which is worth stating:
        // MISRA C's Rule 2.3 and Rule 2.8 ask about the *project*, so an unused external
        // definition is theirs. These two deliberately do not reach that far — an entity
        // that could be named from another unit is nobody's to declare unused from here.
        void report_unused_entities(const std::vector<const SymbolFact*>&  facts,
                                    const std::unordered_set<std::string>& used,
                                    const Catalog& catalog, Violations& out)
        {
            std::string key;

            for (const SymbolFact* fact : facts)
            {
                // Nor one a unit the run did not analyse may name: a header's, which that
                // unit's own copy may use, though no unit read uses its own
                // (SymbolFact::use_unseen).
                if (!fact->limited_visibility || fact->externally_anchored || fact->use_unseen)
                {
                    continue;
                }

                key = std::to_string(static_cast<uint32_t>(fact->kind)) + ':' + fact->name;
                if (used.count(key) != 0U)
                {
                    continue;
                }

                if ((fact->kind == SymbolKind::Typedef) || (fact->kind == SymbolKind::Tag))
                {
                    emit_system("R306", *fact, cpp_unused_type_message(fact->name), catalog,
                                out);
                }
                else if (!fact->is_function && (fact->kind == SymbolKind::Object) &&
                         !fact->retained_object && !fact->in_recovered_tree)
                {
                    // A variable of a function the compiler could not build whole, or
                    // one outside a function that an error of its unit may follow, is
                    // not asked: the statement that used it may be one the compiler
                    // dropped.
                    emit_system("R304", *fact, cpp_unused_variable_message(fact->name), catalog,
                                out);
                }
            }
        }

        // R307 · 0.2.4 — a function the rest of the program cannot reach, that nothing
        // reaches from where it can.
        //
        // The standard's four shapes of limited visibility are recorded per declaration
        // (SymbolFact::unreachable_function); what is decided here is *used*, and the
        // standard's fourth clause is what makes that awkward: a function counts as used
        // when "another function in the same overload set is used". Resolving an
        // overload set needs the lookup that produced each call, which no fact carries.
        //
        // So the set is approximated by the unqualified name, over the whole unit: a
        // function is reported only when *nothing of that name* is used anywhere. That
        // is deliberately the safe direction. It costs the standard's own B::swap case —
        // a static 'swap' in one namespace goes unreported because an unrelated 'swap'
        // in another is called — and it buys the guarantee that no correctly-used
        // overload is ever reported, which is the failure this project treats as a
        // defect.
        void report_unused_functions(
            const std::unordered_map<std::string, std::vector<const SymbolFact*>>& groups,
            const std::unordered_set<std::string>& used, const Catalog& catalog,
            Violations& out)
        {
            bool        exempt = false;
            std::string key;

            for (const auto& entry : groups)
            {
                const SymbolFact* first = entry.second.front();
                if (!first->is_function || !first->unreachable_function ||
                    first->externally_anchored)
                {
                    continue;
                }

                // [[maybe_unused]] on *any* declaration excuses the entity, and so does
                // any one declaration being a special member or deleted — the per-
                // declaration facts have to be merged before the question is answered.
                //
                // And so is one a unit the run did not analyse may call: a function a header
                // declares -- a static one, whose copy that unit may call, or a private
                // member of a header's class, which a member that unit defines may call
                // (SymbolFact::use_unseen).
                exempt = false;
                for (const SymbolFact* fact : entry.second)
                {
                    exempt = exempt || fact->exempt_from_unused || fact->use_unseen;
                }

                if (exempt)
                {
                    continue;
                }

                key = std::to_string(static_cast<uint32_t>(SymbolKind::Function)) + ':' +
                      first->name;
                if (used.count(key) != 0U)
                {
                    continue;
                }

                emit_system("R307", *first, cpp_unused_function_message(first->name), catalog,
                            out);
            }
        }

        // R333 · 6.2.4 — a header must not implement a non-inline entity with external
        // linkage.
        //
        // Per declaration rather than per entity: the defect is the definition itself,
        // and it is a defect whether or not the entity is declared anywhere else. The
        // rule reaches namespace-scope variables and functions, member functions of
        // either kind, and non-const static data members — which is every external-
        // linkage implementation, so the scope needs no test of its own.
        //
        // Three things are exempt and each is exempt for the same reason: the language
        // already requires every definition to be identical, so including the header
        // twice is safe. Something inline says so outright; a member function written in
        // its class body and a constexpr object are inline implicitly; and a template is
        // expected to be seen by every unit that instantiates it.
        //
        // The finding is in a header, which the single-unit main-file guard would drop
        // and which would otherwise repeat once per including unit — the same reason
        // MISRA C's Rule 8.18 is answered on this engine.
        void report_header_definitions(const std::vector<const SymbolFact*>& facts,
                                       const Catalog& catalog, Violations& out)
        {
            for (const SymbolFact* fact : facts)
            {
                if (!fact->in_header || !fact->has_implementation || !fact->external)
                {
                    continue;
                }

                if (fact->is_inline || fact->is_template || fact->externally_anchored)
                {
                    continue;
                }

                if ((fact->kind != SymbolKind::Object) && (fact->kind != SymbolKind::Function))
                {
                    continue; // a type definition in a header is what headers are for
                }

                emit_system("R333", *fact,
                            header_definition_message(fact->name, fact->is_function), catalog,
                            out);
            }
        }

        // R337 · 6.5.1 — reports an entity of external linkage that no header introduces.
        //
        // Per entity, because the question is whether *any* of its declarations is in a
        // header: a function defined in one source file and declared in another's local
        // prototype satisfies neither the compiler's cross-checking nor this rule, and
        // only the merged group shows it.
        //
        // Namespace scope only — a member function is introduced by its class, and the
        // class is what a header carries. 'main' is named by the standard as outside the
        // rule; it is defined once by definition and no header should declare it.
        void report_header_introduction(
            const std::unordered_map<std::string, std::vector<const SymbolFact*>>& groups,
            const Catalog& catalog, Violations& out)
        {
            bool introduced = false;

            for (const auto& entry : groups)
            {
                const SymbolFact* first = entry.second.front();
                if (!first->external || !first->at_namespace_scope ||
                    first->externally_anchored)
                {
                    continue;
                }

                if ((first->kind != SymbolKind::Object) &&
                    (first->kind != SymbolKind::Function))
                {
                    continue;
                }

                if (first->is_function && (first->name == "main"))
                {
                    continue;
                }

                introduced = false;
                for (const SymbolFact* fact : entry.second)
                {
                    introduced = introduced || fact->in_header;
                }

                if (introduced)
                {
                    continue;
                }

                emit_system("R337", *first,
                            header_introduction_message(first->name, first->is_function),
                            catalog, out);
            }
        }

        // R412 · 13.3.3 — every declaration and every override of a function names its
        // parameters the same way, or does not name them.
        //
        // Two comparisons, and the second is the reason the collector records an
        // override link at all. Redeclarations of one function group together by entity
        // key, so a slot-by-slot comparison within the group answers the first. An
        // override does not group: it lives in a derived class, so its qualified name
        // differs and nothing brings the pair together — the key of the function it
        // overrides is recorded while the hierarchy is still visible, and looked up here.
        //
        // An unnamed parameter is silent by design. The standard permits "unnamed or
        // identical", so a slot disagrees only when both declarations name it.
        void report_parameter_names(
            const std::unordered_map<std::string, std::vector<const SymbolFact*>>& groups,
            const Catalog& catalog, Violations& out)
        {
            std::size_t slots = 0U;

            for (const auto& entry : groups)
            {
                const SymbolFact* first = entry.second.front();
                if (!first->is_function)
                {
                    continue;
                }

                for (std::size_t index = 1U; index < entry.second.size(); ++index)
                {
                    const SymbolFact* later = entry.second[index];

                    slots =
                        std::min(first->parameter_names.size(), later->parameter_names.size());
                    for (std::size_t slot = 0U; slot < slots; ++slot)
                    {
                        const std::string& earlier_name = first->parameter_names[slot];
                        const std::string& later_name   = later->parameter_names[slot];

                        if (earlier_name.empty() || later_name.empty() ||
                            (earlier_name == later_name))
                        {
                            continue;
                        }

                        emit_system("R412", *later,
                                    parameter_name_message(later->name, slot, earlier_name,
                                                           later_name, false),
                                    catalog, out);
                    }
                }

                if (first->overridden_key.empty())
                {
                    continue;
                }

                const auto overridden = groups.find(first->overridden_key);
                if (overridden == groups.end())
                {
                    continue; // the base is not among these facts
                }

                const SymbolFact* base = overridden->second.front();

                slots = std::min(base->parameter_names.size(), first->parameter_names.size());
                for (std::size_t slot = 0U; slot < slots; ++slot)
                {
                    const std::string& base_name    = base->parameter_names[slot];
                    const std::string& derived_name = first->parameter_names[slot];

                    if (base_name.empty() || derived_name.empty() ||
                        (base_name == derived_name))
                    {
                        continue;
                    }

                    emit_system("R412", *first,
                                parameter_name_message(first->name, slot, base_name,
                                                       derived_name, true),
                                catalog, out);
                }
            }
        }

        // R345 · 6.9.1 — every declaration of one entity spells its types through the
        // same aliases.
        //
        // The comparison is of *spellings*, which is why the facts keep the sugar. The
        // entity key has already established that these declarations are the same
        // entity, so canonical types would make every group agree trivially; what is
        // left is exactly the question the rule asks — two declarations of one thing,
        // written so that a reader cannot see they are one thing without resolving an
        // alias first.
        //
        // A parameter's top-level qualifier is not part of the comparison, and the
        // spelling is recorded without it: the standard's own example calls 'h(Index)'
        // and 'h(Index const)' compliant, because the alias is what the rule is about.
        void report_alias_consistency(
            const std::unordered_map<std::string, std::vector<const SymbolFact*>>& groups,
            const Catalog& catalog, Violations& out)
        {
            std::size_t slots = 0U;

            for (const auto& entry : groups)
            {
                if (entry.second.size() < 2U)
                {
                    continue;
                }

                const SymbolFact* first = entry.second.front();

                for (std::size_t index = 1U; index < entry.second.size(); ++index)
                {
                    const SymbolFact* later = entry.second[index];

                    if (without_scopes(first->type_spelling) !=
                        without_scopes(later->type_spelling))
                    {
                        emit_system(
                            "R345", *later,
                            alias_message(later->name,
                                          later->is_function ? "the return type" : "the type",
                                          first->type_spelling, later->type_spelling),
                            catalog, out);
                    }

                    slots =
                        std::min(first->parameter_types.size(), later->parameter_types.size());
                    for (std::size_t slot = 0U; slot < slots; ++slot)
                    {
                        if (without_scopes(first->parameter_types[slot]) ==
                            without_scopes(later->parameter_types[slot]))
                        {
                            continue;
                        }

                        emit_system(
                            "R345", *later,
                            alias_message(later->name,
                                          "the type of parameter " + std::to_string(slot + 1U),
                                          first->parameter_types[slot],
                                          later->parameter_types[slot]),
                            catalog, out);
                    }
                }
            }
        }

        // R331 · 6.2.2 — every declaration of one entity gives it the same type.
        //
        // The parameter half needs no comparison at all: the entity key already carries
        // the canonical parameter types, so two declarations whose parameters differ are
        // two entities and never meet — which is what the standard says of them, since
        // 'int32_t f2(int32_t)' and 'char f2(char)' are two functions and the pair is
        // compliant. What is left is the return type (or an object's type), and the two
        // things that are not part of a type but that every declaration must still agree
        // on: [[noreturn]], which the standard names, and the exception specification.
        //
        // The comparison is canonical, and deliberately: 'INT' and 'int32_t' are the same
        // type, and a declaration that spells one where another spells the other is Rule
        // 6.9.1's business, not this one. An array's bound is dropped on both sides
        // because the standard says an unknown bound and a known one are the same type
        // here.
        void report_declared_types(
            const std::unordered_map<std::string, std::vector<const SymbolFact*>>& groups,
            const Catalog& catalog, Violations& out)
        {
            for (const auto& entry : groups)
            {
                if (entry.second.size() < 2U)
                {
                    continue;
                }

                const SymbolFact* first = entry.second.front();
                if ((first->kind != SymbolKind::Object) &&
                    (first->kind != SymbolKind::Function))
                {
                    continue;
                }

                for (std::size_t index = 1U; index < entry.second.size(); ++index)
                {
                    const SymbolFact* later = entry.second[index];

                    if (first->canonical_type != later->canonical_type)
                    {
                        emit_system("R331", *later,
                                    declared_type_message(
                                        later->name,
                                        later->is_function ? "the return type" : "the type",
                                        first->canonical_type, later->canonical_type),
                                    catalog, out);
                    }

                    if (!first->is_function)
                    {
                        continue;
                    }

                    if (first->is_noreturn != later->is_noreturn)
                    {
                        emit_system(
                            "R331", *later,
                            specifier_message(later->name, "[[noreturn]]", later->is_noreturn),
                            catalog, out);
                    }

                    if (first->is_noexcept != later->is_noexcept)
                    {
                        emit_system(
                            "R331", *later,
                            specifier_message(later->name, "noexcept", later->is_noexcept),
                            catalog, out);
                    }
                }
            }
        }

        // R330 · 6.2.1 and R332 · 6.2.3 — two guidelines over one computation: which
        // files implement each entity.
        //
        // The dedup by physical location is what makes the count mean something. An
        // inline function in a header included by forty units is one fact, not forty, so
        // "implemented in more than one file" says what it sounds like: the source was
        // written out twice.
        //
        // The two rules then part company.
        //
        //   6.2.3 objects to the repetition itself, whether or not the entity is inline
        //   — two copies of one implementation have to be kept identical by hand and
        //   nothing checks that they are.
        //
        //   Of ONE ENTITY's implementation, though, and that word is doing work. An
        //   entity with no linkage has exactly one implementation however many
        //   same-named neighbours it has: several block-scope classes of one name are
        //   several entities, not one repeated. MISRA draws that line itself in the
        //   neighbouring 6.2.4, which names entities without linkage, glosses them as
        //   scope-local and puts them outside the same concern — so the cut is the
        //   standard's own and is made by *linkage*, not by scope. The duplication harm
        //   is not lost with it: text duplicated inside a local class is text duplicated
        //   inside the enclosing function, and the enclosing entity is what 6.2.3 names.
        //   Said the old way — "whatever the entity" — this comment licensed reporting
        //   two unrelated types as one, which is what it did until 2026-09-17.
        //
        //   6.2.1 objects to the undefined behaviour, which needs one more condition:
        //   either the entity is not inline, so two definitions break the one-definition
        //   rule outright, or it is a type whose two definitions are *not the same*. The
        //   second is the standard's headline example and the only clause of the rule
        //   that no name or location can answer — hence the fingerprint.
        void report_definition_sites(
            const std::unordered_map<std::string, std::vector<const SymbolFact*>>& groups,
            const Catalog& catalog, Violations& out)
        {
            std::vector<const SymbolFact*> implementations;

            for (const auto& entry : groups)
            {
                implementations.clear();
                for (const SymbolFact* fact : entry.second)
                {
                    if (fact->has_implementation && !fact->externally_anchored)
                    {
                        implementations.push_back(fact);
                    }
                }

                if (implementations.size() < 2U)
                {
                    continue;
                }

                const SymbolFact* first = implementations.front();

                for (std::size_t index = 1U; index < implementations.size(); ++index)
                {
                    const SymbolFact* later = implementations[index];

                    if (later->file_key == first->file_key)
                    {
                        continue; // the same file twice is the compiler's to reject
                    }

                    emit_system("R332", *later,
                                repeated_source_message(later->name, first->file), catalog,
                                out);

                    if (!later->is_inline && !later->is_template &&
                        (later->kind != SymbolKind::Tag))
                    {
                        emit_system("R330", *later,
                                    duplicate_definition_message(later->name, first->file),
                                    catalog, out);
                    }
                    // A fingerprint is compared only where both copies have one: a type
                    // always does, and an inline function where its body could be read
                    // (odr_fingerprint_of in rules_system.cpp).
                    else if (!later->definition_fingerprint.empty() &&
                             !first->definition_fingerprint.empty() &&
                             (later->definition_fingerprint != first->definition_fingerprint))
                    {
                        emit_system(
                            "R330", *later,
                            later->is_function
                                ? differing_function_message(later->name, first->file)
                                : differing_definition_message(later->name, first->file),
                            catalog, out);
                    }
                }
            }
        }

        // R330 · 6.2.1, the units' half — one definition in a header that two units of
        // the program compile differently.
        //
        // The standard's own example: an inline function in one header whose call
        // resolves to a different overload in each of the two units that include it,
        // because each includes a different declaration first. A macro defined before
        // the include, or by the command line, does the same. The definition is written
        // once, at one place, so nothing above can see it: the facts of one place are
        // folded into one before the entities are grouped (run_system_rules), and the
        // copy one unit compiled is never set beside another's. Here every unit's copy
        // is (SymbolFact::unit_file) -- grouped by place and by entity, and compared
        // within each dialect, the language standard and target: Clang's one-definition
        // hash of an inline function, a type's members, bases and enumerators, each
        // refused where it would say more than the source (odr_fingerprint_of,
        // fingerprint_of).
        //
        // copies_alike is the comparison. Two copies are alike where their fingerprints
        // are, or -- for an inline function -- where the same definition with every name
        // resolved and every type canonical is (SymbolFact::resolved_fingerprint): Clang's
        // hash records how a name was found, and a using-declaration in one unit made two
        // copies of one definition read as two.
        bool copies_alike(const SymbolFact& a, const SymbolFact& b)
        {
            return (a.definition_fingerprint == b.definition_fingerprint) ||
                   (!a.resolved_fingerprint.empty() &&
                    (a.resolved_fingerprint == b.resolved_fingerprint));
        }

        // What groups the copies of one entity at one place. A class local to an inline
        // function is one entity in every unit, but its entity_key carries the unit, a
        // class with no linkage being a different entity from every other; it is grouped
        // by the function it is local to instead (SymbolFact::unit_scope).
        std::string units_entity_key(const SymbolFact& copy)
        {
            if (!copy.unit_scope.empty())
            {
                return "local:" + copy.unit_scope + "::" + copy.name;
            }

            return entity_key(copy);
        }

        // The first two main files, in order of name, whose copies at one place and in
        // one dialect have no pair alike between them, or two empty names.
        //
        // A main file's copies are the configurations the database compiles it in: one
        // per entry, and two entries for one source are two configurations of one file.
        // Two main files with a pair alike can be linked into one program that agrees --
        // each built in that configuration -- so a difference between them is no evidence
        // that the program holds two definitions, and only a pair with none alike is.
        // Each main file is taken as the set of its copies' fingerprints, and main files
        // with the same set are one class: only the classes are compared, so a place a
        // thousand units compile in two ways costs two sets. The first main file is the
        // first of any class with a class it shares no pair with, and the second the
        // first of those classes -- which is the first such pair in order of name,
        // whatever order the database lists the units in.
        std::pair<std::string, std::string>
        disagreeing_units(const std::vector<const SymbolFact*>& place)
        {
            std::map<std::string, std::vector<const SymbolFact*>> by_unit;
            std::unordered_set<std::string>                       sets;
            std::vector<std::vector<const SymbolFact*>>           members;
            std::vector<std::string>                              first_unit;
            std::vector<std::string>                              variants;
            std::string                                           set;
            std::vector<std::vector<bool>>                        apart;
            std::string                                           second;
            size_t                                                earliest = 0U;
            bool                                                  alike    = false;
            bool                                                  found    = false;

            for (const SymbolFact* copy : place)
            {
                by_unit[copy->unit_file].push_back(copy);
            }

            for (const auto& unit : by_unit)
            {
                variants.clear();
                for (const SymbolFact* copy : unit.second)
                {
                    variants.push_back(copy->definition_fingerprint + '\x1f' +
                                       copy->resolved_fingerprint);
                }
                std::sort(variants.begin(), variants.end());
                variants.erase(std::unique(variants.begin(), variants.end()), variants.end());

                set.clear();
                for (const std::string& variant : variants)
                {
                    set += variant + '\x1e';
                }

                if (sets.insert(set).second)
                {
                    members.push_back(unit.second);
                    first_unit.push_back(unit.first);
                }
            }

            apart.assign(members.size(), std::vector<bool>(members.size(), false));
            for (size_t i = 0U; i < members.size(); ++i)
            {
                for (size_t j = i + 1U; j < members.size(); ++j)
                {
                    alike = false;
                    for (const SymbolFact* a : members[i])
                    {
                        for (const SymbolFact* b : members[j])
                        {
                            alike = alike || copies_alike(*a, *b);
                        }
                    }

                    apart[i][j] = !alike;
                    apart[j][i] = !alike;
                }
            }

            // The classes were made in order of their first main file's name, so the first
            // class with a partner holds the earliest main file of any.
            for (size_t i = 0U; (i < members.size()) && !found; ++i)
            {
                for (size_t j = 0U; j < members.size(); ++j)
                {
                    if (apart[i][j] && (!found || (first_unit[j] < second)))
                    {
                        earliest = i;
                        second   = first_unit[j];
                        found    = true;
                    }
                }
            }

            if (!found)
            {
                return std::pair<std::string, std::string>();
            }

            return std::make_pair(first_unit[earliest], second);
        }

        // One finding per place and entity, at the copy is_earlier puts first -- the
        // place is one, but its file may be spelled two ways -- naming the main files
        // disagreeing_units names in the first dialect, in order of its name, that has
        // such a pair: neither the thread count nor the order of the database changes
        // it, and a place compiled differently in two dialects is still one finding.
        // Nothing else reads these copies, so no other rule's groups change: what this
        // adds is this rule's finding alone.
        void report_units_disagree(const std::vector<const SymbolFact*>& copies,
                                   const Catalog& catalog, Violations& out)
        {
            std::unordered_map<std::string, std::vector<const SymbolFact*>> places;
            std::map<std::string, std::vector<const SymbolFact*>>           dialects;
            std::pair<std::string, std::string>                             units;
            const SymbolFact*                                               at      = nullptr;
            bool                                                            differs = false;

            for (const SymbolFact* copy : copies)
            {
                places[location_key(*copy) + '\n' + units_entity_key(*copy)].push_back(copy);
            }

            for (const auto& entry : places)
            {
                // Every copy with one fingerprint, which is every place of a project that
                // compiles its units alike: nothing to compare.
                differs = false;
                for (const SymbolFact* copy : entry.second)
                {
                    differs = differs || (copy->definition_fingerprint !=
                                          entry.second.front()->definition_fingerprint);
                }

                if (!differs)
                {
                    continue;
                }

                dialects.clear();
                for (const SymbolFact* copy : entry.second)
                {
                    dialects[copy->unit_dialect].push_back(copy);
                }

                units = std::pair<std::string, std::string>();
                for (const auto& dialect : dialects)
                {
                    if (units.first.empty())
                    {
                        units = disagreeing_units(dialect.second);
                    }
                }

                if (units.first.empty())
                {
                    continue;
                }

                at = *std::min_element(entry.second.begin(), entry.second.end(),
                                       [](const SymbolFact* a, const SymbolFact* b)
                                       { return is_earlier(*a, *b); });

                emit_system("R330", *at, units_disagree_message(*at, units.first, units.second),
                            catalog, out);
            }
        }
    } // namespace

    // How one C++ entity is told apart from every other in the program.
    //
    // Three things go into it that a C key does not need. The qualified name, because
    // 'A::f' and 'B::f' are two entities and grouping by 'f' would merge them. The
    // signature, because functions overload — without it an overload set reads as one
    // entity declared several times, which is a redefinition to every rule that counts
    // declarations. And the unit, for an entity with internal linkage, exactly as the C
    // engine does: two files may each hold their own static 'f'.
    std::string entity_key(SymbolKind kind, bool external, uint32_t tu_id,
                           const std::string& qualified_name, const std::string& signature,
                           const std::string& template_key)
    {
        // Not '0' + kind: building a character out of arithmetic is what Rule 7.0.3
        // is about, and this file's own analyser said so. to_string says the same
        // thing without asking what number a digit has.
        std::string key = std::to_string(static_cast<uint32_t>(kind));

        key += external ? "E:" : ("I:" + std::to_string(tu_id) + ':');
        key += qualified_name;

        if (!signature.empty())
        {
            key += '(' + signature + ')';
        }

        key += template_key;

        return key;
    }

    std::string entity_key(const SymbolFact& fact)
    {
        std::string key =
            entity_key(fact.kind, fact.external, fact.tu_id,
                       fact.qualified_name.empty() ? fact.name : fact.qualified_name,
                       fact.signature, fact.template_key);

        // An entity with NO linkage is one declaration and can never be a second
        // declaration of anything, so it is given a key nothing else can share.
        //
        // Every rule reading these groups asks what the several declarations of ONE
        // entity say; a no-linkage entity has exactly one, and grouping it with
        // anything can only ever produce a false grouping. Two of those were live:
        // two same-named block-scope classes in two files of one unit were reported
        // by R332, and by R330 when their members differed, as one type defined
        // twice; and a block-scope object beside a file-scope static of the same
        // name was reported by R331 and R345 as one entity declared with two types,
        // the second of them empty because the local branch fills no type spelling.
        //
        // Uniquified rather than FILTERED, deliberately: report_unused_functions
        // acts on a group of one -- it reads front() of every group -- so dropping
        // these would lose R307 findings, where uniquifying only stops a false merge.
        // Splitting a group can never *create* a finding: every rule here needs two
        // members, and the front-of-group rules gate on fields (is_function,
        // external) no no-linkage fact carries.
        //
        // The suffix is location_key, and it must stay exactly that: it is a total
        // uniquifier only because run_system_rules deduplicated the facts on that
        // same string with the name and the kind this key already carries, so two
        // declarations it called one fact keep one key. Two expansions of one macro
        // at one line and column are such a pair.
        if (fact.no_linkage)
        {
            key += '@' + location_key(fact);
        }

        return key;
    }

    void run_cpp_system_rules(const std::vector<const SymbolFact*>& facts,
                              const std::vector<const SymbolFact*>& copies,
                              const UsageFacts& usage, const Catalog& catalog, Violations& out)
    {
        if (facts.empty())
        {
            return;
        }

        // What this program names, by name space. A mention inside a macro counts: the
        // question the usage rules ask is only "is it used at all", which such a mention
        // answers.
        std::unordered_set<std::string> used;

        for (const UsageFact& reference : usage)
        {
            used.insert(std::to_string(static_cast<uint32_t>(reference.kind)) + ':' +
                        reference.name);
        }

        const std::unordered_map<std::string, std::vector<const SymbolFact*>> groups =
            group_by_entity(facts);

        report_unused_entities(facts, used, catalog, out);
        report_unused_functions(groups, used, catalog, out);
        report_header_definitions(facts, catalog, out);
        report_header_introduction(groups, catalog, out);
        report_parameter_names(groups, catalog, out);
        report_alias_consistency(groups, catalog, out);
        report_declared_types(groups, catalog, out);
        report_definition_sites(groups, catalog, out);
        report_units_disagree(copies, catalog, out);

        // R368 · 8.2.10, the half that reaches through other functions (rules_system.cpp).
        report_indirect_recursion(facts, "R368", catalog, out);
    }
} // namespace envy_ast
