/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_charset.cpp
* Description: Detectors for MISRA C:2025 chapter 4 (Character sets and lexical
*              conventions) — how characters are spelled in the source.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R061 · MISRA C:2025 Rule 4.1 — an octal or hexadecimal escape sequence must be
        // terminated by the start of another escape or by the end of the literal.
        //
        // A string literal written as several adjacent tokens is one node in the tree,
        // but each token is a literal in its own right for this rule: '"\x41" "g"' is
        // compliant precisely because the escape ends where its own token does. So each
        // token is judged separately.
        bool RuleVisitor::VisitStringLiteral(clang::StringLiteral* literal)
        {
            // Chapter 1: R047 (1.1) — the guaranteed length of a string literal.
            check_string_limits(literal);

            for (uint32_t index = 0U; index < literal->getNumConcatenated(); ++index)
            {
                check_escape_termination(literal->getStrTokenLoc(index));
                check_defined_escapes(literal->getStrTokenLoc(index));
            }

            check_concatenated_prefixes(literal);
            return true;
        }

        // R325 · MISRA C++:2023 Rule 5.13.7 — string literals with different encoding
        // prefixes must not be concatenated. Such a concatenation is either ill-formed
        // or conditionally supported with implementation-defined behaviour, and the
        // rules governing it have changed between editions.
        //
        // An *absent* prefix counts as different from any present one, which is stricter
        // than the language requires and deliberately so: joining an unprefixed literal
        // to a prefixed one takes the encoding of the prefixed one, so the bytes produced
        // are not the ones the unprefixed half suggests.
        //
        // Clang has already merged the tokens into one literal by this point and keeps
        // no record of what each was spelled with, so each token's prefix is read back
        // from the source text. R is not an encoding prefix and is skipped.
        void RuleVisitor::check_concatenated_prefixes(const clang::StringLiteral* literal)
        {
            if (literal->getNumConcatenated() < 2U)
            {
                return;
            }

            std::string first;
            for (uint32_t index = 0U; index < literal->getNumConcatenated(); ++index)
            {
                const std::string prefix = encoding_prefix_at(literal->getStrTokenLoc(index));
                if (index == 0U)
                {
                    first = prefix;
                    continue;
                }

                if (prefix == first)
                {
                    continue;
                }

                reporter.report("R325", literal->getStrTokenLoc(index),
                                "This string literal is concatenated with one carrying a "
                                "different encoding prefix. The result is ill-formed or "
                                "conditionally supported, and where one half has no prefix "
                                "the bytes produced are the *other* half's encoding, not "
                                "the ones this half suggests.");
                return; // one finding per literal
            }
        }

        // The encoding prefix a concatenated token was written with, read from the
        // source. The raw-string marker is not an encoding prefix and is stepped over.
        std::string RuleVisitor::encoding_prefix_at(clang::SourceLocation location) const
        {
            const clang::SourceManager& sources = context.getSourceManager();
            bool                        invalid = false;
            const char*                 data =
                sources.getCharacterData(sources.getSpellingLoc(location), &invalid);
            if (invalid || (data == nullptr))
            {
                return std::string();
            }

            std::string prefix;
            for (std::size_t index = 0U; index < 3U; ++index)
            {
                const char character = data[index];
                if ((character == '"') || (character == 0))
                {
                    break;
                }

                if (character == 'R')
                {
                    continue; // a raw string: the marker is not an encoding prefix
                }

                prefix.push_back(character);
            }

            return prefix;
        }

        bool RuleVisitor::VisitCharacterLiteral(clang::CharacterLiteral* literal)
        {
            check_escape_termination(literal->getBeginLoc());
            check_defined_escapes(literal->getBeginLoc());

            return true;
        }

        // The confusion the rule exists for: '\x1f' is one character, '\x1g' is the two
        // characters '\x1' and 'g', and how a multi-character constant becomes an integer
        // is implementation-defined. Terminating every escape removes the question.
        // R319 · MISRA C++:2023 Rule 5.13.1 — inside a character literal or a non-raw
        // string literal, a backslash must introduce one of the escape sequences the
        // language defines, or a universal character name. Anything else is an escape
        // the standard does not describe, and the implementation may give it whatever
        // meaning it likes — so the same literal can mean two things to two compilers.
        //
        // MISRA C has no counterpart: its Rule 4.1 asks only that an octal or
        // hexadecimal escape be *terminated*, which is the neighbouring detector below.
        void RuleVisitor::check_defined_escapes(clang::SourceLocation location)
        {
            if (!is_cpp)
            {
                return;
            }

            const std::string spelling = literal_spelling(location);
            if (spelling.find('R') < spelling.find_first_of("\"'"))
            {
                return; // a raw string literal: a backslash there is an ordinary character
            }

            const std::size_t open = spelling.find_first_of("\"'");
            if (open == std::string::npos)
            {
                return;
            }

            const std::size_t close = spelling.find_last_of(spelling[open]);
            if ((close == std::string::npos) || (close <= open))
            {
                return;
            }

            const std::string body = spelling.substr(open + 1U, close - open - 1U);
            for (std::size_t index = 0U; (index + 1U) < body.size(); ++index)
            {
                if (body[index] != '\\')
                {
                    continue;
                }

                const char next = body[index + 1U];
                if (is_defined_escape(next))
                {
                    ++index; // step over the escape's own character
                    continue;
                }

                report_once("R319", location,
                            std::string("The escape sequence '\\") + next +
                                "' is not one the language defines, so what it means is "
                                "left to the implementation. Only the named escapes, an "
                                "octal or hexadecimal escape, and a universal character "
                                "name are defined.");
                return; // one finding per literal
            }
        }

        // The characters that may follow a backslash: the named escapes, the two numeric
        // forms, and the two universal-character-name introducers. An octal escape
        // begins with a digit, which is why the digits are here rather than a check for
        // a full octal sequence — how far it runs is the neighbouring rule's business.
        bool RuleVisitor::is_defined_escape(char character)
        {
            switch (character)
            {
            case 'n':
            case 't':
            case 'v':
            case 'b':
            case 'r':
            case 'f':
            case 'a':
            case '\\':
            case '?':
            case '\'':
            case '"':
            case 'x':
            case 'u':
            case 'U':
            case '0':
            case '1':
            case '2':
            case '3':
            case '4':
            case '5':
            case '6':
            case '7':
                return true;

            default:
                return false;
            }
        }

        void RuleVisitor::check_escape_termination(clang::SourceLocation location)
        {
            const std::string spelling = literal_spelling(location);

            const std::size_t open = spelling.find_first_of("\"'");
            if (open == std::string::npos)
            {
                return;
            }

            const std::size_t close = spelling.find_last_of(spelling[open]);
            if ((close == std::string::npos) || (close <= open))
            {
                return;
            }

            const std::string body = spelling.substr(open + 1U, close - open - 1U);

            for (std::size_t index = 0U; index < body.size();)
            {
                if (body[index] != '\\')
                {
                    ++index;
                    continue;
                }

                std::size_t after   = index + 1U;
                bool        numeric = false;

                if (after >= body.size())
                {
                    break;
                }

                if (body[after] == 'x')
                {
                    numeric = true;
                    ++after;
                    while ((after < body.size()) &&
                           (std::isxdigit(static_cast<unsigned char>(body[after])) != 0))
                    {
                        ++after;
                    }
                }
                else if ((body[after] >= '0') && (body[after] <= '7'))
                {
                    // An octal escape takes at most three digits, so what follows a
                    // third one is an ordinary character however it looks.
                    numeric = true;
                    for (uint32_t digits = 0U; (digits < 3U) && (after < body.size()) &&
                                               (body[after] >= '0') && (body[after] <= '7');
                         ++digits)
                    {
                        ++after;
                    }
                }
                else
                {
                    after = index + 2U; // \n, \t, \\, \" and the rest are out of scope
                }

                if (numeric && (after < body.size()) && (body[after] != '\\'))
                {
                    report_once(twin("R061", "R320"), location, escape_termination_message());
                    return; // one finding per literal token is enough to act on
                }

                index = after;
            }
        }

        std::string RuleVisitor::escape_termination_message()
        {
            return "This octal or hexadecimal escape sequence is followed by another "
                   "character rather than by a further escape or the end of the literal, "
                   "so how far it reaches has to be inferred: '\\x1f' is one character "
                   "while '\\x1g' is two. End the literal, or write the next character as "
                   "an escape too.";
        }
    } // namespace detail
} // namespace envy_ast
