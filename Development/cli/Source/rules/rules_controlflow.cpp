/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_controlflow.cpp
* Description: Detectors for MISRA C:2025 chapter 15 (Control flow) — the
*              if/for/while/do and goto constructs.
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
        // --- R001 · MISRA C:2025 Rule 15.6 — control-flow bodies must be braced.
        bool RuleVisitor::VisitIfStmt(clang::IfStmt* statement)
        {
            if (!is_compound(statement->getThen()))
            {
                reporter.report(twin("R001", "R381"), statement->getIfLoc(),
                                brace_message("if"));
            }
            if (const clang::Stmt* else_body = statement->getElse())
            {
                // 'else if' is permitted: an else whose body is another if is
                // not a missing block and must not be flagged.
                if (!llvm::isa<clang::CompoundStmt>(else_body) &&
                    !llvm::isa<clang::IfStmt>(else_body))
                {
                    reporter.report(twin("R001", "R381"), statement->getElseLoc(),
                                    brace_message("else"));
                }
            }

            // R007 · MISRA C:2025 Rule 15.7 — an if / else-if chain must end
            // with a plain else. Reported once, at the head of the chain.
            check_else_if_chain(statement);

            // Chapter 14: the condition must not be invariant (R029/R301) and must be
            // essentially Boolean (R030).
            //
            // A constexpr if is outside the rule, and its amplification says so
            // outright: a condition that *must* be a constant expression cannot be
            // criticised for being one. isConstexpr() is false in C, so the guard costs
            // a C unit nothing.
            if (!statement->isConstexpr())
            {
                check_invariant_condition(statement->getCond(), statement->getIfLoc(),
                                          Controlling::If);
            }
            check_boolean_condition(statement->getCond(), statement->getIfLoc());
            check_implicit_null_test(statement->getCond());
            return true;
        }

        bool RuleVisitor::VisitForStmt(clang::ForStmt* statement)
        {
            if (!is_compound(statement->getBody()))
            {
                reporter.report(twin("R001", "R381"), statement->getForLoc(),
                                brace_message("for"));
            }
            check_loop_terminators(statement, statement->getBody(), statement->getForLoc());

            // Chapter 14: R027 (float counter), R028 (well-formed), R029 (invariant),
            // R030 (Boolean).
            check_loop_counter(statement->getCond(), statement->getInc(), statement->getBody(),
                               statement->getForLoc(), "for");
            check_for_wellformed(statement);
            // R384 (C++ 9.5.1) — a legacy for statement should be simple.
            check_simple_for_loop(statement);

            check_invariant_condition(statement->getCond(), statement->getForLoc(),
                                      Controlling::For);
            check_boolean_condition(statement->getCond(), statement->getForLoc());
            check_implicit_null_test(statement->getCond());
            return true;
        }

        bool RuleVisitor::VisitWhileStmt(clang::WhileStmt* statement)
        {
            if (!is_compound(statement->getBody()))
            {
                reporter.report(twin("R001", "R381"), statement->getWhileLoc(),
                                brace_message("while"));
            }
            check_loop_terminators(statement, statement->getBody(), statement->getWhileLoc());

            // Chapter 14: R027 (14.1) -- a while loop can have a counter as surely as a
            // for loop, and the rule's own non-compliant example is one.
            check_loop_counter(statement->getCond(), nullptr, statement->getBody(),
                               statement->getWhileLoc(), "while");

            check_invariant_condition(statement->getCond(), statement->getWhileLoc(),
                                      Controlling::While);
            check_boolean_condition(statement->getCond(), statement->getWhileLoc());
            check_implicit_null_test(statement->getCond());
            return true;
        }

        bool RuleVisitor::VisitDoStmt(clang::DoStmt* statement)
        {
            if (!is_compound(statement->getBody()))
            {
                reporter.report(twin("R001", "R381"), statement->getDoLoc(),
                                brace_message("do"));
            }
            check_loop_terminators(statement, statement->getBody(), statement->getDoLoc());

            // Chapter 14: R027 (14.1).
            check_loop_counter(statement->getCond(), nullptr, statement->getBody(),
                               statement->getDoLoc(), "do");

            check_invariant_condition(statement->getCond(), statement->getDoLoc(),
                                      Controlling::Do);
            check_boolean_condition(statement->getCond(), statement->getDoLoc());
            check_implicit_null_test(statement->getCond());
            return true;
        }

        // --- R002 · Rule 15.1 (goto discouraged); R003 · Rule 15.2 (forward only)
        //     and R004 · Rule 15.3 (label scope) further constrain a direct goto.
        bool RuleVisitor::VisitGotoStmt(clang::GotoStmt* statement)
        {
            reporter.report(twin("R002", "R386"), statement->getGotoLoc(), goto_message());
            check_goto_target(statement);
            return true;
        }

        bool RuleVisitor::VisitIndirectGotoStmt(clang::IndirectGotoStmt* statement)
        {
            reporter.report(twin("R002", "R386"), statement->getGotoLoc(), goto_message());
            return true;
        }

        std::string RuleVisitor::goto_message()
        {
            return "Avoid the goto statement; restructure this jump using loops, "
                   "break, continue, or a function call.";
        }

        // R007 · Walk an if / else-if chain from its head. If the chain contains at least
        // one 'else if' and is not closed by a plain 'else', report it once at the head.
        // Nested else-if IfStmts are recorded so that when the traversal later visits
        // them they are not treated as chain heads themselves.
        void RuleVisitor::check_else_if_chain(clang::IfStmt* head)
        {
            if (chain_else_ifs.find(head) != chain_else_ifs.end())
            {
                return;
            }
            const clang::IfStmt* current     = head;
            bool                 has_else_if = false;
            for (;;)
            {
                const clang::Stmt* else_body = current->getElse();
                if (else_body == nullptr)
                {
                    if (has_else_if)
                    {
                        reporter.report(twin("R007", "R382"), head->getIfLoc(),
                                        else_if_message());
                    }
                    return;
                }
                if (const auto* nested = llvm::dyn_cast<clang::IfStmt>(else_body))
                {
                    has_else_if = true;
                    chain_else_ifs.insert(nested);
                    current = nested;
                    continue;
                }
                return; // Plain terminating else: compliant.
            }
        }

        std::string RuleVisitor::else_if_message()
        {
            return "This if / else-if chain has no terminating else; add a final "
                   "else so the remaining case is handled explicitly.";
        }

        // R003 (goto must jump forward) and R004 (goto label must be in the same
        // block as the goto or an enclosing one) for a direct goto.
        void RuleVisitor::check_goto_target(clang::GotoStmt* statement)
        {
            const clang::LabelDecl* label = statement->getLabel();
            if (label == nullptr)
            {
                return;
            }
            const clang::SourceManager& sm        = context.getSourceManager();
            const clang::SourceLocation goto_loc  = sm.getExpansionLoc(statement->getGotoLoc());
            const clang::SourceLocation label_loc = sm.getExpansionLoc(label->getLocation());

            if (sm.isBeforeInTranslationUnit(label_loc, goto_loc))
            {
                reporter.report(twin("R003", "R388"), statement->getGotoLoc(),
                                "This goto jumps backward; a goto must only transfer control "
                                "forward, to a label that appears later in the same function.");
            }

            if (const clang::CompoundStmt* label_block = enclosing_block(label->getStmt()))
            {
                if (!block_contains(label_block, statement))
                {
                    reporter.report(twin("R004", "R387"), statement->getGotoLoc(),
                                    "This goto jumps into a block; the target label must be in "
                                    "the same block as the goto or in an enclosing block.");
                }
                else if (!analysing_cpp() &&
                         crosses_switch_clause(label_block, label, statement))
                {
                    reporter.report(
                        "R004", statement->getGotoLoc(),
                        "This goto jumps from one switch-clause into another. An "
                        "unbraced clause is a block in its own right for this rule, "
                        "so the labels in it can be reached only by a goto written "
                        "inside the same clause.");
                }
            }
        }

        // R004 · MISRA C:2025 Rule 15.3. C:2025 counts an unbraced switch-clause as a
        // block of its own for this rule. The nearest compound statement of a label
        // written directly in a switch body is the body itself, which encloses every
        // goto in the switch -- so without this a jump from one clause into the middle
        // of another passed, though the rule's own example gives exactly that jump as
        // non-compliant.
        //
        // A clause runs from a top-level case or default label (or one an ordinary label
        // is written in front of) to the next one. The label and the goto are each
        // placed by the top-level statement of the body that holds them, however deeply
        // nested; two different clauses is the breach. A goto from outside the switch
        // is the ordinary into-a-block case above and is not reported twice.
        //
        // C only. MISRA C++:2023 Rule 9.6.2 states the requirement without this
        // amplification -- a goto must be enclosed in the statement that directly
        // encloses its label -- and how that reads for a label under a case label is a
        // question of its own.
        bool RuleVisitor::crosses_switch_clause(const clang::CompoundStmt* block,
                                                const clang::LabelDecl*    label,
                                                const clang::GotoStmt*     jump)
        {
            const clang::DynTypedNodeList owners = context.getParents(*block);
            const auto* const             owner =
                owners.empty() ? nullptr : owners[0].get<clang::SwitchStmt>();
            if ((owner == nullptr) || (owner->getBody() != block))
            {
                return false;
            }

            // A label written IN FRONT OF a case or default label belongs to no clause
            // on any reading the rule settles: lexically it follows the clause before
            // it, and what it labels is the clause after it. Which one a goto to it
            // crosses into is left open rather than guessed -- and the placement is
            // itself not well-formed, which Rule 16.1 reports.
            const clang::Stmt* labelled = label->getStmt()->getSubStmt();
            while (const auto* named = llvm::dyn_cast_or_null<clang::LabelStmt>(labelled))
            {
                labelled = named->getSubStmt();
            }
            if (llvm::isa_and_nonnull<clang::SwitchCase>(labelled))
            {
                return false;
            }

            const clang::Stmt* label_element = top_level_element(block, label->getStmt());
            const clang::Stmt* jump_element  = top_level_element(block, jump);
            if ((label_element == nullptr) || (jump_element == nullptr))
            {
                return false;
            }

            uint32_t           clause       = 0U;
            uint32_t           label_clause = 0U;
            uint32_t           jump_clause  = 0U;
            bool               found_label  = false;
            bool               found_jump   = false;
            const clang::Stmt* head         = nullptr;

            for (const clang::Stmt* element : block->body())
            {
                // An element starts a clause when, beneath any ordinary labels written in
                // front of it, it is a case or default label.
                head = element;
                while (const auto* named = llvm::dyn_cast<clang::LabelStmt>(head))
                {
                    head = named->getSubStmt();
                }
                if (llvm::isa<clang::SwitchCase>(head))
                {
                    ++clause;
                }

                if (element == label_element)
                {
                    label_clause = clause;
                    found_label  = true;
                }
                if (element == jump_element)
                {
                    jump_clause = clause;
                    found_jump  = true;
                }
            }

            return found_label && found_jump && (label_clause != jump_clause);
        }

        // The statement directly in a block that holds a node, or null when the node is
        // not inside the block.
        const clang::Stmt* RuleVisitor::top_level_element(const clang::CompoundStmt* block,
                                                          const clang::Stmt*         node)
        {
            clang::DynTypedNode     current = clang::DynTypedNode::create(*node);
            clang::DynTypedNodeList parents = context.getParents(current);

            while (!parents.empty())
            {
                if (parents[0].get<clang::CompoundStmt>() == block)
                {
                    return current.get<clang::Stmt>();
                }

                current = parents[0];
                parents = context.getParents(current);
            }

            return nullptr;
        }

        // R005 · MISRA C:2025 Rule 15.4 — at most one break/goto may leave a loop.
        void RuleVisitor::check_loop_terminators(clang::Stmt* loop, clang::Stmt* body,
                                                 clang::SourceLocation location)
        {
            if (body == nullptr)
            {
                return;
            }
            const clang::SourceManager& sm = context.getSourceManager();

            BoundBreakCounter breaks;
            breaks.TraverseStmt(body);

            EscapingGotoCounter gotos;
            gotos.source_manager = &sm;
            gotos.begin          = sm.getExpansionLoc(loop->getBeginLoc());
            gotos.end            = sm.getExpansionLoc(loop->getEndLoc());
            gotos.TraverseStmt(body);

            if (breaks.count + gotos.count > 1U)
            {
                reporter.report(
                    "R005", location,
                    "This loop is left early by more than one break or goto; use at "
                    "most one so its exit condition stays clear.");
            }
        }
    } // namespace detail
} // namespace envy_ast
