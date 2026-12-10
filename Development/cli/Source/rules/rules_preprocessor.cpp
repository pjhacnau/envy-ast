/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_preprocessor.cpp
* Description: The preprocessor-level detection layer — rules about directives,
*              which no AST can answer.
*
* Comment: Some guidelines constrain the source *before* it becomes an AST:
*          which headers are included, which macros are defined, undefined or
*          expanded, how conditional inclusion is written.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Report a macro's
*                                    use-site violations at
*                                    each use, and name the
*                                    macro chain
* 05.12.2026    Iaroslav Zaikin      Judge Rule 20.7 at each
*                                    expansion, from the
*                                    argument passed
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <clang/Basic/CharInfo.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/DiagnosticLex.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Basic/FileEntry.h>
#include <clang/Basic/IdentifierTable.h>
#include <clang/Basic/LangOptions.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/Basic/TokenKinds.h>
#include <clang/Lex/HeaderSearch.h>
#include <clang/Lex/Lexer.h>
#include <clang/Lex/LiteralSupport.h>
#include <clang/Lex/MacroArgs.h>
#include <clang/Lex/MacroInfo.h>
#include <clang/Lex/PPCallbacks.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Lex/Token.h>
#include <llvm/ADT/APInt.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/CheckedArithmetic.h>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

