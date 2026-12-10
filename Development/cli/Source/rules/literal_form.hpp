/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: literal_form.hpp
* Description: How a numeric constant is written — its base, its digits and its
*              suffix — read from the spelling, for the two layers that judge
*              it.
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

#include <cstddef>
#include <cstdint>

#include <string>
#include <string_view>

namespace envy_ast
{
    namespace detail
    {
        /**
         * @brief The suffix of a numeric literal: what follows its digits, its point
         *        and its exponent.
         *
         * A hexadecimal literal's digits include a to f, so its suffix begins at the
         * first character that is not a hexadecimal digit -- until a binary exponent
         * opens, after which only decimal digits belong to the number. A decimal
         * literal's exponent is 'e' or 'E', a hexadecimal one's 'p' or 'P', and either
         * may carry a sign. A digit separator belongs to the digits.
         *
         * @param spelling The literal as written.
         * @return The suffix, empty when there is none.
         */
        inline std::string_view literal_suffix(std::string_view spelling)
        {
            const bool hexadecimal = (spelling.size() >= 2U) && (spelling[0] == '0') &&
                                     ((spelling[1] == 'x') || (spelling[1] == 'X'));
            const bool binary      = (spelling.size() >= 2U) && (spelling[0] == '0') &&
                                     ((spelling[1] == 'b') || (spelling[1] == 'B'));

            std::size_t index          = (hexadecimal || binary) ? 2U : 0U;
            bool        exponent       = false;
            bool        opens_exponent = false;
            char        c              = '\0';

            for (; index < spelling.size(); ++index)
            {
                c = spelling[index];

                if (((c >= '0') && (c <= '9')) || (c == '\''))
                {
                    continue;
                }

                if (exponent)
                {
                    break; // after an exponent only decimal digits belong to the number
                }

                if (c == '.')
                {
                    continue;
                }

                if (hexadecimal && (((c >= 'a') && (c <= 'f')) || ((c >= 'A') && (c <= 'F'))))
                {
                    continue;
                }

                opens_exponent = hexadecimal ? ((c == 'p') || (c == 'P'))
                                             : (!binary && ((c == 'e') || (c == 'E')));

                if (!opens_exponent)
                {
                    break;
                }

                exponent = true;

                if (((index + 1U) < spelling.size()) &&
                    ((spelling[index + 1U] == '+') || (spelling[index + 1U] == '-')))
                {
                    ++index;
                }
            }

            return spelling.substr(index);
        }

        /**
         * @brief Whether an integer constant is written in octal.
         *
         * A leading zero followed by a digit. The single digit zero is the exception
         * both standards allow, and 0x and 0b only look similar.
         *
         * @param spelling The literal as written.
         * @return Whether the leading zero makes it octal.
         */
        inline bool is_octal_spelling(std::string_view spelling)
        {
            return (spelling.size() >= 2U) && (spelling[0] == '0') && (spelling[1] >= '0') &&
                   (spelling[1] <= '9');
        }

        /**
         * @brief Whether a suffix breaks the lowercase-l rule of the standard in hand.
         *
         * MISRA C Rule 7.3 forbids a lowercase l anywhere in the suffix. MISRA C++
         * Rule 5.13.5 forbids it only as the FIRST character of the suffix, where it
         * sits against the digits -- its own example calls 2Ull compliant -- and says
         * nothing about a user-defined suffix, which begins with an underscore.
         *
         * @param suffix What literal_suffix returned.
         * @param cpp    Whether the unit is C++.
         * @return Whether the suffix is one the standard in hand forbids.
         */
        inline bool suffix_breaks_lowercase_rule(std::string_view suffix, bool cpp)
        {
            if (cpp)
            {
                return !suffix.empty() && (suffix.front() == 'l');
            }

            return suffix.find('l') != std::string_view::npos;
        }

        /*
         *   An integer constant read from its spelling: the value, whether it did not
         *   fit 64 bits, and whether the suffix says unsigned.
         */
        struct IntegerSpelling
        {
            uint64_t value       = 0U;
            bool     overflow    = false;
            bool     is_unsigned = false;
        };

