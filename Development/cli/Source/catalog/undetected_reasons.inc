/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: undetected_reasons.inc
* Description: Why each catalogued guideline envy-ast has no detector for is not
*              checked. Hand-written, in envy-ast's own words.
*
* Comment: One row per catalogued guideline that detected_rules.inc does not
*          list, sorted by ID: { id, class, reason }.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

// clang-format off
{
    { "R026", NotCheckedClass::Declined,
      "Declined: the compiler normalises the construct away while it builds the syntax tree, so nothing of it remains there to inspect." },
    { "R048", NotCheckedClass::Declined,
      "Declined: the guideline is an index of behaviours, most of which other guidelines already report, and a detector would duplicate them." },
    { "R169", NotCheckedClass::Unreachable,
      "No detector. On the Microsoft C runtime <tgmath.h> does not compile, so no unit including it is analysed there; on a target where it compiles, this guideline is not checked. Rule 21.11 reports any inclusion of that header." },
    { "R170", NotCheckedClass::Unreachable,
      "No detector. On the Microsoft C runtime <tgmath.h> does not compile, so no unit including it is analysed there; on a target where it compiles, this guideline is not checked. Rule 21.11 reports any inclusion of that header." },
    { "R203", NotCheckedClass::Declined,
      "Declined: envy-ast is an analyser, not a compiler. Whether the build succeeds is the compiler's report, and repeating it adds nothing." },
    { "R205", NotCheckedClass::Declined,
      "Declined: telling code from prose inside a comment is a heuristic, and a detector would trade real findings for false ones." },
    { "R206", NotCheckedClass::Declined,
      "Declined: which identifiers a reader confuses depends on the project's font and alphabet, a project decision rather than a property of the source." },
    { "R209", NotCheckedClass::Declined,
      "Declined: whether a function would serve in place of a macro is a design judgement, not a property of the syntax tree." },
    { "R211", NotCheckedClass::Declined,
      "Declined: the standard library's allocation functions are reported under Rule 21.3, and a project's own allocators cannot be identified from the source." },
    { "R212", NotCheckedClass::Declined,
      "Declined: nothing in the source marks where a program's start-up ends." },
    { "R308", NotCheckedClass::Declined,
      "Declined: which uses of floating point are suspicious is a project judgement, not a property of the source." },
    { "R309", NotCheckedClass::Declined,
      "Declined: preconditions are not written in the source, and checking them needs a contract language the project does not have." },
    { "R312", NotCheckedClass::Declined,
      "Declined: the guideline is an index of behaviours, most of which other guidelines already report, and a detector would duplicate them." },
    { "R316", NotCheckedClass::Declined,
      "Declined: telling code from prose inside a comment is a heuristic, and a detector would trade real findings for false ones." },
    { "R422", NotCheckedClass::Declined,
      "Declined: the answer depends on what an operator's body does when it runs, not on the form in which it is written." },
    { "R455", NotCheckedClass::Declined,
      "Declined: an honest detector would have to model what the standard library allocates implicitly. Explicit allocation is reported under Rule 21.6.2." },
}
// clang-format on