#include "library_names.hpp"
#include "literal_form.hpp"
#include "rule_reporter.hpp"
#include "rules.hpp"
#include "significant_name.hpp"
#include "standard_library_names.hpp"
#include "system_rules.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            /*
             *   A value of the preprocessor's arithmetic: every signed type behaves as
             *   intmax_t and every unsigned one as uintmax_t (C99 6.10.1), which on every
             *   target this tool runs for is 64 bits. Kept as the bits and the
             *   signedness, as the compiler keeps it.
             */
            struct PpValue
            {
                uint64_t bits        = 0U;
                bool     is_unsigned = false;
            };

            /*
             *   The controlling expression of #if or #elif, evaluated the way the
             *   preprocessor evaluates it -- for Rule 20.8, which asks what the value IS,
             *   where the callbacks say only which branch was taken.
             *
             *   Clang's own evaluator is private to the preprocessor, so this is envy-ast's,
             *   and it is written to refuse rather than to guess. It models exactly: the
             *   integer constants (read from their spelling, never through a parser that
             *   could report into the unit), plain character constants within the basic
             *   range, 'defined' in both forms, identifiers that name no macro (zero),
             *   object-like macros expanded as the preprocessor expands them -- a macro is
             *   not expanded again inside its own expansion -- and every operator the
             *   language allows there except the comma, with the usual arithmetic
             *   conversions, the short-circuit of '&&', '||' and '?:', and C's result
             *   types. It refuses: a function-like macro, any builtin macro (__LINE__,
             *   __COUNTER__, __has_include and the other feature tests), a 'defined' that
             *   a macro produced (which is undefined, and Rule 19.1.1's business in C++),
             *   a keyword, a string, and any arithmetic the compiler would diagnose where
             *   it is evaluated -- division by zero, signed overflow, a shift out of range.
             *   A refusal claims nothing.
             *
             *   Not knowing the value is the safe direction. Knowing it wrongly is not,
             *   because the cross-check the callers keep -- does the value agree with the
             *   branch the compiler took -- sees only a mistake of truth, never a mistake
             *   of magnitude.
             */
            class ConditionEvaluator
            {
            public:
                explicit ConditionEvaluator(clang::Preprocessor& preprocessor)
                    : preprocessor(preprocessor), lang_options(preprocessor.getLangOpts())
                {
                }

            public:
                /**
                 * @brief Evaluate a controlling expression as written.
                 * @param written The condition's tokens, as the token layer re-lexed them.
                 * @param result  The value, when this returns true.
                 * @return Whether the expression holds only what this models exactly.
                 */
                bool evaluate(llvm::ArrayRef<clang::Token> written, PpValue& result)
                {
                    items.clear();
                    position = 0U;
                    nesting  = 0U;
                    disabled.clear();

                    if (!expand(written, 0U) || items.empty())
                    {
                        return false;
                    }

                    if (!conditional(true, result))
                    {
                        return false;
                    }

                    return position == items.size();
                }

            private:
                /*
                 *   One element of the expanded expression: a value, or an operator or
                 *   parenthesis.
                 */
                struct Item
                {
                    bool                  is_value = false;
                    PpValue               value;
                    clang::tok::TokenKind punctuator = clang::tok::unknown;
                };

                static constexpr uint32_t kExpansionDepth = 64U;
                static constexpr size_t   kItemLimit      = 4096U;
                static constexpr uint32_t kNestingLimit   = 256U;

                void push_value(uint64_t bits, bool is_unsigned)
                {
                    Item item;

                    item.is_value          = true;
                    item.value.bits        = bits;
                    item.value.is_unsigned = is_unsigned;
                    items.push_back(item);
                }

                static bool is_operator(clang::tok::TokenKind kind)
                {
                    switch (kind)
                    {
                    case clang::tok::l_paren:
                    case clang::tok::r_paren:
                    case clang::tok::plus:
                    case clang::tok::minus:
                    case clang::tok::tilde:
                    case clang::tok::exclaim:
                    case clang::tok::star:
                    case clang::tok::slash:
                    case clang::tok::percent:
                    case clang::tok::lessless:
                    case clang::tok::greatergreater:
                    case clang::tok::less:
                    case clang::tok::greater:
                    case clang::tok::lessequal:
                    case clang::tok::greaterequal:
                    case clang::tok::equalequal:
                    case clang::tok::exclaimequal:
                    case clang::tok::amp:
                    case clang::tok::caret:
                    case clang::tok::pipe:
                    case clang::tok::ampamp:
                    case clang::tok::pipepipe:
                    case clang::tok::question:
                    case clang::tok::colon:
                        return true;
                    default:
                        return false;
                    }
                }

                // Turns tokens into items, expanding object-like macros. 'depth' is zero
                // for the condition as written and grows by one per macro expansion; a
                // 'defined' met at any depth but zero came from a macro.
                bool expand(llvm::ArrayRef<clang::Token> tokens, uint32_t depth)
                {
                    if (depth > kExpansionDepth)
                    {
                        return false;
                    }

                    std::size_t                  index      = 0U;
                    const clang::Token*          token      = nullptr;
                    const clang::IdentifierInfo* identifier = nullptr;
                    const clang::MacroInfo*      info       = nullptr;
                    IntegerSpelling              integer;
                    Item                         item;
                    bool                         expanded = false;

                    for (index = 0U; index < tokens.size(); ++index)
                    {
                        if (items.size() > kItemLimit)
                        {
                            return false;
                        }

                        token      = &tokens[index];
                        identifier = token->getIdentifierInfo();

                        if (token->is(clang::tok::numeric_constant))
                        {
                            if (!read_integer_constant(preprocessor.getSpelling(*token),
                                                       integer) ||
                                integer.overflow)
                            {
                                return false;
                            }

                            // A constant that does not fit intmax_t is unsigned, as the
                            // compiler reads it, suffix or none.
                            push_value(integer.value,
                                       integer.is_unsigned || (integer.value > INT64_MAX));
                            continue;
                        }

                        if (token->is(clang::tok::char_constant))
                        {
                            if (!plain_character(*token))
                            {
                                return false;
                            }

                            continue;
                        }

                        if (identifier == nullptr)
                        {
                            if (!is_operator(token->getKind()))
                            {
                                return false;
                            }

                            item            = Item();
                            item.punctuator = token->getKind();
                            items.push_back(item);
                            continue;
                        }

                        if (identifier->isStr("defined"))
                        {
                            if (depth != 0U)
                            {
                                return false; // produced by a macro: undefined behaviour
                            }

                            if (!defined_operand(tokens, index))
                            {
                                return false;
                            }

                            continue;
                        }

                        if (lang_options.CPlusPlus &&
                            token->isOneOf(clang::tok::kw_true, clang::tok::kw_false))
                        {
                            push_value(token->is(clang::tok::kw_true) ? 1U : 0U, false);
                            continue;
                        }

                        if (identifier->isCPlusPlusOperatorKeyword() ||
                            identifier->isKeyword(lang_options))
                        {
                            return false;
                        }

                        info = preprocessor.getMacroInfo(identifier);

                        if ((info == nullptr) || is_disabled(identifier))
                        {
                            // Not a macro, or one being expanded already, which the
                            // preprocessor does not expand again: an identifier, and so
                            // zero.
                            push_value(0U, false);
                            continue;
                        }

                        if (info->isBuiltinMacro() || info->isFunctionLike())
                        {
                            return false;
                        }

                        for (const clang::Token& body : info->tokens())
                        {
                            if (body.isOneOf(clang::tok::hashhash, clang::tok::hash))
                            {
                                return false;
                            }
                        }

                        disabled.push_back(identifier);
                        expanded = expand(info->tokens(), depth + 1U);
                        disabled.pop_back();

                        if (!expanded)
                        {
                            return false;
                        }
                    }

                    return true;
                }

                bool is_disabled(const clang::IdentifierInfo* identifier) const
                {
                    for (const clang::IdentifierInfo* candidate : disabled)
                    {
                        if (candidate == identifier)
                        {
                            return true;
                        }
                    }

                    return false;
                }

                // 'defined X' or 'defined ( X )', whose operand is not expanded. Advances
                // the index to the last token of the operand.
                bool defined_operand(llvm::ArrayRef<clang::Token> tokens, std::size_t& index)
                {
                    const clang::IdentifierInfo* name = nullptr;

                    if (((index + 1U) < tokens.size()) &&
                        (tokens[index + 1U].getIdentifierInfo() != nullptr))
                    {
                        name = tokens[index + 1U].getIdentifierInfo();
                        index += 1U;
                    }
                    else if (((index + 3U) < tokens.size()) &&
                             tokens[index + 1U].is(clang::tok::l_paren) &&
                             (tokens[index + 2U].getIdentifierInfo() != nullptr) &&
                             tokens[index + 3U].is(clang::tok::r_paren))
                    {
                        name = tokens[index + 2U].getIdentifierInfo();
                        index += 3U;
                    }
                    else
                    {
                        return false;
                    }

                    push_value(name->hasMacroDefinition() ? 1U : 0U, false);

                    return true;
                }

                // A plain character constant of one character in the basic range: its
                // value is the character's code, and its signedness that of plain
                // char, which is how the compiler widens it. Anything else is refused.
                bool plain_character(const clang::Token& token)
                {
                    const std::string spelling = preprocessor.getSpelling(token);

                    if ((spelling.size() != 3U) || (spelling[0] != '\'') ||
                        (spelling[2] != '\'') || (spelling[1] == '\\') ||
                        (static_cast<unsigned char>(spelling[1]) > 127U))
                    {
                        return false;
                    }

                    push_value(static_cast<unsigned char>(spelling[1]),
                               !lang_options.CharIsSigned);

                    return true;
                }

                bool at(clang::tok::TokenKind kind) const
                {
                    return (position < items.size()) && !items[position].is_value &&
                           (items[position].punctuator == kind);
                }

                static bool is_negative(const PpValue& value)
                {
                    return !value.is_unsigned && (static_cast<int64_t>(value.bits) < 0);
                }

                // ?:, right-associative, the lowest precedence modelled.
                bool conditional(bool live, PpValue& result)
                {
                    PpValue condition;
                    if (!binary(0U, live, condition))
                    {
                        return false;
                    }

                    if (!at(clang::tok::question))
                    {
                        result = condition;

                        return true;
                    }

                    ++position;

                    const bool chosen = condition.bits != 0U;
                    PpValue    middle;
                    PpValue    last;

                    if (!conditional(live && chosen, middle) || !at(clang::tok::colon))
                    {
                        return false;
                    }

                    ++position;

                    if (!conditional(live && !chosen, last))
                    {
                        return false;
                    }

                    result.bits        = chosen ? middle.bits : last.bits;
                    result.is_unsigned = middle.is_unsigned || last.is_unsigned;

                    return true;
                }

                // How tightly a binary operator binds, from || at 1 to the
                // multiplicative operators at 10; zero for anything else.
                static uint32_t precedence(clang::tok::TokenKind kind)
                {
                    switch (kind)
                    {
                    case clang::tok::pipepipe:
                        return 1U;
                    case clang::tok::ampamp:
                        return 2U;
                    case clang::tok::pipe:
                        return 3U;
                    case clang::tok::caret:
                        return 4U;
                    case clang::tok::amp:
                        return 5U;
                    case clang::tok::equalequal:
                    case clang::tok::exclaimequal:
                        return 6U;
                    case clang::tok::less:
                    case clang::tok::greater:
                    case clang::tok::lessequal:
                    case clang::tok::greaterequal:
                        return 7U;
                    case clang::tok::lessless:
                    case clang::tok::greatergreater:
                        return 8U;
                    case clang::tok::plus:
                    case clang::tok::minus:
                        return 9U;
                    case clang::tok::star:
                    case clang::tok::slash:
                    case clang::tok::percent:
                        return 10U;
                    default:
                        return 0U;
                    }
                }

                // Precedence climbing over the left-associative binary operators.
                bool binary(uint32_t minimum, bool live, PpValue& result)
                {
                    if (!unary(live, result))
                    {
                        return false;
                    }

                    clang::tok::TokenKind kind       = clang::tok::unknown;
                    uint32_t              level      = 0U;
                    bool                  right_live = false;
                    PpValue               right;

                    while ((position < items.size()) && !items[position].is_value)
                    {
                        kind  = items[position].punctuator;
                        level = precedence(kind);

                        if ((level == 0U) || (level <= minimum))
                        {
                            break;
                        }

                        ++position;

                        // The right operand of && and || is evaluated only when the
                        // left one leaves the result open.
                        right_live = live &&
                                     !((kind == clang::tok::ampamp) && (result.bits == 0U)) &&
                                     !((kind == clang::tok::pipepipe) && (result.bits != 0U));

                        if (!binary(level, right_live, right))
                        {
                            return false;
                        }

                        if (!apply(kind, live, result, right))
                        {
                            return false;
                        }
                    }

                    return true;
                }

                bool unary(bool live, PpValue& result)
                {
                    if (position >= items.size())
                    {
                        return false;
                    }

                    if (items[position].is_value)
                    {
                        result = items[position].value;
                        ++position;

                        return true;
                    }

                    const clang::tok::TokenKind kind = items[position].punctuator;
                    ++position;

                    if (kind == clang::tok::l_paren)
                    {
                        // Bounded, so that a pathological nesting cannot exhaust the stack.
                        if (nesting >= kNestingLimit)
                        {
                            return false;
                        }

                        ++nesting;
                        const bool inner = conditional(live, result);
                        --nesting;

                        if (!inner || !at(clang::tok::r_paren))
                        {
                            return false;
                        }

                        ++position;

                        return true;
                    }

                    if (!unary(live, result))
                    {
                        return false;
                    }

                    switch (kind)
                    {
                    case clang::tok::plus:
                        return true;
                    case clang::tok::minus:
                        if (live && !result.is_unsigned &&
                            (result.bits == static_cast<uint64_t>(INT64_MIN)))
                        {
                            return false; // the negation overflows
                        }

                        result.bits = 0U - result.bits;

                        return true;
                    case clang::tok::tilde:
                        result.bits = ~result.bits;

                        return true;
                    case clang::tok::exclaim:
                        result.bits        = (result.bits == 0U) ? 1U : 0U;
                        result.is_unsigned = false;

                        return true;
                    default:
                        return false;
                    }
                }

                // One binary operator, applied as C99 6.10.1 and the usual arithmetic
                // conversions say. 'live' is whether the compiler evaluates it; where it
                // does not, nothing it does can be an error, so a dummy result does.
                static bool apply(clang::tok::TokenKind kind, bool live, PpValue& left,
                                  const PpValue& right)
                {
                    // && and || compare each operand with zero; a shift keeps the type
                    // of its left operand. Everything else converts both to unsigned if
                    // either is.
                    if ((kind == clang::tok::ampamp) || (kind == clang::tok::pipepipe))
                    {
                        const bool truth = (kind == clang::tok::ampamp)
                                               ? ((left.bits != 0U) && (right.bits != 0U))
                                               : ((left.bits != 0U) || (right.bits != 0U));
                        left.bits        = truth ? 1U : 0U;
                        left.is_unsigned = false;

                        return true;
                    }

                    if ((kind == clang::tok::lessless) || (kind == clang::tok::greatergreater))
                    {
                        if (is_negative(right) || (right.bits >= 64U))
                        {
                            if (live)
                            {
                                return false; // out of range: the compiler warns, and so do we
                            }

                            left.bits = 0U;

                            return true;
                        }

                        const uint32_t amount = static_cast<uint32_t>(right.bits);

                        if (kind == clang::tok::lessless)
                        {
                            if (!left.is_unsigned &&
                                ((is_negative(left)) ||
                                 ((amount > 0U) && ((left.bits >> (63U - amount)) != 0U))))
                            {
                                if (live)
                                {
                                    return false; // signed overflow
                                }
                            }

                            left.bits = left.bits << amount;

                            return true;
                        }

                        if (is_negative(left))
                        {
                            left.bits = static_cast<uint64_t>(static_cast<int64_t>(left.bits) >>
                                                              amount);
                        }
                        else
                        {
                            left.bits = left.bits >> amount;
                        }

                        return true;
                    }

                    const bool             as_unsigned = left.is_unsigned || right.is_unsigned;
                    const uint64_t         a           = left.bits;
                    const uint64_t         b           = right.bits;
                    const int64_t          sa          = static_cast<int64_t>(a);
                    const int64_t          sb          = static_cast<int64_t>(b);
                    std::optional<int64_t> product;

                    left.is_unsigned = as_unsigned;

                    switch (kind)
                    {
                    case clang::tok::star:
                        if (as_unsigned)
                        {
                            left.bits = a * b;

                            return true;
                        }

                        product = llvm::checkedMul(sa, sb);
                        if (!product.has_value() && live)
                        {
                            return false;
                        }

                        left.bits = product.has_value() ? static_cast<uint64_t>(*product) : 0U;

                        return true;
                    case clang::tok::slash:
                    case clang::tok::percent:
                        if (b == 0U)
                        {
                            if (live)
                            {
                                return false;
                            }

                            left.bits = 0U;

                            return true;
                        }

                        if (as_unsigned)
                        {
                            left.bits = (kind == clang::tok::slash) ? (a / b) : (a % b);

                            return true;
                        }

                        if ((sa == INT64_MIN) && (sb == -1))
                        {
                            if (live)
                            {
                                return false;
                            }

                            left.bits = 0U;

                            return true;
                        }

                        left.bits = static_cast<uint64_t>(
                            (kind == clang::tok::slash) ? (sa / sb) : (sa % sb));

                        return true;
                    case clang::tok::plus:
                    case clang::tok::minus:
                        if (as_unsigned)
                        {
                            left.bits = (kind == clang::tok::plus) ? (a + b) : (a - b);

                            return true;
                        }

                        product = (kind == clang::tok::plus) ? llvm::checkedAdd(sa, sb)
                                                             : llvm::checkedSub(sa, sb);
                        if (!product.has_value() && live)
                        {
                            return false;
                        }

                        left.bits = product.has_value() ? static_cast<uint64_t>(*product) : 0U;

                        return true;
                    case clang::tok::less:
                    case clang::tok::greater:
                    case clang::tok::lessequal:
                    case clang::tok::greaterequal:
                    case clang::tok::equalequal:
                    case clang::tok::exclaimequal:
                    {
                        bool truth = false;

                        if (as_unsigned)
                        {
                            truth = (kind == clang::tok::less)           ? (a < b)
                                    : (kind == clang::tok::greater)      ? (a > b)
                                    : (kind == clang::tok::lessequal)    ? (a <= b)
                                    : (kind == clang::tok::greaterequal) ? (a >= b)
                                    : (kind == clang::tok::equalequal)   ? (a == b)
                                                                         : (a != b);
                        }
                        else
                        {
                            truth = (kind == clang::tok::less)           ? (sa < sb)
                                    : (kind == clang::tok::greater)      ? (sa > sb)
                                    : (kind == clang::tok::lessequal)    ? (sa <= sb)
                                    : (kind == clang::tok::greaterequal) ? (sa >= sb)
                                    : (kind == clang::tok::equalequal)   ? (sa == sb)
                                                                         : (sa != sb);
                        }

                        left.bits        = truth ? 1U : 0U;
                        left.is_unsigned = false;

                        return true;
                    }
                    case clang::tok::amp:
                        left.bits = a & b;

                        return true;
                    case clang::tok::caret:
                        left.bits = a ^ b;

                        return true;
                    case clang::tok::pipe:
                        left.bits = a | b;

                        return true;
                    default:
                        return false;
                    }
                }

            private:
                clang::Preprocessor&                      preprocessor;
                const clang::LangOptions&                 lang_options;
                std::vector<Item>                         items;
                std::size_t                               position = 0U;
                uint32_t                                  nesting  = 0U;
                std::vector<const clang::IdentifierInfo*> disabled;
            };
        } // namespace

        /*
         *   The preprocessor detectors. One PPCallbacks instance is installed per
         *   translation unit, before preprocessing starts, and lives as long as the
         *   preprocessor does; it appends to that unit's violation list, so nothing is
         *   shared between the analyzer's worker threads.
         */
        class PreprocessorRules : public clang::PPCallbacks, public clang::CommentHandler
        {
        public:
            PreprocessorRules(clang::Preprocessor& preprocessor, Violations& out,
                              const Catalog& catalog, MacroFacts& macros,
                              DirectiveDiagnostics& directives, HeaderMacroFacts* header_macros,
                              MainMacroCandidates* main_macros)
                : preprocessor(preprocessor), source_manager(preprocessor.getSourceManager()),
                  lang_options(preprocessor.getLangOpts()),
                  reporter(preprocessor.getSourceManager(), out, catalog,
                           preprocessor.getLangOpts().CPlusPlus ? RuleLanguage::CPlusPlus
                                                                : RuleLanguage::C,
                           preprocessor.getLangOpts()),
                  macros(macros), directives(directives), header_macros(header_macros),
                  main_macros(main_macros),
                  place_reporter(preprocessor.getSourceManager(), place_scratch, catalog,
                                 preprocessor.getLangOpts().CPlusPlus ? RuleLanguage::CPlusPlus
                                                                      : RuleLanguage::C,
                                 preprocessor.getLangOpts())
            {
            }

            // The header half is handed over at the end of the main file; a unit a fatal
            // error stopped before then still hands over what it had, so that the uses
            // it did see are not lost and its definitions are not all taken as unused.
            ~PreprocessorRules() override
            {
                hand_over_header_macros();
            }

        public:
            // Every project file the unit enters, for the rules that read a file's text
            // as written rather than as the preprocessor hands it over.
            void FileChanged(clang::SourceLocation loc, FileChangeReason reason,
                             clang::SrcMgr::CharacteristicKind file_type,
                             clang::FileID                     previous) override;

            // Where each conditional of a project file opens and closes, for the half of
            // Rule 20.14 that is decided once the unit has been read.
            void Endif(clang::SourceLocation location,
                       clang::SourceLocation if_location) override;

            void InclusionDirective(clang::SourceLocation hash_location,
                                    const clang::Token&   include_token,
                                    llvm::StringRef file_name, bool is_angled,
                                    clang::CharSourceRange      file_name_range,
                                    clang::OptionalFileEntryRef file,
                                    llvm::StringRef search_path, llvm::StringRef relative_path,
                                    const clang::Module* suggested_module, bool module_imported,
                                    clang::SrcMgr::CharacteristicKind file_type) override;

            void check_constant_assert(const clang::Token&     macro_name_token,
                                       const clang::MacroArgs* args);

            // R159 (21.12) — a macro the floating-point environment header defines.
            void check_fenv_macro(const clang::Token&           macro_name_token,
                                  const clang::MacroDefinition& definition);

            void check_function_like_macro(const clang::Token&     name_token,
                                           const clang::MacroInfo* info);
            void check_undef_same_file(const clang::Token&           name_token,
                                       const clang::MacroDefinition& definition);
            void PragmaDirective(clang::SourceLocation       location,
                                 clang::PragmaIntroducerKind introducer) override;

            void MacroExpands(const clang::Token&           macro_name_token,
                              const clang::MacroDefinition& definition,
                              clang::SourceRange range, const clang::MacroArgs* args) override;

            void MacroDefined(const clang::Token&          macro_name_token,
                              const clang::MacroDirective* directive) override;

            void MacroUndefined(const clang::Token&           macro_name_token,
                                const clang::MacroDefinition& definition,
                                const clang::MacroDirective*  undefinition) override;

            void SourceRangeSkipped(clang::SourceRange    range,
                                    clang::SourceLocation endif_location) override;

            void If(clang::SourceLocation location, clang::SourceRange condition_range,
                    ConditionValueKind value) override;

            void Elif(clang::SourceLocation location, clang::SourceRange condition_range,
                      ConditionValueKind value, clang::SourceLocation if_location) override;

            void EndOfMainFile() override;

            // The -Wundef-prefix warnings the diagnostic surface recorded as owed to
            // the build, issued once the expression that raised them is evaluated.
            void issue_owed_warnings();

            // Rule 2.5 counts a macro as used when it is expanded, removed, or merely
            // *tested*. The amplification names #undef explicitly; the conditional
            // forms are covered because a feature switch exists precisely to be asked
            // about, and an include guard is never expanded at all.
            void Ifdef(clang::SourceLocation location, const clang::Token& macro_name_token,
                       const clang::MacroDefinition& definition) override;
            void Ifndef(clang::SourceLocation location, const clang::Token& macro_name_token,
                        const clang::MacroDefinition& definition) override;
            void Elifdef(clang::SourceLocation location, const clang::Token& macro_name_token,
                         const clang::MacroDefinition& definition) override;
            void Elifndef(clang::SourceLocation location, const clang::Token& macro_name_token,
                          const clang::MacroDefinition& definition) override;
            void Defined(const clang::Token&           macro_name_token,
                         const clang::MacroDefinition& definition,
                         clang::SourceRange            range) override;

            // clang::CommentHandler. A comment is neither a token nor a directive: it is
            // removed in translation phase 3 and nothing downstream remembers it, so
            // chapter 3 needs this surface and nothing else can serve it. Returning
            // false means no tokens were pushed back into the stream.
            bool HandleComment(clang::Preprocessor& preprocessor,
                               clang::SourceRange   range) override;

        private:
            /*
             *   A user header this unit included, together with the include directive
             *   *in the main file* that led to it — directly, or through a chain of
             *   headers. Findings about the header are reported there, so they stay in
             *   the file being analysed and cannot repeat once per translation unit.
             */
            struct IncludedHeader
            {
                clang::FileEntryRef   file;
                std::string           written_name;
                clang::SourceLocation include_site;
            };

            /*
             *   One macro identifier currently in force: either a macro's own name, or
             *   the name of a parameter of a function-like macro. Rule 5.4 compares a new
             *   macro's name against both kinds, so the two are held together and told
             *   apart by whether an owner is recorded.
             */
            struct MacroIdentifier
            {
                std::string name;  // the identifier as written
                std::string owner; // the macro a parameter belongs to; empty for a name
            };

            /*
             *   A name beside a macro parameter that let Rule 20.7 read the parameter as
             *   a type or a declarator, while no macro held the name. Should the name
             *   become an operator macro before the macro is expanded, the parameter is
             *   an operand after all.
             */
            struct PendingNeighbour
            {
                const clang::IdentifierInfo* neighbour = nullptr;
                const clang::IdentifierInfo* parameter = nullptr;
            };

            /*
             *   What a definition says about Rule 20.7 before it is expanded: the
             *   parameters it uses as an expression with no delimiter on one side, each
             *   once, in the order the replacement list first uses them, and the names
             *   that may yet turn a parameter into one (PendingNeighbour).
             */
            struct DelimiterReading
            {
                std::vector<const clang::IdentifierInfo*> undelimited;
                std::vector<PendingNeighbour>             pending;
            };

        private:
            // --- Chapter 21 (Standard libraries)
            static std::string banned_header_message(std::string_view name, const char* advice);
            static std::string banned_macro_message(std::string_view name, const char* advice);

            // --- Chapter 20 (Preprocessing directives)
            void check_header_name(llvm::StringRef       file_name,
                                   clang::SourceLocation hash_location);
            void note_inclusion(llvm::StringRef file_name, clang::SourceLocation hash_location,
                                clang::OptionalFileEntryRef       file,
                                clang::SrcMgr::CharacteristicKind file_type);
            void check_include_guards();
            void check_macro_name(const clang::Token& macro_name_token);
            void check_macro_operators(const clang::Token&     macro_name_token,
                                       const clang::MacroInfo* info);
            bool is_reserved_macro_name(llvm::StringRef name) const;
            void check_condition_value(clang::SourceRange    condition_range,
                                       clang::SourceLocation location,
                                       ConditionValueKind    value);
            void check_macro_argument_directives(const clang::Token&     macro_name_token,
                                                 clang::SourceRange      range,
                                                 const clang::MacroInfo* info);
            void check_include_position(clang::SourceLocation hash_location);
            void check_trigraphs();
            static bool        is_trigraph_tail(char c);
            void               check_skipped_directives(clang::SourceRange range);
            void               check_skipped_comments(clang::SourceRange range);
            uint32_t           first_code_offset(clang::FileID file);
            static bool        is_directive_name(llvm::StringRef name);
            void               check_orphan_branches();
            static std::string orphan_branch_message();

            // --- Chapter 7, in a controlling expression
            void check_condition_literals(clang::SourceRange    condition_range,
                                          clang::SourceLocation location,
                                          ConditionValueKind    value);
            void
            check_condition_literal_tokens(llvm::ArrayRef<clang::Token> tokens, bool in_macro,
                                           std::unordered_set<const clang::MacroInfo*>& visited,
                                           uint32_t                                     depth);
            void check_condition_constant(const clang::Token& token);

            // --- Chapter 20, on the replacement list
            void        check_parameter_delimiters(const clang::Token&     macro_name_token,
                                                   const clang::MacroInfo* info);
            static bool is_declaration_specifier(const clang::Token& token);
            static bool names_a_pointer_type(llvm::ArrayRef<clang::Token> tokens,
                                             std::size_t                  index);
            static bool is_operator_position(llvm::ArrayRef<clang::Token> tokens,
                                             std::size_t                  index);
            static bool follows_typeof(llvm::ArrayRef<clang::Token> tokens, std::size_t index);
            static std::size_t group_opening(llvm::ArrayRef<clang::Token> tokens,
                                             std::size_t                  close);
            static bool        follows_attribute(llvm::ArrayRef<clang::Token> tokens,
                                                 std::size_t                  index);
            static bool        is_specifier_group(const clang::Token& token);
            static bool        is_type_qualifier(const clang::Token& token);
            bool               declared_after_pointer(llvm::ArrayRef<clang::Token> tokens,
                                                      std::size_t                  index) const;
            bool opens_a_type(llvm::ArrayRef<clang::Token> tokens, std::size_t end) const;
            bool names_an_operator_macro(const clang::IdentifierInfo* identifier) const;
            void note_pending_neighbour(const clang::MacroInfo*        info,
                                        const clang::Token&            neighbour,
                                        const clang::Token&            parameter,
                                        std::vector<PendingNeighbour>& pending);
            void        check_argument_delimiters(const clang::Token&     macro_name_token,
                                                  const clang::MacroInfo* info,
                                                  const clang::MacroArgs* args);
            static bool argument_needs_delimiting(const clang::Token* tokens);
            static bool        is_left_delimiter(const clang::Token& token);
            static bool        is_right_delimiter(const clang::Token& token);
            static std::string undelimited_argument_message(llvm::StringRef parameter,
                                                            llvm::StringRef macro);

            // --- Chapter 23 (Generic selections), on the replacement list
            void check_generic_argument_uses(const clang::MacroInfo* info);
            void check_generic_selection(const clang::MacroInfo* info, std::size_t generic);
            static std::size_t matching_paren(llvm::ArrayRef<clang::Token> tokens,
                                              std::size_t                  open);
            static std::vector<std::pair<std::size_t, std::size_t>>
                        split_at_commas(llvm::ArrayRef<clang::Token> tokens, std::size_t open,
                                        std::size_t close);
            static bool association_result(llvm::ArrayRef<clang::Token> tokens,
                                           std::size_t begin, std::size_t end,
                                           std::size_t& result_begin);
            static bool defers_evaluation(llvm::ArrayRef<clang::Token> tokens);
            static uint32_t    count_parameter(llvm::ArrayRef<clang::Token> tokens,
                                               const clang::IdentifierInfo* parameter);
            static std::string generic_inconsistent_message(llvm::StringRef parameter);
            static std::string generic_repeated_message(llvm::StringRef parameter,
                                                        uint32_t        times);

            // --- Chapter 1 (Standard C environment)
            void check_obsolescent_macro(const clang::Token& macro_name_token, bool defining);
            void check_bounds_checking_request(const clang::Token&     macro_name_token,
                                               const clang::MacroInfo* info);
            static std::string bounds_checking_request_message();
            static std::string obsolescent_macro_message(llvm::StringRef name);
            static std::string obsolescent_boolean_message(llvm::StringRef name);

            // --- Chapter 2 (Unused code)
            void               note_macro_use(const clang::Token& macro_name_token);
            void               check_unused_macros();
            void               record_header_macro(const clang::Token& macro_name_token);
            void               hand_over_header_macros();
            static std::string unused_macro_message(const std::string& name);

            // --- Chapter 3 (Comments)
            void check_comment_openers(llvm::StringRef text, clang::SourceLocation start,
                                       bool block);
            void check_comment_splicing(llvm::StringRef text, clang::SourceLocation start);
            static std::string comment_opener_message(bool block);
            static std::string comment_splice_message();

            // --- Chapter 5 (Identifiers)
            void check_macro_distinct(const clang::Token&     macro_name_token,
                                      const clang::MacroInfo* info);
            void record_macro_identifiers(llvm::StringRef name, const clang::MacroInfo* info);
            void forget_macro_identifiers(llvm::StringRef name, const clang::MacroInfo* info);
            bool is_project_macro(clang::SourceLocation location) const;
            void remember(llvm::StringRef name, llvm::StringRef owner);
            void forget(llvm::StringRef name, llvm::StringRef owner);
            const MacroIdentifier* find_clash(llvm::StringRef name) const;
            std::string            significant_prefix(llvm::StringRef name) const;

            // --- Chapter 7 (Literals and constants)
            void        check_integer_constant_macro(const clang::Token&     macro_name_token,
                                                     const clang::MacroArgs* args);
            static bool parse_integer_constant_macro(llvm::StringRef name, bool& is_signed,
                                                     uint32_t& width);

            // --- The token layer.
            //
            //     Some guidelines are about the *tokens* a directive is written from,
            //     which neither the syntax tree nor the callbacks hand over: the tree is
            //     built long after the directive is gone, and a callback reports that a
            //     directive was seen without saying what it contained. Re-lexing the
            //     range the callback does give recovers exactly that.
            std::vector<clang::Token> tokens_in(clang::SourceRange range) const;

            // R439 (C++ 19.1.1) — the form of the 'defined' operator, and the macro
            // expansion that must not produce one. C++-only: MISRA C states no
            // counterpart, so nothing here goes through twin().
            // R318 (C++ 5.10.1) — the form of a macro name.
            void check_macro_identifier_form(const clang::Token& name_token);

            // R448 (C++ 19.3.4) — parentheses around what a macro argument brings in.
            static std::vector<bool> mixed_operator_parameters(const clang::MacroInfo* info);
            static bool              argument_is_macro_expandable(const clang::Token* tokens);
            void        check_mixed_parameter_expansion(const clang::MacroInfo* info,
                                                        const clang::MacroArgs* args);
            void        check_macro_argument_parentheses(const clang::Token&     macro_name_token,
                                                         const clang::MacroInfo* info,
                                                         const clang::MacroArgs* args);
            static bool parameter_is_guarded(const clang::MacroInfo*      info,
                                             const clang::IdentifierInfo* parameter);
            static bool argument_has_top_level_operator(const clang::Token* tokens);
            static bool is_critical_operator(clang::tok::TokenKind kind);

            void               check_defined_operator(clang::SourceRange    condition_range,
                                                      clang::SourceLocation location);
            std::size_t        check_defined_form(const std::vector<clang::Token>& tokens,
                                                  std::size_t                      defined_index);
            bool               macro_yields_defined(const clang::IdentifierInfo* identifier,
                                                    uint32_t                     depth) const;
            static std::string expanded_defined_message(llvm::StringRef name);
            static std::string condition_value_message(uint64_t bits, bool is_unsigned);
            static std::string macro_argument_directive_message();
            static std::string include_position_message();
            static std::string trigraph_message();
            static std::string invalid_directive_message();
            static std::string constant_macro_form_message(llvm::StringRef name);
            static std::string constant_macro_range_message(llvm::StringRef name);
            static std::string small_constant_macro_message(llvm::StringRef name);

            static std::string header_name_message();
            static std::string include_guard_message(const std::string& name);
            static std::string duplicate_guard_message(const std::string& name,
                                                       const std::string& other,
                                                       llvm::StringRef    identifier);
            static std::string keyword_macro_message(llvm::StringRef name);
            static std::string undef_message();
            static std::string reserved_macro_message(llvm::StringRef name);
            std::string        macro_name_clash_message(llvm::StringRef        name,
                                                        const MacroIdentifier& other) const;
            std::string        macro_parameter_clash_message(llvm::StringRef macro,
                                                             llvm::StringRef first,
                                                             llvm::StringRef second) const;
            static std::string hash_operator_message();
            static std::string hash_then_paste_message();
            static std::string mixed_parameter_message(llvm::StringRef name);

            // Dir 4.10's guard another header took -- see note_taken_guard.
            void        note_taken_guard(clang::SourceLocation        directive,
                                         const clang::IdentifierInfo* guard);
            bool        opens_its_file(clang::SourceLocation directive);
            bool        closes_its_file(clang::SourceLocation directive);
            bool        guards_its_file(const clang::MacroInfo* macro, llvm::StringRef name);
            std::string defining_file_name(const clang::MacroInfo* macro) const;

            bool in_main_file(clang::SourceLocation location) const;
            bool in_project_file(clang::SourceLocation location) const;

            // The ID to report for a guideline both standards state identically — the
            // same arrangement as RuleVisitor::twin on the AST layer, and this layer is
            // where most of them are: directives, includes and macros are the same
            // construct in C and C++, so ten of chapter 19's rules are chapter 20's
            // detectors reporting a different ID. RuleReporter's language gate is the
            // backstop; only rules whose requirement is genuinely identical go through
            // here.
            const char* twin(const char* c_id, const char* cpp_id) const
            {
                return lang_options.CPlusPlus ? cpp_id : c_id;
            }

        private:
            clang::Preprocessor&      preprocessor;
            clang::SourceManager&     source_manager;
            const clang::LangOptions& lang_options;
            RuleReporter              reporter;

            // What this layer hands on to the AST layer. Written only here; Rule 5.5
            // reads it once the unit is parsed.
            MacroFacts& macros;

            // What the diagnostic surface recorded for this layer to decide: the orphaned
            // branches read once, at the end of the unit, when every diagnostic of the
            // unit has arrived; the warnings owed to the build drained after each
            // controlling expression has been evaluated.
            DirectiveDiagnostics& directives;

            // Rule 2.5's header half, for the whole program: null unless the run asked
            // for --unused-header-macros, and then filled by record_header_macro and at
            // the end of the unit.
            HeaderMacroFacts* header_macros;
            bool              header_macros_handed_over = false;

            // Rule 2.5 for the main file, when the database compiles this file more
            // than once: null on every other unit, which answers for its own macros
            // here as it always has. Set, the macros this command leaves unused are
            // handed over with every name it used, and the analyser answers them once
            // for the file, over all of its commands (check_unused_macros).
            MainMacroCandidates* main_macros;

            // A second reporter, never read for its findings: it is how a place --
            // a header definition's, or a main-file macro's this unit may not report
            // itself -- is worked out, through the very path a finding takes (the
            // system-header and virtual-buffer gates, the spelling of the file, the
            // language gate), into a list emptied each time.
            Violations   place_scratch;
            RuleReporter place_reporter;

            // Every file this unit included, keyed by the file's unique id, mapped to
            // the main-file include directive that led to it. Built as the includes are
            // seen, so a header reached through other headers can still be attributed
            // to a line in the file being analysed.
            std::unordered_map<uint32_t, clang::SourceLocation> include_roots;
            std::vector<IncludedHeader>                         project_headers;

            // Dir 4.10's second failure, seen from the header it costs: a project
            // header whose opening #ifndef or #if !defined tested a guard another file
            // had already defined, so that the whole header was skipped the first time
            // it was read. Keyed by the file's unique id; the guard and the file that
            // defined it.
            std::unordered_map<uint32_t, std::pair<std::string, std::string>> taken_guards;

            // Where each file's first token that is not part of a directive sits, keyed
            // by the FileID. Computed once per file, on the first include in it that
            // needs it, by raw-lexing the file -- so Rule 20.1 costs one pass per file
            // rather than one per include.
            std::unordered_map<uint32_t, uint32_t> code_offsets;

            // Rule 20.7's reading of each definition, for its expansions to judge
            // (check_argument_delimiters): the parameters it uses undelimited as an
            // expression, and those it lets pass only because a name beside them is no
            // macro yet. Kept only for a definition that has either.
            std::unordered_map<const clang::MacroInfo*, DelimiterReading> delimiter_readings;

            // Every project file the unit read, once each however often it was entered:
            // the FileID of its first entry, and the unique ids already recorded.
            std::vector<clang::FileID>   project_files;
            std::unordered_set<uint32_t> project_file_uids;

            // Every conditional a project file both opened and closed, as the offsets
            // of its #if and its #endif, keyed by the FileID.
            std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>>
                closed_conditionals;

            // Every macro identifier currently in force, keyed by its *significant*
            // prefix so that two names the implementation could confuse land in the same
            // bucket. Kept for the whole unit rather than the main file alone: a macro a
            // project header defines is in force where the main file defines its own, and
            // Rule 5.4 asks about the macros that are defined, not about where they came
            // from. Maintained as definitions arrive and depart, so a #define costs one
            // insertion rather than a walk over every macro the preprocessor knows.
            std::unordered_map<std::string, std::vector<MacroIdentifier>> macro_identifiers;

            // Rule 2.5. Every macro this file defines, with where it was defined, and
            // every macro name the unit made any use of. A name may be defined more
            // than once, so the locations are kept per definition; the finding is
            // reported at each definition that nothing ever asked for.
            std::vector<std::pair<std::string, clang::SourceLocation>> defined_macros;
            std::unordered_set<std::string>                            used_macros;
        };

        // R151 / R152 / R157 / R158 / R159 — a standard header that chapter 21 forbids
        // including, and R015 — <stdarg.h>, which Rule 17.1 forbids since C:2025. The name is
        // matched exactly as written, and only when the directive actually resolved to a system
        // header: a project file of its own called "time.h" is not the standard header the rule
        // is about.
        void PreprocessorRules::InclusionDirective(
            clang::SourceLocation hash_location, const clang::Token& include_token,
            llvm::StringRef file_name, bool is_angled, clang::CharSourceRange file_name_range,
            clang::OptionalFileEntryRef file, llvm::StringRef search_path,
            llvm::StringRef relative_path, const clang::Module* suggested_module,
            bool module_imported, clang::SrcMgr::CharacteristicKind file_type)
        {
            static_cast<void>(include_token);
            static_cast<void>(is_angled);
            static_cast<void>(file_name_range);
            static_cast<void>(file);
            static_cast<void>(search_path);
            static_cast<void>(relative_path);
            static_cast<void>(suggested_module);
            static_cast<void>(module_imported);

            check_header_name(file_name, hash_location);
            check_include_position(hash_location);
            note_inclusion(file_name, hash_location, file, file_type);

            if (file_type == clang::SrcMgr::C_User)
            {
                return; // a project header, whatever it happens to be called
            }

            const BannedLibraryHeader* banned =
                lookup_banned_header(std::string_view(file_name.data(), file_name.size()));
            if (banned == nullptr)
            {
                return;
            }

            const char* rule_id = library_rule_for(*banned, lang_options.CPlusPlus);
            if (rule_id == nullptr)
            {
                return; // this language's rule set does not forbid the header
            }

            reporter.report(rule_id, hash_location,
                            banned_header_message(banned->name, banned->advice));
        }

        // The "no macro with one of these names shall be expanded" clause that runs
        // through chapter 21. It catches what the AST layer structurally cannot: a
        // macro that stands in for a forbidden function (#define malloc my_alloc), and
        // the library facilities that are macros by definition — setjmp among them.
        // R463 · MISRA C++:2023 Rule 22.3.1 — the assert macro must not be given a
        // condition that is already known at compile time. static_assert checks the
        // same thing during translation, cannot be switched off by a build setting, and
        // needs no run-time handling.
        //
        // This is answered from the argument *tokens* rather than from the syntax tree,
        // because what assert expands to is not portable: under the MSVC UCRT the
        // condition ends up buried in a call to _wassert, and other implementations
        // differ again. The tokens as written are the same everywhere.
        //
        // The test is deliberately conservative: an argument built only from literals
        // and operators is a constant expression, and anything containing an identifier
        // is assumed not to be. That misses the constant cases that need semantic
        // evaluation — assert( sizeof( T) > 0 ), or a constexpr variable — which is a
        // deliberate narrowing, and it is the direction that keeps a
        // false positive off ordinary run-time assertions.
        //
        // assert( false ), with or without a message, is the rule's own exception: it
        // marks a path that should not be reachable.
        void PreprocessorRules::check_constant_assert(const clang::Token&     macro_name_token,
                                                      const clang::MacroArgs* args)
        {
            if (!lang_options.CPlusPlus || (args == nullptr))
            {
                return;
            }

            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if ((identifier == nullptr) || (identifier->getName() != "assert"))
            {
                return;
            }

            if (args->getNumMacroArguments() == 0U)
            {
                return;
            }

            const clang::Token* token   = args->getUnexpArgument(0U);
            bool                literal = false;

            for (; (token != nullptr) && (token->isNot(clang::tok::eof)); ++token)
            {
                if (token->is(clang::tok::kw_false))
                {
                    return; // assert( false) — the permitted exception
                }

                if (token->isOneOf(clang::tok::numeric_constant, clang::tok::char_constant,
                                   clang::tok::kw_true))
                {
                    literal = true;
                    continue;
                }

                if (token->is(clang::tok::string_literal))
                {
                    continue; // a message joined to the condition
                }

                if (token->isAnyIdentifier() ||
                    token->isOneOf(clang::tok::kw_sizeof, clang::tok::kw_alignof))
                {
                    return; // needs the value of something: not decidably constant here
                }
            }

            if (!literal)
            {
                return;
            }

            reporter.report("R463", macro_name_token.getLocation(),
                            "The condition given to assert is a constant expression, so it "
                            "is already known at compile time. static_assert checks it "
                            "during translation, cannot be disabled by a build setting, "
                            "and needs no run-time handling.");
        }

        // R159 · MISRA C:2025 Rule 21.12 — the macros of <fenv.h> are among the features of
        // that header the rule forbids, and FE_DIVBYZERO is in the standard's own
        // example beside the call it is given to. Recognised by the header that defines
        // the macro (in_standard_fenv_header), never by its name, and reported where it
        // is expanded -- unless a standard header's own macro expanded it, which is not
        // this code's doing.
        void PreprocessorRules::check_fenv_macro(const clang::Token&           macro_name_token,
                                                 const clang::MacroDefinition& definition)
        {
            const clang::MacroInfo* info = definition.getMacroInfo();

            if (lang_options.CPlusPlus || (info == nullptr) ||
                !in_standard_fenv_header(source_manager, info->getDefinitionLoc()) ||
                source_manager.isInSystemMacro(macro_name_token.getLocation()))
            {
                return;
            }

            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();

            reporter.report("R159", macro_name_token.getLocation(),
                            "'" +
                                ((identifier != nullptr) ? identifier->getName().str()
                                                         : std::string("this macro")) +
                                "' is one of the floating-point environment's features, and "
                                "none of them may be used: the status flags are unspecified "
                                "in several cases and the environment means something only "
                                "in a mode most compilers do not enable.");
        }

        // R436 · MISRA C++:2023 Rule 19.0.2 — a function-like macro must not be
        // defined. A function does everything such a macro does and more: its arguments
        // and result are type-checked, each argument is evaluated once, its name obeys
        // the scoping rules, it can be overloaded and templated, its address can be
        // taken, a constexpr one serves where a compile-time constant is required, and
        // a debugger can step into it.
        //
        // The exception is for what a function cannot do: expand __LINE__, __FILE__ or
        // __func__, which must be evaluated at the call site, or use the stringize and
        // token-paste operators.
        //
        // MISRA C's Dir 4.9 resembles this and is *not* the same rule — it asks whether
        // a function would have served, which is a judgement, and the user declined a
        // detector for it. This one is absolute and decidable.
        void PreprocessorRules::check_function_like_macro(const clang::Token&     name_token,
                                                          const clang::MacroInfo* info)
        {
            if (!lang_options.CPlusPlus || (info == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            for (const clang::Token& token : info->tokens())
            {
                if (token.isOneOf(clang::tok::hash, clang::tok::hashhash))
                {
                    return; // the operators a function has no equivalent for
                }

                const clang::IdentifierInfo* identifier = token.getIdentifierInfo();
                if (identifier == nullptr)
                {
                    continue;
                }

                const llvm::StringRef spelled = identifier->getName();
                if ((spelled == "__LINE__") || (spelled == "__FILE__") ||
                    (spelled == "__func__"))
                {
                    return; // must be evaluated where the macro is written
                }
            }

            reporter.report("R436", name_token.getLocation(),
                            "This defines a function-like macro. A function checks its "
                            "argument and result types, evaluates each argument once, obeys "
                            "the scoping rules, can be overloaded and templated, and can be "
                            "stepped into — an inline or constexpr one costs nothing for "
                            "it.");
        }

        // R438 · MISRA C++:2023 Rule 19.0.4 — #undef should release only a macro defined
        // earlier in the same file. Macros do not follow the scoping rules, so releasing
        // a name defined elsewhere leaves a reader unable to say whether a macro is in
        // force at any given point. Defining, using and immediately releasing a macro is
        // a useful idiom, and confining the release to the same file is what keeps that
        // idiom from becoming the confusing case.
        //
        // Note this is *not* MISRA C's Rule 20.5, which forbids #undef outright: the C++
        // rule permits exactly the case the C one does not, so the two are separate
        // detectors rather than one reported twice.
        void PreprocessorRules::check_undef_same_file(const clang::Token&           name_token,
                                                      const clang::MacroDefinition& definition)
        {
            if (!lang_options.CPlusPlus)
            {
                return;
            }

            const clang::MacroInfo* info = definition.getMacroInfo();
            if (info == nullptr)
            {
                return; // releasing a name that was never defined is Rule 20.x's business
            }

            const clang::SourceLocation defined_at =
                source_manager.getExpansionLoc(info->getDefinitionLoc());
            const clang::SourceLocation undefined_at =
                source_manager.getExpansionLoc(name_token.getLocation());

            if (defined_at.isInvalid() || undefined_at.isInvalid())
            {
                return;
            }

            if (source_manager.getFileID(defined_at) == source_manager.getFileID(undefined_at))
            {
                return; // defined and released in one file: the permitted idiom
            }

            reporter.report("R438", name_token.getLocation(),
                            "This releases a macro that was defined in another file. A macro "
                            "obeys no scoping rules, so taking one out of force from "
                            "somewhere other than where it was put in leaves a reader unable "
                            "to say what is defined at any given point.");
        }

        // R450 · MISRA C++:2023 Rule 19.6.1 — the #pragma directive and the _Pragma
        // operator. Every effect they have is implementation-defined by construction —
        // that is what they are for — so code using one means something only to the
        // toolchain it was written against, and an implementation that does not
        // recognise it may ignore it silently.
        void PreprocessorRules::PragmaDirective(clang::SourceLocation       location,
                                                clang::PragmaIntroducerKind introducer)
        {
            static_cast<void>(introducer);

            if (!lang_options.CPlusPlus)
            {
                return;
            }

            reporter.report("R450", location,
                            "This is a pragma. What it does is implementation-defined by "
                            "construction, so it means something only to the toolchain it "
                            "was written against — and one that does not recognise it may "
                            "ignore it without saying so.");
        }

        void PreprocessorRules::MacroExpands(const clang::Token&           macro_name_token,
                                             const clang::MacroDefinition& definition,
                                             clang::SourceRange            range,
                                             const clang::MacroArgs*       args)
        {
            // R055 (2.5) — the plainest kind of use there is.
            note_macro_use(macro_name_token);

            // R448 (C++ 19.3.4) — an argument carrying an operator into a parameter the
            // macro does not parenthesise. Asked here rather than at the definition,
            // because the C++ rule constrains the pair rather than the definition alone.
            check_macro_argument_parentheses(macro_name_token, definition.getMacroInfo(), args);

            // R146 (20.12) — a parameter used both as an operand of # / ## and
            // ordinarily, where the argument is itself subject to further replacement.
            check_mixed_parameter_expansion(definition.getMacroInfo(), args);

            // R141 (20.7) — an argument that is an expression, passed for a parameter
            // the definition uses undelimited. Judged here, where the expansion is,
            // since the rule is about the fully expanded macro.
            check_argument_delimiters(macro_name_token, definition.getMacroInfo(), args);

            // R140 (20.6) — the invocation's range is re-lexed, since the directive's own
            // tokens have already been consumed by the time the arguments arrive.
            check_macro_argument_directives(macro_name_token, range, definition.getMacroInfo());

            // Chapter 7: R080 (7.5) and R081 (7.6) — the <stdint.h> integer constant
            // macros, judged from the macro's name and its argument tokens.
            check_integer_constant_macro(macro_name_token, args);

            // R463 · MISRA C++:2023 Rule 22.3.1 — assert given a constant expression.
            check_constant_assert(macro_name_token, args);

            // R159 (21.12) — FE_DIVBYZERO and the rest of what <fenv.h> defines.
            check_fenv_macro(macro_name_token, definition);

            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if (identifier == nullptr)
            {
                return;
            }

            const BannedLibraryFunction* banned = lookup_banned_function(
                std::string_view(identifier->getName().data(), identifier->getName().size()));
            if (banned == nullptr)
            {
                return;
            }

            if (source_manager.isInSystemMacro(macro_name_token.getLocation()))
            {
                // This expansion was triggered from inside a standard header's own
                // macro, not written here — the same reasoning that keeps the assert
                // macro from being reported as a use of abort. A macro the project
                // defines is reported, at the line that expands it.
                return;
            }

            // Reported where it is expanded, in any file the project owns; the reporter
            // drops an expansion that lands in a system header.
            const char* rule_id = library_rule_for(*banned, lang_options.CPlusPlus);
            if (rule_id == nullptr)
            {
                return; // this language's rule set does not forbid the name
            }

            reporter.report(rule_id, macro_name_token.getLocation(),
                            banned_macro_message(banned->name, banned->advice));
        }

        // R136 · MISRA C:2025 Rule 20.2 — a header name must not contain a quote, an
        // apostrophe, a backslash, or a sequence that opens a comment: the behaviour of
        // such a name is undefined. The backslash matters most in practice, since it is
        // not an escape here and a path written in the Windows style is not portable.
        //
        // R137 (Rule 20.3, the form of what follows the directive) is NOT answered here
        // any more, and the reason is worth keeping. The rule applies after macro
        // replacement, and this callback runs only once the preprocessor has replaced
        // the macros and matched the result against the two forms the language defines
        // -- so a directive that reaches it already begins with a header name. What is
        // left of the rule is what the preprocessor says on the way: that no header
        // name followed at all, or that something followed it. Both are diagnostics,
        // and rules_diagnostics.cpp reads them. The token layer used to follow the
        // expansion itself, through a chain of one-token macros only, and reported a
        // macro leaving an angled name behind -- one of the two permitted forms.
        void PreprocessorRules::check_header_name(llvm::StringRef       file_name,
                                                  clang::SourceLocation hash_location)
        {
            if (file_name.contains('\'') || file_name.contains('"') ||
                file_name.contains('\\') || file_name.contains("/*") ||
                file_name.contains("//"))
            {
                reporter.report(twin("R136", "R444"), hash_location, header_name_message());
            }
        }

        // Records one inclusion for R210 (Dir 4.10). Two things are kept: the main-file
        // include directive that ultimately caused this file to be read — directly, or
        // through a chain of headers — and, for a project header, the header itself.
        // Attributing every finding to a line in the file being analysed keeps the
        // single-translation-unit model intact and stops one unguarded header from
        // being reported once per translation unit that includes it.
        void PreprocessorRules::note_inclusion(llvm::StringRef                   file_name,
                                               clang::SourceLocation             hash_location,
                                               clang::OptionalFileEntryRef       file,
                                               clang::SrcMgr::CharacteristicKind file_type)
        {
            if (!file.has_value())
            {
                return; // the header could not be found; the compiler will say so
            }

            clang::SourceLocation root = hash_location;
            if (!in_main_file(hash_location))
            {
                // The directive was written in another file: attribute it to whatever
                // main-file include brought that file in.
                const clang::OptionalFileEntryRef includer =
                    source_manager.getFileEntryRefForID(source_manager.getFileID(
                        source_manager.getExpansionLoc(hash_location)));
                if (!includer.has_value())
                {
                    return;
                }

                const auto known = include_roots.find(includer->getUID());
                if (known == include_roots.end())
                {
                    return; // reached from something outside this unit's include tree
                }
                root = known->second;
            }

            const uint32_t uid = file->getUID();
            if (include_roots.find(uid) != include_roots.end())
            {
                return; // already seen: the first inclusion is the one to report at
            }
            include_roots.emplace(uid, root);

            if (file_type == clang::SrcMgr::C_User)
            {
                project_headers.push_back(IncludedHeader{ *file, file_name.str(), root });
            }
        }

        void PreprocessorRules::EndOfMainFile()
        {
            check_include_guards();

            // Chapter 4: R062 (4.2) — a trigraph is replaced before anything else reads
            // the source, so the text has to be scanned as written.
            check_trigraphs();

            // Chapter 2: R055 (2.5) — only now is it known that nothing ever asked for
            // a macro. A use can appear anywhere after the definition, so the question
            // cannot be answered until the unit is finished; and only now is the unit's
            // every use known, for the header half the whole program answers.
            check_unused_macros();
            hand_over_header_macros();

            // R148 (20.14), the branch half — only now has every includer's #endif,
            // and every diagnostic of the unit, been seen.
            check_orphan_branches();

            // Nothing should be owed by now, each #if and #elif having settled its own;
            // anything left is the build's all the same.
            issue_owed_warnings();
        }

        void PreprocessorRules::FileChanged(clang::SourceLocation loc, FileChangeReason reason,
                                            clang::SrcMgr::CharacteristicKind file_type,
                                            clang::FileID                     previous)
        {
            static_cast<void>(file_type);
            static_cast<void>(previous);

            if ((reason != FileChangeReason::EnterFile) || !in_project_file(loc))
            {
                return;
            }

            const clang::FileID               file  = source_manager.getFileID(loc);
            const clang::OptionalFileEntryRef entry = source_manager.getFileEntryRefForID(file);

            if (entry.has_value() && project_file_uids.insert(entry->getUID()).second)
            {
                project_files.push_back(file);
            }
        }

        void PreprocessorRules::Endif(clang::SourceLocation location,
                                      clang::SourceLocation if_location)
        {
            if (!in_project_file(location) || if_location.isInvalid())
            {
                return;
            }

            const std::pair<clang::FileID, uint32_t> closed =
                source_manager.getDecomposedLoc(source_manager.getExpansionLoc(location));
            const std::pair<clang::FileID, uint32_t> opened =
                source_manager.getDecomposedLoc(source_manager.getExpansionLoc(if_location));

            if (closed.first != opened.first)
            {
                return; // the language keeps a conditional to one file; nothing to record
            }

            closed_conditionals[closed.first.getHashValue()].emplace_back(opened.second,
                                                                          closed.second);
        }

        // R148 · MISRA C:2025 Rule 20.14, the half the diagnostic surface cannot decide
        // alone: an #else or #elif written in a file that was included BETWEEN an #if
        // and its #endif, both in the including file.
        //
        // Clang keeps each file's conditionals to itself, so in that shape it reports
        // only that the branch has no #if -- which is exactly what it reports of an
        // #else with no #if anywhere, a plain syntax error that the declined Dir 2.1
        // covers and this rule does not. What separates the two is the includer: the
        // branch belongs to a conditional the includer had open at the #include and
        // went on to close itself. Where the includer never closes it, the compiler has
        // already reported that #if as unterminated, which is this rule's finding for
        // the construct, and a second one at the branch would report it twice.
        //
        // The finding is placed on the branch, which is the directive that sits in the
        // wrong file. MISRA C++ 19.1.2 names #else and #elif in its own title, so the
        // rule is a twin. A stray #endif in the included file is not asked about: in
        // every shape this layer can tell from the includer's directives it is the far
        // end of an #if left unterminated, which is already reported.
        void PreprocessorRules::check_orphan_branches()
        {
            clang::SourceLocation                         at;
            clang::SourceLocation                         include;
            std::pair<clang::FileID, uint32_t>            site;
            decltype(closed_conditionals)::const_iterator groups;

            for (const clang::SourceLocation& branch : directives.orphan_branches)
            {
                at = source_manager.getExpansionLoc(branch);
                if (!in_project_file(at))
                {
                    continue;
                }

                include = source_manager.getIncludeLoc(source_manager.getFileID(at));
                if (include.isInvalid())
                {
                    continue; // the main file, which nothing includes
                }

                site = source_manager.getDecomposedLoc(source_manager.getExpansionLoc(include));

                groups = closed_conditionals.find(site.first.getHashValue());
                if (groups == closed_conditionals.end())
                {
                    continue;
                }

                for (const std::pair<uint32_t, uint32_t>& group : groups->second)
                {
                    if ((group.first < site.second) && (site.second < group.second))
                    {
                        reporter.report(twin("R148", "R440"), at, orphan_branch_message());
                        break;
                    }
                }
            }
        }

        std::string PreprocessorRules::orphan_branch_message()
        {
            return "This branch belongs to a conditional that the including file opens "
                   "before its #include and closes after it. A conditional spread over two "
                   "files makes what is compiled depend on how they are included, and "
                   "neither file shows the construct whole -- keep every branch in the file "
                   "of its #if.";
        }

        // R210 · MISRA C:2025 Dir 4.10 — a header must be protected against being
        // included more than once, and the identifier that records the inclusion must
        // be unique across the project's headers.
        //
        // Clang already tracks the multiple-include optimization, so it can say whether
        // a file it has read is guarded — by a conditional wrapping the whole file, or
        // by a pragma. That answer is only complete once every file has been read,
        // which is why this runs at the end of the main file rather than per directive.
        //
        // Two headers sharing a guard identifier is the second, quieter failure: the
        // one included later is skipped in its entirety and its declarations simply go
        // missing, with nothing to report it. Within one unit that is directly visible,
        // in two shapes. Where both headers were read in full -- the second included
        // again after an #undef, or in another conditional -- both controlling macros
        // are known and compared. Where the second was skipped the first time it was
        // read, which is the ordinary case, Clang has no controlling macro for it at
        // all and calls it unguarded; the false guard that opened it is what says why
        // (note_taken_guard), and the finding names the header that took it.
        void PreprocessorRules::check_include_guards()
        {
            clang::HeaderSearch& header_search = preprocessor.getHeaderSearchInfo();
            std::unordered_map<std::string, std::string> guard_owner;
            const clang::IdentifierInfo*                 controlling = nullptr;
            size_t                                       index       = 0U;

            for (index = 0U; index < project_headers.size(); ++index)
            {
                const IncludedHeader& header = project_headers[index];

                if (!header_search.isFileMultipleIncludeGuarded(header.file))
                {
                    const auto taken = taken_guards.find(header.file.getUID());
                    if (taken != taken_guards.end())
                    {
                        reporter.report(twin("R210", "R442"), header.include_site,
                                        duplicate_guard_message(header.written_name,
                                                                taken->second.second,
                                                                taken->second.first));
                        continue;
                    }

                    reporter.report(twin("R210", "R442"), header.include_site,
                                    include_guard_message(header.written_name));
                    continue;
                }

                controlling = header_search.getFileInfo(header.file)
                                  .getControllingMacro(preprocessor.getExternalSource());
                if (controlling == nullptr)
                {
                    continue; // guarded by a pragma rather than by an identifier
                }

                const std::string identifier = controlling->getName().str();
                const auto        owner      = guard_owner.find(identifier);
                if (owner == guard_owner.end())
                {
                    guard_owner.emplace(identifier, header.written_name);
                }
                else if (owner->second != header.written_name)
                {
                    reporter.report(twin("R210", "R442"), header.include_site,
                                    duplicate_guard_message(header.written_name, owner->second,
                                                            controlling->getName()));
                }
            }
        }

        // R318 · MISRA C++:2023 Rule 5.10.1 — the part of the rule that is about macro
        // names, which exists nowhere but here: by the time there is a syntax tree the
        // macro name is gone.
        //
        // The rule adds one requirement for a macro on top of those it makes of every
        // identifier: **only upper-case letters, digits and underscore**. The reasons it
        // gives are about reading rather than about undefined behaviour — it is the
        // widely-held convention, and it is what lets a reader tell at a glance that a
        // name will be substituted before the compiler ever sees it, which changes what
        // the surrounding code means.
        //
        // The general clauses apply to a macro name too, and are checked here for the
        // same reason: no double underscore anywhere, and no leading underscore.
        //
        // C++-only. MISRA C Rule 20.15 and Rule 5.10 constrain a macro name as well, but
        // neither says anything about its character set, so this must not narrow them.
        void PreprocessorRules::check_macro_identifier_form(const clang::Token& name_token)
        {
            if (!lang_options.CPlusPlus)
            {
                return;
            }

            const clang::IdentifierInfo* identifier = name_token.getIdentifierInfo();
            if (identifier == nullptr)
            {
                return;
            }

            const llvm::StringRef name = identifier->getName();

            if (name.contains("__") || name.starts_with("_"))
            {
                reporter.report(
                    "R318", name_token.getLocation(),
                    "'" + name.str() +
                        "' is a macro name the language reserves to the implementation — "
                        "a leading underscore, or a double underscore anywhere in the "
                        "name. Colliding with a name the implementation already uses is "
                        "undefined behaviour, and a macro collides silently.");
                return;
            }

            for (const char character : name)
            {
                const bool permitted = ((character >= 'A') && (character <= 'Z')) ||
                                       ((character >= '0') && (character <= '9')) ||
                                       (character == '_');
                if (!permitted)
                {
                    reporter.report(
                        "R318", name_token.getLocation(),
                        "'" + name.str() +
                            "' is a macro name spelled with something other than "
                            "upper-case letters, digits and underscore. A macro is "
                            "substituted before the compiler sees the code, which changes "
                            "what the surrounding text means — the convention exists so "
                            "that a reader can tell at a glance that it will happen.");
                    return;
                }
            }
        }

        // R138 · MISRA C:2025 Rule 20.4 — a macro must not take the name of a keyword.
        // R139 · MISRA C:2025 Rule 20.5 — a definition must not be removed (#undef).
        // R144 / R145 / R146 · Rules 20.10 – 20.12 — the # and ## operators.
        // R149 · MISRA C:2025 Rule 20.15 — a reserved name must not be defined.
        // R066 · MISRA C:2025 Rule 5.4 — macro identifiers must be distinct.
        // R200 · MISRA C:2025 Rule 23.7 — a generic selection in a replacement list
        //        must expand the argument that selects it exactly once.
        void PreprocessorRules::MacroDefined(const clang::Token&          macro_name_token,
                                             const clang::MacroDirective* directive)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            const clang::MacroInfo*      info =
                (directive != nullptr) ? directive->getMacroInfo() : nullptr;
            const bool here    = in_main_file(macro_name_token.getLocation());
            const bool project = in_project_file(macro_name_token.getLocation());

            // Rule 5.4 compares against the macros that are *currently defined*, whichever
            // file defined them, so the bookkeeping runs for every definition -- and
            // since 2026-10-16 the definition is judged wherever the project wrote it, a
            // header included first or last alike. The check must precede the
            // recording, or the new name would be found to clash with itself.
            if (project)
            {
                check_macro_distinct(macro_name_token, info);
            }

            // Two C++ rules about the definition itself that have not been measured
            // beyond the main file yet, so they are still asked only there (see
            // in_main_file).
            if (here)
            {
                check_function_like_macro(macro_name_token, info);

                // R318 (C++ 5.10.1) — the clause that applies to a macro name and to
                // nothing else, so it can only be asked here.
                check_macro_identifier_form(macro_name_token);
            }

            if ((identifier != nullptr) && is_project_macro(macro_name_token.getLocation()))
            {
                record_macro_identifiers(identifier->getName(), info);

                // Rule 5.5's fact, and note what it is *not*: the table above tracks the
                // macros currently in force and a #undef takes a name back out of it,
                // while this one keeps every name the unit ever defined. 5.5 says so
                // outright — an identifier must differ from a macro name whether or not
                // that definition still stands where the identifier is declared.
                macros.defined_names.emplace(significant_prefix(identifier->getName()),
                                             identifier->getName().str());

                // Chapter 2's fact: every identifier this macro's replacement list
                // writes. A type or object named only here is still named in the
                // program, and cannot be deleted without breaking the macro.
                if (info != nullptr)
                {
                    for (const clang::Token& token : info->tokens())
                    {
                        const clang::IdentifierInfo* mentioned = token.getIdentifierInfo();
                        if (mentioned != nullptr)
                        {
                            macros.mentioned_names.insert(mentioned->getName().str());
                        }
                    }
                }
            }

            if (!project)
            {
                // Definitions from a system header or the predefines buffer are not
                // this translation unit's doing; stopping here also spares the
                // replacement-list scan for the thousands a standard header brings in.
                return;
            }

            // The rules about one definition: its name (R138, R149) and its
            // replacement list (R144, R145, R141). Each asks a question of the
            // directive alone, so it is asked wherever the project wrote one. Rule
            // 20.15 joined the others on 2026-10-17, the user's decision: until then
            // it read the main file only, a vendor header being where the underscore
            // names live -- a project answers vendor code with --no-report.
            check_macro_name(macro_name_token);

            if (info != nullptr)
            {
                check_macro_operators(macro_name_token, info);
                check_parameter_delimiters(macro_name_token, info);
            }

            if (!here)
            {
                // R055 · 2.5 over the program's headers, when the run asks for it.
                record_header_macro(macro_name_token);
                return;
            }

            if (identifier != nullptr)
            {
                // R055 · 2.5 — a candidate until something asks for it. Kept to the
                // main file on purpose: the rule is answered per unit, and a header's
                // macro that this unit happens not to use may be used by another --
                // which is why a header's macros are asked of the whole program, and
                // only under --unused-header-macros (record_header_macro).
                defined_macros.emplace_back(identifier->getName().str(),
                                            macro_name_token.getLocation());
            }

            check_obsolescent_macro(macro_name_token, true);
            check_bounds_checking_request(macro_name_token, info);

            if (info != nullptr)
            {
                check_generic_argument_uses(info);
            }
        }

        // R049 · MISRA C:2025 Rule 1.4 — the feature-test macro that asks an
        // implementation for the bounds-checking interfaces of the Standard's optional
        // annex. Defining it at all is a request for features the rule excludes, with one
        // exception the rule grants: defining it to zero, which is how those interfaces
        // are switched *off*, and is therefore the opposite of relying on them.
        //
        // The AST half of this rule is the use of one of the interfaces themselves, which
        // rides chapter 21's banned-identifier table — the mechanism is the same, and a
        // project's own function of one of those names is not the annex's.
        void
        PreprocessorRules::check_bounds_checking_request(const clang::Token& macro_name_token,
                                                         const clang::MacroInfo* info)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if ((identifier == nullptr) || (identifier->getName() != "__STDC_WANT_LIB_EXT1__"))
            {
                return;
            }

            // A single '0' token is the permitted spelling. Anything else — another value,
            // an expression, or nothing at all — asks for the interfaces.
            if ((info != nullptr) && (info->getNumTokens() == 1U))
            {
                const clang::Token& value = info->tokens()[0];

                if ((value.getKind() == clang::tok::numeric_constant) &&
                    (value.getLength() == 1U) && (*value.getLiteralData() == '0'))
                {
                    return;
                }
            }

            reporter.report("R049", macro_name_token.getLocation(),
                            bounds_checking_request_message());
        }

        std::string PreprocessorRules::bounds_checking_request_message()
        {
            return "This asks the implementation for the bounds-checking interfaces of the "
                   "Standard's optional annex. They are absent from most implementations "
                   "and are still changing, so a program that relies on them is neither "
                   "portable nor stable — define the macro as 0 to switch them off, or do "
                   "not define it.";
        }

        // R050 · MISRA C:2025 Rule 1.5 — the two Appendix F features that exist only
        // before there is a syntax tree, and that nothing else reports.
        //
        // ATOMIC_VAR_INIT was withdrawn in C18 and is obsolescent from C11; the macro
        // itself is the feature, so an expansion of it is the use. The ability to
        // undefine and then redefine bool, true and false is the other: <stdbool.h>
        // supplies them, and a program that takes them over is relying on something the
        // Standard has announced it may withdraw.
        //
        // Both are the project's own doing only. A standard header defining bool is the
        // implementation doing its job, which the main-file guard already keeps quiet.
        //
        // Neither is asked of C90, to which the rule does not apply -- and where 'bool',
        // 'true' and 'false' are names of the program's own, the edition having no
        // <stdbool.h>. Until 2026-10-17 a C90 unit defining them drew this finding.
        void PreprocessorRules::check_obsolescent_macro(const clang::Token& macro_name_token,
                                                        bool                defining)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if ((identifier == nullptr) || !lang_options.C99)
            {
                return;
            }

            const llvm::StringRef name = identifier->getName();

            if (defining && (name == "ATOMIC_VAR_INIT"))
            {
                reporter.report("R050", macro_name_token.getLocation(),
                                obsolescent_macro_message(name));
                return;
            }

            if ((name == "bool") || (name == "true") || (name == "false"))
            {
                reporter.report("R050", macro_name_token.getLocation(),
                                obsolescent_boolean_message(name));
            }
        }

        std::string PreprocessorRules::obsolescent_macro_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is among the features the C Standard has announced as obsolescent, "
                   "and it has already been withdrawn in a later edition. Initialise the "
                   "atomic object directly instead.";
        }

        std::string PreprocessorRules::obsolescent_boolean_message(llvm::StringRef name)
        {
            return "This takes over '" + name.str() +
                   "', which the standard header supplies. The C Standard lists the "
                   "ability to undefine and redefine the Boolean names among the features "
                   "it has announced as obsolescent, so a program relying on it is relying "
                   "on something that may be withdrawn.";
        }

        // R055 · MISRA C:2025 Rule 2.5 — a project should contain no unused macro
        // definitions.
        //
        // "Used" is wider than "expanded". The amplification says a #undef counts, and
        // the conditional directives are counted for the same reason: a feature switch
        // is defined precisely so that #ifdef can ask about it, and an include guard is
        // never expanded even once. Counting only expansions would report both, which
        // is the opposite of what the rule is for.
        void PreprocessorRules::note_macro_use(const clang::Token& macro_name_token)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if (identifier != nullptr)
            {
                used_macros.insert(identifier->getName().str());
            }
        }

        void PreprocessorRules::Ifdef(clang::SourceLocation         location,
                                      const clang::Token&           macro_name_token,
                                      const clang::MacroDefinition& definition)
        {
            static_cast<void>(location);
            static_cast<void>(definition);
            note_macro_use(macro_name_token);
        }

        void PreprocessorRules::Ifndef(clang::SourceLocation         location,
                                       const clang::Token&           macro_name_token,
                                       const clang::MacroDefinition& definition)
        {
            note_macro_use(macro_name_token);

            if (definition.getMacroInfo() != nullptr)
            {
                note_taken_guard(location, macro_name_token.getIdentifierInfo());
            }
        }

        void PreprocessorRules::Elifdef(clang::SourceLocation         location,
                                        const clang::Token&           macro_name_token,
                                        const clang::MacroDefinition& definition)
        {
            static_cast<void>(location);
            static_cast<void>(definition);
            note_macro_use(macro_name_token);
        }

        void PreprocessorRules::Elifndef(clang::SourceLocation         location,
                                         const clang::Token&           macro_name_token,
                                         const clang::MacroDefinition& definition)
        {
            static_cast<void>(location);
            static_cast<void>(definition);
            note_macro_use(macro_name_token);
        }

        void PreprocessorRules::Defined(const clang::Token&           macro_name_token,
                                        const clang::MacroDefinition& definition,
                                        clang::SourceRange            range)
        {
            static_cast<void>(definition);
            static_cast<void>(range);
            note_macro_use(macro_name_token);
        }

        // A file the database compiles more than once -- a source shared by a library
        // and its test, two configurations of one target -- is one file of one program
        // compiled several ways, and a macro of it that one command uses is used: the
        // finding would sit at the one place the macro is written, saying it could be
        // deleted with no effect, where deleting it breaks the command that uses it. So
        // such a file's unused macros are handed over rather than reported, with every
        // name the command used, and the analyser reports those no command of the file
        // used (report_unused_main_macros) -- the same match by name across units the
        // header half makes.
        void PreprocessorRules::check_unused_macros()
        {
            for (const std::pair<std::string, clang::SourceLocation>& defined : defined_macros)
            {
                if (used_macros.count(defined.first) != 0U)
                {
                    continue;
                }

                if (main_macros == nullptr)
                {
                    reporter.report("R055", defined.second,
                                    unused_macro_message(defined.first));
                    continue;
                }

                place_scratch.clear();
                place_reporter.report("R055", defined.second,
                                      unused_macro_message(defined.first));

                if (!place_scratch.empty())
                {
                    main_macros->unused.emplace_back(defined.first,
                                                     std::move(place_scratch.back()));
                }
            }

            if (main_macros != nullptr)
            {
                main_macros->uses.insert(used_macros.begin(), used_macros.end());
            }
        }

        std::string PreprocessorRules::unused_macro_message(const std::string& name)
        {
            return "Nothing in this translation unit expands, tests or removes the macro "
                   "'" +
                   name +
                   "', so its definition could be deleted with no effect. A reviewer "
                   "cannot tell whether it is left over or whether something was meant "
                   "to use it.";
        }

        // R055 · 2.5 over the program's project headers -- the user's decision of
        // 2026-10-17, as an option and off by default, because a vendor's basic headers
        // would otherwise bury a project in findings it does not own. Off, nothing here
        // runs and the rule is what it always was: each unit answers for the macros its
        // main file defines.
        //
        // On, a macro a project header defines is a candidate, recorded with the place a
        // finding would carry, and the whole-program phase reports it when no unit of
        // the program uses its NAME. By name, as the reviews of the row required: an
        // include guard is tested before it is defined, and a configuration macro is
        // often tested by a unit that never includes the header defining it. A system
        // header's macro is never a candidate -- the place is worked out by the
        // reporter's own path, which turns a system header away -- and neither is one of
        // a C++ unit, MISRA C++ stating no such rule.
        void PreprocessorRules::record_header_macro(const clang::Token& macro_name_token)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();

            if ((header_macros == nullptr) || (identifier == nullptr))
            {
                return;
            }

            place_scratch.clear();
            place_reporter.report("R055", macro_name_token.getLocation(), std::string());

            if (place_scratch.empty())
            {
                return; // turned away, or this unit has recorded that place already
            }

            Violation&      placed = place_scratch.back();
            HeaderMacroFact fact;

            fact.name     = identifier->getName().str();
            fact.file     = std::move(placed.file);
            fact.file_key = std::move(placed.file_key);
            fact.line     = placed.line;
            fact.column   = placed.column;

            header_macros->definitions.push_back(std::move(fact));
        }

        // The unit's half of the hand-over: every name it used, and only the header
        // definitions it did not use itself -- one whose name it used cannot be found
        // unused by the program, so carrying it would only cost the merge and the cache.
        //
        // ADDED to what is there, never put in its place: a file the database compiles
        // more than once runs every one of its commands into the one HeaderMacroFacts,
        // each through callbacks of its own, and a command's uses replacing the last
        // one's left a header macro only the first configuration used reported as used
        // by no unit -- which one, depending on the order the entries were listed in.
        // The definitions need nothing of the kind: one is reported only when its name
        // is among no command's uses.
        void PreprocessorRules::hand_over_header_macros()
        {
            if ((header_macros == nullptr) || header_macros_handed_over)
            {
                return;
            }

            header_macros_handed_over = true;

            std::vector<HeaderMacroFact>& definitions = header_macros->definitions;
            std::vector<std::string>&     uses        = header_macros->uses;

            definitions.erase(std::remove_if(definitions.begin(), definitions.end(),
                                             [this](const HeaderMacroFact& fact)
                                             { return used_macros.count(fact.name) != 0U; }),
                              definitions.end());

            uses.insert(uses.end(), used_macros.begin(), used_macros.end());
            std::sort(uses.begin(), uses.end());
            uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
        }

        void PreprocessorRules::MacroUndefined(const clang::Token&           macro_name_token,
                                               const clang::MacroDefinition& definition,
                                               const clang::MacroDirective*  undefinition)
        {
            static_cast<void>(undefinition);

            const clang::IdentifierInfo* undefined = macro_name_token.getIdentifierInfo();
            if (undefined != nullptr)
            {
                // The name and its parameters stop being in force here, so Rule 5.4 must
                // stop comparing against them — again regardless of which file said so.
                forget_macro_identifiers(undefined->getName(), definition.getMacroInfo());
            }

            // 2.5's amplification is explicit: removing a macro counts as using it, and
            // wherever the #undef is written. Until 2026-10-17 only one in the main file
            // was counted, so a macro the main file defined and a header it then
            // included removed was reported as never used. Only an #undef that removes a
            // definition in force uses one: '#undef X' where no X is defined removes
            // nothing, and counted, it hid a definition of X written after it -- a
            // header read before the main file's #define.
            if (definition.getMacroInfo() != nullptr)
            {
                note_macro_use(macro_name_token);
            }

            if (!in_project_file(macro_name_token.getLocation()))
            {
                return;
            }

            // R139 (20.5) asks about the directive alone, so it is asked wherever the
            // project wrote it.
            reporter.report("R139", macro_name_token.getLocation(), undef_message());

            // 20.15 governs #undef as much as #define, and wherever the project wrote
            // it, for the reason given at MacroDefined.
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if ((identifier != nullptr) && is_reserved_macro_name(identifier->getName()))
            {
                reporter.report("R149", macro_name_token.getLocation(),
                                reserved_macro_message(identifier->getName()));
            }

            if (!in_main_file(macro_name_token.getLocation()))
            {
                return;
            }

            // R438 · MISRA C++:2023 Rule 19.0.4 — the macro must have been defined in
            // this same file.
            check_undef_same_file(macro_name_token, definition);

            // R050 (1.5) — undefining a Boolean name is half of what the Standard has
            // announced as obsolescent, and is reported on its own: the redefinition
            // that usually follows is reported at the #define.
            check_obsolescent_macro(macro_name_token, false);
        }

        // R147 · MISRA C:2025 Rule 20.13 — a line whose first token is a hash must form
        // a valid preprocessing directive, *including* inside a region the preprocessor
        // is excluding. In live code an invalid directive is a hard error, so the only
        // place one can survive is exactly where the standard says the danger is: a
        // mistyped conditional inside an excluded block passes unreported, and the
        // exclusion then swallows far more source than was intended.
        void PreprocessorRules::SourceRangeSkipped(clang::SourceRange    range,
                                                   clang::SourceLocation endif_location)
        {
            static_cast<void>(endif_location);

            if (!in_project_file(range.getBegin()))
            {
                return;
            }

            check_skipped_directives(range);

            // R059 / R060 (3.1, 3.2) — comments are recognised in translation phase 3,
            // before conditional inclusion has excluded anything, so a comment in an
            // excluded region is still a comment and the rules still apply to it.
            check_skipped_comments(range);
        }

        void PreprocessorRules::check_skipped_directives(clang::SourceRange range)
        {
            const std::vector<clang::Token> tokens = tokens_in(range);

            for (std::size_t index = 0U; index < tokens.size(); ++index)
            {
                if (!tokens[index].isAtStartOfLine() || !tokens[index].is(clang::tok::hash))
                {
                    continue;
                }

                if (((index + 1U) >= tokens.size()) || tokens[index + 1U].isAtStartOfLine())
                {
                    continue; // a hash alone on its line is the null directive, which is valid
                }

                const clang::Token& next = tokens[index + 1U];
                if (next.is(clang::tok::numeric_constant))
                {
                    continue; // the line-marker form, '# 42 "file"'
                }

                const clang::IdentifierInfo* name = next.getIdentifierInfo();
                if ((name != nullptr) && is_directive_name(name->getName()))
                {
                    continue;
                }

                reporter.report(twin("R147", "R435"), tokens[index].getLocation(),
                                invalid_directive_message());
            }
        }

        // The comments of a region the preprocessor is excluding, which it never hands
        // to a comment handler: while it skips, it lexes only far enough to find the
        // directive that ends the region.
        //
        // This is where Rule 3.1's danger is at its plainest. Comments are recognised
        // before conditional inclusion runs, so a block comment opened in excluded code
        // and never closed runs on past the #endif and swallows live code until the
        // next terminator -- and nothing in the build says so, because all of it looks
        // excluded. The same raw lexer that serves the token layer is run over the
        // region with comments kept, and each comment is put to the checks a comment
        // handler would have put it to. A comment on the directive line that opens the
        // region was handed to the comment handler too; the reporter collapses the
        // second finding, which has the same rule, place and message.
        void PreprocessorRules::check_skipped_comments(clang::SourceRange range)
        {
            const std::pair<clang::FileID, uint32_t> begin =
                source_manager.getDecomposedLoc(source_manager.getFileLoc(range.getBegin()));
            const std::pair<clang::FileID, uint32_t> end =
                source_manager.getDecomposedLoc(source_manager.getFileLoc(range.getEnd()));

            if ((begin.first != end.first) || (end.second < begin.second))
            {
                return;
            }

            bool                  invalid = false;
            const llvm::StringRef buffer  = source_manager.getBufferData(begin.first, &invalid);
            if (invalid || (begin.second >= buffer.size()))
            {
                return;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(begin.first), lang_options,
                               buffer.begin(), buffer.begin() + begin.second, buffer.end());
            lexer.SetCommentRetentionState(true);

            clang::Token    token;
            uint32_t        offset = 0U;
            llvm::StringRef text;
            bool            block = false;

            while (!lexer.LexFromRawLexer(token))
            {
                offset = source_manager.getDecomposedLoc(token.getLocation()).second;
                if (offset > end.second)
                {
                    break;
                }

                if (!token.is(clang::tok::comment) ||
                    ((static_cast<std::size_t>(offset) + token.getLength()) > buffer.size()))
                {
                    continue;
                }

                text  = buffer.substr(offset, token.getLength());
                block = text.starts_with("/*");

                if (!block && !text.starts_with("//"))
                {
                    continue;
                }

                check_comment_openers(text, token.getLocation(), block);

                if (!block)
                {
                    check_comment_splicing(text, token.getLocation());
                }
            }
        }

        // The directive names the language defines, plus the ones implementations add
        // that Clang accepts.
        bool PreprocessorRules::is_directive_name(llvm::StringRef name)
        {
            static const llvm::StringRef names[] = {
                "if",     "ifdef",    "ifndef",  "elif",         "elifdef", "elifndef",
                "else",   "endif",    "include", "include_next", "define",  "undef",
                "line",   "error",    "warning", "pragma",       "embed",   "import",
                "assert", "unassert", "ident",   "sccs"
            };

            for (const llvm::StringRef candidate : names)
            {
                if (name == candidate)
                {
                    return true;
                }
            }

            return false;
        }

        // R059 · MISRA C:2025 Rule 3.1 — a comment-opening sequence must not appear
        // inside a comment.
        // R060 · MISRA C:2025 Rule 3.2 — a line comment must not be continued by
        // splicing.
        //
        // Chapter 3 needs a surface of its own. A comment is not a token — translation
        // phase 3 replaces each one with a single space — and it is not a directive
        // either, so neither the syntax tree nor the PPCallbacks ever sees one. Clang's
        // CommentHandler is the only place a comment still exists as text.
        bool PreprocessorRules::HandleComment(clang::Preprocessor& preprocessor,
                                              clang::SourceRange   range)
        {
            static_cast<void>(preprocessor);

            if (!in_project_file(range.getBegin()))
            {
                return false; // a standard header's comment, which is the library's
            }

            bool                  invalid = false;
            const llvm::StringRef text =
                clang::Lexer::getSourceText(clang::CharSourceRange::getCharRange(range),
                                            source_manager, lang_options, &invalid);

            if (invalid || (text.size() < 2U))
            {
                return false;
            }

            const bool block = text.starts_with("/*");
            if (!block && !text.starts_with("//"))
            {
                return false; // not a comment this rule knows how to read
            }

            check_comment_openers(text, range.getBegin(), block);

            if (!block)
            {
                check_comment_splicing(text, range.getBegin());
            }

            return false; // no tokens pushed back into the stream
        }

        // R059 · Rule 3.1. What makes this worth checking is the failure it catches: a
        // block comment whose terminator was forgotten swallows everything up to the
        // *next* one, so a reader sees code and the compiler sees commentary. The
        // giveaway is an opening sequence where none should be.
        //
        // Both exceptions the rule grants are honoured. A URI's '//' is preceded by a
        // colon, and a line comment may hold as many further '//' as it likes — only a
        // block-comment opener is a problem there.
        void PreprocessorRules::check_comment_openers(llvm::StringRef       text,
                                                      clang::SourceLocation start, bool block)
        {
            // Skip the comment's own opener, and a block comment's terminator: neither
            // is "within" the comment.
            const std::size_t last =
                (block && text.ends_with("*/")) ? (text.size() - 2U) : text.size();
            std::size_t index = 2U;

            while ((index + 1U) < last)
            {
                if (text[index] == '/')
                {
                    if (text[index + 1U] == '*')
                    {
                        reporter.report("R059",
                                        start.getLocWithOffset(static_cast<int32_t>(index)),
                                        comment_opener_message(block));

                        // MISRA C++:2023 Rule 5.7.1 is *narrower* than C's Rule 3.1: it
                        // constrains only what appears inside a C-style comment, and
                        // says nothing about a // comment, where a stray /* is harmless
                        // because the comment ends at the line anyway. So this is not a
                        // twin() — the C++ ID is reported for the block-comment case
                        // alone, and the language gate drops whichever does not belong
                        // to the unit in hand.
                        if (block)
                        {
                            reporter.report("R315",
                                            start.getLocWithOffset(static_cast<int32_t>(index)),
                                            comment_opener_message(block));
                        }

                        return; // one finding per comment; the whole of it wants reading
                    }

                    // '//' inside a line comment is permitted outright, and inside any
                    // comment it is permitted as part of a URI's '://'.
                    if (text[index + 1U] == '/')
                    {
                        if (text[index - 1U] == ':')
                        {
                            // A scheme's separator. Step over *every* slash that
                            // follows, not just the pair: 'file:///home/x' is a URI
                            // with an empty authority, and its third slash would
                            // otherwise start a fresh '//' with no colon before it.
                            // SQLite's documentation comments contain exactly that.
                            while ((index < last) && (text[index] == '/'))
                            {
                                ++index;
                            }

                            // And step over the rest of the URI: the exception permits
                            // {scheme}://{path} whole, and a path may hold '//' of its
                            // own -- an empty segment, which RFC 3986 allows -- or a '*'
                            // after a '/'. A URI holds no white space, so the first one
                            // ends it.
                            while ((index < last) && !clang::isWhitespace(text[index]))
                            {
                                ++index;
                            }

                            continue;
                        }

                        // In C++ a '//' inside a C-style comment is no finding -- Rule
                        // 5.7.1 constrains '/*' alone -- so the scan carries on there, to
                        // a '/*' that may follow. Until 2026-10-16 it stopped at the '//'
                        // in both languages, and a C++ comment holding one before a '/*'
                        // was never reported.
                        if (block)
                        {
                            reporter.report("R059",
                                            start.getLocWithOffset(static_cast<int32_t>(index)),
                                            comment_opener_message(block));

                            if (!lang_options.CPlusPlus)
                            {
                                return;
                            }
                        }
                    }
                }

                ++index;
            }
        }

        // R060 · Rule 3.2. A backslash immediately before the newline splices the next
        // line into the comment in translation phase 2 — before comments are recognised
        // at all — so the line below, written and indented as code, never reaches the
        // compiler. Nothing in the source shows it.
        void PreprocessorRules::check_comment_splicing(llvm::StringRef       text,
                                                       clang::SourceLocation start)
        {
            std::size_t index = 0U;

            for (index = 0U; (index + 1U) < text.size(); ++index)
            {
                if (text[index] != '\\')
                {
                    continue;
                }

                // The Standard splices only where the newline follows immediately. A
                // carriage return belongs to the line ending rather than to the text
                // between, so \r\n counts and '\ \n' does not.
                const bool spliced =
                    (text[index + 1U] == '\n') ||
                    ((text[index + 1U] == '\r') && ((index + 2U) < text.size()) &&
                     (text[index + 2U] == '\n'));

                if (spliced)
                {
                    reporter.report(twin("R060", "R317"),
                                    start.getLocWithOffset(static_cast<int32_t>(index)),
                                    comment_splice_message());
                    return; // one finding per comment
                }
            }
        }

        std::string PreprocessorRules::comment_opener_message(bool block)
        {
            if (block)
            {
                return "A comment-opening sequence appears inside this block comment, "
                       "which usually means an earlier comment was never closed and the "
                       "code between is being swallowed — so where the comment ends for "
                       "a reader is not where it ends for the compiler.";
            }

            return "A block-comment opener appears inside this line comment; if the line "
                   "comment is ever removed, what follows becomes the start of a comment "
                   "and the code after it silently stops being compiled.";
        }

        std::string PreprocessorRules::comment_splice_message()
        {
            return "This line comment ends with a backslash, which splices the next line "
                   "into it before the compiler sees either — so a line written and "
                   "indented as code is commentary instead, and the source gives no sign "
                   "of it.";
        }

        // R062 · MISRA C:2025 Rule 4.2 — trigraphs should not be used. A trigraph is two
        // question marks and a third character, replaced in the *first* phase of
        // translation — before comments are removed, before string literals mean
        // anything, before the preprocessor runs at all. So the string
        // "(Date should be in the form ??-??-??)" is not the string it appears to be.
        //
        // That is also why this cannot be answered from tokens or a syntax tree: by the
        // time either exists the trigraph has already become some other character. The
        // text of every project file the unit read is scanned as written, which is the
        // only place the sequence still exists -- once per file, however often it was
        // included, and the whole of it, excluded regions too, since the replacement
        // happens before anything is excluded. The digraphs (<: :> <% %> %: %:%:) are a
        // different matter — they are tokens rather than character replacements, and
        // the rule permits them.
        void PreprocessorRules::check_trigraphs()
        {
            // The main file, whatever FileChanged reported: it is the one file every
            // unit has, and it must not depend on a callback having seen it entered.
            const clang::FileID               main  = source_manager.getMainFileID();
            const clang::OptionalFileEntryRef entry = source_manager.getFileEntryRefForID(main);

            if (entry.has_value() && project_file_uids.insert(entry->getUID()).second)
            {
                project_files.push_back(main);
            }

            bool                  invalid = false;
            llvm::StringRef       buffer;
            clang::SourceLocation start;

            for (const clang::FileID file : project_files)
            {
                invalid = false;
                buffer  = source_manager.getBufferData(file, &invalid);
                if (invalid || (buffer.size() < 3U))
                {
                    continue;
                }

                start = source_manager.getLocForStartOfFile(file);

                for (std::size_t index = 0U; (index + 2U) < buffer.size(); ++index)
                {
                    if ((buffer[index] != '?') || (buffer[index + 1U] != '?') ||
                        !is_trigraph_tail(buffer[index + 2U]))
                    {
                        continue;
                    }

                    reporter.report(twin("R062", "R314"),
                                    start.getLocWithOffset(static_cast<int32_t>(index)),
                                    trigraph_message());
                    index += 2U;
                }
            }
        }

        // The nine third characters that make a trigraph.
        bool PreprocessorRules::is_trigraph_tail(char c)
        {
            return (c == '=') || (c == '(') || (c == '/') || (c == ')') || (c == '\'') ||
                   (c == '<') || (c == '!') || (c == '>') || (c == '-');
        }

        std::string PreprocessorRules::trigraph_message()
        {
            return "This is a trigraph: two question marks and a third character, which "
                   "the compiler replaces before it reads anything else — so the text does "
                   "not mean what it appears to. Write the character it stands for, or "
                   "break the pair of question marks apart.";
        }

        // R135 · MISRA C:2025 Rule 20.1 — nothing but comments and other preprocessing
        // directives should come before an #include. Keeping the includes together makes
        // a file's dependencies visible in one place; more importantly, including a
        // header in the middle of a declaration, or using part of the library before the
        // header that declares it, is undefined.
        //
        // The amplification says the rule is applied to the contents of a FILE, before
        // preprocessing, so each file is judged against its own text: an #include in a
        // header after the header's own code is a finding in that header, whatever the
        // file including it looks like.
        void PreprocessorRules::check_include_position(clang::SourceLocation hash_location)
        {
            if (!in_project_file(hash_location))
            {
                return;
            }

            const std::pair<clang::FileID, uint32_t> at =
                source_manager.getDecomposedLoc(source_manager.getExpansionLoc(hash_location));

            if (at.second > first_code_offset(at.first))
            {
                reporter.report(twin("R135", "R437"), hash_location,
                                include_position_message());
            }
        }

        // Where a file's first non-directive token sits, or the end of the file if it
        // has none. Comments do not appear: the raw lexer skips them, which gives the
        // rule's other exemption for free.
        //
        // MISRA C++ 19.0.3 has one more, in its amplification and its example: the
        // tokens that open and close a linkage specification are not code, so
        // `extern "C" {` before an #include, and the `}` closing it, leave the include
        // where it is. Only a linkage specification is passed over -- `extern` then a
        // string literal, then its brace if it has one -- and the first token after it
        // is code as usual. Until 2026-10-16 that case was reported, which the
        // standard's own example calls compliant.
        //
        // In C those tokens are code like any others, which is what MISRA C says: the
        // rule is applied to a file's contents before preprocessing, and it states no
        // exemption for a linkage specification. They appear in a C file only in the
        // `#ifdef __cplusplus` arm of a header written for both languages, so every
        // #include after that arm is a finding -- the commonest idiom of a C header, and
        // the bulk of what this rule reports on musl and the embedded builds once it
        // reads headers. Passing over them in C as well, as C++ does, was built on
        // 2026-10-16 as a reading and withdrawn on review the same day: it removes
        // findings the letter asks for, and the user kept them counted as code on
        // 2026-10-17, a compliant form existing.
        uint32_t PreprocessorRules::first_code_offset(clang::FileID file)
        {
            const auto known = code_offsets.find(file.getHashValue());
            if (known != code_offsets.end())
            {
                return known->second;
            }

            uint32_t offset = UINT32_MAX;

            bool                  invalid = false;
            const llvm::StringRef buffer  = source_manager.getBufferData(file, &invalid);
            if (invalid)
            {
                code_offsets.emplace(file.getHashValue(), offset);

                return offset;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(file), lang_options,
                               buffer.begin(), buffer.begin(), buffer.end());

            clang::Token token;
            bool         in_directive   = false;
            uint32_t     linkage_open   = 0U; // braces of linkage specifications still open
            uint32_t     linkage_tokens = 0U; // 1 after `extern`, 2 after its string literal
            uint32_t     extern_offset  = 0U;
            uint32_t     here           = 0U;

            while (!lexer.LexFromRawLexer(token))
            {
                if (token.isAtStartOfLine())
                {
                    in_directive = token.is(clang::tok::hash);
                }
                if (in_directive)
                {
                    continue;
                }

                here = source_manager.getDecomposedLoc(token.getLocation()).second;

                if (!lang_options.CPlusPlus)
                {
                    offset = here; // C: the first token outside a directive is code
                    break;
                }

                if ((linkage_tokens == 0U) && token.is(clang::tok::raw_identifier) &&
                    (token.getRawIdentifier() == "extern"))
                {
                    linkage_tokens = 1U;
                    extern_offset  = here;
                    continue;
                }

                if ((linkage_tokens == 1U) && token.is(clang::tok::string_literal))
                {
                    linkage_tokens = 2U;
                    continue;
                }

                if ((linkage_tokens == 2U) && token.is(clang::tok::l_brace))
                {
                    linkage_tokens = 0U;
                    ++linkage_open;
                    continue;
                }

                if (linkage_tokens == 1U)
                {
                    offset = extern_offset; // `extern` that opens no linkage: code
                    break;
                }

                linkage_tokens = 0U;

                if ((linkage_open > 0U) && token.is(clang::tok::r_brace))
                {
                    --linkage_open;
                    continue;
                }

                offset = here;
                break;
            }

            code_offsets.emplace(file.getHashValue(), offset);

            return offset;
        }

        // R081 · MISRA C:2025 Rule 7.6 and R080 · MISRA C:2025 Rule 7.5 — the
        // <stdint.h> integer constant macros. Both are settled from the macro's name and
        // its argument tokens, so they share one entry point off the expansion.
        //
        // 7.6 forbids the small variants outright: a constant built by INT8_C or
        // UINT16_C is promoted to int the moment it is used, so the macro does not give
        // the width its name suggests.
        //
        // 7.5 constrains the argument, and the behaviour is undefined if it does not
        // hold — hence Mandatory. It must be a single unsuffixed integer literal whose
        // value fits the exact-width type the macro names. A minus sign is not part of
        // the argument: '-INT32_C(2)' is compliant, 'INT32_C(-2)' is not.
        void
        PreprocessorRules::check_integer_constant_macro(const clang::Token& macro_name_token,
                                                        const clang::MacroArgs* args)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if (identifier == nullptr)
            {
                return;
            }

            bool     is_signed = false;
            uint32_t width     = 0U;
            if (!parse_integer_constant_macro(identifier->getName(), is_signed, width))
            {
                return;
            }

            if (!in_project_file(macro_name_token.getLocation()))
            {
                return;
            }

            if (width < preprocessor.getTargetInfo().getIntWidth())
            {
                reporter.report("R081", macro_name_token.getLocation(),
                                small_constant_macro_message(identifier->getName()));
            }

            if ((args == nullptr) || (args->getNumMacroArguments() == 0U))
            {
                return;
            }

            const clang::Token* argument = args->getUnexpArgument(0U);
            if ((argument == nullptr) || argument->is(clang::tok::eof) ||
                !argument[1].is(clang::tok::eof) || !argument->is(clang::tok::numeric_constant))
            {
                // Anything but a single numeric constant — a suffixed or floating
                // literal reaches here too, and so does an expression such as '-2'.
                reporter.report("R080", macro_name_token.getLocation(),
                                constant_macro_form_message(identifier->getName()));
                return;
            }

            const llvm::StringRef spelling(argument->getLiteralData(), argument->getLength());
            clang::NumericLiteralParser literal(
                spelling, argument->getLocation(), source_manager, lang_options,
                preprocessor.getTargetInfo(), preprocessor.getDiagnostics());

            if (literal.hadError || !literal.isIntegerLiteral() || literal.isUnsigned ||
                literal.isLong || literal.isLongLong || literal.isSizeT ||
                !literal.getUDSuffix().empty())
            {
                reporter.report("R080", macro_name_token.getLocation(),
                                constant_macro_form_message(identifier->getName()));
                return;
            }

            llvm::APInt value(128U, 0U);
            if (literal.GetIntegerValue(value))
            {
                // The literal does not fit 128 bits, so it certainly does not fit here.
                reporter.report("R080", macro_name_token.getLocation(),
                                constant_macro_range_message(identifier->getName()));
                return;
            }

            const uint32_t usable = is_signed ? (width - 1U) : width;
            if (value.getActiveBits() > usable)
            {
                reporter.report("R080", macro_name_token.getLocation(),
                                constant_macro_range_message(identifier->getName()));
            }
        }

        // Whether a name is one of the <stdint.h> integer constant macros, and if so
        // what type it builds: 'INTn_C' is signed, 'UINTn_C' unsigned, n the width.
        bool PreprocessorRules::parse_integer_constant_macro(llvm::StringRef name,
                                                             bool& is_signed, uint32_t& width)
        {
            llvm::StringRef rest = name;

            is_signed = !rest.consume_front("U");
            if (!rest.consume_front("INT") || !rest.consume_back("_C"))
            {
                return false;
            }

            return !rest.getAsInteger(10U, width) && (width != 0U);
        }

        std::string PreprocessorRules::include_position_message()
        {
            return "This #include is preceded by something other than a comment or "
                   "another preprocessing directive; including a header part-way through "
                   "a file can be undefined, and it hides what the file depends on.";
        }

        std::string PreprocessorRules::invalid_directive_message()
        {
            return "This line begins with '#' but does not form a valid preprocessing "
                   "directive. It sits in a region the preprocessor is excluding, so the "
                   "compiler does not report it — and a mistyped conditional here can "
                   "exclude far more source than was intended.";
        }

        std::string PreprocessorRules::constant_macro_form_message(llvm::StringRef name)
        {
            return "The argument of '" + name.str() +
                   "' must be a single unsuffixed integer literal; anything else — a "
                   "suffix, a floating constant, or an expression such as a leading minus "
                   "— makes the behaviour undefined. Negate the macro instead of its "
                   "argument.";
        }

        std::string PreprocessorRules::constant_macro_range_message(llvm::StringRef name)
        {
            return "The argument of '" + name.str() +
                   "' does not fit the exact-width type the macro names, so the behaviour "
                   "is undefined however wide the resulting type happens to be.";
        }

        std::string PreprocessorRules::small_constant_macro_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' builds a constant narrower than int, which is promoted to int the "
                   "moment it is used — so the macro does not give the width its name "
                   "suggests. Use the variant matching int or wider.";
        }

        // R142 · MISRA C:2025 Rule 20.8, and chapter 7's constants -- the two directives
        // that take a controlling expression. Nothing fires inside a region the
        // preprocessor is already excluding, which is what the rules want: an expression
        // in code that is not being compiled is nobody's concern. (R143, Rule 20.9, is
        // answered on the diagnostic surface, from the compiler's own evaluation.)
        void PreprocessorRules::If(clang::SourceLocation location,
                                   clang::SourceRange condition_range, ConditionValueKind value)
        {
            issue_owed_warnings();
            check_condition_value(condition_range, location, value);
            check_condition_literals(condition_range, location, value);
            check_defined_operator(condition_range, location);

            // Dir 4.10 -- '#if !defined ( X )' is the other form a guard is written in,
            // and a false one opening a header is a guard somebody else already took.
            if (value != ConditionValueKind::CVK_False)
            {
                return;
            }

            const std::vector<clang::Token> tokens = tokens_in(condition_range);
            size_t                          index  = 0U;

            if ((tokens.size() < 3U) || !tokens[0].is(clang::tok::exclaim) ||
                (tokens[1].getIdentifierInfo() == nullptr) ||
                (tokens[1].getIdentifierInfo()->getName() != "defined"))
            {
                return;
            }

            index = 2U;
            if (tokens[index].is(clang::tok::l_paren))
            {
                ++index;
            }

            if ((index >= tokens.size()) || (tokens[index].getIdentifierInfo() == nullptr))
            {
                return;
            }

            const clang::IdentifierInfo* guard = tokens[index].getIdentifierInfo();
            ++index;
            if ((index < tokens.size()) && tokens[index].is(clang::tok::r_paren))
            {
                ++index;
            }

            if ((index == tokens.size()) && (preprocessor.getMacroInfo(guard) != nullptr))
            {
                note_taken_guard(location, guard);
            }
        }

        // Records a guard another file had already defined, where the conditional
        // testing it is the first thing in a project header: that conditional is the
        // header's guard, it is false, and the preprocessor skips everything in it.
        // Clang does not then count the header as guarded -- its multiple-include
        // optimisation never saw the guard defined -- so without this the header
        // reached Dir 4.10's first message, "nothing stops it being included twice",
        // which is the opposite of what happened.
        //
        // Two conditions make that message true, and the batch's first cut asked
        // neither. The conditional must wrap the whole header, its #endif the last
        // thing in the file, or the header was not skipped in full: a configuration
        // default, '#ifndef RETRY_COUNT / #define RETRY_COUNT 3U / #endif', opens a
        // header whose declarations follow. And the identifier must be the other file's
        // own guard -- tested by the conditional that opens a header other than the
        // main file, with its #define straight after -- or the header shares nothing
        // with it: a value 'cfg.h' sets, or the 'COLOR' a main file defines before
        // including an X-macro list. Anywhere else the first message stands, as it did
        // before the batch.
        void PreprocessorRules::note_taken_guard(clang::SourceLocation        directive,
                                                 const clang::IdentifierInfo* guard)
        {
            if ((guard == nullptr) || !in_project_file(directive) || in_main_file(directive) ||
                !opens_its_file(directive) || !closes_its_file(directive))
            {
                return;
            }

            const clang::MacroInfo* macro = preprocessor.getMacroInfo(guard);
            if ((macro == nullptr) || !guards_its_file(macro, guard->getName()))
            {
                return;
            }

            const clang::OptionalFileEntryRef here = source_manager.getFileEntryRefForID(
                source_manager.getFileID(source_manager.getExpansionLoc(directive)));
            const clang::OptionalFileEntryRef defined =
                source_manager.getFileEntryRefForID(source_manager.getFileID(
                    source_manager.getExpansionLoc(macro->getDefinitionLoc())));
            if (!here.has_value() || !defined.has_value())
            {
                return; // defined on the command line: not another header's guard
            }

            if (here->getUID() == defined->getUID())
            {
                return; // the header's own guard, met again on a second inclusion
            }

            taken_guards.emplace(here->getUID(), std::make_pair(guard->getName().str(),
                                                                defining_file_name(macro)));
        }

        // Whether a conditional directive is the first thing in its file, comments
        // aside -- the place a guard is written.
        bool PreprocessorRules::opens_its_file(clang::SourceLocation directive)
        {
            const std::pair<clang::FileID, uint32_t> at =
                source_manager.getDecomposedLoc(source_manager.getExpansionLoc(directive));

            bool                  invalid = false;
            const llvm::StringRef buffer  = source_manager.getBufferData(at.first, &invalid);
            if (invalid)
            {
                return false;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(at.first), lang_options,
                               buffer.begin(), buffer.begin(), buffer.end());

            clang::Token hash;
            clang::Token keyword;
            if (lexer.LexFromRawLexer(hash) || !hash.is(clang::tok::hash) ||
                lexer.LexFromRawLexer(keyword))
            {
                return false;
            }

            return source_manager.getDecomposedLoc(keyword.getLocation()).second == at.second;
        }

        // Whether the conditional a directive opens is closed by the last directive of
        // its file, with nothing after that #endif's line but comments and white space
        // -- the extent of a guard. The file is re-lexed raw from the directive, its
        // conditionals counted as they open and close.
        bool PreprocessorRules::closes_its_file(clang::SourceLocation directive)
        {
            const std::pair<clang::FileID, uint32_t> at =
                source_manager.getDecomposedLoc(source_manager.getExpansionLoc(directive));

            bool                  invalid = false;
            const llvm::StringRef buffer  = source_manager.getBufferData(at.first, &invalid);
            if (invalid || (at.second >= buffer.size()))
            {
                return false;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(at.first), lang_options,
                               buffer.begin(), buffer.begin() + at.second, buffer.end());

            clang::Token    token;
            bool            hash_opens_line = false;
            bool            closed          = false;
            uint32_t        depth           = 1U;
            llvm::StringRef keyword;

            lexer.LexFromRawLexer(token); // the opening keyword itself
            while (!closed)
            {
                lexer.LexFromRawLexer(token);
                if (token.is(clang::tok::eof))
                {
                    return false; // never closed: not this rule's question
                }

                if (hash_opens_line && !token.isAtStartOfLine() &&
                    token.is(clang::tok::raw_identifier))
                {
                    keyword = token.getRawIdentifier();
                    if ((keyword == "if") || (keyword == "ifdef") || (keyword == "ifndef"))
                    {
                        ++depth;
                    }
                    else if (keyword == "endif")
                    {
                        --depth;
                        closed = (depth == 0U);
                    }
                }

                hash_opens_line = token.isAtStartOfLine() && token.is(clang::tok::hash);
            }

            // The rest of the #endif's own line, then nothing.
            for (;;)
            {
                lexer.LexFromRawLexer(token);
                if (token.is(clang::tok::eof))
                {
                    return true;
                }

                if (token.isAtStartOfLine())
                {
                    return false;
                }
            }
        }

        // Whether a macro is the include guard of the file that defines it: a header
        // other than the main file, opened by '#ifndef NAME', '#if !defined NAME' or
        // '#if !defined ( NAME )', with this macro's #define the very next directive.
        // Read off the file's own text, because the header may still be open -- one
        // that includes the other inside its guard -- when Clang's own record of its
        // controlling macro is not yet written.
        bool PreprocessorRules::guards_its_file(const clang::MacroInfo* macro,
                                                llvm::StringRef         name)
        {
            const std::pair<clang::FileID, uint32_t> defined = source_manager.getDecomposedLoc(
                source_manager.getExpansionLoc(macro->getDefinitionLoc()));
            if (defined.first.isInvalid() || (defined.first == source_manager.getMainFileID()))
            {
                return false;
            }

            bool                  invalid = false;
            const llvm::StringRef buffer =
                source_manager.getBufferData(defined.first, &invalid);
            if (invalid)
            {
                return false;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(defined.first), lang_options,
                               buffer.begin(), buffer.begin(), buffer.end());

            std::vector<clang::Token> line;
            clang::Token              token;
            clang::Token              keyword;
            clang::Token              identifier;
            bool                      tests = false;

            // The opening directive, token by token to the end of its line.
            lexer.LexFromRawLexer(token);
            while (!token.is(clang::tok::eof) && (line.empty() || !token.isAtStartOfLine()))
            {
                line.push_back(token);
                lexer.LexFromRawLexer(token);
            }

            const auto spelled = [&line](size_t index, llvm::StringRef text) -> bool
            {
                return (index < line.size()) && line[index].is(clang::tok::raw_identifier) &&
                       (line[index].getRawIdentifier() == text);
            };

            tests = (line.size() == 3U) && line[0].is(clang::tok::hash) &&
                    spelled(1U, "ifndef") && spelled(2U, name);
            if (!tests && (line.size() >= 5U) && line[0].is(clang::tok::hash) &&
                spelled(1U, "if") && line[2].is(clang::tok::exclaim) && spelled(3U, "defined"))
            {
                tests = ((line.size() == 5U) && spelled(4U, name)) ||
                        ((line.size() == 7U) && line[4].is(clang::tok::l_paren) &&
                         spelled(5U, name) && line[6].is(clang::tok::r_paren));
            }

            if (!tests || !token.is(clang::tok::hash))
            {
                return false;
            }

            // The next directive defines this very macro.
            lexer.LexFromRawLexer(keyword);
            lexer.LexFromRawLexer(identifier);

            return keyword.is(clang::tok::raw_identifier) &&
                   (keyword.getRawIdentifier() == "define") && !keyword.isAtStartOfLine() &&
                   identifier.is(clang::tok::raw_identifier) &&
                   (identifier.getRawIdentifier() == name) && !identifier.isAtStartOfLine() &&
                   (source_manager.getDecomposedLoc(identifier.getLocation()).second ==
                    defined.second);
        }

        // The name of the file a macro was defined in, as the include directive that
        // read it spelled it where this unit has one, or empty when no file defined it.
        std::string PreprocessorRules::defining_file_name(const clang::MacroInfo* macro) const
        {
            const clang::SourceLocation defined =
                source_manager.getExpansionLoc(macro->getDefinitionLoc());
            const clang::OptionalFileEntryRef entry =
                source_manager.getFileEntryRefForID(source_manager.getFileID(defined));
            if (!entry.has_value())
            {
                return std::string();
            }

            for (const IncludedHeader& header : project_headers)
            {
                if (header.file.getUID() == entry->getUID())
                {
                    return header.written_name;
                }
            }

            return llvm::sys::path::filename(entry->getName()).str();
        }

        void PreprocessorRules::Elif(clang::SourceLocation location,
                                     clang::SourceRange    condition_range,
                                     ConditionValueKind    value,
                                     clang::SourceLocation if_location)
        {
            static_cast<void>(if_location);

            issue_owed_warnings();
            check_condition_value(condition_range, location, value);
            check_condition_literals(condition_range, location, value);
            check_defined_operator(condition_range, location);
        }

        // The build's own -Wundef-prefix warnings, which the diagnostic surface took
        // away by turning -Wundef on as a remark for Rule 20.9 and recorded as owed
        // (DirectiveDiagnostics::undef_prefix_owed). They are issued here because this
        // callback runs once the controlling expression has been evaluated, when no
        // other diagnostic is being emitted, and through the engine, so that the build's
        // own severity applies: -w silences one and -Werror=undef-prefix makes one the
        // error the build would have stopped on. The wording is the compiler's, with
        // the flag and its value, so the line a user sees is the line they would have
        // seen without the analysis.
        void PreprocessorRules::issue_owed_warnings()
        {
            if (directives.undef_prefix_owed.empty())
            {
                return;
            }

            const std::string prefixes = llvm::join(
                preprocessor.getDiagnostics().getDiagnosticOptions().UndefPrefixes, ",");

            for (const std::pair<clang::SourceLocation, const clang::IdentifierInfo*>& owed :
                 directives.undef_prefix_owed)
            {
                preprocessor.Diag(owed.first, clang::diag::warn_pp_undef_prefix)
                    << clang::AddFlagValue(prefixes) << owed.second;
            }

            directives.undef_prefix_owed.clear();
        }

        // The tokens a source range is written from.
        //
        // This is the token layer the chapter's remaining rules need. A callback hands
        // over the *range* a directive's controlling expression occupies but not what is
        // in it, and by the time an AST exists the directive is long gone — so the range
        // is lexed again, from the original buffer.
        //
        // The lexer is a raw one, which is the right tool here: it performs no macro
        // expansion, so the tokens come back exactly as the programmer wrote them, which
        // is what these rules are about. A raw lexer does not populate identifiers,
        // though, so each one is looked up before being handed on.
        std::vector<clang::Token> PreprocessorRules::tokens_in(clang::SourceRange range) const
        {
            std::vector<clang::Token> tokens;
            if (range.isInvalid())
            {
                return tokens;
            }

            const std::pair<clang::FileID, uint32_t> begin =
                source_manager.getDecomposedLoc(source_manager.getFileLoc(range.getBegin()));
            const std::pair<clang::FileID, uint32_t> end =
                source_manager.getDecomposedLoc(source_manager.getFileLoc(range.getEnd()));

            if ((begin.first != end.first) || (end.second < begin.second))
            {
                return tokens; // a range that spans files cannot be lexed as one
            }

            bool                  invalid = false;
            const llvm::StringRef buffer  = source_manager.getBufferData(begin.first, &invalid);
            if (invalid || (begin.second >= buffer.size()))
            {
                return tokens;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(begin.first), lang_options,
                               buffer.begin(), buffer.begin() + begin.second, buffer.end());

            clang::Token token;
            while (!lexer.LexFromRawLexer(token))
            {
                const uint32_t offset =
                    source_manager.getDecomposedLoc(token.getLocation()).second;
                if (offset > end.second)
                {
                    break;
                }

                if (token.is(clang::tok::raw_identifier))
                {
                    preprocessor.LookUpIdentifierInfo(token);
                }

                tokens.push_back(token);
            }

            return tokens;
        }

        // R439 · MISRA C++:2023 Rule 19.1.1 — the 'defined' operator must be written in
        // one of the two forms the language gives it, and must not be produced by
        // expanding a macro inside a conditional-inclusion directive. Anything else is
        // undefined behaviour: an implementation is not required to treat a 'defined'
        // token that arrives through expansion as the operator at all, and they differ
        // on what they do with one.
        //
        // C++-only. MISRA C has no counterpart, so there is no twin here.
        //
        // The rule has two halves and only one of them is reachable, which a probe
        // settled before any of this was written:
        //
        //   - The *form* half is enforced by the compiler. Clang rejects '#if defined'
        //     with "macro name missing" and '#if defined(X' with "missing ')'", so a
        //     unit containing either never yields tokens for this layer to inspect. It
        //     is checked anyway, because the cost is one comparison and the alternative
        //     is trusting one toolchain's diagnostics for a Required rule.
        //
        //   - The *expansion* half is real, and is the one that matters. Clang warns
        //     under -Wexpansion-to-defined and carries on compiling, so the construct
        //     ships. It is invisible to any AST — the directive is long gone — and it is
        //     invisible to the expanded token stream too, since expansion is exactly
        //     what hides it. The token layer sees the condition as written, and the
        //     macro table says what each identifier in it would expand to, which
        //     together is enough.
        void PreprocessorRules::check_defined_operator(clang::SourceRange    condition_range,
                                                       clang::SourceLocation location)
        {
            if (!lang_options.CPlusPlus || !in_main_file(location))
            {
                return;
            }

            const std::vector<clang::Token> tokens     = tokens_in(condition_range);
            const clang::IdentifierInfo*    identifier = nullptr;
            std::size_t                     index      = 0U;

            while (index < tokens.size())
            {
                identifier = tokens[index].getIdentifierInfo();
                if (identifier == nullptr)
                {
                    ++index;
                    continue;
                }

                if (identifier->getName() == "defined")
                {
                    index = check_defined_form(tokens, index);
                    continue;
                }

                // Any other identifier is a candidate for the expansion half: if it
                // names a macro, what that macro puts back may include the operator.
                if (macro_yields_defined(identifier, 0U))
                {
                    reporter.report("R439", tokens[index].getLocation(),
                                    expanded_defined_message(identifier->getName()));
                }

                ++index;
            }
        }

        // Checks one 'defined' against the two permitted forms and returns the index to
        // carry on from — past the operand, so that a name being asked about is never
        // mistaken for a macro use by the caller.
        std::size_t
        PreprocessorRules::check_defined_form(const std::vector<clang::Token>& tokens,
                                              std::size_t                      defined_index)
        {
            const std::size_t after = defined_index + 1U;

            if ((after < tokens.size()) && (tokens[after].getIdentifierInfo() != nullptr))
            {
                return after + 1U; // 'defined identifier'
            }

            if ((after < tokens.size()) && tokens[after].is(clang::tok::l_paren))
            {
                const std::size_t name = after + 1U;
                if ((name + 1U < tokens.size()) &&
                    (tokens[name].getIdentifierInfo() != nullptr) &&
                    tokens[name + 1U].is(clang::tok::r_paren))
                {
                    return name + 2U; // 'defined ( identifier )'
                }
            }

            reporter.report("R439", tokens[defined_index].getLocation(),
                            "The 'defined' operator is not written in either of the two "
                            "forms the language permits — the identifier in parentheses, "
                            "or the identifier directly after it. What an implementation "
                            "does with anything else is undefined.");

            return after;
        }

        // Whether expanding this macro would put a 'defined' token into the directive.
        //
        // Bounded rather than exhaustive: a replacement list may name further macros,
        // and following them without a limit would loop on a recursive definition — the
        // preprocessor's own no-reexpansion rule does not apply here, because nothing is
        // actually being expanded. Four levels reaches the shapes that occur; a deeper
        // one under-reports, which is the safe direction.
        bool PreprocessorRules::macro_yields_defined(const clang::IdentifierInfo* identifier,
                                                     uint32_t                     depth) const
        {
            static const uint32_t MAXIMUM_DEPTH = 4U;

            if ((identifier == nullptr) || (depth >= MAXIMUM_DEPTH))
            {
                return false;
            }

            const clang::MacroInfo* info = preprocessor.getMacroInfo(identifier);
            if (info == nullptr)
            {
                return false;
            }

            const clang::IdentifierInfo* replacement = nullptr;
            for (const clang::Token& token : info->tokens())
            {
                replacement = token.getIdentifierInfo();
                if (replacement == nullptr)
                {
                    continue;
                }

                if (replacement->getName() == "defined")
                {
                    return true;
                }

                if ((replacement != identifier) &&
                    macro_yields_defined(replacement, depth + 1U))
                {
                    return true;
                }
            }

            return false;
        }

        std::string PreprocessorRules::expanded_defined_message(llvm::StringRef name)
        {
            return "Expanding '" + name.str() +
                   "' here puts a 'defined' token into a conditional-inclusion "
                   "directive. An implementation is not required to treat that token as "
                   "the operator, and they differ on what they do with it, so the result "
                   "is undefined — write 'defined' in the directive itself.";
        }

        // R142 · MISRA C:2025 Rule 20.8 — the controlling expression of a
        // conditional-inclusion directive must come out as 0 or 1. The preprocessor has
        // no Boolean type and takes every non-zero value as true, so a condition
        // carrying an arithmetic value says less than it appears to: nothing in it
        // distinguishes a genuine test from a count that happens not to be zero.
        //
        // Settling this means evaluating the expression, and no callback hands over its
        // value — PPCallbacks reports which branch was taken and nothing more. Until
        // 2026-10-16 only a condition that reduced to ONE integer constant was folded,
        // which left out every operator: `MASK & 4`, `defined( A) + defined( B )`,
        // `-1`, `~0`, `A ? 2: 0`, a character constant. ConditionEvaluator evaluates
        // the whole expression now, and refuses whatever it does not model exactly.
        //
        // Two guards keep it honest. A directive inside a region the preprocessor is
        // already excluding is never evaluated, which is the rule's own amplification
        // and is exactly what CVK_NotEvaluated says. And the value is checked against
        // the branch Clang actually took: where the two disagree the evaluation is
        // wrong, whatever the reason, and nothing is reported.
        void PreprocessorRules::check_condition_value(clang::SourceRange    condition_range,
                                                      clang::SourceLocation location,
                                                      ConditionValueKind    value)
        {
            if (value == CVK_NotEvaluated)
            {
                return; // excluded code: this expression is never evaluated
            }

            if (!in_project_file(location))
            {
                return;
            }

            const std::vector<clang::Token> tokens = tokens_in(condition_range);
            ConditionEvaluator              evaluator(preprocessor);
            PpValue                         result;

            if (!evaluator.evaluate(tokens, result))
            {
                return; // not an expression this can evaluate exactly
            }

            if ((result.bits != 0U) != (value == CVK_True))
            {
                return; // the evaluation and the compiler disagree, so the evaluation is wrong
            }

            if ((result.bits == 0U) || (result.bits == 1U))
            {
                return;
            }

            reporter.report("R142", condition_range.getBegin(),
                            condition_value_message(result.bits, result.is_unsigned));
        }

        // R076, R077 and R078 · MISRA C:2025 Rules 7.1, 7.2 and 7.3 — the constants of a
        // controlling expression.
        //
        // A constant written into #if or #elif is a constant of the program as much as
        // one written into a statement, and neither of the first two rules narrows
        // itself to code that reaches a syntax tree; Rule 7.2's amplification names
        // the conditional-inclusion directives outright. None of it ever becomes an
        // AST literal, though, so chapter 7's detectors, which visit the tree, never
        // saw one. They are asked here, of every constant the directive evaluates: the
        // ones written in it, and the ones the macros it expands bring in -- the
        // latter reported where they are written, in the macro's definition, which is
        // where the tree's detectors report a macro's constant too, so a macro used in
        // a directive and in code yields one finding.
        //
        // What is passed over: a directive the preprocessor does not evaluate (an #elif
        // after a taken branch -- it is not code), the operand of 'defined', the
        // operands of # and ##, and the arguments of a function-like or builtin macro,
        // which the macro may stringize, paste or drop. The macro's own replacement
        // list is read, and the bound on depth stops a macro that names itself.
        //
        // Rule 7.2 is asked in C only. In a directive every constant is of intmax_t or
        // uintmax_t, so the one written without a u suffix that is unsigned there is one
        // too large for intmax_t. MISRA C++ Rule 5.13.4 says it applies to the
        // integer-literals that exist after preprocessing, so its twin is not asked.
        void PreprocessorRules::check_condition_literals(clang::SourceRange    condition_range,
                                                         clang::SourceLocation location,
                                                         ConditionValueKind    value)
        {
            if ((value == CVK_NotEvaluated) || !in_project_file(location))
            {
                return;
            }

            const std::vector<clang::Token>             tokens = tokens_in(condition_range);
            std::unordered_set<const clang::MacroInfo*> visited;

            check_condition_literal_tokens(tokens, false, visited, 0U);
        }

        void PreprocessorRules::check_condition_literal_tokens(
            llvm::ArrayRef<clang::Token> tokens, bool in_macro,
            std::unordered_set<const clang::MacroInfo*>& visited, uint32_t depth)
        {
            constexpr uint32_t kMacroDepth = 32U;

            std::size_t                  index      = 0U;
            std::size_t                  skip_to    = 0U;
            int32_t                      parens     = 0;
            bool                         call       = false;
            const clang::IdentifierInfo* identifier = nullptr;
            const clang::MacroInfo*      info       = nullptr;

            for (index = 0U; index < tokens.size(); ++index)
            {
                // The operands of # and ## are text, not constants.
                if (in_macro &&
                    (((index > 0U) &&
                      tokens[index - 1U].isOneOf(clang::tok::hash, clang::tok::hashhash)) ||
                     (((index + 1U) < tokens.size()) &&
                      tokens[index + 1U].is(clang::tok::hashhash))))
                {
                    continue;
                }

                if (tokens[index].is(clang::tok::numeric_constant))
                {
                    check_condition_constant(tokens[index]);
                    continue;
                }

                identifier = tokens[index].getIdentifierInfo();
                if (identifier == nullptr)
                {
                    continue;
                }

                // The operand of 'defined' is a name being asked about, not expanded.
                if (identifier->isStr("defined"))
                {
                    if (((index + 1U) < tokens.size()) &&
                        tokens[index + 1U].is(clang::tok::l_paren))
                    {
                        index += 2U;
                    }
                    else
                    {
                        index += 1U;
                    }

                    continue;
                }

                info = preprocessor.getMacroInfo(identifier);
                if (info == nullptr)
                {
                    continue;
                }

                call = ((index + 1U) < tokens.size()) &&
                       tokens[index + 1U].is(clang::tok::l_paren) &&
                       (info->isFunctionLike() || info->isBuiltinMacro());

                if (info->isFunctionLike() && !call)
                {
                    continue; // a function-like macro with no argument list is not expanded
                }

                // A builtin's replacement is the compiler's; any other macro's
                // replacement list is part of the expression, once per macro.
                if (!info->isBuiltinMacro() && (depth < kMacroDepth) &&
                    visited.insert(info).second)
                {
                    check_condition_literal_tokens(info->tokens(), true, visited, depth + 1U);
                }

                if (!call)
                {
                    continue;
                }

                // Past the argument list, whose tokens the macro may stringize, paste or
                // drop.
                parens  = 0;
                skip_to = index + 1U;

                for (; skip_to < tokens.size(); ++skip_to)
                {
                    if (tokens[skip_to].is(clang::tok::l_paren))
                    {
                        ++parens;
                    }
                    else if (tokens[skip_to].is(clang::tok::r_paren))
                    {
                        --parens;

                        if (parens == 0)
                        {
                            break;
                        }
                    }
                }

                index = skip_to;
            }
        }

        // One constant of a controlling expression, judged by its spelling.
        void PreprocessorRules::check_condition_constant(const clang::Token& token)
        {
            const std::string spelling = preprocessor.getSpelling(token);
            IntegerSpelling   integer;

            if (!read_integer_constant(spelling, integer))
            {
                return; // a floating constant, which is an error here, or a form not read
            }

            if (is_octal_spelling(spelling))
            {
                reporter.report(twin("R076", "R321"), token.getLocation(),
                                octal_literal_text());
            }

            if (!lang_options.CPlusPlus && !integer.is_unsigned && !integer.overflow &&
                (integer.value > static_cast<uint64_t>(INT64_MAX)))
            {
                reporter.report("R077", token.getLocation(), unsigned_literal_text());
            }

            if (suffix_breaks_lowercase_rule(literal_suffix(spelling), lang_options.CPlusPlus))
            {
                reporter.report(twin("R078", "R323"), token.getLocation(),
                                lowercase_suffix_text());
            }
        }

        // R140 · MISRA C:2025 Rule 20.6 — a macro argument must not contain tokens that
        // look like a preprocessing directive. What the preprocessor does with a
        // directive inside an argument list is undefined, so a conditional written to
        // choose between two arguments may be processed in an order the code does not
        // anticipate — and the argument the programmer expected may not be the one that
        // arrives.
        //
        // MacroArgs cannot answer this. By the time the arguments are handed over the
        // preprocessor has already *processed* any directive among them and kept only
        // the branch it selected, so the tokens that made up the directive are gone —
        // which is precisely why the behaviour is undefined and the rule exists.
        //
        // The invocation's source range survives, though, and re-lexing it recovers the
        // text as written. A directive-like token is a '#' that begins a line somewhere
        // between the macro name and the closing parenthesis.
        void
        PreprocessorRules::check_macro_argument_directives(const clang::Token& macro_name_token,
                                                           clang::SourceRange  range,
                                                           const clang::MacroInfo* info)
        {
            if ((info == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            if (!in_project_file(macro_name_token.getLocation()))
            {
                return;
            }

            // A directive has to begin a line, so an invocation written on one line
            // cannot contain one. Checking that first keeps the re-lex off the common
            // path — most macro invocations are a single line, and this callback fires
            // for every one of them.
            if (source_manager.getSpellingLineNumber(range.getBegin()) ==
                source_manager.getSpellingLineNumber(range.getEnd()))
            {
                return;
            }

            const std::vector<clang::Token> tokens = tokens_in(range);
            for (const clang::Token& token : tokens)
            {
                if (token.is(clang::tok::hash) && token.isAtStartOfLine())
                {
                    reporter.report(twin("R140", "R449"), token.getLocation(),
                                    macro_argument_directive_message());
                    return; // one finding per invocation is enough to act on
                }
            }
        }

        std::string PreprocessorRules::condition_value_message(uint64_t bits, bool is_unsigned)
        {
            return "This controlling expression comes out as " +
                   (is_unsigned ? std::to_string(bits)
                                : std::to_string(static_cast<int64_t>(bits))) +
                   " rather than 0 or 1. The preprocessor has no Boolean type and takes "
                   "anything non-zero as true, so nothing here separates a genuine test "
                   "from an arithmetic value that happens not to be zero. Compare the "
                   "value against what is being asked of it.";
        }

        std::string PreprocessorRules::macro_argument_directive_message()
        {
            return "This macro argument contains what looks like a preprocessing "
                   "directive; what the preprocessor does with one inside an argument "
                   "list is undefined, so the argument that arrives may not be the one "
                   "written. Decide the value before the macro is invoked.";
        }

        void PreprocessorRules::check_macro_name(const clang::Token& macro_name_token)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if (identifier == nullptr)
            {
                return;
            }

            if (identifier->isKeyword(lang_options))
            {
                reporter.report("R138", macro_name_token.getLocation(),
                                keyword_macro_message(identifier->getName()));
            }

            if (is_reserved_macro_name(identifier->getName()))
            {
                reporter.report("R149", macro_name_token.getLocation(),
                                reserved_macro_message(identifier->getName()));
            }
        }

        // The names Rule 20.15 protects, which it takes from Rule 5.10's list: those
        // beginning with an underscore, which the Standard reserves for the
        // implementation, and the macro names and file-scope identifiers the library
        // clause describes in the edition in hand (standard_library_names.hpp) -- whether
        // or not the header that declares one is included, which the guideline says in as
        // many words. The library's names were a documented gap until 2026-10-16; NDEBUG
        // is not one of them, no standard header defining it.
        //
        // The operator that asks whether a macro is defined is the rule's too, but no
        // directive naming it reaches a macro callback -- the compiler refuses it first
        // -- so it is answered on the diagnostic surface instead.
        bool PreprocessorRules::is_reserved_macro_name(llvm::StringRef name) const
        {
            if (name.starts_with("_"))
            {
                return true;
            }

            const LibraryEdition edition = lang_options.C11   ? LibraryEdition::C11
                                           : lang_options.C99 ? LibraryEdition::C99
                                                              : LibraryEdition::C90;

            return is_standard_library_name(std::string_view(name.data(), name.size()),
                                            edition);
        }

        // R066 · MISRA C:2025 Rule 5.4 — macro identifiers must be distinct.
        //
        // Two names an implementation cannot tell apart are one name as far as the
        // program is concerned, and which definition applies is then undefined. Macro
        // replacement runs before any notion of scope exists, so there is no declaration
        // anywhere to show which one a use meant.
        //
        // Three things are compared, and the standard is precise about which:
        //   - the new macro's name against the names of the macros currently defined;
        //   - the new macro's name against *their* parameter names;
        //   - the new macro's own parameter names against each other.
        //
        // The new macro's parameters are deliberately *not* compared against other
        // macros' names: a parameter is live only while its own macro is expanding, and
        // the rule says so outright. That also makes the check order-dependent, which is
        // the standard's own wording — a macro defined before the one it clashes with is
        // not "currently defined" when that one arrives.
        void PreprocessorRules::check_macro_distinct(const clang::Token&     macro_name_token,
                                                     const clang::MacroInfo* info)
        {
            const clang::IdentifierInfo* identifier = macro_name_token.getIdentifierInfo();
            if (identifier == nullptr)
            {
                return;
            }

            const MacroIdentifier* clash = find_clash(identifier->getName());
            if (clash != nullptr)
            {
                reporter.report("R066", macro_name_token.getLocation(),
                                macro_name_clash_message(identifier->getName(), *clash));
            }

            if ((info == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            // The parameters of this definition, against each other. An outright
            // duplicate is a constraint violation the compiler rejects, so what survives
            // to be found here is the case the rule is really about: two names that
            // differ only past the significant-character limit.
            const llvm::ArrayRef<const clang::IdentifierInfo*> parameters = info->params();
            std::string                                        prefix;
            std::size_t                                        outer = 0U;
            std::size_t                                        inner = 0U;

            for (outer = 0U; outer < parameters.size(); ++outer)
            {
                if (parameters[outer] == nullptr)
                {
                    continue;
                }

                prefix = significant_prefix(parameters[outer]->getName());

                for (inner = outer + 1U; inner < parameters.size(); ++inner)
                {
                    if ((parameters[inner] == nullptr) ||
                        (significant_prefix(parameters[inner]->getName()) != prefix))
                    {
                        continue;
                    }

                    reporter.report("R066", macro_name_token.getLocation(),
                                    macro_parameter_clash_message(
                                        identifier->getName(), parameters[outer]->getName(),
                                        parameters[inner]->getName()));

                    return; // one finding per definition; the whole list is rewritten
                }
            }
        }

        // The first recorded identifier a new macro name cannot be told apart from, or
        // nullptr. A macro of exactly this name is passed over: that is a redefinition,
        // which chapter 20 governs, not a question of two names being confusable.
        const PreprocessorRules::MacroIdentifier*
        PreprocessorRules::find_clash(llvm::StringRef name) const
        {
            const auto bucket = macro_identifiers.find(significant_prefix(name));
            if (bucket == macro_identifiers.end())
            {
                return nullptr;
            }

            for (const MacroIdentifier& candidate : bucket->second)
            {
                if (candidate.owner.empty() && (candidate.name == name))
                {
                    continue;
                }

                return &candidate;
            }

            return nullptr;
        }

        // A macro name is not an external identifier, so it takes the wider of the two
        // limits — 63 characters in C99 and later, 31 in C90. See significant_name.hpp
        // for why the Standard's minimum is used rather than the compiler's own.
        std::string PreprocessorRules::significant_prefix(llvm::StringRef name) const
        {
            return detail::significant_prefix(
                name, internal_significant_characters(lang_options.C99));
        }

        // Whether a definition is the project's own, and so one Rule 5.4 may compare
        // against. A standard header's macros and the compiler's predefines are not.
        //
        // This is a deliberate narrowing, and it was measured rather than assumed. The
        // rule says "the macros that are currently defined", which taken literally
        // includes every one a system header brought in — and on this toolchain that
        // reads far too widely, because the MSVC SAL annotation headers define hundreds
        // of function-like macros whose parameters are called 'n', 'x', 'size', 'count',
        // 'type', 'expr', 'cond'. A probe of 34 ordinary project macro names collided
        // with 11 of them. Every such finding is unactionable — the offending name is
        // inside the implementation's own headers, which Rule 5.10 reserves to the
        // implementation precisely so a project need not reason about them — and it
        // would appear or vanish with the platform rather than with the code.
        //
        // A project header is not narrowed away: a macro it defines is in force where the
        // main file defines its own, and that clash is exactly what the rule is for.
        //
        // Same reasoning, and the same seam, as chapter 21's isInSystemMacro test: a
        // macro the project writes is a choice it made; one a standard header writes
        // is not.
        bool PreprocessorRules::is_project_macro(clang::SourceLocation location) const
        {
            return location.isValid() && !source_manager.isInSystemHeader(location) &&
                   !source_manager.isWrittenInBuiltinFile(location) &&
                   !source_manager.isWrittenInCommandLineFile(location);
        }

        void PreprocessorRules::record_macro_identifiers(llvm::StringRef         name,
                                                         const clang::MacroInfo* info)
        {
            remember(name, llvm::StringRef());

            if ((info == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            for (const clang::IdentifierInfo* parameter : info->params())
            {
                // __VA_ARGS__ is synthesised for a variadic macro rather than written by
                // the programmer, so it is not one of the names this rule is about.
                if ((parameter != nullptr) && (parameter->getName() != "__VA_ARGS__"))
                {
                    remember(parameter->getName(), name);
                }
            }
        }

        void PreprocessorRules::forget_macro_identifiers(llvm::StringRef         name,
                                                         const clang::MacroInfo* info)
        {
            forget(name, llvm::StringRef());

            if ((info == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            for (const clang::IdentifierInfo* parameter : info->params())
            {
                if ((parameter != nullptr) && (parameter->getName() != "__VA_ARGS__"))
                {
                    forget(parameter->getName(), name);
                }
            }
        }

        void PreprocessorRules::remember(llvm::StringRef name, llvm::StringRef owner)
        {
            std::vector<MacroIdentifier>& bucket = macro_identifiers[significant_prefix(name)];

            for (const MacroIdentifier& recorded : bucket)
            {
                if ((recorded.name == name) && (recorded.owner == owner))
                {
                    return; // already in force — a redefinition repeats the same names
                }
            }

            bucket.push_back(MacroIdentifier{ name.str(), owner.str() });
        }

        void PreprocessorRules::forget(llvm::StringRef name, llvm::StringRef owner)
        {
            const auto bucket = macro_identifiers.find(significant_prefix(name));
            if (bucket == macro_identifiers.end())
            {
                return;
            }

            std::vector<MacroIdentifier>& recorded = bucket->second;
            std::size_t                   index    = 0U;

            for (index = 0U; index < recorded.size(); ++index)
            {
                if ((recorded[index].name == name) && (recorded[index].owner == owner))
                {
                    recorded.erase(recorded.begin() + static_cast<std::ptrdiff_t>(index));
                    break;
                }
            }

            if (recorded.empty())
            {
                macro_identifiers.erase(bucket);
            }
        }

        // R144 · MISRA C:2025 Rule 20.10 — the stringizing and token-pasting operators
        // should not be used: where several appear in one replacement list the order in
        // which they apply is unspecified, and identifiers assembled by pasting cannot
        // be found by searching the source.
        // R145 · Rule 20.11 — a parameter following # must not then be followed by ##.
        // R146 · Rule 20.12 — a parameter used as an operand of # or ## must not also
        // be used elsewhere in the same replacement list: an operand of those operators
        // is not macro-expanded first, while the same parameter used ordinarily is, so
        // one name in one macro stands for two different things.
        //
        // Each rule is reported at most once per definition, at the macro's name.
        void PreprocessorRules::check_macro_operators(const clang::Token&     macro_name_token,
                                                      const clang::MacroInfo* info)
        {
            if (info == nullptr)
            {
                return;
            }

            const llvm::ArrayRef<clang::Token> tokens        = info->tokens();
            const bool                         function_like = info->isFunctionLike();
            const size_t                       count         = tokens.size();

            std::vector<bool> is_operand(count, false);
            bool              uses_operator = false;
            size_t            index         = 0U;

            for (index = 0U; index < count; ++index)
            {
                if (tokens[index].is(clang::tok::hashhash))
                {
                    uses_operator = true;
                    if (index > 0U)
                    {
                        is_operand[index - 1U] = true;
                    }
                    if ((index + 1U) < count)
                    {
                        is_operand[index + 1U] = true;
                    }
                }
                else if (function_like && tokens[index].is(clang::tok::hash))
                {
                    // In a function-like macro a # must be followed by a parameter, so
                    // this is the stringizing operator. In an object-like macro a # is
                    // just a token and no operator is involved.
                    uses_operator = true;
                    if ((index + 1U) < count)
                    {
                        is_operand[index + 1U] = true;
                    }
                }
            }

            if (uses_operator)
            {
                reporter.report(twin("R144", "R445"), macro_name_token.getLocation(),
                                hash_operator_message());
            }

            if (!function_like)
            {
                return; // the remaining two rules are about parameters
            }

            // 20.11 — the sequence '# parameter ##'.
            for (index = 0U; (index + 2U) < count; ++index)
            {
                if (tokens[index].is(clang::tok::hash) &&
                    (info->getParameterNum(tokens[index + 1U].getIdentifierInfo()) >= 0) &&
                    tokens[index + 2U].is(clang::tok::hashhash))
                {
                    reporter.report(twin("R145", "R446"), macro_name_token.getLocation(),
                                    hash_then_paste_message());
                    break;
                }
            }

            // 20.12 is NOT answered here. Its condition is about the argument a caller
            // supplies, not about the replacement list alone, so it is asked at the
            // expansion — check_mixed_parameter_expansion.
        }

        // R141 · MISRA C:2025 Rule 20.7 — an expression that comes out of a macro
        // parameter must be delimited.
        //
        // The classic defect. `#define M1(x, y) ( x * y )` invoked as M1(1 + 2, 3 + 4)
        // expands to `( 1 + 2 * 3 + 4 )`, which is 11 where 21 was meant: the argument
        // arrives as a token sequence, not as a value, so the surrounding operators bind
        // into the middle of it.
        //
        // What counts as delimited is wider than "wrapped in parentheses", and the
        // standard is explicit about it: parentheses, square brackets, braces or commas
        // all serve. So `#define CALL(A, I) f( I, A[ I ] )` is compliant — every
        // occurrence has a delimiter on each side — and the rule says as much.
        //
        // Two kinds of occurrence are not expressions at all and are passed over. An
        // operand of # or ## is text rather than a value, which the standard shows with
        // `#define M3(x) a ## x = ( x )`; and a parameter used as a member name after
        // '.' or '->' names a member, which it shows with `( S ).M`.
        //
        // The rule is written about the *fully-expanded* macro, and the delimiter may
        // be the argument's own: `M1( ( 1 + 2 ), ( 3 + 4 ) )` is compliant against the
        // very definition `M1( 1 + 2, 3 + 4 )` is not. So this only READS the definition
        // -- which parameters it uses as an expression with no delimiter on a side
        // (DelimiterReading) -- and the finding is made at each expansion, from the
        // argument passed (check_argument_delimiters). A macro never expanded, or never
        // given an expression for such a parameter, yields nothing. It was judged here
        // until 2026-12-05, which reported FreeRTOS's crQUEUE_SEND, a macro the build
        // never expands, and every definition only some calls would have made unsafe.
        void PreprocessorRules::check_parameter_delimiters(const clang::Token& macro_name_token,
                                                           const clang::MacroInfo* info)
        {
            if ((info == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            const llvm::ArrayRef<clang::Token> tokens = info->tokens();
            const std::size_t                  count  = tokens.size();
            std::size_t                        index  = 0U;
            std::vector<PendingNeighbour>      pending;
            DelimiterReading                   reading;

            static_cast<void>(macro_name_token);

            // A replacement list that begins with '<' and ends with '>' makes a header
            // name -- `#define HEADER_OF( leaf) <leaf.h>` -- and no expression begins
            // with '<', so nothing in it is an expression to delimit.
            if ((count >= 2U) && tokens.front().is(clang::tok::less) &&
                tokens.back().is(clang::tok::greater))
            {
                return;
            }

            for (index = 0U; index < count; ++index)
            {
                if (info->getParameterNum(tokens[index].getIdentifierInfo()) < 0)
                {
                    continue;
                }

                // An operand of # or ## is not an expression: it is spelled or pasted.
                if (((index > 0U) &&
                     tokens[index - 1U].isOneOf(clang::tok::hash, clang::tok::hashhash)) ||
                    ((index + 1U) < count) && tokens[index + 1U].is(clang::tok::hashhash))
                {
                    continue;
                }

                // A member name is not an expression either.
                if ((index > 0U) &&
                    tokens[index - 1U].isOneOf(clang::tok::period, clang::tok::arrow))
                {
                    continue;
                }

                // Nor is a name being *declared*. `#define DECLARE(base) int base;`
                // uses the parameter as a declarator, where no operator can bind to it
                // and parentheses would not even be legal. The rationale says as much:
                // delimiters are unnecessary where no operators are involved.
                //
                // A keyword is not the only way to spell the type, and the missing half
                // was a FALSE POSITIVE rather than the under-report the comment here
                // claimed until 2026-09-16. `int32_t base;` reads at this layer as two
                // plain identifiers -- types do not exist yet -- so the keyword test
                // failed, the delimiter test then ran, and the declaration was reported.
                // Every project that follows Dir 4.6 spells its types that way, so the
                // directive MISRA requires manufactured violations of this rule.
                // Measured: the same macro written with `int` was clean and with
                // `int32_t` was not.
                //
                // What settles it without a type system is C's grammar: two adjacent
                // identifiers are never an expression. So an identifier before the
                // parameter means a declaration, provided what follows the parameter
                // ends a declarator rather than carrying on an expression.
                const bool declared_after_keyword =
                    (index > 0U) && is_declaration_specifier(tokens[index - 1U]);

                //
                // The declarator may also END the replacement list -- Lua's `#define
                // LUAI_DDEC( dec) LUAI_FUNC dec` -- where nothing follows it at all, and
                // the type before it may itself be a parameter -- `#define DECLARE( T, v)
                // T v;` -- since two adjacent identifiers are still no expression. A ':'
                // ends a bit-field's declarator, `T name: 3U;`.
                //
                // Two adjacent identifiers are no expression only while the identifier
                // is one. <iso646.h>'s `not` and `and`, or a project's `#define PLUS +`,
                // are identifiers here and operators once expanded, so `not x` and `a
                // PLUS b` are the expressions they look like and stay asked
                // (names_an_operator_macro). A name no macro holds yet may be defined as
                // one before this macro is expanded -- `#define NEG( x) MINUS x` above
                // `#define MINUS -` -- so it is asked again at each expansion
                // (check_argument_delimiters).
                const bool declared_after_typedef =
                    (index > 0U) && tokens[index - 1U].is(clang::tok::identifier) &&
                    !names_an_operator_macro(tokens[index - 1U].getIdentifierInfo()) &&
                    (((index + 1U) == count) ||
                     tokens[index + 1U].isOneOf(clang::tok::semi, clang::tok::comma,
                                                clang::tok::l_square, clang::tok::equal,
                                                clang::tok::r_paren, clang::tok::colon));

                if (declared_after_keyword)
                {
                    continue;
                }

                if (declared_after_typedef)
                {
                    note_pending_neighbour(info, tokens[index - 1U], tokens[index], pending);
                    continue;
                }

                // Declarations again, in the shapes a header that generates them writes
                // and the tests above did not reach. Each is told by a keyword no
                // expression can hold, which is what makes it certain rather than
                // likely.
                //
                // A TYPE NAME followed by a qualifier: `( T const * )`, `T volatile *p`.
                // A qualifier never follows an expression.
                if (((index + 1U) < count) && is_type_qualifier(tokens[index + 1U]))
                {
                    continue;
                }

                // A DECLARATOR after a pointer to a type that a keyword opens:
                // `static T *name`, `T const *name`, `struct name##_s *name`, `typedef
                // ret (*name)(void)`. In C a keyword of a declaration appears in an
                // expression only inside the parentheses of a cast or a sizeof, and
                // never with a '*' and a name after it.
                if (declared_after_pointer(tokens, index))
                {
                    continue;
                }

                // A DECLARATOR or tag after an attribute or alignment specifier:
                // `__attribute__((weak)) fn`, `struct __attribute__((packed)) tag`. No
                // expression holds one.
                if (follows_attribute(tokens, index))
                {
                    continue;
                }

                // More kinds of use that are no expression either, found when the rule
                // began to read project headers, where macros of every kind live. Each
                // is told by the tokens around the parameter, which the grammar leaves
                // no other reading of.
                //
                // A TYPE NAME, handed to a cast or a sizeof: `cast( t *, p )`. A
                // parameter followed by one or more '*' and then ')' or ',' ends no
                // expression -- `x * )` is not one -- so it is a type.
                if (names_a_pointer_type(tokens, index))
                {
                    continue;
                }

                // A type name declaring something: `t __xy[ 2 ];`, `( type __x, ...`,
                // `T v;`. A parameter directly followed by an identifier -- the
                // replacement list's own or another parameter -- is the type of a
                // declaration, since two adjacent identifiers are never an expression,
                // unless the identifier is an operator in disguise (`a and b`).
                if (((index + 1U) < count) && tokens[index + 1U].is(clang::tok::identifier) &&
                    !names_an_operator_macro(tokens[index + 1U].getIdentifierInfo()))
                {
                    note_pending_neighbour(info, tokens[index + 1U], tokens[index], pending);
                    continue;
                }

                // A declarator whose type is written with typeof: musl's `__typeof__(
                // x) x __asm__( #y )`. The group before the parameter is then a type,
                // not an operand.
                if (follows_typeof(tokens, index))
                {
                    continue;
                }

                // A piece of a STRING LITERAL: `"" s` concatenates, so the argument must
                // itself be a string literal and cannot be an expression to bind into.
                if (((index > 0U) && tokens[index - 1U].is(clang::tok::string_literal)) ||
                    (((index + 1U) < count) &&
                     tokens[index + 1U].is(clang::tok::string_literal)))
                {
                    continue;
                }

                // An OPERATOR, passed in as a token: `( v1) op ( v2 )`, `a[ i ] op b`,
                // `s->m op t->m`. A parameter standing between two operands can only be
                // one.
                if (is_operator_position(tokens, index))
                {
                    continue;
                }

                // A whole expression STATEMENT: `{ pre; grow(); pos; }`, Lua's
                // luaD_checkstackaux. Between a '{', ';' or '}' -- or the start of the list
                // -- and a ';', nothing is left on either side to bind into it.
                if (((index == 0U) ||
                     tokens[index - 1U].isOneOf(clang::tok::l_brace, clang::tok::semi,
                                                clang::tok::r_brace)) &&
                    ((index + 1U) < count) && tokens[index + 1U].is(clang::tok::semi))
                {
                    continue;
                }

                const bool left = (index > 0U) && is_left_delimiter(tokens[index - 1U]);
                const bool right =
                    ((index + 1U) < count) && is_right_delimiter(tokens[index + 1U]);

                if (!left || !right)
                {
                    const clang::IdentifierInfo* parameter = tokens[index].getIdentifierInfo();

                    if (std::find(reading.undelimited.begin(), reading.undelimited.end(),
                                  parameter) == reading.undelimited.end())
                    {
                        reading.undelimited.push_back(parameter);
                    }
                }
            }

            reading.pending = std::move(pending);

            if (!reading.undelimited.empty() || !reading.pending.empty())
            {
                delimiter_readings[info] = std::move(reading);
            }
        }

        // An identifier beside a parameter that let the parameter pass as a type or a
        // declarator, but that no macro holds yet: it may still be defined as an
        // operator before this macro is expanded. A parameter of the macro cannot be.
        void PreprocessorRules::note_pending_neighbour(const clang::MacroInfo*        info,
                                                       const clang::Token&            neighbour,
                                                       const clang::Token&            parameter,
                                                       std::vector<PendingNeighbour>& pending)
        {
            const clang::IdentifierInfo* identifier = neighbour.getIdentifierInfo();

            if ((identifier == nullptr) || identifier->hasMacroDefinition() ||
                (info->getParameterNum(identifier) >= 0))
            {
                return;
            }

            pending.push_back({ identifier, parameter.getIdentifierInfo() });
        }

        // R141 at an expansion: the definition's undelimited parameters, and those a
        // name beside them has made operands since (an operator macro defined after the
        // macro), each asked of the argument this expansion passes for it. One finding
        // per expansion, at the invocation -- where its text was written, so a macro
        // whose own definition invokes another is reported once, in that definition --
        // with the definition it expands beside it.
        //
        // A macro a system header or the implementation defines is not asked: its
        // replacement list is the library's, and the argument this rule would judge is
        // judged against text the project cannot change.
        void PreprocessorRules::check_argument_delimiters(const clang::Token& macro_name_token,
                                                          const clang::MacroInfo* info,
                                                          const clang::MacroArgs* args)
        {
            if ((info == nullptr) || (args == nullptr) || delimiter_readings.empty())
            {
                return;
            }

            const auto entry = delimiter_readings.find(info);
            if (entry == delimiter_readings.end())
            {
                return;
            }

            const clang::SourceLocation defined = info->getDefinitionLoc();
            if (defined.isInvalid() || source_manager.isInSystemHeader(defined) ||
                !source_manager.getFileEntryRefForID(source_manager.getFileID(defined))
                     .has_value())
            {
                return;
            }

            std::vector<const clang::IdentifierInfo*> asked = entry->second.undelimited;

            for (const PendingNeighbour& candidate : entry->second.pending)
            {
                if (names_an_operator_macro(candidate.neighbour) &&
                    (std::find(asked.begin(), asked.end(), candidate.parameter) == asked.end()))
                {
                    asked.push_back(candidate.parameter);
                }
            }

            for (const clang::IdentifierInfo* parameter : asked)
            {
                const int number = info->getParameterNum(parameter);

                if ((number < 0) ||
                    (static_cast<unsigned>(number) >= args->getNumMacroArguments()))
                {
                    continue;
                }

                if (!argument_needs_delimiting(
                        args->getUnexpArgument(static_cast<unsigned>(number))))
                {
                    continue;
                }

                const std::string macro =
                    macro_name_token.getIdentifierInfo() != nullptr
                        ? macro_name_token.getIdentifierInfo()->getName().str()
                        : std::string();

                reporter.report(
                    "R141", macro_name_token.getLocation(),
                    undelimited_argument_message(parameter->getName(), macro),
                    RuleReporter::Placement::Written,
                    { RuleReporter::Also{
                        defined, "Macro '" + macro + "' is defined here, using '" +
                                     parameter->getName().str() + "' undelimited." } });

                return; // one finding per expansion; one parenthesis pair is the fix
            }
        }

        // Whether an argument is an expression an operator beside it could bind into the
        // middle of: one with a binary, conditional or assignment operator outside every
        // bracket it holds. A name, a constant, a call, an index, a member or an argument
        // the caller parenthesised has none -- `M1( ( 1 + 2 ), ( 3 + 4 ) )` is the
        // standard's compliant call -- and neither has a unary operator, which binds
        // tighter than any binary one beside it (`M1( -1, 3 )`).
        bool PreprocessorRules::argument_needs_delimiting(const clang::Token* tokens)
        {
            int32_t     depth   = 0;
            std::size_t index   = 0U;
            bool        operand = false;
            bool        found   = false;

            if (tokens == nullptr)
            {
                return false;
            }

            for (index = 0U; !tokens[index].is(clang::tok::eof); ++index)
            {
                const clang::Token& token = tokens[index];

                // A ';' or a brace outside every bracket makes the argument statements or
                // declarations -- SQLite's MUTEX_LOGIC( sqlite3_mutex *mutex; ) -- and
                // no expression at all: nothing in it is an operand to bind into.
                if ((depth == 0) && token.isOneOf(clang::tok::semi, clang::tok::l_brace))
                {
                    return false;
                }

                if ((depth == 0) && operand && is_critical_operator(token.getKind()))
                {
                    found = true;
                }

                // Whether the NEXT operator would be binary: one that follows a value.
                operand = token.isOneOf(clang::tok::identifier, clang::tok::numeric_constant,
                                        clang::tok::string_literal, clang::tok::char_constant,
                                        clang::tok::r_paren, clang::tok::r_square,
                                        clang::tok::plusplus, clang::tok::minusminus) ||
                          (token.getIdentifierInfo() != nullptr);

                if (token.isOneOf(clang::tok::l_paren, clang::tok::l_square,
                                  clang::tok::l_brace))
                {
                    ++depth;
                }
                else if (token.isOneOf(clang::tok::r_paren, clang::tok::r_square,
                                       clang::tok::r_brace))
                {
                    --depth;
                }
            }

            return found;
        }

        // Whether a parameter is followed by one or more '*' and then by ')' or ',' --
        // the shape of a pointer type name in a cast or an argument list, which no
        // expression has.
        bool PreprocessorRules::names_a_pointer_type(llvm::ArrayRef<clang::Token> tokens,
                                                     std::size_t                  index)
        {
            std::size_t after = index + 1U;

            if ((after >= tokens.size()) || !tokens[after].is(clang::tok::star))
            {
                return false;
            }

            while ((after < tokens.size()) && tokens[after].is(clang::tok::star))
            {
                ++after;
            }

            return (after < tokens.size()) &&
                   tokens[after].isOneOf(clang::tok::r_paren, clang::tok::comma);
        }

        // Whether a parameter stands between two operands, which makes it a binary
        // operator. The token after it opens an operand, and the token before it ends
        // one: an identifier, a constant or a ']' always does, and a ')' does when it
        // closes a group that is itself an operand -- a call's argument list, or the
        // operand of a cast, because what precedes the group is an identifier, a ')'
        // or a ']'. `( T) f ( x )`, a cast of a call, does not qualify: what precedes
        // the group there is the start of the list or an operator, so the group may be
        // the cast and the parameter the function, which is an expression.
        bool PreprocessorRules::is_operator_position(llvm::ArrayRef<clang::Token> tokens,
                                                     std::size_t                  index)
        {
            if ((index == 0U) || ((index + 1U) >= tokens.size()) ||
                !tokens[index + 1U].isOneOf(clang::tok::identifier,
                                            clang::tok::numeric_constant, clang::tok::l_paren))
            {
                return false;
            }

            if (tokens[index - 1U].isOneOf(clang::tok::identifier, clang::tok::numeric_constant,
                                           clang::tok::r_square))
            {
                return true;
            }

            if ((index < 2U) || !tokens[index - 1U].is(clang::tok::r_paren))
            {
                return false;
            }

            int32_t     depth = 0;
            std::size_t open  = index - 1U;

            while (true)
            {
                if (tokens[open].is(clang::tok::r_paren))
                {
                    ++depth;
                }
                else if (tokens[open].is(clang::tok::l_paren))
                {
                    --depth;
                }

                if (depth == 0)
                {
                    break;
                }

                if (open == 0U)
                {
                    return false; // unbalanced
                }

                --open;
            }

            return (open > 0U) &&
                   tokens[open - 1U].isOneOf(clang::tok::identifier, clang::tok::r_paren,
                                             clang::tok::r_square);
        }

        // Whether a parameter directly follows a parenthesised group that typeof or
        // decltype opens, which makes the group a type and the parameter the name it
        // declares.
        bool PreprocessorRules::follows_typeof(llvm::ArrayRef<clang::Token> tokens,
                                               std::size_t                  index)
        {
            if ((index < 3U) || !tokens[index - 1U].is(clang::tok::r_paren))
            {
                return false;
            }

            int32_t     depth = 0;
            std::size_t open  = index - 1U;

            while (true)
            {
                if (tokens[open].is(clang::tok::r_paren))
                {
                    ++depth;
                }
                else if (tokens[open].is(clang::tok::l_paren))
                {
                    --depth;
                }

                if (depth == 0)
                {
                    break;
                }

                if (open == 0U)
                {
                    return false; // unbalanced
                }

                --open;
            }

            return (open > 0U) && tokens[open - 1U].isOneOf(clang::tok::kw_typeof,
                                                            clang::tok::kw_typeof_unqual,
                                                            clang::tok::kw_decltype);
        }

        // Where the parenthesised group closed by the ')' at 'close' opens, or the size
        // of the list when the parentheses do not balance.
        std::size_t PreprocessorRules::group_opening(llvm::ArrayRef<clang::Token> tokens,
                                                     std::size_t                  close)
        {
            int32_t     depth = 0;
            std::size_t open  = close;

            while (true)
            {
                if (tokens[open].is(clang::tok::r_paren))
                {
                    ++depth;
                }
                else if (tokens[open].is(clang::tok::l_paren))
                {
                    --depth;
                }

                if (depth == 0)
                {
                    return open;
                }

                if (open == 0U)
                {
                    return tokens.size(); // unbalanced
                }

                --open;
            }
        }

        // Whether a parameter directly follows the group of an attribute or an
        // alignment specifier -- `__attribute__((weak)) fn`, `struct
        // __attribute__((packed)) tag`, `_Alignas( 8) T` -- which makes it the type
        // or the name of a declaration.
        bool PreprocessorRules::follows_attribute(llvm::ArrayRef<clang::Token> tokens,
                                                  std::size_t                  index)
        {
            if ((index < 2U) || !tokens[index - 1U].is(clang::tok::r_paren))
            {
                return false;
            }

            const std::size_t open = group_opening(tokens, index - 1U);

            return (open > 0U) && (open < tokens.size()) &&
                   is_specifier_group(tokens[open - 1U]);
        }

        // The keywords whose parenthesised group belongs to a declaration and to
        // nothing else.
        bool PreprocessorRules::is_specifier_group(const clang::Token& token)
        {
            return token.isOneOf(clang::tok::kw___attribute, clang::tok::kw___declspec,
                                 clang::tok::kw__Alignas, clang::tok::kw_alignas);
        }

        bool PreprocessorRules::is_type_qualifier(const clang::Token& token)
        {
            return token.isOneOf(clang::tok::kw_const, clang::tok::kw_volatile,
                                 clang::tok::kw_restrict, clang::tok::kw__Atomic);
        }

        // Whether a parameter is the name a pointer declarator declares: preceded by a
        // run of '*' (and qualifiers between them), possibly inside the parenthesis of
        // a declarator -- `(*name)` -- with a type before it that a keyword of a
        // declaration opens (opens_a_type).
        bool PreprocessorRules::declared_after_pointer(llvm::ArrayRef<clang::Token> tokens,
                                                       std::size_t                  index) const
        {
            std::size_t at         = index;
            std::size_t first_star = tokens.size();

            while ((at > 0U) &&
                   (tokens[at - 1U].is(clang::tok::star) || is_type_qualifier(tokens[at - 1U])))
            {
                --at;

                if (tokens[at].is(clang::tok::star))
                {
                    first_star = at;
                }
            }

            if (first_star == tokens.size())
            {
                return false;
            }

            at = first_star;
            while ((at > 0U) && tokens[at - 1U].is(clang::tok::l_paren))
            {
                --at;
            }

            return opens_a_type(tokens, at);
        }

        // Whether the tokens just before 'end' are a type that a keyword of a
        // declaration opens: walking back over identifiers, pastes and attribute
        // groups, a keyword of a declaration is met before anything else is. So
        // `static T`, `T const`, `struct name ## _s` and `typedef ret` qualify, and a
        // bare `T` or `a` does not -- `T *name` and `a * b` are the same tokens, and
        // only the expansion could tell them apart. An identifier that stands for an
        // operator ends the walk, as it ends the type.
        bool PreprocessorRules::opens_a_type(llvm::ArrayRef<clang::Token> tokens,
                                             std::size_t                  end) const
        {
            std::size_t         at    = end;
            std::size_t         open  = 0U;
            const clang::Token* token = nullptr;

            while (at > 0U)
            {
                token = &tokens[at - 1U];

                if (is_declaration_specifier(*token))
                {
                    return true;
                }

                if (token->is(clang::tok::r_paren))
                {
                    open = group_opening(tokens, at - 1U);

                    return (open > 0U) && (open < tokens.size()) &&
                           (is_specifier_group(tokens[open - 1U]) ||
                            tokens[open - 1U].isOneOf(clang::tok::kw_typeof,
                                                      clang::tok::kw_typeof_unqual,
                                                      clang::tok::kw_decltype));
                }

                if (!token->is(clang::tok::hashhash) &&
                    (!token->is(clang::tok::identifier) ||
                     names_an_operator_macro(token->getIdentifierInfo())))
                {
                    return false;
                }

                --at;
            }

            return false;
        }

        // Whether an identifier in a replacement list names an object-like macro in
        // force here whose replacement is operators and nothing else -- <iso646.h>'s
        // `not` and `and`, a project's `#define PLUS +`. Such a name is an operator
        // once expanded, so a parameter beside it is an operand, however much the two
        // identifiers look like a type and a name. A macro defined only after this one
        // is not known here, and is taken for the identifier it is at this point.
        bool PreprocessorRules::names_an_operator_macro(
            const clang::IdentifierInfo* identifier) const
        {
            if ((identifier == nullptr) || !identifier->hasMacroDefinition())
            {
                return false;
            }

            const clang::MacroInfo* info = preprocessor.getMacroInfo(identifier);

            if ((info == nullptr) || info->isFunctionLike() || (info->getNumTokens() == 0U))
            {
                return false;
            }

            for (const clang::Token& replacement : info->tokens())
            {
                if ((replacement.getIdentifierInfo() != nullptr) || replacement.isLiteral())
                {
                    return false;
                }
            }

            return true;
        }

        bool PreprocessorRules::is_declaration_specifier(const clang::Token& token)
        {
            return token.isOneOf(
                       clang::tok::kw_int, clang::tok::kw_char, clang::tok::kw_long,
                       clang::tok::kw_short, clang::tok::kw_unsigned, clang::tok::kw_signed,
                       clang::tok::kw_float, clang::tok::kw_double, clang::tok::kw_void,
                       clang::tok::kw__Bool, clang::tok::kw_const, clang::tok::kw_volatile,
                       clang::tok::kw_restrict, clang::tok::kw_struct, clang::tok::kw_union,
                       clang::tok::kw_enum, clang::tok::kw_static, clang::tok::kw_extern,
                       clang::tok::kw_typedef, clang::tok::kw_register, clang::tok::kw_inline,
                       clang::tok::kw__Atomic, clang::tok::kw__Complex,
                       clang::tok::kw__Imaginary) ||
                   token.isOneOf(clang::tok::kw__Thread_local, clang::tok::kw___thread,
                                 clang::tok::kw__Noreturn, clang::tok::kw_auto);
        }

        bool PreprocessorRules::is_left_delimiter(const clang::Token& token)
        {
            return token.isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace,
                                 clang::tok::comma);
        }

        bool PreprocessorRules::is_right_delimiter(const clang::Token& token)
        {
            // '[' closes the question on the left of a subscript: the standard's own
            // CALL example relies on it.
            return token.isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace,
                                 clang::tok::comma, clang::tok::l_square);
        }

        std::string PreprocessorRules::undelimited_argument_message(llvm::StringRef parameter,
                                                                    llvm::StringRef macro)
        {
            return "The argument passed for '" + parameter.str() + "' is an expression, and '" +
                   macro.str() +
                   "' uses that parameter undelimited. An argument arrives as tokens rather "
                   "than a value, so an operator beside the parameter binds into the middle "
                   "of this one: parenthesise the argument here, or the parameter where the "
                   "macro is defined.";
        }

        // R200 · MISRA C:2025 Rule 23.7 — reports a macro whose generic
        // selection evaluates its argument more than once.
        //
        // The controlling expression of a generic selection is never evaluated: only
        // its type is read. So where a macro hands one of its own arguments to a
        // generic selection, whatever that argument does has to happen somewhere else
        // in the replacement list — and the same number of times whichever association
        // the type picks, or a caller's side effect appears and disappears with the
        // type it passed.
        //
        // This is a rule about a *replacement list*, so it belongs to no syntax tree.
        // By the time a generic selection reaches an AST it has been expanded, and the
        // repetition the rule is about is exactly what expansion resolves — which is
        // why chapter 23's one preprocessor rule lives here rather than in the chapter
        // file, in common with R066 (5.4).
        void PreprocessorRules::check_generic_argument_uses(const clang::MacroInfo* info)
        {
            std::size_t index = 0U;

            if (!info->isFunctionLike() || (info->getNumParams() == 0U))
            {
                return; // no argument to be handed anywhere
            }

            for (index = 0U; index < info->tokens().size(); ++index)
            {
                if (info->tokens()[index].is(clang::tok::kw__Generic))
                {
                    check_generic_selection(info, index);
                }
            }
        }

        // One generic selection in a replacement list, at the given token index.
        //
        // The selection is read out of the tokens as written: '_Generic (' then the
        // controlling expression, then one association per top-level comma, each of
        // them a type name, a colon, and a result expression. Then, for every parameter
        // the controlling expression names, the parameter's occurrences are counted in
        // each result and in whatever sits outside the selection. Association i costs
        // 'outside + result[i]' evaluations, and the rule asks for that to be 1 for
        // every i.
        //
        // Two of the three answers are reported and one is not, which is deliberate.
        // Counts that differ between associations, and counts that agree on a number
        // above one, are both non-compliant whatever else is true — the rule's
        // exception needs the argument to appear *nowhere* outside the controlling
        // expression, so it cannot rescue either. A count of zero everywhere is where
        // the exception lives, and telling an exempt type query from a macro that
        // simply drops its argument needs to know whether every result is a constant
        // expression, which a replacement list cannot say: a function-like macro
        // yielding a constant is written exactly like a call. Nothing is claimed there.
        void PreprocessorRules::check_generic_selection(const clang::MacroInfo* info,
                                                        std::size_t             generic)
        {
            const llvm::ArrayRef<clang::Token> body = info->tokens();

            if (((generic + 1U) >= body.size()) || !body[generic + 1U].is(clang::tok::l_paren))
            {
                return;
            }

            const std::size_t open  = generic + 1U;
            const std::size_t close = matching_paren(body, open);
            if (close == body.size())
            {
                return; // unbalanced, so the macro will not compile in any case
            }

            const std::vector<std::pair<std::size_t, std::size_t>> parts =
                split_at_commas(body, open, close);
            if (parts.size() < 2U)
            {
                return; // a controlling expression and no association
            }

            std::vector<std::pair<std::size_t, std::size_t>> results;
            std::size_t                                      index  = 0U;
            std::size_t                                      result = 0U;

            for (index = 1U; index < parts.size(); ++index)
            {
                if (!association_result(body, parts[index].first, parts[index].second, result))
                {
                    return; // an association with no colon: not a shape this can read
                }

                results.emplace_back(result, parts[index].second);
            }

            // The counting below is a count of *tokens*, and that equals a count of
            // evaluations only where nothing defers, suppresses or branches around
            // one. Where something does, no claim is made. The controlling expression
            // is exempt from the scan on purpose: it is never evaluated, so nothing in
            // it can change a count — and the standard's own compliant idiom writes a
            // conditional operator there.
            const llvm::ArrayRef<clang::Token> before = body.slice(0U, generic);
            const llvm::ArrayRef<clang::Token> after =
                body.slice(close + 1U, body.size() - close - 1U);

            if (defers_evaluation(before) || defers_evaluation(after))
            {
                return;
            }

            for (index = 0U; index < results.size(); ++index)
            {
                if (defers_evaluation(body.slice(results[index].first,
                                                 results[index].second - results[index].first)))
                {
                    return;
                }
            }

            const llvm::ArrayRef<clang::Token> controlling =
                body.slice(parts[0].first, parts[0].second - parts[0].first);

            const clang::IdentifierInfo* parameter  = nullptr;
            uint32_t                     outside    = 0U;
            uint32_t                     expected   = 0U;
            uint32_t                     here       = 0U;
            bool                         consistent = true;
            std::size_t                  which      = 0U;

            for (which = 0U; which < info->getNumParams(); ++which)
            {
                parameter = info->params()[which];
                if (count_parameter(controlling, parameter) == 0U)
                {
                    continue; // not the argument this selection chooses on
                }

                outside =
                    count_parameter(before, parameter) + count_parameter(after, parameter);

                consistent = true;
                expected   = 0U;

                for (index = 0U; index < results.size(); ++index)
                {
                    here = outside + count_parameter(body.slice(results[index].first,
                                                                results[index].second -
                                                                    results[index].first),
                                                     parameter);

                    if (index == 0U)
                    {
                        expected = here;
                    }
                    else if (here != expected)
                    {
                        consistent = false;
                    }
                }

                if (!consistent)
                {
                    reporter.report("R200", body[generic].getLocation(),
                                    generic_inconsistent_message(parameter->getName()));
                    continue;
                }

                if (expected > 1U)
                {
                    reporter.report("R200", body[generic].getLocation(),
                                    generic_repeated_message(parameter->getName(), expected));
                }

                // expected == 1 is what the rule asks for; expected == 0 is where the
                // exception lives and nothing is claimed, for the reason given above.
            }
        }

        // The index of the parenthesis closing the one at 'open', or the token count if
        // the replacement list does not close it.
        std::size_t PreprocessorRules::matching_paren(llvm::ArrayRef<clang::Token> tokens,
                                                      std::size_t                  open)
        {
            int32_t     depth = 0;
            std::size_t index = 0U;

            for (index = open; index < tokens.size(); ++index)
            {
                if (tokens[index].is(clang::tok::l_paren))
                {
                    ++depth;
                }
                else if (tokens[index].is(clang::tok::r_paren))
                {
                    --depth;

                    if (depth == 0)
                    {
                        return index;
                    }
                }
            }

            return tokens.size();
        }

        // The half-open ranges a bracketed list is divided into by its top-level commas.
        // A comma inside nested brackets belongs to whatever it is nested in, so only
        // the ones at depth zero separate anything.
        std::vector<std::pair<std::size_t, std::size_t>>
        PreprocessorRules::split_at_commas(llvm::ArrayRef<clang::Token> tokens,
                                           std::size_t open, std::size_t close)
        {
            std::vector<std::pair<std::size_t, std::size_t>> parts;
            std::size_t                                      begin = open + 1U;
            int32_t                                          depth = 0;
            std::size_t                                      index = 0U;

            for (index = open + 1U; index < close; ++index)
            {
                if (tokens[index].isOneOf(clang::tok::l_paren, clang::tok::l_square,
                                          clang::tok::l_brace))
                {
                    ++depth;
                }
                else if (tokens[index].isOneOf(clang::tok::r_paren, clang::tok::r_square,
                                               clang::tok::r_brace))
                {
                    --depth;
                }
                else if (tokens[index].is(clang::tok::comma) && (depth == 0))
                {
                    parts.emplace_back(begin, index);
                    begin = index + 1U;
                }
            }

            parts.emplace_back(begin, close);

            return parts;
        }

        // Where an association's result expression starts: after the colon separating it
        // from the type name. A type name cannot contain a colon, so the first one at
        // depth zero is the separator and any later one belongs to a conditional
        // operator in the result.
        bool PreprocessorRules::association_result(llvm::ArrayRef<clang::Token> tokens,
                                                   std::size_t begin, std::size_t end,
                                                   std::size_t& result_begin)
        {
            int32_t     depth = 0;
            std::size_t index = 0U;

            for (index = begin; index < end; ++index)
            {
                if (tokens[index].isOneOf(clang::tok::l_paren, clang::tok::l_square,
                                          clang::tok::l_brace))
                {
                    ++depth;
                }
                else if (tokens[index].isOneOf(clang::tok::r_paren, clang::tok::r_square,
                                               clang::tok::r_brace))
                {
                    --depth;
                }
                else if (tokens[index].is(clang::tok::colon) && (depth == 0))
                {
                    result_begin = index + 1U;

                    return true;
                }
            }

            return false;
        }

        // Whether a token range holds anything that makes an occurrence count differ
        // from an evaluation count: an operator whose operand is not evaluated, one
        // that evaluates only one of its arms, a preprocessor operator that consumes
        // its argument as text, or a second generic selection with a controlling
        // expression of its own.
        bool PreprocessorRules::defers_evaluation(llvm::ArrayRef<clang::Token> tokens)
        {
            for (const clang::Token& token : tokens)
            {
                if (token.isOneOf(clang::tok::kw_sizeof, clang::tok::kw__Alignof,
                                  clang::tok::kw__Generic, clang::tok::question,
                                  clang::tok::ampamp, clang::tok::pipepipe, clang::tok::hash,
                                  clang::tok::hashhash))
                {
                    return true;
                }
            }

            return false;
        }

        uint32_t PreprocessorRules::count_parameter(llvm::ArrayRef<clang::Token> tokens,
                                                    const clang::IdentifierInfo* parameter)
        {
            uint32_t count = 0U;

            for (const clang::Token& token : tokens)
            {
                if (token.getIdentifierInfo() == parameter)
                {
                    ++count;
                }
            }

            return count;
        }

        std::string PreprocessorRules::generic_inconsistent_message(llvm::StringRef parameter)
        {
            return "How many times this macro expands '" + parameter.str() +
                   "' depends on which association the generic selection picks, so what a "
                   "caller's argument does changes with the type it happens to have. The "
                   "controlling expression is never evaluated, so every association has to "
                   "expand the argument the same number of times.";
        }

        std::string PreprocessorRules::generic_repeated_message(llvm::StringRef parameter,
                                                                uint32_t        times)
        {
            return "This macro expands '" + parameter.str() + "' " + std::to_string(times) +
                   " times outside the controlling expression of its generic selection, so a "
                   "caller's argument reaches the program that many times. Combine the value "
                   "with the result once, outside the selection, rather than in every "
                   "association.";
        }

        // Whether a location is in the translation unit's own main file.
        //
        // This used to gate nearly every rule on the layer, under a comment calling it
        // "the same test the reporter applies". It stopped being that on 2026-08-21,
        // when reporting scope was opened to every file the project owns, and nothing
        // on this layer followed until 2026-10-16. Reporting scope is in_project_file
        // now. What still asks this, and why:
        //
        //   - R210 (Dir 4.10) attributes a header's missing guard to the main-file
        //     #include that brought it in (note_inclusion), on purpose;
        //   - R055 (Rule 2.5) is answered per unit for the main file's macros, and a
        //     header's macro that this unit does not use may be used by another --
        //     asked here, it would be false. A header's macros are asked over the
        //     whole program instead, and only under --unused-header-macros, the user's
        //     decision (record_header_macro);
        //   - R049 (1.4), R050 (1.5), R200 (23.7) and the C++ rules R318, R436, R438,
        //     R439 and R448 were outside the 2026-10-16 change and have not been
        //     measured beyond the main file. Each is a question of its own, to be
        //     widened with its own reconciliation -- not in one sweep.
        //
        // R149 (Rule 20.15) was on this list until 2026-10-17 -- its header scope was
        // the user's to decide -- and is not since: the user widened it, a vendor
        // header being answered with --no-report.
        bool PreprocessorRules::in_main_file(clang::SourceLocation location) const
        {
            const clang::SourceLocation expansion = source_manager.getExpansionLoc(location);

            return expansion.isValid() &&
                   (source_manager.getFileID(expansion) == source_manager.getMainFileID());
        }

        // Reporting scope: any file the project owns -- the main file and every header
        // that is not a system header -- and not the compiler's predefines or command
        // line, which are no file anyone can edit. It is the reporter's own test, asked
        // early, so that the thousands of definitions a standard header brings in are
        // not scanned only to be dropped. A header read by several units is reported by
        // each, and the analyser collapses the copies to one finding per place.
        bool PreprocessorRules::in_project_file(clang::SourceLocation location) const
        {
            return is_project_macro(location);
        }

        std::string PreprocessorRules::header_name_message()
        {
            return "This header name contains a quote, an apostrophe, a backslash or a "
                   "comment-opening sequence; such a name is undefined — a backslash is "
                   "not an escape here, so write path separators as forward slashes.";
        }

        std::string PreprocessorRules::include_guard_message(const std::string& name)
        {
            return "The header '" + name +
                   "' has nothing to stop it being included more than once; wrap its "
                   "contents in an include guard, so a second inclusion cannot produce "
                   "duplicate or conflicting declarations.";
        }

        std::string PreprocessorRules::duplicate_guard_message(const std::string& name,
                                                               const std::string& other,
                                                               llvm::StringRef    identifier)
        {
            return "The header '" + name + "' guards itself with '" + identifier.str() +
                   "', the identifier '" + other +
                   "' already uses; whichever is included second is skipped in full, so "
                   "its declarations silently go missing.";
        }

        std::string PreprocessorRules::keyword_macro_message(llvm::StringRef name)
        {
            return "The macro '" + name.str() +
                   "' takes the name of a keyword, which changes the meaning of the "
                   "language wherever the macro is visible.";
        }

        std::string PreprocessorRules::undef_message()
        {
            return "This removes a macro definition; the set of macros in force then "
                   "depends on position in the file, so a name cannot be understood from "
                   "its definition alone.";
        }

        std::string PreprocessorRules::reserved_macro_message(llvm::StringRef name)
        {
            if (!name.starts_with("_"))
            {
                return "The name '" + name.str() +
                       "' is one the Standard Library describes, so defining or undefining "
                       "it as a macro takes it from the library: the behaviour is undefined "
                       "wherever the header that declares it is included, and the name means "
                       "two things to a reader everywhere else -- choose a name of the "
                       "project's own.";
            }

            return "The name '" + name.str() +
                   "' is reserved for the implementation, so defining or undefining it "
                   "gives undefined behaviour — choose a name that does not begin with "
                   "an underscore.";
        }

        std::string
        PreprocessorRules::macro_name_clash_message(llvm::StringRef        name,
                                                    const MacroIdentifier& other) const
        {
            const std::string limit = lang_options.C99 ? "63" : "31";
            const std::string what =
                other.owner.empty()
                    ? ("the macro '" + other.name + "'")
                    : ("'" + other.name + "', a parameter of the macro '" + other.owner + "'");

            if (other.name == name)
            {
                return "The macro '" + name.str() + "' takes the same name as " + what +
                       ", which is still in force here; macro replacement happens before "
                       "any notion of scope, so nothing in the source says which of the "
                       "two a use of the name means.";
            }

            return "The macro '" + name.str() + "' is not distinct from " + what +
                   ": the two agree for the first " + limit +
                   " characters, which is as many as an implementation is obliged to "
                   "treat as significant, so a toolchain may take them for one name and "
                   "the behaviour is undefined.";
        }

        std::string PreprocessorRules::macro_parameter_clash_message(
            llvm::StringRef macro, llvm::StringRef first, llvm::StringRef second) const
        {
            const std::string limit = lang_options.C99 ? "63" : "31";

            return "The macro '" + macro.str() + "' has two parameters, '" + first.str() +
                   "' and '" + second.str() + "', that agree for the first " + limit +
                   " characters — as many as an implementation is obliged to treat as "
                   "significant — so which one an occurrence in the replacement list "
                   "stands for is undefined.";
        }

        std::string PreprocessorRules::hash_operator_message()
        {
            return "This macro uses the stringizing or token-pasting operator; where "
                   "more than one appears the order in which they apply is unspecified, "
                   "and a pasted identifier cannot be found by searching the source.";
        }

        std::string PreprocessorRules::hash_then_paste_message()
        {
            return "A parameter that follows the stringizing operator is immediately "
                   "followed by the token-pasting operator; the order in which the two "
                   "apply is unspecified, and pasting onto a string literal rarely "
                   "forms a valid token.";
        }

        std::string PreprocessorRules::mixed_parameter_message(llvm::StringRef name)
        {
            return "The parameter '" + name.str() +
                   "' is used both as an operand of # or ## and on its own; an operand "
                   "of those operators is not macro-expanded first, so the one name "
                   "stands for two different things.";
        }

        std::string PreprocessorRules::banned_header_message(std::string_view name,
                                                             const char*      advice)
        {
            return "The standard header <" + std::string(name) + "> must not be included — " +
                   std::string(advice) + ".";
        }

        std::string PreprocessorRules::banned_macro_message(std::string_view name,
                                                            const char*      advice)
        {
            return "This expands a macro named '" + std::string(name) +
                   "', which the guidelines forbid using — " + std::string(advice) + ".";
        }

        // R448 · MISRA C++:2023 Rule 19.3.4 — parentheses must ensure that a macro
        // argument is expanded appropriately.
        //
        // **This is not MISRA C Rule 20.7, and the difference is where the question is
        // asked.** The C rule constrains the *definition*: every expansion of a macro
        // parameter shall be enclosed in parentheses, full stop. The C++ rule constrains
        // the *pair* — a definition that leaves a parameter unparenthesized is a breach
        // only where an argument actually arrives carrying an operator that could bind
        // the wrong way. So a macro whose parameters are always given simple arguments
        // is compliant here and not there, and the finding lands at the call rather than
        // at the definition.
        //
        // Why it matters at all: a macro argument is text, not a value. It is pasted in
        // where the parameter stands, so its tokens can end up in different
        // sub-expressions of the surrounding expression — which is what makes 'M1( 1 +
        // 2, 3 )' with '#define M1( x, y) ( x * y )' evaluate to 7 rather than the 9 a
        // reader expects.
        //
        // Two notions carry the rule, and both are the standard's own:
        //
        //   - a **critical operator** is one ranking 2 to 13 in Rule 8.0.1's table —
        //     everything from assignment up to multiplicative. Rank 14 is excluded,
        //     which is what keeps a *unary* minus or ampersand out of it; and
        //   - a token is **top-level** when its nesting level within the argument is
        //     zero or less, counting up after '(' and down after ')'. That is what makes
        //     'M1( ( 1 + 2 ), 3 )' compliant with no change to the macro.
        // Which parameters of a function-like macro are used BOTH as an operand of
        // # or ## and ordinarily. The two uses mean different things -- an operand of
        // those operators is not macro-expanded first, an ordinary use is -- so one name
        // in one replacement list stands for two things.
        std::vector<bool>
        PreprocessorRules::mixed_operator_parameters(const clang::MacroInfo* info)
        {
            std::vector<bool> mixed;

            if ((info == nullptr) || !info->isFunctionLike())
            {
                return mixed;
            }

            const llvm::ArrayRef<clang::Token> tokens = info->tokens();
            const size_t                       count  = tokens.size();

            std::vector<bool> is_operand(count, false);
            size_t            index = 0U;

            for (index = 0U; index < count; ++index)
            {
                if (tokens[index].is(clang::tok::hashhash))
                {
                    if (index > 0U)
                    {
                        is_operand[index - 1U] = true;
                    }

                    if ((index + 1U) < count)
                    {
                        is_operand[index + 1U] = true;
                    }
                }
                else if (tokens[index].is(clang::tok::hash))
                {
                    if ((index + 1U) < count)
                    {
                        is_operand[index + 1U] = true;
                    }
                }
            }

            std::vector<bool> used_as_operand(info->getNumParams(), false);
            std::vector<bool> used_ordinarily(info->getNumParams(), false);
            int               parameter = -1;

            for (index = 0U; index < count; ++index)
            {
                parameter = info->getParameterNum(tokens[index].getIdentifierInfo());

                if (parameter < 0)
                {
                    continue;
                }

                if (is_operand[index])
                {
                    used_as_operand[static_cast<size_t>(parameter)] = true;
                }
                else
                {
                    used_ordinarily[static_cast<size_t>(parameter)] = true;
                }
            }

            mixed.assign(info->getNumParams(), false);

            for (index = 0U; index < mixed.size(); ++index)
            {
                mixed[index] = used_as_operand[index] && used_ordinarily[index];
            }

            return mixed;
        }

        // R146 · MISRA C:2025 Rule 20.12 — a parameter used as an operand of # or ##
        // must not also be used elsewhere in the same replacement list.
        //
        // **Asked at the expansion, because the rule's own condition is about the
        // argument.** The requirement applies to a parameter "which is itself subject to
        // further macro replacement", and whether it is depends on what the caller
        // passes: MISRA gives '#define BB( x) ( x) + wow ## x' as non-compliant when
        // invoked as BB( AA) with AA a macro, and gives '#define SCALE( X) ( ( X) * X ##
        // _scale )' as COMPLIANT, because it is invoked with an ordinary identifier.
        // Judging the definition alone reported the second, which is a common and
        // correct idiom.
        //
        // The finding is placed at the macro's DEFINITION rather than at this call, for
        // two reasons that happen to agree: it is where a reader changes something, and
        // the reporter deduplicates by rule, location and message, so a macro expanded a
        // hundred times yields the one finding it did before this change.
        void PreprocessorRules::check_mixed_parameter_expansion(const clang::MacroInfo* info,
                                                                const clang::MacroArgs* args)
        {
            if ((info == nullptr) || (args == nullptr) || !info->isFunctionLike())
            {
                return;
            }

            const std::vector<bool> mixed = mixed_operator_parameters(info);

            for (size_t index = 0U; index < mixed.size(); ++index)
            {
                if (!mixed[index] || (index >= args->getNumMacroArguments()))
                {
                    continue;
                }

                if (!argument_is_macro_expandable(
                        args->getUnexpArgument(static_cast<unsigned int>(index))))
                {
                    continue;
                }

                reporter.report(twin("R146", "R447"), info->getDefinitionLoc(),
                                mixed_parameter_message(info->params()[index]->getName()));
                break;
            }
        }

        // Is any token of this argument a name the preprocessor would replace? That is
        // the standard's "subject to further macro replacement", asked of the tokens as
        // the caller wrote them -- the expanded form has already had the replacement
        // done and cannot answer.
        bool PreprocessorRules::argument_is_macro_expandable(const clang::Token* tokens)
        {
            if (tokens == nullptr)
            {
                return false;
            }

            for (const clang::Token* token = tokens; !token->is(clang::tok::eof); ++token)
            {
                const clang::IdentifierInfo* identifier = token->getIdentifierInfo();

                if ((identifier != nullptr) && identifier->hasMacroDefinition())
                {
                    return true;
                }
            }

            return false;
        }

        void PreprocessorRules::check_macro_argument_parentheses(
            const clang::Token& macro_name_token, const clang::MacroInfo* info,
            const clang::MacroArgs* args)
        {
            if (!lang_options.CPlusPlus || (info == nullptr) || (args == nullptr) ||
                !info->isFunctionLike() || !in_main_file(macro_name_token.getLocation()))
            {
                return;
            }

            uint32_t index = 0U;

            for (const clang::IdentifierInfo* parameter : info->params())
            {
                if (index >= args->getNumMacroArguments())
                {
                    break;
                }

                if (!parameter_is_guarded(info, parameter) &&
                    argument_has_top_level_operator(args->getUnexpArgument(index)))
                {
                    reporter.report(
                        "R448", macro_name_token.getLocation(),
                        "This argument carries an operator that is not enclosed in "
                        "parentheses, and '" +
                            parameter->getName().str() +
                            "' is not parenthesised where the macro uses it either. A "
                            "macro argument is pasted in as text, so its tokens join "
                            "whatever expression surrounds the parameter — the result is "
                            "not the value the argument reads as. Parenthesise the "
                            "parameter in the macro, or the argument at this call.");
                }

                ++index;
            }
        }

        // Whether every occurrence of a parameter in the replacement list is safe: either
        // directly parenthesized — the standard's phrasing is that x is directly
        // parenthesized in '( x )' — or stringified, where the tokens never become an
        // expression at all.
        //
        // One unguarded occurrence is enough to put the parameter at risk, which is how
        // the amplification words it: "there is an occurrence ... that is not".
        bool PreprocessorRules::parameter_is_guarded(const clang::MacroInfo*      info,
                                                     const clang::IdentifierInfo* parameter)
        {
            const std::vector<clang::Token> tokens(info->tokens().begin(),
                                                   info->tokens().end());
            std::size_t                     index = 0U;

            for (index = 0U; index < tokens.size(); ++index)
            {
                if (tokens[index].getIdentifierInfo() != parameter)
                {
                    continue;
                }

                const bool stringified =
                    (index > 0U) && tokens[index - 1U].is(clang::tok::hash);
                const bool parenthesised = (index > 0U) && (index + 1U < tokens.size()) &&
                                           tokens[index - 1U].is(clang::tok::l_paren) &&
                                           tokens[index + 1U].is(clang::tok::r_paren);

                if (!stringified && !parenthesised)
                {
                    return false;
                }
            }

            return true;
        }

        // Whether an argument carries a critical operator at top level.
        //
        // The level of the first token is zero; afterwards it rises by one after a '('
        // and falls by one after a ')'. A token counts when its level is zero or less.
        bool PreprocessorRules::argument_has_top_level_operator(const clang::Token* tokens)
        {
            int32_t     level   = 0;
            std::size_t index   = 0U;
            bool        operand = false;

            if (tokens == nullptr)
            {
                return false;
            }

            for (index = 0U; !tokens[index].is(clang::tok::eof); ++index)
            {
                const clang::Token& token = tokens[index];

                if ((level <= 0) && operand && is_critical_operator(token.getKind()))
                {
                    return true;
                }

                // Whether the *next* operator would be a binary one. A '+' or '&' that
                // follows a value is binary and ranks 2 to 13; one that opens an
                // expression is unary and ranks 14, which the rule does not reach — and
                // reporting it would be a false positive on 'M1( -1, 3 )'.
                operand = token.isOneOf(clang::tok::identifier, clang::tok::numeric_constant,
                                        clang::tok::string_literal, clang::tok::char_constant,
                                        clang::tok::r_paren, clang::tok::r_square);

                if (token.is(clang::tok::l_paren))
                {
                    ++level;
                }
                else if (token.is(clang::tok::r_paren))
                {
                    --level;
                }
            }

            return false;
        }

        // The operators ranking 2 to 13 in the table to Rule 8.0.1: assignment,
        // conditional, the logical and bitwise operators, the comparisons, the shifts
        // and the arithmetic. Not the comma (0), not throw (1), and not anything
        // ranking 14 — which is where the unary operators live.
        bool PreprocessorRules::is_critical_operator(clang::tok::TokenKind kind)
        {
            switch (kind)
            {
            case clang::tok::equal:
            case clang::tok::starequal:
            case clang::tok::slashequal:
            case clang::tok::percentequal:
            case clang::tok::plusequal:
            case clang::tok::minusequal:
            case clang::tok::lesslessequal:
            case clang::tok::greatergreaterequal:
            case clang::tok::ampequal:
            case clang::tok::caretequal:
            case clang::tok::pipeequal:
            case clang::tok::question:
            case clang::tok::pipepipe:
            case clang::tok::ampamp:
            case clang::tok::pipe:
            case clang::tok::caret:
            case clang::tok::amp:
            case clang::tok::equalequal:
            case clang::tok::exclaimequal:
            case clang::tok::less:
            case clang::tok::greater:
            case clang::tok::lessequal:
            case clang::tok::greaterequal:
            case clang::tok::lessless:
            case clang::tok::greatergreater:
            case clang::tok::plus:
            case clang::tok::minus:
            case clang::tok::star:
            case clang::tok::slash:
            case clang::tok::percent:
                return true;
            default:
                return false;
            }
        }

    } // namespace detail

    void install_preprocessor_rules(clang::Preprocessor& preprocessor, Violations& out,
                                    const Catalog& catalog, MacroFacts& macros,
                                    DirectiveDiagnostics& directives,
                                    HeaderMacroFacts*     header_macros,
                                    MainMacroCandidates*  main_macros)
    {
        std::unique_ptr<detail::PreprocessorRules> rules =
            std::make_unique<detail::PreprocessorRules>(preprocessor, out, catalog, macros,
                                                        directives, header_macros, main_macros);

        // One object serves both surfaces. addCommentHandler takes a bare pointer and
        // claims no ownership, while addPPCallbacks takes the unique_ptr — so the
        // pointer is handed over first and the preprocessor then becomes the owner. The
        // two lifetimes are the same one, and it is the preprocessor's.
        preprocessor.addCommentHandler(rules.get());
        preprocessor.addPPCallbacks(std::move(rules));
    }

    // R055 · MISRA C:2025 Rule 2.5 for a file the database compiles more than once -- see
    // check_unused_macros. Each finding is the one a command would have reported, already
    // through the unit's own reporting path; only the ones whose name no command of the
    // file used are kept. Two commands leaving one macro unused hand over two exact
    // copies, which the worker drops as it drops any (keep_unseen_violations).
    void report_unused_main_macros(MainMacroCandidates& candidates, Violations& out)
    {
        for (std::pair<std::string, Violation>& candidate : candidates.unused)
        {
            if (candidates.uses.count(candidate.first) == 0U)
            {
                out.push_back(std::move(candidate.second));
            }
        }

        candidates = MainMacroCandidates();
    }

    // R055 · MISRA C:2025 Rule 2.5, the header half -- see record_header_macro. Reported
    // through the whole-program phase's own path, which carries the language gate and the
    // standard's withdrawal, at the place the unit's reporter worked out.
    void report_unused_header_macros(const std::vector<HeaderMacroFact>&    definitions,
                                     const std::unordered_set<std::string>& uses,
                                     const Catalog& catalog, Violations& out)
    {
        SymbolFact at;

        for (const HeaderMacroFact& definition : definitions)
        {
            if (uses.count(definition.name) != 0U)
            {
                continue;
            }

            at          = SymbolFact();
            at.name     = definition.name;
            at.file     = definition.file;
            at.file_key = definition.file_key;
            at.line     = definition.line;
            at.column   = definition.column;

            emit_system("R055", at,
                        "No translation unit of the program expands, tests or removes the "
                        "macro '" +
                            definition.name +
                            "' this header defines, so its definition could be deleted "
                            "with no effect. A reviewer cannot tell whether it is left over "
                            "or whether something was meant to use it.",
                        catalog, out);
        }
    }
} // namespace envy_ast
