/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_reachability.cpp
* Description: Detectors for the two chapter-2 rules that ask what the program
*              actually does — R051 (2.1, unreachable code) and R052 (2.2, dead
*              code).
*
* Comment: Chapter 2's other rules ask whether a *name* is used anywhere, and
*          live on the System layer (rules_unused.cpp and rules_system.cpp).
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
* 10.12.2026    Iaroslav Zaikin      A body Clang's recovery
*                                    made unreachable passed
*                                    over
********************************************************************************
*/

#include <deque>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // How many times an expression reads a volatile object. An unevaluated
            // operand reads nothing.
            class VolatileReadCounter : public clang::RecursiveASTVisitor<VolatileReadCounter>
            {
            public:
                uint32_t reads = 0U;

                bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast)
                {
                    if ((cast->getCastKind() == clang::CK_LValueToRValue) &&
                        cast->getSubExpr()->getType().isVolatileQualified())
                    {
                        ++reads;
                    }

                    return true;
                }

                bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr*)
                {
                    return true;
                }
            };

            // The whole controlling expression a block's terminator decides on: the
            // condition of the statement or the conditional operator, and for a block
            // ending in '&&' or '||' the outermost condition that operator is part of.
            const clang::Expr* deciding_condition(const clang::CFGBlock* block,
                                                  clang::ASTContext&     context)
            {
                const clang::Stmt* terminator = block->getTerminatorStmt();

                if (const auto* choice = llvm::dyn_cast_or_null<clang::IfStmt>(terminator))
                {
                    return choice->getCond();
                }
                if (const auto* loop = llvm::dyn_cast_or_null<clang::WhileStmt>(terminator))
                {
                    return loop->getCond();
                }
                if (const auto* loop = llvm::dyn_cast_or_null<clang::DoStmt>(terminator))
                {
                    return loop->getCond();
                }
                if (const auto* loop = llvm::dyn_cast_or_null<clang::ForStmt>(terminator))
                {
                    return loop->getCond();
                }
                if (const auto* choice =
                        llvm::dyn_cast_or_null<clang::AbstractConditionalOperator>(terminator))
                {
                    return choice->getCond();
                }

                const auto* logical = llvm::dyn_cast_or_null<clang::BinaryOperator>(terminator);
                if ((logical == nullptr) || !logical->isLogicalOp())
                {
                    return nullptr;
                }

                const clang::Expr*           whole    = logical;
                clang::DynTypedNodeList      parents  = context.getParents(*whole);
                const clang::Expr*           parent   = nullptr;
                const clang::Expr*           bare     = nullptr;
                const clang::BinaryOperator* outer    = nullptr;
                const clang::UnaryOperator*  negation = nullptr;

                while (!parents.empty())
                {
                    parent   = parents[0].get<clang::Expr>();
                    bare     = (parent == nullptr) ? nullptr : parent->IgnoreParenImpCasts();
                    outer    = llvm::dyn_cast_or_null<clang::BinaryOperator>(bare);
                    negation = llvm::dyn_cast_or_null<clang::UnaryOperator>(bare);
                    if ((parent == nullptr) ||
                        !(llvm::isa<clang::ParenExpr>(parent) ||
                          llvm::isa<clang::ImplicitCastExpr>(parent) ||
                          ((outer != nullptr) && outer->isLogicalOp()) ||
                          ((negation != nullptr) && (negation->getOpcode() == clang::UO_LNot))))
                    {
                        break;
                    }

                    whole   = parent;
                    parents = context.getParents(*whole);
                }

                return whole;
            }

            // Whether an edge the graph dropped as never taken was dropped on the word of
            // a condition that reads a volatile object more than once and is not a
            // constant. Clang's graph decides '( v < 10) && ( v > 20 )' false by
            // comparing the two tests -- which holds for any one value of v and not for a
            // volatile v, whose two reads may return two values. A constant condition is
            // a constant whatever it reads, and one volatile read cannot disagree with
            // itself, so both are trusted.
            bool dropped_on_volatile_reads(const clang::CFGBlock* block,
                                           clang::ASTContext&     context)
            {
                const clang::Expr* condition = deciding_condition(block, context);
                bool               value     = false;

                if ((condition == nullptr) || const_bool(condition, value, context))
                {
                    return false;
                }

                VolatileReadCounter counter;
                counter.TraverseStmt(const_cast<clang::Expr*>(condition));

                return counter.reads > 1U;
            }

            // The source of every block that only an edge dropped_on_volatile_reads
            // refuses to trust makes reachable: what Clang's analysis would call
            // unreachable code and is not.
            std::vector<clang::SourceRange> reached_through_volatile(const clang::CFG&  graph,
                                                                     clang::ASTContext& context)
            {
                std::vector<bool>                  trusted(graph.getNumBlockIDs(), false);
                std::vector<bool>                  widened(graph.getNumBlockIDs(), false);
                std::vector<bool>*                 seen = nullptr;
                std::deque<const clang::CFGBlock*> pending;
                std::vector<clang::SourceRange>    ranges;
                const clang::CFGBlock*             block = nullptr;
                const clang::CFGBlock*             next  = nullptr;
                uint32_t                           pass  = 0U;

                // Twice over the same graph: once along the edges it keeps, once also
                // along the ones it dropped on volatile reads.
                for (pass = 0U; pass < 2U; ++pass)
                {
                    seen = (pass == 0U) ? &trusted : &widened;
                    pending.push_back(&graph.getEntry());
                    (*seen)[graph.getEntry().getBlockID()] = true;

                    while (!pending.empty())
                    {
                        block = pending.front();
                        pending.pop_front();

                        for (const clang::CFGBlock::AdjacentBlock& successor : block->succs())
                        {
                            next = successor.getReachableBlock();
                            if ((next == nullptr) && (pass == 1U) && !successor.isReachable() &&
                                dropped_on_volatile_reads(block, context))
                            {
                                next = successor.getPossiblyUnreachableBlock();
                            }

                            if ((next != nullptr) && !(*seen)[next->getBlockID()])
                            {
                                (*seen)[next->getBlockID()] = true;
                                pending.push_back(next);
                            }
                        }
                    }
                }

                for (const clang::CFGBlock* candidate : graph)
                {
                    if (!widened[candidate->getBlockID()] || trusted[candidate->getBlockID()])
                    {
                        continue;
                    }

                    for (const clang::CFGElement& element : *candidate)
                    {
                        if (const std::optional<clang::CFGStmt> statement =
                                element.getAs<clang::CFGStmt>())
                        {
                            ranges.push_back(statement->getStmt()->getSourceRange());
                        }
                    }

                    // A statement ending the block is reported at its first token; its
                    // own range would take in code under it that is dead on its own
                    // account.
                    if (const clang::Stmt* terminator = candidate->getTerminatorStmt())
                    {
                        ranges.emplace_back(terminator->getBeginLoc(),
                                            terminator->getBeginLoc());
                    }
                }

                return ranges;
            }
        } // namespace

        /*
         *   Collects the operand ranges that MISRA C++:2023 Rule 0.0.1 declares
         *   reachable whatever the graph says.
         */
        class ShortCircuitOperandCollector
            : public clang::RecursiveASTVisitor<ShortCircuitOperandCollector>
        {
        public:
            std::vector<clang::SourceRange> ranges;

        public:
            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isLogicalOp())
                {
                    // The left operand is evaluated whenever the operator is, so only
                    // the right one can be dropped from the graph by a constant left.
                    ranges.push_back(op->getRHS()->getSourceRange());
                }

                return true;
            }

            bool VisitConditionalOperator(clang::ConditionalOperator* op)
            {
                ranges.push_back(op->getTrueExpr()->getSourceRange());
                ranges.push_back(op->getFalseExpr()->getSourceRange());
                return true;
            }
        };

        /*
         *   Whether a throw is written in the operand of a noexcept operator. Nothing
         *   evaluates that operand, but Clang's graph builds it as though something did:
         *   the throw ends its block, and every statement after it has no predecessor.
         *   Clang's own -Wunreachable-code says 'code will never be executed' of 'return
         *   noexcept( throw e) && ( v > 0 );'. A lambda's body is a graph of its own and
         *   is not looked into.
         */
        class NoexceptOperandThrowFinder
            : public clang::RecursiveASTVisitor<NoexceptOperandThrowFinder>
        {
        public:
            bool found = false;

        public:
            bool TraverseCXXNoexceptExpr(clang::CXXNoexceptExpr* expr)
            {
                ++operand_depth;
                const bool proceed = clang::RecursiveASTVisitor<
                    NoexceptOperandThrowFinder>::TraverseCXXNoexceptExpr(expr);
                --operand_depth;

                return proceed;
            }

            bool VisitCXXThrowExpr(clang::CXXThrowExpr*)
            {
                if (operand_depth != 0U)
                {
                    found = true;
                }

                return !found;
            }

            bool TraverseLambdaExpr(clang::LambdaExpr*)
            {
                return true;
            }

        private:
            uint32_t operand_depth = 0U;
        };

        /*
         *   Receives what Clang's reachability analysis finds and turns it into a
         *   finding. The analysis reports each unreachable region once, at the first
         *   statement of it, which is the place a reader would start.
         */
        class UnreachableReporter : public clang::reachable_code::Callback
        {
        public:
            RuleReporter* reporter = nullptr;

            // Which guideline this run is answering — both standards ask the same
            // question of the same graph, so the caller passes the ID that belongs to
            // the unit in hand.
            const char* rule_id = nullptr;

            // Ranges the C++ rule declares reachable whatever the graph says; empty on
            // a C unit. See the note on the rule below.
            const std::vector<clang::SourceRange>* reachable_operands = nullptr;
            const clang::SourceManager*            source_manager     = nullptr;

            // Code the graph reached only by trusting a test of a volatile object twice
            // over; reachable in both languages. See reached_through_volatile.
            std::vector<clang::SourceRange> volatile_reached;

            void HandleUnreachable(clang::reachable_code::UnreachableKind kind,
                                   clang::SourceLocation location, clang::SourceRange condition,
                                   clang::SourceRange first, clang::SourceRange second,
                                   bool fallthrough) override
            {
                static_cast<void>(kind);
                static_cast<void>(condition);
                static_cast<void>(first);
                static_cast<void>(second);

                if (fallthrough)
                {
                    // The programmer wrote a fallthrough attribute here, which says the
                    // arrangement is deliberate.
                    return;
                }

                if (is_declared_reachable(location) || within(volatile_reached, location))
                {
                    return;
                }

                reporter->report(rule_id, location, RuleVisitor::unreachable_message());
            }

            // Whether a location falls inside an operand the C++ rule declares
            // reachable regardless of the graph.
            bool is_declared_reachable(clang::SourceLocation location) const
            {
                return (reachable_operands != nullptr) && within(*reachable_operands, location);
            }

            // Whether a location falls inside one of a set of ranges.
            bool within(const std::vector<clang::SourceRange>& ranges,
                        clang::SourceLocation                  location) const
            {
                if (source_manager == nullptr)
                {
                    return false;
                }

                for (const clang::SourceRange& range : ranges)
                {
                    if (range.isValid() && source_manager->isPointWithin(
                                               location, range.getBegin(), range.getEnd()))
                    {
                        return true;
                    }
                }

                return false;
            }
        };

        // R051 · MISRA C:2025 Rule 2.1 — a project must contain no unreachable code.
        // Code that cannot execute cannot affect what the program produces, so its
        // presence says something has gone wrong in the logic — and a compiler that does
        // not remove it spends target memory and instruction cache on it.
        //
        // Undecidable, and the undecidable part is real: whether a path is ever taken
        // can depend on values from outside the program. What the control-flow graph
        // settles is the structural case — a statement with no path to it from the
        // function's entry at all — and that is what is reported.
        //
        // Three things the rule's own rationale raises are handled by using Clang's
        // analysis rather than a walk of our own. A defensive 'default' clause is not
        // reported, because a controlling expression's range is not narrowed. Code
        // switched off by a configuration macro is not reported, which is why the
        // analysis is given the preprocessor. And a fallthrough attribute is taken as a
        // statement that the arrangement is meant.
        //
        // The standard's note about conditional inclusion needs no code: source excluded
        // by a directive never reaches a syntax tree in the first place.
        //
        // One edge the graph drops is not trusted. Clang decides '( v < 10) && ( v > 20
        // )' false by comparing the two tests, which is sound for an ordinary object and
        // not for a volatile one, whose two reads may differ; code reached only that way
        // is reachable, and was reported as unreachable code until 2026-10-17 on a local
        // volatile (a global one Clang already treats as a configuration value).
        // reached_through_volatile says which code that is.
        //
        // R300 · MISRA C++:2023 Rule 0.0.1 is the same question and shares the analysis.
        // Its amplification spells out how the graph is to treat five constructs, and
        // Clang's is already built that way for four of them: both operands of a
        // reachable && or || are reachable, a constant condition selects only its own
        // branches, a [[noreturn]] call has no outgoing edge, and a discarded 'if
        // constexpr' branch is not traversed. The fifth — that a catch-handler is
        // unreachable when its try block cannot throw, and that a handler after a more
        // generic one is unreachable — is *not* modelled rather than guessed at.
        // NoexceptOperandThrowFinder over a body, for R300 here and for R341's graph
        // search for a second destruction (rules_cpp_lifetime.cpp), which inherits the
        // same graph.
        bool RuleVisitor::throws_in_noexcept_operand(const clang::Stmt* body)
        {
            NoexceptOperandThrowFinder finder;

            if (body == nullptr)
            {
                return false;
            }

            static_cast<void>(finder.TraverseStmt(const_cast<clang::Stmt*>(body)));

            return finder.found;
        }

        void RuleVisitor::check_unreachable_code(clang::FunctionDecl* function)
        {
            // The definition, and only the definition. A prototype sees the same body
            // through getBody(), so without this the analysis would run — and report —
            // once per declaration of the function.
            if (!function->isThisDeclarationADefinition() || (function->getBody() == nullptr))
            {
                return;
            }

            // A throw in the operand of noexcept, which nothing evaluates, ends a block of
            // Clang's graph all the same, and the rest of the body reads as unreachable:
            // the graph cannot be trusted past it, so the body is passed over. It had been
            // reported of a function all along, and of a lambda once lambdas were asked. C
            // has no such operator.
            if (analysing_cpp() && throws_in_noexcept_operand(function->getBody()))
            {
                return;
            }

            // A body in which the compiler wrote a trap in place of an argument: what
            // follows it is unreachable by the compiler's doing (is_recovery_trap).
            if (holds_recovery_trap(function->getBody()))
            {
                return;
            }

            clang::AnalysisDeclContext* analysis = analysis_for(function);
            if (analysis == nullptr)
            {
                return;
            }

            UnreachableReporter          callback;
            ShortCircuitOperandCollector operands;

            // The C++ amplification says both operands of a reachable && or ||, and all
            // three of a reachable ?:, are to be considered reachable — deliberately
            // unlike a traditional graph, and stated so that this rule does not
            // duplicate Rule 0.0.2, which is the one that speaks about an invariant
            // condition. Clang's graph drops the right operand of a constant-folded
            // '&&', so the ranges are collected and the findings inside them dropped.
            //
            // C says none of this: under MISRA C Rule 2.1 the right operand of
            // '0 && f()' is unreachable code and is reported, which is why the
            // collector runs on a C++ unit only.
            if (analysing_cpp())
            {
                operands.TraverseStmt(function->getBody());
                callback.reachable_operands = &operands.ranges;
            }

            callback.source_manager = &context.getSourceManager();
            if (const clang::CFG* graph = analysis->getCFG())
            {
                callback.volatile_reached = reached_through_volatile(*graph, context);
            }

            callback.reporter = &reporter;
            callback.rule_id  = twin("R051", "R300");
            clang::reachable_code::FindUnreachableCode(*analysis, preprocessor, callback);
        }

        // R052 · MISRA C:2025 Rule 2.2 — a project must contain no dead code: an
        // operation that is executed and whose removal would change nothing. Its
        // presence suggests the logic is not what was intended, and a compiler is free
        // to remove it, so what runs and what was written drift apart.
        //
        // Undecidable in general — whether removing an operation changes the program can
        // depend on the whole of it. What a syntax tree settles is the shape that
        // actually occurs: an expression statement whose expression does nothing at all.
        // 'x + 1;' computes a value and discards it, which is what 'x += 1;' was meant to
        // be; 'a == b;' is the same mistake with a comparison.
        //
        // The rule's first exception is honoured directly: a cast to void says the value
        // is deliberately unused, and the cast is then not dead code itself. Note 3 needs
        // no code either — an initialisation is a declaration rather than an expression
        // statement, so it is never a candidate.
        //
        // What is *not* reported is anything with a side effect, which includes every
        // call: whether a call whose result is discarded is dead depends on what the
        // callee does, and that is the undecidable part. Rule 17.7 asks the neighbouring
        // question about an unused return value and is the rule that speaks there.
        // Is the OUTERMOST operator of a discarded expression dead — that is, would
        // striking out that one operator, and nothing else, leave the program doing
        // what it does now?
        //
        // This is the question the rule asks, and it is not the question "is the whole
        // statement dead". MISRA's own examples for this guideline are all of the first
        // kind: '( int64_t) v;' reads a volatile object, so the statement must stay,
        // and the cast is still an operation whose removal changes nothing. Asking only
        // about the statement answered no to every one of them.
        //
        // Two families are deliberately not reported. An assignment or an increment
        // does something, and whether what it does matters is a question about later
        // reads — liveness, which this project does not compute. A call does something
        // that depends on the callee, which is the undecidable half of this rule;
        // Rule 17.7 speaks about a discarded return value and is the rule that belongs
        // there.
        //
        // The volatile guard is what keeps this off bare-metal code. A dereference, a
        // subscript or a member access whose RESULT is volatile-qualified is itself the
        // hardware access — striking it out removes the read, so it is not dead. That
        // is different from an operator merely built over a volatile operand: in
        // 'v >> 3' the read of v happens either way and the shift is the dead part.
        bool RuleVisitor::discarded_operator_is_dead(const clang::Expr* written)
        {
            if (written == nullptr)
            {
                return false;
            }

            // An access whose own result is volatile is the access itself.
            const clang::QualType produced = written->getType();

            if (!produced.isNull() && produced.isVolatileQualified())
            {
                return false;
            }

            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(written))
            {
                // && and || are not value computations, whatever their result type
                // says: they are control flow, and striking one out runs code that
                // was conditional. musl writes a sequence of calls joined by && with
                // the result discarded, which is idiom rather than dead code -- it
                // was the one false positive this check produced on the reference
                // set, and it is why the list is written out rather than taken as
                // 'everything that is not an assignment'.
                //
                // A comma is excluded for the same reason in reverse: its value is
                // its right operand, and the left one is there to be evaluated.
                switch (binary->getOpcode())
                {
                case clang::BO_LAnd:
                case clang::BO_LOr:
                case clang::BO_Comma:
                    return false;

                default:
                    break;
                }

                // What is left — arithmetic, shift, relational, equality, bitwise —
                // computes a value and does nothing else, and here that value is
                // thrown away.
                return !binary->isAssignmentOp();
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(written))
            {
                return !unary->isIncrementDecrementOp();
            }

            // An explicit cast. The implicit ones were stripped by the caller, and a
            // cast to void is the rule's own exception and was answered before this.
            if (llvm::isa<clang::ExplicitCastExpr>(written))
            {
                return true;
            }

            return llvm::isa<clang::ArraySubscriptExpr>(written) ||
                   llvm::isa<clang::MemberExpr>(written);
        }

        void RuleVisitor::check_dead_expression(const clang::Stmt* statement)
        {
            const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
            if (expression == nullptr)
            {
                return;
            }

            const clang::Expr* written = expression->IgnoreImplicit();

            if (written->getType()->isVoidType())
            {
                // Exception 1: a cast to void says the value is deliberately unused, and
                // the cast is then not dead code itself. A void-typed expression
                // statement produces nothing to discard in the first place.
                //
                // Note this asks about the expression's *own* type rather than calling
                // is_cast_to_void, which is a different question — that helper asks
                // whether an expression's value is discarded *by* an enclosing void
                // cast, and here the cast is the expression.
                return;
            }

            // First the operator-level question, which is the one the rule actually
            // asks: an operation whose result is discarded, sitting on top of a
            // sub-expression that may well do something.
            if (discarded_operator_is_dead(written))
            {
                report_at_use("R052", written->getBeginLoc(), dead_code_message());

                return;
            }

            // Then the statement-level question, for a statement with no operator to be
            // dead — a bare identifier. Two predicates, because neither alone answers
            // it. The side-effect counter sees an assignment, an increment and a call,
            // and deliberately does *not* see a volatile access — chapter 13 leaves
            // that out so that incrementing a register is one side effect rather than
            // two. Rule 2.2 needs it: reading a volatile object is an access the
            // hardware observes, so removing the statement would change what the
            // program does. Asked of the *full* expression rather than the written one:
            // the node that marks a read of a volatile object is the lvalue-to-rvalue
            // conversion, and IgnoreImplicit strips exactly that.
            if ((count_side_effects(expression) != 0U) ||
                (first_persistent_side_effect(expression, false) != nullptr))
            {
                return; // it does something, and whether that matters is not decidable
            }

            // A bare identifier used as a statement is Rule 17.12's subject where it
            // names a function, and reporting it twice would say nothing extra.
            if (llvm::isa<clang::DeclRefExpr>(written) && written->getType()->isFunctionType())
            {
                return;
            }

            report_at_use("R052", written->getBeginLoc(), dead_code_message());
        }

        // The statement whose value a statement expression yields, when this block is the
        // body of one and that value goes somewhere; null otherwise.
        //
        // The last expression of '({ ...; t + 1; })' is not discarded: it is what the
        // whole construct evaluates to, so 'n = ({ ...; t + 1; });' stores it. Until
        // 2026-10-17 Rule 2.2 read it as a statement whose value nobody wanted, which
        // made every GNU 'max' macro written the usual way -- CMSIS's __SSAT among them
        // -- a Required finding at its definition. Where the statement expression is
        // itself discarded the value really does go nowhere, and the statement is asked
        // as before; where it is cast to void, Exception 1 says the operand counts as
        // used, as it would for any other expression.
        const clang::Stmt*
        RuleVisitor::yielded_statement(const clang::CompoundStmt* block) const
        {
            const auto parents = context.getParents(*block);
            if ((parents.size() != 1U) || block->body_empty())
            {
                return nullptr;
            }

            const auto* expression = parents[0].get<clang::StmtExpr>();
            if ((expression == nullptr) || (expression->getSubStmt() != block))
            {
                return nullptr;
            }

            if (!statement_expression_value_used(expression))
            {
                return nullptr;
            }

            return block->body_back();
        }

        // Whether the value a statement expression yields goes anywhere: stored, passed,
        // returned or tested, or cast to void, which Exception 1 counts as a use.
        //
        // One that is itself the last statement of an enclosing statement expression
        // hands its value on to that one, and is used exactly when the enclosing one is
        // -- which is what composing two GNU macros gives, 'CLAMP_LOW ( x )' ending in
        // 'MAX2 ( x_, 0 )'. Asked of the statement position alone, as the batch first
        // asked it, the inner value read as discarded and its last statement was a
        // Required finding.
        bool
        RuleVisitor::statement_expression_value_used(const clang::StmtExpr* expression) const
        {
            const clang::StmtExpr*     current = expression;
            const clang::Stmt*         step    = nullptr;
            const clang::Stmt*         parent  = nullptr;
            const clang::CompoundStmt* block   = nullptr;
            const clang::StmtExpr*     outer   = nullptr;
            const clang::Stmt*         holder  = nullptr;
            uint32_t                   nesting = 0U;
            uint32_t                   depth   = 0U;

            for (nesting = 0U; nesting < ACCESS_CHAIN_LIMIT; ++nesting)
            {
                // Up through what hands a value on unchanged, to the statement that
                // holds it.
                step   = current;
                parent = nullptr;
                for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
                {
                    parent = single_parent(step);
                    if ((parent == nullptr) || !(llvm::isa<clang::ParenExpr>(parent) ||
                                                 llvm::isa<clang::ImplicitCastExpr>(parent) ||
                                                 llvm::isa<clang::FullExpr>(parent)))
                    {
                        break;
                    }

                    step = parent;
                }

                block =
                    (parent == nullptr) ? nullptr : llvm::dyn_cast<clang::CompoundStmt>(parent);
                outer = nullptr;
                if ((block != nullptr) && !block->body_empty() && (block->body_back() == step))
                {
                    holder = single_parent(block);
                    outer =
                        (holder == nullptr) ? nullptr : llvm::dyn_cast<clang::StmtExpr>(holder);
                    if ((outer != nullptr) && (outer->getSubStmt() != block))
                    {
                        outer = nullptr;
                    }
                }

                if (outer == nullptr)
                {
                    return !is_value_discarded(current) || is_voided(current);
                }

                current = outer;
            }

            return true; // nested past any depth a macro writes: say nothing
        }

        // Whether an expression reaches a cast to void through nothing but parentheses
        // and implicit conversions -- Rule 2.2's Exception 1, asked of the operand.
        bool RuleVisitor::is_voided(const clang::Expr* expression) const
        {
            const clang::Stmt* current = expression;
            const clang::Stmt* parent  = nullptr;
            uint32_t           depth   = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                parent = single_parent(current);
                if (parent == nullptr)
                {
                    return false;
                }

                if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(parent))
                {
                    if (cast->getCastKind() == clang::CK_ToVoid)
                    {
                        return true;
                    }

                    if (!llvm::isa<clang::ImplicitCastExpr>(cast))
                    {
                        return false;
                    }
                }
                else if (!llvm::isa<clang::ParenExpr>(parent))
                {
                    return false;
                }

                current = parent;
            }

            return false;
        }

        // Every statement of a compound statement is a full expression in its own right,
        // and that is the unit Rule 2.2 asks about. A statement expression's own
        // sub-statements are reached the same way, since the traversal descends into it
        // -- all but the one that gives the construct its value, where that value is used.
        bool RuleVisitor::VisitCompoundStmt(clang::CompoundStmt* block)
        {
            // R380 · MISRA C++:2023 Rule 9.2.1 — a functional-notation conversion
            // standing alone as a statement (rules_cpp_statements.cpp).
            check_conversion_statements(block);

            const clang::Stmt* yields = yielded_statement(block);

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == yields)
                {
                    continue;
                }

                check_dead_expression(statement);
            }

            // Chapter 22: R179 (22.6) — a stream pointer used after its stream was
            // closed. A block is the unit the straight-line core is decidable over.
            check_use_after_close(block);

            // Chapter 22: R184 (22.11) and R191 (22.18) — a thread disposed of twice, and
            // a non-recursive mutex locked while already held. Same block, same scan.
            check_thread_reuse_and_relock(block);

            // Chapter 22: R190 (22.17) — a mutex unlocked, or waited on, after this block
            // has already released it.
            check_unlock_without_hold(block);

            // Chapter 22: R188 (22.15) — a synchronisation object or storage key reached
            // again after the same block destroyed it.
            check_use_after_destroy(block);

            // Chapter 22: R176 (22.3) — one file opened for reading and for writing at the
            // same time, through two streams the block opens itself, or one it has open and
            // one a branch or a loop of it opens.
            check_file_open_conflict(block);

            // Chapter 22: R174 (22.1) — a variable given a new value while it still holds a
            // resource the block took — and R175 (22.2), one block released twice.
            check_resource_reassignment(block);
            check_double_release(block);

            // Chapter 21: R167 (21.20) — a pointer into the library's own storage, used
            // after a later call was entitled to overwrite it — and R161 (21.14), a string
            // the block copied into an array, then compared byte by byte.
            check_shared_buffer_use(block);
            check_string_then_compare(block);

            // Chapter 19: R134 (19.3) — a union member read that is not the member the
            // same block last wrote.
            check_union_member_read(block);

            // Chapter 1: R047 (1.1) — the guaranteed number of identifiers declared in one
            // block, and how deeply blocks may nest.
            check_block_limits(block);

            return true;
        }

        std::string RuleVisitor::unreachable_message()
        {
            return "No path through this function reaches this code, so it cannot affect "
                   "what the program produces — which usually means the logic is not what "
                   "was intended. A compiler that does not remove it spends target memory "
                   "and instruction cache on it.";
        }

        std::string RuleVisitor::dead_code_message()
        {
            return "This statement computes a value and does nothing with it, so removing "
                   "it would change nothing — which usually means an operator was left "
                   "out. Cast the expression to void if the value really is meant to be "
                   "discarded.";
        }
    } // namespace detail
} // namespace envy_ast
