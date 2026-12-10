/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_exceptions.cpp
* Description: Detectors for the MISRA C++:2023 exception-handling guidelines,
*              together with the expression and library rules that share no node
*              with any MISRA C detector.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <unordered_set>
#include <vector>
#include <map>

#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ExprConcepts.h>
#include <clang/AST/TypeLoc.h>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R427 · Rule 18.1.1 and R428 · Rule 18.1.2 — what may be thrown, and where a
        // rethrow may appear.
        //
        // An exception object of pointer type leaves the ownership of whatever it points
        // at unsettled: the thrower's scope is gone and every handler up the chain may
        // reasonably assume another one frees it. Thrown by value, the language manages
        // the object's lifetime.
        //
        // A throw with no operand re-raises the exception being handled, which is how
        // one handler passes the work to another. Outside a handler there is nothing to
        // re-raise, and the program terminates in an implementation-defined way.
        bool RuleVisitor::VisitCXXThrowExpr(clang::CXXThrowExpr* expr)
        {
            const clang::Expr* thrown = expr->getSubExpr();
            if (thrown == nullptr)
            {
                if (!in_catch_handler)
                {
                    reporter.report("R428", expr->getBeginLoc(),
                                    "This throw has no operand, so it re-raises the "
                                    "exception currently being handled — but it is not "
                                    "inside a catch handler, where there is nothing to "
                                    "re-raise. The program terminates instead.");
                }
                return true;
            }

            // R342 (6.8.2) — a throw that leaves the function counts as a return, so
            // the address of a local carried out on one dangles exactly as a returned
            // one does. A throw this function catches itself is exempt, which
            // try_block_depth answers.
            if (try_block_depth == 0U)
            {
                check_returned_local(thrown, expr->getBeginLoc(), true);
            }

            if (thrown->getType()->isPointerType())
            {
                reporter.report("R427", expr->getBeginLoc(),
                                "This throws a pointer. Nothing then says which handler "
                                "is to destroy what it points at, or when — the throwing "
                                "scope is already gone. Throw the object by value and let "
                                "the language manage its lifetime.");
            }

            return true;
        }

        // A rethrow is legal in the handler's own compound statement, and the body of a
        // lambda written inside a handler does not count: it may be called long after
        // the handler has finished. Tracking the handler as the traversal enters and
        // leaves it is what keeps those two apart, so the traversal is overridden rather
        // than the node merely visited.
        bool RuleVisitor::TraverseCXXCatchStmt(clang::CXXCatchStmt* statement)
        {
            if (statement == nullptr)
            {
                return true;
            }

            check_catch_by_reference(statement);

            const bool outer = in_catch_handler;
            in_catch_handler = true;
            const bool result =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCXXCatchStmt(statement);
            in_catch_handler = outer;
            return result;
        }

        bool RuleVisitor::TraverseLambdaExpr(clang::LambdaExpr* expr)
        {
            // R357 (8.1.1) and R358 (8.1.2) — what a default capture on a lambda
            // that outlives its full expression hides.
            check_lambda_default_capture(expr);

            const bool outer = in_catch_handler;
            in_catch_handler = false;

            // A lambda body is a function body, and R342 must read its return type
            // rather than the enclosing function's. RecursiveASTVisitor reaches the body
            // from here rather than through TraverseFunctionDecl, so the push belongs
            // here too.
            const clang::CXXMethodDecl* call_operator = expr->getCallOperator();
            if (call_operator != nullptr)
            {
                return_types.push_back(call_operator->getReturnType());
            }

            // And a try written around the lambda catches nothing its body throws: the
            // body runs when the closure is called, not where it is written, so R342
            // counts its try blocks from none.
            const uint32_t enclosing_tries = try_block_depth;
            try_block_depth                = 0U;

            // A lambda's body is a function body of its own, and the closure's call operator
            // is implicit code the traversal never visits, so VisitFunctionDecl asks it
            // nothing. It is asked here what every definition's body is, and R433 (18.5.1)
            // with it, the one question VisitFunctionDecl asks of a body before its guard.
            // Until 2026-10-19 only R475 (28.6.3) and R478 (30.0.2) were asked of a lambda.
            // Ask nothing of a dependent body: a generic lambda's operator is a template,
            // asked through its specializations below, and a lambda in a template's pattern
            // is answered in each instantiation of the template, which holds a lambda of its
            // own. Both are still walked for R475's moved-from objects, as they always were.
            if ((call_operator != nullptr) && !expr->isGenericLambda() &&
                !llvm::cast<clang::DeclContext>(call_operator)->isDependentContext())
            {
                auto* function = const_cast<clang::CXXMethodDecl*>(call_operator);

                check_escaping_exception(function);
                check_function_body(function, function->getBody());
            }
            else
            {
                check_moved_from_paths(expr->getBody());
                check_generic_lambda_specializations(expr);
            }

            // R472 (28.3.1) — a call written in a generic lambda's body is seen nowhere
            // else (rules_cpp_predicates.cpp).
            check_generic_lambda_predicates(expr);

            // R334 (6.4.1) — a lambda's parameters and its init-captures are in a scope of
            // its own, inner to the one it is written in. Without it they were recorded in
            // that enclosing scope, where a later declaration of the same name read as
            // hiding them.
            open_shadow_scope();

            const bool result =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseLambdaExpr(expr);

            close_shadow_scope();

            if (call_operator != nullptr)
            {
                return_types.pop_back();
            }

            try_block_depth  = enclosing_tries;
            in_catch_handler = outer;
            return result;
        }

        // A generic lambda's call operator is a template, and what the program calls is its
        // specializations, members of the closure class and so implicit code no traversal
        // enters. Each one with a body is asked what a function template's instantiation is
        // asked, and counted as an instantiation while it is, so that every check reads it
        // as it reads one: R392 passes over it under Rule 10.1.1's exception for a
        // template's parameters, and R305 asks each specialization's parameters, which is
        // Rule 0.2.2's own reading of a parameter whose use varies between instantiations,
        // and R342 asks each one's returns, which its pattern leaves to it wherever they
        // depend on the lambda's parameters. A generic lambda in a template's pattern is
        // dependent and answered by the instantiation of the template that holds it; a
        // lambda written in a specialization's body is implicit code too, and is not
        // reached.
        void RuleVisitor::check_generic_lambda_specializations(const clang::LambdaExpr* expr)
        {
            const clang::FunctionTemplateDecl* pattern = expr->getDependentCallOperator();
            if (!expr->isGenericLambda() || (pattern == nullptr) ||
                llvm::cast<clang::DeclContext>(expr->getLambdaClass())->isDependentContext())
            {
                return;
            }

            const clang::Stmt* body = nullptr;

            for (clang::FunctionDecl* specialization : pattern->specializations())
            {
                body = specialization->getBody();
                if (!specialization->isThisDeclarationADefinition() ||
                    (!llvm::isa_and_nonnull<clang::CompoundStmt>(body) &&
                     !llvm::isa_and_nonnull<clang::CoroutineBodyStmt>(body)))
                {
                    continue; // declared for an unevaluated use, and never defined
                }

                ++instantiation_depth;
                ++generated_depth;

                check_escaping_exception(specialization);
                check_function_body(specialization, body);

                // R342 (6.8.2) -- the specialization's returns, which no VisitReturnStmt
                // reaches (rules_cpp_objects.cpp).
                check_returned_locals_in(specialization, body);

                --generated_depth;
                --instantiation_depth;
            }
        }

        // A throw is a return for R342's purposes only when it leaves the function, so
        // the traversal counts the try blocks around it. The handlers are traversed at
        // the outer depth: a throw inside a handler is not caught by the try the handler
        // belongs to.
        bool RuleVisitor::TraverseCXXTryStmt(clang::CXXTryStmt* statement)
        {
            ++try_block_depth;
            bool proceed = TraverseStmt(statement->getTryBlock());
            --try_block_depth;

            for (uint32_t index = 0U; proceed && (index < statement->getNumHandlers()); ++index)
            {
                proceed = TraverseStmt(statement->getHandler(index));
            }

            return proceed;
        }

        // R431 · Rule 18.3.3 — the handler of a function-try-block on a constructor or
        // destructor must not refer to a non-static member of its class or of any base.
        //
        // By the time such a handler runs the object does not exist: if construction
        // failed, the members were never finished, and if the destructor threw they may
        // already have been destroyed. Reading one is undefined behaviour, and the code
        // looks entirely ordinary — which is exactly why it wants a detector.
        void RuleVisitor::check_function_try_block(const clang::FunctionDecl* function)
        {
            const bool special = llvm::isa<clang::CXXConstructorDecl>(function) ||
                                 llvm::isa<clang::CXXDestructorDecl>(function);
            if (!special)
            {
                return;
            }

            const auto* body = llvm::dyn_cast_or_null<clang::CXXTryStmt>(function->getBody());
            if (body == nullptr)
            {
                return; // an ordinary body, not a function-try-block
            }

            for (unsigned int index = 0U; index < body->getNumHandlers(); ++index)
            {
                MemberUseFinder finder;
                finder.TraverseStmt(body->getHandler(index)->getHandlerBlock());

                if (finder.location.isValid())
                {
                    reporter.report("R431", finder.location,
                                    "This handler belongs to a function-try-block on a "
                                    "constructor or destructor, and refers to a member of "
                                    "its own class. The object does not exist by the time "
                                    "the handler runs — its members were never finished, or "
                                    "have already been destroyed — so reading one is "
                                    "undefined behaviour.");
                }
            }
        }

        // R432 · Rule 18.4.1 — the functions that must be noexcept, because there is
        // nowhere for an exception from them to go: every destructor, every move
        // constructor and move assignment operator, every function named swap, and the
        // copy constructor of an exception object. A destructor that throws during stack
        // unwinding terminates the program in an implementation-defined way, and the
        // same applies to the initialization and shutdown phases, which run outside any
        // handler the program can install.
        //
        // A member defined as deleted is outside the rule. The implicit exception
        // specification counts: a destructor is noexcept by default, so this reports only
        // one that has been given a specification saying otherwise.
        void RuleVisitor::check_exception_unfriendly(const clang::FunctionDecl* function)
        {
            if (function->isDeleted() || !function->isThisDeclarationADefinition())
            {
                return;
            }

            const char* what = nullptr;
            if (llvm::isa<clang::CXXDestructorDecl>(function))
            {
                what = "A destructor";
            }
            else if (function->getDeclName().isIdentifier() && (function->getName() == "swap"))
            {
                // getName() requires a plain identifier: a constructor, destructor or
                // operator has none, and asking for one dereferences null in a release
                // build. Guarding the comparison is not optional here — this crashed the
                // whole analyser on the first fixture with a function-try-block.
                what = "A function named swap";
            }
            else if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function))
            {
                if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(method))
                {
                    if (constructor->isMoveConstructor())
                    {
                        what = "A move constructor";
                    }
                }
                else if (method->isMoveAssignmentOperator())
                {
                    what = "A move assignment operator";
                }
            }

            if (what == nullptr)
            {
                return;
            }

            const auto* prototype = function->getType()->getAs<clang::FunctionProtoType>();
            if (prototype == nullptr)
            {
                return;
            }

            // A defaulted or implicit special member has an exception specification that
            // Clang has not worked out yet, and asking isNothrow() about an unevaluated
            // one dereferences null. Such a member is noexcept unless something it calls
            // is not, which is a question for the member it calls rather than this rule —
            // so an unresolved specification is left alone.
            const clang::ExceptionSpecificationType kind = prototype->getExceptionSpecType();
            if ((kind == clang::EST_Unevaluated) || (kind == clang::EST_Uninstantiated))
            {
                return;
            }

            // A destructor with nothing written is noexcept by the language
            // ([except.spec]) — implicitly, which is what this rule asks for. For an
            // ordinary class Clang has already computed that and the check below sees it;
            // for a **class template's pattern** it has not, and the specification reads
            // as EST_None, which isNothrow() answers "may throw" to. That is how every
            // destructor in a template container came to be reported: ImVector and
            // ImStableVector, whose non-template equivalents are correctly silent.
            //
            // Where such a destructor really is potentially-throwing it is because a
            // base or member destructor is, and that one is reported on its own terms —
            // the same reasoning the unresolved-specification guard above uses.
            if (llvm::isa<clang::CXXDestructorDecl>(function) && (kind == clang::EST_None))
            {
                return;
            }

            // The same holds for any *defaulted* special member, and for the same
            // reason: what its specification works out to is decided by its bases and
            // its members, and inside a class template's pattern Clang has not decided
            // it — the specification reads EST_None and isNothrow() answers "may throw".
            // 'buffer(buffer&&) = default;' in a class template was reported that way.
            // Where such a member really can throw it is because a base or member
            // operation can, and that one is reported on its own terms.
            if (function->isDefaulted() && (kind == clang::EST_None))
            {
                return;
            }

            if (prototype->isNothrow())
            {
                return;
            }

            reporter.report("R432", function->getLocation(),
                            std::string(what) +
                                " must be noexcept: an exception leaving it has nowhere to "
                                "go. During stack unwinding, or in the initialization and "
                                "shutdown phases, one terminates the program in an "
                                "implementation-defined way.");
        }

        // R430 · Rule 18.3.2 — an exception of class type must be caught by reference.
        // Caught by value as a base, a derived exception is sliced and the members that
        // said what went wrong are gone before the handler reads them. A const reference
        // is better still where the handler does not modify it, since an exception object
        // can be shared between threads.
        void RuleVisitor::check_catch_by_reference(const clang::CXXCatchStmt* statement)
        {
            const clang::VarDecl* caught = statement->getExceptionDecl();
            if (caught == nullptr)
            {
                return; // catch (...) — nothing is named, so nothing is sliced
            }

            const clang::QualType type = caught->getType();
            if (type->isReferenceType() || type->isPointerType())
            {
                return; // a pointer is Rule 18.1.1's business, not this one
            }

            if (type->getAsCXXRecordDecl() == nullptr)
            {
                return; // not a class type
            }

            reporter.report("R430", caught->getLocation(),
                            "This catches an exception of class type by value. A derived "
                            "exception caught as its base is sliced — the members that "
                            "said what went wrong are gone before this handler reads them "
                            "— so catch by reference, to const where the handler does not "
                            "modify it.");
        }

        // R370 · Rule 8.3.1 and R371 · Rule 8.3.2 — the two built-in unary arithmetic
        // operators that do nothing useful.
        //
        // Negating an unsigned value yields a large positive value of the same unsigned
        // type; whether the result comes out negative at all depends on whether promotion
        // reaches a signed type, and that depends on the operand's rank and the sizes the
        // implementation chose. The type is judged *before* promotion, which is what the
        // rule asks and also the only reading under which the answer is stable.
        //
        // Unary plus performs no arithmetic: it applies integral promotion, and on a
        // function name or lambda it forces decay to a pointer. Both effects are
        // invisible in the source.
        void RuleVisitor::check_cpp_unary_arithmetic(const clang::UnaryOperator* op)
        {
            if (op->getOpcode() == clang::UO_Plus)
            {
                reporter.report("R371", op->getOperatorLoc(),
                                "The unary + operator performs no arithmetic. It applies "
                                "integral promotion, and on a function name or a lambda it "
                                "forces decay to a pointer — conversions that are invisible "
                                "here. Write static_cast where one is intended.");
                return;
            }

            if (op->getOpcode() != clang::UO_Minus)
            {
                return;
            }

            const clang::Expr* operand = op->getSubExpr();
            if (operand == nullptr)
            {
                return;
            }

            // Before promotion: the type the operand is written with, not the type the
            // language widens it to.
            const clang::QualType written = operand->IgnoreParenImpCasts()->getType();
            if (!written->isUnsignedIntegerType() || written->isBooleanType())
            {
                return;
            }

            reporter.report("R370", op->getOperatorLoc(),
                            "Unary minus is applied to an operand of unsigned type. The "
                            "result is a large positive value of that same unsigned type, "
                            "and whether it comes out negative at all depends on the "
                            "operand's rank and the integer sizes this implementation "
                            "chose.");
        }

        // R471 · Rule 26.3.1 — std::vector<bool> is a different container wearing the
        // same name: it packs its elements as bits, so it stores no objects the program
        // can refer to, several members other specializations have are missing, and the
        // guarantee that distinct elements may be modified concurrently is withdrawn.
        bool RuleVisitor::VisitTypeLoc(clang::TypeLoc location)
        {
            check_vector_of_bool(location);

            // Chapter 19: R133 (19.2), and C++ Rule 12.3.1 (R407) -- the union keyword
            // written for a union the program's own code does not define (rules_overlap.cpp).
            check_union_keyword(location);

            // Chapter 21: R159 (21.12) -- a type the floating-point environment header
            // declares (rules_stdlib.cpp).
            check_fenv_type(location);

            // Chapter 17: R015 (17.1), and C++ Rule 21.10.1 (R460) -- the variable
            // argument list type, wherever it is written (rules_functions.cpp).
            check_va_list_type(location);

            return true;
        }

        void RuleVisitor::check_vector_of_bool(const clang::TypeLoc& location)
        {
            const clang::QualType type = location.getType();
            const auto*           specialization =
                llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
                    type->getAsCXXRecordDecl());
            if (specialization == nullptr)
            {
                return;
            }

            if (specialization->getName() != "vector")
            {
                return;
            }

            const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
                specialization->getDeclContext()->getRedeclContext());
            if ((space == nullptr) || !space->isStdNamespace())
            {
                return;
            }

            const clang::TemplateArgumentList& arguments = specialization->getTemplateArgs();
            if (arguments.size() == 0U)
            {
                return;
            }

            const clang::TemplateArgument& first = arguments[0U];
            if ((first.getKind() != clang::TemplateArgument::Type) ||
                !first.getAsType()->isBooleanType())
            {
                return;
            }

            report_once("R471", location.getBeginLoc(),
                        "std::vector<bool> is a different container wearing the same name: "
                        "it packs its elements as bits, so it holds no objects to refer to, "
                        "some members other specializations have are missing, and distinct "
                        "elements may not be modified concurrently.");
        }

        // R473 · Rule 28.6.1 — std::move on a const object does not move: overload
        // resolution quietly falls back to a copy, so the call costs what it was written
        // to avoid. On an rvalue it is redundant, which reads as a misunderstanding of
        // what the call does.
        void RuleVisitor::check_move_argument(const clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || !callee->getDeclName().isIdentifier() ||
                (callee->getName() != "move") || (call->getNumArgs() != 1U))
            {
                return;
            }

            const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
                callee->getDeclContext()->getRedeclContext());
            if ((space == nullptr) || !space->isStdNamespace())
            {
                return;
            }

            const clang::Expr* argument = call->getArg(0U)->IgnoreParenImpCasts();
            if (argument->getType().isConstQualified())
            {
                reporter.report("R473", call->getBeginLoc(),
                                "The argument to std::move is const, so nothing is moved: "
                                "overload resolution falls back to a copy, silently, and "
                                "the call costs exactly what it was written to avoid.");
                return;
            }

            if (!argument->isLValue())
            {
                reporter.report("R473", call->getBeginLoc(),
                                "The argument to std::move is already an rvalue, so the "
                                "call does nothing. Where it is not redundant it is a "
                                "misreading of what std::move does — it casts, it does not "
                                "move.");
            }
        }

        // R474 · MISRA C++:2023 Rule 28.6.2 — a forwarding reference and std::forward go
        // together. A parameter declared T && with T a template parameter of its own
        // function binds whatever the caller passed, and only std::forward<T> hands it on
        // as the caller passed it: named as it stands it is an lvalue, so an overload
        // taking an rvalue is never chosen and what the caller gave up may be copied; moved
        // with std::move it becomes an rvalue even where the caller still owns it. And
        // std::forward on anything else says something its reader has to work out.
        //
        // A question about the template as written, so it is asked of the template -- the
        // traversal reads every template the unit instantiates, and on the Microsoft
        // target only those have a body -- and of ordinary code, never of an
        // instantiation, where the parameter's type has already collapsed. Three things
        // are reported: such a parameter named as an argument of a call, std::forward
        // given another type than the parameter's own, and std::forward applied to what is
        // not such a parameter. Passed over, each a reading recorded as the user's to
        // reverse: an object constructed from the parameter, which a template cannot say
        // runs a function; an operator; a use inside a lambda that captured it;
        // static_cast<T &&>, which is std::forward written out; std::forward given T && or
        // decltype of the parameter, which mean what std::forward<T> means; and
        // std::forward given decltype of an 'auto &&' variable or binding, which is their
        // forwarding idiom and which the guideline's term does not cover. Where a class
        // template's T is std::forward's argument -- T may be an lvalue reference there --
        // the advice is the cast, never std::move.
        void RuleVisitor::check_forwarding_reference_use(const clang::CallExpr* call)
        {
            // An operator is passed over whatever its operands, and in a template a call
            // through a callable is a dependent call rather than an operator call.
            if (!analysing_cpp() || in_generated_code() ||
                llvm::isa<clang::CXXOperatorCallExpr>(call) ||
                is_in_system_macro(call->getBeginLoc()))
            {
                return;
            }

            llvm::ArrayRef<clang::TemplateArgumentLoc> written;
            bool                                       only_std = false;

            if (std_forwarding_callee(call, "forward", written, only_std))
            {
                // Where unqualified lookup also found a 'forward' of the project's, which
                // one runs is not settled here: nothing is reported rather than a guess.
                if (only_std)
                {
                    check_forward_call(call, written);
                }
                return;
            }

            const bool moving = std_forwarding_callee(call, "move", written, only_std) &&
                                only_std && (call->getNumArgs() == 1U);

            const clang::Expr*                 argument  = nullptr;
            const clang::PackExpansionExpr*    expansion = nullptr;
            const clang::DeclRefExpr*          named     = nullptr;
            const clang::ParmVarDecl*          parameter = nullptr;
            const clang::TemplateTypeParmType* own       = nullptr;
            std::string                        name;
            std::string                        advice;

            for (uint32_t index = 0U; index < call->getNumArgs(); ++index)
            {
                argument  = call->getArg(index)->IgnoreParenImpCasts();
                expansion = llvm::dyn_cast<clang::PackExpansionExpr>(argument);
                if (expansion != nullptr)
                {
                    argument = expansion->getPattern()->IgnoreParenImpCasts();
                }

                named = llvm::dyn_cast<clang::DeclRefExpr>(argument);
                if ((named == nullptr) || (named->isNonOdrUse() == clang::NOUR_Unevaluated) ||
                    named->refersToEnclosingVariableOrCapture())
                {
                    continue;
                }

                parameter = llvm::dyn_cast<clang::ParmVarDecl>(named->getDecl());
                own       = (parameter == nullptr) ? nullptr
                                                   : forwarding_reference_parameter(parameter);
                if (own == nullptr)
                {
                    continue;
                }

                name   = parameter->getNameAsString();
                advice = forward_spelling(parameter, own);

                reporter.report(
                    "R474", named->getBeginLoc(),
                    moving ? "std::move on the forwarding reference '" + name +
                                 "' makes an rvalue of whatever the caller passed, an lvalue "
                                 "the caller still owns included. Hand it on as " +
                                 advice + ", which moves only what the caller gave up."
                           : "'" + name +
                                 "' is a forwarding reference passed on here as an lvalue, so "
                                 "an overload taking an rvalue is never chosen and what the "
                                 "caller gave up may be copied rather than moved. Forward it "
                                 "as " +
                                 advice +
                                 " where it is given up, once; if the function only uses it, "
                                 "declare it as a reference instead.");
            }
        }

        // std::forward with one argument: given the parameter's own template parameter
        // for a forwarding reference, and applied to nothing else.
        void RuleVisitor::check_forward_call(const clang::CallExpr*                     call,
                                             llvm::ArrayRef<clang::TemplateArgumentLoc> written)
        {
            if (call->getNumArgs() != 1U)
            {
                return;
            }

            const clang::Expr* argument = call->getArg(0U)->IgnoreParenImpCasts();
            const auto*        named    = llvm::dyn_cast<clang::DeclRefExpr>(argument);

            // The type std::forward is given, as written, and with one && on top taken off
            // -- T && collapses to what T says -- or a null type where it was given none.
            clang::QualType as_written;
            if (!written.empty() &&
                (written[0U].getArgument().getKind() == clang::TemplateArgument::Type))
            {
                as_written = written[0U].getArgument().getAsType();
            }

            clang::QualType given = as_written;
            if (!given.isNull() && !given.hasLocalQualifiers())
            {
                if (const auto* reference = given->getAs<clang::RValueReferenceType>())
                {
                    given = reference->getPointeeTypeAsWritten();
                }
            }

            if (named == nullptr)
            {
                // An operand nothing evaluates forwards nothing: a requirement, a decltype,
                // a sizeof.
                if (in_unevaluated_operand(call) || in_type_or_requirement(call))
                {
                    return;
                }

                // A member of a forwarding reference: whatever type std::forward is given,
                // the member moves or not by that type, never by what the caller passed --
                // and the one spelling that does is to forward the whole and take the
                // member of what it hands on.
                std::string               members;
                const clang::ParmVarDecl* whole = forwarded_member_of(argument, members);
                const clang::TemplateTypeParmType* own =
                    (whole == nullptr) ? nullptr : forwarding_reference_parameter(whole);

                if (own != nullptr)
                {
                    reporter.report(
                        "R474", call->getBeginLoc(),
                        "std::forward is applied here to a member of '" +
                            whole->getNameAsString() +
                            "', a forwarding reference, rather than to the forwarding "
                            "reference itself, which is the only thing the guideline lets it "
                            "forward: the type it is given decides whether the member is "
                            "moved, whatever the caller passed. Forward the whole and take the "
                            "member of what it hands on, " +
                            forward_spelling(whole, own) + members +
                            ", which moves the member only where the caller gave the whole "
                            "up.");
                    return;
                }

                reporter.report("R474", call->getBeginLoc(),
                                "std::forward is applied here to an expression that is not a "
                                "forwarding reference. It is meant for a parameter declared T "
                                "&& with T a template parameter of its own function, and "
                                "anywhere else it hides what the cast does: say std::move "
                                "where the value is given up, and nothing where it is not.");
                return;
            }

            // An unevaluated use forwards nothing.
            if (named->isNonOdrUse() == clang::NOUR_Unevaluated)
            {
                return;
            }

            const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(named->getDecl());
            const clang::TemplateTypeParmType* own =
                (parameter == nullptr) ? nullptr : forwarding_reference_parameter(parameter);

            if (own != nullptr)
            {
                // Inside a lambda that captured it, the name is the closure's: a copy, or
                // the parameter itself by reference -- passed over either way, as the
                // bare use is.
                if (named->refersToEnclosingVariableOrCapture() ||
                    forwards_as_declared(written, parameter, own))
                {
                    return;
                }

                // Printed rather than read off the source: a written range starts after a
                // leading qualifier, and this is only ever a template's own spelling.
                const std::string spelled = as_written.getAsString(context.getPrintingPolicy());

                reporter.report(
                    "R474", call->getBeginLoc(),
                    "std::forward is given '" + spelled + "' here, but '" +
                        parameter->getNameAsString() +
                        "' is a forwarding reference "
                        "to be handed on as " +
                        forward_spelling(parameter, own) +
                        ": with any other type the value category the caller passed "
                        "is not the one handed on.");
                return;
            }

            // An 'auto &&' variable, a range-for's element among them, and a binding of an
            // 'auto &&' structured binding bind the way a forwarding reference parameter
            // does, and std::forward given decltype of the name is their forwarding idiom,
            // which the guideline's term -- naming parameters -- does not reach. Given any
            // other type, or on a name that binds no reference of its own, std::forward
            // is a move or nothing as its type says, and is reported.
            if (binds_like_a_parameter(named->getDecl()) &&
                names_decltype_of(as_written, named->getDecl()))
            {
                return;
            }

            // A class template's T && or T, or a pack of them -- T fixed before the call,
            // not deduced from it -- given its own T: std::forward<T> is static_cast<T &&>
            // there, which hands the parameter on as T says for every T, where std::move
            // moves from what an lvalue-reference T refers to and the bare name copies
            // what a non-reference T gave up. The guideline still reserves std::forward
            // for forwarding references; the advice is the cast, which it leaves alone.
            const clang::TemplateTypeParmType* fixed =
                (parameter == nullptr) ? nullptr : enclosing_template_parameter(parameter);

            if ((fixed != nullptr) && !given.isNull() && !given.hasLocalQualifiers() &&
                (given.getCanonicalType() == clang::QualType(fixed, 0U)))
            {
                const std::string type_name = given.getAsString(context.getPrintingPolicy());
                const std::string name      = parameter->getNameAsString();

                // Declared T &&, a deduced T makes it a forwarding reference; declared T,
                // a deduced T is never a reference, and std::move is then what is meant.
                clang::QualType declared = parameter->getType().getCanonicalType();
                if (const auto* pack =
                        llvm::dyn_cast<clang::PackExpansionType>(declared.getTypePtr()))
                {
                    declared = pack->getPattern().getCanonicalType();
                }

                const std::string deduced =
                    declared->isRValueReferenceType()
                        ? "or have the function deduce the type, which makes '" + name +
                              "' a forwarding reference."
                        : "or have the function deduce the type, which by value is never a "
                          "reference, and say std::move.";

                reporter.report(
                    "R474", call->getBeginLoc(),
                    "std::forward is applied here to '" + name +
                        "', which is not a forwarding reference: its type depends on '" +
                        type_name +
                        "', a template parameter fixed before the call rather than deduced "
                        "from it, and the guideline reserves std::forward for forwarding "
                        "references. Neither std::move nor the bare name is right for every '" +
                        type_name +
                        "' -- one moves from what an lvalue-reference type refers to, the "
                        "other copies what a non-reference type gave up -- so write what "
                        "std::forward does here, static_cast<" +
                        type_name + " &&>( " + name + " ), " + deduced);
                return;
            }

            reporter.report(
                "R474", call->getBeginLoc(),
                "std::forward is applied here to '" + named->getDecl()->getNameAsString() +
                    "', which is not a forwarding reference. It is meant for a "
                    "parameter declared T && with T a template parameter of its own "
                    "function, and anywhere else it hides what the cast does: say "
                    "std::move where the value is given up, and nothing where it "
                    "is not.");
        }

        // A parameter declared T && where T is a cv-unqualified type parameter of the
        // parameter's own function template -- a function template, a member template, a
        // generic lambda's 'auto &&', an abbreviated one's, a pack -- and the parameter
        // type it was declared with; nullptr for anything else, a class template's T &&
        // among them. Read off canonical types, so that an alias cannot hide a reference.
        const clang::TemplateTypeParmType*
        RuleVisitor::forwarding_reference_parameter(const clang::ParmVarDecl* parameter)
        {
            const auto* function =
                llvm::dyn_cast<clang::FunctionDecl>(parameter->getDeclContext());
            if (function == nullptr)
            {
                return nullptr;
            }

            const clang::FunctionTemplateDecl* own = function->getDescribedFunctionTemplate();
            if (own == nullptr)
            {
                return nullptr;
            }

            clang::QualType type = parameter->getType();
            if (type.isNull())
            {
                return nullptr;
            }

            type = type.getCanonicalType();
            if (const auto* pack = llvm::dyn_cast<clang::PackExpansionType>(type.getTypePtr()))
            {
                type = pack->getPattern().getCanonicalType();
            }

            const auto* reference =
                llvm::dyn_cast<clang::RValueReferenceType>(type.getTypePtr());
            if (reference == nullptr)
            {
                return nullptr;
            }

            const clang::QualType pointee = reference->getPointeeType().getCanonicalType();
            if (pointee.hasQualifiers())
            {
                return nullptr;
            }

            const auto* deduced =
                llvm::dyn_cast<clang::TemplateTypeParmType>(pointee.getTypePtr());
            if ((deduced == nullptr) ||
                (deduced->getDepth() != own->getTemplateParameters()->getDepth()))
            {
                return nullptr;
            }

            return deduced;
        }

        // Whether a call names the library's 'forward' or 'move': resolved, or -- in a
        // template, where a dependent argument leaves the call unresolved -- as the
        // overload set lookup found, through 'using std::forward;' as well. only_std
        // says whether everything lookup found is the library's.
        bool
        RuleVisitor::std_forwarding_callee(const clang::CallExpr* call, llvm::StringRef name,
                                           llvm::ArrayRef<clang::TemplateArgumentLoc>& written,
                                           bool&                                       only_std)
        {
            only_std = false;

            const clang::Expr* callee = call->getCallee();
            if (callee == nullptr)
            {
                return false;
            }

            callee = callee->IgnoreParenImpCasts();

            if (const auto* lookup = llvm::dyn_cast<clang::UnresolvedLookupExpr>(callee))
            {
                const clang::DeclarationName spelled = lookup->getName();
                if (!spelled.isIdentifier() ||
                    (spelled.getAsIdentifierInfo()->getName() != name))
                {
                    return false;
                }

                bool any_std = false;
                only_std     = (lookup->getNumDecls() != 0U);

                for (const clang::NamedDecl* found : lookup->decls())
                {
                    if (found->getUnderlyingDecl()->isInStdNamespace())
                    {
                        any_std = true;
                    }
                    else
                    {
                        only_std = false;
                    }
                }

                written = lookup->template_arguments();

                return any_std;
            }

            // Resolved: the library's function by the test R473 and R475 use, and the
            // template arguments as the name was written with them.
            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(callee);
            if ((named == nullptr) || !names_std_function(call, name))
            {
                return false;
            }

            written  = named->template_arguments();
            only_std = true;

            return true;
        }

        // Whether std::forward is given what hands a forwarding reference on as the caller
        // passed it: the parameter's own T, or decltype of the parameter, either of them
        // with && added, which collapses to the same. T &, const T and decltype(( t )) are
        // not: they never hand on an rvalue, or never a modifiable one.
        bool
        RuleVisitor::forwards_as_declared(llvm::ArrayRef<clang::TemplateArgumentLoc> written,
                                          const clang::ParmVarDecl*                  parameter,
                                          const clang::TemplateTypeParmType*         own)
        {
            if (written.empty() ||
                (written[0U].getArgument().getKind() != clang::TemplateArgument::Type))
            {
                return true; // nothing given that can be compared, so nothing is claimed
            }

            const clang::QualType as_written = written[0U].getArgument().getAsType();
            if (as_written.isNull())
            {
                return true;
            }

            // T && says what T says, through an alias too.
            clang::QualType given = as_written;
            if (const auto* reference = given->getAs<clang::RValueReferenceType>())
            {
                if (!given.hasLocalQualifiers())
                {
                    given = reference->getPointeeTypeAsWritten();
                }
            }

            if (!given.hasLocalQualifiers() &&
                (given.getCanonicalType() == clang::QualType(own, 0U)))
            {
                return true;
            }

            // decltype( t ), and decltype( t) &&, written directly or through an alias or
            // a typedef: an alias hides the decltype from the outermost type node, and a
            // dependent decltype's canonical type is not T.
            return names_decltype_of(as_written, parameter);
        }

        // Whether a type as written is decltype( e) of one entity -- looking through
        // aliases and typedefs, and through one && written on top, which collapses to it.
        // decltype(( e )) is not, nor decltype( e) &, nor a qualified one: they never hand
        // on an rvalue, or never a modifiable one.
        bool RuleVisitor::names_decltype_of(clang::QualType         given,
                                            const clang::ValueDecl* entity)
        {
            bool               stripped = false;
            const clang::Type* node     = nullptr;

            while (!given.isNull() && !given.hasLocalQualifiers())
            {
                node = given.getTypePtr();

                if (const auto* named_type = llvm::dyn_cast<clang::DecltypeType>(node))
                {
                    const auto* operand =
                        llvm::dyn_cast<clang::DeclRefExpr>(named_type->getUnderlyingExpr());

                    return (operand != nullptr) && (operand->getDecl() == entity);
                }

                if (const auto* reference = llvm::dyn_cast<clang::ReferenceType>(node))
                {
                    // An && written on top, once: X && with X an lvalue reference is an
                    // lvalue reference spelled as &&.
                    if (stripped || reference->isSpelledAsLValue())
                    {
                        return false;
                    }

                    stripped = true;
                    given    = reference->getPointeeTypeAsWritten();
                    continue;
                }

                // A type that is not sugar desugars to itself.
                given = node->getLocallyUnqualifiedSingleStepDesugaredType();
                if (given.getTypePtr() == node)
                {
                    return false;
                }
            }

            return false;
        }

        // How a forwarding reference is handed on: std::forward<T>( t) with T its own
        // template parameter by name, or std::forward<decltype( t )>( t) for one declared
        // 'auto &&', whose template parameter has no name to write.
        std::string RuleVisitor::forward_spelling(const clang::ParmVarDecl*          parameter,
                                                  const clang::TemplateTypeParmType* own)
        {
            const std::string name = parameter->getNameAsString();
            const auto*       function =
                llvm::dyn_cast<clang::FunctionDecl>(parameter->getDeclContext());
            const clang::FunctionTemplateDecl* tmpl =
                (function == nullptr) ? nullptr : function->getDescribedFunctionTemplate();
            const clang::TemplateParameterList* list =
                (tmpl == nullptr) ? nullptr : tmpl->getTemplateParameters();

            if ((list != nullptr) && (own->getIndex() < list->size()))
            {
                const clang::NamedDecl* declared = list->getParam(own->getIndex());
                if (!declared->isImplicit() && declared->getDeclName().isIdentifier())
                {
                    return "std::forward<" + declared->getNameAsString() + ">( " + name + " )";
                }
            }

            return "std::forward<decltype( " + name + " )>( " + name + " )";
        }

        // A variable declared 'auto &&' (a range-for's element among them): it binds
        // whatever initializes it, as a forwarding reference parameter binds what is
        // passed.
        bool RuleVisitor::declared_auto_forwarding(const clang::ValueDecl* declaration)
        {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if ((variable == nullptr) || llvm::isa<clang::ParmVarDecl>(variable))
            {
                return false;
            }

            const clang::TypeSourceInfo* written = variable->getTypeSourceInfo();
            if (written == nullptr)
            {
                return false;
            }

            const auto reference = written->getTypeLoc().getAs<clang::RValueReferenceTypeLoc>();
            if (reference.isNull())
            {
                return false;
            }

            const clang::TypeLoc pointee = reference.getPointeeLoc();
            const auto           deduced = pointee.getAs<clang::AutoTypeLoc>();

            return pointee.getAs<clang::QualifiedTypeLoc>().isNull() && !deduced.isNull() &&
                   !deduced.getTypePtr()->isDecltypeAuto();
        }

        // A name that binds whatever initializes it, as a forwarding reference parameter
        // binds what is passed: an 'auto &&' variable, and a binding of a structured
        // binding declared 'auto &&'. A binding of one declared by value names a part of
        // a copy, which std::forward can only move.
        bool RuleVisitor::binds_like_a_parameter(const clang::ValueDecl* declaration)
        {
            if (const auto* binding = llvm::dyn_cast<clang::BindingDecl>(declaration))
            {
                const clang::ValueDecl* decomposed = binding->getDecomposedDecl();

                return (decomposed != nullptr) && declared_auto_forwarding(decomposed);
            }

            return declared_auto_forwarding(declaration);
        }

        // The template type parameter a parameter is declared T && or T with, or a pack
        // of either, where T is not one of the parameter's own function's: a class
        // template's, or a function template's around a lambda that is not generic. Such
        // a T is fixed before the call rather than deduced from it, so it may be an
        // lvalue reference. nullptr for anything else -- the function's own T, a T &, a
        // qualified T.
        const clang::TemplateTypeParmType*
        RuleVisitor::enclosing_template_parameter(const clang::ParmVarDecl* parameter)
        {
            clang::QualType type = parameter->getType();
            if (type.isNull())
            {
                return nullptr;
            }

            type = type.getCanonicalType();
            if (const auto* pack = llvm::dyn_cast<clang::PackExpansionType>(type.getTypePtr()))
            {
                type = pack->getPattern().getCanonicalType();
            }

            if (const auto* reference =
                    llvm::dyn_cast<clang::RValueReferenceType>(type.getTypePtr()))
            {
                type = reference->getPointeeType().getCanonicalType();
            }

            if (type.hasQualifiers())
            {
                return nullptr;
            }

            const auto* fixed = llvm::dyn_cast<clang::TemplateTypeParmType>(type.getTypePtr());
            if (fixed == nullptr)
            {
                return nullptr;
            }

            const auto* function =
                llvm::dyn_cast<clang::FunctionDecl>(parameter->getDeclContext());
            const clang::FunctionTemplateDecl* own =
                (function == nullptr) ? nullptr : function->getDescribedFunctionTemplate();

            if ((own != nullptr) &&
                (fixed->getDepth() == own->getTemplateParameters()->getDepth()))
            {
                return nullptr;
            }

            return fixed;
        }

        // The parameter a chain of members is read out of -- 'pair.first',
        // 'pair.inner.value', reached through '.' only -- and the chain, '.first', for the
        // advice; nullptr where the expression is not such a chain. In a template whose
        // parameter's type is dependent each step is a dependent member access.
        const clang::ParmVarDecl* RuleVisitor::forwarded_member_of(const clang::Expr* argument,
                                                                   std::string&       members)
        {
            const clang::Expr*                        current   = argument;
            const clang::CXXDependentScopeMemberExpr* dependent = nullptr;
            const clang::MemberExpr*                  member    = nullptr;
            std::string                               chain;

            members.clear();

            for (;;)
            {
                current   = current->IgnoreParenImpCasts();
                dependent = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(current);
                member    = llvm::dyn_cast<clang::MemberExpr>(current);

                if (dependent != nullptr)
                {
                    if (dependent->isArrow() || dependent->isImplicitAccess() ||
                        !dependent->getMember().isIdentifier())
                    {
                        return nullptr;
                    }

                    chain   = "." + dependent->getMember().getAsString() + chain;
                    current = dependent->getBase();
                    continue;
                }

                if (member != nullptr)
                {
                    if (member->isArrow() ||
                        !member->getMemberDecl()->getDeclName().isIdentifier())
                    {
                        return nullptr;
                    }

                    chain   = "." + member->getMemberDecl()->getNameAsString() + chain;
                    current = member->getBase();
                    continue;
                }

                break;
            }

            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(current);
            if (chain.empty() || (named == nullptr) ||
                named->refersToEnclosingVariableOrCapture())
            {
                return nullptr;
            }

            members = chain;

            return llvm::dyn_cast<clang::ParmVarDecl>(named->getDecl());
        }

        // Whether an expression is part of a type -- a decltype -- or of a requirement,
        // neither of which evaluates it. in_unevaluated_operand answers for sizeof,
        // noexcept and typeid, and stops at the first declaration, which inside a
        // requires-expression is the body that holds its parameters.
        bool RuleVisitor::in_type_or_requirement(const clang::Expr* expr) const
        {
            clang::DynTypedNodeList parents = context.getParents(*expr);

            while (!parents.empty())
            {
                const clang::DynTypedNode node = parents[0];

                if ((node.get<clang::TypeLoc>() != nullptr) ||
                    (node.get<clang::RequiresExpr>() != nullptr))
                {
                    return true;
                }

                if ((node.get<clang::Decl>() != nullptr) &&
                    (node.get<clang::RequiresExprBodyDecl>() == nullptr))
                {
                    return false;
                }

                parents = context.getParents(node);
            }

            return false;
        }

        // R358 · MISRA C++:2023 Rule 8.1.2 — a lambda that outlives the expression that
        // created it should name what it captures, by value and by reference alike. A
        // default capture, '[=]' or '[&]', names nothing: the reader has to read the
        // whole body to learn what the closure depends on, and that is exactly the list
        // needed to check that no reference and no captured pointer will be dangling by
        // the time the lambda is finally called.
        //
        // The rule turns entirely on the standard's notion of a *transient* lambda —
        // one that cannot outlive its captures — and this is the first rule to need it.
        // The glossary gives two cases: a lambda that is immediately invoked, and one
        // passed to a function that does not store it. The second is defined
        // recursively, over the callee's definition in the same translation unit.
        //
        // What is implemented is the decidable envelope of that: a lambda is treated as
        // transient when it is invoked on the spot, and also when it is handed straight
        // to a call as an argument — without asking whether that callee stores it.
        //
        // That over-exempts, and deliberately. Establishing that a callee does not store
        // its argument means following the lambda through every function it is passed on
        // to, and answering "no" wrongly turns correct code into a finding. Under-
        // reporting is the direction this project takes when a rule's full statement
        // needs an analysis it does not have, and it leaves the shape the rule is really
        // about — a closure bound to a variable, a member or a return value — reported
        // exactly.
        //
        // Rule 8.1.1 wants the same notion for implicit capture of 'this', which is why
        // the question is asked by a helper rather than inline.
        void RuleVisitor::check_lambda_default_capture(const clang::LambdaExpr* lambda)
        {
            if (!analysing_cpp() || (lambda->getCaptureDefault() == clang::LCD_None))
            {
                return;
            }

            if (is_transient_lambda(lambda))
            {
                return;
            }

            // R357 · MISRA C++:2023 Rule 8.1.1 — the same lambda, a second question,
            // and the sharper of the two. Where a default capture is used to reach a
            // *member*, what is captured is not the member but 'this': the closure
            // holds a pointer to the object and reads through it whenever it is called.
            // A reader sees the member's name and infers a copy; if the object is gone
            // by then, the behaviour is undefined. Only an implicit capture counts —
            // '[this]' written out says exactly what is happening, and '[self = *this]'
            // copies the object instead.
            //
            // Required where 8.1.2 is Advisory, and reported alongside it: the same
            // '[=]' can be both an unnamed capture and a hidden 'this'.
            for (const clang::LambdaCapture& capture : lambda->captures())
            {
                if (capture.capturesThis() && capture.isImplicit())
                {
                    reporter.report("R357", lambda->getBeginLoc(),
                                    "This lambda captures 'this' without saying so — a "
                                    "default capture reaching a member captures the "
                                    "object pointer, not the member. The closure then "
                                    "reads through that pointer whenever it is called, "
                                    "which is undefined once the object is gone. Capture "
                                    "'this' explicitly, or copy the object with "
                                    "'[self = *this]'.");
                    break;
                }
            }

            reporter.report("R358", lambda->getBeginLoc(),
                            (lambda->getCaptureDefault() == clang::LCD_ByRef)
                                ? "This lambda captures by reference by default and "
                                  "outlives the expression that created it. Nothing here "
                                  "says which variables it depends on, so a reader "
                                  "cannot check that they will still exist when it is "
                                  "called — list the captures instead."
                                : "This lambda captures by copy by default and outlives "
                                  "the expression that created it. Nothing here says "
                                  "which variables it depends on, and a captured pointer "
                                  "copies the pointer rather than what it addresses — "
                                  "list the captures instead.");
        }

        // Whether a lambda cannot outlive the full expression that created it.
        //
        // Two shapes count. A lambda invoked where it is written is gone by the end of
        // the statement. And a lambda handed straight to a call is exempted here without
        // asking what the callee does with it — see the note on the rule above for why
        // that direction was chosen.
        //
        // Everything else is non-transient: bound to a variable, stored in a member,
        // returned, or assigned. Those are the closures that get called later, which is
        // when a capture can be found to be dangling.
        bool RuleVisitor::is_transient_lambda(const clang::LambdaExpr* lambda) const
        {
            const clang::Stmt* current = lambda;
            const clang::Stmt* parent  = nullptr;

            for (;;)
            {
                parent = parent_statement_of(current);
                if (parent == nullptr)
                {
                    return false;
                }

                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                {
                    // Either the thing being called — an immediate invocation, which
                    // arrives as a CXXOperatorCallExpr on the closure's operator() —
                    // or an argument to some other call. Both are transient here.
                    static_cast<void>(call);
                    return true;
                }

                // The wrappers a closure acquires on its way into an expression: the
                // materialisation of the temporary, the copy into the parameter, the
                // cleanup that destroys it at the end of the full expression.
                if (llvm::isa<clang::ParenExpr>(parent) ||
                    llvm::isa<clang::ImplicitCastExpr>(parent) ||
                    llvm::isa<clang::ExprWithCleanups>(parent) ||
                    llvm::isa<clang::CXXBindTemporaryExpr>(parent) ||
                    llvm::isa<clang::MaterializeTemporaryExpr>(parent) ||
                    llvm::isa<clang::CXXConstructExpr>(parent))
                {
                    current = parent;
                    continue;
                }

                return false;
            }
        }

        // Whether a call names a particular function template of namespace std. A
        // project's own 'move' is not the library's, which is what the namespace test
        // settles.
        bool RuleVisitor::names_std_function(const clang::CallExpr* call, llvm::StringRef name)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || !callee->getDeclName().isIdentifier() ||
                (callee->getName() != name))
            {
                return false;
            }

            const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
                callee->getDeclContext()->getRedeclContext());

            return (space != nullptr) && space->isStdNamespace();
        }

        // The object an expression puts into a potentially moved-from state, or nullptr.
        //
        // The amplification names three ways: std::move, std::forward, and a static_cast
        // to an rvalue reference, which is what those two are underneath and is written
        // out in the standard's own second example.
        const clang::VarDecl* RuleVisitor::moved_from_object(const clang::Expr* expr) const
        {
            const clang::Expr* moved = nullptr;

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expr))
            {
                if ((call->getNumArgs() == 1U) && names_std_function(call, "move"))
                {
                    moved = call->getArg(0U);
                }
                else if ((call->getNumArgs() == 1U) && names_std_function(call, "forward"))
                {
                    // std::forward takes nothing unless it yields an rvalue, and with a
                    // forwarding reference that is the caller's decision: pass an lvalue,
                    // the template parameter deduces to an lvalue reference, and
                    // forward<T> hands back the same lvalue untouched. The instantiated
                    // return type is what tells the two apart. Without this every
                    // perfect-forwarding function is reported for emptying a parameter it
                    // never touched — spdlog's two logger factories were, and the idiom is
                    // the ordinary way to write one.
                    const clang::FunctionDecl* callee = call->getDirectCallee();

                    if ((callee != nullptr) && callee->getReturnType()->isRValueReferenceType())
                    {
                        moved = call->getArg(0U);
                    }
                }
            }
            else if (const auto* cast = llvm::dyn_cast<clang::CXXStaticCastExpr>(expr))
            {
                // The type *as written* is what says this is a cast to an rvalue
                // reference. An expression's own type is never a reference type in
                // Clang — the reference-ness lives in the value kind — so asking
                // getType() answers no for every such cast, and the standard's second
                // non-compliant example went unreported.
                if (cast->getTypeAsWritten()->isRValueReferenceType())
                {
                    moved = cast->getSubExpr();
                }
            }

            if (moved == nullptr)
            {
                return nullptr;
            }

            const auto* named =
                llvm::dyn_cast<clang::DeclRefExpr>(moved->IgnoreParenImpCasts());
            if (named == nullptr)
            {
                return nullptr;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(named->getDecl());

            // A moved-from std::unique_ptr is in a well-defined state — it compares equal
            // to nullptr — so the rule excepts it by name. Nothing else in the library
            // makes that promise.
            return ((variable == nullptr) || is_unique_pointer(variable->getType())) ? nullptr
                                                                                     : variable;
        }

        bool RuleVisitor::is_unique_pointer(clang::QualType type)
        {
            const clang::CXXRecordDecl* record = type.getCanonicalType()->getAsCXXRecordDecl();

            return (record != nullptr) && (record->getName() == "unique_ptr") &&
                   record->isInStdNamespace();
        }

        // R475 · MISRA C++:2023 Rule 28.6.3 — an object must not be used while it may
        // have been moved from. What a moved-from object holds is, for most types, only
        // "valid but unspecified": the move was entitled to take its contents, and
        // nothing says what is left. Reading it is not undefined behaviour, which is
        // exactly why it survives testing — the value is simply not the one the author
        // believed was there.
        //
        // The rule is Decidable, and two sentences of the amplification are what make it
        // so. A moved-from object must not be used **on any path, regardless of the
        // path's feasibility** — so no reasoning about which branch runs is required.
        // And **aliases are considered to refer to different objects** — so no pointer
        // analysis is required either.
        //
        // **What is implemented is the paths of one function body, followed as its
        // statements are written** (since 2026-10-17; one compound statement at a time
        // until then). Each point of the body knows which objects may have been moved
        // from on some path into it: an if and its else, the clauses of a switch and the
        // way round a loop each carry what their own paths moved, and where two paths
        // meet the result keeps everything either of them moved. A return, a throw, a
        // break, a continue, a goto and a call to a noreturn function each end the path
        // they are on. Until then a block was read as one straight line, which
        // took a move in one branch and a read in the other for one expression, three
        // moves in an if, an else if and an else for three moves of one object, and a
        // read after a branch that moved and then returned for a read after the move --
        // spdlog's one finding was the second shape -- and it did not see an object
        // moved on one pass of a loop and moved or read again on the next.
        //
        // A loop is followed round until what reaches its head stops growing: what comes
        // back from the end of its body and from each continue joins what entered it,
        // without the objects the loop declares afresh on every pass -- its body's own, a
        // condition variable, a range-for's element. A loop whose condition is the
        // constant false does not go round, which keeps the 'do { ... } while ( false )'
        // of a macro a block run once. Nothing is reported until the head is settled;
        // then the loop is walked once more and reports. A goto is not followed to its
        // label, so a path that arrives only that way is lost, and so are the moves and
        // the reads made inside a lambda, whose body runs when it is called and is walked
        // as a body of its own. Where the lambda is written, a capture by copy and an
        // init-capture's initializer use the object, and a capture by reference does not;
        // an assignment in the body to an object captured by reference is taken as
        // giving it a value, the call being free to come first (VarUseFinder's
        // lambda_as_written; until 2026-10-17 the capture and the body were read as
        // happening where the lambda is written). Each of those losses can only hide a
        // finding, never make one.
        //
        // Three exemptions, all the standard's own: assigning to the object gives it a
        // value again, destroying it is what has to happen anyway, and std::unique_ptr
        // is excepted by name because a moved-from one equals nullptr. An operand that is
        // never evaluated -- of sizeof, noexcept, decltype, a typeid that does not look at
        // a polymorphic object -- neither reads nor moves.
        void RuleVisitor::check_moved_from_paths(const clang::Stmt* body)
        {
            if (!analysing_cpp() || (body == nullptr))
            {
                return;
            }

            MoveState state;
            MoveJumps jumps;

            walk_moves(body, state, jumps, true);
        }

        void RuleVisitor::merge_moves(MoveState& into, const MoveState& from)
        {
            if (!from.reachable)
            {
                return;
            }

            if (!into.reachable)
            {
                into = from;

                return;
            }

            std::unordered_map<const clang::VarDecl*, bool>::iterator found;

            for (const std::pair<const clang::VarDecl* const, bool>& entry : from.moved)
            {
                found = into.moved.find(entry.first);
                if (found == into.moved.end())
                {
                    into.moved.emplace(entry.first, entry.second);
                }
                else
                {
                    // A move on a straight path into here outweighs one only a loop
                    // brings round: that is the message the reader is given.
                    found->second = found->second && entry.second;
                }
            }
        }

        // Whether a statement written on its own ends the path it is on: a throw, or a
        // call to a function whose declaration says it does not return.
        bool RuleVisitor::ends_the_path(const clang::Stmt* statement)
        {
            const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
            if (expression == nullptr)
            {
                return false;
            }

            const clang::Expr* written = expression->IgnoreImplicit()->IgnoreParens();
            if (llvm::isa<clang::CXXThrowExpr>(written))
            {
                return true;
            }

            const auto* call = llvm::dyn_cast<clang::CallExpr>(written);
            if (call == nullptr)
            {
                return false;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();

            return (callee != nullptr) && callee->isNoReturn();
        }

        // One full expression, read in the order the rule needs: what it reads of an
        // object moved earlier, then what it assigns, then what it moves -- with a move
        // and another use of the same object inside it, whose order nothing fixes.
        void RuleVisitor::walk_move_expression(const clang::Stmt* expression, MoveState& state,
                                               bool report)
        {
            if ((expression == nullptr) || !state.reachable)
            {
                return;
            }

            std::unordered_set<const clang::VarDecl*>                            targets;
            std::vector<std::pair<const clang::VarDecl*, clang::SourceLocation>> moved_here;
            const clang::DeclRefExpr* named   = nullptr;
            const clang::VarDecl*     subject = nullptr;
            VarUseFinder              finder;

            for (const std::pair<const clang::VarDecl* const, bool>& entry : state.moved)
            {
                targets.insert(entry.first);
            }

            if (!targets.empty())
            {
                finder.targets           = &targets;
                finder.skip_unevaluated  = true;
                finder.lambda_as_written = true;
                finder.TraverseStmt(const_cast<clang::Stmt*>(expression));
            }

            for (const clang::Expr* use : finder.uses)
            {
                named   = llvm::dyn_cast<clang::DeclRefExpr>(use);
                subject = (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl())
                                             : nullptr;
                if (!report || (subject == nullptr) || (state.moved.count(subject) == 0U))
                {
                    continue;
                }

                reporter.report("R475", use->getBeginLoc(),
                                state.moved[subject]
                                    ? moved_round_loop_message(subject->getName())
                                    : moved_from_message(subject->getName()));
            }

            // Assigning gives the object a value again, which is the rule's own exemption
            // and the reason it is taken before this expression's own moves.
            for (const clang::VarDecl* written : finder.assigned)
            {
                state.moved.erase(written);
            }

            collect_moved_objects(expression, moved_here, false);

            for (const std::pair<const clang::VarDecl*, clang::SourceLocation>& just_moved :
                 moved_here)
            {
                if (report)
                {
                    check_move_and_use_together(expression, just_moved.first);
                }

                state.moved[just_moved.first] = false;
            }
        }

        void RuleVisitor::walk_moves(const clang::Stmt* statement, MoveState& state,
                                     MoveJumps& jumps, bool report)
        {
            if (statement == nullptr)
            {
                return;
            }

            if (llvm::isa<clang::Expr>(statement) || llvm::isa<clang::DeclStmt>(statement))
            {
                walk_move_expression(statement, state, report);
                if (ends_the_path(statement))
                {
                    state.reachable = false;
                }

                return;
            }

            if (const auto* block = llvm::dyn_cast<clang::CompoundStmt>(statement))
            {
                for (const clang::Stmt* child : block->body())
                {
                    walk_moves(child, state, jumps, report);
                }

                return;
            }

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement))
            {
                walk_moves(branch->getInit(), state, jumps, report);
                walk_move_expression(branch->getConditionVariableDeclStmt(), state, report);
                walk_move_expression(branch->getCond(), state, report);

                // A discarded branch of if constexpr is not part of the program.
                bool taken = false;
                if (branch->isConstexpr() && (branch->getCond() != nullptr) &&
                    const_bool(branch->getCond(), taken, context))
                {
                    walk_moves(taken ? branch->getThen() : branch->getElse(), state, jumps,
                               report);

                    return;
                }

                MoveState other = state;

                walk_moves(branch->getThen(), state, jumps, report);
                walk_moves(branch->getElse(), other, jumps, report);
                merge_moves(state, other);

                return;
            }

            if (const auto* selection = llvm::dyn_cast<clang::SwitchStmt>(statement))
            {
                walk_moves(selection->getInit(), state, jumps, report);
                walk_move_expression(selection->getConditionVariableDeclStmt(), state, report);
                walk_move_expression(selection->getCond(), state, report);

                const MoveState entry = state;
                MoveState       leaving;
                bool            has_default = false;

                leaving.reachable = false;
                state.reachable   = false; // nothing before the first label runs

                jumps.breaks.push_back(&leaving);
                jumps.cases.push_back(&entry);
                walk_moves(selection->getBody(), state, jumps, report);
                jumps.cases.pop_back();
                jumps.breaks.pop_back();

                for (const clang::SwitchCase* label = selection->getSwitchCaseList();
                     label != nullptr; label        = label->getNextSwitchCase())
                {
                    has_default = has_default || llvm::isa<clang::DefaultStmt>(label);
                }

                merge_moves(leaving, state);
                if (!has_default)
                {
                    merge_moves(leaving, entry);
                }

                state = leaving;

                return;
            }

            if (const auto* label = llvm::dyn_cast<clang::SwitchCase>(statement))
            {
                if (!jumps.cases.empty())
                {
                    merge_moves(state, *jumps.cases.back());
                }

                walk_moves(label->getSubStmt(), state, jumps, report);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement))
            {
                walk_move_loop(loop->getConditionVariableDeclStmt(), loop->getCond(), nullptr,
                               loop->getBody(), nullptr, true, state, jumps, report);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(statement))
            {
                walk_move_loop(nullptr, loop->getCond(), nullptr, loop->getBody(), nullptr,
                               false, state, jumps, report);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(statement))
            {
                walk_moves(loop->getInit(), state, jumps, report);
                walk_move_loop(loop->getConditionVariableDeclStmt(), loop->getCond(), nullptr,
                               loop->getBody(), loop->getInc(), true, state, jumps, report);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(statement))
            {
                walk_moves(loop->getInit(), state, jumps, report);
                walk_move_expression(loop->getRangeStmt(), state, report);
                walk_move_loop(nullptr, loop->getCond(), loop->getLoopVarStmt(),
                               loop->getBody(), loop->getInc(), true, state, jumps, report);

                return;
            }

            if (const auto* leave = llvm::dyn_cast<clang::ReturnStmt>(statement))
            {
                walk_move_expression(leave->getRetValue(), state, report);
                state.reachable = false;

                return;
            }

            if (llvm::isa<clang::BreakStmt>(statement))
            {
                if (!jumps.breaks.empty())
                {
                    merge_moves(*jumps.breaks.back(), state);
                }
                state.reachable = false;

                return;
            }

            if (llvm::isa<clang::ContinueStmt>(statement))
            {
                if (!jumps.continues.empty())
                {
                    merge_moves(*jumps.continues.back(), state);
                }
                state.reachable = false;

                return;
            }

            if (llvm::isa<clang::GotoStmt>(statement) ||
                llvm::isa<clang::IndirectGotoStmt>(statement))
            {
                state.reachable = false;

                return;
            }

            if (const auto* attempt = llvm::dyn_cast<clang::CXXTryStmt>(statement))
            {
                // Any point of the try block may throw, so what a handler starts from is
                // taken as what entered the block together with what left it.
                MoveState handler_entry = state;
                MoveState handled;

                walk_moves(attempt->getTryBlock(), state, jumps, report);
                merge_moves(handler_entry, state);

                MoveState after = state;

                for (uint32_t index = 0U; index < attempt->getNumHandlers(); ++index)
                {
                    handled = handler_entry;
                    walk_moves(attempt->getHandler(index)->getHandlerBlock(), handled, jumps,
                               report);
                    merge_moves(after, handled);
                }

                state = after;

                return;
            }

            // A label, an attributed statement and anything else: its parts in the order
            // they are written.
            for (const clang::Stmt* child : statement->children())
            {
                walk_moves(child, state, jumps, report);
            }
        }

        namespace
        {
            // The objects a loop declares afresh on each pass round it: in its body, as a
            // condition variable, or as a range-for's element. A for statement's own
            // init-statement runs once and is not among them.
            class FreshEachPass : public clang::RecursiveASTVisitor<FreshEachPass>
            {
            public:
                std::unordered_set<const clang::VarDecl*> declared;

                bool VisitVarDecl(clang::VarDecl* variable)
                {
                    // A static local keeps its value from one pass to the next.
                    if (variable->hasLocalStorage())
                    {
                        declared.insert(variable);
                    }
                    return true;
                }
            };
        } // namespace

        // One loop, followed round until what reaches its head is settled, then walked
        // once more to report (see check_moved_from_paths).
        void RuleVisitor::walk_move_loop(const clang::Stmt* condition_variable,
                                         const clang::Expr* condition,
                                         const clang::Stmt* each_iteration,
                                         const clang::Stmt* body, const clang::Expr* increment,
                                         bool condition_first, MoveState& state,
                                         MoveJumps& jumps, bool report)
        {
            constexpr uint32_t kPassLimit = 16U;

            bool       constant = false;
            const bool known =
                (condition != nullptr) && const_bool(condition, constant, context);
            const bool exits_by_test = (condition != nullptr) && !(known && constant);
            const bool goes_round    = !(known && !constant);

            FreshEachPass fresh;
            fresh.TraverseStmt(const_cast<clang::Stmt*>(body));
            fresh.TraverseStmt(const_cast<clang::Stmt*>(condition_variable));
            fresh.TraverseStmt(const_cast<clang::Stmt*>(each_iteration));

            const MoveState entry = state;
            MoveState       head  = state;
            MoveState       next;
            MoveState       current;
            MoveState       leaving;
            MoveState       broken;
            MoveState       continued;

            // One pass round the loop from 'start': where it ends up at the bottom, ready
            // to go round, and what leaves it by the test or by a break.
            const auto pass = [&](const MoveState& start, bool emit)
            {
                current             = start;
                leaving             = MoveState();
                leaving.reachable   = false;
                broken              = MoveState();
                broken.reachable    = false;
                continued           = MoveState();
                continued.reachable = false;

                if (condition_first)
                {
                    walk_move_expression(condition_variable, current, emit);
                    walk_move_expression(condition, current, emit);
                    if (exits_by_test)
                    {
                        merge_moves(leaving, current);
                    }
                }

                walk_move_expression(each_iteration, current, emit);

                jumps.breaks.push_back(&broken);
                jumps.continues.push_back(&continued);
                walk_moves(body, current, jumps, emit);
                jumps.continues.pop_back();
                jumps.breaks.pop_back();

                merge_moves(current, continued);

                if (condition_first)
                {
                    walk_move_expression(increment, current, emit);
                }
                else
                {
                    walk_move_expression(condition, current, emit);
                    if (exits_by_test)
                    {
                        merge_moves(leaving, current);
                    }
                }

                merge_moves(leaving, broken);
            };

            // A loop that moves nothing brings nothing round: what enters it is already
            // what reaches its head, and only the reporting pass is walked. Without this
            // every level of nesting doubled the walks of the code inside it.
            std::vector<std::pair<const clang::VarDecl*, clang::SourceLocation>> moves_inside;
            const clang::Stmt* parts[] = { condition_variable, condition, each_iteration, body,
                                           increment };
            for (const clang::Stmt* part : parts)
            {
                if (part != nullptr)
                {
                    collect_moved_objects(part, moves_inside, false);
                }
            }

            for (uint32_t round = 0U; !moves_inside.empty() && (round < kPassLimit); ++round)
            {
                pass(head, false);

                // Round again: what comes back, less what the loop declares afresh and
                // marked as brought round by the loop, joins what entered it.
                next = entry;
                if (goes_round && current.reachable)
                {
                    for (const std::pair<const clang::VarDecl* const, bool>& brought :
                         current.moved)
                    {
                        if ((fresh.declared.count(brought.first) == 0U) &&
                            (next.moved.count(brought.first) == 0U))
                        {
                            next.moved.emplace(brought.first, true);
                        }
                    }
                }

                if ((next.reachable == head.reachable) && (next.moved == head.moved))
                {
                    break;
                }

                head = next;
            }

            pass(head, report);
            state = leaving;
        }

        // A move and a use of the same object inside one expression. The standard gives
        // this as non-compliant because the order in which a call evaluates its arguments
        // is unspecified: there is a permitted order in which the read happens after the
        // move, so the program may or may not do what it looks like it does.
        //
        // The move's own operand is one reference to the object; any second reference in
        // the same expression is the problem.
        void RuleVisitor::check_move_and_use_together(const clang::Stmt*    statement,
                                                      const clang::VarDecl* moved)
        {
            std::unordered_set<const clang::VarDecl*> subject;
            VarUseFinder                              finder;

            subject.insert(moved);
            finder.targets           = &subject;
            finder.skip_unevaluated  = true;
            finder.lambda_as_written = true;
            finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

            if (finder.uses.size() > 1U)
            {
                reporter.report(
                    "R475", finder.uses.back()->getBeginLoc(),
                    "'" + moved->getName().str() +
                        "' is moved from and also read in the same expression. Nothing "
                        "fixes the order in which the operands are evaluated, so there is "
                        "a permitted order in which this read happens after the move and "
                        "sees whatever the move left behind.");
            }
        }

        // Every move a statement makes. A lambda's body runs when the lambda is called,
        // not where it is written, so the walk over a function body does not count a move
        // inside one as made there; the reference-parameter half below asks about the
        // whole body, and does. An operand that is never evaluated -- of sizeof, alignof,
        // noexcept, a typeid that does not look at a polymorphic object, a generic
        // selection's controlling expression -- moves nothing, in either half (until
        // 2026-10-17 'noexcept( T( std::move( s)) )' counted as a move of 's').
        void RuleVisitor::collect_moved_objects(
            const clang::Stmt*                                                    statement,
            std::vector<std::pair<const clang::VarDecl*, clang::SourceLocation>>& out,
            bool into_lambdas) const
        {
            const clang::VarDecl* moved = nullptr;

            if (const auto* size = llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(statement))
            {
                if (size->isArgumentType() ||
                    !size->getArgumentExpr()->getType()->isVariableArrayType())
                {
                    return;
                }
            }

            if (const auto* identity = llvm::dyn_cast<clang::CXXTypeidExpr>(statement))
            {
                if (identity->isTypeOperand() || !identity->isPotentiallyEvaluated())
                {
                    return;
                }
            }

            if (llvm::isa<clang::CXXNoexceptExpr>(statement))
            {
                return;
            }

            if (const auto* selection = llvm::dyn_cast<clang::GenericSelectionExpr>(statement))
            {
                if (!selection->isResultDependent())
                {
                    if (selection->getResultExpr() != nullptr)
                    {
                        collect_moved_objects(selection->getResultExpr(), out, into_lambdas);
                    }

                    return;
                }
            }

            if (const auto* expr = llvm::dyn_cast<clang::Expr>(statement))
            {
                moved = moved_from_object(expr->IgnoreParenImpCasts());
                if (moved != nullptr)
                {
                    out.emplace_back(moved, expr->getBeginLoc());
                }
            }

            for (const clang::Stmt* child : statement->children())
            {
                if ((child != nullptr) &&
                    (into_lambdas || !llvm::isa<clang::LambdaExpr>(child)))
                {
                    collect_moved_objects(child, out, into_lambdas);
                }
            }
        }

        // The other half of the rule, and the reason it is answerable inside one
        // translation unit at all: an object passed as an *lvalue reference* parameter
        // must not be left in a potentially moved-from state when the function returns.
        // The caller still owns that object and has been given no reason to expect it to
        // have been emptied.
        void RuleVisitor::check_moved_reference_parameters(const clang::FunctionDecl* function)
        {
            if (!analysing_cpp() || !function->isThisDeclarationADefinition() ||
                (function->getBody() == nullptr))
            {
                return;
            }

            std::vector<std::pair<const clang::VarDecl*, clang::SourceLocation>> moved;
            std::map<const clang::VarDecl*, clang::SourceLocation>               sites;
            std::unordered_set<const clang::VarDecl*>                            parameters;
            VarUseFinder                                                         finder;

            collect_moved_objects(function->getBody(), moved, true);

            for (const std::pair<const clang::VarDecl*, clang::SourceLocation>& subject : moved)
            {
                const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(subject.first);
                if ((parameter == nullptr) || !parameter->getType()->isLValueReferenceType())
                {
                    continue;
                }

                parameters.insert(parameter);
                sites.emplace(parameter, subject.second);
            }

            if (parameters.empty())
            {
                return;
            }

            // A later assignment puts a value back, which is the same exemption the
            // block walk applies.
            finder.targets = &parameters;
            finder.TraverseStmt(const_cast<clang::Stmt*>(function->getBody()));

            for (const clang::VarDecl* written : finder.assigned)
            {
                parameters.erase(written);
            }

            for (const clang::VarDecl* left_moved : parameters)
            {
                reporter.report(
                    "R475", sites[left_moved],
                    "'" + left_moved->getName().str() +
                        "' is a reference to an object the caller owns, and this function "
                        "moves from it without putting a value back. The caller is left "
                        "holding an object whose contents were taken, with nothing at the "
                        "call site saying so.");
            }
        }

        std::string RuleVisitor::moved_from_message(llvm::StringRef name)
        {
            return "This reads '" + name.str() +
                   "' after it has been moved from. A moved-from object of most types is "
                   "valid but unspecified — the move was entitled to take its contents, "
                   "and nothing says what is left — so this is not the value the code "
                   "appears to read. Assign to the object first, or do not read it.";
        }

        std::string RuleVisitor::moved_round_loop_message(llvm::StringRef name)
        {
            return "This uses '" + name.str() +
                   "', which an earlier pass through this loop may have moved from, and "
                   "nothing on the way back round gives it a value again — so this pass "
                   "uses whatever that move left behind. Assign to it before the loop goes "
                   "round, or declare it inside the loop.";
        }

        // R429 · MISRA C++:2023 Rule 18.3.1 — there should be a last-ditch handler that
        // catches everything main does not otherwise handle.
        //
        // An exception that escapes main terminates the program in an
        // implementation-defined manner, and in particular it is implementation-defined
        // whether the stack is unwound first. So destructors may or may not run: files
        // may be left locked, hardware may be left in whatever state it was in, and
        // which of those happens depends on the toolchain rather than on the program.
        // A catch-all in main makes the way the program ends the program's own decision.
        //
        // Either spelling counts. A try block inside the body is the obvious one; a
        // function-try-block — 'int main() try { ... } catch ( ...) { }' — is the other,
        // and the standard shows both as compliant. Explicit handlers for particular
        // types may precede the catch-all; what matters is that a catch-all is there.
        //
        // **What is not implemented, and it is the larger half of the rule.** The
        // amplification also asks that the handlers, and any code in main outside the
        // try, do not themselves propagate an exception — and to keep that decidable it
        // says any call to a potentially-throwing function is *assumed* to propagate.
        // Taken literally that reports almost every call written in a handler, since
        // most functions are potentially throwing. Reporting it would swamp the finding
        // that matters, so the catch-all half is what is reported, a deliberate
        // narrowing.
        void RuleVisitor::check_main_catch_all(const clang::FunctionDecl* function)
        {
            if (!analysing_cpp() || !function->isMain() ||
                !function->isThisDeclarationADefinition())
            {
                return;
            }

            const clang::Stmt* body = function->getBody();
            if (body == nullptr)
            {
                return;
            }

            if (has_catch_all(llvm::dyn_cast<clang::CXXTryStmt>(body)))
            {
                return; // a function-try-block
            }

            if (const auto* block = llvm::dyn_cast<clang::CompoundStmt>(body))
            {
                for (const clang::Stmt* statement : block->body())
                {
                    if (has_catch_all(llvm::dyn_cast_or_null<clang::CXXTryStmt>(statement)))
                    {
                        return;
                    }
                }
            }

            reporter.report("R429", function->getLocation(),
                            "main has no handler that catches everything. An exception "
                            "that escapes it ends the program in an implementation-defined "
                            "way, and whether the stack is unwound first — so whether "
                            "destructors run at all — is decided by the toolchain rather "
                            "than by this program. Add a 'catch ( ... )' so the way it "
                            "ends is its own decision.");
        }

        // Whether a try statement has a handler that catches every type. A catch-all is
        // the handler with no exception declaration, which is how '...' is represented.
        bool RuleVisitor::has_catch_all(const clang::CXXTryStmt* statement)
        {
            if (statement == nullptr)
            {
                return false;
            }

            for (uint32_t index = 0U; index < statement->getNumHandlers(); ++index)
            {
                if (statement->getHandler(index)->getExceptionDecl() == nullptr)
                {
                    return true;
                }
            }

            return false;
        }
    } // namespace detail
} // namespace envy_ast
