/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: object_identity.hpp
* Description: Whether two lvalues written in one expression designate the same
*              object, decided from how they are written.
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

#include <clang/AST/ASTContext.h>
#include <clang/AST/Expr.h>

namespace envy_ast
{
    namespace detail
    {
        /**
         * @brief Whether an lvalue is of a shape whose identity can be compared.
         * @param expr The lvalue, which may be null.
         * @return     True for a variable, a member chain, an element at a constant
         *             or object index, or a dereference of such, reached without a
         *             call, a cast or arithmetic on the way.
         */
        bool is_comparable_object(const clang::Expr* expr);

        /**
         * @brief Whether two lvalues designate the same object, as written.
         * @param first   The first lvalue.
         * @param second  The second lvalue.
         * @param context The AST context, for the value of a constant index.
         * @return        True only when both are comparable and structurally equal.
         */
        bool same_lvalue(const clang::Expr* first, const clang::Expr* second,
                         clang::ASTContext& context);

        /**
         * @brief A comparable lvalue spelled the way a finding names it.
         * @param expr    The lvalue.
         * @param context The AST context, for the value of a constant index.
         * @return        For example 'count', 's.a', 'p->next->n', 'buf[3]' or '*p'.
         */
        std::string object_spelling(const clang::Expr* expr, clang::ASTContext& context);
    } // namespace detail
} // namespace envy_ast
