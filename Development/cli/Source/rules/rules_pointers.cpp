/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_pointers.cpp
* Description: Detectors for MISRA C:2025 chapter 18 (Pointers and arrays) — the
*              rules about the shape a declaration may take.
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

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R127 · MISRA C:2025 Rule 18.6 — the address of an object that will cease to
        // exist must not be stored anywhere that outlives it. Once the object's lifetime
        // ends the address is indeterminate, and any use of it is undefined — including
        // the use that merely reads it back.
        //
        // Undecidable because the amplification reaches copies made through a pointer or
        // by a library function, and because a pointer *parameter* may or may not point
        // at an automatic object: the standard's second example turns on what the caller
        // passed. Neither is settled here.
        //
        // What is settled is the address of an object this function itself declares,
        // written into something that plainly outlives it: returned to the caller, or
        // assigned to an object with static or thread storage duration. Both are visible
        // in the tree and neither needs to know anything about the rest of the program.
        //
        // A THREAD-LOCAL object lives as long as its thread, which is longer than any
        // call the thread makes: handing its address back to a caller -- the errno
        // location idiom -- or storing it in another thread-local object leaves nothing
        // dangling. Only an object with static storage duration outlives the thread, so
        // only there is a thread-local address reported. Until 2026-10-16 both were
        // reported, with a message saying the object died with the function.
        bool RuleVisitor::VisitReturnStmt(clang::ReturnStmt* statement)
        {
            // R352 (C++ 7.0.6) — returning by value is an assignment to the return type
            // (rules_cpp_assignment.cpp).
            check_return_conversion(statement);

            // R342 (C++ 6.8.2) asks the same question about a return and three more
            // besides, so it is not a twin of this rule and reports for itself. The
            // language gate keeps the two apart: only one of them can speak per unit.
            check_returned_local(statement->getRetValue(), statement->getBeginLoc(), false);

            // Chapter 7: R079 (7.4) — a string literal returned as a pointer the
            // caller could write through.
            check_string_literal_target(current_return_type(), statement->getRetValue(),
                                        statement->getBeginLoc());

            // Chapter 10: R098 (10.3) and R101 (10.6) — returning a value assigns it to
            // the function's return type, and MISRA's own non-compliant example for
            // Rule 10.3 is a `return x;` narrowing a uint16_t into a uint8_t. A void
            // function has no essential type, so the model declines it on its own.
            check_assignment_essential_type(current_return_type(), nullptr,
                                            statement->getRetValue(), statement->getBeginLoc());

            const clang::VarDecl* escaping =
                addressed_automatic_object(statement->getRetValue());
            if ((escaping != nullptr) && (escaping->getTLSKind() == clang::VarDecl::TLS_None))
            {
                reporter.report("R127", statement->getBeginLoc(),
                                escaping_address_message(escaping->getName(), true));
            }

            return true;
        }

        // The other half, invoked from the chapter-17 VisitBinaryOperator: the address
        // going into an object that is still there afterwards. A static local counts as
        // the destination and never as the source — its own lifetime is the program's.
        //
        // Three destinations outlive an automatic object, and the left operand is read
        // through members and array elements to the object that holds them, so
        // 'gh.p = &y' stores into the static gh exactly as 'gp = &y' does:
        //
        //   * an object with static or thread storage duration;
        //   * the caller's object, written through a pointer parameter the function never
        //     retargets -- '*out = &x', 'out->m = &x', 'out[ i ] = &x'. Whatever the
        //     caller passed existed before this call began, so it outlives everything
        //     the call declares, whether it is static, on the heap or the caller's own
        //     local. A parameter the body assigns may by then point at a local of this
        //     function, and is not asked about;
        //   * an automatic object declared in an ENCLOSING block. The address of an
        //     object declared in a nested block, stored in one declared outside it,
        //     survives the block that ends the object's life. Two objects of the same
        //     block die together, so the comparison is the depth of the scopes they were
        //     declared in -- the one R343 makes for C++, where the standard says so in
        //     as many words; a parameter counts as declared in the function's body. C's
        //     rule asks about lifetime rather than scope, so a block that cannot be left
        //     while the destination is still there is passed over (outlives_block).
        //
        // An address stored and then overwritten before the object dies is reported all
        // the same: the rule is about the copy being made, which is how the standard's own
        // example of a static pointer given a local's address is non-compliant with
        // nothing reading the pointer afterwards.
        void RuleVisitor::check_escaping_address(clang::BinaryOperator* op)
        {
            if (op->getOpcode() != clang::BO_Assign)
            {
                return;
            }

            const clang::VarDecl* escaping = addressed_automatic_object(op->getRHS());
            if (escaping == nullptr)
            {
                return;
            }

            const bool thread_source = escaping->getTLSKind() != clang::VarDecl::TLS_None;
            const clang::VarDecl* destination = stored_object_of(op->getLHS());

            // The caller's object and a static one outlive the call, so what the message
            // has to say is when the SOURCE ends: with the call, or earlier, with the
            // block that declares it.
            const std::string outlived_message =
                declared_for_whole_call(escaping)
                    ? escaping_address_message(escaping->getName(), false)
                    : escaping_scoped_address_message(escaping->getName());

            if (destination == nullptr)
            {
                // Through a pointer: only the parameter form says whose object it is,
                // and only an automatic source is certain to die before the caller's.
                if (!thread_source && stores_through_parameter(op->getLHS()))
                {
                    reporter.report("R127", op->getOperatorLoc(), outlived_message);
                }
                return;
            }

            const bool static_destination =
                !destination->hasLocalStorage() &&
                (destination->getTLSKind() == clang::VarDecl::TLS_None);

            if (thread_source)
            {
                if (static_destination)
                {
                    reporter.report("R127", op->getOperatorLoc(),
                                    escaping_thread_address_message(escaping->getName()));
                }
                return; // a thread-local or automatic destination dies no later
            }

            if (!destination->hasLocalStorage())
            {
                reporter.report("R127", op->getOperatorLoc(), outlived_message);
                return;
            }

            const uint32_t destination_depth = depth_of(destination);
            const uint32_t source_depth      = depth_of(escaping);

            if ((destination_depth == 0U) || (source_depth == 0U) ||
                (destination_depth >= source_depth))
            {
                return; // the same block, or a narrower one: they die together
            }

            // musl's barrier writes 'inst = &new_inst' in a block that ends 'return
            // PTHREAD_BARRIER_SERIAL_THREAD;', and nothing then outlives new_inst: the
            // function's own objects end at the same return. C++'s rule decides this by
            // scope alone; C's asks whether the copy persists, and there it does not.
            if (!outlives_block(escaping, destination))
            {
                return;
            }

            reporter.report("R127", op->getOperatorLoc(),
                            escaping_block_address_message(escaping->getName()));
        }

        // Whether an address stored in 'destination' is still there once 'source' -- an
        // object of a block nested inside the destination's scope -- has ceased to exist.
        // The block is left in one of two ways, and both are asked about:
        //
        //   * by COMPLETING it, which reaches the statement after it with the destination
        //     alive -- unless no path completes it (ends_abruptly: a return, a call to a
        //     function that does not return, an endless loop, an if and its else or a
        //     switch with a default that each end so), or completing it runs straight off
        //     the end of the destination's own scope, which ends the destination too
        //     (completion_ends_scope);
        //   * by a JUMP: a goto whose label is outside the block, or a break or continue
        //     no loop or switch inside it takes (BlockExitFinder). A jump that leaves the
        //     destination's scope as well -- a break out of the loop whose body declares
        //     the destination -- ends the two together.
        //
        // The source must be declared by a statement of a compound block and the
        // destination somewhere its scope can be named; anything else answers yes, which
        // is the finding the depth comparison already made.
        bool RuleVisitor::outlives_block(const clang::VarDecl* source,
                                         const clang::VarDecl* destination) const
        {
            const clang::Stmt* source_statement = declaring_statement_of(source);
            const clang::Stmt* scope            = scope_of(destination);
            const auto*        block            = llvm::dyn_cast_or_null<clang::CompoundStmt>(
                (source_statement != nullptr) ? parent_statement_of(source_statement)
                                              : nullptr);

            if ((block == nullptr) || (scope == nullptr))
            {
                return true;
            }

            if (!ends_abruptly(block) && !completion_ends_scope(block, scope))
            {
                return true;
            }

            BlockExitFinder finder;

            for (const clang::Stmt* inner : block->body())
            {
                finder.TraverseStmt(const_cast<clang::Stmt*>(inner));
            }

            const clang::Stmt* destination_statement = declaring_statement_of(destination);

            for (const clang::Stmt* jump : finder.exits)
            {
                if (jump_keeps_destination(jump, block, scope, destination_statement))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether control can never reach the point just after a statement: every path
        // through it returns, jumps, calls a function that does not return or loops
        // forever. Where a jump lands is not this function's question -- it only says the
        // statement is not completed by running out of its end.
        //
        // A compound statement ends so when its last reachable part does: a label, or a
        // case or default label, may be reached by a jump or by the switch, so what
        // follows one counts whatever went before it. An if needs an else, and a switch
        // a default and no break of its own, or some path runs past it. The leaves --
        // jumps, a call to a noreturn function, a loop with a constant-true condition and
        // no break -- are completes_normally's, which Rule 16.3 asks the same of.
        bool RuleVisitor::ends_abruptly(const clang::Stmt* statement) const
        {
            if (statement == nullptr)
            {
                return false;
            }

            if (const auto* compound = llvm::dyn_cast<clang::CompoundStmt>(statement))
            {
                bool abrupt = false;

                for (const clang::Stmt* child : compound->body())
                {
                    if (llvm::isa<clang::LabelStmt>(child) ||
                        llvm::isa<clang::SwitchCase>(child))
                    {
                        abrupt = false;
                    }

                    if (ends_abruptly(child))
                    {
                        abrupt = true;
                    }
                }

                return abrupt;
            }

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement))
            {
                return (branch->getElse() != nullptr) && ends_abruptly(branch->getThen()) &&
                       ends_abruptly(branch->getElse());
            }

            if (const auto* label = llvm::dyn_cast<clang::LabelStmt>(statement))
            {
                return ends_abruptly(label->getSubStmt());
            }

            if (const auto* label = llvm::dyn_cast<clang::SwitchCase>(statement))
            {
                return ends_abruptly(label->getSubStmt());
            }

            if (const auto* attributed = llvm::dyn_cast<clang::AttributedStmt>(statement))
            {
                return ends_abruptly(attributed->getSubStmt());
            }

            if (const auto* choice = llvm::dyn_cast<clang::SwitchStmt>(statement))
            {
                bool                     has_default = false;
                const clang::SwitchCase* entry       = choice->getSwitchCaseList();

                while (entry != nullptr)
                {
                    if (llvm::isa<clang::DefaultStmt>(entry))
                    {
                        has_default = true;
                    }
                    entry = entry->getNextSwitchCase();
                }

                if (!has_default || (choice->getBody() == nullptr))
                {
                    return false; // a value no label names runs past the switch
                }

                BoundBreakCounter breaks;
                breaks.TraverseStmt(const_cast<clang::Stmt*>(choice->getBody()));

                return (breaks.count == 0U) && ends_abruptly(choice->getBody());
            }

            return !completes_normally(statement);
        }

        // Whether completing a statement runs straight off the end of 'scope' -- each
        // statement on the way out the last of its block, or a branch, a label or a
        // switch body that completes with it -- so that nothing is evaluated between
        // the end of the statement and the end of the scope. A loop goes round again,
        // and anything this does not recognise is taken as running on.
        bool RuleVisitor::completion_ends_scope(const clang::Stmt* statement,
                                                const clang::Stmt* scope) const
        {
            const clang::Stmt* current = statement;
            const clang::Stmt* parent  = nullptr;

            for (;;)
            {
                parent = parent_statement_of(current);
                if (parent == nullptr)
                {
                    return false;
                }

                if (const auto* compound = llvm::dyn_cast<clang::CompoundStmt>(parent))
                {
                    if (compound->body_back() != current)
                    {
                        return false; // something follows, with the destination alive
                    }

                    if (compound == scope)
                    {
                        return true;
                    }
                }
                else if (!llvm::isa<clang::IfStmt>(parent) &&
                         !llvm::isa<clang::LabelStmt>(parent) &&
                         !llvm::isa<clang::SwitchCase>(parent) &&
                         !llvm::isa<clang::AttributedStmt>(parent) &&
                         !llvm::isa<clang::SwitchStmt>(parent))
                {
                    return false;
                }

                current = parent;
            }
        }

        // Whether a jump out of the source's block lands where the destination is still
        // alive. A goto whose label lies inside the block does not leave it, and one
        // whose label lies outside the destination's scope ends both. A break leaves the
        // loop or switch it belongs to, and a continue ends one pass through its loop's
        // body: either ends the destination too when the destination is declared there.
        // A computed goto may land anywhere.
        bool RuleVisitor::jump_keeps_destination(const clang::Stmt* jump,
                                                 const clang::Stmt* block,
                                                 const clang::Stmt* scope,
                                                 const clang::Stmt* destination) const
        {
            if (const auto* go = llvm::dyn_cast<clang::GotoStmt>(jump))
            {
                const clang::LabelStmt* label =
                    (go->getLabel() != nullptr) ? go->getLabel()->getStmt() : nullptr;
                if (label == nullptr)
                {
                    return true;
                }

                if (statement_within(label, block))
                {
                    return false;
                }

                return statement_within(label, scope);
            }

            const bool continues = llvm::isa<clang::ContinueStmt>(jump);
            if (!continues && !llvm::isa<clang::BreakStmt>(jump))
            {
                return true;
            }

            const clang::Stmt* target = enclosing_jump_target(block, continues);
            if ((target == nullptr) || (destination == nullptr))
            {
                return true; // a parameter outlives every loop in its function
            }

            const clang::Stmt* left = target;
            if (continues)
            {
                if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(target))
                {
                    left = loop->getBody();
                }
                else if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(target))
                {
                    left = loop->getBody();
                }
                else if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(target))
                {
                    left = loop->getBody();
                }
                else if (const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(target))
                {
                    left = loop->getBody();
                }
            }

            return !statement_within(destination, left);
        }

        // The loop -- or, for a break, the loop or switch -- that a jump leaving a
        // statement belongs to: the nearest one around it.
        const clang::Stmt* RuleVisitor::enclosing_jump_target(const clang::Stmt* statement,
                                                              bool loops_only) const
        {
            const clang::Stmt* current = parent_statement_of(statement);
            bool               loop    = false;

            while (current != nullptr)
            {
                loop = llvm::isa<clang::ForStmt>(current) ||
                       llvm::isa<clang::WhileStmt>(current) ||
                       llvm::isa<clang::DoStmt>(current) ||
                       llvm::isa<clang::CXXForRangeStmt>(current);

                if (loop || (!loops_only && llvm::isa<clang::SwitchStmt>(current)))
                {
                    return current;
                }

                current = parent_statement_of(current);
            }

            return nullptr;
        }

        // The declaration statement that declares a local object, or null for a
        // parameter and for anything declared another way.
        const clang::Stmt*
        RuleVisitor::declaring_statement_of(const clang::VarDecl* variable) const
        {
            const clang::DynTypedNodeList declarations = context.getParents(*variable);
            if (declarations.empty())
            {
                return nullptr;
            }

            return declarations[0].get<clang::DeclStmt>();
        }

        // The statement an automatic object lives for: the block, or the for statement,
        // that declares it -- or, for a parameter, the body of its function.
        const clang::Stmt* RuleVisitor::scope_of(const clang::VarDecl* variable) const
        {
            if (llvm::isa<clang::ParmVarDecl>(variable))
            {
                const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                    variable->getParentFunctionOrMethod());

                return (function != nullptr) ? function->getBody() : nullptr;
            }

            const clang::Stmt* statement = declaring_statement_of(variable);

            return (statement != nullptr) ? parent_statement_of(statement) : nullptr;
        }

        // Whether one statement is part of another, or is that statement.
        bool RuleVisitor::statement_within(const clang::Stmt* inner,
                                           const clang::Stmt* outer) const
        {
            const clang::Stmt* current = inner;

            while (current != nullptr)
            {
                if (current == outer)
                {
                    return true;
                }

                current = parent_statement_of(current);
            }

            return false;
        }

        // Whether an automatic object lives as long as the call that declares it: a
        // parameter, or an object of the function body's own block. Any other is the
        // object of a nested block, and ends when that block does.
        bool RuleVisitor::declared_for_whole_call(const clang::VarDecl* variable) const
        {
            if (llvm::isa<clang::ParmVarDecl>(variable))
            {
                return true;
            }

            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt* scope = scope_of(variable);

            return (function != nullptr) && (scope != nullptr) &&
                   (scope == function->getBody());
        }

        // The object an lvalue stores into, read through '.' members and through the
        // elements of an array -- 'gh.p' and 'table[ 2 ]' store into gh and table -- or
        // null where the store goes through a pointer, whose target is not visible from
        // here. A reference is a pointer by another spelling and stops the walk too.
        const clang::VarDecl* RuleVisitor::stored_object_of(const clang::Expr* lvalue)
        {
            const clang::Expr* current = lvalue;
            const clang::Expr* base    = nullptr;

            for (;;)
            {
                current = current->IgnoreParenImpCasts();

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    if (member->isArrow())
                    {
                        return nullptr;
                    }
                    current = member->getBase();
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                {
                    base = element->getBase()->IgnoreParenImpCasts();
                    if (!base->getType()->isArrayType())
                    {
                        return nullptr;
                    }
                    current = base;
                    continue;
                }

                break;
            }

            const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(current);
            if (ref == nullptr)
            {
                return nullptr;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
            if ((variable == nullptr) || variable->getType()->isReferenceType())
            {
                return nullptr;
            }

            return variable;
        }

        // Whether an lvalue writes into the caller's object through a pointer parameter:
        // '*p', 'p->m' or 'p[ i ]', each perhaps the start of a longer chain of members
        // and elements, with p a parameter the function never assigns, never takes the
        // address of and never binds a reference to -- the test the chapter's origin
        // tracer applies to a local pointer.
        bool RuleVisitor::stores_through_parameter(const clang::Expr* lvalue)
        {
            const clang::Expr* current = lvalue;
            const clang::Expr* pointer = nullptr;
            const clang::Expr* base    = nullptr;

            for (;;)
            {
                current = current->IgnoreParenImpCasts();

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    if (member->isArrow())
                    {
                        pointer = member->getBase();
                        break;
                    }
                    current = member->getBase();
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                {
                    base = element->getBase()->IgnoreParenImpCasts();
                    if (!base->getType()->isArrayType())
                    {
                        pointer = element->getBase();
                        break;
                    }
                    current = base;
                    continue;
                }

                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(current))
                {
                    if (unary->getOpcode() == clang::UO_Deref)
                    {
                        pointer = unary->getSubExpr();
                    }
                }

                break;
            }

            if (pointer == nullptr)
            {
                return false;
            }

            const auto* ref =
                llvm::dyn_cast<clang::DeclRefExpr>(pointer->IgnoreParenImpCasts());
            if (ref == nullptr)
            {
                return false;
            }

            const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(ref->getDecl());
            if ((parameter == nullptr) || !parameter->getType()->isPointerType() ||
                parameter->getType().isVolatileQualified())
            {
                return false;
            }

            return never_retargeted(parameter);
        }

        // R343 · MISRA C++:2023 Rule 6.8.3 — an assignment must not put the address of
        // an automatic object into an object that outlives it. Once the object's
        // lifetime ends the stored address is indeterminate, and any use of it is
        // undefined — including the use that merely reads it back.
        //
        // The companion to R342: that rule catches the address leaving on a return,
        // this one catches it being stored somewhere that is still there afterwards.
        // Together they are the two decidable slices of the lifetime problem, with the
        // undecidable remainder left to Rule 6.8.1.
        //
        // Two things separate it from MISRA C Rule 18.6, whose assignment half sits
        // directly above and is the reason this is not a twin.
        //
        // First, **the destination need not be static**. C Rule 18.6 asks whether the
        // address is stored where it outlives the object, and R127 asks that of an
        // automatic destination too since 2026-10-16 -- but by lifetime, so a block that
        // cannot be left while the destination lives is passed over. Rule 6.8.3 decides
        // it by scope: a destination that is *itself* automatic outlives the source when
        // it was declared in an enclosing scope, and the standard's own non-compliant
        // example is exactly that — a pointer declared in a function and assigned the
        // address of a local declared in a nested block.
        //
        // Second, the standard says how to decide it: **two objects with automatic
        // storage duration declared in the same scope are considered to have the same
        // lifetime.** So the comparison is scope depth, and chapter 5's traversal
        // already maintains one — the scope stack Rule 5.3 pushes for every function,
        // block and for-statement. Recording the depth as each object is declared costs
        // nothing and answers this rule exactly.
        //
        // Parameters are recorded one level deeper than the scope they are pushed into,
        // because the standard puts them in the same scope as the function body: a
        // parameter and a body-level local die together, so assigning one the address
        // of the other is not this rule's concern.
        void RuleVisitor::check_cpp_escaping_address(const clang::BinaryOperator* op)
        {
            if (!analysing_cpp() || (op->getOpcode() != clang::BO_Assign))
            {
                return;
            }

            const clang::VarDecl* source = addressed_automatic_object(op->getRHS());
            if (!has_automatic_storage(source))
            {
                return;
            }

            // The object the left operand stores into, read through members and array
            // elements. Until 2026-10-17 only a variable named outright was asked, so
            // '*out = &x', 'this->m = &x', 'g.p = &x' and 's.p = &x' with s declared
            // further out all went unreported, although each object plainly outlives x:
            //
            //   * *this, written or implicit, exists before the member function is called
            //     and after it returns, and so outlives everything the call declares;
            //   * the caller's object, reached through a pointer parameter the function
            //     never retargets (stores_through_parameter, as for C's Rule 18.6) or
            //     through a reference parameter, existed before the call;
            //   * a variable at the root of the chain is judged as a variable named
            //     outright is. A local reference is not followed to what it is bound to.
            bool                  into_this   = false;
            const clang::VarDecl* destination = stored_root_of(op->getLHS(), into_this);

            if (!into_this && (destination == nullptr))
            {
                if (!stores_through_parameter(op->getLHS()))
                {
                    return; // through some other pointer: whose lifetime is not visible
                }
            }
            else if (!into_this && destination->getType()->isReferenceType())
            {
                if (!llvm::isa<clang::ParmVarDecl>(destination))
                {
                    return;
                }
            }
            else if (!into_this && has_automatic_storage(destination))
            {
                const uint32_t destination_depth = depth_of(destination);
                const uint32_t source_depth      = depth_of(source);

                if ((destination_depth == 0U) || (source_depth == 0U) ||
                    (destination_depth >= source_depth))
                {
                    return; // same scope or narrower: they die together, or the
                            // destination dies first
                }
            }

            reporter.report("R343", op->getOperatorLoc(),
                            "This stores the address of '" + source->getName().str() +
                                "' in an object that is still there after it has been "
                                "destroyed. From that moment the stored address is "
                                "indeterminate, and any use of it — including reading it "
                                "back — is undefined.");
        }

        // The variable at the root of the object an lvalue stores into, read through '.'
        // and '->' members and the elements of arrays, for Rule 6.8.3. Unlike
        // stored_object_of a reference root is kept -- the caller decides what it means --
        // and a chain that starts at '*this', through 'this->', an implicit member or
        // '(*this).', sets 'into_this'. A static data member is its own root, however it
        // is reached. Any other pointer on the way answers null.
        const clang::VarDecl* RuleVisitor::stored_root_of(const clang::Expr* lvalue,
                                                          bool&              into_this)
        {
            const clang::Expr* current = lvalue;
            const clang::Expr* base    = nullptr;

            into_this = false;
            for (;;)
            {
                current = current->IgnoreParenImpCasts();

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    if (const auto* held =
                            llvm::dyn_cast<clang::VarDecl>(member->getMemberDecl()))
                    {
                        return held; // a static data member
                    }

                    base = member->getBase()->IgnoreParenImpCasts();
                    if (member->isArrow())
                    {
                        into_this = llvm::isa<clang::CXXThisExpr>(base);
                        return nullptr;
                    }

                    current = base;
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                {
                    base = element->getBase()->IgnoreParenImpCasts();
                    if (!base->getType()->isArrayType())
                    {
                        return nullptr;
                    }
                    current = base;
                    continue;
                }

                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(current))
                {
                    into_this = (unary->getOpcode() == clang::UO_Deref) &&
                                llvm::isa<clang::CXXThisExpr>(
                                    unary->getSubExpr()->IgnoreParenImpCasts()) &&
                                (current != lvalue->IgnoreParenImpCasts());
                    return nullptr;
                }

                break;
            }

            const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(current);

            return (ref == nullptr) ? nullptr : llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
        }

        // The scope depth an object was declared at, or zero where it was not recorded.
        // Zero is the safe answer: it suppresses the comparison rather than guessing at
        // one, which keeps a construct the traversal has not seen from manufacturing a
        // finding.
        uint32_t RuleVisitor::depth_of(const clang::VarDecl* variable) const
        {
            const std::unordered_map<const clang::VarDecl*, uint32_t>::const_iterator found =
                declaration_depths.find(variable);

            return (found == declaration_depths.end()) ? 0U : found->second;
        }

        // Records where an object was declared, for the rule above and for C's R127,
        // which asks the same question of a block nested in a function. Called as each
        // declaration is visited, when the scope stack still describes the scope the
        // declaration is in.
        void RuleVisitor::note_declaration_depth(const clang::VarDecl* variable)
        {
            if (!variable->hasLocalStorage())
            {
                return;
            }

            const uint32_t depth = static_cast<uint32_t>(scopes.size());

            declaration_depths[variable] =
                llvm::isa<clang::ParmVarDecl>(variable) ? (depth + 1U) : depth;
        }

        // Whether a value, as it is handed on, still carries an address. 'value' is what a
        // return hands back or an assignment stores, its implicit conversions applied, so
        // the address of a local converted to a Boolean -- 'bool f( void) { int32_t x;
        // return &x; }', 'flag = &x' -- has the type of the truth value it became, and no
        // address leaves: neither Rule 18.6 nor Rule 6.8.2 nor 6.8.3 is about it. C++'s
        // R342 read it this way first; C's R127 and C++'s R343, through the function
        // below, since the user's answer of 2026-10-22.
        //
        // A truth value is the one thing turned away, and the test is written that way
        // rather than as "the value is a pointer": a store into an '_Atomic( int32_t * )'
        // object and a return under 'int32_t *_Atomic' convert the address to the atomic
        // type (CK_NonAtomicToAtomic), which still holds it, and asked as a pointer they
        // went unreported. The '_Atomic' qualifier is looked through, so an '_Atomic
        // _Bool' destination is a truth value as a 'bool' one is. Anything else -- a
        // pointer, an atomic pointer, the integer a conversion C refuses makes of one --
        // is left to the caller, which looks for the address itself.
        bool RuleVisitor::is_address_value(const clang::Expr* value)
        {
            const clang::QualType type =
                (value == nullptr) ? clang::QualType() : value->getType();

            return !type.isNull() && !type.getAtomicUnqualifiedType()->isBooleanType();
        }

        // The automatic object an expression takes the address of, or nullptr.
        //
        // Both spellings count: '&x' written out, and an array that decays to a pointer
        // to its first element. A sub-object counts as its parent — '&s.member' and
        // '&a[i]' are addresses into the same storage — but the walk stops at a pointer
        // dereference, since what a pointer addresses is not visible here. The value
        // must not have become a truth value once its conversions are applied
        // (is_address_value): until 2026-10-22 they were stripped first, and an address
        // converted to a Boolean was reported as though the address itself were returned
        // or stored. An address converted to an '_Atomic' pointer is still one.
        const clang::VarDecl* RuleVisitor::addressed_automatic_object(const clang::Expr* expr)
        {
            if ((expr == nullptr) || !is_address_value(expr))
            {
                return nullptr;
            }

            const clang::Expr* written = expr->IgnoreParenImpCasts();
            const clang::Expr* object  = nullptr;

            if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(written))
            {
                if (op->getOpcode() == clang::UO_AddrOf)
                {
                    object = op->getSubExpr();
                }
            }
            else if (const auto* call = llvm::dyn_cast<clang::CallExpr>(written))
            {
                // std::addressof is '&' that no overloaded operator can intercept, and
                // MISRA C++ Rule 6.8.3 names it beside the operator. C has no such call.
                if ((call->getNumArgs() == 1U) && names_std_function(call, "addressof"))
                {
                    object = call->getArg(0U);
                }
            }
            else
            {
                // An array argument or return value decays to a pointer to its first
                // element, which is the same address by another spelling.
                //
                // The type is asked for with a null check, which C never needs: inside
                // an uninstantiated template Clang leaves some expressions with no type
                // at all, and QualType's operator-> dereferences null rather than saying
                // so. A lambda capturing 'this' in a class template is the shape that
                // found it, and it took the whole analyser down.
                const clang::QualType type = written->getType();

                if (!type.isNull() && type->isArrayType())
                {
                    object = written;
                }
            }

            return designated_automatic_object(object);
        }

        // The automatic object an lvalue designates, or nullptr — the walk shared with
        // the function above, which reaches it after stripping the '&' or the array
        // decay that made an address out of one.
        //
        // A sub-object counts as its parent — 's.member' and 'a[i]' are the same storage
        // — but the walk stops at a pointer dereference, since what a pointer addresses
        // is not visible here.
        //
        // MISRA C++:2023 Rule 6.8.2 needs the walk on its own, because a function that
        // returns a *reference* to a local writes no '&': 'int32_t & f() { int32_t x;
        // return x; }' hands back the same dangling storage with none of the syntax.
        const clang::VarDecl*
        RuleVisitor::designated_automatic_object(const clang::Expr* object)
        {
            const clang::Expr*      base  = nullptr;
            const clang::FieldDecl* field = nullptr;

            if (object == nullptr)
            {
                return nullptr;
            }

            for (;;)
            {
                object = object->IgnoreParenImpCasts();

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(object))
                {
                    // A reference member designates whatever it was bound to, and a static
                    // member named through an object is no part of it: neither is storage
                    // the object holds. C has neither, so this costs a C unit nothing; in
                    // C++ both were reported by R342 and R343 until 2026-10-22.
                    field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());

                    if (member->isArrow() || (field == nullptr) ||
                        field->getType()->isReferenceType())
                    {
                        return nullptr;
                    }
                    object = member->getBase();
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(object))
                {
                    // Only where the base really is an array. Where it is a pointer,
                    // 'p[i]' addresses what p points at rather than p itself, and that
                    // object's lifetime has nothing to do with this function — which is
                    // what '&z[i]' on a pointer parameter is, and it is correct code.
                    base = element->getBase()->IgnoreParenImpCasts();
                    if (!base->getType()->isArrayType())
                    {
                        return nullptr;
                    }

                    object = base;
                    continue;
                }

                break;
            }

            const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(object);
            if (ref == nullptr)
            {
                return nullptr;
            }

            const auto* declaration = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
            if (declaration == nullptr)
            {
                return nullptr;
            }

            // A variable of reference type designates storage that belongs to whoever
            // initialized it, not to this function — 'int32_t & f( int32_t & x) { return
            // x; }' is the standard's own example of code the rule does not apply to. C
            // has no such variable, so this guard costs a C unit nothing and is the
            // difference between a finding and a false positive on a C++ one.
            if (declaration->getType()->isReferenceType())
            {
                return nullptr;
            }

            const bool thread_local_object =
                declaration->getTLSKind() != clang::VarDecl::TLS_None;

            return (declaration->hasLocalStorage() || thread_local_object) ? declaration
                                                                           : nullptr;
        }

        std::string RuleVisitor::escaping_address_message(llvm::StringRef name, bool returned)
        {
            return "The address of '" + name.str() + "' is " +
                   (returned ? "returned to the caller"
                             : "stored where it outlives the object") +
                   ", but '" + name.str() +
                   "' ceases to exist when this function does. The address is "
                   "indeterminate from that point, and reading it back is undefined.";
        }

        std::string RuleVisitor::escaping_block_address_message(llvm::StringRef name)
        {
            return "The address of '" + name.str() +
                   "' is stored in an object declared outside the block that declares '" +
                   name.str() + "', so the copy is still there when the block ends and '" +
                   name.str() +
                   "' ceases to exist. The address is indeterminate from that point, and "
                   "reading it back is undefined.";
        }

        std::string RuleVisitor::escaping_scoped_address_message(llvm::StringRef name)
        {
            return "The address of '" + name.str() +
                   "' is stored where it outlives the object, but '" + name.str() +
                   "' ceases to exist when the block that declares it ends. The address is "
                   "indeterminate from that point, and reading it back is undefined.";
        }

        std::string RuleVisitor::escaping_thread_address_message(llvm::StringRef name)
        {
            return "The address of the thread-local '" + name.str() +
                   "' is stored in an object with static storage duration, which is still "
                   "there when the thread ends and '" +
                   name.str() +
                   "' ceases to exist. The address is indeterminate from that point, and "
                   "reading it back is undefined.";
        }

        // R128 · MISRA C:2025 Rule 18.7 — a structure must not end in an array with no
        // size of its own.
        //
        // The record's own last member is what settles this, not
        // RecordDecl::hasFlexibleArrayMember(): that answer propagates through member
        // types, so a union holding a structure that ends in a flexible array member
        // reports true as well. Such a union declares no flexible array member itself —
        // the structure does, and is flagged at its own declaration — so counting it
        // would report one defect twice, the second time at a declaration that cannot
        // be fixed.
        bool RuleVisitor::VisitRecordDecl(clang::RecordDecl* decl)
        {
            // Dir 1.2: R202 — a packed, aligned or sectioned record is a vendor
            // attribute on the definition itself.
            check_language_extensions(decl);

            // Chapter 1: R047 (1.1) — the guaranteed number of members, and how deeply
            // definitions of them may nest.
            check_record_limits(decl);

            // Chapter 19: R133 (19.2) — a union declaration: its definition, or a
            // forward declaration of one this unit never defines.
            check_union_declared(decl);

            if (!decl->isThisDeclarationADefinition())
            {
                return true;
            }

            const clang::FieldDecl* last = nullptr;
            for (const clang::FieldDecl* field : decl->fields())
            {
                last = field;
            }

            if ((last != nullptr) && last->getType()->isIncompleteArrayType())
            {
                reporter.report("R128", last->getLocation(), flexible_array_message());
            }

            // Chapter 5: R064 (5.2) — every structure and union has a member name space
            // of its own, so its members are compared here rather than in a scope.
            check_distinct_members(decl);

            return true;
        }

        // A structure or union member is a declaration too, and the same shape rules
        // apply to it.
        bool RuleVisitor::VisitFieldDecl(clang::FieldDecl* decl)
        {
            // R352 (C++ 7.0.6) — a default member initializer initializes the member
            // (rules_cpp_assignment.cpp).
            check_member_default_conversion(decl);

            // Directives: R202 (Dir 1.2) and R208 (Dir 4.8) — a member is a declared
            // type like any other, and may carry a vendor attribute of its own.
            check_language_extensions(decl);
            check_zero_length_array(decl->getType(), decl->getLocation());
            note_record_type(decl->getType(), decl->getLocation());
            check_basic_numeric_type(decl, decl->getType(), decl->getLocation());

            // Chapter 8: R082 (8.1) — a member whose type was left out. A field is not a
            // DeclaratorDecl route this check had, and such a member is
            // non-compliant.
            check_implicit_type(decl);
            check_pointer_nesting(decl->getType(), decl->getLocation());
            check_variable_length_array(decl->getType(), decl->getLocation());

            // Chapter 8: R031 (8.14) and R034 (8.2) — a member's type is written like any
            // other declarator's, and both rules had stopped at objects.
            check_declared_type_restrict(decl, decl->getType());
            check_declarator_function_types(decl);

            // Chapter 6: the bit-field rules, for which a member is the only place they
            // can apply.
            if (decl->isBitField())
            {
                check_bitfield_type(decl);
                check_single_bit_signed(decl);
                check_bitfield_in_union(decl);

                // R404 · MISRA C++:2023 Rule 12.2.1 advises against declaring a
                // bit-field at all, which C does not; the gate keeps it off C units.
                // R405 (12.2.2) then asks whether its type states a width and a
                // signedness — a different set from C's Rule 6.1, hence its own check.
                check_bitfield_declared(decl);
                check_cpp_bitfield_type(decl);
            }

            return true;
        }

        // R126 · MISRA C:2025 Rule 18.5 — no more than two pointer declarators applied
        // consecutively to a type. "Consecutively" is what makes a function returning a
        // pointer (int *(*f)(void)) acceptable: the two pointers are separated by the
        // function type, so neither run exceeds the limit. A typedef is counted as the
        // type it stands for, which the rule requires, so nesting cannot be hidden
        // behind a name — hence the walk over the canonical type.
        void RuleVisitor::check_pointer_nesting(clang::QualType       type,
                                                clang::SourceLocation location)
        {
            if (type.isNull())
            {
                return;
            }

            clang::QualType current = type.getCanonicalType();
            uint32_t        run     = 0U;

            for (;;)
            {
                if (current->isPointerType())
                {
                    ++run;
                    if (run > 2U)
                    {
                        reporter.report(twin("R126", "R400"), location,
                                        pointer_nesting_message());
                        return;
                    }
                    current = current->getPointeeType();
                }
                else if (const clang::ArrayType* array = context.getAsArrayType(current))
                {
                    // An array of pointers starts a fresh run: the array declarator
                    // separates it from anything the array itself is reached through.
                    run     = 0U;
                    current = array->getElementType();
                }
                else if (const auto* function = current->getAs<clang::FunctionType>())
                {
                    run     = 0U;
                    current = function->getReturnType();
                }
                else
                {
                    return;
                }
            }
        }

        // R129 · MISRA C:2025 Rule 18.8 — an array size must be a constant expression.
        // A parameter written as an array decays to a pointer, so the type as declared
        // is what has to be examined; that is what the caller passes in.
        void RuleVisitor::check_variable_length_array(clang::QualType       type,
                                                      clang::SourceLocation location)
        {
            if (!type.isNull() && (context.getAsVariableArrayType(type) != nullptr))
            {
                reporter.report("R129", location, variable_length_array_message());
            }
        }

        // R131 · MISRA C:2025 Rule 18.10 — a pointer must not address an array whose
        // size is not a constant expression. Two such pointers are compatible only if
        // the sizes match, which cannot be established before the program runs, so
        // using one where the other is expected is undefined. Mandatory.
        //
        // The walk steps through array declarators as well as pointers: an array of
        // pointers to a variable-length array declares such pointers as plainly as one
        // pointer does. A parameter is asked about with its ADJUSTED type, which is the
        // caller's: 'uint16_t a[ m ][ n ]' is rewritten to a pointer to 'uint16_t[ n ]',
        // which is what the amplification means by an array of arrays being a pointer to
        // an array -- while 'uint16_t a[ n ]' becomes a pointer to uint16_t, and is not.
        // Until 2026-10-16 the parameter was read as written, and the first went
        // unreported.
        void RuleVisitor::check_pointer_to_vla(clang::QualType       type,
                                               clang::SourceLocation location)
        {
            if (type.isNull())
            {
                return;
            }

            clang::QualType current = type.getCanonicalType();

            for (;;)
            {
                if (current->isPointerType())
                {
                    current = current->getPointeeType();
                    if (context.getAsVariableArrayType(current) != nullptr)
                    {
                        reporter.report("R131", location, pointer_to_vla_message());
                        return;
                    }
                }
                else if (const clang::ArrayType* array = context.getAsArrayType(current))
                {
                    current = array->getElementType();
                }
                else
                {
                    return;
                }
            }
        }

        std::string RuleVisitor::flexible_array_message()
        {
            return "This structure ends in an array with no size of its own; sizeof "
                   "then measures only the members before it and assignment copies none "
                   "of the array — give the member a size, or carry the elements "
                   "separately.";
        }

        std::string RuleVisitor::pointer_nesting_message()
        {
            return "More than two pointer declarators are applied consecutively here; "
                   "beyond that it is very hard to keep straight what the declaration "
                   "means and which level an expression dereferences. A typedef counts "
                   "as the type it stands for.";
        }

        std::string RuleVisitor::variable_length_array_message()
        {
            return "This array's size is not a constant expression, so the storage it "
                   "needs cannot be established before the program runs, and a size "
                   "that turns out to be zero or negative is undefined with nothing to "
                   "report it.";
        }

        std::string RuleVisitor::pointer_to_vla_message()
        {
            return "This is a pointer to an array whose size is not a constant "
                   "expression; two such pointers are compatible only if the sizes are "
                   "equal, which cannot be checked before the program runs.";
        }

        // R125 · MISRA C:2025 Rule 18.4 — the +, -, += and -= operators must not be
        // applied to a pointer. Subscript syntax says which array is addressed and by
        // how much; an explicitly advanced pointer says neither, and is the easier of
        // the two to walk off the end of the object under review.
        //
        // Only these four operators are in scope. Increment and decrement are not
        // named by the rule and are left alone, as is the subscript operator itself
        // (an ArraySubscriptExpr, which never reaches this method). The rule's own
        // exception is pointer minus pointer, which yields a count rather than an
        // address and is governed by Rule 18.2 instead.
        void RuleVisitor::check_pointer_arithmetic(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();
            if (kind != clang::BO_Add && kind != clang::BO_Sub && kind != clang::BO_AddAssign &&
                kind != clang::BO_SubAssign)
            {
                return;
            }

            // The operand types are taken after implicit conversion, so an array that
            // decays to a pointer at the operator is treated as the pointer it becomes.
            const bool left_is_pointer  = op->getLHS()->getType()->isPointerType();
            const bool right_is_pointer = op->getRHS()->getType()->isPointerType();

            if (!left_is_pointer && !right_is_pointer)
            {
                return;
            }

            if (kind == clang::BO_Sub && left_is_pointer && right_is_pointer)
            {
                return; // pointer difference — the rule's exception
            }

            report_at_use("R125", op->getOperatorLoc(), pointer_arithmetic_operator_message());
        }

        // R130 · MISRA C:2025 Rule 18.9 — an object with temporary lifetime must not
        // undergo array-to-pointer conversion. An array can be a member of a structure,
        // and so part of the result *value* of an expression — the array returned inside
        // a structure by a function, for instance. Arrays convert to a pointer to their
        // first element whenever they are used, which makes it possible to hold a pointer
        // into storage that has no persistent existence; the pointer expires almost at
        // once, and writing through it is undefined.
        //
        // Clang marks exactly this: the array member of a non-lvalue structure is an
        // *xvalue*, where the same member of a real object is an lvalue. The rule's own
        // exception is the array being the immediate operand of a subscript, so a decay
        // feeding a subscript is left alone — unless that subscript is then used as a
        // modifiable lvalue, which the rule forbids separately.
        void RuleVisitor::check_temporary_array_decay(clang::CastExpr* cast)
        {
            if (cast->getCastKind() != clang::CK_ArrayToPointerDecay)
            {
                return;
            }

            const clang::Expr* source = cast->getSubExpr();
            if ((source == nullptr) || !source->isXValue())
            {
                return;
            }

            const clang::ArraySubscriptExpr* subscript = enclosing_subscript(cast);
            if (subscript == nullptr)
            {
                reporter.report("R130", cast->getExprLoc(), temporary_array_message());
                return;
            }

            if (is_modified(subscript))
            {
                reporter.report("R130", cast->getExprLoc(), temporary_array_modified_message());
            }
        }

        // The subscript expression this decay is the base of, if that is what holds it.
        const clang::ArraySubscriptExpr*
        RuleVisitor::enclosing_subscript(const clang::Expr* expr)
        {
            const auto parents = context.getParents(*expr);
            if (parents.empty())
            {
                return nullptr;
            }

            const auto* subscript = parents[0].get<clang::ArraySubscriptExpr>();
            if ((subscript != nullptr) && (subscript->getBase() == expr))
            {
                return subscript;
            }

            return nullptr;
        }

        // Whether an expression is written to: assigned, or incremented or decremented.
        bool RuleVisitor::is_modified(const clang::Expr* expr)
        {
            const auto parents = context.getParents(*expr);
            if (parents.empty())
            {
                return false;
            }

            if (const auto* assignment = parents[0].get<clang::BinaryOperator>())
            {
                return assignment->isAssignmentOp() && (assignment->getLHS() == expr);
            }
            if (const auto* unary = parents[0].get<clang::UnaryOperator>())
            {
                return unary->isIncrementDecrementOp();
            }

            return false;
        }

        std::string RuleVisitor::temporary_array_message()
        {
            return "This takes a pointer into an array that is part of a value rather than "
                   "of a declared object, so the storage it addresses has temporary "
                   "lifetime and the pointer expires almost immediately. Copy the value "
                   "into an object of your own first.";
        }

        std::string RuleVisitor::temporary_array_modified_message()
        {
            return "This writes through a subscript of an array that is part of a value "
                   "rather than of a declared object; the storage has temporary lifetime, "
                   "so modifying it is undefined and the result is discarded.";
        }

        std::string RuleVisitor::pointer_arithmetic_operator_message()
        {
            return "This applies '+', '-', '+=' or '-=' to a pointer. Subscript syntax "
                   "(p[n]) states which object is addressed and by how much, and is the "
                   "easier form to check by review; an explicitly advanced pointer is "
                   "not.";
        }

        // The declared array an expression names, and how many elements it has. Only an
        // array whose size the declaration states is any use here: a parameter written
        // as an array is rewritten to a pointer and carries no size, and an incomplete
        // array has none to carry.
        const clang::ConstantArrayType*
        RuleVisitor::declared_array_of(const clang::Expr* expr, clang::ASTContext& context)
        {
            const clang::Expr* inner     = expr->IgnoreParenImpCasts();
            const auto*        reference = llvm::dyn_cast<clang::DeclRefExpr>(inner);

            if (reference == nullptr)
            {
                return nullptr;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
            if ((variable == nullptr) || llvm::isa<clang::ParmVarDecl>(variable))
            {
                return nullptr;
            }

            return context.getAsConstantArrayType(variable->getType());
        }

        // How many elements the array an expression addresses has, where the source
        // states it -- or nothing. Four kinds of expression have a bound that is a fact:
        //
        //   * a declared array;
        //   * a subscript chain rooted at one of these. 'a2[ 3 ][ 1 ]' is two arrays, and
        //     the standard's own example counts them out: one of five elements, each of
        //     them an array of two. The inner subscript's base is the outer subscript,
        //     whose type states the inner bound;
        //   * an array MEMBER (member_array_bound). Each member is an object in its own
        //     right, so an index past a member's end is outside the array however much
        //     of the structure follows it;
        //   * '&x', for an object x that is not an array. Pointer arithmetic treats such
        //     an object as an array of one element, so '( &x )[ 2 ]' and '&x + 2' are
        //     outside it. A pointer given that address and moved later is another matter:
        //     what it holds by then needs its value followed, which is not done.
        //
        // **The chain must be rooted at one of these, and that restriction is most of
        // this function.** Reading a bound off any expression that happens to have array
        // type would take the placeholder bound of a trailing 'char x[ 1 ]' as a fact --
        // see member_array_bound for when a member's bound is trusted.
        //
        // A parameter is out of reach and stays excluded: its array type decayed to a
        // pointer before anyone could read a bound off it, so an index into it is
        // compliant or not according to what the caller passed, which this unit cannot
        // know. An explicit cast leaves the walk too: an object seen through a character
        // pointer is an array of as many bytes as it has, a bound this does not compute.
        std::optional<uint64_t> RuleVisitor::elements_behind(const clang::Expr* expr) const
        {
            const clang::ConstantArrayType* named = declared_array_of(expr, context);
            if (named != nullptr)
            {
                return named->getSize().getZExtValue();
            }

            const clang::Expr* inner = expr->IgnoreParenImpCasts();

            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(inner))
            {
                return member_array_bound(member);
            }

            if (const auto* outer = llvm::dyn_cast<clang::ArraySubscriptExpr>(inner))
            {
                const clang::ConstantArrayType* row =
                    context.getAsConstantArrayType(inner->getType());
                if ((row == nullptr) || !elements_behind(outer->getBase()).has_value())
                {
                    return std::nullopt;
                }

                return row->getSize().getZExtValue();
            }

            const auto* address = llvm::dyn_cast<clang::UnaryOperator>(inner);
            if ((address == nullptr) || (address->getOpcode() != clang::UO_AddrOf))
            {
                return std::nullopt;
            }

            const auto* object =
                llvm::dyn_cast<clang::DeclRefExpr>(address->getSubExpr()->IgnoreParens());
            const auto* variable = (object != nullptr)
                                       ? llvm::dyn_cast<clang::VarDecl>(object->getDecl())
                                       : nullptr;

            if ((variable == nullptr) || variable->getType()->isReferenceType() ||
                variable->getType()->isArrayType())
            {
                return std::nullopt; // a reference addresses somebody else's object
            }

            return 1U;
        }

        // The bound of an array member, where it is the storage the member really has.
        //
        // A member selected with '.' from a declared object -- 's.a', 'grid[ 2 ].row',
        // 'o.inner.b' -- is part of an object whose size its declaration fixes, so the
        // member's bound is exactly its storage. A member reached through a pointer may
        // be the tail of a larger allocation: a TRAILING array of one element (or none)
        // is the flexible-array idiom C90 had to write that way, and the bound is a
        // placeholder rather than a fact. Lua's short-string contents and SQLite's row
        // text are both written so, and both are over-indexed on purpose; reading their
        // bound cost two false positives on the first cut of this rule, which is why
        // members were passed over entirely until 2026-10-16. Clang's own test for the
        // idiom decides it, at the level that counts zero and one -- so a trailing
        // member of more elements, or any member that is not last, keeps its bound
        // through a pointer too. A GNU zero-length member has no bound in either case.
        std::optional<uint64_t>
        RuleVisitor::member_array_bound(const clang::MemberExpr* member) const
        {
            if (!llvm::isa<clang::FieldDecl>(member->getMemberDecl()))
            {
                return std::nullopt;
            }

            const clang::QualType type = member->getType();
            if (type.isNull())
            {
                return std::nullopt;
            }

            const clang::ConstantArrayType* array = context.getAsConstantArrayType(type);
            if ((array == nullptr) || array->getSize().isZero())
            {
                return std::nullopt;
            }

            if (!names_declared_object(member) &&
                member->isFlexibleArrayMemberLike(
                    context,
                    clang::LangOptions::StrictFlexArraysLevelKind::OneZeroOrIncomplete))
            {
                return std::nullopt;
            }

            return array->getSize().getZExtValue();
        }

        // Whether an lvalue is part of a declared object: reached from a named variable
        // through '.' members and the elements of arrays alone, with no pointer on the
        // way.
        bool RuleVisitor::names_declared_object(const clang::Expr* expr)
        {
            const clang::Expr* current = expr;
            const clang::Expr* base    = nullptr;

            for (;;)
            {
                current = current->IgnoreParenImpCasts();

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    if (member->isArrow())
                    {
                        return false;
                    }
                    current = member->getBase();
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                {
                    base = element->getBase()->IgnoreParenImpCasts();
                    if (!base->getType()->isArrayType())
                    {
                        return false;
                    }
                    current = base;
                    continue;
                }

                break;
            }

            const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(current);
            if (ref == nullptr)
            {
                return false;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());

            return (variable != nullptr) && !variable->getType()->isReferenceType();
        }

        // R122 · MISRA C:2025 Rule 18.1 — a pointer produced by arithmetic on another
        // must still address an element of the same array. Anything else is undefined:
        // the Standard gives no meaning to an address outside the object, and an
        // implementation is free to trap on forming one.
        //
        // Undecidable in general, because an index computed at run time can be anything.
        // What is decidable is the case a syntax tree settles completely — a *constant*
        // offset into an array whose declaration states its size. That is the classic
        // defect and it needs no analysis at all: the bound and the index are both
        // written down.
        //
        // The amplification draws a line this check keeps: creating a pointer one beyond
        // the end is well-defined and permitted, while *dereferencing* one is not. So a
        // subscript, which dereferences, must land within the elements; a pointer formed
        // by arithmetic may reach one past the last, and only beyond that is reported.
        //
        // **And that half of the amplification is C's alone.** MISRA C++ Rule 8.7.1 says
        // the same thing about the arithmetic and then explicitly hands the dereference
        // to Rule 4.1.3 — which the user declined, being an index of undefined behaviour
        // rather than a rule. So in C++ a subscript of exactly one past the end forms a
        // valid pointer and is not this rule's business, and the limit is the same for
        // both. It is the one place the two guidelines differ, which is why the twin is
        // otherwise wholesale.
        void RuleVisitor::check_constant_array_bound(const clang::Expr*    base,
                                                     const clang::Expr*    index,
                                                     bool                  dereferences,
                                                     clang::SourceLocation where)
        {
            const std::optional<uint64_t> elements = elements_behind(base);
            if (!elements.has_value() || in_branch_not_taken(base))
            {
                return;
            }

            llvm::APSInt value;
            if (!constant_offset(index, value))
            {
                return; // not a constant: this is the undecidable half
            }

            if (value.isSigned() && value.isNegative())
            {
                report_at_use(twin("R122", "R372"), where, array_bound_message());
                return;
            }

            const uint64_t offset = value.getZExtValue();
            const uint64_t size   = elements.value();

            // A subscript reads the element, so the last valid one is size - 1. Pointer
            // arithmetic may name one past the end without dereferencing it — and in
            // C++ so may a subscript, because the dereference belongs to another rule.
            const uint64_t limit = (dereferences && !analysing_cpp()) ? size : (size + 1U);

            if (offset >= limit)
            {
                report_at_use(twin("R122", "R372"), where, array_bound_message());
            }
        }

        // The same rule where the arithmetic is written out rather than subscripted.
        //
        // 'a1 + 11' on a ten-element array is the standard's own non-compliant example in
        // both standards, and it never reaches the subscript path because there is no
        // subscript. The offset is constant and the bound is declared, so it is settled
        // by the same arithmetic — and no dereference happens, so one past the end is
        // permitted and only beyond that is reported.
        //
        // Subtraction counts as much as addition: 'a - 1' is as far outside the array as
        // 'a + 11', and the standard's amplification lists both forms.
        void RuleVisitor::check_pointer_arithmetic_bound(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();

            const bool additive = (kind == clang::BO_Add) || (kind == clang::BO_Sub);
            if (!additive)
            {
                return;
            }

            // 'a + K' and, for addition only, 'K + a'. A pointer cannot be the right
            // operand of a subtraction that yields a pointer.
            const clang::Expr* base  = op->getLHS();
            const clang::Expr* index = op->getRHS();

            if ((kind == clang::BO_Add) && !base->getType()->isPointerType() &&
                !base->getType()->isArrayType())
            {
                base  = op->getRHS();
                index = op->getLHS();
            }

            const std::optional<uint64_t> elements = elements_behind(base);
            if (!elements.has_value() || in_branch_not_taken(op))
            {
                return;
            }

            llvm::APSInt value;
            if (!constant_offset(index, value))
            {
                return; // the undecidable half
            }

            const int64_t offset =
                (kind == clang::BO_Sub) ? -value.getExtValue() : value.getExtValue();

            // Forming a pointer one past the end is well defined in both standards; only
            // beyond that, or before the start, is invalid.
            if ((offset < 0) || (static_cast<uint64_t>(offset) > elements.value()))
            {
                report_at_use(twin("R122", "R372"), op->getOperatorLoc(),
                              array_bound_message());
            }
        }

        namespace
        {
            /*
             *   How a function body uses one local: whether every mention of it is a read
             *   of its value, and whether any condition reads it.
             *
             *   A mention is a read when the next node up turns the lvalue into its value
             *   and nothing else -- an index, an operand, an argument passed by value.
             *   Anything else may write it or let it be written later: an assignment,
             *   '++', '&', a reference bound to it, a lambda that captures it, an operand
             *   that is never evaluated. A condition that reads it -- of an if, a loop, a
             *   switch, a '?:', or an operand of '&&' or '||' -- may be what keeps an
             *   index out of the code that runs ('if ( idx < 10) { a[ idx ]; }'), and a
             *   branch the constant makes dead is not this rule's to judge.
             */
            class LocalUseClassifier : public clang::RecursiveASTVisitor<LocalUseClassifier>
            {
            public:
                const clang::VarDecl* target  = nullptr;
                clang::ASTContext*    context = nullptr;
                bool                  written = false;
                bool                  tested  = false;
                uint32_t              testing = 0U;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
                {
                    for (const clang::LambdaCapture& capture : lambda->captures())
                    {
                        written = written || (capture.capturesVariable() &&
                                              (capture.getCapturedVar() == target));
                    }

                    return clang::RecursiveASTVisitor<LocalUseClassifier>::TraverseLambdaExpr(
                        lambda);
                }

                // A condition variable is part of the condition: a reference bound to
                // the local there, or its address taken there, may write it, and a read
                // there is a test like any other ('if ( const int32_t d = idx - 12 )').
                bool TraverseIfStmt(clang::IfStmt* statement)
                {
                    tested_part(statement->getConditionVariableDeclStmt());
                    tested_part(statement->getCond());
                    static_cast<void>(TraverseStmt(statement->getInit()));
                    static_cast<void>(TraverseStmt(statement->getThen()));
                    return TraverseStmt(statement->getElse());
                }

                bool TraverseWhileStmt(clang::WhileStmt* loop)
                {
                    tested_part(loop->getConditionVariableDeclStmt());
                    tested_part(loop->getCond());
                    return TraverseStmt(loop->getBody());
                }

                bool TraverseDoStmt(clang::DoStmt* loop)
                {
                    tested_part(loop->getCond());
                    return TraverseStmt(loop->getBody());
                }

                bool TraverseForStmt(clang::ForStmt* loop)
                {
                    tested_part(loop->getConditionVariableDeclStmt());
                    tested_part(loop->getCond());
                    static_cast<void>(TraverseStmt(loop->getInit()));
                    static_cast<void>(TraverseStmt(loop->getInc()));
                    return TraverseStmt(loop->getBody());
                }

                bool TraverseSwitchStmt(clang::SwitchStmt* statement)
                {
                    tested_part(statement->getConditionVariableDeclStmt());
                    tested_part(statement->getCond());
                    static_cast<void>(TraverseStmt(statement->getInit()));
                    return TraverseStmt(statement->getBody());
                }

                bool TraverseConditionalOperator(clang::ConditionalOperator* op)
                {
                    tested_part(op->getCond());
                    static_cast<void>(TraverseStmt(op->getTrueExpr()));
                    return TraverseStmt(op->getFalseExpr());
                }

                bool TraverseBinaryOperator(clang::BinaryOperator* op)
                {
                    if (!op->isLogicalOp())
                    {
                        return clang::RecursiveASTVisitor<
                            LocalUseClassifier>::TraverseBinaryOperator(op);
                    }

                    tested_part(op->getLHS());
                    tested_part(op->getRHS());
                    return true;
                }

                bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                {
                    if (reference->getDecl() != target)
                    {
                        return true;
                    }

                    tested = tested || (testing > 0U);

                    const clang::DynTypedNodeList parents = context->getParents(*reference);
                    const auto*                   read =
                        parents.empty() ? nullptr : parents[0].get<clang::ImplicitCastExpr>();

                    written = written || (read == nullptr) ||
                              (read->getCastKind() != clang::CK_LValueToRValue);

                    return true;
                }

            private:
                void tested_part(clang::Stmt* part)
                {
                    ++testing;
                    static_cast<void>(TraverseStmt(part));
                    --testing;
                }
            };
        } // namespace

        // The value an index or an offset certainly has: a constant expression, or --
        // since 2026-10-17 -- a local that holds one for the whole of its function
        // (unwritten_constant_local). 'int32_t idx = 12; a[ idx ]' on a ten-element
        // array is as settled as 'a[ 12 ]', and MISRA C++ Rule 8.7.1 counts indexing as
        // the arithmetic it is.
        bool RuleVisitor::constant_offset(const clang::Expr* index, llvm::APSInt& value)
        {
            clang::Expr::EvalResult evaluated;

            if (const_int(index, evaluated, context))
            {
                value = evaluated.Val.getInt();

                return true;
            }

            const auto* named =
                llvm::dyn_cast<clang::DeclRefExpr>(index->IgnoreParenImpCasts());
            const auto* variable =
                (named == nullptr) ? nullptr : llvm::dyn_cast<clang::VarDecl>(named->getDecl());
            if (variable == nullptr)
            {
                return false;
            }

            const std::optional<llvm::APSInt> held = unwritten_constant_local(variable);
            if (!held.has_value())
            {
                return false;
            }

            value = *held;

            return true;
        }

        // Whether a local holds one constant for the whole of its function, and which: an
        // automatic object of integer type, neither volatile nor a reference, initialized
        // with a constant expression, every mention of it a read of its value
        // (LocalUseClassifier), and no condition reading it. A parameter's value is the
        // caller's. Remembered per declaration, so a body is walked once for each local
        // asked about.
        std::optional<llvm::APSInt>
        RuleVisitor::unwritten_constant_local(const clang::VarDecl* variable)
        {
            const auto remembered = unwritten_constants.find(variable);
            if (remembered != unwritten_constants.end())
            {
                return remembered->second;
            }

            std::optional<llvm::APSInt>& answer = unwritten_constants[variable];
            const clang::QualType        type   = variable->getType();
            clang::Expr::EvalResult      evaluated;

            if (!variable->hasLocalStorage() || llvm::isa<clang::ParmVarDecl>(variable) ||
                type.isNull() || type->isDependentType() || type->isReferenceType() ||
                !type->isIntegerType() || type->isBooleanType() || type.isVolatileQualified() ||
                (variable->getInit() == nullptr) ||
                !const_int(variable->getInit(), evaluated, context))
            {
                return answer;
            }

            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            if ((function == nullptr) || (function->getBody() == nullptr))
            {
                return answer;
            }

            LocalUseClassifier uses;

            uses.target  = variable;
            uses.context = &context;
            uses.TraverseStmt(function->getBody());

            if (!uses.written && !uses.tested)
            {
                answer = evaluated.Val.getInt();
            }

            return answer;
        }

        // Whether a template instantiation never evaluates an expression: it sits in an
        // if, or in an arm of a conditional operator, whose condition is a constant in
        // this instantiation and chooses the other way. 'if ( N > 5U) { return d[ 5 ]; }'
        // in a class template is live for Small<8> and dead for Small<4>, and a subscript
        // that is never evaluated forms no pointer -- reporting it from Small<4> reported
        // a line that is correct wherever it runs. Asked only in an instantiation: a
        // constant condition in code written once is constant in every program, and that
        // dead code is for Rules 2.1 and 14.3 to report.
        bool RuleVisitor::in_branch_not_taken(const clang::Stmt* node) const
        {
            if (!in_template_instantiation())
            {
                return false;
            }

            const auto parent_of = [this](const clang::DynTypedNode& child_node)
            {
                const clang::DynTypedNodeList parents = context.getParents(child_node);

                return parents.empty() ? clang::DynTypedNode() : parents[0];
            };

            clang::DynTypedNode current = clang::DynTypedNode::create(*node);
            clang::DynTypedNode parent;
            const clang::Stmt*  child = nullptr;
            const clang::Stmt*  dead  = nullptr;
            bool                value = false;

            for (;;)
            {
                parent = parent_of(current);
                if (parent.getNodeKind().isNone() ||
                    (parent.get<clang::FunctionDecl>() != nullptr))
                {
                    return false;
                }

                child = current.get<clang::Stmt>();
                dead  = nullptr;

                if (const auto* branch = parent.get<clang::IfStmt>())
                {
                    if (const_bool(branch->getCond(), value, context))
                    {
                        dead = value ? branch->getElse() : branch->getThen();
                    }
                }
                else if (const auto* choice = parent.get<clang::ConditionalOperator>())
                {
                    if (const_bool(choice->getCond(), value, context))
                    {
                        dead = value ? choice->getFalseExpr() : choice->getTrueExpr();
                    }
                }

                if ((dead != nullptr) && (child == dead))
                {
                    return true;
                }

                current = parent;
            }
        }

        bool RuleVisitor::VisitArraySubscriptExpr(clang::ArraySubscriptExpr* subscript)
        {
            // Dir 4.8: R208 — indexing a pointer to a record needs the element size.
            note_record_completeness(subscript->getBase()->getType());

            // '&a[n]' does not read the element — it names its address, which is how a
            // one-past-the-end pointer is written and which the amplification permits.
            // Only a subscript that is actually read has to land within the elements.
            const auto* parent =
                llvm::dyn_cast_or_null<clang::UnaryOperator>(single_parent(subscript));
            const bool dereferences =
                (parent == nullptr) || (parent->getOpcode() != clang::UO_AddrOf);

            check_constant_array_bound(subscript->getBase(), subscript->getIdx(), dereferences,
                                       subscript->getBeginLoc());

            return true;
        }

        std::string RuleVisitor::array_bound_message()
        {
            return "This addresses storage outside the array the declaration gives, and the "
                   "index is a constant, so it does so every time. The Standard gives no "
                   "meaning to an address beyond one past the last element, and no meaning "
                   "at all to reading one there.";
        }

        // Where a pointer expression demonstrably points, or false where it cannot be
        // told. The shapes followed, and no others:
        //
        //   * an array, which decays to a pointer to its first element -- a declared
        //     array, or an array member selected with '.';
        //   * '&x', '&arr[ i ]' and '&obj.member', which name an address within one
        //     named object. A member is reduced to the object that holds it, which is
        //     what Rule 18.3's own non-compliant example needs: members of two different
        //     structures are addresses in two different objects. Only a non-static,
        //     non-reference member selected with '.' is reduced; '->' says nothing about
        //     which object it reaches;
        //   * a pointer plus or minus an integer, which keeps the object it addressed;
        //   * a pointer variable whose initializer is one of these, provided the
        //     initializer still describes it -- see initializer_still_holds.
        //
        // Everything else -- a parameter, a pointer assigned after its declaration, one
        // whose address is taken, one that came from a call -- answers false, and the
        // rules below then say nothing. That is deliberate: the standard treats an
        // unknown origin as non-compliant, but a tool cannot tell an unknown origin from
        // a correct one, and reporting it would put the undecidable half onto the reader
        // as false positives.
        //
        // **Until 2026-10-16 the initializer was taken whatever happened to the pointer
        // afterwards**, although this comment already promised otherwise: 'p = a1;
        // p = a2; p - a2' was reported as a difference across two arrays, by R123, R124,
        // their C++ twins and -- through addressed_object_size -- the Mandatory R165.
        bool RuleVisitor::trace_pointer(const clang::Expr* expr, uint32_t depth,
                                        PointerTrace& trace)
        {
            if ((expr == nullptr) || (depth > ORIGIN_TRACE_LIMIT))
            {
                return false;
            }

            const clang::Expr*    inner = expr->IgnoreParenImpCasts();
            const clang::QualType type  = inner->getType();

            if (type.isNull())
            {
                return false;
            }

            const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(inner);
            if ((unary != nullptr) && (unary->getOpcode() == clang::UO_AddrOf))
            {
                return trace_designated(unary->getSubExpr(), depth + 1U, trace);
            }

            // An array names its own storage; a pointer formed from it addresses that.
            if (type->isArrayType())
            {
                return trace_designated(inner, depth + 1U, trace);
            }

            // Pointer arithmetic keeps whatever object the pointer already addressed.
            const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(inner);
            if ((binary != nullptr) && ((binary->getOpcode() == clang::BO_Add) ||
                                        (binary->getOpcode() == clang::BO_Sub)))
            {
                const clang::Expr* pointer = binary->getLHS();
                if (!pointer->getType()->isPointerType() &&
                    (binary->getOpcode() == clang::BO_Add))
                {
                    pointer = binary->getRHS();
                }

                return trace_pointer(pointer, depth + 1U, trace);
            }

            const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(inner);
            if (reference == nullptr)
            {
                return false;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
            if ((variable == nullptr) || !initializer_still_holds(variable))
            {
                return false;
            }

            return trace_pointer(variable->getInit(), depth + 1U, trace);
        }

        // The object an lvalue designates, for the tracer above: the declared object it
        // is part of, and the members selected on the way to it.
        //
        // A subscript adds no member. Two elements of one array are the case both
        // standards permit, and an element of an array member is still that member --
        // which leaves pointers into two different rows of one two-dimensional array
        // looking alike, the safe direction.
        bool RuleVisitor::trace_designated(const clang::Expr* lvalue, uint32_t depth,
                                           PointerTrace& trace)
        {
            if ((lvalue == nullptr) || (depth > ORIGIN_TRACE_LIMIT))
            {
                return false;
            }

            const clang::Expr* current = lvalue->IgnoreParens();

            // A conversion of the lvalue itself: a qualification changes nothing, a
            // derived-to-base conversion keeps the complete object but selects a base
            // sub-object no member path records.
            while (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current))
            {
                if ((cast->getCastKind() == clang::CK_DerivedToBase) ||
                    (cast->getCastKind() == clang::CK_UncheckedDerivedToBase))
                {
                    trace.members_known = false;
                }
                else if (cast->getCastKind() != clang::CK_NoOp)
                {
                    return false;
                }

                current = cast->getSubExpr()->IgnoreParens();
            }

            if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
            {
                const clang::Expr* base = element->getBase();

                if (base->IgnoreParenImpCasts()->getType()->isArrayType())
                {
                    return trace_designated(base->IgnoreParenImpCasts(), depth + 1U, trace);
                }

                return trace_pointer(base, depth + 1U, trace);
            }

            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
            {
                const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                if ((field == nullptr) || field->getType()->isReferenceType())
                {
                    return false;
                }

                if (member->isArrow())
                {
                    // In C++, 'this->m' and the implicit 'm' of a member function name a
                    // member of the one object the call was made on. Any other '->'
                    // reaches an object the tree does not name.
                    if (!llvm::isa<clang::CXXThisExpr>(
                            member->getBase()->IgnoreParenImpCasts()))
                    {
                        return false;
                    }

                    trace.this_object = true;
                    trace.members.push_back(field);

                    return true;
                }

                if (!trace_designated(member->getBase(), depth + 1U, trace))
                {
                    return false;
                }

                trace.members.push_back(field);

                return true;
            }

            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(current);
            if (named == nullptr)
            {
                return false;
            }

            // A structured binding names part of the object its declaration decomposed --
            // an element of an array, a member, or whatever a tuple-like get<> returned --
            // and its binding expression says which. Read as an object of its own, two
            // names bound to two elements of one array were two objects.
            if (const auto* binding = llvm::dyn_cast<clang::BindingDecl>(named->getDecl()))
            {
                return trace_designated(binding->getBinding(), depth + 1U, trace);
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(named->getDecl());
            if (variable == nullptr)
            {
                if (!llvm::isa<clang::FunctionDecl>(named->getDecl()))
                {
                    return false;
                }

                trace.object = named->getDecl(); // a function: its own address
                return true;
            }

            // A reference designates whatever it was bound to, and is never rebound --
            // so the binding is the answer, unless it is a parameter's, which is the
            // caller's. Without this a reference to an element, '&alias < &a[ 4 ]', read
            // as an address in some other object.
            if (variable->getType()->isReferenceType())
            {
                if (llvm::isa<clang::ParmVarDecl>(variable) || !variable->hasInit())
                {
                    return false;
                }

                return trace_designated(variable->getInit(), depth + 1U, trace);
            }

            trace.object = variable;

            return true;
        }

        // Whether a pointer variable still points where its initializer said. Two kinds
        // keep their initializer for good:
        //
        //   * a pointer that is itself const-qualified, of any storage duration --
        //     nothing can assign it;
        //   * an automatic one the function never retargets (never_retargeted).
        //
        // Every other pointer is unknown. A parameter's value is the caller's, and an
        // object of static storage duration -- a global, or a static local -- can be
        // retargeted by a previous call or by another function entirely, which no scan of
        // one body sees. A volatile pointer may change without anything in the program
        // writing it.
        bool RuleVisitor::initializer_still_holds(const clang::VarDecl* variable)
        {
            if (!variable->hasInit() || llvm::isa<clang::ParmVarDecl>(variable) ||
                variable->getType().isVolatileQualified())
            {
                return false;
            }

            if (variable->getType().isConstQualified())
            {
                return true;
            }

            if (!variable->hasLocalStorage())
            {
                return false;
            }

            return never_retargeted(variable);
        }

        // Whether anything in a pointer's own function could give it another value: an
        // assignment, its address taken, a reference bound to it, or a lambda capturing
        // it by reference. Increment, decrement, '+=' and '-=' do not count -- they move
        // the pointer within the object it addresses, which is what both rules ask
        // about, and treating them as unknown would lose the findings on 'p++' and
        // 'p += 2' that the reviews of this change measured as correct.
        //
        // The answer is an allow-list: a use is harmless only if it is a read, an
        // increment or decrement, '+=' or '-=', or the operand of sizeof. Anything not
        // recognised -- a decltype, a _Generic, an argument bound to a reference --
        // counts as a write, which can cost a finding and never make one.
        bool RuleVisitor::never_retargeted(const clang::VarDecl* variable)
        {
            const std::unordered_map<const clang::VarDecl*, bool>::const_iterator found =
                unretargeted_pointers.find(variable);
            if (found != unretargeted_pointers.end())
            {
                return found->second;
            }

            bool        holds    = false;
            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt* body = (function != nullptr) ? function->getBody() : nullptr;

            if (body != nullptr)
            {
                PointerRefCollector collector;

                collector.target = variable;
                collector.TraverseStmt(const_cast<clang::Stmt*>(body));

                holds = !collector.captured_by_reference;
                for (const clang::DeclRefExpr* use : collector.uses)
                {
                    if (!use_keeps_origin(use))
                    {
                        holds = false;
                    }
                }
            }

            unretargeted_pointers[variable] = holds;

            return holds;
        }

        // One use of a pointer, for never_retargeted: whether it leaves the pointer's
        // value where it was, or moves it along the same object.
        bool RuleVisitor::use_keeps_origin(const clang::DeclRefExpr* use) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (parent == nullptr)
            {
                return false; // inside a type, or somewhere the map does not reach
            }

            if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
            {
                return cast->getCastKind() == clang::CK_LValueToRValue;
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(parent))
            {
                if (!unary->isIncrementDecrementOp())
                {
                    return false; // '&p' above all
                }

                // In C++ a prefix increment is an lvalue, and one bound to a reference
                // is a way to reach the pointer: '( ++p) = a2'.
                return !analysing_cpp() || unary->isPostfix() || lvalue_result_unused(unary);
            }

            if (const auto* compound = llvm::dyn_cast<clang::CompoundAssignOperator>(parent))
            {
                const bool moves = ((compound->getOpcode() == clang::BO_AddAssign) ||
                                    (compound->getOpcode() == clang::BO_SubAssign)) &&
                                   (compound->getLHS() == current);

                return moves && (!analysing_cpp() || lvalue_result_unused(compound));
            }

            return llvm::isa<clang::UnaryExprOrTypeTraitExpr>(parent);
        }

        // Whether a C++ lvalue an increment or a compound assignment produced is only
        // read or thrown away, rather than bound to something that could write it.
        bool RuleVisitor::lvalue_result_unused(const clang::Expr* expr) const
        {
            if (is_value_discarded(expr))
            {
                return true;
            }

            const clang::Stmt* current = expr;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            const auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);

            return (cast != nullptr) && (cast->getCastKind() == clang::CK_LValueToRValue);
        }

        // The declared object a pointer expression demonstrably points into, or null --
        // the tracer's answer where only the object is wanted, as Rule 21.18's size check
        // wants it. An object a member function was called on has no declaration, so it
        // answers null here.
        const clang::ValueDecl* RuleVisitor::pointer_origin_of(const clang::Expr* expr)
        {
            PointerTrace trace;

            if (!trace_pointer(expr, 0U, trace) || trace.this_object)
            {
                return nullptr;
            }

            return trace.object;
        }

        // R123 - MISRA C:2025 Rule 18.2 - two pointers may only be subtracted when both
        // address elements of one array. The difference of two unrelated addresses has no
        // meaning: the Standard defines the operation only within a single object, and an
        // implementation may hold the two in separate address spaces entirely.
        //
        // R124 - MISRA C:2025 Rule 18.3 - and the same for the ordering comparisons. Only
        // the relational operators are covered; equality and inequality are always
        // defined and are deliberately left alone.
        //
        // MISRA C++ states both as Rules 8.7.2 and 8.9.1. The subtraction rule is
        // word-for-word the C one, down to the example. The comparison rule is *stricter*
        // in C++ — it wants elements of the same array, where C asks only for the same
        // object, so '&x.m1 <= &x.m2' is non-compliant there and permitted here. So the
        // shared core is two different objects, and C++ adds one case: two different
        // members of one object, compared. The C++ allowance for std::less and friends
        // costs nothing: they are calls rather than relational operators and never reach
        // this node.
        //
        // Both are Undecidable, and the undecidable half is where a pointer came from.
        // What is decidable is the case where *both* origins are written down -- the
        // standard's own 'p1 - p2', where p1 was initialised from one array and p2 from
        // another. Where either origin cannot be told, nothing is claimed.
        void RuleVisitor::check_pointer_pair_origin(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind        = op->getOpcode();
            const bool                      subtraction = (kind == clang::BO_Sub);
            const bool relational = (kind == clang::BO_LT) || (kind == clang::BO_GT) ||
                                    (kind == clang::BO_LE) || (kind == clang::BO_GE);

            if (!subtraction && !relational)
            {
                return;
            }

            if (!op->getLHS()->getType()->isPointerType() ||
                !op->getRHS()->getType()->isPointerType())
            {
                return;
            }

            PointerTrace left;
            PointerTrace right;

            if (!trace_pointer(op->getLHS(), 0U, left) ||
                !trace_pointer(op->getRHS(), 0U, right) ||
                (left.this_object != right.this_object))
            {
                return;
            }

            // One entity may be declared more than once -- 'extern uint8_t pool[ 64 ];' in
            // a header, then its definition -- and each declaration is a node of its own,
            // so the comparison is of the first declaration of each. Compared as nodes,
            // the header's const end pointer and a cursor into the defined array were
            // two objects.
            if (!left.this_object &&
                (left.object->getCanonicalDecl() != right.object->getCanonicalDecl()))
            {
                reporter.report(subtraction ? twin("R123", "R373") : twin("R124", "R374"),
                                op->getOperatorLoc(),
                                subtraction ? pointer_subtraction_message()
                                            : pointer_comparison_message());
                return;
            }

            // One object. C asks no more of a comparison; C++ asks for one array, and two
            // different members of an object are not elements of one. Subtraction asks
            // for one array in both standards, but that reading of it is not built.
            if (!relational || !analysing_cpp() || !left.members_known ||
                !right.members_known || (left.members == right.members))
            {
                return;
            }

            reporter.report("R374", op->getOperatorLoc(), member_comparison_message());
        }

        std::string RuleVisitor::pointer_subtraction_message()
        {
            return "These two pointers address different objects, so subtracting them has "
                   "no defined meaning - the Standard defines the difference only within a "
                   "single array, and an implementation may hold the two objects in "
                   "unrelated parts of the address space.";
        }

        std::string RuleVisitor::pointer_comparison_message()
        {
            return "These two pointers address different objects, so ordering them has no "
                   "defined meaning. Only pointers into one object may be compared with the "
                   "relational operators; equality and inequality are always defined and "
                   "need no such care.";
        }

        std::string RuleVisitor::member_comparison_message()
        {
            return "These two pointers address different members of one object. The "
                   "members are not elements of one array, so ordering their addresses is "
                   "not something the language defines a meaning for in C++; compare "
                   "elements of one array, or use std::less, whose order is total.";
        }
    } // namespace detail
} // namespace envy_ast
