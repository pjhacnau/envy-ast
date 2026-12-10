/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: system_rules.hpp
* Description: The seam between the two halves of the whole-program ("System")
*              phase — the C engine in rules_system.cpp, which also collects the
*              facts, and the MISRA C++ rules in rules_cpp_system.cpp.
*
* Comment: Internal to the rules module; nothing outside it includes this.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <string>
#include <vector>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

#include "rules.hpp"

namespace envy_ast
{
    /**
     * @brief Report one whole-program finding at a declaration's location.
     * @param rule_id The catalogued rule the finding belongs to.
     * @param at      The declaration to report against.
     * @param message The finding text.
     * @param catalog The rule catalog, used to fill the violation's metadata.
     * @param out     The finding is appended here — unless the rule's standard
     *                and the declaration's language disagree, in which case
     *                nothing is emitted.
     */
    void emit_system(const char* rule_id, const SymbolFact& at, std::string message,
                     const Catalog& catalog, Violations& out);

    /**
     * @brief Order two declarations by source position (file, then line, then column).
     * @param a The first declaration.
     * @param b The second declaration.
     * @return  True when @p a is written before @p b.
     */
    bool is_earlier(const SymbolFact& a, const SymbolFact& b);

    /**
     * @brief The key that tells one C++ entity from every other in the program.
     * @param kind           Which name space the declaration is in.
     * @param external       Whether the entity has external linkage.
     * @param tu_id          The declaring unit, which keys an internal-linkage entity.
     * @param qualified_name The name with its enclosing namespaces and classes.
     * @param signature      The parameter list and qualifiers, empty for an object.
     * @param template_key   The specialization arguments and template parameter list,
     *                       empty for anything that is neither.
     * @return               A string equal for two declarations of one entity.
     */
    std::string entity_key(SymbolKind kind, bool external, uint32_t tu_id,
                           const std::string& qualified_name, const std::string& signature,
                           const std::string& template_key);

    /**
     * @brief The entity key of a recorded declaration.
     * @param fact The declaration.
     * @return     Its entity key.
     */
    std::string entity_key(const SymbolFact& fact);

    /**
     * @brief Where a declaration physically is, as one string.
     *
     * Two callers, and the SECOND depends on this being the FIRST's exact answer.
     * run_system_rules keeps one fact per physical location and declaration -- its
     * name, its name space, and whether it defines -- so no two facts that reach the
     * grouping can share this string, the name and the kind; entity_key then appends
     * it to the key of an entity with no linkage, which already carries the name and
     * the kind, and that is a *total* uniquifier only because it is the very key the
     * deduplication used (a fact with no linkage being never a definition). Change
     * one and the other stops holding. They were two hand-written copies in two
     * files until 2026-09-17, with nothing tying them together.
     *
     * @param fact The declaration.
     * @return     Its canonical file, line and column, colon-separated.
     */
    std::string location_key(const SymbolFact& fact);

    /**
     * @brief The text of Rule 19.2's finding on a union keyword, for one union.
     *
     * Written once, because two places need it: the AST layer reports it, and the
     * whole-program phase recognises it by this text when it withdraws the findings
     * for a union some unit of the program defines.
     *
     * @param name The union's name -- qualified, in C++.
     * @return     The finding text.
     */
    std::string union_keyword_message(const std::string& name);

    /**
     * @brief Withdraw the union-keyword findings for a union the program defines.
     * @param facts Every declaration fact, already deduplicated by location.
     * @param out   The findings of every unit; an R133 or R407 keyword finding for a
     *              union some unit's own code defines is removed.
     */
    void withdraw_defined_union_keywords(const std::vector<const SymbolFact*>& facts,
                                         Violations&                           out);

    /**
     * @brief Report every function that calls itself through other functions.
     *
     * Rule 17.2 and MISRA C++ Rule 8.2.10 forbid recursion directly and indirectly. The
     * direct half is answered per unit; this is the other half, over the program's
     * call graph, whose edges each definition recorded (SymbolFact::callees). Every
     * function in a cycle of two or more is reported at its definition, naming one
     * shortest cycle through it, unless it also calls itself directly and has been
     * reported for that already.
     *
     * @param facts   One language's declaration facts, already deduplicated.
     * @param rule_id "R016" for the C facts, "R368" for the C++ ones.
     * @param catalog The rule catalog.
     * @param out     Violations found are appended here.
     */
    void report_indirect_recursion(const std::vector<const SymbolFact*>& facts,
                                   const char* rule_id, const Catalog& catalog,
                                   Violations& out);

    /**
     * @brief Evaluate the MISRA C++ whole-program rules over one program's C++ facts.
     * @param facts   Every C++ declaration fact, already deduplicated by location.
     * @param copies  Every copy of a header's definition that names the unit that
     *                compiled it (SymbolFact::unit_file), one per unit and NOT
     *                deduplicated -- the copies the deduplication folds into one are
     *                what Rule 6.2.1's units' half compares. No other rule reads them.
     * @param usage   Every C++ reference fact, aggregated per unit and name.
     * @param catalog The rule catalog.
     * @param out     Violations found are appended here.
     */
    void run_cpp_system_rules(const std::vector<const SymbolFact*>& facts,
                              const std::vector<const SymbolFact*>& copies,
                              const UsageFacts& usage, const Catalog& catalog, Violations& out);
} // namespace envy_ast
