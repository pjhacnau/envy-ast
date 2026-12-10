/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_statements.cpp
* Description: Detectors for MISRA C++:2023 chapter 9 (Statements) that have no
*              MISRA C counterpart to ride on.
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
        // R381 · MISRA C++:2023 Rule 9.3.1 — the body of an iteration-statement must
        // be a compound-statement. The other four loop and selection forms are visited
        // by chapter 15's detectors, which report the same finding through twin(); a
        // range-based for exists only in C++, so it is visited here.
        bool RuleVisitor::VisitCXXForRangeStmt(clang::CXXForRangeStmt* statement)
        {
            if (!is_compound(statement->getBody()))
            {
                reporter.report("R381", statement->getForLoc(), brace_message("for"));
            }

            check_range_initializer(statement);
            return true;
        }

        // R385 · MISRA C++:2023 Rule 9.5.2 — the range initializer may contain at most
        // one function call, and creating an object of class type or using an overloaded
        // operator counts as one.
        //
        // The language defines the loop in terms of a hidden reference bound to that
        // initializer, and lifetime extension reaches the outermost temporary only: an
        // intermediate temporary produced by a nested call is destroyed before the first
        // iteration, leaving the loop walking an object that no longer exists. Keeping
        // the initializer to a single call means there is no intermediate temporary to
        // lose.
        void RuleVisitor::check_range_initializer(const clang::CXXForRangeStmt* statement)
        {
            const clang::Expr* range = statement->getRangeInit();
            if (range == nullptr)
            {
                return;
            }

            CallCounter counter;
            counter.TraverseStmt(const_cast<clang::Expr*>(range));

            if (counter.count > 1U)
            {
                reporter.report("R385", range->getBeginLoc(),
                                "This range initializer contains more than one call. Only "
                                "the outermost temporary has its lifetime extended to the "
                                "loop, so an intermediate one is destroyed before the first "
                                "iteration and the loop walks an object that has gone.");
            }
        }

        // R380 · MISRA C++:2023 Rule 9.2.1 — an explicit type conversion in functional
        // notation must not stand alone as a statement. Such a construct creates a
        // temporary that is destroyed at the end of the statement, and it looks almost
        // exactly like a variable declaration with the name left out — where the intent
        // was a scoped guard, the lock is taken and released immediately and the code
        // meant to be protected is not.
        void RuleVisitor::check_conversion_statement(const clang::Stmt* statement)
        {
            const auto* expr = llvm::dyn_cast_or_null<clang::Expr>(statement);
            if (expr == nullptr)
            {
                return;
            }

            const clang::Expr* inner      = expr->IgnoreImplicit();
            const bool         functional = llvm::isa<clang::CXXFunctionalCastExpr>(inner) ||
                                            llvm::isa<clang::CXXTemporaryObjectExpr>(inner);
            if (!functional)
            {
                return;
            }

            reporter.report("R380", inner->getBeginLoc(),
                            "This explicit type conversion stands alone as a statement, so "
                            "the object it creates is destroyed at the end of it. Where a "
                            "scoped guard was intended, the lock is taken and released here "
                            "and what follows is unprotected — give the object a name.");
        }

        // The statement contexts a full expression can sit in. Only a compound statement
        // is checked: an expression used as a loop body or a branch is odd but is not
        // what Rule 9.2.1 is about, and reporting it would duplicate Rule 9.3.1.
        //
        // Compound statements already have a visitor — chapter 2 owns it — so this is
        // called from there rather than declaring a second one.
        void RuleVisitor::check_conversion_statements(const clang::CompoundStmt* block)
        {
            for (const clang::Stmt* statement : block->body())
            {
                check_conversion_statement(statement);
            }
        }
    } // namespace detail
} // namespace envy_ast
