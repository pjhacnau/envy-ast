/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rule_visitor.hpp
* Description: Internal declaration of the single AST visitor that drives every
*              rule detector, shared by the per-chapter definition files.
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
* 10.12.2026    Iaroslav Zaikin      Arguments of a library
*                                    function's macro;
*                                    Clang's recovery trap
*                                    passed over
********************************************************************************
*/

#pragma once

#include <cstdint>

#include <algorithm>
#include <memory>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTTypeTraits.h>
#include <clang/AST/Attr.h>
#include <clang/AST/Decl.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/StmtCXX.h>
#include <clang/AST/Type.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/Builtins.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Analysis/Analyses/ReachableCode.h>
#include <clang/Analysis/AnalysisDeclContext.h>
#include <clang/Lex/Lexer.h>
#include <clang/Lex/Preprocessor.h>
#include <llvm/Support/Casting.h>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

#include "cpp_type.hpp"
#include "direct_calls.hpp"
#include "essential_type.hpp"
#include "object_identity.hpp"
#include "rule_reporter.hpp"
#include "rules.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R341's census of one function: how each of its local variables is used, and
        // which of them a use hands to code the rule cannot see (rules_cpp_lifetime.cpp).
        struct LifetimeUses;

        // Counts break statements bound to the current loop — nested loops and
        // switches capture their own breaks, so their subtrees are not descended.
        class BoundBreakCounter : public clang::RecursiveASTVisitor<BoundBreakCounter>
        {
        public:
            uint32_t count = 0U;
            bool     TraverseForStmt(clang::ForStmt*)
            {
                return true;
            }
            bool TraverseWhileStmt(clang::WhileStmt*)
            {
                return true;
            }
            bool TraverseDoStmt(clang::DoStmt*)
            {
                return true;
            }
            bool TraverseSwitchStmt(clang::SwitchStmt*)
            {
                return true;
            }
            bool VisitBreakStmt(clang::BreakStmt*)
            {
                ++count;
                return true;
            }
        };

        // Counts goto statements whose target label lies outside a source range —
        // i.e. gotos that leave the loop being examined.
        class EscapingGotoCounter : public clang::RecursiveASTVisitor<EscapingGotoCounter>
        {
        public:
            const clang::SourceManager* source_manager = nullptr;
            clang::SourceLocation       begin;
            clang::SourceLocation       end;
            uint32_t                    count = 0U;

            bool VisitGotoStmt(clang::GotoStmt* statement)
            {
                const clang::LabelDecl* label = statement->getLabel();
                if (label == nullptr)
                {
                    return true;
                }
                const clang::SourceLocation loc =
                    source_manager->getExpansionLoc(label->getLocation());
                if (source_manager->isBeforeInTranslationUnit(loc, begin) ||
                    source_manager->isBeforeInTranslationUnit(end, loc))
                {
                    ++count;
                }
                return true;
            }
        };

        /*
         *   Finds references to any of a set of variables within one statement, and
         *   notes which of them the statement assigns to. Chapter 22's use-after-close
         *   rule needs both: a reference is a use of the closed stream, and an
         *   assignment gives the variable a new value, which ends the question.
         */
        class VarUseFinder : public clang::RecursiveASTVisitor<VarUseFinder>
        {
        public:
            const std::unordered_set<const clang::VarDecl*>* targets = nullptr;
            std::vector<const clang::Expr*>                  uses;
            std::vector<const clang::VarDecl*>               assigned;

            // Whether '&var' counts as an assignment rather than as a use. Taking the
            // address reads nothing the variable holds and hands out a way to write it,
            // which is what a rule following a stream through its variable needs:
            // 'reopen ( &fp )' after a close is then neither a use of the closed stream
            // nor left closed. Off by default, because a rule about a threading object
            // reaches the object only through its address, and there '&m' IS the use.
            bool address_is_assignment = false;

            // Whether an operand that is never evaluated -- of sizeof or _Alignof, unless it
            // is a variable-length array, and the controlling expression of a generic
            // selection; in C++ also of noexcept, of decltype, and of a typeid that does
            // not look at a polymorphic object -- is passed over. A rule about what happens
            // to an object's value asks it: 'sizeof fp' after a close reads nothing of the
            // stream. Off by default, so the rules that have not been measured with it see
            // what they saw.
            bool skip_unevaluated = false;

            // Whether a lambda is read as what happens where it is written rather than as
            // its body. A copy captured is a use of the object there, and an
            // init-capture's initializer is evaluated there; a capture by reference reads
            // nothing, and the body runs when the lambda is called, which is not here. An
            // assignment in the body to an object captured by reference is still taken as
            // giving it a value, the call being free to come before the object is next
            // used. Off by default: C has no lambda, and Rule 28.6.3's path walk is the one
            // reader that asks where in a function each use happens.
            bool lambda_as_written = false;

        public:
            bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
            {
                if (!lambda_as_written || (lambda == nullptr))
                {
                    return clang::RecursiveASTVisitor<VarUseFinder>::TraverseLambdaExpr(lambda);
                }

                std::unordered_set<const clang::VarDecl*> by_reference;
                const clang::VarDecl*                     captured = nullptr;
                const clang::LambdaCapture*               capture  = nullptr;
                uint32_t                                  index    = 0U;

                for (index = 0U; index < lambda->capture_size(); ++index)
                {
                    capture  = lambda->capture_begin() + index;
                    captured = capture->capturesVariable()
                                   ? llvm::dyn_cast<clang::VarDecl>(capture->getCapturedVar())
                                   : nullptr;
                    if (captured == nullptr)
                    {
                        continue;
                    }

                    if (lambda->isInitCapture(capture))
                    {
                        static_cast<void>(
                            TraverseStmt(const_cast<clang::Expr*>(captured->getInit())));
                    }
                    else if (targets->count(captured) == 0U)
                    {
                        continue;
                    }
                    else if (capture->getCaptureKind() == clang::LCK_ByCopy)
                    {
                        static_cast<void>(TraverseStmt(lambda->capture_init_begin()[index]));
                    }
                    else
                    {
                        by_reference.insert(captured);
                    }
                }

                if (!by_reference.empty())
                {
                    VarUseFinder body;

                    body.targets           = &by_reference;
                    body.skip_unevaluated  = skip_unevaluated;
                    body.lambda_as_written = true;
                    static_cast<void>(body.TraverseStmt(lambda->getBody()));
                    assigned.insert(assigned.end(), body.assigned.begin(), body.assigned.end());
                }

                return true;
            }

            bool TraverseCXXNoexceptExpr(clang::CXXNoexceptExpr* expr)
            {
                return skip_unevaluated ||
                       clang::RecursiveASTVisitor<VarUseFinder>::TraverseCXXNoexceptExpr(expr);
            }

            bool TraverseCXXTypeidExpr(clang::CXXTypeidExpr* expr)
            {
                if (skip_unevaluated && (expr != nullptr) && !expr->isTypeOperand() &&
                    !expr->isPotentiallyEvaluated())
                {
                    return true;
                }

                return clang::RecursiveASTVisitor<VarUseFinder>::TraverseCXXTypeidExpr(expr);
            }

            bool TraverseDecltypeTypeLoc(clang::DecltypeTypeLoc type, bool qualifier)
            {
                return skip_unevaluated ||
                       clang::RecursiveASTVisitor<VarUseFinder>::TraverseDecltypeTypeLoc(
                           type, qualifier);
            }

            bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr)
            {
                if (skip_unevaluated && (expr != nullptr) && !expr->isArgumentType() &&
                    !expr->getArgumentExpr()->getType()->isVariableArrayType())
                {
                    return true;
                }

                return clang::RecursiveASTVisitor<
                    VarUseFinder>::TraverseUnaryExprOrTypeTraitExpr(expr);
            }

            bool TraverseGenericSelectionExpr(clang::GenericSelectionExpr* selection)
            {
                if (skip_unevaluated && (selection != nullptr) &&
                    !selection->isResultDependent())
                {
                    return (selection->getResultExpr() == nullptr) ||
                           TraverseStmt(selection->getResultExpr());
                }

                return clang::RecursiveASTVisitor<VarUseFinder>::TraverseGenericSelectionExpr(
                    selection);
            }

            bool TraverseUnaryOperator(clang::UnaryOperator* op)
            {
                const clang::DeclRefExpr* named    = nullptr;
                const clang::VarDecl*     variable = nullptr;

                if (address_is_assignment && (op != nullptr) &&
                    (op->getOpcode() == clang::UO_AddrOf))
                {
                    named = llvm::dyn_cast<clang::DeclRefExpr>(
                        op->getSubExpr()->IgnoreParenImpCasts());
                    variable = (named != nullptr)
                                   ? llvm::dyn_cast<clang::VarDecl>(named->getDecl())
                                   : nullptr;
                }

                if ((variable == nullptr) || (targets->count(variable) == 0U))
                {
                    return clang::RecursiveASTVisitor<VarUseFinder>::TraverseUnaryOperator(op);
                }

                assigned.push_back(variable);

                return true;
            }

            bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
            {
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                if ((variable != nullptr) && (targets->count(variable) != 0U))
                {
                    uses.push_back(reference);
                }
                return true;
            }

            // A plain assignment's left operand is *written*, not read, so it is not a
            // use of whatever the variable held before. Descending into it anyway made
            // the reopening 'fp = fopen ( ... )' report itself as a use of the stream it
            // had just closed. Compound assignment is left alone: '+=' reads as well.
            bool TraverseBinaryOperator(clang::BinaryOperator* op)
            {
                const clang::DeclRefExpr* written = nullptr;

                if (op->getOpcode() == clang::BO_Assign)
                {
                    written =
                        llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParenImpCasts());
                }

                if (written == nullptr)
                {
                    return clang::RecursiveASTVisitor<VarUseFinder>::TraverseBinaryOperator(op);
                }

                const auto* variable = llvm::dyn_cast<clang::VarDecl>(written->getDecl());
                if (variable != nullptr)
                {
                    assigned.push_back(variable);
                }

                return TraverseStmt(op->getRHS());
            }

            // Assignment of a class type is an *operator call*, not a BinaryOperator,
            // so the reasoning above has to be applied to it separately or the left
            // operand reads as a use. That cost a false positive on the standard's own
            // compliant example for Rule 28.6.3: 'x = X{};' after a move is the
            // documented way to give a moved-from object a value again, and it was
            // reported as a read of the moved-from object.
            //
            // C has no such node, so this costs a C unit nothing — the reference set is
            // unchanged, measured. Only plain assignment: '+=' and friends read the left
            // operand as well.
            bool TraverseCXXOperatorCallExpr(clang::CXXOperatorCallExpr* call)
            {
                const clang::DeclRefExpr* written = nullptr;

                if ((call->getOperator() == clang::OO_Equal) && (call->getNumArgs() == 2U))
                {
                    written = llvm::dyn_cast<clang::DeclRefExpr>(
                        call->getArg(0U)->IgnoreParenImpCasts());
                }

                if (written == nullptr)
                {
                    return clang::RecursiveASTVisitor<
                        VarUseFinder>::TraverseCXXOperatorCallExpr(call);
                }

                const auto* variable = llvm::dyn_cast<clang::VarDecl>(written->getDecl());
                if (variable != nullptr)
                {
                    assigned.push_back(variable);
                }

                return TraverseStmt(call->getArg(1U));
            }
        };

        /*
         *   What Rule 28.6.3's walk over a function body knows at one point of it: the
         *   objects that may hold a moved-from value there, each with whether only a
         *   path back round a loop says so, and whether the point can be reached by
         *   falling through at all. "May" is the rule's own word -- a move on any path
         *   counts, whether or not that path can run -- so two paths meeting keep
         *   everything either of them moved.
         */
        struct MoveState
        {
            std::unordered_map<const clang::VarDecl*, bool> moved;
            bool                                            reachable = true;
        };

        /*
         *   Where the jumps of the statement being walked take what is known: a break
         *   to the innermost loop or switch, a continue to the innermost loop, and a
         *   case label to the state its switch was entered with.
         */
        struct MoveJumps
        {
            std::vector<MoveState*>       breaks;
            std::vector<MoveState*>       continues;
            std::vector<const MoveState*> cases;
        };

        /*
         *   One open stream, as Rule 22.3 needs to see it: the file it names, what its
         *   mode permits, and the variable holding it — which is what a later fclose
         *   names when the open ends.
         */
        struct OpenFile
        {
            std::string           name;
            bool                  reads  = false;
            bool                  writes = false;
            const clang::VarDecl* stream = nullptr;
        };

        // How far a chain of member accesses and subscripts is followed before it is given
        // up on. Deeper than anything a union is reached through in practice, and a bound
        // rather than a recursion so a malformed tree cannot spin.
        inline constexpr uint32_t ACCESS_CHAIN_LIMIT = 8U;

        // How many steps chapter 18's pointer-origin tracer takes -- an address, a
        // member, a subscript, an initializer -- before it says it cannot tell. Two
        // until 2026-10-16, which cut a pointer initialised from another pointer short.
        inline constexpr uint32_t ORIGIN_TRACE_LIMIT = 8U;

        // The union object a member access is taken from, the object an lvalue writes
        // into, and the object an expression names outright. Free functions rather than
        // members, because both the finder below and Rule 19.3's block scan need them.
        // Defined in rules_overlap.cpp, which is where the reasoning behind their
        // restrictions is written down.
        const clang::VarDecl* union_object_of(const clang::Expr* expr);
        const clang::VarDecl* union_target_of(const clang::Expr*       lvalue,
                                              const clang::FieldDecl*& member);
        const clang::VarDecl* named_union_object(const clang::Expr* expr);

        /*
         *   What one statement does to the union objects around it: which members it
         *   reads, which objects it writes in any form at all, and which it lets escape
         *   by taking an address. Rule 19.3 needs the three apart — a read is what the
         *   rule prohibits, a write is what makes a read legitimate, and an escape ends
         *   any claim about the object.
         *
         *   The reads/writes distinction is the same one VarUseFinder draws: a member on
         *   the left of a plain assignment is written, not read. Every other way of
         *   touching an object counts as both, which is the safe direction — a write
         *   stops the object being judged at all.
         */
        class UnionAccessFinder : public clang::RecursiveASTVisitor<UnionAccessFinder>
        {
        public:
            std::vector<std::pair<const clang::VarDecl*, const clang::MemberExpr*>> reads;
            std::unordered_set<const clang::VarDecl*>                               written;
            std::unordered_set<const clang::VarDecl*>                               escaped;

        public:
            bool VisitMemberExpr(clang::MemberExpr* member);
            bool VisitUnaryOperator(clang::UnaryOperator* op);
            bool TraverseBinaryOperator(clang::BinaryOperator* op);
            void traverse_subscript_indices(clang::Expr* lvalue);
        };

        /*
         *   What one function body does with its atomic objects: which automatic ones
         *   it declares without an initialiser, which it hands to atomic_init, and every
         *   reference to one. Rule 9.7 asks about all three together.
         */
        class AtomicUseCollector : public clang::RecursiveASTVisitor<AtomicUseCollector>
        {
        public:
            std::unordered_set<const clang::VarDecl*>                         candidates;
            std::unordered_set<const clang::VarDecl*>                         initialised;
            std::vector<std::pair<const clang::VarDecl*, const clang::Expr*>> accesses;

        public:
            bool VisitVarDecl(clang::VarDecl* decl)
            {
                // Static storage duration is exempt: the language zero-initialises such
                // an object, which the amplification says is sufficient. An initialiser
                // written into the declaration is the other permitted form.
                if (decl->getType()->isAtomicType() && decl->hasLocalStorage() &&
                    !decl->hasInit() && !llvm::isa<clang::ParmVarDecl>(decl))
                {
                    candidates.insert(decl);
                }
                return true;
            }

            // atomic_init is a *macro*, not a function: <stdatomic.h> expands it to a
            // compiler builtin (__c11_atomic_init here), so the callee never carries the
            // name the standard uses. Matching the builtin is what actually works, and
            // asking for the spelled name instead made every correctly initialised
            // object look uninitialised.
            bool VisitCallExpr(clang::CallExpr* call)
            {
                if (call->getNumArgs() == 0U)
                {
                    return true;
                }

                const clang::FunctionDecl* callee = call->getDirectCallee();
                if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
                {
                    return true;
                }

                const llvm::StringRef name = callee->getName();
                if ((name != "atomic_init") && (name != "__c11_atomic_init") &&
                    (name != "__atomic_store_n") && (name != "atomic_store"))
                {
                    return true;
                }

                const clang::VarDecl* object = object_of(call->getArg(0U));
                if (object != nullptr)
                {
                    initialised.insert(object);
                }
                return true;
            }

            // The builtin form is an AtomicExpr rather than a CallExpr on some paths.
            bool VisitAtomicExpr(clang::AtomicExpr* expr)
            {
                if ((expr->getOp() == clang::AtomicExpr::AO__c11_atomic_init) &&
                    (expr->getPtr() != nullptr))
                {
                    const clang::VarDecl* object = object_of(expr->getPtr());
                    if (object != nullptr)
                    {
                        initialised.insert(object);
                    }
                }
                return true;
            }

            bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
            {
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                if (variable != nullptr)
                {
                    accesses.emplace_back(variable, reference);
                }
                return true;
            }

        private:
            static const clang::VarDecl* object_of(const clang::Expr* argument)
            {
                const clang::Expr* inner = argument->IgnoreParenCasts();
                const auto*        unary = llvm::dyn_cast<clang::UnaryOperator>(inner);

                if ((unary != nullptr) && (unary->getOpcode() == clang::UO_AddrOf))
                {
                    inner = unary->getSubExpr()->IgnoreParenCasts();
                }

                const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(inner);

                return (reference != nullptr)
                           ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                           : nullptr;
            }
        };

        /**
         * @brief  Whether a callee is one of the functions the standard lists as
         *         reporting failure through errno.
         */
        bool is_errno_setting_function(const clang::FunctionDecl* callee);

        /*
         *   Everything one function body does with errno, gathered in a single pass:
         *   the calls that are required to set it, the reads of it, and whether it is
         *   written. Chapter 22's three errno rules ask about the same facts, so they
         *   are collected once.
         *
         *   It carries a source manager and language options rather than the visitor,
         *   because errno is not an object a tree can look for — the C Standard allows
         *   any modifiable lvalue, and implementations make it a call. Only the spelling
         *   location still knows the macro's name.
         */
        class ErrnoUseCollector : public clang::RecursiveASTVisitor<ErrnoUseCollector>
        {
        public:
            const clang::SourceManager*     source_manager = nullptr;
            const clang::LangOptions*       lang_options   = nullptr;
            bool                            writes         = false;
            std::vector<const clang::Expr*> calls;
            std::vector<const clang::Expr*> reads;
            std::vector<const clang::Expr*> written;

        public:
            bool VisitCallExpr(clang::CallExpr* call)
            {
                if (is_errno_setting_function(call->getDirectCallee()))
                {
                    calls.push_back(call);
                }
                return true;
            }

            // Any assignment to errno counts, not only 'errno = 0'. The distinction
            // would matter if this rule tried to decide *where* the clearing happens,
            // and it does not: a body that writes errno at all is engaging with it,
            // which is the point at which the question stops being answerable from one
            // syntax tree.
            //
            // **The left operand is not traversed**, and that is the whole point of
            // overriding Traverse rather than Visit. errno is rarely a plain object — the
            // C Standard allows any modifiable lvalue and implementations make it a call,
            // so 'errno = 0' is a whole subtree of references that all spell "errno". Left
            // to the base traversal every one of them lands in `reads`, and Rule 22.10
            // then reports a *test* of errno on the very assignment that Rule 22.8
            // requires — the two rules contradicting each other on one line. 18 of 23
            // findings across the reference set were that.
            //
            // A compound assignment does read errno, and is left alone: it is not the
            // clearing idiom, and widening the question from "is this a read" to "is
            // this a test" is a different rule than the one being fixed.
            bool TraverseBinaryOperator(clang::BinaryOperator* op)
            {
                if ((op != nullptr) && (op->getOpcode() == clang::BO_Assign) &&
                    names_errno(op->getLHS()))
                {
                    writes = true;
                    written.push_back(op->getLHS());
                    return TraverseStmt(op->getRHS());
                }

                return clang::RecursiveASTVisitor<ErrnoUseCollector>::TraverseBinaryOperator(
                    op);
            }

            bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
            {
                if (names_errno(reference))
                {
                    reads.push_back(reference);
                }
                return true;
            }

        private:
            bool names_errno(const clang::Expr* expr) const
            {
                if ((expr == nullptr) || !expr->getBeginLoc().isMacroID())
                {
                    return false;
                }
                return clang::Lexer::getImmediateMacroName(expr->getBeginLoc(), *source_manager,
                                                           *lang_options) == "errno";
            }
        };

        // Counts return statements (C has no nested functions, so the whole body
        // belongs to one function).
        class ReturnCounter : public clang::RecursiveASTVisitor<ReturnCounter>
        {
        public:
            uint32_t count = 0U;
            bool     VisitReturnStmt(clang::ReturnStmt*)
            {
                ++count;
                return true;
            }
        };

        // Collects every variable an expression *reads* by DeclRefExpr — used on a
        // for statement's controlling expression to learn which variables the loop
        // condition tests (R028 / 14.2). A variable modified by the update clause
        // is a genuine loop counter only if it also appears here.
        class VarRefCollector : public clang::RecursiveASTVisitor<VarRefCollector>
        {
        public:
            std::unordered_set<const clang::VarDecl*>* out = nullptr;

            bool VisitDeclRefExpr(clang::DeclRefExpr* ref)
            {
                if (const auto* var = llvm::dyn_cast<clang::VarDecl>(ref->getDecl()))
                {
                    out->insert(var);
                }
                return true;
            }
        };

        // Collects a function's ordinary labels and the labels its jumps target, so the
        // two can be compared (R056 / 2.6). A case or default label is part of a switch
        // statement rather than a label declaration and never appears here.
        class LabelCollector : public clang::RecursiveASTVisitor<LabelCollector>
        {
        public:
            std::vector<const clang::LabelStmt*>        declared;
            std::unordered_set<const clang::LabelDecl*> targeted;

            bool VisitLabelStmt(clang::LabelStmt* label)
            {
                declared.push_back(label);
                return true;
            }
            bool VisitGotoStmt(clang::GotoStmt* jump)
            {
                targeted.insert(jump->getLabel());
                return true;
            }
            bool VisitAddrLabelExpr(clang::AddrLabelExpr* address)
            {
                // '&&label' — the address is taken for a computed goto, so the label is
                // reachable even though no goto names it directly.
                targeted.insert(address->getLabel());
                return true;
            }
        };

        // The jumps in a block that may take control out of it without leaving the
        // function (R127 / 18.6): every goto -- whether its label lies inside the block
        // is the caller's question -- and each break or continue that no loop or switch
        // inside the block takes for its own. Lambda bodies are not part of the block.
        class BlockExitFinder : public clang::RecursiveASTVisitor<BlockExitFinder>
        {
        public:
            std::vector<const clang::Stmt*> exits;
            uint32_t                        loop_depth      = 0U;
            uint32_t                        breakable_depth = 0U;

            bool VisitGotoStmt(clang::GotoStmt* jump)
            {
                exits.push_back(jump);
                return true;
            }
            bool VisitIndirectGotoStmt(clang::IndirectGotoStmt* jump)
            {
                exits.push_back(jump);
                return true;
            }
            bool VisitBreakStmt(clang::BreakStmt* jump)
            {
                if (breakable_depth == 0U)
                {
                    exits.push_back(jump);
                }
                return true;
            }
            bool VisitContinueStmt(clang::ContinueStmt* jump)
            {
                if (loop_depth == 0U)
                {
                    exits.push_back(jump);
                }
                return true;
            }
            bool TraverseForStmt(clang::ForStmt* loop)
            {
                enter_loop();
                const bool proceed =
                    clang::RecursiveASTVisitor<BlockExitFinder>::TraverseForStmt(loop);
                leave_loop();

                return proceed;
            }
            bool TraverseWhileStmt(clang::WhileStmt* loop)
            {
                enter_loop();
                const bool proceed =
                    clang::RecursiveASTVisitor<BlockExitFinder>::TraverseWhileStmt(loop);
                leave_loop();

                return proceed;
            }
            bool TraverseDoStmt(clang::DoStmt* loop)
            {
                enter_loop();
                const bool proceed =
                    clang::RecursiveASTVisitor<BlockExitFinder>::TraverseDoStmt(loop);
                leave_loop();

                return proceed;
            }
            bool TraverseCXXForRangeStmt(clang::CXXForRangeStmt* loop)
            {
                enter_loop();
                const bool proceed =
                    clang::RecursiveASTVisitor<BlockExitFinder>::TraverseCXXForRangeStmt(loop);
                leave_loop();

                return proceed;
            }
            bool TraverseSwitchStmt(clang::SwitchStmt* choice)
            {
                ++breakable_depth;
                const bool proceed =
                    clang::RecursiveASTVisitor<BlockExitFinder>::TraverseSwitchStmt(choice);
                --breakable_depth;

                return proceed;
            }
            bool TraverseLambdaExpr(clang::LambdaExpr*)
            {
                return true;
            }

        private:
            void enter_loop()
            {
                ++loop_depth;
                ++breakable_depth;
            }
            void leave_loop()
            {
                --breakable_depth;
                --loop_depth;
            }
        };

        // Counts the potential side effects in a subtree: an assignment (simple or
        // compound), an increment or decrement, and a function call — the three forms
        // chapter 13 counts, its amplifications naming the function call explicitly.
        // Sub-expressions the language would not evaluate are counted too, which is
        // what Rules 13.3 and 13.6 both require.
        class SideEffectCounter : public clang::RecursiveASTVisitor<SideEffectCounter>
        {
        public:
            uint32_t count = 0U;

            bool VisitCallExpr(clang::CallExpr*)
            {
                ++count;
                return true;
            }
            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isAssignmentOp())
                {
                    ++count;
                }
                return true;
            }
            bool VisitUnaryOperator(clang::UnaryOperator* op)
            {
                if (op->isIncrementDecrementOp())
                {
                    ++count;
                }
                return true;
            }
        };

        /*
         *   What the standard library's own specification says a call to it modifies:
         *   a container, through one of its modifiers or the subscript of a map, which
         *   inserts; a stream, through an insertion or an extraction; and a file,
         *   through one of <cstdio>'s output functions. MISRA C++ Rules 28.3.1 and
         *   8.14.1 count these as persistent side effects; every other call stays
         *   passed over, being the undecidable half of both. Keyed on the class of the
         *   object the call is made on, never on the class that declares the member:
         *   the Microsoft library declares unordered_set's insert in an internal base.
         *   Defined in rules_cpp_predicates.cpp.
         */
        enum class LibraryEffect : uint8_t
        {
            None,
            Object, // the container or stream the call modifies, handed back in 'object'
            File    // a file, which the call reaches through no object the program names
        };

        LibraryEffect library_effect_of(const clang::CallExpr*      call,
                                        const clang::SourceManager& sources,
                                        const clang::Expr*&         object);

        // The library container an element is taken from by subscript, at, front or back,
        // or nullptr: what a write through such an element modifies.
        const clang::Expr* library_element_container(const clang::Expr*          expr,
                                                     const clang::SourceManager& sources);

        /*
         *   Whether a subtree contains a *persistent* side effect — one the standard's
         *   glossary says might affect the execution state where it stands: modifying
         *   an object, or accessing a volatile one. Rule 13.5 asks that of the
         *   right-hand operand of && and ||.
         *
         *   This is a different question from the one SideEffectCounter answers, and
         *   the two disagree in both directions on purpose. A volatile access counts
         *   here and not there: 13.5's definition names it, while counting it for 13.3
         *   would double-count the embedded idiom of incrementing a register. A
         *   function call counts there and not here: whether a callee's effects are
         *   persistent as its caller sees them is exactly the part of 13.5 that is
         *   undecidable, so a call is passed over rather than guessed at.
         */
        class PersistentEffectFinder : public clang::RecursiveASTVisitor<PersistentEffectFinder>
        {
        public:
            // The first one found, or nullptr. Kept as a node rather than a flag so a
            // finding can point at what has to move; Rule 13.1 needs that, Rule 13.5
            // only needs to know whether there is one.
            const clang::Stmt* at = nullptr;

            // Rule 13.5 only. The right operand of a *nested* logical operator is that
            // operator's own answer to give, so this scan stops there and one side
            // effect yields one finding; the left operand is still read, because no
            // nested operator answers for that. Rule 13.1 asks a different question —
            // whether the list contains one at all — and leaves this off.
            bool skip_nested_logical_rhs = false;

            // MISRA C++ Rule 8.14.1 only (R375, the user's readings R472-D1 and R472-D2):
            // set, a call the library specifies as modifying a container, a stream or a
            // file counts as well (library_effect_of), and the first throw expression is
            // kept in 'thrown' -- whether it leaves the function is the caller's to ask.
            // Neither is looked for inside a lambda the subtree holds, whose body runs
            // when it is called, nor in an operand that is never evaluated. Null, as for
            // every C rule, the scan is what it always was.
            const clang::SourceManager* library_sources = nullptr;
            const clang::CXXThrowExpr*  thrown          = nullptr;

        public:
            // The operand of sizeof or _Alignof is not evaluated, so nothing written
            // there happens at all. Rule 13.6 is what covers a side effect placed in
            // one.
            bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr*)
            {
                return true;
            }

            // The four below only count where the scan is: they traverse exactly what
            // the scan always did, so that an assignment is found where it was found.
            bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
            {
                ++lambda_depth;
                const bool proceed =
                    clang::RecursiveASTVisitor<PersistentEffectFinder>::TraverseLambdaExpr(
                        lambda);
                --lambda_depth;

                return proceed;
            }

            bool TraverseCXXNoexceptExpr(clang::CXXNoexceptExpr* expr)
            {
                ++unevaluated_depth;
                const bool proceed =
                    clang::RecursiveASTVisitor<PersistentEffectFinder>::TraverseCXXNoexceptExpr(
                        expr);
                --unevaluated_depth;

                return proceed;
            }

            bool TraverseCXXTypeidExpr(clang::CXXTypeidExpr* expr)
            {
                const bool unevaluated = (expr != nullptr) && !expr->isTypeOperand() &&
                                         !expr->isPotentiallyEvaluated();
                if (unevaluated)
                {
                    ++unevaluated_depth;
                }

                const bool proceed =
                    clang::RecursiveASTVisitor<PersistentEffectFinder>::TraverseCXXTypeidExpr(
                        expr);

                if (unevaluated)
                {
                    --unevaluated_depth;
                }

                return proceed;
            }

            bool TraverseDecltypeTypeLoc(clang::DecltypeTypeLoc type, bool qualifier)
            {
                ++unevaluated_depth;
                const bool proceed =
                    clang::RecursiveASTVisitor<PersistentEffectFinder>::TraverseDecltypeTypeLoc(
                        type, qualifier);
                --unevaluated_depth;

                return proceed;
            }

            bool VisitCallExpr(clang::CallExpr* call)
            {
                const clang::Expr* object = nullptr;
                LibraryEffect      effect = LibraryEffect::None;
                const clang::Expr* named  = nullptr;

                if ((library_sources == nullptr) || (lambda_depth != 0U) ||
                    (unevaluated_depth != 0U))
                {
                    return true;
                }

                effect = library_effect_of(call, *library_sources, object);
                if (effect == LibraryEffect::File)
                {
                    note(call);
                }
                else if ((effect == LibraryEffect::Object) && (object != nullptr))
                {
                    // A temporary the call is made on dies with the full expression, so
                    // nothing after it can tell; anything the program names does not.
                    named = object->IgnoreParens();
                    while (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(named))
                    {
                        named = cast->getSubExpr()->IgnoreParens();
                    }

                    if (!object->isPRValue() &&
                        !llvm::isa<clang::MaterializeTemporaryExpr>(named))
                    {
                        note(call);
                    }
                }

                return true;
            }

            bool VisitCXXThrowExpr(clang::CXXThrowExpr* expr)
            {
                if ((library_sources != nullptr) && (lambda_depth == 0U) &&
                    (unevaluated_depth == 0U) && (thrown == nullptr))
                {
                    thrown = expr;
                }

                return true;
            }

            bool TraverseBinaryOperator(clang::BinaryOperator* op)
            {
                if (skip_nested_logical_rhs &&
                    ((op->getOpcode() == clang::BO_LAnd) || (op->getOpcode() == clang::BO_LOr)))
                {
                    return TraverseStmt(op->getLHS());
                }

                return clang::RecursiveASTVisitor<
                    PersistentEffectFinder>::TraverseBinaryOperator(op);
            }

            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isAssignmentOp())
                {
                    note(op);
                }
                return true;
            }

            bool VisitUnaryOperator(clang::UnaryOperator* op)
            {
                if (op->isIncrementDecrementOp())
                {
                    note(op);
                }
                return true;
            }

            // A volatile *read*. This is the node the language inserts wherever a value
            // is taken from an lvalue, so it marks an access and nothing else: '&reg'
            // carries no such conversion and is not an access. A volatile write arrives
            // as an assignment above and needs no separate test.
            bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast)
            {
                if ((cast->getCastKind() == clang::CK_LValueToRValue) &&
                    cast->getSubExpr()->getType().isVolatileQualified())
                {
                    note(cast->getSubExpr());
                }
                return true;
            }

        private:
            // How many lambdas, and how many operands that are never evaluated, enclose
            // the node being visited; read only by the two kinds of effect above that
            // Rule 8.14.1 adds.
            uint32_t lambda_depth      = 0U;
            uint32_t unevaluated_depth = 0U;

            void note(const clang::Stmt* node)
            {
                if (at == nullptr)
                {
                    at = node;
                }
            }
        };

        /*
         *   One access to an object, as Rule 13.2 counts them, within a stretch of an
         *   expression that carries no sequence point.
         *
         *   'object' is the lvalue accessed, filled only where its identity can be
         *   compared -- a variable, a member chain, an element, a dereference
         *   (object_identity.hpp) -- which is what the object-identity clauses need.
         *   It was a VarDecl until 2026-10-16, so 's.a = s.a++', '*p = ( *p )++' and
         *   'f( r.n++, r.n )' were invisible to them. The volatile and atomic clauses
         *   count accesses by *type* and need no identity at all, so an access through
         *   any lvalue still contributes to those.
         */
        struct SequenceAccess
        {
            const clang::Expr* object      = nullptr;
            const clang::Expr* at          = nullptr;
            const clang::Stmt* owner       = nullptr; // a modification's own expression
            bool               modify      = false;
            bool               is_volatile = false;
            bool               is_atomic   = false;

            // Where this access sits under C++17's sequencing operators; see
            // SequenceAccessCollector::sequenced. Always empty in C, which has none of
            // them, so the C rule behaves exactly as it did.
            std::vector<std::pair<const clang::Stmt*, uint32_t>> order;
        };

        /*
         *   Every access in one sequence-point-free stretch of an expression, and the
         *   stretches nested inside it that have to be judged on their own.
         *
         *   The C Standard sequences four operators — &&, ||, ?: and the comma — and
         *   nothing else, so their operands are collected as separate stretches rather
         *   than descended into. That is deliberately coarser than the language's own
         *   partial order (an operand of a sequenced operator is still unsequenced with
         *   respect to whatever encloses the operator), and coarser in the safe
         *   direction: it can only fail to compare two accesses, never compare two that
         *   the language keeps apart.
         */
        class SequenceAccessCollector
            : public clang::RecursiveASTVisitor<SequenceAccessCollector>
        {
        public:
            std::vector<SequenceAccess>     accesses;
            std::vector<const clang::Expr*> subregions;

            // C++17 sequenced several expressions that C leaves unsequenced, and MISRA
            // C++ Rule 4.6.1's own note warns that code compliant with it may not work
            // under an earlier C++. Three of those matter here — assignment (compound
            // assignment included), the shifts, and subscripting all order their
            // operands left-to-right or right-to-left — and each becomes a region
            // boundary, so accesses on the two sides are never compared. Without it
            // 'a[ i ] = i++', which is well defined since C++17, would be reported.
            //
            // C++17 also gave an OVERLOADED operator the order of the built-in one it
            // stands for ([over.match.oper]), so 'out << n << n++' through a stream's
            // operator<< is as well defined as the shift. Until 2026-10-17 both a
            // compound assignment and every overloaded operator reached the default
            // traversal -- Clang gives the first a node class of its own, and the
            // second is a call -- so 'x += x++' and 'out << i << i++' were reported,
            // and once the object could be a member or a dereference so were 'r.n +=
            // r.n++' and '*q += ( *q )++'.
            bool is_cpp = false;

        public:
            bool TraverseBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isLogicalOp() || (op->getOpcode() == clang::BO_Comma))
                {
                    subregions.push_back(op->getLHS());
                    subregions.push_back(op->getRHS());

                    return true;
                }

                if (is_cpp && cpp_sequences_operands(op))
                {
                    walk_cpp_sequenced(op);

                    return true;
                }

                return clang::RecursiveASTVisitor<
                    SequenceAccessCollector>::TraverseBinaryOperator(op);
            }

            // A compound assignment is a node class of its own, so it never reaches the
            // override above; in C++ it is sequenced exactly as '=' is.
            bool TraverseCompoundAssignOperator(clang::CompoundAssignOperator* op)
            {
                if (is_cpp)
                {
                    walk_cpp_sequenced(op);

                    return true;
                }

                return clang::RecursiveASTVisitor<
                    SequenceAccessCollector>::TraverseCompoundAssignOperator(op);
            }

            // An overloaded operator whose built-in counterpart C++17 sequences: its
            // operands are ordered as that one's are, each against the other.
            bool TraverseCXXOperatorCallExpr(clang::CXXOperatorCallExpr* call)
            {
                if (!is_cpp || !cpp_sequences_overloaded(call->getOperator()))
                {
                    return clang::RecursiveASTVisitor<
                        SequenceAccessCollector>::TraverseCXXOperatorCallExpr(call);
                }

                uint32_t argument = 0U;
                for (argument = 0U; argument < call->getNumArgs(); ++argument)
                {
                    walk_branch(call, argument, call->getArg(argument));
                }

                return true;
            }

            // Subscripting is sequenced left-to-right in C++17 for the same reason.
            bool TraverseArraySubscriptExpr(clang::ArraySubscriptExpr* subscript)
            {
                if (!is_cpp)
                {
                    return clang::RecursiveASTVisitor<
                        SequenceAccessCollector>::TraverseArraySubscriptExpr(subscript);
                }

                walk_branch(subscript, 0U, subscript->getBase());
                walk_branch(subscript, 1U, subscript->getIdx());

                return true;
            }

            bool TraverseConditionalOperator(clang::ConditionalOperator* op)
            {
                subregions.push_back(op->getCond());
                subregions.push_back(op->getTrueExpr());
                subregions.push_back(op->getFalseExpr());

                return true;
            }

            // Not evaluated, so nothing in it is accessed at all.
            bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr*)
            {
                return true;
            }

            // A lambda as what happens where it is written: each capture is initialized
            // there -- a copy reads the object, an init-capture's initializer is
            // evaluated -- and the body runs when the lambda is called, which is not
            // part of this expression at all. Each statement of the body is a full
            // expression of its own and is judged as one. An implicit capture is
            // initialized as an explicit one is, so it is read too, at the capture
            // default, which is where Clang's own -Wunsequenced places it.
            //
            // Until 2026-10-18 the body was traversed as an operand, so 'n +=
            // std::count_if( b, e, [k = 0]( std::int32_t v) mutable { ++k; return
            // v > k; } )' reported the body's read of k against its own
            // increment, two statements apart.
            bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
            {
                uint32_t index = 0U;

                for (index = 0U; index < lambda->capture_size(); ++index)
                {
                    static_cast<void>(
                        TraverseLambdaCapture(lambda, lambda->capture_begin() + index,
                                              lambda->capture_init_begin()[index]));
                }

                return true;
            }

            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isAssignmentOp())
                {
                    note(op->getLHS(), op, true);
                }
                return true;
            }

            bool VisitUnaryOperator(clang::UnaryOperator* op)
            {
                if (op->isIncrementDecrementOp())
                {
                    note(op->getSubExpr(), op, true);
                }
                return true;
            }

            // Reading a value out of an lvalue. This is the one node the language
            // inserts wherever an object is read, so it marks every read and nothing
            // else — taking an address carries no such conversion.
            bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast)
            {
                if (cast->getCastKind() == clang::CK_LValueToRValue)
                {
                    note(cast->getSubExpr(), nullptr, false);
                }
                return true;
            }

        public:
            // Whether two accesses are ordered by one of C++17's sequencing operators.
            //
            // Each access carries the path of sequencing ancestors above it, as
            // (node, which operand) pairs. Two accesses are ordered exactly when their
            // paths reach a common node by different operands: that node put one before
            // the other. Where the paths diverge on the node itself, or one of them ends
            // first, nothing has ordered them and they still race.
            static bool sequenced(const SequenceAccess& first, const SequenceAccess& second)
            {
                const std::size_t depth = std::min(first.order.size(), second.order.size());
                std::size_t       step  = 0U;

                for (step = 0U; step < depth; ++step)
                {
                    if (first.order[step].first != second.order[step].first)
                    {
                        return false; // different subtrees; nothing above ordered them
                    }

                    if (first.order[step].second != second.order[step].second)
                    {
                        return true; // one operand of a sequencing node, then the other
                    }
                }

                return false;
            }

        private:
            // The operators C++17 gave a defined order that C does not. Assignment
            // sequences its right operand before its left; the shifts and subscripting
            // sequence left before right. In each case the two sides cannot race — which
            // way round they go does not matter here, only that they are ordered.
            static bool cpp_sequences_operands(const clang::BinaryOperator* op)
            {
                const clang::BinaryOperatorKind kind = op->getOpcode();

                return op->isAssignmentOp() || (kind == clang::BO_Shl) ||
                       (kind == clang::BO_Shr);
            }

            // The same operators written as overloads, with the three a built-in
            // already makes a sequence point of -- '&&', '||' and the comma -- and
            // '->*', which C++17 orders too. An overload of any of them evaluates both
            // operands, so the two are ordered against each other and nothing more.
            static bool cpp_sequences_overloaded(clang::OverloadedOperatorKind kind)
            {
                switch (kind)
                {
                case clang::OO_LessLess:
                case clang::OO_GreaterGreater:
                case clang::OO_Equal:
                case clang::OO_PlusEqual:
                case clang::OO_MinusEqual:
                case clang::OO_StarEqual:
                case clang::OO_SlashEqual:
                case clang::OO_PercentEqual:
                case clang::OO_CaretEqual:
                case clang::OO_AmpEqual:
                case clang::OO_PipeEqual:
                case clang::OO_LessLessEqual:
                case clang::OO_GreaterGreaterEqual:
                case clang::OO_Subscript:
                case clang::OO_ArrowStar:
                case clang::OO_AmpAmp:
                case clang::OO_PipePipe:
                case clang::OO_Comma:
                    return true;
                default:
                    return false;
                }
            }

            // A built-in operator C++17 sequences. Not a subregion: its operands are
            // sequenced against *each other* and against nothing else, so removing them
            // from the region would hide a real conflict with a sibling. '( index++) +
            // values[ index ]' is undefined in C++17 too — the subscript orders its own
            // operands and says nothing about the other operand of the '+'.
            void walk_cpp_sequenced(clang::BinaryOperator* op)
            {
                if (op->isAssignmentOp())
                {
                    // The assignment's own write is sequenced after *both* operands, so
                    // it cannot race with anything inside either — a third branch says
                    // exactly that. It still races with a sibling outside the
                    // assignment, which is what keeps '( a = 1) + ( a = 2 )' reported:
                    // nothing above those two ordered them.
                    path.emplace_back(op, 2U);
                    note(op->getLHS(), op, true);
                    path.pop_back();
                }

                walk_branch(op, 0U, op->getLHS());
                walk_branch(op, 1U, op->getRHS());
            }

            // Traverse one operand of a sequencing node, with that node on the path.
            void walk_branch(const clang::Stmt* node, uint32_t branch, clang::Stmt* operand)
            {
                if (operand == nullptr)
                {
                    return;
                }

                path.emplace_back(node, branch);
                static_cast<void>(
                    clang::RecursiveASTVisitor<SequenceAccessCollector>::TraverseStmt(operand));
                path.pop_back();
            }

            std::vector<std::pair<const clang::Stmt*, uint32_t>> path;

            void note(const clang::Expr* target, const clang::Stmt* owner, bool modify)
            {
                const clang::Expr* stripped = target->IgnoreParenImpCasts();
                SequenceAccess     access;

                access.at          = stripped;
                access.owner       = owner;
                access.modify      = modify;
                access.order       = path;
                access.is_volatile = target->getType().isVolatileQualified();
                access.is_atomic   = target->getType()->isAtomicType();

                if (is_comparable_object(stripped))
                {
                    access.object = stripped;
                }

                accesses.push_back(access);
            }
        };

        /*
         *   Every block-scope pointer object a function body declares. Rule 8.13 judges
         *   only pointers whose every use is inside one function, which is what makes
         *   the question decidable there; a file-scope one can be written through from a
         *   unit this pass never sees.
         */
        class LocalPointerCollector : public clang::RecursiveASTVisitor<LocalPointerCollector>
        {
        public:
            std::vector<const clang::VarDecl*>* out = nullptr;

            bool VisitVarDecl(clang::VarDecl* declaration)
            {
                if (declaration->hasLocalStorage() &&
                    !llvm::isa<clang::ParmVarDecl>(declaration))
                {
                    out->push_back(declaration);
                }
                return true;
            }
        };

        /*
         *   Every function whose identifier is named for anything but a call — which is
         *   to say every function whose address may have been taken.
         *
         *   Rule 8.13 asks this before offering to qualify a parameter, since a
         *   parameter's type is part of the function's type and an address already taken
         *   would no longer match. It is collected **once per translation unit**: asking
         *   it per function meant a whole-unit traversal per function, which on SQLite's
         *   amalgamation turned a 1.7-second run into a 150-second one.
         */
        class FunctionAddressCollector
            : public clang::RecursiveASTVisitor<FunctionAddressCollector>
        {
        public:
            std::unordered_set<const clang::FunctionDecl*>* out = nullptr;

            bool TraverseCallExpr(clang::CallExpr* call)
            {
                // The callee position is a call, not an address; everything else in the
                // expression is still examined.
                uint32_t index = 0U;
                for (index = 0U; index < call->getNumArgs(); ++index)
                {
                    TraverseStmt(call->getArg(index));
                }
                return true;
            }

            bool VisitDeclRefExpr(clang::DeclRefExpr* ref)
            {
                const auto* function = llvm::dyn_cast<clang::FunctionDecl>(ref->getDecl());
                if (function != nullptr)
                {
                    out->insert(function->getCanonicalDecl());
                }
                return true;
            }
        };

        /*
         *   Every reference to one object within a body, and whether a lambda in it
         *   captures the object by reference -- a capture is not a DeclRefExpr, so the
         *   references alone would not show it.
         */
        class PointerRefCollector : public clang::RecursiveASTVisitor<PointerRefCollector>
        {
        public:
            const clang::VarDecl*                  target                = nullptr;
            bool                                   captured_by_reference = false;
            std::vector<const clang::DeclRefExpr*> uses;

            bool VisitDeclRefExpr(clang::DeclRefExpr* ref)
            {
                if (ref->getDecl() == target)
                {
                    uses.push_back(ref);
                }
                return true;
            }

            bool VisitLambdaExpr(clang::LambdaExpr* lambda)
            {
                for (const clang::LambdaCapture& capture : lambda->captures())
                {
                    if (capture.capturesVariable() && (capture.getCapturedVar() == target) &&
                        (capture.getCaptureKind() == clang::LCK_ByRef))
                    {
                        captured_by_reference = true;
                    }
                }
                return true;
            }
        };

        /*
         *   Which of the mutex-type names an expression mentions.
         */
        class MutexNameFinder : public clang::RecursiveASTVisitor<MutexNameFinder>
        {
        public:
            bool saw_timed     = false;
            bool saw_recursive = false;
            bool saw_any       = false;

            bool VisitDeclRefExpr(clang::DeclRefExpr* ref)
            {
                const clang::IdentifierInfo* identifier = ref->getDecl()->getIdentifier();
                if (identifier == nullptr)
                {
                    return true;
                }

                const llvm::StringRef name = identifier->getName();
                if (name == "mtx_timed")
                {
                    saw_timed = true;
                    saw_any   = true;
                }
                else if ((name == "mtx_plain") || (name == "mtx_recursive"))
                {
                    saw_recursive = saw_recursive || (name == "mtx_recursive");
                    saw_any       = true;
                }
                return true;
            }
        };

        /*
         *   What a mutex was created able to do, as far as one translation unit says.
         */
        enum class MutexKind : uint8_t
        {
            Timed,    // mtx_timed was named in the type
            NotTimed, // a type was written out and mtx_timed was not among it
            Unknown   // initialised more than one way, or in a way this cannot read
        };

        /*
         *   Every mutex a translation unit initialises, and with what.
         *
         *   The type is read by *name*: mtx_plain, mtx_timed and mtx_recursive are an
         *   implementation's to number, so looking for a reference to mtx_timed is the
         *   only reading that holds wherever <threads.h> came from. A mutex initialised
         *   twice with different types is recorded as Unknown rather than guessed at.
         */
        class MutexInitCollector : public clang::RecursiveASTVisitor<MutexInitCollector>
        {
        public:
            std::unordered_map<const clang::VarDecl*, MutexKind>* out = nullptr;

            // Rule 22.18 asks a different question of the same initialiser: a mutex
            // created with mtx_recursive may be locked again by the thread that holds
            // it, and one created without it may not.
            std::unordered_set<const clang::VarDecl*>* recursive = nullptr;

            bool VisitCallExpr(clang::CallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                    (callee->getIdentifier()->getName() != "mtx_init") ||
                    (call->getNumArgs() < 2U))
                {
                    return true;
                }

                const auto* op = llvm::dyn_cast<clang::UnaryOperator>(
                    call->getArg(0U)->IgnoreParenImpCasts());
                if ((op == nullptr) || (op->getOpcode() != clang::UO_AddrOf))
                {
                    return true;
                }

                const auto* ref =
                    llvm::dyn_cast<clang::DeclRefExpr>(op->getSubExpr()->IgnoreParenImpCasts());
                if (ref == nullptr)
                {
                    return true;
                }

                const auto* mutex = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
                if (mutex == nullptr)
                {
                    return true;
                }

                MutexNameFinder finder;

                finder.TraverseStmt(call->getArg(1U));

                note(mutex, kind_of(finder));
                if ((recursive != nullptr) && finder.saw_recursive)
                {
                    recursive->insert(mutex);
                }
                return true;
            }

        private:
            void note(const clang::VarDecl* mutex, MutexKind kind)
            {
                const std::unordered_map<const clang::VarDecl*, MutexKind>::iterator found =
                    out->find(mutex);

                if (found == out->end())
                {
                    out->emplace(mutex, kind);
                }
                else if (found->second != kind)
                {
                    found->second = MutexKind::Unknown;
                }
            }

            static MutexKind kind_of(const MutexNameFinder& finder)
            {
                if (finder.saw_timed)
                {
                    return MutexKind::Timed;
                }

                return finder.saw_any ? MutexKind::NotTimed : MutexKind::Unknown;
            }
        };

        /*
         *   C's four name spaces. A name in one does not collide with the same name in
         *   another — 'struct count' and an object 'count' coexist — so chapter 5's
         *   comparisons have to carry the kind alongside the name.
         */
        enum class NameSpaceKind : uint8_t
        {
            Ordinary, // objects, functions, typedef names, enumeration constants
            Tag,      // structure, union and enumeration tags
            Label,    // statement labels, which have function scope
            Member    // the members of one structure or union
        };

        /*
         *   One scope's declared names, held twice because chapter 5 asks two different
         *   questions of them.
         *
         *   Rule 5.3 (hiding) needs the *exact* ordinary names visible from an enclosing
         *   scope. Rule 5.2 (distinctness) needs, per name space, the names reduced to
         *   the prefix an implementation is obliged to tell apart — so that two spellings
         *   a toolchain could confuse land on the same key.
         */
        struct Scope
        {
            std::unordered_set<std::string> ordinary; // full names, for Rule 5.3
            std::unordered_set<std::string> tags;     // full tag names, for Rule 5.3

            // "<name space>:<significant prefix>" -> the first name declared under it.
            std::unordered_map<std::string, std::string> distinct; // for Rule 5.2
        };

        /*
         *   The names a unit declares at file scope in one name space, each with where it
         *   is first declared. Rule 5.3 asks whether an inner declaration hides one of
         *   them, and an outer name declared only further down the file hides nothing
         *   yet -- so the place is kept beside the name.
         */
        using FileScopeNames = std::unordered_map<std::string, clang::SourceLocation>;

        /*
         *   Every rule detector. One RecursiveASTVisitor drives all rules in a single
         *   traversal; each Visit* method implements one construct's rules. The methods
         *   are grouped by MISRA chapter and defined in the matching
         *   rules_controlflow/switch/functions.cpp; the cross-chapter helpers and the
         *   entry point are in rules.cpp.
         */
        // Counts the calls in an expression, for MISRA C++:2023 Rule 9.5.2. Creating an
        // object of class type and using an overloaded operator both count as calls, and
        // Clang gives each of those its own node, so counting the three node kinds is
        // the whole of it.
        class CallCounter : public clang::RecursiveASTVisitor<CallCounter>
        {
        public:
            uint32_t count = 0U;

            bool VisitCallExpr(clang::CallExpr*)
            {
                ++count;
                return true;
            }

            bool VisitCXXConstructExpr(clang::CXXConstructExpr*)
            {
                ++count;
                return true;
            }
        };

        // Finds the first reference to a non-static member of the enclosing class, for
        // MISRA C++:2023 Rule 18.3.3. Both spellings count: an explicit this->member and
        // the implicit form, which Clang gives a CXXThisExpr of its own.
        class MemberUseFinder : public clang::RecursiveASTVisitor<MemberUseFinder>
        {
        public:
            clang::SourceLocation location;

            bool VisitMemberExpr(clang::MemberExpr* expr)
            {
                if (location.isInvalid() &&
                    llvm::isa<clang::CXXThisExpr>(expr->getBase()->IgnoreParenImpCasts()))
                {
                    location = expr->getBeginLoc();
                }
                return true;
            }

            bool VisitCXXThisExpr(clang::CXXThisExpr* expr)
            {
                if (location.isInvalid())
                {
                    location = expr->getBeginLoc();
                }
                return true;
            }
        };

        // Whether a range-based for modifies the range it walks, as C++ Rule 10.1.1
        // counts a modification: its variable is a reference to non-const, or the
        // begin() it calls is a non-const member -- or a free begin() taking the range
        // by reference to non-const. @p unreadable is the answer where the loop's own
        // statements cannot be read. Defined in rules_declarations.cpp, beside the
        // pointer walk that shares it with MutationFinder.
        bool range_loop_writes(const clang::CXXForRangeStmt* loop, bool unreadable);

        // How many of a call's arguments come before the one its callee's first parameter
        // takes: one for an overloaded operator that is a member with an implicit object
        // -- or a static one -- whose object is argument 0, and none otherwise. A lambda
        // called is such an operator, so `set( &a, 5 )` passes `&a` as argument 1 to
        // parameter 0. Defined in rules_declarations.cpp.
        uint32_t leading_object_arguments(const clang::CallExpr* call);

        // The function type a call through a pointer to member function calls, `( a.*f
        // )()` or `( p->*f )()`, whose method qualifiers say whether it may change the
        // object; null for any other call, or where the type cannot be read. Defined in
        // rules_declarations.cpp.
        const clang::FunctionProtoType*
        member_pointer_call_type(const clang::CXXMemberCallExpr* call);

        /*
         *   Answers one question about a set of variables: can anything in the statement
         *   walked change one of them?
         *
         *   C++ has three spellings for changing something and all three are checked:
         *   writing to it, binding it to a non-const reference, and taking an address of
         *   it into a pointer that can write through it. A const reference or a pointer
         *   to const is not a mutation and is deliberately not reported.
         *
         *   Two rules ask it. Rule 9.5.1 (R384) asks whether a loop can change its own
         *   counter, bound or step; Rule 10.1.1 (R392) asks whether a function changes
         *   what a reference parameter refers to. It is the same walk, so it is written
         *   once.
         */
        class MutationFinder : public clang::RecursiveASTVisitor<MutationFinder>
        {
        public:
            const std::set<const clang::VarDecl*>* targets = nullptr;
            bool                                   escaped = false;

            // Whether a range-based for over a target counts as changing it. Rule 10.1.1
            // says it does: the loop calls begin() on the range, and the implicit this
            // of a non-const member function is a modification in that rule's terms.
            // RecursiveASTVisitor does not visit the loop's implicit `__range` binding,
            // so without this the call is never seen. Rule 9.5.1 does not ask it.
            bool count_range_loops = false;

            // Whether an address of the target is left for the caller to follow. Rule
            // 10.1.1 sets it: its deep reading follows `&r` to where it lands, so
            // `const T *q = &r` reads nothing and `T *q = &r` hands the object on, where
            // this visitor would count both -- it reads the address's own type, which is
            // never a pointer to const. The other rules keep the count.
            bool leave_addresses = false;

        public:
            bool VisitCXXForRangeStmt(clang::CXXForRangeStmt* loop)
            {
                if (count_range_loops && range_loop_writes(loop, true))
                {
                    note(loop->getRangeInit());
                }

                return true;
            }

            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isAssignmentOp())
                {
                    note(op->getLHS());
                }

                return true;
            }

            bool VisitUnaryOperator(clang::UnaryOperator* op)
            {
                if (op->isIncrementDecrementOp())
                {
                    note(op->getSubExpr());
                }
                else if ((op->getOpcode() == clang::UO_AddrOf) && !leave_addresses)
                {
                    // Only an address that could be written through -- read off the
                    // address's own type, which is a pointer to const only where the
                    // object is const: '&i' handed to something taking a pointer to
                    // const is still counted, its conversion coming after it. A rule
                    // that follows the address to where it lands sets leave_addresses.
                    //
                    // In a template '&t' has a dependent type, which is not a pointer
                    // type, so getPointeeType() answers with a *null* QualType — and
                    // asking a null QualType whether it is const dereferences null. A
                    // dependent target counts as writable, which is the direction that
                    // suppresses a finding rather than inventing one.
                    const clang::QualType pointee = op->getType()->getPointeeType();

                    if (pointee.isNull() || !pointee.isConstQualified())
                    {
                        note(op->getSubExpr());
                    }
                }

                return true;
            }

            // A call is where the standard's own non-compliant example lives: passing
            // the loop counter to a parameter taking a non-const reference lets the
            // callee change it, and nothing at the call site says so.
            bool VisitCallExpr(clang::CallExpr* call)
            {
                // Calling a **non-const member function** on the object can change it,
                // and says nothing at the call site about doing so. This is the common
                // case in C++ and its absence was a false positive on the first cut:
                // 'values.begin()' on a container parameter reads as no mutation at all
                // unless the constness of the member is asked about.
                if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
                {
                    const clang::CXXMethodDecl* method = member->getMethodDecl();
                    if ((method != nullptr) && !method->isConst() && !method->isStatic())
                    {
                        note(member->getImplicitObjectArgument());
                    }

                    // A call through a pointer to member function names no method, and
                    // the pointer's type says whether the function is const: `( a.*f
                    // )()` with `void ( Node::*f )()` may change a. Until 2026-10-18 it
                    // was taken as changing nothing.
                    const clang::FunctionProtoType* type = member_pointer_call_type(member);
                    if ((method == nullptr) && (type != nullptr) &&
                        !type->getMethodQuals().hasConst())
                    {
                        note(member->getImplicitObjectArgument());
                    }
                }

                // An operator on a class type is a call, and its left operand is the
                // object. 'x = X{}' is a CXXOperatorCallExpr rather than a
                // BinaryOperator, so the assignment logic above never sees it — the
                // third time in this project that difference has cost a finding.
                if (const auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call))
                {
                    const auto* method =
                        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(op->getDirectCallee());
                    if ((method != nullptr) && !method->isConst() && (op->getNumArgs() > 0U))
                    {
                        note(op->getArg(0U));
                    }
                }

                note_reference_arguments(call);

                return true;
            }

            // Constructing an object from the target is a call like any other, and the
            // constructor's parameters decide the same question. 'std::lock_guard g{ m }'
            // takes its mutex by non-const reference and locks it.
            bool VisitCXXConstructExpr(clang::CXXConstructExpr* construct)
            {
                note_construct_arguments(construct);

                return true;
            }

            // Binding to a non-const reference in a declaration is the third spelling.
            bool VisitVarDecl(clang::VarDecl* declaration)
            {
                const clang::QualType type = declaration->getType();
                if (type->isLValueReferenceType() && !type->getPointeeType().isConstQualified())
                {
                    note(declaration->getInit());
                }

                return true;
            }

            // A braced list binding an element to a member of the aggregate it builds
            // that is a reference to non-const: `RefAgg a{ n }` with `Node &r` the member
            // binds n as `Node &r = n` would, which is the third spelling. The traversal
            // visits the written form, and its semantic form is read, whose elements are
            // the bases and then the named members in order. Until 2026-10-18 the list
            // was not read at all.
            bool VisitInitListExpr(clang::InitListExpr* list)
            {
                if (!list->isSyntacticForm())
                {
                    return true;
                }

                const clang::InitListExpr* semantic =
                    list->isSemanticForm() ? list : list->getSemanticForm();
                if ((semantic == nullptr) || semantic->isGLValue())
                {
                    return true;
                }

                // A constructor the compiler calls to convert an element is in the
                // semantic form alone, which the traversal does not visit: `Job job{ n,
                // 1U }` with `Toucher( Node & )` converting n into a member binds n to a
                // reference to non-const there. Until 2026-10-18 it was not seen.
                if (semantic != list)
                {
                    for (const clang::Expr* each : semantic->inits())
                    {
                        note_constructions(each);
                    }
                }

                const clang::RecordDecl* record = semantic->getType()->getAsRecordDecl();
                if ((record == nullptr) || (record->getDefinition() == nullptr))
                {
                    return true;
                }

                record = record->getDefinition();

                const clang::FieldDecl* only = semantic->getInitializedFieldInUnion();
                if (record->isUnion())
                {
                    if ((only != nullptr) && (semantic->getNumInits() != 0U) &&
                        writable_reference(only->getType()))
                    {
                        note(semantic->getInit(0U));
                    }

                    return true;
                }

                const auto* derived = llvm::dyn_cast<clang::CXXRecordDecl>(record);
                uint32_t    index   = (derived != nullptr) ? derived->getNumBases() : 0U;

                for (const clang::FieldDecl* field : record->fields())
                {
                    if (field->isUnnamedBitField())
                    {
                        continue;
                    }

                    if (index >= semantic->getNumInits())
                    {
                        break;
                    }

                    if (writable_reference(field->getType()))
                    {
                        note(semantic->getInit(index));
                    }
                    ++index;
                }

                return true;
            }

            // An rvalue reference counts as well as an lvalue one: passing an object to
            // 'T &&' is how it is moved from, and a move takes its contents. That is
            // also why the parameter cannot then be const — you cannot move out of a
            // const object.
            static bool writable_reference(clang::QualType parameter)
            {
                return parameter->isReferenceType() &&
                       !parameter->getPointeeType().isConstQualified();
            }

        private:
            // The arguments a constructor call binds to reference parameters it may
            // change them through.
            void note_construct_arguments(const clang::CXXConstructExpr* construct)
            {
                const clang::CXXConstructorDecl* constructor = construct->getConstructor();
                if (constructor == nullptr)
                {
                    return;
                }

                uint32_t       index = 0U;
                const uint32_t count =
                    std::min(static_cast<uint32_t>(construct->getNumArgs()),
                             static_cast<uint32_t>(constructor->getNumParams()));

                for (index = 0U; index < count; ++index)
                {
                    if (writable_reference(constructor->getParamDecl(index)->getType()))
                    {
                        note(construct->getArg(index));
                    }
                }
            }

            // Every constructor call in a part of a list's semantic form, which the
            // traversal does not reach. Bounded by the expression, as the list is.
            void note_constructions(const clang::Stmt* node)
            {
                if (node == nullptr)
                {
                    return;
                }

                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(node))
                {
                    note_construct_arguments(construct);
                }

                for (const clang::Stmt* child : node->children())
                {
                    note_constructions(child);
                }
            }

            // The arguments a call passes to non-const reference parameters.
            //
            // The callee's *declaration* is asked first, because that is where the
            // parameter types are after any template substitution — 'std::move' has
            // parameter 'T &&', which collapses to an ordinary 'T &' once instantiated,
            // and only the specialization records that. Reading the callee expression's
            // type instead answered the uninstantiated form and missed every move.
            //
            // A call through a function pointer has no declaration to ask, so the
            // callee's type is the fallback — which is the case that made the walker
            // report a callback parameter of exactly the kind this rule describes.
            //
            // An overloaded operator that is a member -- a lambda called, a functor, a
            // std::function -- takes its object as argument 0, so the arguments are
            // read one along from the parameters (leading_object_arguments). Until
            // 2026-10-18 they were paired from 0, and `set( n, 5 )` into a lambda taking
            // `Node &` read n against the `int32_t` after it.
            void note_reference_arguments(const clang::CallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                const uint32_t             offset = leading_object_arguments(call);
                uint32_t                   index  = 0U;

                if (callee != nullptr)
                {
                    for (index = offset; (index < call->getNumArgs()) &&
                                         ((index - offset) < callee->getNumParams());
                         ++index)
                    {
                        if (writable_reference(callee->getParamDecl(index - offset)->getType()))
                        {
                            note(call->getArg(index));
                        }
                    }

                    return;
                }

                clang::QualType type = call->getCallee()->IgnoreParenImpCasts()->getType();
                if (type->isPointerType() || type->isReferenceType())
                {
                    type = type->getPointeeType();
                }

                const auto* prototype = type->getAs<clang::FunctionProtoType>();
                if (prototype == nullptr)
                {
                    return;
                }

                for (index = 0U;
                     (index < call->getNumArgs()) && (index < prototype->getNumParams());
                     ++index)
                {
                    if (writable_reference(prototype->getParamType(index)))
                    {
                        note(call->getArg(index));
                    }
                }
            }

            void note(const clang::Expr* expr)
            {
                const clang::Expr* current = expr;

                for (;;)
                {
                    if (current == nullptr)
                    {
                        return;
                    }

                    current = current->IgnoreParenImpCasts();

                    // A member or an element **is** part of the object, so writing one
                    // writes the object. Stopping at the first node that is not a plain
                    // name missed 'target.field = 0' entirely — the commonest way of all
                    // to modify something through a reference.
                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        current = member->getBase();
                        continue;
                    }

                    if (const auto* element =
                            llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        current = element->getBase();
                        continue;
                    }

                    // A member named through a pointer to member, `a.*pm`, is a member
                    // too.
                    if (const auto* selection = llvm::dyn_cast<clang::BinaryOperator>(current))
                    {
                        if (selection->getOpcode() == clang::BO_PtrMemD)
                        {
                            current = selection->getLHS();
                            continue;
                        }
                    }

                    // A reference bound with braces, `Node &r{ n }`, binds the one
                    // element: the list is that object.
                    if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(current))
                    {
                        if (list->isGLValue() && (list->getNumInits() == 1U))
                        {
                            current = list->getInit(0U);
                            continue;
                        }
                    }

                    break;
                }

                const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(current);
                if (named == nullptr)
                {
                    return;
                }

                const auto* variable = llvm::dyn_cast<clang::VarDecl>(named->getDecl());
                if ((variable != nullptr) && (targets->count(variable) != 0U))
                {
                    escaped = true;
                }
            }
        };

        /*
         *   Whether a function returns a particular parameter, directly or as one of its
         *   members. Read by Rule 10.1.1: handing a parameter back through a writable
         *   return type is a reason its target cannot be const.
         */
        class ParameterReturnFinder : public clang::RecursiveASTVisitor<ParameterReturnFinder>
        {
        public:
            const clang::ParmVarDecl* target = nullptr;
            bool                      found  = false;

        public:
            bool VisitReturnStmt(clang::ReturnStmt* statement)
            {
                const clang::Expr* value = statement->getRetValue();

                for (;;)
                {
                    if (value == nullptr)
                    {
                        return true;
                    }

                    value = value->IgnoreParenImpCasts();

                    if (const auto* address = llvm::dyn_cast<clang::UnaryOperator>(value))
                    {
                        if (address->getOpcode() != clang::UO_AddrOf)
                        {
                            return true;
                        }

                        value = address->getSubExpr();
                        continue;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value))
                    {
                        value = member->getBase();
                        continue;
                    }

                    break;
                }

                const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(value);
                found = found || ((named != nullptr) && (named->getDecl() == target));

                return true;
            }
        };

        // What a C++ call does with an object handed to it (Rule 8.13's walk, and C++
        // 10.1.1's): reads it, modifies it, or -- a const member returning a reference or
        // a pointer to non-const -- hands back something that has to be followed further.
        enum class ObjectCallEffect : uint8_t
        {
            Reads,
            Modifies,
            YieldsReference,
            YieldsPointer
        };

        /*
         *   One initializer in both of Clang's forms, related to each other.
         *
         *   Chapter 9's rules are about the list AS WRITTEN, but the question each asks of
         *   a written value -- which sub-object it lands in, and whether it survives -- is
         *   one Clang has already answered in the semantic form, with every brace that was
         *   left out filled in and every overridden value dropped. The two forms share
         *   their leaf expressions, so a written value can be looked up in the semantic
         *   one. Re-deriving C's current-object rules here instead is what gave `{ .s = {
         *   1, 2 }, 3 }` to the wrong member and `{ 0, 1, 2, .z = 3 }` a duplicate it does
         *   not have.
         */
        struct InitialiserForms
        {
            // Every expression the semantic form holds, implicit conversions aside.
            std::unordered_set<const clang::Expr*> present;

            // The semantic list each value was placed in.
            std::unordered_map<const clang::Expr*, const clang::InitListExpr*> parent;

            // The semantic lists that correspond to a list the programmer braced. Any
            // other list in the semantic form is one a left-out brace implied.
            std::unordered_set<const clang::InitListExpr*> braced;

            // The values written behind a designator.
            std::unordered_set<const clang::Expr*> designated;

            // Values a later designator partly overrode -- a structure copied whole and
            // then one of its members designated (DesignatedInitUpdateExpr).
            std::vector<const clang::Expr*> partly_overridden;

            void build(const clang::InitListExpr* semantic);
            void collect_semantic(const clang::Expr* expr, const clang::InitListExpr* holder);
            void collect_written(const clang::InitListExpr* written);
            bool designated_only(const clang::Expr* expr) const;
            bool any_leaf_present(const clang::InitListExpr* written) const;
        };

        /*
         *   R302 (MISRA C++ 0.1.1): what the instantiations of one template the unit
         *   made found, held until the traversal is over. A finding in a template's
         *   code is reported only where every instantiation the unit analysed found
         *   it, at the pattern's place, and none where the pattern holds a constexpr if
         *   -- the value one instantiation leaves unread another may read
         *   (rules_cpp_writes.cpp).
         */
        struct WritePatternFindings
        {
            uint32_t instantiations = 0U;
            bool     constexpr_if   = false;

            // By the place's raw encoding and the message: where, and how many of the
            // instantiations found it.
            std::map<std::pair<clang::SourceLocation::UIntTy, std::string>,
                     std::pair<clang::SourceLocation, uint32_t>>
                findings;
        };

        class RuleVisitor : public clang::RecursiveASTVisitor<RuleVisitor>
        {
        public:
            // What kind of resource a library function hands out, which decides what
            // would release it. Rule 22.1's vocabulary.
            enum class ResourceKind
            {
                None,
                Stream,
                Memory
            };

            // What one reference to a resource-holding variable does with it.
            enum class ResourceUse
            {
                Safe,    // read, tested, or handed to a library function that neither
                         // keeps it nor hands it back where the result is used
                Release, // handed to the function that gives it back
                Write,   // the target of a plain assignment standing as a statement
                Escape   // anything else, including anything not recognised
            };

        public:
            RuleVisitor(clang::ASTContext& context, Violations& out, const Catalog& catalog,
                        const MacroFacts& macros, clang::Preprocessor& preprocessor,
                        const DirectiveDiagnostics& diagnostics);

            // The ID to report for a guideline both standards state identically — and
            // there are 97 of those, which is why the C++ rule set is as cheap as it is.
            // The detector is written once and reports whichever catalog entry belongs
            // to the unit in hand; RuleReporter's gate is the backstop, not this.
            //
            // Only for rules that are genuinely the same requirement. Where the C++
            // statement differs — a wider scope, another exception — it gets its own
            // method, because a detector that quietly means two different things is the
            // defect this project has already paid for once (R096).
            const char* twin(const char* c_id, const char* cpp_id) const
            {
                return is_cpp ? cpp_id : c_id;
            }

            bool analysing_cpp() const
            {
                return is_cpp;
            }

            // Template instantiations are traversed; the pattern alone is not enough.
            //
            // RecursiveASTVisitor visits an uninstantiated template's body but produces
            // nothing useful from it, because a dependent expression has no type, no
            // resolved callee and no chosen overload — and most of chapter 6 onwards
            // asks exactly those questions. Measured before this was turned on: an
            // ordinary function carrying two defects yielded three findings, and the
            // *same body* written as a function template or as a method of a class
            // template yielded **none at all**. On a header-only template library that
            // is silence mistaken for a clean result, which is the worst answer a static
            // analyser can give.
            //
            // So the instantiations are analysed, which is what every established C++
            // analyser does. Two consequences, and both are handled rather than
            // tolerated:
            //
            //   - **The same written line is reached once per instantiation.** A
            //     template used with four types would report its defect four times.
            //     RuleReporter deduplicates by physical location, which is the same
            //     machinery the header-reporting gap needs.
            //   - **Instantiations of library templates are traversed too**, and their
            //     bodies live in system headers. The reporter's main-file guard drops
            //     those findings, so they cost time rather than noise.
            //
            // What this does *not* buy is a defect in a template nobody instantiates.
            // That needs the pattern, and the pattern cannot answer a typed question — it
            // is a separate decision, deliberately not taken here. A question about the
            // template *as written* is another matter: the pattern of every template the
            // unit instantiates is traversed too, with a body, and R474 asks it there
            // (in_generated_code); R336 asks the instantiation, which keeps the binding
            // the pattern made.
            bool shouldVisitTemplateInstantiations() const
            {
                return true;
            }

            // Whether the traversal is inside a template instantiation rather than
            // code somebody wrote.
            //
            // Instantiating substitutes types into the pattern and **manufactures
            // nodes that carry the pattern's source locations**. A rule that asks what
            // the source *says* then reads text belonging to something else entirely:
            // 'void f( int32_t (&v)[ N ] )' instantiated with N = 4 grows an integer
            // literal 4 whose location points at the letter N, so Rule 5.13.4 reported
            // a missing unsigned suffix on a literal nobody wrote.
            //
            // The division is: a rule about **meaning** wants the instantiation, where
            // the types are known — that is the whole reason instantiations are
            // traversed. A rule about **spelling** wants the pattern, and gets it,
            // because the pattern is traversed too. So the lexical rules abstain here.
            bool in_template_instantiation() const
            {
                return instantiation_depth != 0U;
            }

            // Whether the traversal is inside code the compiler generated from a template
            // -- an instantiation of a function, a class or a variable -- as opposed to
            // code somebody wrote. Unlike in_template_instantiation, an explicit
            // specialization is written code here, and so are the members of an explicit
            // specialization of a class; and the default member initializers of an
            // implicit class instantiation, and a variable template's instantiations, are
            // generated, which instantiation_depth does not count. R474 asks this: a
            // question about a template's definition as written has its answer in the
            // template, where the instantiation's collapsed types would give another.
            bool in_generated_code() const
            {
                return (generated_depth != 0U) || (shadow_generated != 0U);
            }

            // Rule 22.1's questions, public because its collector — which walks a body
            // once and is defined beside the rule — is the main caller of them.
            ResourceKind acquired_resource_of(const clang::VarDecl* declaration) const;
            ResourceKind acquired_by_assignment(const clang::BinaryOperator* op,
                                                const clang::VarDecl*&       variable) const;
            ResourceKind acquisition_lost(const clang::CallExpr* call) const;
            ResourceKind library_acquisition(const clang::Expr* value,
                                             bool               by_assignment) const;
            ResourceUse  classify_resource_use(const clang::DeclRefExpr* reference,
                                               ResourceKind              kind) const;
            bool         library_call_keeps_claim(const clang::CallExpr* call,
                                                  const clang::Stmt*     argument,
                                                  llvm::StringRef        name) const;
            bool         address_taken_of(const clang::Expr* lvalue) const;
            bool         result_only_tested(const clang::Expr* expr) const;

        public:
            // --- Chapter 15 (Control flow) — rules_controlflow.cpp
            bool VisitIfStmt(clang::IfStmt* statement);
            bool VisitForStmt(clang::ForStmt* statement);
            bool VisitWhileStmt(clang::WhileStmt* statement);
            bool VisitDoStmt(clang::DoStmt* statement);
            bool VisitGotoStmt(clang::GotoStmt* statement);
            bool VisitIndirectGotoStmt(clang::IndirectGotoStmt* statement);

            // --- MISRA C++:2023 chapter 9 (Statements) — rules_cpp_statements.cpp
            //     Only what C has no node for; the rest rides on chapter 15 via twin().
            bool VisitCXXForRangeStmt(clang::CXXForRangeStmt* statement);

            // --- MISRA C++:2023 casts, classes and overloads — rules_cpp_declarations.cpp
            //     None of these is a twin: C either has no such construct or states a
            //     different requirement about it. The language gate silences them on C.
            bool VisitCStyleCastExpr(clang::CStyleCastExpr* expr);
            bool VisitCXXFunctionalCastExpr(clang::CXXFunctionalCastExpr* expr);
            bool VisitCXXReinterpretCastExpr(clang::CXXReinterpretCastExpr* expr);
            bool VisitCXXTypeidExpr(clang::CXXTypeidExpr* expr);
            bool VisitGCCAsmStmt(clang::GCCAsmStmt* statement);
            bool VisitCXXRecordDecl(clang::CXXRecordDecl* decl);

            // --- MISRA C++ Rule 15.0.1 (R415) — rules_cpp_special.cpp
            enum class SpecialMemberKind : uint8_t
            {
                CopyConstructor,
                MoveConstructor,
                CopyAssignment,
                MoveAssignment
            };

            static const clang::CXXMethodDecl*
            declared_special_member(const clang::CXXRecordDecl* record, SpecialMemberKind kind);
            void check_special_member_coherence(const clang::CXXRecordDecl* record);
            void check_customized_destructor(const clang::CXXRecordDecl* record);
            void check_special_member_categories(const clang::CXXRecordDecl* record);
            void check_public_base_destructor(const clang::CXXRecordDecl* record);

            // File-scope assembly already has a Visit method, for Dir 4.3; this is
            // called from it rather than declaring a second one.
            void check_asm_declaration(clang::SourceLocation location);
            bool is_in_system_macro(clang::SourceLocation location) const;

            // --- MISRA C++:2023 singles added with the class group
            bool        VisitOffsetOfExpr(clang::OffsetOfExpr* expr);
            void        check_cpp_bitfield_type(const clang::FieldDecl* field);
            void        check_defined_escapes(clang::SourceLocation location);
            static bool is_defined_escape(char character);
            bool        enumerators_fit(const clang::EnumDecl*  declaration,
                                        const clang::FieldDecl* field) const;
            void        check_errno_assignment(const clang::BinaryOperator* op);
            bool        names_errno(const clang::Expr* expr) const;
            void        check_concatenated_prefixes(const clang::StringLiteral* literal);
            std::string encoding_prefix_at(clang::SourceLocation location) const;
            void        check_range_initializer(const clang::CXXForRangeStmt* statement);
            void        check_conversion_statement(const clang::Stmt* statement);
            void        check_conversion_statements(const clang::CompoundStmt* block);
            void        check_virtual_base_cast(const clang::ExplicitCastExpr* expr,
                                                clang::QualType source, clang::QualType target);
            void        check_function_decay(const clang::ImplicitCastExpr* cast);

            // R354 (C++ 7.11.2) — an array passed as an argument loses its bound.
            void        check_array_decay(const clang::ImplicitCastExpr* cast);
            const clang::Expr* call_taking_argument(const clang::Expr* expr) const;
            void        check_global_namespace_declaration(const clang::Decl* declaration);
            void        check_global_inline_namespace(const clang::NamespaceDecl* space);
            static bool is_function_type_parameter(const clang::Decl* declaration);
            void        check_internal_linkage_form(const clang::NamedDecl* declaration);
            void        check_volatile_use(const clang::DeclaratorDecl* declaration);
            static bool is_virtual_base_of(const clang::CXXRecordDecl* base,
                                           const clang::CXXRecordDecl* derived);
            static bool is_symmetrical_operator(clang::OverloadedOperatorKind kind);

            // --- MISRA C++:2023 inheritance and construction — rules_cpp_classes.cpp
            void check_main_identifier(const clang::FunctionDecl* function);
            void check_mixed_virtual_inheritance(const clang::CXXRecordDecl* record);

            // R335 (C++ 6.4.2) — a derived class declaring a name that stops member
            // lookup before it reaches an inherited function of the same name.
            void check_concealed_base_functions(const clang::CXXRecordDecl* record);
            static void
            collect_concealing_names(const clang::CXXRecordDecl*                     record,
                                     std::map<std::string, const clang::NamedDecl*>& declared,
                                     std::set<const clang::CXXMethodDecl*>&          overridden,
                                     std::set<std::string>& introduced);
            static bool is_concealable_member(const clang::CXXMethodDecl* method);

            // R336 (C++ 6.4.3) — a name a dependent base declares, resolved by
            // unqualified lookup, in an instantiated class and in the out-of-line
            // initializer of its static data member.
            void check_dependent_base_lookup(const clang::CXXRecordDecl* record);
            void check_dependent_base_static_initializer(const clang::VarDecl* variable);

            // R413 (C++ 13.3.4) — a pointer to member function that may point at a
            // virtual one, compared with something other than nullptr.
            void check_member_pointer_comparison(const clang::BinaryOperator* op);
            bool is_potentially_virtual_member_pointer(const clang::Expr* expr) const;

            // R416 (C++ 15.0.2) — the signatures a user-provided copy or move member
            // should have.
            void check_special_member_signature(const clang::CXXMethodDecl* method);

            // R311 (C++ 4.1.2) — a feature the C++ Standard has deprecated.
            void check_deprecated_features(const clang::FunctionDecl* function);

            // R344 (C++ 6.8.4) — a member returning a reference to its own object
            // should be ref-qualified so a temporary cannot call it.
            void        check_this_returning_ref_qualifier(const clang::CXXMethodDecl* method);
            bool        has_rvalue_overload(const clang::CXXMethodDecl* method) const;
            bool        same_parameter_types(const clang::CXXMethodDecl* left,
                                             const clang::CXXMethodDecl* right) const;
            void        check_assignment_signature(const clang::CXXMethodDecl* method);
            static bool copied_operand_is_const(const clang::CXXMethodDecl* method);
            static bool returns_reference_to(const clang::CXXMethodDecl* method,
                                             const clang::CXXRecordDecl* owner);
            static bool is_declared_nothrow(const clang::CXXMethodDecl* method);
            static std::string throwing_move_message();
            void               check_virtual_specifiers(const clang::CXXMethodDecl* method);
            void        check_override_default_arguments(const clang::CXXMethodDecl* method);
            void        check_constructor_initialization(const clang::CXXConstructorDecl* ctor);
            void        check_defaulted_constructor(const clang::CXXConstructorDecl* ctor);
            void        check_synthesized_constructors(const clang::CXXRecordDecl* record);
            void        check_aggregate_object(const clang::VarDecl* variable);
            void        check_aggregate_allocation(const clang::CXXNewExpr* expr);
            bool        member_left_uninitialized(const clang::FieldDecl*     field,
                                                  const clang::CXXRecordDecl* record) const;
            bool        default_initialization_leaves_value(clang::QualType type,
                                                            uint32_t        depth) const;
            static bool inherits_a_constructor(const clang::UsingDecl*     inheriting,
                                               const clang::CXXRecordDecl* record);
            std::vector<std::string>
                               aggregate_members_left(const clang::QualType created) const;
            static std::string member_list(const std::vector<std::string>& names);
            static bool        default_construction_deleted(const clang::CXXRecordDecl* record,
                                                            uint32_t                    depth);
            void        check_initializer_list_constructor(const clang::CXXRecordDecl* record);
            bool        default_arguments_agree(const clang::ParmVarDecl* derived,
                                                const clang::ParmVarDecl* base) const;
            static void collect_base_kinds(const clang::CXXRecordDecl*            record,
                                           std::set<const clang::CXXRecordDecl*>& virtual_bases,
                                           std::set<const clang::CXXRecordDecl*>& direct_bases);
            static bool is_empty_base(const clang::CXXRecordDecl* record);
            static bool
            is_initializer_list_constructor(const clang::CXXConstructorDecl* constructor);

            // --- MISRA C++:2023 explicit casts and ellipsis arguments — rules_cpp_casts.cpp
            void check_cpp_explicit_cast(const clang::ExplicitCastExpr* expr);
            void check_qualifier_removal(const clang::ExplicitCastExpr* expr,
                                         clang::QualType source, clang::QualType target);
            void check_function_pointer_cast(const clang::ExplicitCastExpr* expr,
                                             clang::QualType source, clang::QualType target);
            void check_cast_to_pointer(const clang::ExplicitCastExpr* expr,
                                       clang::QualType source, clang::QualType target);
            void check_pointer_to_integer(const clang::ExplicitCastExpr* expr,
                                          clang::QualType source, clang::QualType target);
            void check_ellipsis_arguments(const clang::CallExpr* call);
            static bool is_function_pointer_like(clang::QualType type);
            bool        names_pointer_sized_integer(const clang::ExplicitCastExpr* expr) const;

            // --- MISRA C++:2023 allocation and ownership — rules_cpp_memory.cpp
            bool VisitCXXNewExpr(clang::CXXNewExpr* expr);
            bool VisitCXXDeleteExpr(clang::CXXDeleteExpr* expr);
            bool VisitCXXConstructExpr(clang::CXXConstructExpr* expr);
            bool is_nothrow_placement(const clang::CXXNewExpr* expr) const;
            void check_discarded_algorithm_result(const clang::CallExpr* call);

            // --- MISRA C++:2023 exceptions and expressions — rules_cpp_exceptions.cpp
            bool VisitCXXThrowExpr(clang::CXXThrowExpr* expr);
            bool TraverseCXXCatchStmt(clang::CXXCatchStmt* statement);
            bool TraverseCXXTryStmt(clang::CXXTryStmt* statement);
            bool TraverseCXXRecordDecl(clang::CXXRecordDecl* record);
            bool TraverseCXXMethodDecl(clang::CXXMethodDecl* method);
            bool TraverseCXXConstructorDecl(clang::CXXConstructorDecl* constructor);
            bool TraverseCXXDestructorDecl(clang::CXXDestructorDecl* destructor);
            bool TraverseCXXConversionDecl(clang::CXXConversionDecl* conversion);
            void enter_function_scope(clang::FunctionDecl* function);
            void leave_function_scope();
            bool TraverseNamespaceDecl(clang::NamespaceDecl* space);
            bool TraverseWhileStmt(clang::WhileStmt* loop);
            bool TraverseIfStmt(clang::IfStmt* statement);
            bool TraverseSwitchStmt(clang::SwitchStmt* statement);

            // R334 (C++ 6.4.1) — a variable hiding one declared further out, on a scope
            // stack of its own; see the note on the implementation for why it is not
            // chapter 5's.
            void        open_shadow_scope();
            void        close_shadow_scope();
            void        note_shadowing_declaration(const clang::NamedDecl* declaration);
            void        note_class_scope(const clang::CXXRecordDecl* record);
            static bool is_constructor_parameter(const clang::NamedDecl* declaration);
            static bool is_parameter_of_definition(const clang::ParmVarDecl* parameter);
            uint32_t    open_semantic_scopes(const clang::FunctionDecl* function);
            bool        TraverseTranslationUnitDecl(clang::TranslationUnitDecl* unit);
            bool        TraverseClassTemplateSpecializationDecl(
                clang::ClassTemplateSpecializationDecl* specialization);
            bool TraverseClassTemplatePartialSpecializationDecl(
                clang::ClassTemplatePartialSpecializationDecl* specialization);
            bool traverse_specialization_scope(clang::ClassTemplateSpecializationDecl* record,
                                               bool                                    partial);
            bool TraverseVarDecl(clang::VarDecl* variable);
            bool TraverseVarTemplateSpecializationDecl(
                clang::VarTemplateSpecializationDecl* specialization);
            void check_lambda_default_capture(const clang::LambdaExpr* lambda);
            bool is_transient_lambda(const clang::LambdaExpr* lambda) const;
            bool TraverseLambdaExpr(clang::LambdaExpr* expr);
            void check_catch_by_reference(const clang::CXXCatchStmt* statement);
            void check_function_try_block(const clang::FunctionDecl* function);

            // R429 (C++ 18.3.1) — main should have a last-ditch catch-all.
            void        check_main_catch_all(const clang::FunctionDecl* function);
            static bool has_catch_all(const clang::CXXTryStmt* statement);
            void        check_exception_unfriendly(const clang::FunctionDecl* function);
            void        note_global_delete(const clang::FunctionDecl* function);
            void        check_global_delete_pair();
            void        check_cpp_unary_arithmetic(const clang::UnaryOperator* op);
            bool        VisitTypeLoc(clang::TypeLoc location);
            void        check_vector_of_bool(const clang::TypeLoc& location);
            void        check_move_argument(const clang::CallExpr* call);

            // R474 (C++ 28.6.2) — a forwarding reference passed on without std::forward,
            // and std::forward given another type or applied to anything else.
            void check_forwarding_reference_use(const clang::CallExpr* call);
            void check_forward_call(const clang::CallExpr*                     call,
                                    llvm::ArrayRef<clang::TemplateArgumentLoc> written);
            static const clang::TemplateTypeParmType*
            forwarding_reference_parameter(const clang::ParmVarDecl* parameter);
            static bool
            std_forwarding_callee(const clang::CallExpr* call, llvm::StringRef name,
                                  llvm::ArrayRef<clang::TemplateArgumentLoc>& written,
                                  bool&                                       only_std);
            static bool forwards_as_declared(llvm::ArrayRef<clang::TemplateArgumentLoc> written,
                                             const clang::ParmVarDecl*          parameter,
                                             const clang::TemplateTypeParmType* own);
            static std::string forward_spelling(const clang::ParmVarDecl*          parameter,
                                                const clang::TemplateTypeParmType* own);
            static bool        declared_auto_forwarding(const clang::ValueDecl* declaration);
            static bool        binds_like_a_parameter(const clang::ValueDecl* declaration);
            static bool        names_decltype_of(clang::QualType         given,
                                                 const clang::ValueDecl* entity);
            static const clang::TemplateTypeParmType*
            enclosing_template_parameter(const clang::ParmVarDecl* parameter);
            static const clang::ParmVarDecl* forwarded_member_of(const clang::Expr* argument,
                                                                 std::string&       members);
            bool in_type_or_requirement(const clang::Expr* expr) const;

            // R475 (C++ 28.6.3) — an object read while it may have been moved from.
            void check_moved_from_paths(const clang::Stmt* body);
            void walk_moves(const clang::Stmt* statement, MoveState& state, MoveJumps& jumps,
                            bool report);
            void walk_move_loop(const clang::Stmt* condition_variable,
                                const clang::Expr* condition, const clang::Stmt* each_iteration,
                                const clang::Stmt* body, const clang::Expr* increment,
                                bool condition_first, MoveState& state, MoveJumps& jumps,
                                bool report);
            void walk_move_expression(const clang::Stmt* expression, MoveState& state,
                                      bool report);
            static void merge_moves(MoveState& into, const MoveState& from);
            static bool ends_the_path(const clang::Stmt* statement);
            void        check_move_and_use_together(const clang::Stmt*    statement,
                                                    const clang::VarDecl* moved);
            void        check_moved_reference_parameters(const clang::FunctionDecl* function);
            void        collect_moved_objects(
                const clang::Stmt*                                                    statement,
                std::vector<std::pair<const clang::VarDecl*, clang::SourceLocation>>& out,
                bool into_lambdas) const;
            const clang::VarDecl* moved_from_object(const clang::Expr* expr) const;
            static bool names_std_function(const clang::CallExpr* call, llvm::StringRef name);
            static bool is_unique_pointer(clang::QualType type);
            static std::string moved_from_message(llvm::StringRef name);
            static std::string moved_round_loop_message(llvm::StringRef name);

            // --- MISRA C++:2023 objects, enumerations and classes — rules_cpp_objects.cpp
            bool VisitDeclStmt(clang::DeclStmt* statement);

            // R397 (C++ 10.3.1) — an unnamed namespace written in a header, and
            // R328 (C++ 6.0.3) — an inline namespace opened at global scope.
            bool VisitNamespaceDecl(clang::NamespaceDecl* space);

            // R328 (C++ 6.0.3) — a using-directive written in the global namespace.
            bool VisitUsingDirectiveDecl(clang::UsingDirectiveDecl* directive);

            // R328 (C++ 6.0.3) — a using-declaration written at global scope.
            bool VisitUsingDecl(clang::UsingDecl* declaration);

            // R326 (C++ 6.0.1) — a block scope declaration that reads as something
            // other than what it is: the most vexing parse, and a parenthesised name.
            void check_visually_ambiguous_declaration(const clang::DeclStmt* statement);
            bool has_parenthesised_declarator(const clang::VarDecl* variable) const;
            void check_cpp_static_storage(const clang::VarDecl* variable);

            // R392 (C++ 10.1.1) — a pointer or reference parameter whose target could
            // have been const-qualified.
            void check_cpp_const_parameters(const clang::FunctionDecl* function);
            bool reference_target_is_modified(const clang::ParmVarDecl* parameter,
                                              const clang::Stmt*        body) const;
            bool reference_use_writes_deep(const clang::DeclRefExpr* use) const;
            bool returns_writable_handle(const clang::FunctionDecl* function,
                                         const clang::ParmVarDecl*  parameter) const;
            bool initializers_modify(const clang::FunctionDecl* function,
                                     const clang::ParmVarDecl* parameter, bool reference) const;

            // R401 (C++ 11.6.1) — a variable defined without a value.
            void check_explicit_initializer(const clang::VarDecl* variable);
            bool defined_without_value(const clang::VarDecl* variable) const;
            static const clang::VarDecl* same_variable_in(const clang::Stmt*    body,
                                                          const clang::VarDecl* variable);

            // R342 (C++ 6.8.2) — a reference or pointer to one of the function's own
            // automatic objects, handed to the caller by a return or by a throw.
            void check_returned_local(const clang::Expr* value, clang::SourceLocation location,
                                      bool thrown);
            void check_returned_lambda(const clang::Expr*    value,
                                       clang::SourceLocation location);
            static const clang::LambdaExpr* returned_lambda(const clang::Expr* value);
            static bool        has_automatic_storage(const clang::VarDecl* variable);
            clang::QualType    current_return_type() const;
            static std::string returned_local_message(llvm::StringRef name, bool reference,
                                                      bool thrown);

            /**
             * @brief  R342's message for a value that may be any of several of the
             *         function's own objects; for one object that is every way the value
             *         can go, returned_local_message's.
             * @param  objects    The objects of the frame the value may be, at least one.
             * @param  reference  True where a reference is handed out, false a pointer.
             * @param  thrown     True where the value is thrown rather than returned.
             * @param  every      False where an arm of a conditional is none of them, so
             *                    that they are handed out only where that arm is not chosen.
             * @return The finding's text.
             */
            static std::string
            returned_locals_message(const std::vector<const clang::NamedDecl*>& objects,
                                    bool reference, bool thrown, bool every);

            /**
             * @brief  Rule 6.8.2's own syntax: whether a returned or thrown value may be,
             *         on some execution, an object the function's own frame owns.
             * @param  value    The expression returned or thrown.
             * @param  address  True to ask of a pointer value, false of a reference.
             * @param  objects  Receives each object of the frame the value may be.
             * @param  every    Receives false where an arm of a conditional on the way is
             *                  none of them, true where every way the value can go is one.
             * @return True where some source of the value is such an object; read by R342
             *         to report and by R341 to leave the return to it.
             */
            bool frame_objects_returned(const clang::Expr* value, bool address,
                                        std::vector<const clang::NamedDecl*>& objects,
                                        bool&                                 every) const;

            /**
             * @brief  R342 asked of a body the traversal never enters -- a generic
             *         lambda's specialization -- under that body's own return type.
             * @param  function  The specialization whose returns and throws are asked.
             * @param  body      Its body.
             */
            void        check_returned_locals_in(const clang::FunctionDecl* function,
                                                 const clang::Stmt*         body);
            void        check_null_pointer_constant(const clang::CastExpr* cast);
            void        check_cpp_enum_declaration(const clang::EnumDecl* declaration);
            void        check_array_variable(const clang::VarDecl* variable);
            void        check_member_access_uniformity(const clang::CXXRecordDecl* record);
            void        check_implicit_conversion_member(const clang::FunctionDecl* function);
            static bool all_enumerators_are_default(const clang::EnumDecl* declaration);

            void check_bitfield_declared(const clang::FieldDecl* field);
            void check_cpp_function_declaration(const clang::FunctionDecl* function);
            bool is_permitted_reinterpret(const clang::CXXReinterpretCastExpr* expr) const;
            static std::string c_style_cast_message();
            static std::string asm_declaration_message();

            // --- Chapter 16 (Switch statements) — rules_switch.cpp
            bool VisitSwitchStmt(clang::SwitchStmt* statement);

            // --- Chapter 17 (Functions) — rules_functions.cpp
            bool VisitFunctionDecl(clang::FunctionDecl* function);
            void check_function_body(clang::FunctionDecl* function, const clang::Stmt* whole);
            void check_generic_lambda_specializations(const clang::LambdaExpr* expr);

            // --- MISRA C++ lifetime and exception escape — rules_cpp_lifetime.cpp
            void check_dynamic_type_in_lifetime(const clang::FunctionDecl* function);
            void check_dynamic_type_in_member_initializers(const clang::CXXRecordDecl* record);
            void report_dynamic_type_uses(const clang::Stmt* code, bool constructing);
            void check_escaping_exception(const clang::FunctionDecl* function);

            // R341 (C++ 6.8.1) -- an object reached outside its lifetime, asked of each
            // definition (check_function_body): after a block ended it explicitly, a union
            // member whose lifetime the block has not begun, through a reference or a
            // pointer left on a temporary, and -- through Clang's lifetime analysis -- a
            // pointer or a view kept past the scope of what it refers to.
            void check_object_lifetime(clang::FunctionDecl* function, const clang::Stmt* whole);
            void check_lifetime_in_block(const clang::CompoundStmt* block,
                                         const LifetimeUses&        uses,
                                         const clang::FunctionDecl* function);
            void check_union_lifetime(const clang::CompoundStmt* block,
                                      const LifetimeUses&        uses);
            void check_dangling_references(const clang::Stmt* whole, const LifetimeUses& uses,
                                           const clang::FunctionDecl* function);
            void check_returned_storage(const clang::Stmt* whole, const LifetimeUses& uses,
                                        const clang::FunctionDecl* function);
            void check_lifetime_flow(clang::FunctionDecl* function, const clang::Stmt* whole,
                                     const LifetimeUses& uses);
            bool dangling_binding(const clang::Expr* value, LifetimeWarning kind,
                                  const clang::FunctionDecl* function,
                                  const LifetimeUses&        uses) const;
            bool lifetime_warning_applies(const LifetimeDiagnostic&  record,
                                          const clang::FunctionDecl* function) const;
            bool returns_object_of_temporary(const clang::Expr* value) const;
            bool designates_local_by_letter(const clang::Expr* value, bool reference) const;

            // Chapter 18 owns the subscript node: R122 (18.1) is the only rule about
            // where a subscript lands.
            bool VisitArraySubscriptExpr(clang::ArraySubscriptExpr* subscript);

            // Called once after the traversal, for the chapter-22 threading rules that
            // are answered over the whole unit rather than at any single node.
            void check_thread_object_lifecycle();
            // R302 (C++ 0.1.1) -- the findings in templates' code, reported where every
            // instantiation the unit made agrees (rules_cpp_writes.cpp). Public for the
            // same reason: run_rules calls it once the traversal is done.
            void report_unnecessary_write_patterns();
            // Dir 4.8's whole-unit pass, read once the traversal is done — public for the
            // same reason as the one above: run_rules is what calls it.
            void check_opaque_types();
            // Dir 1.2's own nodes. Public because the traversal dispatches on them.
            bool VisitStmtExpr(clang::StmtExpr* expression);
            bool VisitBinaryConditionalOperator(clang::BinaryConditionalOperator* choice);
            bool VisitCaseStmt(clang::CaseStmt* statement);
            bool VisitCallExpr(clang::CallExpr* call);
            // A library call a system header's macro writes as something else
            // (library_call_expanded_at), which no VisitCallExpr sees.
            bool VisitExpr(clang::Expr* expr);
            bool VisitBinaryOperator(clang::BinaryOperator* op);
            bool VisitUnaryOperator(clang::UnaryOperator* op);
            bool VisitDeclRefExpr(clang::DeclRefExpr* ref);
            bool VisitVarDecl(clang::VarDecl* decl);
            bool VisitVAArgExpr(clang::VAArgExpr* expr);

            // --- Chapter 9 (Initialization) — rules_init.cpp. A compound literal is an
            //     initializer; chapter 8 checks the type it names from here.
            bool VisitCompoundLiteralExpr(clang::CompoundLiteralExpr* expr);

            // --- Chapter 8 (Declarations and definitions) — rules_declarations.cpp
            bool VisitEnumDecl(clang::EnumDecl* decl);
            bool VisitFileScopeAsmDecl(clang::FileScopeAsmDecl* decl);

            // --- Chapter 18 (Pointers and arrays) — rules_pointers.cpp
            bool VisitRecordDecl(clang::RecordDecl* decl);
            bool VisitFieldDecl(clang::FieldDecl* decl);

            // --- Chapter 7 (Literals and constants) — rules_literals.cpp
            bool VisitIntegerLiteral(clang::IntegerLiteral* literal);
            bool VisitFloatingLiteral(clang::FloatingLiteral* literal);

            // --- Chapter 10 (The essential type model) — rules_essential.cpp
            bool VisitExplicitCastExpr(clang::ExplicitCastExpr* cast);

            // --- Chapter 11 (Pointer type conversions) — rules_conversions.cpp
            bool VisitCastExpr(clang::CastExpr* cast);

            // --- MISRA C++ chapter 7 (Standard conversions) — rules_cpp_types.cpp.
            //     Called from VisitCastExpr above: in C++ every conversion leaves a
            //     cast node, so the whole chapter reads one kind of node.
            void check_conversion_from_bool(const clang::CastExpr* cast);
            void check_conversion_to_bool(const clang::CastExpr* cast);
            void check_character_conversion(const clang::CastExpr* cast);
            bool in_same_category_equality(const clang::Expr* conversion,
                                           CppCategory        category) const;
            bool in_unevaluated_operand(const clang::Expr* expr) const;
            bool written_in_system_macro(const clang::Expr* expr) const;
            bool assigns_to_single_bit_field(const clang::Expr* conversion) const;

            // Where a conversion to bool sits. Rule 7.0.2 answers differently for a
            // pointer depending on it: a pointer tested in a condition is idiomatic and
            // excepted, while 'bool b = p;' is the mistake the rule is about.
            enum class BoolContext : uint8_t
            {
                Assignment,      // an initializer, an assignment, an argument, a return
                Contextual,      // a condition, a logical operand, the '?' selector
                WhileDeclaration // 'while ( T x = f() )', which exception 4 permits
            };

            BoolContext bool_conversion_context(const clang::Expr* conversion) const;

            void check_bitwise_operand_types(clang::BinaryOperator* op);

            // --- MISRA C++ Rule 10.2.3 (R396) — rules_cpp_types.cpp. It lives beside
            //     chapter 7 because it asks chapter 7's question of one more category:
            //     an unscoped enumeration with no fixed underlying type has a range the
            //     implementation chooses, so its numeric value means nothing portable.
            void check_enum_value_use(clang::BinaryOperator* op);
            void check_enum_value_cast(const clang::CastExpr* cast);
            void check_enum_switch(clang::SwitchStmt* statement);
            void note_character_switch(clang::SwitchStmt* statement);
            void mark_conversions(const clang::Expr* expr);

            // The conversions a character switch performs, which Rule 7.0.3 must not
            // report — see note_character_switch. Filled as the switch is visited,
            // which is before its children, so the cast visitor can consult it.
            std::unordered_set<const clang::Expr*> character_switch_conversions;
            void report_enum_value(const clang::Expr* operand, const char* where);
            bool holds_every_enum_value(clang::QualType target, const clang::EnumDecl* source);
            void check_complement_operand_type(clang::UnaryOperator* op);
            void report_signed_bit_operand(const clang::Expr* operand, const char* role);
            bool shift_left_operand_excepted(const clang::Expr* left, const clang::Expr* right);

            // --- MISRA C++ Rule 7.0.5 (R351) — rules_cpp_types.cpp. Asked of the built-in
            //     operators rather than the casts, because what the rule judges is an
            //     operand against the type its operator computes in. Called from the
            //     binary, unary and conditional visitors.
            void check_arithmetic_conversions(const clang::BinaryOperator* op);
            void check_promoted_operand(const clang::UnaryOperator* op);
            void check_conditional_conversions(const clang::ConditionalOperator* op);
            void judge_operand_conversion(const clang::Expr* operand, clang::QualType computed,
                                          const char* role, bool usual);

            // The type the built-in type rules give an expression as written, worked out
            // from the standard's types of its operands -- a bit-field read as the
            // smallest type that holds it -- and kept per node (rules_cpp_types.cpp).
            // Rules 7.0.5 and 7.0.6 both read it.
            clang::QualType standard_type_of(const clang::Expr* written);
            clang::QualType standard_promoted_type_of(const clang::Expr* written);
            NumericType     standard_numeric_type_of(const clang::Expr* written);
            bool            standard_reading_differs(const clang::Expr* written);
            std::unordered_map<const clang::Expr*, clang::QualType> standard_types;

            /**
             * @brief Whether a node is in a template's pattern rather than in code with
             *        types: Rules 7.0.5 and 7.0.6 are asked of instantiations only.
             * @param node The statement or expression.
             * @return     True when the first declaration or lambda above it is templated.
             */
            bool in_template_pattern(const clang::Stmt* node) const;

            // --- MISRA C++ Rule 7.0.6 (R352) — rules_cpp_assignment.cpp. Every context
            //     the standard counts as an assignment, from the node that holds it, and
            //     one judgement for all of them.

            // Where an assignment is, as the standard lists them; the message names it.
            enum class AssignmentPlace : uint8_t
            {
                Assignment,     // the built-in '='
                Initialization, // a variable, a member, an element, a lambda capture
                Argument,       // a parameter passed by value, a constructor's included
                Return,         // a value returned by value
                CaseLabel,      // a case label, against the switch's adjusted type
                DefaultArgument // a parameter's default value, where it is written
            };

            // Which of the rule's two sets of clauses the assignment answers to.
            enum class AssignmentRegime : uint8_t
            {
                Ordinary,  // the same type in all but name, a named narrower one, a constant
                ExactType, // an argument whose parameter is not overload-independent
                Ellipsis   // an argument through an ellipsis, against its promoted type
            };

            // One assignment's circumstances. The owner, where there is one, is the
            // declaration whose template-ness decides whether it is a pattern; the
            // anchor otherwise is the node the parent walk starts from.
            struct AssignmentSite
            {
                AssignmentPlace    place              = AssignmentPlace::Assignment;
                AssignmentRegime   regime             = AssignmentRegime::Ordinary;
                bool               widening_permitted = false;
                bool               named              = false;
                const clang::Decl* owner              = nullptr;
                const clang::Stmt* anchor             = nullptr;
            };

            void judge_numeric_assignment(const clang::Expr*    source,
                                          clang::QualType       target_written,
                                          const NumericType&    target,
                                          const AssignmentSite& site);
            void check_assignment_conversion(const clang::BinaryOperator* op);
            void check_variable_conversion(const clang::VarDecl* decl);
            void check_member_default_conversion(const clang::FieldDecl* field);
            void
            check_member_initializer_conversions(const clang::CXXConstructorDecl* constructor);
            void check_list_conversions(const clang::InitListExpr* list);
            void judge_list_elements(const clang::InitListExpr* list,
                                     const clang::Stmt*         anchor);
            void judge_list_element(const clang::Expr* element, clang::QualType declared,
                                    const NumericType& target, const clang::Stmt* anchor);
            bool VisitCXXParenListInitExpr(clang::CXXParenListInitExpr* list);
            void check_return_conversion(const clang::ReturnStmt* statement);
            void check_case_label_conversions(const clang::SwitchStmt* statement);
            void check_argument_conversions(const clang::CallExpr* call);
            void judge_ellipsis_argument(const clang::Expr*    argument,
                                         const AssignmentSite& site);
            void check_constructor_argument_conversions(const clang::CXXConstructExpr* expr);
            void note_allocation_initializer(const clang::CXXNewExpr* expr);

            // The lists and parenthesised lists a new-expression initializes with, which
            // R352 passes over: an allocated object is not a variable. Filled as the
            // new-expression is visited, which is before its initializer.
            std::unordered_set<const clang::Expr*> allocation_initializers;

            // --- Chapter 23 (Generic selections) — rules_generic.cpp
            bool VisitGenericSelectionExpr(clang::GenericSelectionExpr* expr);

            // --- Chapter 4 (Character sets) — rules_charset.cpp
            bool VisitStringLiteral(clang::StringLiteral* literal);
            bool VisitCharacterLiteral(clang::CharacterLiteral* literal);

            // --- Chapter 5 (Identifiers) — rules_identifiers.cpp.
            //     The Traverse overrides open and close the scopes Rule 5.3 compares
            //     against; C has no scope node in its syntax tree, so they have to be
            //     tracked as the traversal goes.
            bool VisitNamedDecl(clang::NamedDecl* decl);
            bool VisitLabelStmt(clang::LabelStmt* label);
            bool TraverseFunctionDecl(clang::FunctionDecl* function);
            bool TraverseCompoundStmt(clang::CompoundStmt* block);
            bool TraverseForStmt(clang::ForStmt* loop);

            // --- Chapter 12 (Expressions) — rules_expressions.cpp
            bool VisitUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr);
            bool VisitMemberExpr(clang::MemberExpr* expr);
            bool VisitConditionalOperator(clang::ConditionalOperator* op);

            // --- Chapter 13 (Side effects) — rules_sideeffects.cpp.
            //     The chapter's one node of its own, and it has it because Rule 13.1
            //     reaches a list Chapter 9 never sees: a compound literal's, which
            //     belongs to no declaration.
            bool VisitInitListExpr(clang::InitListExpr* list);

            // --- Chapter 18 (Pointers and arrays) — rules_pointers.cpp.
            //     Chapter 18 owns VisitReturnStmt: R127 is the only rule that asks
            //     what a function hands back rather than what it declares.
            bool VisitReturnStmt(clang::ReturnStmt* statement);

            // --- Chapter 2 (Unreachable and dead code) — rules_reachability.cpp.
            //     Chapter 2 owns VisitCompoundStmt: a statement of a block is the unit
            //     Rule 2.2 asks about, and no other chapter visits that node.
            bool VisitCompoundStmt(clang::CompoundStmt* block);
            void check_unreachable_code(clang::FunctionDecl* function);

            /**
             * @brief  Whether a body throws in the operand of a noexcept operator, which
             *         nothing evaluates and Clang's graph builds as though something
             *         did: the throw ends its block, so no flow rule can trust the graph
             *         of such a body. A lambda's body is a graph of its own.
             * @param  body  The function body, which may be null.
             * @return True where such a throw is written in the body.
             */
            static bool        throws_in_noexcept_operand(const clang::Stmt* body);
            void               check_dead_expression(const clang::Stmt* statement);
            static bool        discarded_operator_is_dead(const clang::Expr* written);
            static std::string unreachable_message();
            static std::string dead_code_message();

            //     A statement expression's value, which Rule 2.2 does not ask about where
            //     it is used.
            const clang::Stmt* yielded_statement(const clang::CompoundStmt* block) const;
            bool statement_expression_value_used(const clang::StmtExpr* expression) const;
            bool is_voided(const clang::Expr* expression) const;

            // --- Chapter 9 (Initialization), the dataflow half — rules_dataflow.cpp.
            //     The rest of chapter 9 is decidable from the syntax tree and lives in
            //     rules_init.cpp; 9.1 asks what has happened to a value by the time
            //     control reaches a read, which only a fixpoint over the graph answers.
            void               check_uninitialised_reads(clang::FunctionDecl* function);
            void               check_unwritten_aggregate_reads(clang::FunctionDecl* function,
                                                               const clang::CFG&    graph);
            static std::string uninitialised_message();
            static std::string unwritten_aggregate_message();
            static std::string unwritten_member_message();
            void               report_uninitialised_reads(
                std::vector<std::pair<const clang::VarDecl*, const clang::Expr*>>& reads,
                const char*                                                        rule_id);
            bool is_read_modify_write(const clang::Expr* reference) const;

        private:
            // --- Shared across chapters — rules.cpp
            clang::AnalysisDeclContext* analysis_for(clang::FunctionDecl* function);
            static bool                 is_compound(const clang::Stmt* statement);
            static std::string          brace_message(const char* keyword);
            const clang::CompoundStmt*  enclosing_block(const clang::Stmt* statement);
            bool block_contains(const clang::CompoundStmt* block, const clang::Stmt* node);
            // Essentially Boolean per the MISRA essential type model: a Boolean, a
            // comparison, a logical &&/|| result, or a logical-not. Used by R014
            // (switch must not be Boolean) and R030 (if/while must be Boolean).
            // Not static: it asks the essential type model, which needs the context.
            bool is_essentially_boolean(const clang::Expr* expr) const;
            // Whether the value an expression produces is thrown away rather than
            // consumed. Shared by R020 (17.7 — an unused return value) and R119
            // (13.4 — an assignment whose result is used), which ask the same
            // question of different nodes.
            bool is_value_discarded(const clang::Expr* expr) const;
            // Rule 17.7's own exception: a result explicitly cast to void.
            bool is_cast_to_void(const clang::Expr* expr) const;

            // --- Chapter 15 — rules_controlflow.cpp
            void               check_else_if_chain(clang::IfStmt* head);
            static std::string else_if_message();
            static std::string goto_message();
            void               check_goto_target(clang::GotoStmt* statement);
            bool               crosses_switch_clause(const clang::CompoundStmt* block,
                                                     const clang::LabelDecl*    label,
                                                     const clang::GotoStmt*     jump);
            const clang::Stmt* top_level_element(const clang::CompoundStmt* block,
                                                 const clang::Stmt*         node);
            void               check_loop_terminators(clang::Stmt* loop, clang::Stmt* body,
                                                      clang::SourceLocation location);

            // --- Chapter 16 — rules_switch.cpp
            void        check_switch_labels(clang::SwitchStmt* statement);
            void        check_switch_fallthrough(clang::SwitchStmt* statement);
            static void flatten_switch_body(const clang::Stmt*               s,
                                            std::vector<const clang::Stmt*>& out);
            bool        completes_normally(const clang::Stmt* s) const;
            bool        ends_in_fallthrough(const std::vector<const clang::Stmt*>& sequence,
                                            std::size_t                            stop) const;
            void        check_cpp_switch_structure(const clang::SwitchStmt* statement);
            bool        every_enumerator_is_listed(const clang::SwitchStmt* statement) const;
            std::string fallthrough_clause_message() const;
            bool        loop_completes(const clang::Expr* cond, const clang::Stmt* body) const;
            void        check_switch_expr(clang::SwitchStmt* statement);
            void        check_switch_wellformed(clang::SwitchStmt* statement);
            void        check_switch_clause_grammar(const clang::SwitchStmt* statement);
            void        check_switch_label_placement(const clang::SwitchStmt* statement);
            static bool is_clause_terminator(const clang::Stmt* statement);
            static bool holds_switch_label(const clang::Stmt* statement);
            void        check_switch_labels_scope(clang::SwitchStmt* statement);

            // --- Chapter 8 (Declarations and definitions) — rules_declarations.cpp.
            //     R031/R032 hook into the chapter-17 VisitVarDecl / VisitFunctionDecl
            //     traversal; R033 has its own VisitEnumDecl above.
            void check_declaration_restrict(const clang::VarDecl* decl);
            void check_declared_type_restrict(const clang::NamedDecl* decl,
                                              clang::QualType         type);
            void check_written_type(const clang::TypeSourceInfo* info,
                                    clang::SourceLocation        where);
            void report_written_type(const std::string& rule_id, clang::SourceLocation where,
                                     std::string message);
            void check_function_type_forms(clang::TypeLoc root, clang::SourceLocation where,
                                           bool declaration);
            static bool has_unnamed_parameter(clang::FunctionProtoTypeLoc proto);
            void        check_declarator_function_types(const clang::DeclaratorDecl* decl);
            void        check_typedef_function_types(const clang::TypedefNameDecl* alias);
            static std::string restrict_type_name_message();
            // R082 (8.1) — a declaration that states no type. Reachable through Clang's
            // error recovery; rides the declaration visitors of chapters 8 and 17.
            void check_implicit_type(const clang::DeclaratorDecl* decl);
            void check_implicit_type(const clang::TypedefNameDecl* alias);
            void check_implicit_type(const clang::Decl* decl, const clang::TypeSourceInfo* info,
                                     clang::SourceLocation where);
            static clang::TypeLoc declaration_specifier_of(clang::TypeLoc written);
            static std::string    implicit_type_message();
            void                  check_function_restrict(const clang::FunctionDecl* function);
            void                  check_inline_static(const clang::FunctionDecl* function);
            void                  check_prototype_form(const clang::FunctionDecl* function);
            void                  check_array_size(const clang::VarDecl* decl);
            void check_internal_static(clang::Linkage linkage, clang::StorageClass storage,
                                       clang::SourceLocation location);
            static bool        has_visible_declaration(const clang::Decl* declaration);
            void               check_repeated_declaration(const clang::Decl* declaration);
            static bool        is_counted_declaration(const clang::Decl* declaration);
            clang::FileID      defining_file_of(const clang::Decl* declaration) const;
            static std::string repeated_declaration_message();
            void check_definition_declared(clang::Linkage linkage, bool is_definition,
                                           bool has_previous, clang::SourceLocation location);
            void check_external_declaration(clang::Linkage linkage, bool is_definition,
                                            clang::SourceLocation location);
            static std::string external_declaration_message();
            void               check_alignment(const clang::VarDecl* decl);
            void               check_enum_values(const clang::EnumDecl* decl);
            static bool        type_uses_restrict(clang::QualType type);
            static std::string restrict_message();
            static std::string inline_static_message();
            static std::string prototype_form_message();
            static std::string named_param_message();
            static std::string array_size_message();
            static std::string internal_static_message();
            static std::string definition_declared_message();
            static std::string alignment_zero_message();
            static std::string alignment_count_message();
            // R086 (8.13) — a pointer should address a const-qualified type. Judged
            // per function definition, since only there is every use of a block-scope
            // pointer or a parameter visible.
            void check_const_pointers(const clang::FunctionDecl* function);
            bool may_qualify_parameters(const clang::FunctionDecl* function);
            void collect_addressed_functions();
            bool is_const_candidate(const clang::VarDecl* declaration) const;
            bool pointer_is_written(const clang::VarDecl* pointer,
                                    const clang::Stmt*    body) const;
            bool pointer_use_disqualifies(const clang::Expr* use, bool indirect) const;
            bool initializer_target_unqualified(const clang::Stmt* node, bool indirect) const;
            static const clang::CXXCtorInitializer*
            member_initializer_of(const clang::Stmt*             node,
                                  const clang::DynTypedNodeList& parents);
            const clang::CXXForRangeStmt*
                                    range_loop_of(const clang::VarDecl* declaration) const;
            static bool             range_loop_may_modify(const clang::CXXForRangeStmt* loop);
            bool                    returns_writable_pointer(const clang::ReturnStmt* statement,
                                                             bool                     indirect) const;
            ObjectCallEffect        object_call_effect(const clang::CallExpr* call,
                                                       const clang::Stmt*     argument) const;
            static ObjectCallEffect member_call_effect(const clang::CXXMethodDecl* method);
            static ObjectCallEffect member_call_effect(const clang::CXXMemberCallExpr* call);
            static ObjectCallEffect const_member_effect(clang::QualType returned);
            static clang::QualType construct_parameter(const clang::CXXConstructExpr* construct,
                                                       const clang::Stmt*             argument);
            static bool            holds_reference_member(clang::QualType type);
            static bool            const_pointee(clang::QualType type);
            bool                   const_parameter(const clang::CallExpr* call,
                                                   const clang::Stmt*     argument) const;
            const clang::Stmt*     parent_statement_of(const clang::Stmt* node) const;
            const clang::Stmt*     walk_parent_of(const clang::Stmt* node) const;
            static std::string     const_pointer_message(llvm::StringRef name);

            // R050 (1.5) — the Appendix F features nothing else reports. The
            // placement clause is here; the two macro clauses are on the preprocessor
            // layer, where a macro is the only thing that can be seen.
            void        check_storage_class_position(const clang::Decl*                 declaration,
                                                     clang::StorageClass                storage,
                                                     clang::ThreadStorageClassSpecifier thread);
            static bool is_storage_class_keyword(llvm::StringRef spelling);
            static bool is_leading_declaration_specifier(llvm::StringRef spelling);
            static bool begins_with_typedef_name(const clang::Decl*    declaration,
                                                 clang::SourceLocation begin);
            static std::string storage_class_position_message();

            static std::string enum_value_message();

            // --- Chapter 10 (The essential type model) — rules_essential.cpp.
            //     Built on essential_type.hpp; invoked from the chapter-17
            //     VisitBinaryOperator / VisitUnaryOperator, where the operands are.
            void check_operand_essential_type(clang::BinaryOperator* op);
            void check_operand_essential_type(clang::UnaryOperator* op);
            void check_boolean_operand(const clang::Expr*    operand,
                                       clang::SourceLocation applied_by);
            void check_numeric_operand(const clang::Expr* operand, bool numeric,
                                       bool integer_only, bool character_is_numeric,
                                       bool enum_is_numeric, clang::SourceLocation applied_by);
            void check_bit_operand(const clang::Expr* operand, bool unsigned_only,
                                   bool magnitude, bool reject_unsigned,
                                   clang::SourceLocation applied_by);
            bool is_non_negative_constant(const clang::Expr* operand) const;
            void check_same_essential_category(clang::BinaryOperator* op);
            void check_conditional_categories(const clang::ConditionalOperator* op);
            void compare_essential_categories(const clang::Expr*    left_operand,
                                              const clang::Expr*    right_operand,
                                              clang::SourceLocation where,
                                              const std::string&    spelling,
                                              bool                  character_offset);
            void check_character_arithmetic(clang::BinaryOperator* op);
            void check_assignment_essential_type(clang::QualType       target,
                                                 const clang::Expr*    target_expr,
                                                 const clang::Expr*    value,
                                                 clang::SourceLocation location);
            void check_composite_operand(clang::BinaryOperator* op);
            void check_argument_essential_type(const clang::CallExpr* call);
            void check_cast_essential_type(clang::ExplicitCastExpr* cast);
            bool fits_target(const clang::Expr* value, const clang::Expr* target_expr,
                             clang::QualType target) const;
            bool is_inappropriate_cast(EssentialCategory from, EssentialCategory to,
                                       const clang::Expr* operand) const;
            static std::string character_arithmetic_message();
            static std::string assignment_category_message(const char* from, const char* to);
            static std::string assignment_narrowing_message(uint64_t           value_width,
                                                            const std::string& target_type,
                                                            uint64_t           target_width);
            static std::string composite_widening_message(uint64_t           value_width,
                                                          const std::string& target_type,
                                                          uint64_t           target_width);
            static std::string composite_operand_message(const char* spelling, const char* side,
                                                         uint64_t composite_width,
                                                         uint64_t other_width);
            static std::string inappropriate_cast_message(const char* from, const char* to);
            static std::string composite_cast_message();
            static std::string boolean_operand_message(const char* category);
            static std::string numeric_operand_message(const char* category);
            static std::string integer_operand_message(const char* category);
            static std::string bit_operand_message();
            static std::string unsigned_negation_message();
            static std::string mixed_category_message(const char* spelling, const char* left,
                                                      const char* right);
            static std::string mixed_enumeration_message(const std::string& left,
                                                         const std::string& right);
            static std::string enumeration_name(const clang::EnumDecl* enumeration);

            // --- Chapter 11 (Pointer type conversions) — rules_conversions.cpp.
            //     Chapter 11 owns VisitCastExpr; R113 hooks into the control-flow and
            //     logical-operator visitors, since a pointer used as a condition is not
            //     converted to anything in C and so leaves no cast to find.
            void check_pointer_conversion(clang::CastExpr* cast);
            void check_qualifier_removal(clang::QualType from, clang::QualType to,
                                         clang::SourceLocation location,
                                         const clang::Expr*    source);
            bool is_assignment_conversion(const clang::CastExpr* cast) const;
            void check_null_pointer_constant(clang::CastExpr* cast, const clang::Expr* source);
            void check_implicit_null_test(const clang::Expr* expr);
            bool is_allocator_result(const clang::Expr* source) const;
            bool expanded_from_null(const clang::Expr* written) const;
            void note_zero_initializer(const clang::InitListExpr* list);
            const clang::IntegerLiteral*
                               zero_digit_element(const clang::InitListExpr* list) const;
            static std::string function_pointer_conversion_message();
            static std::string incomplete_pointer_message();
            static std::string object_pointer_conversion_message();
            static std::string pointer_arithmetic_message();
            static std::string void_pointer_arithmetic_message();
            static std::string void_pointer_conversion_message();
            static std::string qualifier_removal_message();
            static std::string null_pointer_constant_message();
            static std::string implicit_null_test_message();

            // --- Chapter 9 (Initialization) — rules_init.cpp.
            //     Driven from one entry point on a declaration's initializer, since the
            //     exceptions the rules allow are properties of the whole initializer.
            void check_initializer(const clang::VarDecl* decl);
            bool list_spelled_by_system_macro(const clang::InitListExpr* list) const;
            void check_initializer_braces(const clang::InitListExpr* written,
                                          const InitialiserForms&    forms);
            void check_partial_array(const clang::InitListExpr* semantic,
                                     const InitialiserForms& forms, bool exempt);
            void check_designated_array_size(const clang::VarDecl*      decl,
                                             const clang::InitListExpr* list);
            void check_chained_designators(const clang::InitListExpr* written,
                                           const InitialiserForms&    forms);
            bool
            braced_value_exempt(const clang::InitListExpr*                           braced,
                                const clang::InitListExpr*                           written,
                                const std::vector<const clang::DesignatedInitExpr*>& chains,
                                const InitialiserForms& forms) const;
            static bool     has_chained_designator(const clang::InitListExpr* written);
            bool            is_zero_fill(const clang::InitListExpr* list) const;
            clang::QualType designated_type(const clang::DesignatedInitExpr* designated,
                                            clang::QualType                  outer) const;
            static const clang::InitListExpr* written_form(const clang::InitListExpr* list);
            static bool in_elided_list(const clang::Expr* value, const InitialiserForms& forms);
            static bool all_designated(const clang::InitListExpr* written);
            static bool has_any_designator(const clang::InitListExpr* written);
            static std::string initializer_braces_message();
            static std::string partial_array_message();
            static std::string designated_array_size_message();
            static std::string chained_designator_message();
            void               check_duplicate_initializers(const clang::InitListExpr* written,
                                                            const InitialiserForms&    forms,
                                                            bool                       designators_above);
            bool               overrides_union_member(const clang::InitListExpr* written,
                                                      uint32_t                   index) const;
            static std::string duplicate_initializer_message();

            // --- Chapter 6 (Types) — rules_types.cpp.
            //     The bit-field rules; invoked from chapter 18's VisitFieldDecl, since a
            //     bit-field is a structure or union member like any other.
            void               check_bitfield_type(const clang::FieldDecl* field);
            void               check_single_bit_signed(const clang::FieldDecl* field);
            void               check_bitfield_in_union(const clang::FieldDecl* field);
            static bool        is_plain_char(clang::QualType type);
            static std::string bitfield_type_message();
            static std::string single_bit_signed_message();
            static std::string bitfield_union_message();

            //     R073's type, followed through every typedef to where it is written.
            bool is_appropriate_bitfield_type(clang::TypeLoc written) const;
            bool is_signed_stdint_typedef(const clang::TypedefNameDecl* name) const;

            // --- Chapter 7 (Literals and constants) — rules_literals.cpp.
            //     The numeric literal nodes are chapter 7's own; R079 is invoked from
            //     the chapter-17 VisitVarDecl (an initialiser) and VisitBinaryOperator
            //     (an assignment).
            std::string literal_spelling(clang::SourceLocation location) const;
            bool        literal_written_at(clang::SourceLocation  location,
                                           clang::SourceLocation& written) const;

            // Reports a finding once per *written* location, so a construct inside a
            // macro is reported where it was written rather than once per expansion —
            // which also puts it on the line that has to be changed. For the guidelines
            // about how something is SPELLED: a literal's form, an escape, a type name,
            // an extension, an operator not to be written at all (RuleReporter,
            // Placement::Written). The macro chain goes with it.
            void report_once(const std::string& rule_id, clang::SourceLocation location,
                             std::string message);

            // Reports a finding where the code is used: at the outermost expansion of a
            // macro, once per expansion, with the macro's definition among its related
            // locations. For the guidelines whose violation the use site forms -- a
            // conversion, an essential type, a side effect, a value that wraps or leaves
            // its array, a dead operation (RuleReporter, Placement::Use).
            //
            // Unless the construct is formed by a macro's own tokens: given its parts --
            // the operands, the cast, the operator's token -- a construct written wholly
            // inside macro definitions, no token of it typed at the use, nor passed in as
            // an argument from there, is the definition's and is reported there, once
            // (report_once). `( ( volatile uint32_t * ) 0xE000ED04U )` in a register
            // macro converts the same constant the same way at every use; nothing about
            // the use decides it. A caller that names no parts -- an implicit
            // conversion, whose target is the context -- always reports at the use.
            void report_at_use(const std::string& rule_id, clang::SourceLocation location,
                               std::string                                  message,
                               std::initializer_list<const clang::Stmt*>    parts  = {},
                               std::initializer_list<clang::SourceLocation> tokens = {});

            // Whether every part and token is written inside a macro definition -- a
            // body, or an argument a definition passes on -- within one use of a macro.
            bool formed_in_macro(std::initializer_list<const clang::Stmt*>    parts,
                                 std::initializer_list<clang::SourceLocation> tokens) const;
            void report_literal_once(const std::string& rule_id, clang::SourceLocation written,
                                     std::string message);
            void check_octal_constant(const std::string&    spelling,
                                      clang::SourceLocation location);
            void check_unsigned_suffix(const clang::IntegerLiteral* literal,
                                       const std::string&           spelling,
                                       clang::SourceLocation        location);
            void check_long_long_suffix(const clang::IntegerLiteral* literal,
                                        const std::string&           spelling,
                                        clang::SourceLocation        location);
            static std::string single_l_suffix_message();

            void check_literal_suffix(const std::string&    spelling,
                                      clang::SourceLocation location);
            void check_string_literal_target(clang::QualType target, const clang::Expr* value,
                                             clang::SourceLocation location);
            void check_string_literal_arguments(const clang::CallExpr* call);
            void check_string_literal_write(const clang::Expr*    target,
                                            clang::SourceLocation location);
            static std::string string_literal_write_message();
            static std::string octal_constant_message();
            static std::string unsigned_suffix_message();
            static std::string literal_suffix_message();
            static std::string string_literal_message();

            // --- Chapter 18 (Pointers and arrays) — rules_pointers.cpp.
            //     R128 has its own VisitRecordDecl; the rest are shape checks on a
            //     declared type, invoked for objects, parameters, members and return
            //     types alike.
            void check_pointer_nesting(clang::QualType type, clang::SourceLocation location);
            void check_variable_length_array(clang::QualType       type,
                                             clang::SourceLocation location);
            void check_pointer_to_vla(clang::QualType type, clang::SourceLocation location);
            void check_pointer_arithmetic(clang::BinaryOperator* op);
            void check_temporary_array_decay(clang::CastExpr* cast);
            void check_escaping_address(clang::BinaryOperator* op);
            static const clang::VarDecl* addressed_automatic_object(const clang::Expr* expr);
            static const clang::VarDecl* designated_automatic_object(const clang::Expr* object);

            /**
             * @brief  Whether a value, as it is handed on -- returned, thrown or assigned,
             *         its implicit conversions applied -- still carries an address, never
             *         the truth value a conversion makes of one. An '_Atomic' pointer
             *         carries the address it was given. Read by C's R127 and C++'s R343
             *         (addressed_automatic_object) and by R342 (frame_objects_returned),
             *         so that the two languages answer it alike.
             * @param  value  The expression handed on.
             * @return False where it is null, has no type, or its type -- any '_Atomic'
             *         looked through -- is bool or _Bool; true otherwise, the caller
             *         looking for the address itself.
             */
            static bool is_address_value(const clang::Expr* value);

            // R127's destinations: the object an assignment's left operand stores into,
            // through members and array elements, or the caller's object reached through
            // a pointer parameter the function never retargets.
            static const clang::VarDecl* stored_object_of(const clang::Expr* lvalue);
            bool                         stores_through_parameter(const clang::Expr* lvalue);

            // R343's: the same walk, keeping a reference root and answering for *this.
            static const clang::VarDecl* stored_root_of(const clang::Expr* lvalue,
                                                        bool&              into_this);

            // R127's nested-block destination: whether the block that declares the
            // source can be left, by completing or by a jump, to a point where the
            // destination is still alive.
            bool outlives_block(const clang::VarDecl* source,
                                const clang::VarDecl* destination) const;
            bool ends_abruptly(const clang::Stmt* statement) const;
            bool completion_ends_scope(const clang::Stmt* statement,
                                       const clang::Stmt* scope) const;
            bool jump_keeps_destination(const clang::Stmt* jump, const clang::Stmt* block,
                                        const clang::Stmt* scope,
                                        const clang::Stmt* destination) const;
            const clang::Stmt* enclosing_jump_target(const clang::Stmt* statement,
                                                     bool               loops_only) const;
            const clang::Stmt* declaring_statement_of(const clang::VarDecl* variable) const;
            const clang::Stmt* scope_of(const clang::VarDecl* variable) const;
            bool statement_within(const clang::Stmt* inner, const clang::Stmt* outer) const;
            bool declared_for_whole_call(const clang::VarDecl* variable) const;

            // R343 (C++ 6.8.3) — the address of an automatic object assigned into one
            // that outlives it, decided on the scope depth of the two.
            void               check_cpp_escaping_address(const clang::BinaryOperator* op);
            void               note_declaration_depth(const clang::VarDecl* variable);
            uint32_t           depth_of(const clang::VarDecl* variable) const;
            static std::string escaping_address_message(llvm::StringRef name, bool returned);
            static std::string escaping_block_address_message(llvm::StringRef name);
            static std::string escaping_scoped_address_message(llvm::StringRef name);
            static std::string escaping_thread_address_message(llvm::StringRef name);
            const clang::ArraySubscriptExpr* enclosing_subscript(const clang::Expr* expr);
            bool                             is_modified(const clang::Expr* expr);
            static std::string               temporary_array_message();
            static std::string               temporary_array_modified_message();
            static std::string               pointer_arithmetic_operator_message();
            static std::string               flexible_array_message();
            static std::string               pointer_nesting_message();
            static std::string               variable_length_array_message();
            static std::string               pointer_to_vla_message();

            // --- Chapter 21 (Standard libraries) — rules_stdlib.cpp.
            //     The banned-function rules hook into the chapter-17 VisitDeclRefExpr,
            //     so a call and an address taken for a callback are both seen.
            void check_banned_library_function(const clang::DeclRefExpr* ref);

            // R159 (21.12) — a type the floating-point environment header declares.
            void               check_fenv_type(const clang::TypeLoc& location);
            static std::string fenv_feature_message(llvm::StringRef name);
            bool        is_standard_library_function(const clang::FunctionDecl* function) const;
            static bool is_io_remove(const clang::FunctionDecl* function);

            // MISRA C++:2023 Rule 21.10.3's one exception: signal( x, SIG_IGN) is
            // permitted, because it disables a signal rather than handling one.
            bool is_ignored_signal_call(const clang::DeclRefExpr* reference) const;
            static std::string banned_library_message(std::string_view name,
                                                      const char*      advice);
            // The argument-shape rules: R162/R163 on the byte copy, move and compare
            // functions, and R172 on the memory-ordering enumerators.
            void                   check_byte_function_arguments(clang::CallExpr* call);
            void                   check_ctype_argument(clang::CallExpr* call);
            void check_ctype_value(const clang::FunctionDecl* function,
                                   const clang::Expr* argument, clang::SourceLocation where);
            void check_library_macro_call(const clang::Expr* expr);
            bool                   ctype_value_permitted(const llvm::APSInt& value) const;
            std::optional<int64_t> eof_value() const;
            static std::string     ctype_value_message(llvm::StringRef name, int64_t value);
            void                   check_compare_string_arguments(clang::CallExpr* call);
            static bool            is_null_terminated_string(const clang::Expr* argument);
            static bool            is_character_array(clang::QualType type);

            // R161's straight-line half: a string copied into an array, then compared.
            void                  check_string_then_compare(const clang::CompoundStmt* block);
            const clang::VarDecl* string_copied_by(const clang::Stmt* statement) const;
            bool                  compares_marked_string(
                const clang::CallExpr*                           call,
                const std::unordered_set<const clang::VarDecl*>& strings) const;
            bool               names_compared_array(const clang::DeclRefExpr* use) const;
            void               check_library_pointer_const(clang::CallExpr* call);
            clang::QualType    library_result_target(const clang::CallExpr* call) const;
            static std::string library_pointer_const_message(llvm::StringRef name);
            bool is_const_result_library_function(const clang::FunctionDecl* callee) const;

            // R166 / R469's write half: through a library-owned string, or the locale
            // structure's character pointers.
            void check_library_string_write(const clang::Expr*    target,
                                            clang::SourceLocation where);
            void check_library_string_destination(clang::CallExpr* call);
            void check_locale_field_store(clang::QualType target, const clang::Expr* value,
                                          clang::SourceLocation where);
            bool addresses_library_string(const clang::Expr* pointer);
            bool is_locale_string_member(const clang::MemberExpr* member);
            bool holds_library_locale(const clang::VarDecl* variable);
            bool is_locale_value(const clang::Expr* value, uint32_t& calls) const;
            static std::string library_string_write_message();

            // R469 (C++ 25.5.2) — the half MISRA C:2025 Rule 21.19 does not state: the
            // addresses of those same four functions may not be taken.
            void               check_locale_function_address(const clang::DeclRefExpr* ref);
            bool               is_call_callee(const clang::Expr* expr) const;
            static std::string locale_function_address_message(llvm::StringRef name);
            // R167 (21.20) — a result that a later call to the same function has
            // overwritten. Decidable over one block, so it rides VisitCompoundStmt.
            void            check_shared_buffer_use(const clang::CompoundStmt* block);
            static uint32_t shared_buffer_group_of(const llvm::StringRef& name);
            uint32_t        shared_buffer_call_group(const clang::CallExpr* call) const;
            static bool     invalidates(uint32_t called, uint32_t held);

            // Rule 21.20's two groups that stand in a one-way relation; see invalidates.
            static constexpr uint32_t LOCALECONV_GROUP = 3U;
            static constexpr uint32_t SETLOCALE_GROUP  = 5U;
            void collect_shared_buffer_groups(const clang::Stmt*     statement,
                                              std::vector<uint32_t>& groups) const;
            void collect_groups_in_expression(const clang::Expr*     expression,
                                              std::vector<uint32_t>& groups) const;
            const clang::VarDecl*  shared_buffer_receiver_of(const clang::Stmt* statement,
                                                             uint32_t&          group) const;
            static std::string     shared_buffer_message();
            static std::string     ctype_argument_message(llvm::StringRef name);
            static std::string     compare_string_message();
            void                   check_memory_order(const clang::DeclRefExpr* ref);
            static clang::QualType argument_pointee(const clang::Expr* argument);
            static bool            is_comparable_pointee(clang::QualType pointee);
            static std::string     byte_argument_type_message();
            static std::string     compare_argument_message();
            static std::string     memory_order_message();

            // --- Chapter 13 (Side effects) — rules_sideeffects.cpp.
            //     The chapter has no node of its own: R118, R119 and R120 are invoked
            //     from the chapter-17 VisitUnaryOperator / VisitBinaryOperator, which
            //     already see every increment, assignment and logical operator, and
            //     R121 rides chapter 12's sizeof node.
            void        check_increment_side_effects(clang::UnaryOperator* op);
            void        check_assignment_result_used(clang::BinaryOperator* op);
            void        check_logical_rhs_side_effects(clang::BinaryOperator* op);
            void        check_initializer_side_effects(const clang::InitListExpr* list);
            void        check_evaluation_order(const clang::Expr* expr);
            static bool unsequenced_against_another(const std::vector<SequenceAccess>& all,
                                                    std::size_t                        which);
            void        check_sequence_region(const clang::Expr* region);
            static bool contains(const clang::Stmt* outer, const clang::Stmt* inner);
            void        check_sizeof_side_effects(clang::UnaryExprOrTypeTraitExpr* expr);
            const clang::Expr* full_expression_of(const clang::Expr* expr) const;
            static void        collect_array_size_exprs(clang::QualType                  type,
                                                        std::vector<const clang::Expr*>& out);
            static uint32_t    count_side_effects(const clang::Stmt* node);
            static const clang::Stmt* first_persistent_side_effect(const clang::Stmt* node,
                                                                   bool skip_logical_rhs);
            static std::string        increment_side_effect_message();
            static std::string        assignment_result_message();
            static std::string        logical_rhs_side_effect_message();
            static std::string        initializer_side_effect_message();
            static std::string        twice_modified_message(llvm::StringRef name);
            static std::string        modified_and_read_message(llvm::StringRef name);
            static std::string        unsequenced_access_message(const char* what);
            static std::string        sizeof_side_effect_message();

            // R375 (C++ 8.14.1) and R472 (28.3.1): whether an exception raised at a node
            // leaves the function it is written in -- no try block of the function
            // encloses the node, and the function is not one that cannot throw (the
            // reading R472-D1).
            bool               throw_leaves_function(const clang::Stmt* node) const;
            static bool        is_non_throwing(const clang::FunctionDecl* function);
            static std::string logical_rhs_throw_message();

            // --- MISRA C++:2023 Rule 28.3.1 (R472) — rules_cpp_predicates.cpp.
            //     What a callable the standard library is handed as a predicate may do.
            //     The scan of one body is a nested class so that it can ask the pointer
            //     rules' never_retargeted, and the walk over a generic lambda's
            //     specializations one so that it can ask check_library_predicate.
            class PredicateBodyScan;
            class GenericLambdaPredicates;

            void check_library_predicate(const clang::CallExpr* call);
            void check_container_comparison(const clang::CXXRecordDecl* decl);
            void check_generic_lambda_predicates(const clang::LambdaExpr* lambda);
            bool in_dependent_code(const clang::Stmt* node) const;
            void judge_predicate_argument(const clang::Expr* argument, uint32_t arity);
            void judge_predicate_class(const clang::CXXRecordDecl* record, uint32_t arity);
            void judge_wrapped_predicate(const clang::CXXRecordDecl* record, uint32_t arity,
                                         bool const_object);
            void judge_predicate_function(const clang::FunctionDecl* function);
            bool predicate_leaves_effect(const std::vector<const clang::FunctionDecl*>& bodies,
                                         const clang::CXXRecordDecl* closure);
            bool body_leaves_effect(const clang::FunctionDecl*  body,
                                    const clang::CXXRecordDecl* closure);
            void viable_call_operators(const clang::CXXRecordDecl* record, uint32_t arity,
                                       std::vector<const clang::NamedDecl*>& out) const;
            static std::string predicate_not_const_message(bool lambda);
            static std::string predicate_effect_message();

            // --- MISRA C++:2023 Rule 30.0.2 (R478) — rules_cpp_streams.cpp.
            //     A read and a write on one file stream with no positioning call between
            //     them, proved along every path of one function's control-flow graph.
            class FileStreamDirections;

            void check_file_stream_direction(clang::FunctionDecl* function);

            // --- MISRA C++:2023 Rule 0.1.1 (R302) — rules_cpp_writes.cpp.
            //     A value written to a local object that nothing goes on to use, proved
            //     along every path of one function's control-flow graph.
            void check_unnecessary_writes(clang::FunctionDecl* function);

            // --- Chapter 4 (Character sets) — rules_charset.cpp.
            //     How a literal is *written*, which the tree does not record, so the
            //     text is read back with chapter 7's literal_spelling.
            void               check_escape_termination(clang::SourceLocation location);
            static std::string escape_termination_message();

            // --- Chapter 2 (Unused code) — rules_unused.cpp.
            //     Both are answered from a function definition, so they ride the
            //     chapter-17 VisitFunctionDecl.
            void               check_unused_labels(clang::FunctionDecl* function);
            void               check_unused_parameters(clang::FunctionDecl* function);
            bool               in_recovered_function(const clang::Decl* scope) const;
            void               check_unused_local_object(const clang::VarDecl* decl);
            static std::string unused_local_message(llvm::StringRef name);
            static std::string unused_label_message(llvm::StringRef name);
            static std::string unused_parameter_message(llvm::StringRef name);

            // --- Chapter 5 (Identifiers) — rules_identifiers.cpp.
            //     Chapter 5 owns VisitNamedDecl, which sees every named declaration.
            void check_reserved_identifier(const clang::NamedDecl* decl);

            // R318 (C++ 5.10.1) — the form a user-defined identifier must have. Wider
            // than the C rule above, so it reports for itself rather than twinning.
            void               check_cpp_identifier_form(const clang::NamedDecl* declaration);
            void               check_reserved_namespace(const clang::NamedDecl* declaration,
                                                        llvm::StringRef         name);
            static bool        is_listed_reserved_name(llvm::StringRef name);
            static bool        is_template_specialization(const clang::NamedDecl* declaration);
            bool               is_reserved_identifier(llvm::StringRef name, bool at_file_scope,
                                                      bool is_tag) const;
            static std::string reserved_identifier_message(llvm::StringRef name);
            static std::string underscore_identifier_message(llvm::StringRef name);
            void               check_shadowed_identifier(const clang::NamedDecl* decl);
            void               check_shadowed_tag(const clang::TagDecl* decl);
            void               check_shadowed_parameters(const clang::FunctionDecl* function);
            static bool        is_ordinary_identifier(const clang::NamedDecl* decl);
            void               collect_file_scope_names();
            void               note_file_scope_name(const clang::NamedDecl* decl);
            bool               declared_at_file_scope_before(const FileScopeNames& names,
                                                             const std::string&    name,
                                                             clang::SourceLocation where);
            static std::string shadowed_identifier_message(const std::string& name);
            static std::string shadowed_tag_message(const std::string& name);

            //     R064 (5.2) — same scope, same name space, distinct within the limit.
            void               check_distinct_identifier(const clang::NamedDecl* decl);
            void               check_distinct_members(const clang::RecordDecl* decl);
            void               check_scope_distinct(Scope& scope, NameSpaceKind name_space,
                                                    const clang::NamedDecl* decl);
            static bool        classify_name_space(const clang::NamedDecl* decl,
                                                   NameSpaceKind&          name_space);
            static bool        at_file_scope(const clang::NamedDecl* decl);
            static bool        has_external_linkage(const clang::NamedDecl* decl);
            std::string        identifier_prefix(llvm::StringRef name) const;
            static std::string distinct_identifier_message(llvm::StringRef    name,
                                                           const std::string& other,
                                                           NameSpaceKind      name_space);

            //     R067 (5.5) — an identifier must differ from every macro name the unit
            //     defined. Needs the preprocessor layer's facts; see MacroFacts.
            void               check_macro_name_reuse(const clang::NamedDecl* decl);
            static std::string macro_name_reuse_message(llvm::StringRef    name,
                                                        const std::string& macro);

            // --- Chapter 22 (Resources) — rules_resources.cpp.
            //     Rides the chapter-17 VisitVarDecl; storage duration is a property of
            //     the declaration.
            void        check_thread_object_storage(const clang::VarDecl* decl);
            static bool is_thread_object_type(clang::QualType type);
            static bool is_file_pointer(clang::QualType type);
            void check_file_dereference(const clang::Expr* expr, clang::QualType pointer_type);
            void check_file_byte_copy(clang::CallExpr* call);
            void check_bounded_string_length(clang::CallExpr* call);
            void check_unbounded_string_copy(clang::CallExpr* call);
            uint64_t addressed_object_size(const clang::Expr* argument);
            bool     stated_length(const clang::Expr* length, clang::Expr::EvalResult& out);
            bool     bytes_left_from(const clang::Expr* argument, uint64_t& left);
            static std::string bounded_length_message();
            static std::string zero_length_message();
            static std::string unbounded_string_message();

            // R164's unterminated array (21.17): read to a terminator it does not have.
            void               check_unterminated_string_read(clang::CallExpr* call);
            static bool        reads_to_terminator(llvm::StringRef name, uint32_t index);
            bool               unterminated_array(const clang::VarDecl* array);
            bool               fills_without_terminator(const clang::Expr* initializer,
                                                        uint64_t           length) const;
            bool               keeps_unterminated(const clang::DeclRefExpr* use) const;
            static std::string unterminated_string_message(llvm::StringRef name);
            void               check_pointer_pair_origin(clang::BinaryOperator* op);

            // Where a pointer demonstrably points: a declared object -- or, in C++, the
            // object a member function was called on -- and the non-static members
            // selected from it on the way. Chapter 18 compares two of them (18.2, 18.3,
            // and C++ 8.7.2 and 8.9.1); chapter 21 asks the object's size (21.17, 21.18).
            struct PointerTrace
            {
                const clang::ValueDecl*                        object      = nullptr;
                bool                                           this_object = false;
                llvm::SmallVector<const clang::FieldDecl*, 4U> members;
                bool                                           members_known = true;
            };

            const clang::ValueDecl* pointer_origin_of(const clang::Expr* expr);
            bool trace_pointer(const clang::Expr* expr, uint32_t depth, PointerTrace& trace);
            bool trace_designated(const clang::Expr* lvalue, uint32_t depth,
                                  PointerTrace& trace);
            bool initializer_still_holds(const clang::VarDecl* variable);
            bool never_retargeted(const clang::VarDecl* variable);
            bool use_keeps_origin(const clang::DeclRefExpr* use) const;
            bool lvalue_result_unused(const clang::Expr* expr) const;
            static std::string pointer_subtraction_message();
            static std::string pointer_comparison_message();
            static std::string member_comparison_message();
            void check_constant_array_bound(const clang::Expr* base, const clang::Expr* index,
                                            bool dereferences, clang::SourceLocation where);
            static const clang::ConstantArrayType*
            declared_array_of(const clang::Expr* expr, clang::ASTContext& context);
            std::optional<uint64_t> elements_behind(const clang::Expr* expr) const;
            bool constant_offset(const clang::Expr* index, llvm::APSInt& value);
            std::optional<llvm::APSInt>
                                    unwritten_constant_local(const clang::VarDecl* variable);
            std::optional<uint64_t> member_array_bound(const clang::MemberExpr* member) const;
            static bool             names_declared_object(const clang::Expr* expr);
            void                    check_pointer_arithmetic_bound(clang::BinaryOperator* op);
            bool                    in_branch_not_taken(const clang::Stmt* node) const;
            static std::string      array_bound_message();
            // R017 (17.3) — a function nothing declared, which the language invented.
            // Reachable through Clang's error recovery; rides VisitDeclRefExpr, since the
            // invented declaration is not a child of the translation unit.
            void               check_implicit_function(const clang::DeclRefExpr* ref);
            static std::string implicit_function_message(llvm::StringRef name);
            void               check_errno_discipline(clang::FunctionDecl* function);
            void               check_atomic_initialisation(clang::FunctionDecl* function);
            static std::string uninitialised_atomic_message();
            void               note_thread_object_use(const clang::VarDecl*  object,
                                                      const llvm::StringRef& function,
                                                      clang::SourceLocation  where);
            void               note_condition_wait(clang::CallExpr* call);
            void               check_thread_reuse_and_relock(const clang::CompoundStmt* block);
            static std::string thread_rejoined_message();
            static std::string recursive_lock_message();
            void               check_unlock_without_hold(const clang::CompoundStmt* block);
            static std::string unlock_without_hold_message(bool waits);
            void               check_use_after_destroy(const clang::CompoundStmt* block);
            static const clang::VarDecl* sync_lifecycle_object_of(const clang::Stmt* statement,
                                                                  bool&              destroys);
            static std::string use_after_destroy_message(const llvm::StringRef& type_name);
            static const clang::VarDecl* thread_object_argument(const clang::Expr* argument);
            static std::string uninitialised_sync_message(const llvm::StringRef& type_name);
            static std::string uncreated_key_message();
            static std::string condition_two_mutexes_message();
            // R189 (22.16) — a mutex with internal linkage that this unit locks and never
            // unlocks. Rides the whole-unit lifecycle pass beside R187 and R193.
            void               check_lock_never_released(const clang::VarDecl*        object,
                                                         const llvm::StringRef&       type_name,
                                                         const std::set<std::string>& calls);
            static std::string lock_never_released_message();
            void               check_use_after_close(const clang::CompoundStmt* block);
            void               check_thread_object_access(clang::DeclRefExpr* reference);
            const clang::Stmt* single_parent(const clang::Stmt* node) const;

            // What a block read in order may assume about a statement. A label, a case
            // or a default can be reached from somewhere the scan has not been; a jump
            // hands control away, so the next statement is reached -- if at all --
            // only through a label. Chapter 22's straight-line rules all stop at both.
            static bool is_jump_target(const clang::Stmt* statement);
            static bool is_jump(const clang::Stmt* statement);
            static bool contains_label(const clang::Stmt* statement);

            // The streams a statement certainly closes: a call to fclose on a variable,
            // made on every path through the statement -- standing alone, or inside
            // an operand that is always evaluated (R179, and R176's end of an open).
            static void closed_streams_of(const clang::Stmt*                  statement,
                                          std::vector<const clang::VarDecl*>& closed);
            static void
            collect_unconditional_closes(const clang::Expr*                  expr,
                                         std::vector<const clang::VarDecl*>& closed);
            static void collect_any_closes(const clang::Stmt*                  statement,
                                           std::vector<const clang::VarDecl*>& closed);
            void        report_uses_after_closing_head(
                const clang::Stmt*                               statement,
                const std::unordered_set<const clang::VarDecl*>& closing);
            static llvm::StringRef thread_object_type_name(clang::QualType type);
            static bool            is_permitted_thread_access(const llvm::StringRef& type_name,
                                                              const llvm::StringRef& function);
            static std::string     use_after_close_message();
            static std::string thread_object_access_message(const llvm::StringRef& type_name);
            bool               is_errno_macro(const clang::Expr* expr) const;
            static bool        is_errno_setting_function(const clang::FunctionDecl* callee);

            // Chapter 22's errno rules, R181-R183 (22.8-22.10): the straight-line walks
            // around one call or one test, and what each of them counts.
            bool errno_mentioned_before(const clang::Expr*       call,
                                        const ErrnoUseCollector& collector) const;
            bool call_between_clearing_and(const clang::CallExpr* call) const;
            bool errno_zero_from_start(const clang::CallExpr*     call,
                                       const clang::FunctionDecl* function) const;
            bool call_before_errno_test(const clang::CallExpr* call) const;
            bool tested_after_other_call(const clang::Expr* test, llvm::StringRef& last) const;
            bool block_statement_of(const clang::Stmt* node, const clang::CompoundStmt*& block,
                                    const clang::Stmt*& top, bool& head) const;
            static std::size_t statement_index(const clang::CompoundStmt* block,
                                               const clang::Stmt*         statement);
            bool               collect_head_calls(const clang::Stmt*                   statement,
                                                  std::vector<const clang::CallExpr*>& calls,
                                                  bool                                 library_only) const;
            void               collect_counted_calls(const clang::Stmt*                   statement,
                                                     std::vector<const clang::CallExpr*>& calls,
                                                     bool                                 library_only) const;
            bool               mentions_errno(const clang::Stmt* statement) const;
            bool               never_sets_errno(const clang::CallExpr* call) const;
            bool               errno_test_not_required(const clang::CallExpr* call,
                                                       const clang::Stmt*     body) const;
            static const clang::Expr* controlling_expression_of(const clang::Stmt* statement);
            bool value_reaches_control(const clang::Expr* value, const clang::Stmt* body,
                                       uint32_t depth) const;
            bool local_reaches_control(const clang::VarDecl* local, const clang::Stmt* body,
                                       uint32_t depth) const;
            bool is_errno_test(const clang::Expr* read, const clang::Stmt* body) const;
            const clang::Stmt* errno_expression_of(const clang::Expr* read) const;
            bool saved_to_restore(const clang::Stmt* value, const clang::Stmt* parent,
                                  const clang::Stmt* body) const;
            static std::string errno_not_cleared_message();
            static std::string errno_call_between_message();
            static std::string errno_not_tested_message();
            static std::string errno_call_before_test_message();
            static std::string errno_untested_call_message();
            static std::string errno_after_other_call_message(llvm::StringRef name);
            void               check_release_of_unallocated(clang::CallExpr* call);
            void               check_write_to_read_only(clang::CallExpr* call);

            // R175 (22.2) — storage a declaration owns, a pointer that only ever holds
            // it, and the straight-line second release of one block.
            static bool        declared_storage_of(const clang::Expr* lvalue);
            bool               holds_only_declared_storage(const clang::VarDecl* pointer);
            bool               guarded_by_test_of(const clang::Stmt*    node,
                                                  const clang::VarDecl* pointer) const;
            const clang::Stmt* enclosing_statement_of(const clang::Stmt* node) const;
            bool               variable_never_written(const clang::VarDecl* variable);
            void               check_double_release(const clang::CompoundStmt* block);
            static void collect_release_calls(const clang::Stmt*                   statement,
                                              std::vector<const clang::CallExpr*>& calls);
            const clang::VarDecl* released_pointer_of(const clang::CallExpr* call) const;
            const clang::VarDecl* freed_by_statement(const clang::Stmt* statement) const;
            static bool           is_reallocation_of(const clang::Stmt*     statement,
                                                     const clang::CallExpr* release,
                                                     const clang::VarDecl*  pointer);
            bool                  use_only_reads(const clang::DeclRefExpr* use) const;
            bool                  pointer_address_taken(const clang::VarDecl* pointer) const;
            static std::string    double_release_message();
            static std::string    alias_release_message(llvm::StringRef name);
            // R174 (22.1) — a resource this function takes and neither releases nor hands
            // anywhere else. Answered over one body, so it rides VisitFunctionDecl. The
            // two questions its collector asks are public; the rest is not.
            void                check_unreleased_resource(clang::FunctionDecl* function);
            static ResourceKind acquired_resource_kind(const llvm::StringRef& name);
            static bool releases_resource(const llvm::StringRef& name, ResourceKind kind);
            static bool is_condition_of(const clang::Stmt* statement,
                                        const clang::Stmt* tested);
            static bool is_observing_library_function(llvm::StringRef name);
            static bool returns_pointer_argument(llvm::StringRef name, uint32_t index);
            static std::string unreleased_resource_message(ResourceKind    kind,
                                                           llvm::StringRef name);
            static std::string discarded_resource_message(ResourceKind kind);

            // The straight-line half: a variable given a new value while it still holds a
            // resource the block took and nothing has released or handed on.
            void check_resource_reassignment(const clang::CompoundStmt* block);
            bool resource_claim_ends(const clang::VarDecl* variable, ResourceKind kind);
            static std::string lost_resource_message(ResourceKind kind, llvm::StringRef name);
            // R176 (22.3) — one file open for reading and for writing at once. Decidable
            // over one block whose two opens are both written out, so it rides
            // VisitCompoundStmt.
            void check_file_open_conflict(const clang::CompoundStmt* block);
            static const clang::CallExpr* opened_file_of(const clang::Stmt* statement,
                                                         OpenFile&          entry);
            static bool        mode_access(const clang::Expr* mode, bool& reads, bool& writes);
            static std::string file_open_conflict_message(const std::string& name);

            // R176's nested half: an open inside a branch or a loop of the block, against
            // the files the block already has open when the statement begins.
            void check_nested_file_opens(const clang::Stmt*           statement,
                                         const std::vector<OpenFile>& open);
            void walk_nested_file_opens(const clang::Stmt*           statement,
                                        const std::vector<OpenFile>& inherited);
            std::vector<OpenFile> without_null_stream(const std::vector<OpenFile>& open,
                                                      const clang::Expr*           condition,
                                                      bool when_true) const;
            bool null_in_arm(const clang::Expr* condition, const clang::VarDecl* variable,
                             bool when_true) const;
            void streams_let_go(const clang::Stmt* statement, const std::vector<OpenFile>& open,
                                std::vector<const clang::VarDecl*>& released) const;
            bool stream_use_observes(const clang::DeclRefExpr* use) const;
            bool is_null_constant(const clang::Expr* expr) const;
            static std::string nested_open_conflict_message(const std::string& name);
            void               check_eof_comparison(clang::BinaryOperator* op);
            bool               is_eof_macro(const clang::Expr* expr) const;
            static bool        is_read_only_mode(const clang::Expr* mode);

            // R177 (22.4) — whether every stream a block-scope variable is ever given in
            // its function is opened for reading only. Answered over the whole body, in
            // no order, so a reopen anywhere settles it; a call of the project the stream
            // is handed to ends the claim for the writes it may precede.
            bool        stream_held_read_only(const clang::VarDecl* variable);
            static bool read_only_opening(const clang::Expr* value, uint32_t& openings);
            bool stream_use_keeps_mode(const clang::DeclRefExpr* use, uint32_t& openings,
                                       std::vector<const clang::CallExpr*>& handoffs) const;
            bool stream_call_keeps_mode(const clang::FunctionDecl* callee) const;
            bool handoff_may_precede(const clang::VarDecl*  variable,
                                     const clang::CallExpr* write) const;
            bool in_shared_loop(const clang::Stmt* other, const clang::Stmt* write) const;
            bool given_value_between(const clang::VarDecl* variable, const clang::Stmt* handoff,
                                     const clang::Stmt* write) const;
            static bool        gives_value(const clang::Stmt*    statement,
                                           const clang::VarDecl* variable);
            static bool        contains_switch_case(const clang::Stmt* statement);
            static std::string file_dereference_message();
            static std::string release_unallocated_message();
            static std::string write_read_only_message();
            static std::string eof_comparison_message();
            // R173 (21.26) — the timed lock may only be applied to a mutex created
            // able to time out. The initialisation is rarely beside the use, so the
            // unit's mutex types are collected once.
            void                         check_timed_mutex(clang::CallExpr* call);
            void                         collect_mutex_types();
            static const clang::VarDecl* addressed_object(const clang::Expr* expr);
            static std::string           timed_mutex_message(llvm::StringRef name);
            static std::string           thread_object_storage_message();

            /*
             *   What one translation unit does with one record type, for Dir 4.8: whether
             *   it ever needs the definition, and where it first names a pointer to it.
             */
            struct RecordUse
            {
                bool                  needs_definition = false;
                clang::SourceLocation first_pointer;
            };

            // --- Directives — rules_directives.cpp.
            //     R204 (Dir 4.3) — assembly confined to a place set aside for it. The
            //     body check rides VisitFunctionDecl; file-scope assembly is its own node.
            void               check_assembly_isolation(clang::FunctionDecl* function);
            void               check_file_scope_assembly(const clang::FileScopeAsmDecl* decl);
            static std::string assembly_isolation_message(bool calls);
            static std::string file_scope_assembly_message();
            //     R202 (Dir 1.2) — extensions the compiler defines. Each form is its own
            //     node, so the toolchain need not be named to find them.
            void check_language_extensions(const clang::Decl* declaration);
            void check_builtin_call(const clang::CallExpr* call);
            // The trap Clang writes in place of an argument it cannot pass through an
            // ellipsis, and whether a body holds one.
            bool is_recovery_trap(const clang::CallExpr* call) const;
            bool holds_recovery_trap(const clang::Stmt* statement) const;
            void check_zero_length_array(clang::QualType type, clang::SourceLocation where);
            static std::string language_extension_message(const char* what);
            //     R208 (Dir 4.8) — a record this unit only points to. Facts are gathered
            //     as the traversal goes and read once afterwards.
            //     R207 (Dir 4.6) — a basic numerical type used to declare an object.
            //     The *written* type is what is asked, never the canonical one.
            void check_basic_numeric_type(const clang::DeclaratorDecl* declaration,
                                          clang::QualType type, clang::SourceLocation where);
            static bool        is_written_as_basic_numeric(clang::QualType type);
            static std::string basic_numeric_type_message();
            //     And a typedef of one whose name states no width (C only).
            void               check_basic_numeric_typedef(const clang::TypedefNameDecl* alias);
            static std::string basic_numeric_typedef_message(llvm::StringRef name);
            static bool        names_stdint_type(llvm::StringRef name);
            void note_record_type(clang::QualType type, clang::SourceLocation where);
            void note_record_use(const clang::RecordDecl* record, bool indirect,
                                 clang::SourceLocation where);
            void note_record_completeness(clang::QualType type);
            static std::string opaque_type_message(llvm::StringRef name);

            // --- Chapter 1 (A standard C environment) — rules_standardc.cpp.
            //     R047 (1.1), the translation-limits half. Each check rides whichever
            //     visitor already sees the node it counts; the syntax-and-constraints
            //     half is a diagnostic question and is not here.
            void               check_declared_limits(const clang::FunctionDecl* function);
            void               check_call_limits(const clang::CallExpr* call);
            void               check_switch_limits(const clang::SwitchStmt* statement);
            void               check_record_limits(const clang::RecordDecl* record);
            void               check_enum_limits(const clang::EnumDecl* declaration);
            void               check_block_limits(const clang::CompoundStmt* block);
            void               check_string_limits(const clang::StringLiteral* literal);
            void               check_object_limits(const clang::VarDecl* declaration);
            static std::string translation_limit_message(const char* what, uint32_t found,
                                                         uint32_t guaranteed);
            static std::string object_size_limit_message(uint64_t bytes);

            // --- Chapter 19 (Overlapping storage) — rules_overlap.cpp.
            //     Rides chapter 18's VisitRecordDecl; 19.1 is Undecidable/System.
            void               check_union_declared(const clang::RecordDecl* decl);
            void               check_union_keyword(const clang::TypeLoc& location);
            bool               union_defined_here(const clang::RecordDecl* decl) const;
            std::string        union_name_of(const clang::RecordDecl* decl) const;
            static std::string union_message();
            static std::string union_keyword_message(const std::string& name);
            void               check_overlapping_assignment(clang::BinaryOperator* op);
            static const clang::MemberExpr* union_member_of(const clang::Expr* expr);
            bool union_access_range(const clang::Expr* expr, int64_t& offset,
                                    int64_t& size) const;
            bool same_object(const clang::Expr* first, const clang::Expr* second) const;

            // Rule 19.1 / C++ 8.18.1's second shape: a slice of an array copied over an
            // overlapping slice of the same array. A pointer argument is reduced to the
            // object it addresses and a byte offset into it; where both arguments reduce
            // to one object, the two byte ranges settle the question.
            struct SliceOrigin
            {
                const clang::Expr* object = nullptr;
                int64_t            offset = 0;
                bool               known  = false;
            };

            SliceOrigin        slice_origin_of(const clang::Expr* argument);
            static std::string overlapping_copy_message(int64_t bytes, int64_t apart);
            static std::string identical_copy_message(int64_t bytes);
            void               check_overlapping_copy(clang::CallExpr* call);
            static std::string overlapping_assignment_message(llvm::StringRef target,
                                                              llvm::StringRef source);
            // R134 (19.3) — a member read that is not the member last written. Decidable
            // over one block, for a union the block owns, so it rides VisitCompoundStmt.
            void check_union_member_read(const clang::CompoundStmt* block);
            static const clang::VarDecl*
            assigned_union_member_of(const clang::Stmt*       statement,
                                     const clang::FieldDecl*& member);
            static const clang::VarDecl*
                               initialised_union_member_of(const clang::Stmt*       statement,
                                                           const clang::FieldDecl*& member);
            static bool        is_byte_access_member(const clang::ValueDecl* member);
            static std::string union_member_read_message(llvm::StringRef read,
                                                         llvm::StringRef held);

            // --- Chapter 23 (Generic selections) — rules_generic.cpp.
            //     Chapter 23 owns VisitGenericSelectionExpr; no other chapter visits
            //     that node. R195 reuses chapter 13's side-effect counter and R199 the
            //     chapter-10 essential type engine.
            void check_generic_in_macro(const clang::GenericSelectionExpr* expr);
            void
            check_generic_controlling_side_effects(const clang::GenericSelectionExpr* expr);
            void check_generic_association_types(const clang::GenericSelectionExpr* expr);
            void check_generic_default_position(const clang::GenericSelectionExpr* expr);
            void check_generic_pointer_default(const clang::GenericSelectionExpr* expr);
            void check_generic_essential_type(const clang::GenericSelectionExpr* expr);
            static const clang::Expr*
                        generic_controlling_expr(const clang::GenericSelectionExpr* expr);
            static bool holds_macro_argument(const clang::Stmt*          node,
                                             const clang::SourceManager& sources);
            static bool is_unnamed_record(clang::QualType type);
            static bool converts_implicitly(clang::QualType from, clang::QualType to);
            static std::string generic_macro_message();
            static std::string generic_macro_argument_message();
            static std::string generic_side_effect_message();
            static std::string generic_no_association_message();
            static std::string generic_association_type_message();
            static std::string generic_pointer_default_message();
            static std::string generic_default_position_message();
            static std::string generic_essential_type_message(const char* essential,
                                                              const char* standard);

            // --- Chapter 12 (Expressions) — rules_expressions.cpp
            void            check_sizeof_array_param(clang::UnaryExprOrTypeTraitExpr* expr);
            void            check_shift_range(clang::BinaryOperator* op);
            void            check_comma_operator(clang::BinaryOperator* op);
            void            check_atomic_member(clang::MemberExpr* expr);
            void            check_operator_precedence(clang::BinaryOperator* op);
            void            check_conditional_precedence(clang::ConditionalOperator* op);
            void            check_precedence_operand(const clang::Expr* operand, uint32_t own);
            void            check_sizeof_parentheses(clang::UnaryExprOrTypeTraitExpr* expr);
            void            check_constant_wraparound(clang::BinaryOperator* op);
            bool            in_unevaluated_branch(const clang::Expr* expression);
            static uint32_t misra_precedence(const clang::Expr* expr);

            // R356 (C++ 8.0.1) — parenthesisation, on the C++ ranking table. The scale
            // differs from Rule 12.1's, so the table is its own.
            static const uint32_t CPP_RANKING_OTHER = 14U;

            static uint32_t cpp_operator_ranking(const clang::Expr* expr);
            void            check_cpp_parenthesisation(const clang::Expr* expr);
            void            check_cpp_ranked_operand(const clang::Expr* operand, uint32_t own);
            void            check_cpp_sizeof_parentheses(clang::UnaryExprOrTypeTraitExpr* expr);
            static std::string precedence_message();
            static std::string sizeof_parentheses_message();
            static std::string constant_wraparound_message();
            static std::string sizeof_array_param_message();
            static std::string shift_range_message();
            static std::string essential_shift_range_message();
            static std::string comma_operator_message();
            static std::string atomic_member_message();

            // --- Chapter 17 — rules_functions.cpp
            void                            check_function_flow(clang::FunctionDecl* function);
            static std::vector<bool>        reachable_blocks(const clang::CFG& cfg);
            static const clang::ReturnStmt* block_return(const clang::CFGBlock& block);
            static std::string              valueless_return_message();
            static bool                     ends_in_throw(const clang::CFGBlock& block);
            void                            check_array_arguments(clang::CallExpr* call);
            static bool                     refers_to_parameter(const clang::Expr* expr);
            bool                            is_va_list_type(clang::QualType type) const;
            static bool        writes_va_list(const clang::TypeSourceInfo* written);
            void               check_va_list_type(const clang::TypeLoc& location);
            static std::string single_exit_message();
            static std::string array_argument_message(uint64_t provided, uint64_t required);
            static std::string unused_return_message();
            std::string        noreturn_returns_message() const;
            static std::string fallthrough_message();
            static std::string noreturn_suggest_message();
            static std::string recursion_message();
            static std::string param_message();
            static std::string noreturn_void_message();
            static std::string bare_function_message();
            static std::string stdarg_message();

            // --- Chapter 14 (Control statement expressions) — rules_ctrlexpr.cpp.
            //     Called from the chapter-15 control-flow Visit methods (one visitor
            //     per statement kind), since chapter 14 constrains the expressions in
            //     those same if / while / do / for statements.
            void check_loop_counter(const clang::Expr* condition, const clang::Expr* increment,
                                    const clang::Stmt* body, clang::SourceLocation location,
                                    const char* kind);
            void check_for_wellformed(clang::ForStmt* statement);
            // What a for statement's first clause does to the loop's counter (R028).
            enum class FirstClause
            {
                SetsCounter,         // empty, sets it, defines it, or may set it unseen
                DefinesWithoutValue, // declares it, or what holds it, with no initializer
                LeavesCounter        // sets other objects, or nothing at all
            };
            FirstClause first_clause_effect(const clang::Stmt* init,
                                            const clang::Expr* counter) const;
            // R384 (C++ 9.5.1) — a legacy for statement should be simple: six clauses
            // that between them make the iteration count readable off the loop.
            void                      check_simple_for_loop(const clang::ForStmt* loop);
            static const clang::Expr* relational_bound(const clang::Expr*    condition,
                                                       const clang::VarDecl* counter);
            static bool counter_step(const clang::Expr*    increment,
                                     const clang::VarDecl* counter, const clang::Expr*& step);
            bool        bound_fits_counter(const clang::Expr*    bound,
                                           const clang::VarDecl* counter) const;
            static bool names_variable(const clang::Expr* expr, const clang::VarDecl* variable);
            static void note_named_variable(const clang::Expr*               expr,
                                            std::set<const clang::VarDecl*>& out);
            void        report_unsimple_loop(const clang::ForStmt* loop, const char* because);

            bool compares_object_with_itself(const clang::Expr* condition, bool& value);
            static std::string self_comparison_message(bool value);
            void               check_cpp_invariant_operands(const clang::Expr*    controlling,
                                                            clang::SourceLocation location);
            void               check_conditional_invariant(const clang::Expr*    controlling,
                                                           clang::SourceLocation location);
            // Which statement a controlling expression belongs to. MISRA C:2025 Rule
            // 14.3's exceptions are written for three exact forms, one of each loop, so
            // the statement has to be known; C++ Rule 0.0.2's are not the same forms.
            enum class Controlling
            {
                If,
                For,
                While,
                Do
            };
            void check_invariant_condition(const clang::Expr*    condition,
                                           clang::SourceLocation location,
                                           Controlling           statement);
            void check_switch_invariant(const clang::SwitchStmt* statement);
            bool comparison_fixed_by_range(const clang::Expr* condition);
            bool comparisons_fix_value(const clang::Expr* condition, bool& value,
                                       std::string& object);
            bool is_exception_literal(const clang::Expr* condition, bool truth) const;
            static std::string range_invariant_message();
            static std::string interval_invariant_message(const std::string& object,
                                                          bool               value);
            void               check_boolean_condition(const clang::Expr*    condition,
                                                       clang::SourceLocation location);
            static std::string float_counter_message(const char* kind, const std::string& name);
            static std::string invariant_message();
            static std::string boolean_condition_message();
            static std::string for_counter_body_message();
            static std::string for_update_noncounter_message();
            static std::string for_multiple_counters_message();
            static std::string for_first_clause_message(bool defined);
            static std::string for_missing_clause_message(bool second, bool third);
            static std::string for_condition_effect_message();

        private:
            clang::ASTContext& context;

            // Whether the traversal is inside the compound statement of a catch
            // handler, which is the only place an empty throw may appear (R428). A
            // lambda written inside a handler clears it: the body may run long after
            // the handler has finished.
            bool in_catch_handler = false;

            // The return type of the function whose body the traversal is inside, and
            // for a lambda the return type of its call operator. R342 (C++ 6.8.2) needs
            // it because the syntax of returning a reference to a local is the syntax of
            // returning its value: only the function's own declaration separates them.
            //
            // A stack rather than one value, since a lambda body sits inside another
            // function's and must not be read as that function.
            std::vector<clang::QualType> return_types;

            // Where each automatic object was declared, as a depth in the scope stack
            // chapter 5 already maintains. Read by R343, which the standard tells to
            // compare lifetimes and defines two objects declared in the same scope as
            // having the same one, and by C's R127 for a block nested in a function.
            std::unordered_map<const clang::VarDecl*, uint32_t> declaration_depths;

            // Chapter 18: whether each local pointer or pointer parameter keeps what it
            // was given -- nothing in its function assigns it, takes its address or binds
            // a reference to it. Asked once per pointer, since answering scans the body.
            std::unordered_map<const clang::VarDecl*, bool> unretargeted_pointers;

            // Chapters 21 and 22: per-variable answers each of which scans the variable's
            // whole function, so each is asked once -- whether a stream variable only
            // ever holds read-only streams (R177), whether a variable keeps the value
            // its declaration gave it (R165, R175), whether a pointer only ever holds
            // the library's locale structure (R166), whether an array is an unterminated
            // string nothing writes (R164), and whether a resource variable's claim ends
            // somewhere in its function (R174).
            std::unordered_map<const clang::VarDecl*, bool> read_only_streams;
            std::unordered_map<const clang::VarDecl*, bool> unwritten_variables;
            std::unordered_map<const clang::VarDecl*, bool> locale_structure_pointers;
            std::unordered_map<const clang::VarDecl*, bool> unterminated_arrays;
            std::unordered_map<const clang::VarDecl*, bool> resource_claims_end;

            // R177: the calls of the project each such stream variable is handed to,
            // which end its read-only claim for the writes they may precede.
            std::unordered_map<const clang::VarDecl*, std::vector<const clang::CallExpr*>>
                stream_handoffs;

            // How many template instantiations enclose the node being visited; see
            // in_template_instantiation.
            uint32_t instantiation_depth = 0U;

            // How many functions, classes and variables the compiler generated from a
            // template enclose the node being visited, explicit specializations not among
            // them; see in_generated_code. The stack says which of the enclosing
            // functions counted.
            uint32_t          generated_depth = 0U;
            std::vector<bool> generated_functions;

            // R122/R372: the value each local asked about holds for the whole of its
            // function, where it is a constant nothing writes and no condition reads.
            std::unordered_map<const clang::VarDecl*, std::optional<llvm::APSInt>>
                unwritten_constants;

            // R334's scopes: the names of the variables each enclosing scope holds,
            // outermost first. Deliberately separate from chapter 5's stack — the two
            // rules disagree about what introduces a scope.
            std::vector<std::set<std::string>> shadow_scopes;

            // The body of the function being traversed, so that the compound statement
            // which *is* that body does not open a second scope: the amplification puts
            // a function's parameters in the same scope as its body.
            const clang::Stmt* shadow_function_body = nullptr;

            // R334: the variables each namespace has declared so far, kept across its
            // closing brace so that the namespace opened again -- or an out-of-line
            // definition of one of its members -- still finds them; how many class template
            // instantiations enclose the node, whose members nobody wrote; and how many
            // scopes each function entered for the contexts an out-of-line definition
            // belongs to.
            std::map<const clang::NamespaceDecl*, std::set<std::string>> namespace_variables;
            uint32_t                                                     shadow_generated = 0U;
            std::vector<uint32_t>                                        semantic_scope_counts;

            // The per-function state enter_function_scope saves, so that the five
            // traversal entry points can share one implementation.
            std::vector<bool>               instantiated_functions;
            std::vector<const clang::Stmt*> enclosing_bodies;

            // How many try blocks enclose the node being visited — handlers excluded,
            // because a throw inside a handler is not caught by the try it belongs to.
            // R342 exempts a throw that this function catches itself. Counted per
            // function: a lambda's body and a local class's member are functions of
            // their own, which a try around them does not catch, so each starts at zero
            // and the count of the function around it is kept here meanwhile.
            uint32_t              try_block_depth = 0U;
            std::vector<uint32_t> enclosing_try_depths;

            // R472 (28.3.1): the callables already judged as predicates -- by declaration,
            // the number of arguments the library calls them with, and how they were
            // handed over (directly, through std::ref, through std::cref) -- so that one
            // written callable is judged once however often it is passed.
            std::set<std::tuple<const clang::Decl*, uint32_t, uint32_t>> judged_predicates;

            // R302 (0.1.1): the functions already asked, so that one reached twice is
            // counted once among its template's instantiations; the templates whose
            // instantiations were asked, in the order first met, and where each is.
            // And whether each class -- or each constructor -- can hand the object's
            // address to code this rule cannot see, asked once per class in the unit.
            std::unordered_set<const clang::FunctionDecl*>              written_functions;
            std::vector<WritePatternFindings>                           write_patterns;
            std::unordered_map<const clang::FunctionDecl*, std::size_t> write_pattern_index;
            std::unordered_map<const clang::Decl*, bool>                write_publishing;

            // R458 (21.6.4): where this unit defined each form of the global
            // operator delete, answered once the traversal is over.
            clang::SourceLocation sized_delete;
            clang::SourceLocation unsized_delete;

            // The language of this unit, fixed for the whole traversal — read once from
            // LangOpts rather than asked per node, since a translation unit is one
            // language throughout. Only twin() and the C++-only detectors consult it;
            // everything else is kept honest by RuleReporter's gate.
            bool is_cpp = false;

            RuleReporter                             reporter;
            std::unordered_set<const clang::IfStmt*> chain_else_ifs;

            // Chapter 7: one constant written once is one finding, however many times a
            // macro carrying it is expanded. Keyed by rule and spelling location.
            // Chapters 10 and 13 report through the same set, for the same reason.
            std::set<std::pair<std::string, uint32_t>> reported_literals;

            // Chapter 13: Rule 13.3 constrains a whole full expression, so one is
            // judged once however many increments it holds. Rule 13.2 constrains one
            // too, and is reached from three different nodes, so it keeps its own note
            // of which have been judged.
            std::set<const clang::Expr*> reported_full_expressions;
            std::set<const clang::Expr*> ordered_full_expressions;

            // Chapter 11: the zero of every '{ 0 }' that initialises an aggregate or a
            // union, which Rule 11.9's exception permits. Filled as each braced list is
            // visited, which is before the conversion inside it.
            std::unordered_set<const clang::Expr*> zero_initializer_literals;

            // Chapter 5: the scopes enclosing the declaration being visited, innermost
            // last, and the unit's file-scope ordinary identifiers (built once).
            std::vector<Scope> scopes;
            FileScopeNames     file_names;
            FileScopeNames     file_tags;
            bool               file_names_collected = false;

            // Chapter 8: every function whose address is taken somewhere in this unit,
            // which Rule 8.13 reads before offering to qualify a parameter. Collected
            // once, on the first function that asks.
            std::unordered_set<const clang::FunctionDecl*> addressed_functions;
            bool addressed_functions_collected = false;

            // Chapter 22: every mutex this unit initialises, and with what, which Rule
            // 21.26 reads. Collected once, on the first timed lock that asks.
            std::unordered_map<const clang::VarDecl*, MutexKind> mutex_types;
            std::unordered_set<const clang::VarDecl*>            recursive_mutexes;
            bool                                                 mutex_types_collected = false;

            // Rule 5.2 at file scope. The block scopes above come and go with the
            // traversal; this one lasts the whole unit, and is filled in source order as
            // the file-scope declarations are visited rather than up front, so a clash
            // is always reported at the later of the two declarations.
            Scope file_scope;

            // What the preprocessor layer recorded for this same unit — Rule 5.5's
            // input. Read only.
            const MacroFacts& macros;

            // What the diagnostic surface recorded for it: where the parse failed,
            // which the rules that answer from an absence ask through
            // in_recovered_function. Read only.
            const DirectiveDiagnostics& diagnostics;

            // Built on the first function Rule 2.1 examines and kept for the unit: it
            // caches each function's control-flow graph, which a per-function manager
            // would build and throw away.
            std::unique_ptr<clang::AnalysisDeclContextManager> analysis_contexts;

            // Chapter 22's threading lifecycle rules (22.14, 22.19, 22.20) are answered
            // across the whole unit rather than at any one call: 22.19's own example has
            // two *different functions* waiting on one condition variable with different
            // mutexes. These are filled as the traversal goes and read once at the end.
            std::unordered_map<const clang::VarDecl*, std::set<std::string>>
                thread_object_calls;
            std::unordered_map<const clang::VarDecl*, clang::SourceLocation>
                thread_object_first;
            // R189 (22.16) — where each mutex was first locked, which is where the rule
            // reports; and the objects the unit reached outside the threading API, which
            // ends any claim that this unit's calls are all the calls there are.
            std::unordered_map<const clang::VarDecl*, clang::SourceLocation>
                                                      thread_object_locked;
            std::unordered_set<const clang::VarDecl*> escaped_thread_objects;
            // Dir 4.8's per-unit facts.
            std::unordered_map<const clang::RecordDecl*, RecordUse>          record_uses;
            std::unordered_map<const clang::VarDecl*, const clang::VarDecl*> condition_mutex;
            std::vector<std::pair<const clang::VarDecl*, clang::SourceLocation>>
                condition_conflicts;

            // The unit's preprocessor, still alive while the AST is walked. Rule 2.1's
            // reachability analysis is Clang's own, and it reads the preprocessor to
            // tell code made unreachable by a configuration macro — which is deliberate
            // — from code that is simply dead.
            clang::Preprocessor& preprocessor;
        };
    } // namespace detail
} // namespace envy_ast
