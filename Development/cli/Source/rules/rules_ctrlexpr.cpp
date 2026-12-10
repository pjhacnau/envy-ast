/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_ctrlexpr.cpp
* Description: Detectors for MISRA C:2025 chapter 14 (Control statement
*              expressions) — the expressions inside if / while / do / for, and
*              the condition of a switch.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      An invariant a system
*                                    macro writes, as
*                                    glibc's assert does, is
*                                    the library's
********************************************************************************
*/

#include <algorithm>
#include <set>
#include <string>
#include <optional>
#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // One change a loop makes to an object, with the direction it moves the
            // object in where that can be read off the expression: +1 up and -1 down by
            // a constant amount; +2 away from zero and -2 towards it by a constant
            // positive factor; and 0 for anything that is not a step of a fixed
            // direction.
            struct CounterStep
            {
                const clang::Expr* object    = nullptr;
                int32_t            direction = 0;
            };

            // The sign of a constant step: +1, -1, and 0 for zero, for a NaN, and for
            // anything that is not a constant at all.
            int32_t constant_sign(const clang::Expr* expr, clang::ASTContext& context)
            {
                llvm::APFloat           real(0.0);
                clang::Expr::EvalResult folded;

                if (const_float(expr, real, context))
                {
                    if (real.isZero() || real.isNaN())
                    {
                        return 0;
                    }

                    return real.isNegative() ? -1 : 1;
                }

                if (const_int(expr, folded, context) && folded.Val.isInt())
                {
                    const llvm::APSInt& value = folded.Val.getInt();
                    if (value.isZero())
                    {
                        return 0;
                    }

                    return value.isNegative() ? -1 : 1;
                }

                return 0;
            }

            // Whether a constant factor moves a value away from zero (+2: more than
            // one) or towards it (-2: between zero and one); 0 for one, for a factor
            // that is not positive -- which changes the sign, so the value no longer
            // moves one way -- for a NaN, and for anything that is not a constant.
            int32_t constant_scale(const clang::Expr* expr, clang::ASTContext& context)
            {
                llvm::APFloat           real(0.0);
                clang::Expr::EvalResult folded;

                if (const_float(expr, real, context))
                {
                    if (real.isNaN() || real.isZero() || real.isNegative() || real.isInfinity())
                    {
                        return 0;
                    }

                    const llvm::APFloat            one(real.getSemantics(), 1U);
                    const llvm::APFloat::cmpResult order = real.compare(one);

                    return (order == llvm::APFloat::cmpGreaterThan) ? 2
                           : (order == llvm::APFloat::cmpLessThan)  ? -2
                                                                    : 0;
                }

                if (const_int(expr, folded, context) && folded.Val.isInt())
                {
                    const llvm::APSInt& value = folded.Val.getInt();

                    return (!value.isNegative() && (value.getZExtValue() > 1U)) ? 2 : 0;
                }

                return 0;
            }

            // What one modifying expression does to its target. The forms whose
            // direction is fixed are the ones the counter definition can rest on:
            // '++' and '--'; '+=' or '-=' a nonzero constant, and 'x = x + c',
            // 'x = c + x' or 'x = x - c'; and '*=' or '/=' a positive constant other
            // than one, and 'x = x * c', 'x = c * x' or 'x = x / c', which move a value
            // the same way on every iteration for as long as it is not zero. Everything
            // else -- a sum of two objects, a call, a recurrence, an assignment of
            // something else -- changes the object by an amount nothing here can sign,
            // so it gives direction 0. That is where the digit extraction in a printf
            // and the remainder carried by a string-to-number routine fall: both are
            // floating values the loop recomputes, and neither moves one way.
            CounterStep step_of(const clang::Expr* modification, clang::ASTContext& context)
            {
                CounterStep        step;
                const clang::Expr* written = modification->IgnoreParenImpCasts();

                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(written))
                {
                    if (unary->isIncrementDecrementOp())
                    {
                        step.object    = unary->getSubExpr();
                        step.direction = unary->isIncrementOp() ? 1 : -1;
                    }

                    return step;
                }

                const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(written);
                if ((binary == nullptr) || !binary->isAssignmentOp())
                {
                    return step;
                }

                step.object = binary->getLHS();

                if (binary->getOpcode() == clang::BO_AddAssign)
                {
                    step.direction = constant_sign(binary->getRHS(), context);
                }
                else if (binary->getOpcode() == clang::BO_SubAssign)
                {
                    step.direction = -constant_sign(binary->getRHS(), context);
                }
                else if (binary->getOpcode() == clang::BO_MulAssign)
                {
                    step.direction = constant_scale(binary->getRHS(), context);
                }
                else if (binary->getOpcode() == clang::BO_DivAssign)
                {
                    step.direction = -constant_scale(binary->getRHS(), context);
                }
                else if (binary->getOpcode() == clang::BO_Assign)
                {
                    const auto* value = llvm::dyn_cast<clang::BinaryOperator>(
                        binary->getRHS()->IgnoreParenImpCasts());
                    if (value == nullptr)
                    {
                        return step;
                    }

                    if (value->getOpcode() == clang::BO_Add)
                    {
                        if (same_lvalue(value->getLHS(), step.object, context))
                        {
                            step.direction = constant_sign(value->getRHS(), context);
                        }
                        else if (same_lvalue(value->getRHS(), step.object, context))
                        {
                            step.direction = constant_sign(value->getLHS(), context);
                        }
                    }
                    else if ((value->getOpcode() == clang::BO_Sub) &&
                             same_lvalue(value->getLHS(), step.object, context))
                    {
                        step.direction = -constant_sign(value->getRHS(), context);
                    }
                    else if (value->getOpcode() == clang::BO_Mul)
                    {
                        if (same_lvalue(value->getLHS(), step.object, context))
                        {
                            step.direction = constant_scale(value->getRHS(), context);
                        }
                        else if (same_lvalue(value->getRHS(), step.object, context))
                        {
                            step.direction = constant_scale(value->getLHS(), context);
                        }
                    }
                    else if ((value->getOpcode() == clang::BO_Div) &&
                             same_lvalue(value->getLHS(), step.object, context))
                    {
                        step.direction = -constant_scale(value->getRHS(), context);
                    }
                }

                return step;
            }

            // Every modification inside a subtree, and every object whose address is
            // taken there -- after which nothing here can say how it changes.
            class ModificationCollector
                : public clang::RecursiveASTVisitor<ModificationCollector>
            {
            public:
                std::vector<const clang::Expr*> modifications;
                std::vector<const clang::Expr*> addressed;

                bool VisitBinaryOperator(clang::BinaryOperator* op)
                {
                    if (op->isAssignmentOp())
                    {
                        modifications.push_back(op);
                    }

                    return true;
                }

                bool VisitUnaryOperator(clang::UnaryOperator* op)
                {
                    if (op->isIncrementDecrementOp())
                    {
                        modifications.push_back(op);
                    }
                    else if (op->getOpcode() == clang::UO_AddrOf)
                    {
                        addressed.push_back(op->getSubExpr());
                    }

                    return true;
                }
            };

            // Every comparable lvalue an expression names, read or not.
            class ObjectCollector : public clang::RecursiveASTVisitor<ObjectCollector>
            {
            public:
                std::vector<const clang::Expr*> objects;

                bool VisitExpr(clang::Expr* expr)
                {
                    const bool lvalue_shape = llvm::isa<clang::DeclRefExpr>(expr) ||
                                              llvm::isa<clang::MemberExpr>(expr) ||
                                              llvm::isa<clang::ArraySubscriptExpr>(expr) ||
                                              llvm::isa<clang::UnaryOperator>(expr);

                    if (lvalue_shape && is_comparable_object(expr))
                    {
                        objects.push_back(expr);
                    }

                    return true;
                }
            };

            // The expressions that decide whether a loop is left, other than its own
            // condition: the condition of every if and switch that a break leaving
            // this loop, or a return, sits under. The definition before chapter 14
            // counts them -- its own example is a do loop whose counter decides only a
            // break -- so a counter tested there is a counter all the same.
            class ExitDecisionCollector
                : public clang::RecursiveASTVisitor<ExitDecisionCollector>
            {
            public:
                std::vector<const clang::Expr*> decisions;

                bool TraverseIfStmt(clang::IfStmt* statement)
                {
                    guards.push_back(statement->getCond());
                    static_cast<void>(TraverseStmt(statement->getThen()));
                    static_cast<void>(TraverseStmt(statement->getElse()));
                    guards.pop_back();

                    return true;
                }

                bool TraverseSwitchStmt(clang::SwitchStmt* statement)
                {
                    guards.push_back(statement->getCond());
                    ++breakable_depth;
                    static_cast<void>(TraverseStmt(statement->getBody()));
                    --breakable_depth;
                    guards.pop_back();

                    return true;
                }

                // A nested loop takes the breaks inside it, and its condition decides
                // whether IT goes round again, not whether this one is left.
                bool TraverseWhileStmt(clang::WhileStmt* statement)
                {
                    return nested(statement->getBody());
                }

                bool TraverseDoStmt(clang::DoStmt* statement)
                {
                    return nested(statement->getBody());
                }

                bool TraverseForStmt(clang::ForStmt* statement)
                {
                    return nested(statement->getBody());
                }

                bool TraverseCXXForRangeStmt(clang::CXXForRangeStmt* statement)
                {
                    return nested(statement->getBody());
                }

                // A return inside a lambda leaves the lambda.
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool VisitBreakStmt(clang::BreakStmt*)
                {
                    if (breakable_depth == 0U)
                    {
                        decisions.insert(decisions.end(), guards.begin(), guards.end());
                    }

                    return true;
                }

                bool VisitReturnStmt(clang::ReturnStmt*)
                {
                    decisions.insert(decisions.end(), guards.begin(), guards.end());

                    return true;
                }

            private:
                std::vector<const clang::Expr*> guards;
                uint32_t                        breakable_depth = 0U;

                bool nested(clang::Stmt* body)
                {
                    ++breakable_depth;
                    static_cast<void>(TraverseStmt(body));
                    --breakable_depth;

                    return true;
                }
            };

            // What can make a statement of a loop's body be passed over on an iteration
            // that goes round: a continue that belongs to this loop, which skips every
            // statement after it, and a place a jump can land -- a label, or a case or
            // default label of a switch outside the statement -- which a goto or a switch
            // written before it can reach without running the statements in between. A
            // continue inside a nested loop belongs to that loop; a label inside it is
            // still somewhere a jump can land.
            class JumpPointFinder : public clang::RecursiveASTVisitor<JumpPointFinder>
            {
            public:
                bool continues = false;
                bool landing   = false;

                bool TraverseWhileStmt(clang::WhileStmt* statement)
                {
                    ++loop_depth;
                    static_cast<void>(
                        clang::RecursiveASTVisitor<JumpPointFinder>::TraverseWhileStmt(
                            statement));
                    --loop_depth;

                    return true;
                }

                bool TraverseDoStmt(clang::DoStmt* statement)
                {
                    ++loop_depth;
                    static_cast<void>(
                        clang::RecursiveASTVisitor<JumpPointFinder>::TraverseDoStmt(statement));
                    --loop_depth;

                    return true;
                }

                bool TraverseForStmt(clang::ForStmt* statement)
                {
                    ++loop_depth;
                    static_cast<void>(
                        clang::RecursiveASTVisitor<JumpPointFinder>::TraverseForStmt(
                            statement));
                    --loop_depth;

                    return true;
                }

                bool TraverseCXXForRangeStmt(clang::CXXForRangeStmt* statement)
                {
                    ++loop_depth;
                    static_cast<void>(
                        clang::RecursiveASTVisitor<JumpPointFinder>::TraverseCXXForRangeStmt(
                            statement));
                    --loop_depth;

                    return true;
                }

                bool TraverseSwitchStmt(clang::SwitchStmt* statement)
                {
                    ++switch_depth;
                    static_cast<void>(
                        clang::RecursiveASTVisitor<JumpPointFinder>::TraverseSwitchStmt(
                            statement));
                    --switch_depth;

                    return true;
                }

                // A body of its own, run when it is called.
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseBlockExpr(clang::BlockExpr*)
                {
                    return true;
                }

                bool VisitContinueStmt(clang::ContinueStmt*)
                {
                    if (loop_depth == 0U)
                    {
                        continues = true;
                    }

                    return true;
                }

                bool VisitLabelStmt(clang::LabelStmt*)
                {
                    landing = true;

                    return true;
                }

                bool VisitSwitchCase(clang::SwitchCase*)
                {
                    if (switch_depth == 0U)
                    {
                        landing = true;
                    }

                    return true;
                }

            private:
                uint32_t loop_depth   = 0U;
                uint32_t switch_depth = 0U;
            };

            // What one statement holds of the two.
            struct JumpPoints
            {
                bool continues = false;
                bool landing   = false;
            };

            JumpPoints jump_points_of(const clang::Stmt* statement)
            {
                JumpPointFinder finder;
                JumpPoints      points;

                finder.TraverseStmt(const_cast<clang::Stmt*>(statement));
                points.continues = finder.continues;
                points.landing   = finder.landing;

                return points;
            }

            // Whether the use a pointer or an array is put to leaves what it points at
            // as it was: the base an lvalue path steps through -- the object a member is
            // selected from, the array an element is taken from, the pointer a
            // dereference follows -- or a test of it. Passing it to a call, assigning
            // it, returning it or taking anything else of it lets something write
            // through it unseen.
            bool leaves_pointee_alone(const clang::Stmt* parent, const clang::Expr* node)
            {
                if (llvm::isa_and_nonnull<clang::IfStmt>(parent) ||
                    llvm::isa_and_nonnull<clang::WhileStmt>(parent) ||
                    llvm::isa_and_nonnull<clang::DoStmt>(parent) ||
                    llvm::isa_and_nonnull<clang::ForStmt>(parent))
                {
                    return true; // tested as a condition
                }

                if (const auto* choice =
                        llvm::dyn_cast_or_null<clang::ConditionalOperator>(parent))
                {
                    return choice->getCond()->IgnoreParenImpCasts() == node;
                }

                if (const auto* member = llvm::dyn_cast_or_null<clang::MemberExpr>(parent))
                {
                    return member->getBase()->IgnoreParenImpCasts() == node;
                }

                if (const auto* element =
                        llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(parent))
                {
                    return element->getBase()->IgnoreParenImpCasts() == node;
                }

                if (const auto* unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent))
                {
                    return (unary->getOpcode() == clang::UO_Deref) ||
                           (unary->getOpcode() == clang::UO_LNot);
                }

                if (const auto* binary = llvm::dyn_cast_or_null<clang::BinaryOperator>(parent))
                {
                    return binary->isComparisonOp() || binary->isLogicalOp();
                }

                return false;
            }

            // The node an expression is used by, past the parentheses and the
            // conversions the language inserts; null where it has none.
            const clang::Stmt* user_of(const clang::Expr* expr, clang::ASTContext& context)
            {
                clang::DynTypedNode     current = clang::DynTypedNode::create(*expr);
                clang::DynTypedNodeList parents = context.getParents(current);
                const clang::Stmt*      parent  = nullptr;

                while (!parents.empty())
                {
                    parent = parents[0].get<clang::Stmt>();
                    if ((parent == nullptr) || (!llvm::isa<clang::ParenExpr>(parent) &&
                                                !llvm::isa<clang::ImplicitCastExpr>(parent)))
                    {
                        return parent;
                    }

                    current = parents[0];
                    parents = context.getParents(current);
                }

                return nullptr;
            }

            // The objects a counter's identity rests on, besides the counter itself:
            // every lvalue a path to it steps through -- 'g', 'g->a' and 'g->a.b' for
            // 'g->a.b[ i ]' -- and every object an index on the way reads, 'i' here,
            // with what that rests on in turn.
            void identity_dependencies(const clang::Expr*               lvalue,
                                       std::vector<const clang::Expr*>& out)
            {
                const clang::Expr* current =
                    (lvalue == nullptr) ? nullptr : lvalue->IgnoreParenImpCasts();
                const clang::Expr* next  = nullptr;
                const clang::Expr* index = nullptr;

                while (current != nullptr)
                {
                    next = nullptr;
                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        next = member->getBase();
                    }
                    else if (const auto* element =
                                 llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        index = element->getIdx()->IgnoreParenImpCasts();
                        if (is_comparable_object(index))
                        {
                            out.push_back(index);
                            identity_dependencies(index, out);
                        }
                        next = element->getBase();
                    }
                    else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(current))
                    {
                        next = (unary->getOpcode() == clang::UO_Deref) ? unary->getSubExpr()
                                                                       : nullptr;
                    }

                    current = (next == nullptr) ? nullptr : next->IgnoreParenImpCasts();
                    if (current != nullptr)
                    {
                        out.push_back(current);
                    }
                }
            }

            // The object a modifying expression -- an assignment, an increment or a
            // decrement -- writes, or null for anything else.
            const clang::Expr* modified_object(const clang::Expr* modification)
            {
                const clang::Expr* written =
                    (modification == nullptr) ? nullptr : modification->IgnoreParenImpCasts();

                if (const auto* unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(written))
                {
                    return unary->isIncrementDecrementOp() ? unary->getSubExpr() : nullptr;
                }

                const auto* binary = llvm::dyn_cast_or_null<clang::BinaryOperator>(written);

                return ((binary != nullptr) && binary->isAssignmentOp()) ? binary->getLHS()
                                                                         : nullptr;
            }

            // The modifications an expression statement or a for statement's third
            // clause makes at its top level, a comma expression read operand by operand.
            void top_level_steps(const clang::Expr* expr, std::vector<const clang::Expr*>& out)
            {
                if (expr == nullptr)
                {
                    return;
                }

                const clang::Expr* written = expr->IgnoreParenImpCasts();
                const auto*        comma   = llvm::dyn_cast<clang::BinaryOperator>(written);

                if ((comma != nullptr) && (comma->getOpcode() == clang::BO_Comma))
                {
                    top_level_steps(comma->getLHS(), out);
                    top_level_steps(comma->getRHS(), out);

                    return;
                }

                out.push_back(written);
            }

            // The steps a loop body takes on every iteration that goes round: the
            // modifications at the top level of each statement written directly in the
            // body, kept only where no continue of this loop comes before the statement
            // and nothing a jump can land on comes after it. A step a continue can skip,
            // or a goto can jump over, is taken on some iterations and not others, and a
            // loop counter changes on each one. A break or a return before it leaves the
            // loop and skips nothing an iteration owes.
            void unconditional_body_steps(const clang::Stmt*               body,
                                          std::vector<const clang::Expr*>& out)
            {
                const auto* block = llvm::dyn_cast_or_null<clang::CompoundStmt>(body);
                if (block == nullptr)
                {
                    top_level_steps(llvm::dyn_cast_or_null<clang::Expr>(body), out);

                    return;
                }

                const std::vector<const clang::Stmt*> statements(block->body_begin(),
                                                                 block->body_end());
                std::vector<bool>                     continue_before(statements.size(), false);
                std::vector<bool>                     landing_after(statements.size(), false);
                JumpPoints                            points;
                bool                                  seen  = false;
                std::size_t                           index = 0U;

                for (index = 0U; index < statements.size(); ++index)
                {
                    continue_before[index] = seen;
                    points                 = jump_points_of(statements[index]);
                    seen                   = seen || points.continues;
                }

                seen = false;
                for (index = statements.size(); index > 0U; --index)
                {
                    landing_after[index - 1U] = seen;
                    points                    = jump_points_of(statements[index - 1U]);
                    seen                      = seen || points.landing;
                }

                for (index = 0U; index < statements.size(); ++index)
                {
                    if (!continue_before[index] && !landing_after[index])
                    {
                        top_level_steps(llvm::dyn_cast<clang::Expr>(statements[index]), out);
                    }
                }
            }

            // Whether something in a loop can change its counter in a way the loop's own
            // steps do not show. Three ways: the counter's address is taken; an object
            // its identity rests on (identity_dependencies) is modified or has its
            // address taken, which changes the counter or turns it into another object
            // -- 's = t', 'p = p->next', 'i++' under 'buf[ i ]', '&s'; or a pointer or an
            // array it is reached through is used as a value -- 'reset_all( arr )',
            // 'reset_gauge( g )', 'q = g' -- after which anything may write through it.
            // Until 2026-10-17 only the first was asked, of the counter's own lvalue,
            // so a member or an element passed on through its structure or its array
            // was reported as a counter nothing else could change.
            bool counter_escapes(const clang::Expr*                     counter,
                                 const ModificationCollector&           changes,
                                 const std::vector<const clang::Expr*>& named,
                                 clang::ASTContext&                     context)
            {
                std::vector<const clang::Expr*> dependencies;
                identity_dependencies(counter, dependencies);

                const auto rests_on = [&dependencies, &context](const clang::Expr* expr)
                {
                    return std::any_of(dependencies.begin(), dependencies.end(),
                                       [expr, &context](const clang::Expr* dependency)
                                       { return same_lvalue(expr, dependency, context); });
                };

                for (const clang::Expr* operand : changes.addressed)
                {
                    if (same_lvalue(operand, counter, context) || rests_on(operand))
                    {
                        return true;
                    }
                }

                for (const clang::Expr* change : changes.modifications)
                {
                    if (rests_on(modified_object(change)))
                    {
                        return true;
                    }
                }

                for (const clang::Expr* use : named)
                {
                    if ((use->getType()->isPointerType() || use->getType()->isArrayType()) &&
                        rests_on(use) && !leaves_pointee_alone(user_of(use, context), use))
                    {
                        return true;
                    }
                }

                return false;
            }

            // The objects a loop counter is part of, reached from it without passing
            // through a pointer: 'it' for 'it.pos', 's.a' and 's' for 's.a[ 2 ]', and 'a'
            // for 'a[ 0 ]' where a is an array. Setting one of them sets the counter, and
            // defining the outermost with an initializer defines it. A step through a
            // pointer -- '->', '*', or an element of a pointer -- ends the walk: the
            // pointer chooses which object the counter is, and does not hold it.
            void enclosing_objects(const clang::Expr*               counter,
                                   std::vector<const clang::Expr*>& out)
            {
                const clang::Expr* current = counter->IgnoreParenImpCasts();
                const clang::Expr* base    = nullptr;

                for (;;)
                {
                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        if (member->isArrow())
                        {
                            return;
                        }

                        base = member->getBase()->IgnoreParenImpCasts();
                    }
                    else if (const auto* element =
                                 llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        base = element->getBase()->IgnoreParenImpCasts();
                        if (!base->getType()->isArrayType())
                        {
                            return; // an element of a pointer
                        }
                    }
                    else
                    {
                        return;
                    }

                    out.push_back(base);
                    current = base;
                }
            }

            // Whether an lvalue is reached through a pointer anywhere on its path: a
            // member selected with '->', a dereference, or an element of a pointer --
            // which an array parameter is.
            bool reached_through_pointer(const clang::Expr* lvalue)
            {
                const clang::Expr* current = lvalue->IgnoreParenImpCasts();

                for (;;)
                {
                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        if (member->isArrow())
                        {
                            return true;
                        }

                        current = member->getBase()->IgnoreParenImpCasts();
                    }
                    else if (const auto* element =
                                 llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        current = element->getBase()->IgnoreParenImpCasts();
                        if (!current->getType()->isArrayType())
                        {
                            return true;
                        }
                    }
                    else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(current))
                    {
                        return unary->getOpcode() == clang::UO_Deref;
                    }
                    else
                    {
                        return false;
                    }
                }
            }

            // The variable an lvalue's path starts from, whatever it steps through on
            // the way -- 'f' for 'f->rpos', 'h' for '*h' -- or null where it starts from
            // anything else.
            const clang::VarDecl* root_variable(const clang::Expr* lvalue)
            {
                const clang::Expr* current =
                    (lvalue == nullptr) ? nullptr : lvalue->IgnoreParenImpCasts();

                while (current != nullptr)
                {
                    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(current))
                    {
                        return llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        current = member->getBase()->IgnoreParenImpCasts();
                    }
                    else if (const auto* element =
                                 llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        current = element->getBase()->IgnoreParenImpCasts();
                    }
                    else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(current))
                    {
                        current = (unary->getOpcode() == clang::UO_Deref)
                                      ? unary->getSubExpr()->IgnoreParenImpCasts()
                                      : nullptr;
                    }
                    else
                    {
                        current = nullptr;
                    }
                }

                return nullptr;
            }

            // Whether a store of one type through a pointer may write an object of
            // another, as C's rules for accessing an object's stored value allow: the same
            // type, the signed or unsigned type of the same width -- an enumeration
            // counted as the integer it is -- a character type, which may write any
            // object, and an aggregate, which may hold it. A store of a 'size_t' cannot
            // set a 'char *', and is not taken to.
            bool may_store_into(clang::QualType stored, clang::QualType object,
                                const clang::ASTContext& context)
            {
                const clang::QualType written = stored.getCanonicalType().getUnqualifiedType();
                const clang::QualType target  = object.getCanonicalType().getUnqualifiedType();

                if (!written->isScalarType() || !target->isScalarType() ||
                    written->isAnyCharacterType() || target->isAnyCharacterType() ||
                    (written == target))
                {
                    return true;
                }

                if (written->isIntegralOrEnumerationType() &&
                    target->isIntegralOrEnumerationType())
                {
                    return type_width(written, context) == type_width(target, context);
                }

                return written->isPointerType() && target->isPointerType();
            }

            // Whether a subtree holds a call: a function it calls may set any object it
            // can reach.
            class CallFinder : public clang::RecursiveASTVisitor<CallFinder>
            {
            public:
                bool found = false;

                bool VisitCallExpr(clang::CallExpr*)
                {
                    found = true;

                    return false;
                }
            };

            // Whether a function lets one of its own variables be reached by something
            // other than its name: the address of the variable, or of anything held in
            // it, is taken -- or, for an array, it is used as a pointer other than to
            // step into it or to test it.
            class AddressEscapeFinder : public clang::RecursiveASTVisitor<AddressEscapeFinder>
            {
            public:
                AddressEscapeFinder(const clang::VarDecl* variable, clang::ASTContext& context)
                    : variable(variable), context(context)
                {
                }

            public:
                bool escapes = false;

                bool VisitUnaryOperator(clang::UnaryOperator* op)
                {
                    if ((op->getOpcode() == clang::UO_AddrOf) && holds(op->getSubExpr()))
                    {
                        escapes = true;
                    }

                    return !escapes;
                }

                bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast)
                {
                    const clang::Expr* decayed = cast->getSubExpr()->IgnoreParens();

                    if ((cast->getCastKind() == clang::CK_ArrayToPointerDecay) &&
                        holds(decayed) &&
                        !leaves_pointee_alone(user_of(decayed, context), decayed))
                    {
                        escapes = true;
                    }

                    return !escapes;
                }

            private:
                const clang::VarDecl* variable;
                clang::ASTContext&    context;

                // Whether an lvalue is the variable or part of it.
                bool holds(const clang::Expr* lvalue) const
                {
                    std::vector<const clang::Expr*> path;
                    const clang::Expr* const        stripped = lvalue->IgnoreParenImpCasts();

                    path.push_back(stripped);
                    enclosing_objects(stripped, path);

                    const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(path.back());

                    return (reference != nullptr) &&
                           (reference->getDecl()->getCanonicalDecl() ==
                            variable->getCanonicalDecl());
                }
            };

            // Whether anything but the counter's own name can reach it: a call the first
            // clause makes, or a store through a pointer there, could then set it unseen.
            // A counter reached through a pointer, or held in an object of static
            // storage, can be reached by anyone; a local only where its function lets
            // its address go.
            bool reachable_unseen(const clang::Expr* counter, clang::ASTContext& context)
            {
                if (reached_through_pointer(counter))
                {
                    return true;
                }

                const clang::VarDecl* const root = root_variable(counter);
                if ((root == nullptr) || root->hasGlobalStorage())
                {
                    return true;
                }

                const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                    root->getParentFunctionOrMethod());
                if ((function == nullptr) || (function->getBody() == nullptr))
                {
                    return true;
                }

                AddressEscapeFinder finder(root, context);
                finder.TraverseStmt(function->getBody());

                return finder.escapes;
            }

            // Whether another object the update clause changes, or whose address it hands
            // on, may be the loop's counter rather than the one facets 4 and 5 found: the
            // condition reads it, or the first clause sets, defines or addresses it. Objects
            // are compared by the variable their path starts from, which can only make more
            // of them contested -- the direction that loses a finding rather than giving a
            // wrong one.
            bool counter_contested(const clang::ForStmt* statement, const clang::Expr* counter,
                                   const ModificationCollector&           stepping,
                                   const std::vector<const clang::Expr*>& tested,
                                   clang::ASTContext&                     context)
            {
                std::vector<const clang::Expr*> others;

                for (const clang::Expr* change : stepping.modifications)
                {
                    if (!same_lvalue(modified_object(change), counter, context))
                    {
                        others.push_back(modified_object(change));
                    }
                }

                for (const clang::Expr* operand : stepping.addressed)
                {
                    if (!same_lvalue(operand, counter, context))
                    {
                        others.push_back(operand);
                    }
                }

                if (others.empty())
                {
                    return false;
                }

                std::set<const clang::VarDecl*> claimed;
                const clang::VarDecl*           root = nullptr;

                for (const clang::Expr* read : tested)
                {
                    root = root_variable(read);
                    if (root != nullptr)
                    {
                        claimed.insert(root->getCanonicalDecl());
                    }
                }

                if (const clang::Stmt* init = statement->getInit())
                {
                    ModificationCollector starting;
                    starting.TraverseStmt(const_cast<clang::Stmt*>(init));

                    for (const clang::Expr* change : starting.modifications)
                    {
                        root = root_variable(modified_object(change));
                        if (root != nullptr)
                        {
                            claimed.insert(root->getCanonicalDecl());
                        }
                    }

                    for (const clang::Expr* operand : starting.addressed)
                    {
                        root = root_variable(operand);
                        if (root != nullptr)
                        {
                            claimed.insert(root->getCanonicalDecl());
                        }
                    }

                    if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(init))
                    {
                        for (const clang::Decl* declared : declaration->decls())
                        {
                            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declared))
                            {
                                claimed.insert(variable->getCanonicalDecl());
                            }
                        }
                    }
                }

                return std::any_of(others.begin(), others.end(),
                                   [&claimed](const clang::Expr* other)
                                   {
                                       const clang::VarDecl* const start = root_variable(other);

                                       return (start == nullptr) ||
                                              (claimed.count(start->getCanonicalDecl()) != 0U);
                                   });
            }
        } // namespace

        // R027 · MISRA C:2025 Rule 14.1 — a loop counter must not have essentially
        // floating type. A floating step the radix cannot represent exactly is rounded
        // each time it is added, so a loop driven by one runs a number of times the code
        // does not state, and may run a different number on another implementation.
        //
        // What a loop counter IS is defined once, before the chapter's rules: an object,
        // an array element or a member, of scalar type, whose value changes in the same
        // direction on every iteration and which is involved in a decision to leave the
        // loop. All three loop statements can have one -- the rule's own non-compliant
        // example is a while loop -- and the change may be made in the body as well as
        // in a for statement's third clause.
        //
        // Until 2026-10-16 this looked only at a for statement's third clause and called
        // any floating object it changed the counter. That missed the while loop MISRA
        // gives, a do loop and a counter stepped in the body, and it reported
        // 'for ( i = 0u; i < 10u; i++, g += 0.1f )', whose g decides nothing.
        //
        // The definition is applied in its decidable core. The change has to be one of
        // the forms whose direction is fixed (step_of), made unconditionally -- in the
        // third clause, or as a statement of the body itself that no continue before it
        // and no label after it lets an iteration pass over, not under an if -- and
        // every other change the loop makes to the object has to go the same way, with
        // nothing in the loop able to change it unseen: its address, and the objects
        // and pointers it is reached through, stay inside (counter_escapes). A
        // floating value the loop recomputes some other way
        // -- a remainder carried through digit extraction, a recurrence -- is not shown
        // to be monotonic and is not reported: those are the shapes a looser reading
        // would have reported on Lua's string library and musl's printf. The decision
        // to leave the loop is its controlling expression, or the condition of an if or
        // switch a break or a return sits under.
        void RuleVisitor::check_loop_counter(const clang::Expr*    condition,
                                             const clang::Expr*    increment,
                                             const clang::Stmt*    body,
                                             clang::SourceLocation location, const char* kind)
        {
            if (analysing_cpp())
            {
                return; // a C rule; MISRA C++ asks for an integer counter in Rule 9.5.1
            }

            // A loop a system header's macro spells is the library's code, however the
            // expansion reads at the line that wrote the macro's name.
            if (is_in_system_macro(location))
            {
                return;
            }

            std::vector<const clang::Expr*> candidates;

            top_level_steps(increment, candidates);
            unconditional_body_steps(body, candidates);

            ModificationCollector changes;
            changes.TraverseStmt(const_cast<clang::Expr*>(condition));
            changes.TraverseStmt(const_cast<clang::Expr*>(increment));
            changes.TraverseStmt(const_cast<clang::Stmt*>(body));

            ObjectCollector named;
            named.TraverseStmt(const_cast<clang::Expr*>(condition));
            named.TraverseStmt(const_cast<clang::Expr*>(increment));
            named.TraverseStmt(const_cast<clang::Stmt*>(body));

            ExitDecisionCollector exits;
            exits.TraverseStmt(const_cast<clang::Stmt*>(body));
            if (condition != nullptr)
            {
                exits.decisions.push_back(condition);
            }

            ObjectCollector deciding;
            for (const clang::Expr* decision : exits.decisions)
            {
                deciding.TraverseStmt(const_cast<clang::Expr*>(decision));
            }

            CounterStep step;
            bool        monotonic = false;
            bool        decides   = false;

            for (const clang::Expr* candidate : candidates)
            {
                step = step_of(candidate, context);

                if ((step.object == nullptr) || (step.direction == 0) ||
                    !step.object->getType()->isRealFloatingType() ||
                    !is_comparable_object(step.object))
                {
                    continue;
                }

                monotonic =
                    std::all_of(changes.modifications.begin(), changes.modifications.end(),
                                [this, &step](const clang::Expr* change)
                                {
                                    const CounterStep other = step_of(change, context);

                                    return !same_lvalue(other.object, step.object, context) ||
                                           (other.direction == step.direction);
                                });
                decides = std::any_of(deciding.objects.begin(), deciding.objects.end(),
                                      [this, &step](const clang::Expr* read)
                                      { return same_lvalue(read, step.object, context); });

                if (monotonic && decides &&
                    !counter_escapes(step.object, changes, named.objects, context))
                {
                    reporter.report(
                        "R027", location,
                        float_counter_message(kind, object_spelling(step.object, context)));

                    return;
                }
            }
        }

        // R028 · MISRA C:2025 Rule 14.2 — a for loop must be well-formed. The rule
        // constrains all three clauses around a single loop counter. This detector
        // enforces the clause discipline in the parts that can be read off the loop,
        // checking these facets in order and reporting the first one a loop breaks (so
        // a malformed loop raises one finding, not several at the same line):
        //
        //   1. the counter is modified inside the loop body as well;
        //   2. the second or the third clause is empty, and the loop is not for (;; ),
        //      the one form the rule's exception names;
        //   3. the second clause has a persistent side effect -- it modifies an object
        //      or reads a volatile one, which the glossary counts the same way; a call
        //      is passed over, as Rules 13.1 and 13.5 pass it over;
        //   4. the update clause modifies an object the condition never tests;
        //   5. there is more than one loop counter;
        //   6. the first clause neither sets nor defines the loop counter, and is not
        //      empty.
        //
        // The counter is an object, an array element or a member, as the definition
        // before the chapter says -- its own example is 'p->count' -- and it is compared
        // by how it is written (object_identity.hpp). Until 2026-10-16 only a variable
        // could be one, so a member stepped in the body was never seen; facets 2 and 3
        // were added the same day.
        //
        // Facet 6 is the first clause, which an early version built and dropped: its collector
        // saw only the outermost target of an assignment, so 'for ( t = i = 0; ...' read as
        // setting t alone. The user put it back on 2026-10-17, and it reads every
        // modification the clause makes -- a chain, each operand of a comma, the
        // declarations of a declaration of several objects -- so the clause is the
        // counter's when ANY of them sets or defines it; that it sets another object as
        // well is not asked, the user's decision naming the chain compliant. It comes
        // last because it is about THE counter, which only exists once facets 4 and 5
        // have found exactly one; a loop with none or two has already been reported for
        // that. It is not asked where the update clause also changes an object the
        // condition tests or the first clause sets, which may be the real counter
        // (counter_contested); and a clause that may set the counter unseen -- through an
        // object it is part of, a call, a store through a pointer -- is taken to set it
        // (first_clause_effect). The cache-the-bound idiom once passed over, 'for
        // ( end = f(); i < end; i++ )', is reported: its first clause sets the bound and
        // not the counter, which is the very shape the decision names.
        //
        // One facet is deliberately left out: whether the tested bound is
        // loop-invariant, which needs whole-loop data-flow.
        // A constant controlling expression (no object tested at all) is R029's
        // territory, so facets 4 to 6 stand down there.
        //
        // A for statement a system header's macro spells is the library's code, though
        // it is expanded on the line that names the macro: BSD's <sys/queue.h> writes
        // its safe traversals with an assignment in the second clause, and nothing the
        // project can change would make them well-formed.
        void RuleVisitor::check_for_wellformed(clang::ForStmt* statement)
        {
            clang::Stmt* body = statement->getBody();
            if ((body == nullptr) || is_in_system_macro(statement->getForLoc()))
            {
                return;
            }

            // What the update clause modifies, read operand by operand of a comma: the
            // target of each assignment, increment and decrement, kept where it is an
            // object the comparison can identify.
            std::vector<const clang::Expr*> steps;
            std::vector<const clang::Expr*> updated;
            const clang::Expr*              target = nullptr;

            top_level_steps(statement->getInc(), steps);
            for (const clang::Expr* step : steps)
            {
                target = modified_object(step);
                if ((target == nullptr) || !is_comparable_object(target))
                {
                    continue;
                }

                if (std::none_of(updated.begin(), updated.end(),
                                 [this, target](const clang::Expr* seen)
                                 { return same_lvalue(seen, target, context); }))
                {
                    updated.push_back(target);
                }
            }

            // Facet 1 — the strongest signal: the counter is also driven from the
            // body, so the loop is really a while loop in disguise.
            ModificationCollector body_changes;
            body_changes.TraverseStmt(body);
            for (const clang::Expr* change : body_changes.modifications)
            {
                target = modified_object(change);
                if ((target != nullptr) &&
                    std::any_of(updated.begin(), updated.end(),
                                [this, target](const clang::Expr* counter)
                                { return same_lvalue(counter, target, context); }))
                {
                    reporter.report("R028", statement->getForLoc(), for_counter_body_message());

                    return;
                }
            }

            const clang::Expr* condition = statement->getCond();

            // Facet 2 — a clause left out. Every clause may be empty together, for an
            // infinite loop; a first clause may be empty on its own.
            const bool no_condition = (condition == nullptr);
            const bool no_update    = (statement->getInc() == nullptr);
            const bool all_empty =
                no_condition && no_update && (statement->getInit() == nullptr);
            if ((no_condition || no_update) && !all_empty)
            {
                reporter.report("R028", statement->getForLoc(),
                                for_missing_clause_message(no_condition, no_update));
                return;
            }

            if (condition == nullptr)
            {
                return;
            }

            // Facet 3 — the test does something that lasts.
            if (first_persistent_side_effect(condition, false) != nullptr)
            {
                reporter.report("R028", statement->getForLoc(), for_condition_effect_message());

                return;
            }

            if (updated.empty())
            {
                return; // the update clause writes no recognisable object — not our shape
            }

            ObjectCollector tested;
            tested.TraverseStmt(const_cast<clang::Expr*>(condition));
            if (tested.objects.empty())
            {
                return; // constant controlling expression — left to R029 (14.3)
            }

            // Facet 4 — the update clause writes an object the condition never tests,
            // so that object is not a loop counter (an unrelated side effect, or the
            // loop has no counter at all).
            for (const clang::Expr* counter : updated)
            {
                if (std::none_of(tested.objects.begin(), tested.objects.end(),
                                 [this, counter](const clang::Expr* read)
                                 { return same_lvalue(read, counter, context); }))
                {
                    reporter.report("R028", statement->getForLoc(),
                                    for_update_noncounter_message());
                    return;
                }
            }

            // Facet 5 — every updated object is tested, so each is a counter; a
            // well-formed for loop has exactly one.
            if (updated.size() > 1U)
            {
                reporter.report("R028", statement->getForLoc(),
                                for_multiple_counters_message());
                return;
            }

            // Facet 6 — the one counter there is, and where it starts. The facets above
            // read the update clause's top-level steps, so 'hw = hw << 8 | *++h' counts
            // hw alone; where the clause also moves another object, or hands on its
            // address, and the condition tests that object or the first clause sets it,
            // that object may be the loop's real counter -- musl's strstr sets h in its
            // first clause and tests it -- and the loop goes unreported here rather than
            // misdescribed. One the loop does neither with, as the stream position a
            // 'c = shgetc( f )' moves, leaves the counter settled.
            ModificationCollector stepping;
            stepping.TraverseStmt(statement->getInc());

            const clang::Expr* const counter = updated.front();
            if (!counter_contested(statement, counter, stepping, tested.objects, context))
            {
                const FirstClause effect = first_clause_effect(statement->getInit(), counter);
                if (effect != FirstClause::SetsCounter)
                {
                    reporter.report(
                        "R028", statement->getForLoc(),
                        for_first_clause_message(effect == FirstClause::DefinesWithoutValue));
                }
            }
        }

        // What a for statement's first clause does to the loop's counter. The rule
        // permits an empty clause, one that sets the counter, and a declaration that
        // defines it with an initializer.
        //
        // The counter is set by a store to it or to an object it is part of -- 'it = f()'
        // and 'struct iter it = f()' set 'it.pos' -- and every store the clause makes is
        // read, whatever encloses it: 't = i = 0' sets i as well as t, 'i = 0, p = base'
        // sets i. And it may be set unseen, which is taken as setting it, since only that
        // can lose a finding: by a call handed its address or the address of an object
        // it is part of ('init( &i )', 'memset( &it, ... )'); and by any call, or any
        // store through a pointer of a type that may write it (may_store_into), where
        // something other than its name can reach it -- a counter reached through a
        // pointer ('buf_rewind( b )' for 'b->pos', and '*a = 0' beside 'a[ 0 ]', which
        // is the same object spelled two ways), held in an object of static storage, or
        // a local whose address its function lets go.
        // A declaration of the counter, or of what it is part of, with no initializer
        // defines it and gives it no value, which is reported in words of its own.
        RuleVisitor::FirstClause
        RuleVisitor::first_clause_effect(const clang::Stmt* init,
                                         const clang::Expr* counter) const
        {
            if (init == nullptr)
            {
                return FirstClause::SetsCounter;
            }

            std::vector<const clang::Expr*> holders(1U, counter->IgnoreParenImpCasts());
            enclosing_objects(counter, holders);

            const auto holds_counter = [this, &holders](const clang::Expr* lvalue)
            {
                return std::any_of(holders.begin(), holders.end(),
                                   [this, lvalue](const clang::Expr* holder)
                                   { return same_lvalue(lvalue, holder, context); });
            };

            bool defined_without_value = false;

            if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(init))
            {
                const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(holders.back());
                const clang::VarDecl* variable = nullptr;

                for (const clang::Decl* declared : declaration->decls())
                {
                    variable = llvm::dyn_cast<clang::VarDecl>(declared);
                    if ((variable != nullptr) && (named != nullptr) &&
                        (named->getDecl()->getCanonicalDecl() == variable->getCanonicalDecl()))
                    {
                        if (variable->hasInit())
                        {
                            return FirstClause::SetsCounter;
                        }

                        defined_without_value = true;
                    }
                }
            }

            ModificationCollector changes;
            changes.TraverseStmt(const_cast<clang::Stmt*>(init));

            bool stores_through_pointer = false;

            for (const clang::Expr* change : changes.modifications)
            {
                if (holds_counter(modified_object(change)))
                {
                    return FirstClause::SetsCounter;
                }

                stores_through_pointer = stores_through_pointer ||
                                         (reached_through_pointer(modified_object(change)) &&
                                          may_store_into(modified_object(change)->getType(),
                                                         counter->getType(), context));
            }

            if (std::any_of(changes.addressed.begin(), changes.addressed.end(), holds_counter))
            {
                return FirstClause::SetsCounter;
            }

            CallFinder calls;
            calls.TraverseStmt(const_cast<clang::Stmt*>(init));

            if ((calls.found || stores_through_pointer) && reachable_unseen(counter, context))
            {
                return FirstClause::SetsCounter;
            }

            return defined_without_value ? FirstClause::DefinesWithoutValue
                                         : FirstClause::LeavesCounter;
        }

        namespace
        {
            // Every value below is carried as a 128-bit signed integer, because no C
            // integer type needs more and several need more than 64 bits *signed*: the
            // maximum of a 64-bit unsigned type does not fit in an int64_t, so comparing
            // ranges in the obvious width answers wrongly at exactly the boundary this
            // rule is about.
            constexpr uint32_t kWide = 128U;

            llvm::APSInt to_wide(const llvm::APSInt& value)
            {
                llvm::APSInt wide(value.extend(kWide));
                wide.setIsSigned(true);

                return wide;
            }

            // The representable range of an integer type, as mathematical integers.
            // An enumeration is deliberately excluded: what an enumerated type may hold
            // is a question chapter 10 answers with the essential type model, and a
            // range read off the compiler's chosen underlying type would be wider than
            // the Standard permits anyone to rely on.
            bool int_range(clang::QualType type, const clang::ASTContext& context,
                           llvm::APSInt& low, llvm::APSInt& high)
            {
                if (type.isNull() || !type->isIntegerType() || type->isBooleanType() ||
                    type->isEnumeralType())
                {
                    return false;
                }

                const uint64_t bits = type_width(type, context);

                if ((bits == 0U) || (bits > 64U))
                {
                    return false;
                }

                const bool     is_signed = type->isSignedIntegerType();
                const uint32_t width     = static_cast<uint32_t>(bits);

                const llvm::APSInt min(is_signed ? llvm::APInt::getSignedMinValue(width)
                                                 : llvm::APInt::getMinValue(width),
                                       !is_signed);
                const llvm::APSInt max(is_signed ? llvm::APInt::getSignedMaxValue(width)
                                                 : llvm::APInt::getMaxValue(width),
                                       !is_signed);

                low  = to_wide(min);
                high = to_wide(max);

                return true;
            }

            // The values a Boolean can hold, as the integers a comparison promotes it to:
            // false and true are 0 and 1, and no other value is representable. Only the
            // single-comparison test below asks it -- '( a > b) == 2' and 'flag < 2' --
            // which is the comparison's own type deciding the answer; the walk over two
            // comparisons of one object leaves a Boolean alone.
            bool boolean_range(clang::QualType type, llvm::APSInt& low, llvm::APSInt& high)
            {
                if (type.isNull() || !type->isBooleanType())
                {
                    return false;
                }

                low  = to_wide(llvm::APSInt::get(0));
                high = to_wide(llvm::APSInt::get(1));

                return true;
            }

            // Does the range [low, high] decide this comparison against the constant,
            // whichever way it comes out? Written as the six operators rather than
            // derived from one of them, because the boundary differs for each and a
            // clever reduction is where an off-by-one in a compliance verdict would live.
            bool decided(clang::BinaryOperatorKind op, const llvm::APSInt& low,
                         const llvm::APSInt& high, const llvm::APSInt& constant)
            {
                switch (op)
                {
                case clang::BO_LT:
                    return (high < constant) || (low >= constant);

                case clang::BO_LE:
                    return (high <= constant) || (low > constant);

                case clang::BO_GT:
                    return (low > constant) || (high <= constant);

                case clang::BO_GE:
                    return (low >= constant) || (high < constant);

                // Equality is decided one way only. A range can prove the value is
                // never the constant; proving it always equal would need a range
                // holding a single value, which no C type has.
                case clang::BO_EQ:
                case clang::BO_NE:
                    return (constant < low) || (constant > high);

                default:
                    return false;
                }
            }

            // The mirror image of a comparison, for the case where the constant is
            // written first: '0u > x' asks what 'x < 0u' asks.
            clang::BinaryOperatorKind mirrored(clang::BinaryOperatorKind op)
            {
                switch (op)
                {
                case clang::BO_LT:
                    return clang::BO_GT;

                case clang::BO_LE:
                    return clang::BO_GE;

                case clang::BO_GT:
                    return clang::BO_LT;

                case clang::BO_GE:
                    return clang::BO_LE;

                default:
                    return op;
                }
            }
        } // namespace

        // True when a comparison's outcome is fixed by the RANGE of its operand's type,
        // whatever value that operand holds. 'u16 < 0u' is always false and 'i8 < 130'
        // is always true, and neither is reachable by constant folding -- which is why
        // check_invariant_condition, whose whole method is to ask Clang to fold, sees
        // neither. MISRA gives both as non-compliant examples of this rule.
        //
        // The guard that makes this sound is the conversion check. A comparison applies
        // the usual arithmetic conversions before comparing, and a signed operand
        // converted to an unsigned common type does not keep a contiguous range:
        // int8_t's [-128, 127] becomes {0..127} together with the top 128 values of
        // unsigned int, which no interval describes. So an operand's range is used only
        // where the type the comparison actually works in represents the whole of it.
        bool RuleVisitor::comparison_fixed_by_range(const clang::Expr* condition)
        {
            const auto* comparison =
                llvm::dyn_cast<clang::BinaryOperator>(condition->IgnoreParenImpCasts());

            if ((comparison == nullptr) || !comparison->isComparisonOp())
            {
                return false;
            }

            // A comparison spelled inside a system header's macro is not the project's
            // code, however the expansion reads at the site that wrote it.
            if (context.getSourceManager().isInSystemMacro(comparison->getOperatorLoc()))
            {
                return false;
            }

            const clang::Expr* sides[2] = { comparison->getLHS(), comparison->getRHS() };

            clang::Expr::EvalResult         folded;
            const clang::BinaryOperatorKind op = comparison->getOpcode();

            for (uint32_t side = 0U; side < 2U; ++side)
            {
                const clang::Expr* constant_side = sides[side];
                const clang::Expr* value_side    = sides[1U - side];

                if (!const_int(constant_side, folded, context) || !folded.Val.isInt())
                {
                    continue;
                }

                const llvm::APSInt constant = to_wide(folded.Val.getInt());

                // Both sides constant: ordinary folding has already answered, and
                // answering again here would report one condition twice.
                if (const_int(value_side, folded, context))
                {
                    return false;
                }

                llvm::APSInt low;
                llvm::APSInt high;
                llvm::APSInt converted_low;
                llvm::APSInt converted_high;

                // The range the value really has, before the implicit conversions -- a
                // Boolean's two values among them, since 2026-10-17 -- and the range of
                // the type the comparison is performed in, after them.
                if ((!int_range(value_side->IgnoreParenImpCasts()->getType(), context, low,
                                high) &&
                     !boolean_range(value_side->IgnoreParenImpCasts()->getType(), low, high)) ||
                    !int_range(value_side->getType(), context, converted_low, converted_high))
                {
                    continue;
                }

                if ((converted_low > low) || (converted_high < high))
                {
                    continue; // the conversion does not keep the range contiguous
                }

                if (decided((side == 0U) ? mirrored(op) : op, low, high, constant))
                {
                    return true;
                }
            }

            return false;
        }

        namespace
        {
            // A set of mathematical integers, as sorted, disjoint, inclusive intervals of
            // 128-bit signed values -- the carrier comparison_fixed_by_range already uses.
            using Interval = std::pair<llvm::APSInt, llvm::APSInt>;
            using ValueSet = std::vector<Interval>;

            ValueSet normalized(ValueSet set)
            {
                const llvm::APSInt one = to_wide(llvm::APSInt::get(1));
                ValueSet           merged;

                std::sort(set.begin(), set.end(), [](const Interval& a, const Interval& b)
                          { return a.first < b.first; });
                for (const Interval& part : set)
                {
                    if (!merged.empty() && (part.first <= merged.back().second + one))
                    {
                        if (part.second > merged.back().second)
                        {
                            merged.back().second = part.second;
                        }
                        continue;
                    }

                    merged.push_back(part);
                }

                return merged;
            }

            ValueSet intersected(const ValueSet& left, const ValueSet& right)
            {
                ValueSet            both;
                const llvm::APSInt* low  = nullptr;
                const llvm::APSInt* high = nullptr;

                for (const Interval& a : left)
                {
                    for (const Interval& b : right)
                    {
                        low  = (a.first > b.first) ? &a.first : &b.first;
                        high = (a.second < b.second) ? &a.second : &b.second;
                        if (*low <= *high)
                        {
                            both.emplace_back(*low, *high);
                        }
                    }
                }

                return normalized(both);
            }

            ValueSet united(const ValueSet& left, const ValueSet& right)
            {
                ValueSet either(left);

                either.insert(either.end(), right.begin(), right.end());

                return normalized(either);
            }

            // The values in [low, high] for which 'value op constant' holds.
            ValueSet satisfying(clang::BinaryOperatorKind op, const llvm::APSInt& constant,
                                const llvm::APSInt& low, const llvm::APSInt& high)
            {
                const llvm::APSInt one = to_wide(llvm::APSInt::get(1));
                ValueSet           set;

                switch (op)
                {
                case clang::BO_LT:
                    set.emplace_back(low, constant - one);
                    break;

                case clang::BO_LE:
                    set.emplace_back(low, constant);
                    break;

                case clang::BO_GT:
                    set.emplace_back(constant + one, high);
                    break;

                case clang::BO_GE:
                    set.emplace_back(constant, high);
                    break;

                case clang::BO_EQ:
                    set.emplace_back(constant, constant);
                    break;

                case clang::BO_NE:
                    set.emplace_back(low, constant - one);
                    set.emplace_back(constant + one, high);
                    break;

                default:
                    break;
                }

                // Clamped to what the object can hold.
                const ValueSet whole{ Interval(low, high) };
                ValueSet       inside;
                for (const Interval& part : set)
                {
                    if (part.first <= part.second)
                    {
                        inside.push_back(part);
                    }
                }

                return intersected(inside, whole);
            }

            /*
             *   What the walk over a condition has found so far: the one object every
             *   comparison is about, and the range of values that object can hold.
             */
            struct IntervalWalk
            {
                const clang::Expr* object = nullptr;
                llvm::APSInt       low;
                llvm::APSInt       high;
                uint32_t           comparisons = 0U;
            };
        } // namespace

        // Whether a condition built from && and || over comparisons of ONE object with
        // constants has an answer its comparisons fix between them, whatever the object
        // holds. '( s8a < 10) && ( s8a > 20 )' is always false and '( s8a < 10) || (
        // s8a > 5 )' always true; MISRA C:2025 Rule 14.3 gives both as non-compliant,
        // and so does MISRA C++ Rule 0.0.2. Neither folds, and neither is a single
        // comparison the operand's type settles, so the two existing tests passed them.
        //
        // Every part of it is held to what makes the reading exact, and anything else
        // leaves the condition alone: an integer object (an enumeration or a Boolean is
        // not read this way, and a floating one has NaN, for which '( d < 1.0) || ( d >
        // 0.5 )' is false), not volatile and not atomic, which could change between the
        // two reads; a comparison performed in a type that holds every value the object
        // can -- '( x < 10) && ( x > 20u )' compares a signed x in unsigned arithmetic,
        // and is true for x = -1; no side effect anywhere in the condition; and the same
        // object, compared as written (object_identity.hpp), in every comparison.
        bool RuleVisitor::comparisons_fix_value(const clang::Expr* condition, bool& value,
                                                std::string& object)
        {
            const auto* top =
                llvm::dyn_cast_or_null<clang::BinaryOperator>(condition->IgnoreParenImpCasts());
            if ((top == nullptr) || !top->isLogicalOp() || condition->HasSideEffects(context) ||
                context.getSourceManager().isInSystemMacro(top->getOperatorLoc()))
            {
                return false;
            }

            IntervalWalk walk;
            ValueSet     values;
            ValueSet     right;

            // An explicit stack of the subexpressions still to combine: each entry is
            // the node and whether its operands have been pushed yet.
            std::vector<std::pair<const clang::Expr*, bool>> pending;
            std::vector<ValueSet>                            results;
            clang::Expr::EvalResult                          folded;
            const clang::BinaryOperator*                     binary        = nullptr;
            const clang::Expr*                               constant_side = nullptr;
            const clang::Expr*                               value_side    = nullptr;
            const clang::Expr*                               read          = nullptr;
            bool                                             expanded      = false;
            bool                                             mirror        = false;
            llvm::APSInt                                     constant;
            llvm::APSInt                                     low;
            llvm::APSInt                                     high;
            llvm::APSInt                                     converted_low;
            llvm::APSInt                                     converted_high;

            pending.emplace_back(condition, false);
            while (!pending.empty())
            {
                binary = llvm::dyn_cast<clang::BinaryOperator>(
                    pending.back().first->IgnoreParenImpCasts());
                expanded = pending.back().second;
                pending.pop_back();

                if (binary == nullptr)
                {
                    return false;
                }

                if (binary->isLogicalOp())
                {
                    if (!expanded)
                    {
                        pending.emplace_back(binary, true);
                        pending.emplace_back(binary->getRHS(), false);
                        pending.emplace_back(binary->getLHS(), false);
                        continue;
                    }

                    right = results.back();
                    results.pop_back();
                    results.back() = (binary->getOpcode() == clang::BO_LAnd)
                                         ? intersected(results.back(), right)
                                         : united(results.back(), right);
                    continue;
                }

                if (!binary->isComparisonOp())
                {
                    return false;
                }

                // One side a constant, as the comparison converts it; the other the object.
                mirror = false;
                if (const_int(binary->getRHS(), folded, context) && folded.Val.isInt() &&
                    !const_int(binary->getLHS(), folded, context))
                {
                    constant_side = binary->getRHS();
                    value_side    = binary->getLHS();
                }
                else if (const_int(binary->getLHS(), folded, context) && folded.Val.isInt() &&
                         !const_int(binary->getRHS(), folded, context))
                {
                    constant_side = binary->getLHS();
                    value_side    = binary->getRHS();
                    mirror        = true;
                }
                else
                {
                    return false;
                }

                static_cast<void>(const_int(constant_side, folded, context));
                constant = to_wide(folded.Val.getInt());
                read     = value_side->IgnoreParenImpCasts();

                if (!is_comparable_object(read) || read->getType().isVolatileQualified() ||
                    read->getType()->isAtomicType() ||
                    !int_range(read->getType(), context, low, high) ||
                    !int_range(value_side->getType(), context, converted_low, converted_high) ||
                    (converted_low > low) || (converted_high < high))
                {
                    return false;
                }

                if (walk.object == nullptr)
                {
                    walk.object = read;
                    walk.low    = low;
                    walk.high   = high;
                }
                else if (!same_lvalue(walk.object, read, context))
                {
                    return false;
                }

                ++walk.comparisons;
                results.push_back(
                    satisfying(mirror ? mirrored(binary->getOpcode()) : binary->getOpcode(),
                               constant, walk.low, walk.high));
            }

            if ((results.size() != 1U) || (walk.comparisons < 2U))
            {
                return false;
            }

            values = results.back();
            if (values.empty())
            {
                value = false;
            }
            else if ((values.size() == 1U) && (values[0].first == walk.low) &&
                     (values[0].second == walk.high))
            {
                value = true;
            }
            else
            {
                return false;
            }

            object = object_spelling(walk.object, context);

            return true;
        }

        // Whether a comparison has one object on both sides, which fixes its answer
        // whatever the object holds: 'x == x', 'x <= x' and 'x >= x' are always true,
        // 'x != x', 'x < x' and 'x > x' always false. The object is compared as written
        // (object_identity.hpp), free of side effects, of an integer, enumeration,
        // Boolean or pointer type -- a floating one is unequal to itself when it holds a
        // NaN, which is what 'd != d' is written to ask -- and neither volatile nor
        // atomic, whose two reads may differ. One spelled inside a system header's macro
        // is the library's.
        bool RuleVisitor::compares_object_with_itself(const clang::Expr* condition, bool& value)
        {
            const auto* comparison =
                llvm::dyn_cast_or_null<clang::BinaryOperator>(condition->IgnoreParenImpCasts());

            if ((comparison == nullptr) || !comparison->isComparisonOp() ||
                comparison->HasSideEffects(context) ||
                context.getSourceManager().isInSystemMacro(comparison->getOperatorLoc()))
            {
                return false;
            }

            const clang::Expr*    left  = comparison->getLHS()->IgnoreParenImpCasts();
            const clang::Expr*    right = comparison->getRHS()->IgnoreParenImpCasts();
            const clang::QualType type  = left->getType();

            if (type.isNull() || type->isDependentType() || type.isVolatileQualified() ||
                type->isAtomicType() ||
                (!type->isIntegralOrEnumerationType() && !type->isPointerType()) ||
                !is_comparable_object(left) || !same_lvalue(left, right, context))
            {
                return false;
            }

            const clang::BinaryOperatorKind op = comparison->getOpcode();

            value = (op == clang::BO_EQ) || (op == clang::BO_LE) || (op == clang::BO_GE);

            return true;
        }

        // The Boolean constants MISRA C:2025 Rule 14.3's exceptions name: 'true' and
        // 'false', or the integer literals 1 and 0 the rule lets stand in for them.
        //
        // Appendix D.6.4 says how a project without <stdbool.h> writes a Boolean
        // constant, and two of its ways are accepted as the same constant: an explicit
        // cast of such a literal to an essentially Boolean type -- '( ( bool_t) 1 )'
        // with bool_t the configured Boolean, which is also what Rule 10.3 asks such a
        // project's TRUE to be -- and an enumeration constant of the enumeration that
        // defines the configured Boolean (D.6.2), with the value 1 or 0. Both are asked
        // of the essential type model rather than decided here, so this and Rule 14.4
        // cannot disagree about what a Boolean is.
        //
        // A cast to any other type is not one of the literals: '( int32_t) 1', '(
        // float32_t) 1' and '( uint8_t) 0' were all accepted until 2026-10-17, when
        // the cast was passed over whatever its type. Nothing computed is either
        // constant.
        bool RuleVisitor::is_exception_literal(const clang::Expr* condition, bool truth) const
        {
            const clang::Expr* written = condition->IgnoreParenImpCasts();

            if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(written))
            {
                if (essential_category_of_type(cast->getTypeAsWritten()) !=
                    EssentialCategory::Boolean)
                {
                    return false;
                }

                written = cast->getSubExpr()->IgnoreParenImpCasts();
            }

            if (const auto* literal = llvm::dyn_cast<clang::CXXBoolLiteralExpr>(written))
            {
                return literal->getValue() == truth;
            }

            if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(written))
            {
                const auto* constant =
                    llvm::dyn_cast<clang::EnumConstantDecl>(reference->getDecl());

                return (constant != nullptr) && is_essentially_boolean(reference) &&
                       (constant->getInitVal() == (truth ? 1 : 0));
            }

            const auto* literal = llvm::dyn_cast<clang::IntegerLiteral>(written);

            return (literal != nullptr) && (literal->getValue() == (truth ? 1U : 0U));
        }

        // R029 · MISRA C:2025 Rule 14.3 and R301 · MISRA C++:2023 Rule 0.0.2 — a
        // controlling expression must not be invariant (its value fixed at compile
        // time).
        //
        // The C++ rule states the same requirement over a wider set of expressions: a
        // switch condition, the first operand of ?:, and the left operand of && and ||
        // are all controlling expressions to it. Only the last is C++'s alone, and it
        // lives in check_cpp_invariant_operands; C asks the switch condition in
        // check_switch_invariant and the first operand of ?: in
        // check_conditional_invariant, and the four statements below are the twin.
        //
        // A statement a system header's macro spells is the library's code, however the
        // expansion reads at the line that names the macro: the Windows SDK's FD_SET
        // ends 'do { ... } while ( 0, 0 )', which C:2025's exceptions do not cover, and
        // nothing the project can change would make it compliant. The test is the
        // statement's keyword, so a condition the project writes in a loop of its own
        // is asked whatever macros it names.
        //
        // **The exceptions differ between the two, and since 2026-10-16 each language is
        // given its own.** MISRA C:2025 permits exactly four forms -- 'for (;; )',
        // 'while ( true )', 'do ... while ( true )' and 'do ... while ( false )', with 1
        // and 0 allowed for true and false -- and its own example marks 'do ... while (
        // 0u == 1u )' non-compliant. This took the C:2012 reading until then: any loop
        // whose condition folded to true, and any do ... while that folded to false.
        // MISRA C++ Rule 0.0.2 permits a while whose condition is a constant expression
        // that is true, and a do ... while ( false) a macro expands to; this keeps the
        // C++ reading as it was, its narrowing being the C++ rule's own question.
        void RuleVisitor::check_invariant_condition(const clang::Expr*    condition,
                                                    clang::SourceLocation location,
                                                    Controlling           statement)
        {
            if ((condition == nullptr) || is_in_system_macro(location))
            {
                return; // for(;;) has no controlling expression to be invariant
            }

            if (in_template_instantiation())
            {
                // A condition that is constant only because a type was substituted into
                // it was not written as an invariant one — 'sizeof( T) > 100' is a real
                // question of the pattern and a fixed answer of every instantiation.
                // Reporting it would report the instantiation rather than the code.
                return;
            }

            bool value = false;
            if (!const_bool(condition, value, context))
            {
                // Folding failed, which leaves the shapes it cannot reach: a comparison
                // whose answer the operand's TYPE settles, whatever value it holds, and
                // comparisons of one object whose answer they settle between them.
                // Nothing here can be one of the permitted forms -- each of those folds
                // -- so the exceptions below do not apply and are not repeated.
                std::string object;
                if (comparison_fixed_by_range(condition))
                {
                    reporter.report(twin("R029", "R301"), location, range_invariant_message());
                }
                else if (comparisons_fix_value(condition, value, object))
                {
                    reporter.report(twin("R029", "R301"), location,
                                    interval_invariant_message(object, value));
                }
                else if (compares_object_with_itself(condition, value))
                {
                    reporter.report(twin("R029", "R301"), location,
                                    self_comparison_message(value));
                }

                return;
            }

            const bool is_loop = (statement == Controlling::For) ||
                                 (statement == Controlling::While) ||
                                 (statement == Controlling::Do);

            if (analysing_cpp())
            {
                if (is_loop && value)
                {
                    return; // while(1) / for(;1;) / do..while(1): deliberate infinite loop
                }
                if ((statement == Controlling::Do) && !value)
                {
                    return; // do { ... } while(0): the macro idiom
                }
            }
            else
            {
                if (((statement == Controlling::While) || (statement == Controlling::Do)) &&
                    value && is_exception_literal(condition, true))
                {
                    return; // Exception 1: while ( true ), do ... while ( true)
                }
                if ((statement == Controlling::Do) && !value &&
                    is_exception_literal(condition, false))
                {
                    return; // Exception 2: do ... while ( false)
                }
            }

            reporter.report(twin("R029", "R301"), location, invariant_message());
        }

        // R029 · MISRA C:2025 Rule 14.3 -- the controlling expression of a switch. The
        // rule's amplification names the switch statement among the five whose
        // controlling expressions it covers, and this project had read the C rule as
        // naming four (until 2026-10-16) because no MISRA C example shows one. A switch
        // on a value fixed at compile time selects one clause for good and leaves the
        // others dead. No exception names a switch. The C++ rule reaches it through
        // check_cpp_invariant_operands. A switch a system header's macro spells is the
        // library's, as for the loops above.
        void RuleVisitor::check_switch_invariant(const clang::SwitchStmt* statement)
        {
            if (analysing_cpp() || in_template_instantiation() ||
                is_in_system_macro(statement->getSwitchLoc()))
            {
                return;
            }

            clang::Expr::EvalResult folded;
            if (const_int(statement->getCond(), folded, context))
            {
                reporter.report("R029", statement->getSwitchLoc(), invariant_message());
            }
        }

        // R301 · MISRA C++:2023 Rule 0.0.2 — the three controlling expressions MISRA C
        // does not have a rule about, because C++ names them and C does not: the first
        // operand of a conditional operator, and the left operand of && and ||.
        //
        // The reasoning is the same in all three places. Each of them decides which of
        // two things happens next, and one whose value is fixed at compile time means
        // one of those two things never happens — so either there is dead code or the
        // condition is not the one that was meant.
        //
        // This is also where Rule 0.0.1 stops: that rule declares both operands of a
        // reachable && or || reachable *precisely so that* this rule is the one that
        // speaks about a constant left operand, and the two do not report the same
        // construct twice. See rules_reachability.cpp.
        // R029 · MISRA C Rule 14.3 and R301 · MISRA C++ 0.0.2 over the FIRST OPERAND OF
        // '?:', which is a controlling expression in both languages.
        //
        // This project read it as a C++ addition until 2026-09-17, and MISRA's own example
        // file for Rule 14.3 says otherwise: it marks `s8a = ( u16a < 0u) ? 0: 1;`
        // non-compliant in a C file, with the reason written beside it. The same reading
        // is what Rule 10.1's table states outright for the same operand, and what Rule
        // 11.11 means by a controlling expression.
        //
        // The left operand of && and || stays C++-only, because the C++ rule names it and
        // no MISRA C text does. The switch condition stayed with it until 2026-10-17, when
        // the evidence turned out to be the amplification itself, which names the switch
        // statement (check_switch_invariant). **Evidence per operand, not one sweep**: the
        // three were changed together once in draft and that is how a reading turns into
        // a guess.
        void RuleVisitor::check_conditional_invariant(const clang::Expr*    controlling,
                                                      clang::SourceLocation location)
        {
            // A '?:' a system header's macro spells is the library's, as a statement is
            // (check_invariant_condition): glibc's assert is 'static_cast<bool>( expr) ?
            // void( 0) : __assert_fail( ...)', so 'assert( false)' would otherwise be
            // reported for the operator the library chose. The test is the '?' token.
            if ((controlling == nullptr) || in_template_instantiation() ||
                is_in_system_macro(location))
            {
                return;
            }

            bool value = false;

            if (const_bool(controlling, value, context))
            {
                reporter.report(twin("R029", "R301"), location, invariant_message());

                return;
            }

            // The shape folding cannot reach: a comparison the operand's TYPE settles.
            // MISRA's own non-compliant example for this rule is exactly one.
            if (comparison_fixed_by_range(controlling))
            {
                reporter.report(twin("R029", "R301"), location, range_invariant_message());

                return;
            }

            // And two comparisons of one object that settle the answer between them, or
            // one comparison of an object with itself.
            std::string object;
            if (comparisons_fix_value(controlling, value, object))
            {
                reporter.report(twin("R029", "R301"), location,
                                interval_invariant_message(object, value));
            }
            else if (compares_object_with_itself(controlling, value))
            {
                reporter.report(twin("R029", "R301"), location, self_comparison_message(value));
            }
        }

        //
        // The three tests a statement's condition is given reach these operands too, since
        // 2026-10-17: a comparison the operand's type settles, comparisons of one object
        // that settle it between them -- MISRA C++'s own '( ( s8a < 10) && ( s8a > 20)) ||
        // ( s8b == 5 )', whose left operand is always false -- and an object compared with
        // itself. Until then only a value the compiler folds was asked here.
        void RuleVisitor::check_cpp_invariant_operands(const clang::Expr*    controlling,
                                                       clang::SourceLocation location)
        {
            // An operator a system header's macro spells is the library's, as the '?:' of
            // check_conditional_invariant is.
            if (!analysing_cpp() || (controlling == nullptr) || in_template_instantiation() ||
                is_in_system_macro(location))
            {
                return;
            }

            bool        value = false;
            std::string object;

            if (const_bool(controlling, value, context))
            {
                reporter.report("R301", location, invariant_message());
            }
            else if (comparison_fixed_by_range(controlling))
            {
                reporter.report("R301", location, range_invariant_message());
            }
            else if (comparisons_fix_value(controlling, value, object))
            {
                reporter.report("R301", location, interval_invariant_message(object, value));
            }
            else if (compares_object_with_itself(controlling, value))
            {
                reporter.report("R301", location, self_comparison_message(value));
            }
        }

        // R030 · MISRA C:2025 Rule 14.4 — the controlling expression of an if,
        // while, do or for statement must be essentially Boolean, not a bare
        // integer or pointer used as a truth value.
        //
        // Not asked of a statement a system header's macro spells, for the reason
        // check_invariant_condition gives: every 'do { ... } while ( 0 )' a system
        // header writes was reported at each line that used it until 2026-10-17.
        void RuleVisitor::check_boolean_condition(const clang::Expr*    condition,
                                                  clang::SourceLocation location)
        {
            if ((condition == nullptr) || is_in_system_macro(location))
            {
                return; // for(;;) has no controlling expression
            }
            if (!is_essentially_boolean(condition))
            {
                reporter.report("R030", location, boolean_condition_message());
            }
        }

        std::string RuleVisitor::interval_invariant_message(const std::string& object,
                                                            bool               value)
        {
            if (value)
            {
                return "These comparisons of '" + object +
                       "' with constants cover every value it can hold, so the condition is "
                       "always true and decides nothing. Check whether one of the operators "
                       "or one of the constants is the one that was meant.";
            }

            return "These comparisons of '" + object +
                   "' with constants cannot all hold for any value it can hold, so the "
                   "condition is always false and what it guards never runs. Check whether "
                   "one of the operators or one of the constants is the one that was meant.";
        }

        std::string RuleVisitor::self_comparison_message(bool value)
        {
            return std::string("Both sides of this comparison are the same object, so it is "
                               "always ") +
                   (value ? "true" : "false") +
                   " whatever the object holds and decides nothing. Check whether one side "
                   "was meant to name another object.";
        }

        std::string RuleVisitor::range_invariant_message()
        {
            return "This comparison has the same answer every time it is evaluated: the "
                   "range of the type on one side cannot reach the constant on the "
                   "other, so the test decides nothing. Either the comparison is left "
                   "over from an earlier version of the code, or the operand was meant "
                   "to have a wider type.";
        }

        std::string RuleVisitor::for_counter_body_message()
        {
            return "This for loop is not well-formed: its loop counter is modified "
                   "inside the loop body as well as by the update clause; a loop whose "
                   "counter changes elsewhere is clearer written as a while loop.";
        }

        std::string RuleVisitor::for_update_noncounter_message()
        {
            return "This for loop is not well-formed: its update clause changes an "
                   "object the loop condition never tests, so that object is not a loop "
                   "counter; keep the update clause to the counter and advance the rest "
                   "inside the body.";
        }

        std::string RuleVisitor::for_first_clause_message(bool defined)
        {
            if (defined)
            {
                return "This for loop is not well-formed: its first clause defines the loop "
                       "counter, or the object that holds it, without an initializer, so the "
                       "loop starts from no value it was given. Give the counter its "
                       "starting value in the declaration.";
            }

            return "This for loop is not well-formed: its first clause neither sets nor "
                   "defines the loop counter, so the value the loop starts from is decided "
                   "somewhere else. Give the counter its starting value there, or leave "
                   "the first clause empty where it is set before the loop.";
        }

        std::string RuleVisitor::for_multiple_counters_message()
        {
            return "This for loop is not well-formed: it advances more than one loop "
                   "counter; drive the loop with a single counter so its bounds are "
                   "clear.";
        }

        std::string RuleVisitor::for_missing_clause_message(bool second, bool third)
        {
            const char* which = (second && third) ? "second and third clauses are"
                                : second          ? "second clause is"
                                                  : "third clause is";

            return std::string("This for loop is not well-formed: its ") + which +
                   " empty. Only for ( ; ; ) may leave its clauses out; a loop with a "
                   "counter tests it in the second clause and advances it in the third, "
                   "and a loop that does neither is clearer written as a while loop.";
        }

        std::string RuleVisitor::for_condition_effect_message()
        {
            return "This for loop is not well-formed: its second clause does something "
                   "that outlasts the test -- it modifies an object, or reads a volatile "
                   "one. The second clause should only decide whether the loop goes on; "
                   "advance the counter in the third clause and do the rest in the body.";
        }

        std::string RuleVisitor::float_counter_message(const char*        kind,
                                                       const std::string& name)
        {
            return "'" + name + "' is this " + kind +
                   " loop's counter -- it moves the same way on every iteration and "
                   "decides when the loop ends -- and it has floating-point type. Rounding "
                   "error builds up with each step, so the number of iterations is not the "
                   "one the code states and can differ between implementations: count with "
                   "an integer and compute the floating value from it.";
        }

        std::string RuleVisitor::invariant_message()
        {
            return "This controlling expression is invariant — its value is fixed at "
                   "compile time, so the branch or loop is dead code or a mistaken "
                   "condition.";
        }

        std::string RuleVisitor::boolean_condition_message()
        {
            return "This controlling expression is not essentially Boolean; test it "
                   "explicitly (e.g. '!= 0' or '!= NULL') so it reads as a true/false "
                   "decision.";
        }

        // R384 · MISRA C++:2023 Rule 9.5.1 — a legacy for statement should be simple.
        //
        // The rationale is about what review costs rather than about defects. How many
        // times a legacy for loop runs is decided by an expression the author wrote, so
        // establishing that it runs the intended number of times means reading that
        // expression and everything that can affect it. A range-for or an algorithm
        // needs no such argument, because the count is not user-provided. So the rule
        // asks that where a legacy for is used, it be of the one shape whose iteration
        // count can be read off it.
        //
        // Six clauses, and each one closes a way the count could stop being obvious:
        //
        //   1. the init-statement declares and initializes one integer loop-counter;
        //   2. the condition compares that counter to a bound with a relational operator;
        //   3. the counter changes only by increment or decrement, only in the for
        //      statement's own expression;
        //   4. the bound and the counter have the same type — or the bound is a constant
        //      that the counter's type can hold, which is what makes 'i < arr.size()'
        //      acceptable where 'i < some_uint64' is not;
        //   5. the bound and the step are constants, or variables the loop does not
        //      change; and
        //   6. none of the three is bound to a non-const reference or has its address
        //      taken into a pointer that could write through it — the standard's own
        //      non-compliant example is a counter passed to 'foo( int32_t & )'.
        //
        // A range-for is not a legacy for and is outside the rule; it has its own node,
        // so nothing here has to say so.
        //
        // Reported once per loop. A loop that breaks several clauses is one loop to
        // rewrite, and the message names the clause that was found first.
        void RuleVisitor::check_simple_for_loop(const clang::ForStmt* loop)
        {
            if (!analysing_cpp() || in_template_instantiation())
            {
                return;
            }

            // Clause 1 — one integer counter, declared and initialized here.
            const auto* init = llvm::dyn_cast_or_null<clang::DeclStmt>(loop->getInit());
            if ((init == nullptr) || !init->isSingleDecl())
            {
                report_unsimple_loop(loop, "its init-statement does not declare exactly one "
                                           "loop-counter");
                return;
            }

            const auto* counter = llvm::dyn_cast<clang::VarDecl>(init->getSingleDecl());
            if ((counter == nullptr) || !counter->getType()->isIntegerType() ||
                (counter->getInit() == nullptr))
            {
                report_unsimple_loop(loop, "its loop-counter is not an integer object "
                                           "initialized where it is declared");
                return;
            }

            // Clause 2 — a relational comparison of the counter with a bound.
            const clang::Expr* bound = relational_bound(loop->getCond(), counter);
            if (bound == nullptr)
            {
                report_unsimple_loop(loop, "its condition is not a relational comparison of "
                                           "the loop-counter with a bound");
                return;
            }

            // Clause 3 — the counter changes by increment or decrement, here and only
            // here.
            const clang::Expr* step = nullptr;
            if (!counter_step(loop->getInc(), counter, step))
            {
                report_unsimple_loop(loop, "its loop-counter is not modified by a plain "
                                           "increment or decrement in the for statement");
                return;
            }

            // Clause 4 — the bound must fit the counter.
            if (!bound_fits_counter(bound, counter))
            {
                report_unsimple_loop(loop, "its loop-bound has a different type from the "
                                           "loop-counter and is not a constant the counter's "
                                           "type can hold");
                return;
            }

            // Clauses 5 and 6 — nothing the loop does may change the counter, the bound
            // or the step behind the condition's back.
            std::set<const clang::VarDecl*> guarded;

            guarded.insert(counter);
            note_named_variable(bound, guarded);
            note_named_variable(step, guarded);

            MutationFinder finder;

            finder.targets = &guarded;
            finder.TraverseStmt(const_cast<clang::Stmt*>(loop->getBody()));
            finder.TraverseStmt(const_cast<clang::Expr*>(loop->getCond()));

            if (finder.escaped)
            {
                report_unsimple_loop(loop, "the loop can change its own counter, bound or "
                                           "step from inside — through an assignment, a "
                                           "non-const reference, or an address taken into a "
                                           "pointer that can write");
            }
        }

        // The bound a condition compares the counter against, or nullptr where the
        // condition is not a relational comparison naming the counter.
        const clang::Expr* RuleVisitor::relational_bound(const clang::Expr*    condition,
                                                         const clang::VarDecl* counter)
        {
            const auto* comparison = llvm::dyn_cast_or_null<clang::BinaryOperator>(
                (condition == nullptr) ? nullptr : condition->IgnoreParenImpCasts());
            if ((comparison == nullptr) || !comparison->isRelationalOp())
            {
                return nullptr;
            }

            if (names_variable(comparison->getLHS(), counter))
            {
                return comparison->getRHS();
            }

            return names_variable(comparison->getRHS(), counter) ? comparison->getLHS()
                                                                 : nullptr;
        }

        // Whether the increment expression changes the counter by an increment or a
        // decrement, and nothing else. The step, where one is written, is handed back.
        bool RuleVisitor::counter_step(const clang::Expr*    increment,
                                       const clang::VarDecl* counter, const clang::Expr*& step)
        {
            step = nullptr;

            if (increment == nullptr)
            {
                return false;
            }

            const clang::Expr* written = increment->IgnoreParenImpCasts();

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(written))
            {
                return unary->isIncrementDecrementOp() &&
                       names_variable(unary->getSubExpr(), counter);
            }

            // 'i += n' and 'i -= n' are an increment and a decrement by a loop-step,
            // which the amplification names explicitly.
            if (const auto* compound = llvm::dyn_cast<clang::CompoundAssignOperator>(written))
            {
                if (((compound->getOpcode() == clang::BO_AddAssign) ||
                     (compound->getOpcode() == clang::BO_SubAssign)) &&
                    names_variable(compound->getLHS(), counter))
                {
                    step = compound->getRHS();

                    return true;
                }
            }

            return false;
        }

        // Clause 4: the same type, or a constant the counter's type can hold.
        bool RuleVisitor::bound_fits_counter(const clang::Expr*    bound,
                                             const clang::VarDecl* counter) const
        {
            const clang::QualType counter_type = counter->getType();

            if (context.hasSameUnqualifiedType(bound->IgnoreParenImpCasts()->getType(),
                                               counter_type))
            {
                return true;
            }

            const std::optional<llvm::APSInt> folded =
                const_value(bound->IgnoreParenImpCasts(), context);
            if (!folded.has_value())
            {
                return false;
            }

            const llvm::APSInt value = folded.value();

            // Does the counter's type have room for it? The value is known, so this is a
            // question about range rather than about the declared width alone.
            const uint32_t width          = context.getIntWidth(counter_type);
            const bool     signed_counter = counter_type->isSignedIntegerType();

            return (value.isNonNegative() || signed_counter) &&
                   (value.getSignificantBits() <= (signed_counter ? width : (width + 1U)));
        }

        bool RuleVisitor::names_variable(const clang::Expr*    expr,
                                         const clang::VarDecl* variable)
        {
            if (expr == nullptr)
            {
                return false;
            }

            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(expr->IgnoreParenImpCasts());

            return (named != nullptr) && (named->getDecl() == variable);
        }

        void RuleVisitor::note_named_variable(const clang::Expr*               expr,
                                              std::set<const clang::VarDecl*>& out)
        {
            if (expr == nullptr)
            {
                return;
            }

            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(expr->IgnoreParenImpCasts());
            if (named == nullptr)
            {
                return;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(named->getDecl());
            if (variable != nullptr)
            {
                out.insert(variable);
            }
        }

        void RuleVisitor::report_unsimple_loop(const clang::ForStmt* loop, const char* because)
        {
            reporter.report(
                "R384", loop->getForLoc(),
                std::string("This legacy for statement is not simple: ") + because +
                    ". How many times such a loop runs is decided by expressions the "
                    "author wrote, so establishing that it runs the intended number of "
                    "times means reading all of them — a range-for or a library algorithm "
                    "needs no such argument.");
        }
    } // namespace detail
} // namespace envy_ast