        /**
         * @brief Read an integer constant, where its spelling is one this can read
         *        exactly.
         *
         * Decimal, octal, hexadecimal and binary digits, digit separators, and a
         * suffix made of at most one u and one l, L, ll or LL in either order. Anything
         * else -- a floating constant, a size or bit-precise suffix, a user-defined
         * one, a digit the base does not have -- is refused, and the caller then
         * claims nothing.
         *
         * @param spelling The constant as written.
         * @param out      Filled when the spelling is read.
         * @return Whether it was.
         */
        inline bool read_integer_constant(std::string_view spelling, IntegerSpelling& out)
        {
            out = IntegerSpelling();

            const std::string_view suffix = literal_suffix(spelling);
            const std::string_view digits =
                spelling.substr(0U, spelling.size() - suffix.size());

            if (digits.empty())
            {
                return false;
            }

            uint32_t    radix = 10U;
            std::size_t index = 0U;

            if ((digits.size() >= 2U) && (digits[0] == '0') &&
                ((digits[1] == 'x') || (digits[1] == 'X')))
            {
                radix = 16U;
                index = 2U;
            }
            else if ((digits.size() >= 2U) && (digits[0] == '0') &&
                     ((digits[1] == 'b') || (digits[1] == 'B')))
            {
                radix = 2U;
                index = 2U;
            }
            else if ((digits.size() >= 2U) && (digits[0] == '0'))
            {
                radix = 8U;
                index = 1U;
            }

            bool     any   = false;
            uint32_t digit = 0U;
            char     c     = '\0';

            for (; index < digits.size(); ++index)
            {
                c = digits[index];

                if (c == '\'')
                {
                    continue;
                }

                if ((c >= '0') && (c <= '9'))
                {
                    digit = static_cast<uint32_t>(c - '0');
                }
                else if ((c >= 'a') && (c <= 'f'))
                {
                    digit = static_cast<uint32_t>(c - 'a') + 10U;
                }
                else if ((c >= 'A') && (c <= 'F'))
                {
                    digit = static_cast<uint32_t>(c - 'A') + 10U;
                }
                else
                {
                    return false; // a point or an exponent: not an integer constant
                }

                if (digit >= radix)
                {
                    return false;
                }

                any = true;

                if (out.value > ((UINT64_MAX - digit) / radix))
                {
                    out.overflow = true;
                }

                out.value = (out.value * radix) + digit;
            }

            if (!any && (radix != 8U))
            {
                return false;
            }

            uint32_t    u_count = 0U;
            std::string l_part;

            for (const char s : suffix)
            {
                if ((s == 'u') || (s == 'U'))
                {
                    ++u_count;
                }
                else if ((s == 'l') || (s == 'L'))
                {
                    l_part.push_back(s);
                }
                else
                {
                    return false;
                }
            }

            const bool l_ok = l_part.empty() || (l_part == "l") || (l_part == "L") ||
                              (l_part == "ll") || (l_part == "LL");

            if ((u_count > 1U) || !l_ok)
            {
                return false;
            }

            out.is_unsigned = (u_count == 1U);

            return true;
        }

        /**
         * @brief The words Rule 7.1 and its C++ twin are reported in.
         * @return The finding's message.
         */
        inline std::string octal_literal_text()
        {
            return "This constant is written in octal: the leading zero changes its value "
                   "from what it reads as, which is easy to miss in a table of constants — "
                   "write it in decimal, or in hexadecimal if the bit pattern is what "
                   "matters.";
        }

        /**
         * @brief The words Rule 7.2 and its C++ twin are reported in.
         * @return The finding's message.
         */
        inline std::string unsigned_literal_text()
        {
            return "This constant has an unsigned type but does not say so; without a u "
                   "suffix the type follows from the value and the implementation's integer "
                   "widths, so the same literal can be signed on another target.";
        }

        /**
         * @brief The words Rule 7.3 and its C++ twin are reported in.
         * @return The finding's message.
         */
        inline std::string lowercase_suffix_text()
        {
            return "This literal's suffix uses the lowercase letter l, which reads as the "
                   "digit one in most typefaces; use the uppercase form.";
        }
    } // namespace detail
} // namespace envy_ast
