/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_memory.cpp
* Description: Detectors for the MISRA C++:2023 guidelines about allocation and
*              ownership, and for the algorithm results that must not be
*              dropped.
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
        // R456 · Rule 21.6.2 and R457 · Rule 21.6.3 — the new expression.
        //
        // A plain new hands the program storage whose release it must then track by
        // hand, on every path; the standard owning types do that by construction. A
        // *placement* new is the advanced facility: it constructs into storage the
        // program supplies, so whether that storage holds a live object afterwards is
        // something only the program knows. The no-throw form is not placement in this
        // sense — the rule lists it among the permitted overloads — and it is told apart
        // by the type of its argument.
        bool RuleVisitor::VisitCXXNewExpr(clang::CXXNewExpr* expr)
        {
            // R352 (C++ 7.0.6) — what a new-expression initializes with is not a
            // variable's initialization; recorded before the list itself is visited.
            note_allocation_initializer(expr);

            // R420 (15.1.4) — an aggregate allocated with no initializer.
            check_aggregate_allocation(expr);

            if (expr->getNumPlacementArgs() > 0U)
            {
                if (!is_nothrow_placement(expr))
                {
                    reporter.report("R457", expr->getBeginLoc(),
                                    "This is a placement new: it constructs into storage "
                                    "the program supplies, so whether that storage holds a "
                                    "live object afterwards is not something the object "
                                    "model can answer.");
                    return true;
                }
            }

            reporter.report("R456", expr->getBeginLoc(),
                            "This allocates with new, so something must release it on "
                            "every path out of every function that can reach it. "
                            "std::make_unique, std::make_shared or a container do that by "
                            "construction.");
            return true;
        }

        // Whether the placement argument is the no-throw tag, which the rule permits.
        bool RuleVisitor::is_nothrow_placement(const clang::CXXNewExpr* expr) const
        {
            for (const clang::Expr* argument : expr->placement_arguments())
            {
                const clang::QualType type = argument->getType().getNonReferenceType();
                const clang::TagDecl* tag  = type->getAsTagDecl();
                if ((tag != nullptr) && (tag->getName() == "nothrow_t"))
                {
                    return true;
                }
            }

            return false;
        }

        // R456 · Rule 21.6.2 and R459 · Rule 21.6.5 — the delete expression.
        //
        // Deleting a pointer whose class is still incomplete is undefined behaviour as
        // soon as the complete type turns out to have a non-trivial destructor or its
        // own deallocation function, and the compiler can see neither at that point. The
        // rule bites even where the complete type is trivially destructible today,
        // because that is a property of the class which can change without anything at
        // the deletion site changing.
        bool RuleVisitor::VisitCXXDeleteExpr(clang::CXXDeleteExpr* expr)
        {
            const clang::Expr* operand = expr->getArgument();
            if (operand != nullptr)
            {
                const clang::QualType       pointee = operand->getType()->getPointeeType();
                const clang::CXXRecordDecl* record =
                    pointee.isNull() ? nullptr : pointee->getAsCXXRecordDecl();
                if ((record != nullptr) && !record->isCompleteDefinition())
                {
                    reporter.report("R459", expr->getBeginLoc(),
                                    "This deletes a pointer to a class that is still "
                                    "incomplete here. If the complete type has a "
                                    "non-trivial destructor or its own deallocation "
                                    "function, the behaviour is undefined — and nothing "
                                    "at this line would change if it gained one.");
                }
            }

            reporter.report("R456", expr->getBeginLoc(),
                            "This releases memory with delete, so its lifetime is being "
                            "managed by hand: every path that allocated must reach here "
                            "exactly once. std::unique_ptr and std::shared_ptr make that "
                            "true by construction.");
            return true;
        }

        // R458 · Rule 21.6.4 — if a project defines a global delete operator in either
        // the sized or the unsized form, it must define both. A delete expression is not
        // always specified to select one form or the other, so a project supplying only
        // one can find deallocation going through the implementation's version of the
        // other, with the two halves of the allocator disagreeing about what was
        // allocated.
        //
        // Both must exist in the *program*, not in this unit, so the finding is recorded
        // per unit and reported at the end of the traversal — the same shape as the
        // other whole-unit checks in rules_resources.cpp. A project splitting the two
        // across translation units would be reported wrongly, which is a narrowing the
        // System phase would remove.
        void RuleVisitor::note_global_delete(const clang::FunctionDecl* function)
        {
            if (function->getOverloadedOperator() != clang::OO_Delete)
            {
                return;
            }

            if (!function->getDeclContext()->isTranslationUnit())
            {
                return; // a member operator delete is a different thing
            }

            if (function->getNumParams() == 2U)
            {
                const clang::QualType second = function->getParamDecl(1U)->getType();
                if (second->isIntegerType())
                {
                    sized_delete = function->getLocation();
                    return;
                }
            }

            if (function->getNumParams() == 1U)
            {
                unsized_delete = function->getLocation();
            }
        }

        void RuleVisitor::check_global_delete_pair()
        {
            if (sized_delete.isValid() == unsized_delete.isValid())
            {
                return; // both or neither
            }

            const clang::SourceLocation where =
                sized_delete.isValid() ? sized_delete : unsized_delete;

            reporter.report("R458", where,
                            sized_delete.isValid()
                                ? "This project defines the sized global operator delete but "
                                  "not the unsized one. A delete expression is not always "
                                  "specified to choose between them, so some deallocations "
                                  "will go to the implementation's version instead of this."
                                : "This project defines the unsized global operator delete "
                                  "but not the sized one. A delete expression is not always "
                                  "specified to choose between them, so some deallocations "
                                  "will go to the implementation's version instead of this.");
        }

        // R465 · Rule 23.11.1 — the smart pointer constructors that adopt a raw pointer.
        // std::make_unique and std::make_shared create the object and its owner in one
        // step, so there is no window in which the object exists and nothing owns it —
        // a window an exception can open, and one in which the same raw pointer can be
        // handed to a second owner that also believes it is responsible.
        bool RuleVisitor::VisitCXXConstructExpr(clang::CXXConstructExpr* expr)
        {
            // R352 (C++ 7.0.6) — a constructor's arguments are assignments to its
            // parameters (rules_cpp_assignment.cpp).
            check_constructor_argument_conversions(expr);

            const clang::CXXConstructorDecl* constructor = expr->getConstructor();
            if ((constructor == nullptr) || (expr->getNumArgs() == 0U))
            {
                return true;
            }

            const clang::CXXRecordDecl* record = constructor->getParent();
            if ((record == nullptr) ||
                ((record->getName() != "unique_ptr") && (record->getName() != "shared_ptr")))
            {
                return true;
            }

            const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
                record->getDeclContext()->getRedeclContext());
            if ((space == nullptr) || !space->isStdNamespace())
            {
                return true;
            }

            const clang::Expr* first = expr->getArg(0U)->IgnoreParenImpCasts();
            if (!first->getType()->isPointerType())
            {
                return true; // the default, move and converting constructors
            }

            reporter.report("R465", expr->getBeginLoc(),
                            "This hands a raw pointer to a smart pointer's constructor. "
                            "Between the allocation and this call the object is owned by "
                            "nobody, and the same pointer can reach a second owner. "
                            "std::make_unique and std::make_shared close both gaps.");
            return true;
        }

        // R476 · Rule 28.6.4 — the results of the algorithms that do not remove, and of
        // the query that does not clear.
        //
        // std::remove and its neighbours shuffle the surviving elements to the front and
        // return the new logical end, which the caller must pass to erase for anything
        // actually to go; an empty query answers a question and changes nothing. In both
        // cases a discarded result means the code does not do what it reads as doing.
        //
        // Unlike Rule 0.1.2, a cast to void does not excuse it: there is no reading under
        // which dropping this particular value was intended.
        void RuleVisitor::check_discarded_algorithm_result(const clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if (callee == nullptr)
            {
                return;
            }

            if (!callee->getDeclName().isIdentifier())
            {
                return; // a constructor, destructor or operator has no plain identifier
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "remove") && (name != "remove_if") && (name != "unique") &&
                (name != "empty"))
            {
                return;
            }

            // A member of a container, or a free function in namespace std. A project's
            // own function of the same name is not this rule's business.
            const clang::DeclContext* owner = callee->getDeclContext()->getRedeclContext();
            const auto* space   = llvm::dyn_cast_or_null<clang::NamespaceDecl>(owner);
            const bool  library = ((space != nullptr) && space->isStdNamespace()) ||
                                  (llvm::isa<clang::CXXMethodDecl>(callee) &&
                                   is_standard_library_function(callee));
            if (!library)
            {
                return;
            }

            if (!is_value_discarded(call) && !is_cast_to_void(call))
            {
                return;
            }

            reporter.report("R476", call->getBeginLoc(),
                            "The result of this call is dropped. remove, remove_if and "
                            "unique do not remove anything — they move the survivors to "
                            "the front and return the new end, which erase needs — and an "
                            "empty query changes nothing at all. A cast to void does not "
                            "excuse it here, because there is no reading under which "
                            "discarding this value was intended.");
        }
    } // namespace detail
} // namespace envy_ast
