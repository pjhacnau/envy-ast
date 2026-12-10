/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: significant_name.hpp
* Description: How much of an identifier an implementation is obliged to tell
*              apart — the shared basis of chapter 5's distinctness rules.
*
* Comment: Rules 5.1, 5.2, 5.4 and 5.5 all say the same thing about different
*          kinds of name: two identifiers must be distinct "within the limits
*          imposed by the implementation".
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

#include <string>

#include <llvm/ADT/StringRef.h>

namespace envy_ast
{
    namespace detail
    {
        /**
         * @brief Significant characters for a name that is not an external identifier.
         * @param c99_or_later Whether the translation unit is C99 or a later edition.
         * @return The number of leading characters an implementation must honour.
         */
        inline std::size_t internal_significant_characters(bool c99_or_later)
        {
            return c99_or_later ? 63U : 31U;
        }

        /**
         * @brief Significant characters for an identifier with external linkage.
         * @return 31 — see the note above on why the edition does not change this.
         */
        inline std::size_t external_significant_characters()
        {
            return 31U;
        }

        /**
         * @brief The leading part of a name that an implementation must tell apart.
         *
         * Two names sharing this prefix may be one name to a conforming toolchain,
         * which is precisely what chapter 5's distinctness rules forbid.
         *
         * @param name  The identifier as written.
         * @param limit How many characters are significant.
         * @return The prefix, or the whole name when it is shorter than the limit.
         */
        inline std::string significant_prefix(llvm::StringRef name, std::size_t limit)
        {
            return name.substr(0U, limit).str();
        }
    } // namespace detail
} // namespace envy_ast
