/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: const_eval.hpp
* Description: The safe way to ask Clang the two questions that crash rather
*              than answer: what an expression's constant value is, and how wide
*              a type is.
*
* Comment: Clang's Expr::EvaluateAs* family has a precondition that costs a
*          crash rather than a wrong answer: the expression must not be
*          value-dependent.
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

#include <clang/AST/ASTContext.h>
#include <clang/AST/Expr.h>
#include <llvm/ADT/APSInt.h>

#include <optional>

namespace envy_ast
{
    /**
     * @brief The width of a type in bits, safely.
     * @param type    The type, which may be null, dependent or incomplete.
     * @param context The AST context.
     * @return        The width, or zero where there is no answer.
     *
     * ASTContext::getTypeSize is the sibling of Expr::EvaluateAs* and fails the same
     * way: it asserts that the type is not dependent, and in a release build walks a
     * layout that was never computed and dereferences null. An incomplete type has no
     * size either.
     *
     * C reaches none of that, which is why every call site was written without a guard.
     * C++ reaches it the moment a detector is let near a template — a `memcpy` inside
     * glaze took the analyser down the first time reporting scope allowed a finding in
     * that header. Zero means "no answer", and every caller already had to handle a
     * width it could not determine.
     */
    inline uint64_t type_width(clang::QualType type, const clang::ASTContext& context)
    {
        // isUndeducedType covers an auto or decltype(auto) whose deduction never
        // happened — the pattern of an uninstantiated template. It is NOT implied by
        // isDependentType: a deduction that simply did not run leaves a type that
        // answers no to every other question here and still has no size, and asking
        // for one takes the process down.
        if (type.isNull() || type->isDependentType() || type->isUndeducedType() ||
            type->isIncompleteType() || type->isFunctionType())
        {
            return 0U;
        }

        return context.getTypeSize(type);
    }

    /**
     * @brief The size of a type in bytes, safely.
     * @param type    The type, which may be null, dependent or incomplete.
     * @param context The AST context.
     * @return        The size, or zero where there is no answer.
     */
    inline int64_t type_size_bytes(clang::QualType type, const clang::ASTContext& context)
    {
        const uint64_t bits = type_width(type, context);

        return (bits == 0U)
                   ? 0
                   : static_cast<int64_t>(context.getTypeSizeInChars(type).getQuantity());
    }

    /**
     * @brief Evaluate an expression as an integer constant, safely.
     * @param expr    The expression, which may be null.
     * @param out     Receives the result when the answer is true.
     * @param context The AST context the expression belongs to.
     * @return        True when @p expr is a constant integer this build can compute.
     */
    inline bool const_int(const clang::Expr* expr, clang::Expr::EvalResult& out,
                          clang::ASTContext& context)
    {
        return (expr != nullptr) && !expr->isValueDependent() &&
               expr->EvaluateAsInt(out, context);
    }

    /**
     * @brief Evaluate an expression as a constant condition, safely.
     * @param expr    The expression, which may be null.
     * @param out     Receives the result when the answer is true.
     * @param context The AST context the expression belongs to.
     * @return        True when @p expr is a constant condition this build can compute.
     */
    inline bool const_bool(const clang::Expr* expr, bool& out, clang::ASTContext& context)
    {
        return (expr != nullptr) && !expr->isValueDependent() &&
               expr->EvaluateAsBooleanCondition(out, context);
    }

    /**
     * @brief Whether an expression is an integer constant expression, safely.
     * @param expr    The expression, which may be null.
     * @param context The AST context the expression belongs to.
     * @return        True when @p expr is such a constant.
     */
    inline bool is_const_int(const clang::Expr* expr, clang::ASTContext& context)
    {
        return (expr != nullptr) && !expr->isValueDependent() &&
               expr->isIntegerConstantExpr(context);
    }

    /**
     * @brief Evaluate an expression as a floating constant, safely.
     * @param expr    The expression, which may be null.
     * @param out     Receives the value when the answer is true.
     * @param context The AST context the expression belongs to.
     * @return        True when @p expr is a constant of floating type this build can
     *                compute.
     */
    inline bool const_float(const clang::Expr* expr, llvm::APFloat& out,
                            clang::ASTContext& context)
    {
        return (expr != nullptr) && !expr->isValueDependent() &&
               expr->EvaluateAsFloat(out, context);
    }

    /**
     * @brief An expression's value as an integer constant, safely.
     * @param expr    The expression, which may be null.
     * @param context The AST context the expression belongs to.
     * @return        The value, or no value when @p expr is not such a constant.
     */
    inline std::optional<llvm::APSInt> const_value(const clang::Expr* expr,
                                                   clang::ASTContext& context)
    {
        if ((expr == nullptr) || expr->isValueDependent())
        {
            return std::nullopt;
        }

        return expr->getIntegerConstantExpr(context);
    }
} // namespace envy_ast
