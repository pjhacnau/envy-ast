/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_sideeffects.cpp
* Description: Detectors for MISRA C:2025 chapter 13 (Side effects) — the rules
*              that limit how many things one expression is allowed to do.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Report a macro's
*                                    use-site violations at
*                                    each use, and name the
*                                    macro chain
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // Chapter 13's only node of its own. Chapter 9 enters an initializer at the
        // declaration that owns it, which is right for its rules and not for this one:
        // a compound literal's list belongs to no declaration, and the standard's own
        // non-compliant example is exactly that.
        bool RuleVisitor::VisitInitListExpr(clang::InitListExpr* list)
        {
            check_initializer_side_effects(list);

            // R111 (11.9) — the '{ 0 }' exception, recorded on the list before the
            // conversion inside it is visited (rules_conversions.cpp).
            note_zero_initializer(list);

            // R352 (C++ 7.0.6) — each element of an aggregate's or an array's list
            // initializes its member or element (rules_cpp_assignment.cpp).
            check_list_conversions(list);

            return true;
        }

        // R118 · MISRA C:2025 Rule 13.3 — an increment or decrement should be the only
        // side effect of the expression it appears in. Combining it with an assignment,
        // a second increment or a call leaves the order in which they take effect up to
        // the compiler, and hides the update from a reader looking for a value.
        //
        // The rule constrains the *full expression*, so the verdict is reached once per
        // full expression however many increments it contains. Sub-expressions the
        // language would not evaluate (a branch of ?: that is not taken, the right
        // operand of a short-circuit operator) are counted as well, which is what the
        // rule's amplification requires.
        void RuleVisitor::check_increment_side_effects(clang::UnaryOperator* op)
        {
            if (!op->isIncrementDecrementOp())
            {
                return;
            }

            const clang::Expr* root = full_expression_of(op);
            if (!reported_full_expressions.insert(root).second)
            {
                return; // this full expression has already been judged
            }

            if (count_side_effects(root) <= 1U)
            {
                return; // the increment is the only side effect — what the rule wants
            }

            report_at_use("R118", op->getOperatorLoc(), increment_side_effect_message());
        }

        // R119 · MISRA C:2025 Rule 13.4 — an assignment is written for its effect, not
        // for its value; using the value as well puts a modification where a reader is
        // looking for one. The classic case is 'if (x = y)', which reads as a
        // comparison. Both simple and compound assignment are in scope, and a chain
        // 'a = b = c' reports the inner assignments, whose values the outer ones use.
        void RuleVisitor::check_assignment_result_used(clang::BinaryOperator* op)
        {
            // R464 · MISRA C++:2023 Rule 22.4.1 — what may be assigned to errno.
            check_errno_assignment(op);

            if (!op->isAssignmentOp())
            {
                return;
            }

            if (is_value_discarded(op))
            {
                return;
            }

            report_at_use(twin("R119", "R377"), op->getOperatorLoc(),
                          assignment_result_message());
        }

        // R120 · MISRA C:2025 Rule 13.5 — the right-hand operand of && or || is
        // evaluated only when the left one has not already settled the answer, so
        // anything it does happens on some paths through the code and not on others.
        // The reader sees a condition; what is also there is a modification that may
        // never take place.
        //
        // The rule is classified Undecidable, and the undecidable part is precisely the
        // function call: whether a callee's side effects are persistent as its caller
        // sees them depends on the whole program, since a call that only touches its
        // own locals is compliant while one that writes a static or a register is not.
        // A call is therefore passed over rather than guessed at.
        //
        // What *is* decidable is what the operand does itself, and that is what is
        // reported: an assignment, an increment or decrement, or an access to a
        // volatile object — the three the glossary's definition of a persistent side
        // effect names for an expression standing where this one stands. That
        // under-reports and never over-reports.
        //
        // MISRA C++ Rule 8.14.1 reads the same glossary term, and two more of its items
        // are decidable there (the readings R472-D1 and R472-D2, built for both C++ rules
        // alike as their design recommended, and the user's to reverse): a call the
        // library specifies as modifying a container, a stream or a file
        // (library_effect_of), and an exception raised in the operand that leaves the
        // function -- no try block of the function encloses the operator, and the function
        // is not one that cannot throw. A C unit's scan is what it always was, so the two
        // twins now answer the same operand differently; whether Rule 13.5 should read the
        // term alike is the user's to decide.
        void RuleVisitor::check_logical_rhs_side_effects(clang::BinaryOperator* op)
        {
            PersistentEffectFinder finder;

            if ((op->getOpcode() != clang::BO_LAnd) && (op->getOpcode() != clang::BO_LOr))
            {
                return;
            }

            finder.skip_nested_logical_rhs = true;
            if (is_cpp)
            {
                finder.library_sources = &context.getSourceManager();
            }
            finder.TraverseStmt(op->getRHS());

            if (finder.at != nullptr)
            {
                report_at_use(twin("R120", "R375"), op->getOperatorLoc(),
                              logical_rhs_side_effect_message());
                return;
            }

            if ((finder.thrown != nullptr) && throw_leaves_function(op))
            {
                report_at_use("R375", op->getOperatorLoc(), logical_rhs_throw_message());
            }
        }

        // R116 · MISRA C:2025 Rule 13.1 — an initializer list must contain no persistent
        // side effect. The order in which the language evaluates the expressions of an
        // initializer list is unspecified, so where two of them do something the result
        // depends on a choice the compiler makes and need not survive a rebuild. One is
        // enough to be non-compliant, which is what the standard's own first example
        // shows: a volatile object read into an array initializer.
        //
        // C90 could not have this problem — an aggregate with automatic storage had to
        // be initialized from constant expressions — but C99 onward allows run-time
        // expressions there, and compound literals as well.
        //
        // Undecidable for the same reason 13.5 is: a call in an element may or may not
        // have a persistent side effect, and answering that needs the whole program. A
        // call is passed over; what the element does itself is reported.
        //
        // The nested case needs no separate handling. An inner list is scanned by its
        // own visit and by every list enclosing it, but all of them find the *first*
        // offending element and report it at the same place — and the reporter keeps one.
        // The same collapse covers the two forms Clang keeps of a list holding a
        // designated initializer.
        void RuleVisitor::check_initializer_side_effects(const clang::InitListExpr* list)
        {
            const clang::Stmt* effect = first_persistent_side_effect(list, false);
            if (effect == nullptr)
            {
                return;
            }

            report_at_use("R116", effect->getBeginLoc(), initializer_side_effect_message());
        }

        // R117 · MISRA C:2025 Rule 13.2 — an expression must give the same value, and
        // leave the same behind it, whichever order the compiler chooses to evaluate it
        // in. Most operators may take their operands in any order, so an object touched
        // twice in one stretch of an expression can end up with either of two values,
        // and the code says nothing about which.
        //
        // The rule's amplification is stricter than its headline, deliberately, and is
        // six clauses about what may happen between two adjacent sequence points. Four
        // of them are decidable from one syntax tree and are what is implemented:
        //
        //   1. no object modified more than once;
        //   3. no object both modified and read, unless the read contributes to the
        //      value being stored;
        //   4/5/6. at most one modification of a volatile or atomic object, at most one
        //      read of a volatile one, at most one read of an atomic one.
        //
        // Clauses 4 to 6 count accesses by *type*, not by object — the standard's own
        // example makes `t = v1 + v2` non-compliant for two distinct volatile objects,
        // because the order the two registers are read in is unspecified and for
        // hardware that can matter. `PORT = PORT & 0x80u` is its compliant counterpart:
        // one read and one modification, and the read contributes to what is stored.
        //
        // Undecidable for the reason Note 1 gives: an object can be reached through a
        // pointer or by a called function, and neither is visible here. Accesses through
        // a pointer still count towards the volatile and atomic clauses, which need no
        // identity; a call is passed over entirely, as it is for 13.1 and 13.5.
        //
        // R313 · MISRA C++:2023 Rule 4.6.1 says the same thing in the C++11 memory model's
        // vocabulary rather than C's sequence points: a side effect on a memory location
        // may not be unsequenced or indeterminately sequenced against another side effect
        // on it, or against a value computation reading it. Clauses 1 and 3 are that
        // statement exactly, and the volatile clauses are C++'s too — more strictly, in
        // fact, since it treats *all* volatile accesses as one location where C counts
        // reads and writes of each object.
        //
        // **One thing does differ, and it is a difference of language rather than of
        // rule.** C++17 sequenced several expressions that C leaves unsequenced, and the
        // rule's own note warns of it: 'a[ i ] = i++' is undefined in C and well defined
        // in C++. SequenceAccessCollector is told which language it is reading, and in
        // C++ the assignment, shift and subscript operators become region boundaries.
        void RuleVisitor::check_evaluation_order(const clang::Expr* expr)
        {
            const clang::Expr* root = full_expression_of(expr);
            if (!ordered_full_expressions.insert(root).second)
            {
                return; // this full expression has already been judged
            }

            check_sequence_region(root);
        }

        // Whether anything else in the region is unsequenced against this access.
        //
        // The volatile and atomic clauses count accesses, not objects, and an access
        // nothing can race with is not the hazard they are about. In C every access in a
        // region races with every other and this is always true; in C++17 an assignment,
        // a shift or a subscript may already have put two of them in order.
        bool RuleVisitor::unsequenced_against_another(const std::vector<SequenceAccess>& all,
                                                      std::size_t                        which)
        {
            std::size_t other = 0U;

            for (other = 0U; other < all.size(); ++other)
            {
                if ((other != which) &&
                    !SequenceAccessCollector::sequenced(all[which], all[other]))
                {
                    return true;
                }
            }

            return false;
        }

        // One stretch of an expression that carries no sequence point, and then each
        // stretch nested inside it. The clauses are evaluated in the order the standard
        // states them, and the first breach ends the region: the fix is to split the
        // expression into statements, which settles every clause at once.
        void RuleVisitor::check_sequence_region(const clang::Expr* region)
        {
            SequenceAccessCollector collector;

            collector.is_cpp = analysing_cpp();
            collector.TraverseStmt(const_cast<clang::Expr*>(region));

            uint32_t    volatile_writes = 0U;
            uint32_t    volatile_reads  = 0U;
            uint32_t    atomic_reads    = 0U;
            bool        reported        = false;
            std::size_t outer           = 0U;
            std::size_t inner           = 0U;

            for (outer = 0U; (outer < collector.accesses.size()) && !reported; ++outer)
            {
                const SequenceAccess& access = collector.accesses[outer];

                // The volatile and atomic clauses count accesses rather than objects,
                // so an access is counted only while something else in the region is
                // unsequenced against it — in C that is everything, and in C++17 an
                // assignment, shift or subscript may already have ordered the pair.
                if (unsequenced_against_another(collector.accesses, outer))
                {
                    if (access.modify)
                    {
                        volatile_writes += (access.is_volatile || access.is_atomic) ? 1U : 0U;
                    }
                    else
                    {
                        volatile_reads += access.is_volatile ? 1U : 0U;
                        atomic_reads += access.is_atomic ? 1U : 0U;
                    }
                }

                if (!access.modify || (access.object == nullptr))
                {
                    continue;
                }

                for (inner = 0U; inner < collector.accesses.size(); ++inner)
                {
                    const SequenceAccess& other = collector.accesses[inner];
                    if ((inner == outer) || (other.object == nullptr) ||
                        !same_lvalue(other.object, access.object, context) ||
                        SequenceAccessCollector::sequenced(access, other))
                    {
                        continue;
                    }

                    if (other.modify)
                    {
                        // Clause 1. Reported at the later of the two, which is the one
                        // whose effect may or may not survive.
                        reporter.report(
                            twin("R117", "R313"), other.at->getBeginLoc(),
                            twice_modified_message(object_spelling(access.object, context)));
                        reported = true;
                        break;
                    }

                    if (!contains(access.owner, other.at))
                    {
                        // Clause 3. A read inside the modifying expression itself is
                        // what computes the value being stored, and is allowed; one
                        // anywhere else in the region is not.
                        reporter.report(
                            twin("R117", "R313"), other.at->getBeginLoc(),
                            modified_and_read_message(object_spelling(access.object, context)));
                        reported = true;
                        break;
                    }
                }
            }

            if (!reported)
            {
                if (volatile_writes > 1U)
                {
                    reporter.report(twin("R117", "R313"), region->getBeginLoc(),
                                    unsequenced_access_message("modifies more than one "
                                                               "volatile or atomic object"));
                }
                else if (volatile_reads > 1U)
                {
                    reporter.report(twin("R117", "R313"), region->getBeginLoc(),
                                    unsequenced_access_message("reads more than one "
                                                               "volatile object"));
                }
                else if (atomic_reads > 1U)
                {
                    reporter.report(twin("R117", "R313"), region->getBeginLoc(),
                                    unsequenced_access_message("reads more than one "
                                                               "atomic object"));
                }
            }

            for (const clang::Expr* subregion : collector.subregions)
            {
                check_sequence_region(subregion);
            }
        }

        // Whether one node lies within another's subtree.
        bool RuleVisitor::contains(const clang::Stmt* outer, const clang::Stmt* inner)
        {
            if ((outer == nullptr) || (inner == nullptr))
            {
                return false;
            }

            if (outer == inner)
            {
                return true;
            }

            for (const clang::Stmt* child : outer->children())
            {
                if (contains(child, inner))
                {
                    return true;
                }
            }

            return false;
        }

        // R121 · MISRA C:2025 Rule 13.6 — sizeof yields a size, and its operand is
        // normally not evaluated at all, so anything the operand appears to do simply
        // does not happen. Both spellings are checked: sizeof of an expression, and
        // sizeof of a type name that is a variable-length array, whose size expression
        // *is* evaluated — the same source then behaving two different ways.
        //
        // The rule's exception (a volatile lvalue operand that is not a variable-length
        // array) needs no code here: a volatile access is not among the side effects
        // this file counts.
        void RuleVisitor::check_sizeof_side_effects(clang::UnaryExprOrTypeTraitExpr* expr)
        {
            if (expr->getKind() != clang::UETT_SizeOf)
            {
                return;
            }

            uint32_t                        effects = 0U;
            std::vector<const clang::Expr*> sizes;

            if (expr->isArgumentType())
            {
                collect_array_size_exprs(expr->getArgumentType(), sizes);
                for (const clang::Expr* size : sizes)
                {
                    effects += count_side_effects(size);
                }
            }
            else
            {
                effects = count_side_effects(expr->getArgumentExpr());
            }

            if (effects != 0U)
            {
                report_at_use("R121", expr->getBeginLoc(), sizeof_side_effect_message());
            }
        }

        // The full expression an expression belongs to: the outermost expression that
        // is not itself part of another one. Walking up until the parent is no longer
        // an expression lands exactly there, and gives the language's own boundaries
        // for free — each of the three clauses of a for statement is reached
        // separately, as is a declarator's initializer, because a statement or a
        // declaration ends the walk.
        const clang::Expr* RuleVisitor::full_expression_of(const clang::Expr* expr) const
        {
            const clang::Expr* current = expr;

            for (;;)
            {
                const auto parents = context.getParents(*current);
                if (parents.empty())
                {
                    break;
                }

                const auto* parent = parents[0].get<clang::Expr>();
                if (parent == nullptr)
                {
                    break;
                }

                current = parent;
            }

            return current;
        }

        // Every size expression a type computes at run time, innermost first. Only a
        // variably modified type has any, which is the gate; from there the canonical
        // form is walked, so a typedef standing for such a type is followed through
        // without a separate desugaring step.
        void RuleVisitor::collect_array_size_exprs(clang::QualType                  type,
                                                   std::vector<const clang::Expr*>& out)
        {
            if (type.isNull() || !type->isVariablyModifiedType())
            {
                return; // nothing in this type is computed at run time
            }

            const clang::Type* node = type.getCanonicalType().getTypePtr();

            if (const auto* array = llvm::dyn_cast<clang::VariableArrayType>(node))
            {
                out.push_back(array->getSizeExpr());
                collect_array_size_exprs(array->getElementType(), out);
                return;
            }

            if (const auto* array = llvm::dyn_cast<clang::ArrayType>(node))
            {
                collect_array_size_exprs(array->getElementType(), out);
                return;
            }

            if (const auto* pointer = llvm::dyn_cast<clang::PointerType>(node))
            {
                collect_array_size_exprs(pointer->getPointeeType(), out);
                return;
            }

            if (const auto* function = llvm::dyn_cast<clang::FunctionProtoType>(node))
            {
                collect_array_size_exprs(function->getReturnType(), out);
                for (const clang::QualType parameter : function->getParamTypes())
                {
                    collect_array_size_exprs(parameter, out);
                }
            }
        }

        // How many potential side effects a subtree contains. The traversal only reads
        // the AST; the const_cast is there because RecursiveASTVisitor has no const
        // form.
        uint32_t RuleVisitor::count_side_effects(const clang::Stmt* node)
        {
            if (node == nullptr)
            {
                return 0U;
            }

            SideEffectCounter counter;
            counter.TraverseStmt(const_cast<clang::Stmt*>(node));

            return counter.count;
        }

        // The first thing in a subtree that is still done after it — modifies an
        // object, or touches a volatile one — or nullptr where there is none. The
        // traversal only reads the AST; the const_cast is there because
        // RecursiveASTVisitor has no const form.
        const clang::Stmt* RuleVisitor::first_persistent_side_effect(const clang::Stmt* node,
                                                                     bool skip_logical_rhs)
        {
            if (node == nullptr)
            {
                return nullptr;
            }

            PersistentEffectFinder finder;
            finder.skip_nested_logical_rhs = skip_logical_rhs;
            finder.TraverseStmt(const_cast<clang::Stmt*>(node));

            return finder.at;
        }

        std::string RuleVisitor::increment_side_effect_message()
        {
            return "This expression combines an increment or decrement with another side "
                   "effect — an assignment, a second increment, or a function call. The "
                   "order in which they take effect is not fixed, so perform the increment "
                   "in a statement of its own.";
        }

        std::string RuleVisitor::assignment_result_message()
        {
            return "The value this assignment produces is used by the surrounding "
                   "expression; that puts a modification where a reader is looking for a "
                   "value, and reads like a comparison — assign in a statement of its own, "
                   "then use the variable.";
        }

        std::string RuleVisitor::twice_modified_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is modified twice in one stretch of this expression, with no "
                   "sequence point between them, so which modification survives is up to "
                   "the compiler. Split the expression into statements.";
        }

        std::string RuleVisitor::modified_and_read_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is read here and modified elsewhere in the same stretch of this "
                   "expression, and the read plays no part in computing what is stored — "
                   "so whether it sees the old value or the new one is up to the "
                   "compiler. Split the expression into statements.";
        }

        std::string RuleVisitor::unsequenced_access_message(const char* what)
        {
            return std::string("This expression ") + what +
                   " with no sequence point between the accesses, so the order they "
                   "happen in is not fixed — which for a hardware register or a value "
                   "another thread may change is a difference that shows. Read each into "
                   "its own object first.";
        }

        std::string RuleVisitor::initializer_side_effect_message()
        {
            return "This initializer list contains something that outlives its own "
                   "evaluation — a modification, or an access to a volatile object. The "
                   "order in which the elements of a list are evaluated is not fixed, so "
                   "compute the value before the declaration and initialize from it.";
        }

        std::string RuleVisitor::logical_rhs_side_effect_message()
        {
            return "The right-hand operand of this && or || is evaluated only when the "
                   "left one has not already settled the result, and it modifies an object "
                   "or reads a volatile one — so that happens on some paths and not on "
                   "others. Do it in a statement of its own, before the condition.";
        }

        std::string RuleVisitor::logical_rhs_throw_message()
        {
            return "The right-hand operand of this && or || is evaluated only when the "
                   "left one has not already settled the result, and it can raise an "
                   "exception that leaves this function — so that happens on some paths "
                   "and not on others. Test for the condition in a statement of its own, "
                   "before this one.";
        }

        std::string RuleVisitor::sizeof_side_effect_message()
        {
            return "The operand of sizeof contains a side effect — an assignment, an "
                   "increment, or a function call. The operand is normally not evaluated, "
                   "so that side effect does not happen; compute the value before the "
                   "sizeof.";
        }
    } // namespace detail
} // namespace envy_ast
