/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: direct_calls.hpp
* Description: The functions a function body calls by name, as Rule 17.2 and
*              MISRA C++ Rule 8.2.10 count a call.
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

#include <cstdint>

#include <vector>

#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ExprConcepts.h>
#include <clang/AST/RecursiveASTVisitor.h>

namespace envy_ast
{
    namespace detail
    {
        /*
         *   Every function a body calls by name, and whether one of them is a given
         *   function. Traverse the body with TraverseStmt.
         */
        class DirectCallFinder : public clang::RecursiveASTVisitor<DirectCallFinder>
        {
        public:
            // The function whose own calls to itself are being looked for; may be null.
            const clang::FunctionDecl* target = nullptr;

            // A call to 'target', anywhere in the body but an unevaluated operand.
            bool calls_target = false;

            // The callees of the evaluated calls outside a nested lambda, block or local
            // class, in the order they are written. A callee called twice is listed twice.
            std::vector<const clang::FunctionDecl*> callees;

        public:
            bool VisitCallExpr(clang::CallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                if (callee == nullptr)
                {
                    return true; // through a pointer: nothing here can say which function
                }

                if ((target != nullptr) &&
                    (callee->getCanonicalDecl() == target->getCanonicalDecl()))
                {
                    calls_target = true;
                }

                if (nested == 0U)
                {
                    callees.push_back(callee);
                }

                return true;
            }

            bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr)
            {
                if ((expr != nullptr) && !expr->isArgumentType() &&
                    !expr->getArgumentExpr()->getType()->isVariableArrayType())
                {
                    return true;
                }

                return clang::RecursiveASTVisitor<
                    DirectCallFinder>::TraverseUnaryExprOrTypeTraitExpr(expr);
            }

            bool TraverseCXXNoexceptExpr(clang::CXXNoexceptExpr*)
            {
                return true;
            }

            bool TraverseCXXTypeidExpr(clang::CXXTypeidExpr* expr)
            {
                if ((expr != nullptr) && !expr->isPotentiallyEvaluated())
                {
                    return true;
                }

                return clang::RecursiveASTVisitor<DirectCallFinder>::TraverseCXXTypeidExpr(
                    expr);
            }

            bool TraverseGenericSelectionExpr(clang::GenericSelectionExpr* selection)
            {
                if ((selection != nullptr) && !selection->isResultDependent())
                {
                    return (selection->getResultExpr() == nullptr) ||
                           TraverseStmt(selection->getResultExpr());
                }

                return clang::RecursiveASTVisitor<
                    DirectCallFinder>::TraverseGenericSelectionExpr(selection);
            }

            bool TraverseRequiresExpr(clang::RequiresExpr*)
            {
                return true;
            }

            bool TraverseDecltypeTypeLoc(clang::DecltypeTypeLoc, bool = true)
            {
                return true;
            }

            bool TraverseTypeOfExprTypeLoc(clang::TypeOfExprTypeLoc, bool = true)
            {
                return true;
            }

            bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
            {
                ++nested;
                const bool result =
                    clang::RecursiveASTVisitor<DirectCallFinder>::TraverseLambdaExpr(lambda);
                --nested;

                return result;
            }

            bool TraverseBlockExpr(clang::BlockExpr* block)
            {
                ++nested;
                const bool result =
                    clang::RecursiveASTVisitor<DirectCallFinder>::TraverseBlockExpr(block);
                --nested;

                return result;
            }

            bool TraverseCXXRecordDecl(clang::CXXRecordDecl* record)
            {
                ++nested;
                const bool result =
                    clang::RecursiveASTVisitor<DirectCallFinder>::TraverseCXXRecordDecl(record);
                --nested;

                return result;
            }

        private:
            uint32_t nested = 0U;
        };
    } // namespace detail
} // namespace envy_ast
