/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_switch.cpp
* Description: Detectors for MISRA C:2025 chapter 16 (Switch statements), and
*              MISRA C++:2023 Rule 9.4.2, which states the same chapter as one
*              rule.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <set>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        bool RuleVisitor::VisitSwitchStmt(clang::SwitchStmt* statement)
        {
            // Chapter 1: R047 (1.1) — the guaranteed number of case labels.
            check_switch_limits(statement);

            // R352 (C++ 7.0.6) — a case label is an assignment to the switch's adjusted
            // type (rules_cpp_assignment.cpp).
            check_case_label_conversions(statement);

            // R396 (C++ 10.2.3) — switching on an unscoped enumeration with no fixed
            // underlying type is permitted only while every case names one of its own
            // enumerators (rules_cpp_types.cpp).
            check_enum_switch(statement);

            // R349 (C++ 7.0.3) — a switch over a character against character-literal
            // cases is the equality exception in other syntax. Marked here rather than
            // tested later, because this node is visited before the conversions are.
            note_character_switch(statement);

            // R001 · Rule 15.6 — the switch body must be a braced block. A switch is a
            // selection-statement, so MISRA C++:2023 Rule 9.3.1 (R381) says the same of
            // it; twin() picks whichever belongs to the unit's language.
            if (!is_compound(statement->getBody()))
            {
                reporter.report(twin("R001", "R381"), statement->getSwitchLoc(),
                                brace_message("switch"));
            }
            check_switch_labels(statement);
            check_switch_fallthrough(statement);
            check_switch_expr(statement);
            check_switch_wellformed(statement);
            check_switch_clause_grammar(statement);
            check_switch_label_placement(statement);
            check_switch_labels_scope(statement);

            // R383's two clauses that MISRA C states nothing about, because C has
            // neither an init-statement in a switch nor the label-group notion.
            check_cpp_switch_structure(statement);

            // R029 (14.3) and R301 (C++ 0.0.2) — a switch condition is a controlling
            // expression to both rules: each amplification names the switch statement.
            check_switch_invariant(statement);
            check_cpp_invariant_operands(statement->getCond(), statement->getSwitchLoc());
            return true;
        }

        // R011 (default present), R012 (default first or last) and R013 (at least
        // two clauses) — derived from a single pass over a switch's labels.
        void RuleVisitor::check_switch_labels(clang::SwitchStmt* statement)
        {
            const clang::SourceManager&        sm           = context.getSourceManager();
            const clang::DefaultStmt*          default_case = nullptr;
            uint32_t                           clauses      = 0U;
            std::vector<clang::SourceLocation> case_locs;

            for (const clang::SwitchCase* sc = statement->getSwitchCaseList(); sc != nullptr;
                 sc                          = sc->getNextSwitchCase())
            {
                // A label whose sub-statement is not itself another case/default
                // heads a distinct clause; stacked labels collapse into one.
                const clang::Stmt* sub = sc->getSubStmt();
                if (sub == nullptr || !llvm::isa<clang::SwitchCase>(sub))
                {
                    ++clauses;
                }
                if (const auto* def = llvm::dyn_cast<clang::DefaultStmt>(sc))
                {
                    default_case = def;
                }
                else
                {
                    case_locs.push_back(sm.getExpansionLoc(sc->getBeginLoc()));
                }
            }

            if (clauses < 2U)
            {
                reporter.report(twin("R013", "R383"), statement->getSwitchLoc(),
                                "This switch has fewer than two clauses; a one- or zero-clause "
                                "switch reads better as an if statement.");
            }

            if (default_case == nullptr)
            {
                if (!every_enumerator_is_listed(statement))
                {
                    reporter.report(
                        twin("R011", "R383"), statement->getSwitchLoc(),
                        "This switch has no default label; add one so values matching no "
                        "case are handled explicitly.");
                }

                return;
            }

            // R012: the default must not sit between case labels.
            const clang::SourceLocation default_loc =
                sm.getExpansionLoc(default_case->getBeginLoc());
            bool before = false;
            bool after  = false;
            for (const clang::SourceLocation& loc : case_locs)
            {
                if (sm.isBeforeInTranslationUnit(loc, default_loc))
                {
                    before = true;
                }
                else
                {
                    after = true;
                }
            }
            if (before && after)
            {
                reporter.report(twin("R012", "R383"), default_case->getDefaultLoc(),
                                "The default label sits between case labels; place it first or "
                                "last in the switch.");
            }
        }

        // C++ Rule 9.4.2's exception to the default-label requirement, and it is a
        // narrow one: the condition must be an **unscoped** enumeration with **no fixed
        // underlying type**, and every enumerator must appear in a case label.
        //
        // Both restrictions carry weight, and the standard is explicit about why. Such
        // an enumeration has a bounded set of values — the range is the smallest that
        // holds its enumerators — so with Rule 10.2.3 observed nothing outside that set
        // can reach the switch, and a default label would be unreachable. Give the
        // enumeration a fixed underlying type and every value of that type becomes
        // valid, so the default is needed again; the standard says so in as many words
        // in the note immediately above the exception.
        //
        // C++-only. MISRA C Rule 16.4 states no exception at all — it requires a default
        // label on every switch — so this must not narrow the C rule.
        bool RuleVisitor::every_enumerator_is_listed(const clang::SwitchStmt* statement) const
        {
            if (!analysing_cpp())
            {
                return false;
            }

            const clang::Expr* condition = statement->getCond();
            if (condition == nullptr)
            {
                return false;
            }

            const auto* enumeration = condition->IgnoreParenImpCasts()
                                          ->getType()
                                          .getCanonicalType()
                                          ->getAs<clang::EnumType>();
            if (enumeration == nullptr)
            {
                return false;
            }

            const clang::EnumDecl* declaration = enumeration->getDecl()->getDefinition();
            if ((declaration == nullptr) || declaration->isScoped() || declaration->isFixed())
            {
                return false;
            }

            std::set<llvm::APSInt> listed;
            llvm::APSInt           value;

            for (const clang::SwitchCase* label = statement->getSwitchCaseList();
                 label != nullptr; label        = label->getNextSwitchCase())
            {
                const auto* single = llvm::dyn_cast<clang::CaseStmt>(label);
                if (single == nullptr)
                {
                    continue;
                }

                // A case whose value is not a constant says nothing, and a GNU range
                // case is not something this rule's exception contemplates.
                if (!is_const_int(single->getLHS(), context) || (single->getRHS() != nullptr))
                {
                    return false;
                }

                const std::optional<llvm::APSInt> folded =
                    const_value(single->getLHS(), context);
                if (!folded.has_value())
                {
                    return false;
                }

                value = *folded;
                value.setIsSigned(true);
                listed.insert(value);
            }

            for (const clang::EnumConstantDecl* enumerator : declaration->enumerators())
            {
                value = llvm::APSInt(enumerator->getInitVal());
                value.setIsSigned(true);
                if (listed.count(value) == 0U)
                {
                    return false;
                }
            }

            return true;
        }

        // R010 · MISRA C:2025 Rule 16.3 — control must not be able to reach the end
        // of a switch-clause, whether that would fall into the next clause or off
        // the end of the switch. The test is semantic, not syntactic: a clause is
        // flagged only if its body can *complete normally* (see completes_normally).
        // So a clause every path of which returns, breaks, or calls a _Noreturn
        // function is fine even without a trailing 'break' — matching real code
        // where an exhaustive if/else ends the clause.
        void RuleVisitor::check_switch_fallthrough(clang::SwitchStmt* statement)
        {
            const auto* body =
                llvm::dyn_cast_or_null<clang::CompoundStmt>(statement->getBody());
            if (body == nullptr)
            {
                return;
            }

            // Flatten the body into source order; case/default nodes mark labels,
            // everything else is an ordinary statement.
            std::vector<const clang::Stmt*> seq;
            for (const clang::Stmt* child : body->body())
            {
                flatten_switch_body(child, seq);
            }

            size_t i = 0U;
            while (i < seq.size())
            {
                if (!llvm::isa<clang::SwitchCase>(seq[i]))
                {
                    ++i;
                    continue;
                }
                const clang::SwitchCase* head = llvm::cast<clang::SwitchCase>(seq[i]);
                // Consecutive labels stack into one clause.
                while (i < seq.size() && llvm::isa<clang::SwitchCase>(seq[i]))
                {
                    ++i;
                }
                // The clause's statements run up to the next label. The clause
                // completes (falls through) only if every one of them completes.
                bool has_statement = false;
                bool completes     = true;
                while (i < seq.size() && !llvm::isa<clang::SwitchCase>(seq[i]))
                {
                    has_statement = true;
                    if (!completes_normally(seq[i]))
                    {
                        completes = false;
                    }
                    ++i;
                }
                if (has_statement && completes && !ends_in_fallthrough(seq, i))
                {
                    reporter.report(twin("R010", "R383"), head->getBeginLoc(),
                                    fallthrough_clause_message());
                }
            }
        }

        void RuleVisitor::flatten_switch_body(const clang::Stmt*               s,
                                              std::vector<const clang::Stmt*>& out)
        {
            if (const auto* sc = llvm::dyn_cast<clang::SwitchCase>(s))
            {
                out.push_back(sc);
                if (const clang::Stmt* sub = sc->getSubStmt())
                {
                    flatten_switch_body(sub, out);
                }
            }
            else
            {
                out.push_back(s);
            }
        }

        // Can control reach the point immediately after statement s — does s
        // "complete normally"? This is the reachability question behind R010: a
        // clause falls through exactly when its body can complete. A statement that
        // returns, breaks, continues, gotos, or unconditionally calls a _Noreturn
        // function does not complete; an if/else completes if either arm does; a
        // constant-true loop with no break never completes.
        bool RuleVisitor::completes_normally(const clang::Stmt* s) const
        {
            if (s == nullptr)
            {
                return true;
            }

            if (llvm::isa<clang::ReturnStmt>(s) || llvm::isa<clang::BreakStmt>(s) ||
                llvm::isa<clang::GotoStmt>(s) || llvm::isa<clang::ContinueStmt>(s) ||
                llvm::isa<clang::IndirectGotoStmt>(s))
            {
                return false;
            }

            // A throw leaves by an exception, so control never arrives after it. C++
            // Rule 9.4.2 names it as a branch terminator; C has no such node, so this
            // costs a C unit nothing.
            //
            // The unwrapping matters and a fixture caught its absence: 'throw
            // std::runtime_error( "x" );' builds a temporary, so the statement is an
            // ExprWithCleanups around the throw — which IgnoreParenImpCasts does not
            // remove. Only a throw of something needing no destruction is bare.
            if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(s))
            {
                return completes_normally(cleanups->getSubExpr());
            }

            if (llvm::isa<clang::CXXThrowExpr>(s))
            {
                return false;
            }

            if (const auto* compound = llvm::dyn_cast<clang::CompoundStmt>(s))
            {
                for (const clang::Stmt* child : compound->body())
                {
                    if (!completes_normally(child))
                    {
                        return false;
                    }
                }
                return true;
            }

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(s))
            {
                const bool         then_ok   = completes_normally(branch->getThen());
                const clang::Stmt* else_body = branch->getElse();
                const bool else_ok = (else_body == nullptr) || completes_normally(else_body);
                return then_ok || else_ok;
            }

            if (const auto* labelled = llvm::dyn_cast<clang::LabelStmt>(s))
            {
                return completes_normally(labelled->getSubStmt());
            }

            if (const auto* expr = llvm::dyn_cast<clang::Expr>(s))
            {
                const clang::Expr* inner = expr->IgnoreParenImpCasts();
                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(inner))
                {
                    const clang::FunctionDecl* callee = call->getDirectCallee();
                    if (callee != nullptr && callee->isNoReturn())
                    {
                        return false;
                    }
                }
                return true;
            }

            if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(s))
            {
                return loop_completes(loop->getCond(), loop->getBody());
            }
            if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(s))
            {
                return loop_completes(loop->getCond(), loop->getBody());
            }
            if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(s))
            {
                return loop_completes(loop->getCond(), loop->getBody());
            }

            // Anything else (a declaration, a nested switch, inline asm, …) is
            // assumed to complete. For an advisory-to-required rule the conservative
            // direction is to keep flagging rather than fall silent.
            return true;
        }

        // A loop completes normally if it can terminate: either its controlling
        // condition is not a constant truth, or a break bound to it can leave it.
        bool RuleVisitor::loop_completes(const clang::Expr* cond, const clang::Stmt* body) const
        {
            bool always_true = false;
            if (cond == nullptr)
            {
                always_true = true; // for(;;) — no condition
            }
            else if (!const_bool(cond, always_true, context))
            {
                return true; // condition is not a compile-time constant → may be false
            }
            if (!always_true)
            {
                return true;
            }

            // The break counter's traversal only reads the AST; the const_cast just
            // satisfies RecursiveASTVisitor's non-const Stmt* interface.
            BoundBreakCounter breaks;
            if (body != nullptr)
            {
                breaks.TraverseStmt(const_cast<clang::Stmt*>(body));
            }
            return breaks.count > 0U;
        }

        // R014 · MISRA C:2025 Rule 16.7 — the switch controlling expression must not
        // be essentially Boolean (a _Bool value, a comparison, or a logical result).
        //
        // The one rule in this file that does *not* twin to R383. C++ Rule 9.4.2 is a
        // numbered list of seven clauses and a Boolean condition is not among them —
        // C++ asks that question in chapter 7 instead, where the type model lives. The
        // language gate keeps this silent on a C++ unit, which is the correct answer
        // rather than an omission.
        void RuleVisitor::check_switch_expr(clang::SwitchStmt* statement)
        {
            if (is_essentially_boolean(statement->getCond()))
            {
                reporter.report("R014", statement->getSwitchLoc(),
                                "The switch controlling expression is essentially Boolean; a "
                                "two-state decision reads better as an if statement.");
            }
        }

        // R008 · MISRA C:2025 Rule 16.1 — a switch must be well-formed. The check
        // distinct from the other switch rules: no statement may appear before the
        // first case/default label (it would be unreachable).
        void RuleVisitor::check_switch_wellformed(clang::SwitchStmt* statement)
        {
            const auto* body =
                llvm::dyn_cast_or_null<clang::CompoundStmt>(statement->getBody());
            if (body == nullptr)
            {
                return;
            }
            for (const clang::Stmt* child : body->body())
            {
                if (llvm::isa<clang::SwitchCase>(child))
                {
                    return;
                } // first label
                reporter.report(
                    twin("R008", "R383"), statement->getSwitchLoc(),
                    "This switch is not well-formed: a statement appears before its "
                    "first case or default label.");
                return;
            }
        }

        // R008 · MISRA C:2025 Rule 16.1 -- the two parts of the rule's grammar that no
        // more specific switch rule states, and that only it can report. Both C only:
        // MISRA C++ Rule 9.4.2 is written as a list of clauses rather than as this
        // grammar, and how its clauses read on these shapes is not this rule's to
        // settle.
        //
        // The grammar makes a switch-clause a statement list followed by one terminator
        // -- a jump statement, or a call to a function declared not to return -- and the
        // statement list may itself hold jumps, so `x(); break; y(); break;` and `return
        // v; break;` are clauses it accepts. What it does not accept is a clause that
        // goes ON after its terminator and ends with something else. That much is
        // checked, and only that: a clause whose LAST top-level statement is not a
        // terminator although an earlier one is. Reading the grammar in full -- every
        // clause must end in a terminator -- would report an exhaustive if/else that
        // leaves the clause on both arms, which Rule 16.3 deliberately accepts in this
        // project, by deliberate choice.
        //
        // And the grammar lets a case or default label appear only where it writes one,
        // which is directly in the switch body or in front of another label. Rule 16.2
        // reports a label inside a nested compound statement; a label under an unbraced
        // if, else or loop, or written after an ordinary label, has the switch body as
        // its nearest compound statement and so passes 16.2 -- and is still outside the
        // grammar.
        void RuleVisitor::check_switch_clause_grammar(const clang::SwitchStmt* statement)
        {
            const auto* body =
                llvm::dyn_cast_or_null<clang::CompoundStmt>(statement->getBody());
            if ((body == nullptr) || analysing_cpp())
            {
                return;
            }

            // The switch body read as clauses: an element whose first statement, under
            // any ordinary labels written in front of it, is a case or default label
            // starts a new clause; its statements are the one under the label chain and
            // every element after it up to the next such element.
            std::vector<std::vector<const clang::Stmt*>> clauses;
            const clang::Stmt*                           head  = nullptr;
            bool                                         label = false;

            for (const clang::Stmt* element : body->body())
            {
                head  = element;
                label = false;
                while (llvm::isa<clang::LabelStmt>(head) || llvm::isa<clang::SwitchCase>(head))
                {
                    label = label || llvm::isa<clang::SwitchCase>(head);
                    head  = llvm::isa<clang::LabelStmt>(head)
                                ? llvm::cast<clang::LabelStmt>(head)->getSubStmt()
                                : llvm::cast<clang::SwitchCase>(head)->getSubStmt();
                }

                if (label)
                {
                    clauses.emplace_back();
                    clauses.back().push_back(head);
                }
                else if (!clauses.empty())
                {
                    clauses.back().push_back(element);
                }
                // Before the first label: check_switch_wellformed's finding.
            }

            const clang::CompoundStmt* block           = nullptr;
            std::size_t                last_terminator = 0U;
            std::size_t                index           = 0U;

            for (std::vector<const clang::Stmt*>& clause : clauses)
            {
                // The braced form of a clause is one compound statement whose block
                // items end in the terminator.
                block = (clause.size() == 1U)
                            ? llvm::dyn_cast_or_null<clang::CompoundStmt>(clause[0])
                            : nullptr;
                if (block != nullptr)
                {
                    clause.assign(block->body_begin(), block->body_end());
                }

                last_terminator = clause.size();
                for (index = 0U; index < clause.size(); ++index)
                {
                    if (is_clause_terminator(clause[index]))
                    {
                        last_terminator = index;
                    }
                }

                // A continuation that holds one of this switch's own labels -- a block
                // with a case inside it, an if over one -- is that label's finding, Rule
                // 16.2's or the placement check below; what this reports is the code
                // after a terminator that no label of the switch opens.
                if ((last_terminator + 1U < clause.size()) &&
                    (clause[last_terminator + 1U] != nullptr) &&
                    !holds_switch_label(clause[last_terminator + 1U]))
                {
                    reporter.report(
                        "R008", clause[last_terminator + 1U]->getBeginLoc(),
                        "This switch-clause goes on after the statement that ends it: an "
                        "earlier break, continue, goto, return or call to a function that "
                        "does not return has already left the clause, so what follows is "
                        "run only if a jump lands in it, and the clause no longer ends in "
                        "its terminator as a well-formed switch requires.");
                }
            }
        }

        // R008 · Rule 16.1 -- a case or default label written where the switch grammar
        // does not place one (see check_switch_clause_grammar). The label's nearest
        // enclosing statement, passing over the labels stacked above it, has to be the
        // switch body; a compound statement in between is Rule 16.2's to report, and a
        // switch body that is not a compound statement at all is Rule 15.6's.
        void RuleVisitor::check_switch_label_placement(const clang::SwitchStmt* statement)
        {
            if (analysing_cpp() ||
                !llvm::isa_and_nonnull<clang::CompoundStmt>(statement->getBody()))
            {
                return;
            }

            // Assigned for each label below; a node list has no empty state to start from.
            clang::DynTypedNodeList parents = context.getParents(*statement);
            for (const clang::SwitchCase* label = statement->getSwitchCaseList();
                 label != nullptr; label        = label->getNextSwitchCase())
            {
                parents = context.getParents(*label);
                while (!parents.empty() && (parents[0].get<clang::SwitchCase>() != nullptr))
                {
                    parents = context.getParents(parents[0]);
                }

                if (parents.empty() || (parents[0].get<clang::CompoundStmt>() != nullptr) ||
                    (parents[0].get<clang::SwitchStmt>() != nullptr))
                {
                    continue;
                }

                reporter.report("R008", label->getBeginLoc(),
                                "This switch label is written inside another statement -- "
                                "under an if, an else or a loop with no braces of its own, or "
                                "after an ordinary label -- where a well-formed switch has no "
                                "place for one. A label may stand only directly in the switch "
                                "body, so that each clause can be read off the body's "
                                "outermost level.");
            }
        }

        // Whether a statement holds a case or default label of the switch it is in --
        // not one of a switch nested inside it, whose labels are that switch's.
        bool RuleVisitor::holds_switch_label(const clang::Stmt* statement)
        {
            if (statement == nullptr)
            {
                return false;
            }

            if (llvm::isa<clang::SwitchCase>(statement))
            {
                return true;
            }

            if (llvm::isa<clang::SwitchStmt>(statement))
            {
                return false;
            }

            for (const clang::Stmt* child : statement->children())
            {
                if (holds_switch_label(child))
                {
                    return true;
                }
            }

            return false;
        }

        // A switch-clause terminator as the grammar of Rule 16.1 defines one: a jump
        // statement, or a call to a function declared as not returning -- passing over
        // ordinary labels written in front of it, and a cast of the call to void.
        bool RuleVisitor::is_clause_terminator(const clang::Stmt* statement)
        {
            const clang::Stmt* written = statement;
            while (const auto* named = llvm::dyn_cast_or_null<clang::LabelStmt>(written))
            {
                written = named->getSubStmt();
            }

            if (llvm::isa_and_nonnull<clang::BreakStmt>(written) ||
                llvm::isa_and_nonnull<clang::ContinueStmt>(written) ||
                llvm::isa_and_nonnull<clang::GotoStmt>(written) ||
                llvm::isa_and_nonnull<clang::IndirectGotoStmt>(written) ||
                llvm::isa_and_nonnull<clang::ReturnStmt>(written))
            {
                return true;
            }

            const auto* expr = llvm::dyn_cast_or_null<clang::Expr>(written);
            if (expr == nullptr)
            {
                return false;
            }

            expr = expr->IgnoreParenImpCasts();
            if (const auto* cast = llvm::dyn_cast<clang::CStyleCastExpr>(expr))
            {
                if (cast->getType()->isVoidType())
                {
                    expr = cast->getSubExpr()->IgnoreParenImpCasts();
                }
            }

            const auto*                call = llvm::dyn_cast<clang::CallExpr>(expr);
            const clang::FunctionDecl* callee =
                (call != nullptr) ? call->getDirectCallee() : nullptr;

            return (callee != nullptr) && callee->isNoReturn();
        }

        // R009 · MISRA C:2025 Rule 16.2 — a case/default label must appear directly
        // in the switch body, not nested inside an inner block within it.
        void RuleVisitor::check_switch_labels_scope(clang::SwitchStmt* statement)
        {
            const auto* body =
                llvm::dyn_cast_or_null<clang::CompoundStmt>(statement->getBody());
            if (body == nullptr)
            {
                return;
            }
            for (const clang::SwitchCase* sc = statement->getSwitchCaseList(); sc != nullptr;
                 sc                          = sc->getNextSwitchCase())
            {
                if (enclosing_block(sc) != body)
                {
                    reporter.report(
                        twin("R009", "R383"), sc->getBeginLoc(),
                        "This case or default label is nested inside an inner block; "
                        "switch labels must appear directly in the switch body.");
                }
            }
        }

        // Whether the branch that ends at index 'stop' was terminated by an explicit
        // [[fallthrough]], which C++ Rule 9.4.2 accepts as one of its seven branch
        // terminators — the point of the rule being that a fall-through must be
        // *deliberate and visible*, not that it must not happen.
        //
        // C is not offered this. MISRA C Rule 16.3 wants an unconditional break and
        // states no such exception, and the construct does reach C: SQLite writes
        // __attribute__((fallthrough)), which arrives as the same AttributedStmt.
        bool RuleVisitor::ends_in_fallthrough(const std::vector<const clang::Stmt*>& sequence,
                                              std::size_t                            stop) const
        {
            if (!analysing_cpp() || (stop == 0U))
            {
                return false;
            }

            const auto* attributed = llvm::dyn_cast<clang::AttributedStmt>(sequence[stop - 1U]);
            if (attributed == nullptr)
            {
                return false;
            }

            for (const clang::Attr* attribute : attributed->getAttrs())
            {
                if (llvm::isa<clang::FallThroughAttr>(attribute))
                {
                    return true;
                }
            }

            return false;
        }

        // The two clauses of C++ Rule 9.4.2 that MISRA C states nothing about, because
        // C has neither construct.
        //
        // Clause 1 — the condition may be preceded only by an optional
        // *simple-declaration*. C++17 allows an init-statement in a switch, and it may
        // be either a declaration or an expression statement; the rule permits the
        // first and not the second. A declaration there is worth having, since it is
        // what confines a variable to the switch; an expression is complexity with
        // nothing bought by it.
        //
        // Clause 3 — a switch label group may contain only case and default labels. A
        // group is a switch label together with the chain of labelled statements below
        // it, so an ordinary label written among them joins the group — and gives
        // anything in the function a way to jump into the middle of a switch branch,
        // which is exactly the unstructured control flow the rule exists to prevent.
        void RuleVisitor::check_cpp_switch_structure(const clang::SwitchStmt* statement)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const clang::Stmt* init = statement->getInit();
            if ((init != nullptr) && !llvm::isa<clang::DeclStmt>(init))
            {
                reporter.report("R383", init->getBeginLoc(),
                                "The init-statement of this switch is an expression. Only "
                                "a declaration may precede the condition — it is what "
                                "confines a variable to the switch, whereas an expression "
                                "here adds a step to read without restricting anything.");
            }

            // Each label group, walked from the switch label that starts it.
            const clang::Stmt* below = nullptr;
            for (const clang::SwitchCase* label = statement->getSwitchCaseList();
                 label != nullptr; label        = label->getNextSwitchCase())
            {
                below = label->getSubStmt();

                while (below != nullptr)
                {
                    if (const auto* ordinary = llvm::dyn_cast<clang::LabelStmt>(below))
                    {
                        reporter.report("R383", ordinary->getIdentLoc(),
                                        "This label is part of a switch label group, "
                                        "which may hold only case and default labels. An "
                                        "ordinary label here lets a jump from anywhere in "
                                        "the function land in the middle of a switch "
                                        "branch.");
                        below = ordinary->getSubStmt();
                        continue;
                    }

                    // The chain of a group is labelled statements only; the first
                    // ordinary statement ends it. A following case label starts the
                    // next group and is reached by the loop above, not through here.
                    break;
                }
            }
        }

        std::string RuleVisitor::fallthrough_clause_message() const
        {
            if (analysing_cpp())
            {
                return "Control can reach the end of this switch branch and fall into "
                       "the next. Terminate it — break, continue, return, goto, throw, "
                       "or a call to a [[noreturn]] function — or write [[fallthrough]] "
                       "to say that falling through is what was meant.";
            }

            return "Control can reach the end of this switch-clause; terminate it "
                   "with a break (or a return / goto) so it cannot fall through.";
        }
    } // namespace detail
} // namespace envy_ast
