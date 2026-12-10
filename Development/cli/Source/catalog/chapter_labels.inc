/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: chapter_labels.inc
* Description: envy-ast's own two-word label for each chapter and directive group
*              the catalogs hold. Hand-written.
*
* Comment: One row per chapter: { standard, directive group, number, label }.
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
    { RuleLanguage::C, true,  1U,  "Compiler behaviour" },
    { RuleLanguage::C, true,  2U,  "Build hygiene" },
    { RuleLanguage::C, true,  4U,  "Design practice" },
    { RuleLanguage::C, true,  5U,  "Thread safety" },

    { RuleLanguage::C, false, 1U,  "Language conformance" },
    { RuleLanguage::C, false, 2U,  "Dead code" },
    { RuleLanguage::C, false, 3U,  "Comment syntax" },
    { RuleLanguage::C, false, 4U,  "Source characters" },
    { RuleLanguage::C, false, 5U,  "Name clashes" },
    { RuleLanguage::C, false, 6U,  "Bit-field types" },
    { RuleLanguage::C, false, 7U,  "Literal forms" },
    { RuleLanguage::C, false, 8U,  "Declaration discipline" },
    { RuleLanguage::C, false, 9U,  "Initial values" },
    { RuleLanguage::C, false, 10U, "Arithmetic conversions" },
    { RuleLanguage::C, false, 11U, "Pointer casts" },
    { RuleLanguage::C, false, 12U, "Expression hazards" },
    { RuleLanguage::C, false, 13U, "Evaluation order" },
    { RuleLanguage::C, false, 14U, "Branch conditions" },
    { RuleLanguage::C, false, 15U, "Statement structure" },
    { RuleLanguage::C, false, 16U, "Case selection" },
    { RuleLanguage::C, false, 17U, "Function calls" },
    { RuleLanguage::C, false, 18U, "Address arithmetic" },
    { RuleLanguage::C, false, 19U, "Aliased objects" },
    { RuleLanguage::C, false, 20U, "Preprocessor use" },
    { RuleLanguage::C, false, 21U, "Library restrictions" },
    { RuleLanguage::C, false, 22U, "Resource lifetime" },
    { RuleLanguage::C, false, 23U, "Type dispatch" },

    { RuleLanguage::CPlusPlus, false, 0U,  "Program hygiene" },
    { RuleLanguage::CPlusPlus, false, 4U,  "Defined behaviour" },
    { RuleLanguage::CPlusPlus, false, 5U,  "Source spelling" },
    { RuleLanguage::CPlusPlus, false, 6U,  "Program entities" },
    { RuleLanguage::CPlusPlus, false, 7U,  "Value conversions" },
    { RuleLanguage::CPlusPlus, false, 8U,  "Expression forms" },
    { RuleLanguage::CPlusPlus, false, 9U,  "Statement forms" },
    { RuleLanguage::CPlusPlus, false, 10U, "Declaration style" },
    { RuleLanguage::CPlusPlus, false, 11U, "Object setup" },
    { RuleLanguage::CPlusPlus, false, 12U, "Class layout" },
    { RuleLanguage::CPlusPlus, false, 13U, "Inheritance use" },
    { RuleLanguage::CPlusPlus, false, 14U, "Member visibility" },
    { RuleLanguage::CPlusPlus, false, 15U, "Object lifecycle" },
    { RuleLanguage::CPlusPlus, false, 16U, "Custom operators" },
    { RuleLanguage::CPlusPlus, false, 17U, "Generic code" },
    { RuleLanguage::CPlusPlus, false, 18U, "Error propagation" },
    { RuleLanguage::CPlusPlus, false, 19U, "Preprocessor use" },
    { RuleLanguage::CPlusPlus, false, 21U, "Runtime facilities" },
    { RuleLanguage::CPlusPlus, false, 22U, "Error reporting" },
    { RuleLanguage::CPlusPlus, false, 23U, "Smart pointers" },
    { RuleLanguage::CPlusPlus, false, 24U, "Text functions" },
    { RuleLanguage::CPlusPlus, false, 25U, "Locale state" },
    { RuleLanguage::CPlusPlus, false, 26U, "Container use" },
    { RuleLanguage::CPlusPlus, false, 28U, "Algorithm calls" },
    { RuleLanguage::CPlusPlus, false, 30U, "Stream use" },
}
// clang-format on
