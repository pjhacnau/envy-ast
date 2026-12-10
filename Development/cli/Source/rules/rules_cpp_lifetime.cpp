/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_lifetime.cpp
* Description: Three MISRA C++:2023 rules about objects that are only partly
*              there or no longer there at all, and a function that has promised
*              not to throw.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <cstdint>

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/RecordLayout.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Analysis/Analyses/LifetimeSafety/LifetimeAnnotations.h>
#include <clang/Analysis/Analyses/LifetimeSafety/LifetimeSafety.h>
#include <clang/Analysis/AnalysisDeclContext.h>
#include <clang/Analysis/CFG.h>
#include <clang/Analysis/CFGStmtMap.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/Support/Casting.h>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            std::string dynamic_type_message(const char* what, bool constructing)
            {
                return std::string("this ") + what + " while the object is still being " +
                       (constructing ? "constructed" : "destroyed") +
                       ". Until the constructor finishes, and once the destructor has "
                       "started, the object's dynamic type is the one being run rather "
                       "than the one it will become or has been — so the answer is not "
                       "the one the code appears to ask for, and a virtual call reaching "
                       "a pure virtual function is undefined outright.";
            }

            std::string escaping_exception_message()
            {
                return "this throws out of a function declared noexcept, and nothing "
                       "here catches it. There is no propagation to the caller: the "
                       "program is terminated through std::terminate, and whether the "
                       "stack is unwound first is the implementation's choice — so "
                       "destructors may or may not run and resources may or may not be "
                       "released. Catch it here, or take the noexcept off.";
            }

            /*
             *   Whether a throw reaches the end of the function it is written in.
             *
             *   A throw inside a try block whose handlers could take it does not escape,
             *   and the standard's own f4 is exactly that shape. Any handler counts,
             *   including a typed one that could not actually match: deciding whether a
             *   particular handler catches a particular exception type needs the
             *   inheritance graph and the exception's dynamic type, and getting it wrong
             *   would report a function that is careful. Silence is the safe direction
             *   for an Advisory rule.
             *
             *   A rethrow inside a handler is different and is reported: 'throw;' in a
             *   catch block leaves that try statement by definition, which is why the
             *   standard's f5 is non-compliant while f4 is not.
             */
            class EscapingThrowFinder : public clang::RecursiveASTVisitor<EscapingThrowFinder>
            {
            public:
                std::vector<const clang::CXXThrowExpr*> escaping;

            public:
                // A try statement's *body* is protected; its handlers are not, and a
                // throw written in a handler escapes unless something outside catches it.
                bool TraverseCXXTryStmt(clang::CXXTryStmt* statement)
                {
                    std::uint32_t handler = 0U;

                    for (handler = 0U; handler < statement->getNumHandlers(); ++handler)
                    {
                        static_cast<void>(TraverseStmt(statement->getHandler(handler)));
                    }

                    return true; // the try block itself is covered
                }

                // A lambda body runs when the closure is called, which may be anywhere
                // and at any time — it is not this function throwing.
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool VisitCXXThrowExpr(clang::CXXThrowExpr* thrown)
                {
                    escaping.push_back(thrown);

                    return true;
                }
            };

            // Whether a statement may leave the code around it: a return, a throw, a
            // goto, a break or a continue anywhere inside it, a lambda's body aside.
            class ExitFinder : public clang::RecursiveASTVisitor<ExitFinder>
            {
            public:
                bool found = false;

                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool VisitReturnStmt(clang::ReturnStmt*)
                {
                    found = true;
                    return true;
                }

                bool VisitCXXThrowExpr(clang::CXXThrowExpr*)
                {
                    found = true;
                    return true;
                }

                bool VisitGotoStmt(clang::GotoStmt*)
                {
                    found = true;
                    return true;
                }

                bool VisitBreakStmt(clang::BreakStmt*)
                {
                    found = true;
                    return true;
                }

                bool VisitContinueStmt(clang::ContinueStmt*)
                {
                    found = true;
                    return true;
                }
            };

            // How a use of the dynamic type is named in a finding.
            const char* dynamic_use_kind(const clang::Expr* use)
            {
                if (llvm::isa<clang::CXXTypeidExpr>(use))
                {
                    return "asks for the object's type";
                }

                if (llvm::isa<clang::CXXDynamicCastExpr>(use))
                {
                    return "casts the object down";
                }

                return "makes a virtual call";
            }

            /*
             *   Uses of the current object's dynamic type, written directly in the body
             *   being traversed.
             *
             *   The standard names three: a virtual call, typeid on a polymorphic object,
             *   and dynamic_cast. Each is reported only when it is applied to *this* —
             *   'typeid( B2 )' names a type and asks nothing about the object, and
             *   'B2::foo()' is qualified and so dispatches statically, both of which the
             *   standard's example marks compliant.
             */
            class DynamicTypeUseFinder : public clang::RecursiveASTVisitor<DynamicTypeUseFinder>
            {
            public:
                const clang::LangOptions*                    options = nullptr;
                std::vector<const clang::Expr*>              uses;
                std::vector<const clang::CXXMemberCallExpr*> helper_calls;

                // Inside a member a constructor calls: only what runs every time the
                // member does is read, so a use under a condition, in a loop body that
                // may not run, or after a statement that may leave is passed over. What a
                // report depends on has to be certain of the call that carries it.
                bool unconditional = false;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true; // called later, and not necessarily during construction
                }

                bool TraverseCompoundStmt(clang::CompoundStmt* block)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseCompoundStmt(block);
                    }

                    ExitFinder exits;

                    for (clang::Stmt* child : block->body())
                    {
                        static_cast<void>(TraverseStmt(child));

                        exits.found = false;
                        exits.TraverseStmt(child);
                        if (exits.found)
                        {
                            break; // what follows runs only on the paths that stayed
                        }
                    }

                    return true;
                }

                bool TraverseIfStmt(clang::IfStmt* statement)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<DynamicTypeUseFinder>::TraverseIfStmt(
                            statement);
                    }

                    static_cast<void>(TraverseStmt(statement->getInit()));
                    static_cast<void>(TraverseStmt(statement->getConditionVariableDeclStmt()));
                    return TraverseStmt(statement->getCond());
                }

                bool TraverseSwitchStmt(clang::SwitchStmt* statement)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseSwitchStmt(statement);
                    }

                    static_cast<void>(TraverseStmt(statement->getInit()));
                    static_cast<void>(TraverseStmt(statement->getConditionVariableDeclStmt()));
                    return TraverseStmt(statement->getCond());
                }

                bool TraverseWhileStmt(clang::WhileStmt* loop)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseWhileStmt(loop);
                    }

                    static_cast<void>(TraverseStmt(loop->getConditionVariableDeclStmt()));
                    return TraverseStmt(loop->getCond());
                }

                bool TraverseForStmt(clang::ForStmt* loop)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseForStmt(loop);
                    }

                    static_cast<void>(TraverseStmt(loop->getInit()));
                    static_cast<void>(TraverseStmt(loop->getConditionVariableDeclStmt()));
                    return TraverseStmt(loop->getCond());
                }

                bool TraverseCXXForRangeStmt(clang::CXXForRangeStmt* loop)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseCXXForRangeStmt(loop);
                    }

                    static_cast<void>(TraverseStmt(loop->getInit()));
                    return TraverseStmt(loop->getRangeInit());
                }

                bool TraverseCXXTryStmt(clang::CXXTryStmt* statement)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseCXXTryStmt(statement);
                    }

                    return TraverseStmt(statement->getTryBlock()); // a handler may not run
                }

                bool TraverseConditionalOperator(clang::ConditionalOperator* op)
                {
                    if (!unconditional)
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseConditionalOperator(op);
                    }

                    return TraverseStmt(op->getCond());
                }

                bool TraverseBinaryOperator(clang::BinaryOperator* op)
                {
                    if (!unconditional || !op->isLogicalOp())
                    {
                        return clang::RecursiveASTVisitor<
                            DynamicTypeUseFinder>::TraverseBinaryOperator(op);
                    }

                    return TraverseStmt(op->getLHS()); // the right operand may not run
                }

                bool VisitCXXMemberCallExpr(clang::CXXMemberCallExpr* call)
                {
                    const auto* member =
                        llvm::dyn_cast_or_null<clang::MemberExpr>(call->getCallee());
                    if ((member == nullptr) || (options == nullptr))
                    {
                        return true;
                    }

                    // Two conditions, and only one of them is what the API's name
                    // suggests. performsVirtualDispatch answers "is this call
                    // unqualified" and nothing else — it is 'LO.AppleKext ||
                    // !hasQualifier()' — so on its own it says yes to every ordinary
                    // member call, and a fixture calling a plain helper from a
                    // constructor was reported. The callee has to be virtual as well.
                    //
                    // The qualifier half still matters and is the standard's own
                    // compliant case: 'B2::foo()' names the function outright, so no
                    // dynamic type is consulted even though foo is virtual.
                    const clang::CXXMethodDecl* callee = call->getMethodDecl();

                    // A call on 'this' to a member that dispatches statically is followed
                    // into its body by the caller: it runs on the object under
                    // construction just as the constructor's own code does.
                    if ((callee != nullptr) && !callee->isVirtual() &&
                        addresses_this(call->getImplicitObjectArgument()))
                    {
                        helper_calls.push_back(call);
                    }

                    if ((callee == nullptr) || !callee->isVirtual() ||
                        !member->performsVirtualDispatch(*options))
                    {
                        return true;
                    }

                    if (addresses_this(call->getImplicitObjectArgument()))
                    {
                        uses.push_back(call);
                    }

                    return true;
                }

                bool VisitCXXTypeidExpr(clang::CXXTypeidExpr* query)
                {
                    // A type operand asks nothing about any object. An expression operand
                    // only consults the dynamic type when the class is polymorphic, which
                    // is what isPotentiallyEvaluated answers.
                    if (query->isTypeOperand() || !query->isPotentiallyEvaluated())
                    {
                        return true;
                    }

                    if (addresses_this(query->getExprOperand()))
                    {
                        uses.push_back(query);
                    }

                    return true;
                }

                bool VisitCXXDynamicCastExpr(clang::CXXDynamicCastExpr* cast)
                {
                    if (addresses_this(cast->getSubExpr()))
                    {
                        uses.push_back(cast);
                    }

                    return true;
                }

            private:
                // Whether an expression names the object under construction: 'this',
                // '*this', or either with the implicit conversions stripped off.
                static bool addresses_this(const clang::Expr* expr)
                {
                    const clang::Expr* written =
                        (expr != nullptr) ? expr->IgnoreParenImpCasts() : nullptr;
                    if (written == nullptr)
                    {
                        return false;
                    }

                    const auto* deref = llvm::dyn_cast<clang::UnaryOperator>(written);
                    if ((deref != nullptr) && (deref->getOpcode() == clang::UO_Deref))
                    {
                        written = deref->getSubExpr()->IgnoreParenImpCasts();
                    }

                    return llvm::isa<clang::CXXThisExpr>(written);
                }
            };
        } // namespace

        // R417 · MISRA C++:2023 Rule 15.1.1 — reports a use of an object's
        // dynamic type while its constructor or destructor is running.
        //
        // While a constructor is running the object is of the class being constructed and
        // not of whatever derives from it; while a destructor is running it has already
        // stopped being the derived thing. So a virtual call, a typeid or a dynamic_cast
        // answers about the class in hand rather than the class the code appears to mean
        // — and a virtual call reaching a *pure* virtual function is undefined outright.
        //
        // A member initializer counts as part of the constructor, which the amplification
        // says in as many words, so the initializer list is walked as well as the body,
        // and so are the default member initializers of the class
        // (check_dynamic_type_in_member_initializers).
        //
        // A call on 'this' to a member that dispatches statically -- of this class or a
        // base, written 'f()' or 'this->f()' -- is followed into the member's body where
        // the unit holds it, through further such calls to a depth of four, and reported
        // at the call the constructor or destructor makes: the standard's own example
        // marks 'bar()' for the 'foo()' and 'typeid( *this )' inside it. Only what the
        // member does every time it runs counts (DynamicTypeUseFinder::unconditional).
        // This was passed over until 2026-10-17. What remains of the indirect half, and
        // makes the rule Undecidable, is a pointer that aliases 'this' and a call into
        // another class's code.
        void RuleVisitor::check_dynamic_type_in_lifetime(const clang::FunctionDecl* function)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const bool constructing = llvm::isa<clang::CXXConstructorDecl>(function);
            const bool destroying   = llvm::isa<clang::CXXDestructorDecl>(function);

            if ((!constructing && !destroying) || !function->isThisDeclarationADefinition())
            {
                return;
            }

            const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function);
            if (constructor != nullptr)
            {
                for (const clang::CXXCtorInitializer* init : constructor->inits())
                {
                    // Only what the programmer wrote. Clang manufactures an initializer
                    // for every member a constructor does not mention, and reporting one
                    // of those would name a line nobody typed.
                    if (init->isWritten() && (init->getInit() != nullptr))
                    {
                        report_dynamic_type_uses(init->getInit(), true);
                    }
                }
            }

            report_dynamic_type_uses(function->getBody(), constructing);
        }

        // The uses of the dynamic type in one piece of a constructor or destructor, and
        // the calls it makes on 'this' to members that use it on every call.
        void RuleVisitor::report_dynamic_type_uses(const clang::Stmt* code, bool constructing)
        {
            constexpr uint32_t kHelperDepth = 4U;

            if (code == nullptr)
            {
                return;
            }

            DynamicTypeUseFinder finder;

            finder.options = &context.getLangOpts();
            static_cast<void>(finder.TraverseStmt(const_cast<clang::Stmt*>(code)));

            for (const clang::Expr* use : finder.uses)
            {
                reporter.report("R417", use->getExprLoc(),
                                dynamic_type_message(dynamic_use_kind(use), constructing));
            }

            std::set<const clang::FunctionDecl*>     visited;
            std::vector<const clang::CXXMethodDecl*> pending;
            std::vector<uint32_t>                    depths;
            const clang::FunctionDecl*               definition = nullptr;
            const clang::Expr*                       found      = nullptr;
            const clang::CXXMethodDecl*              helper     = nullptr;
            uint32_t                                 depth      = 0U;
            uint32_t                                 found_at   = 0U;
            DynamicTypeUseFinder                     inside;

            inside.options       = &context.getLangOpts();
            inside.unconditional = true;

            for (const clang::CXXMemberCallExpr* call : finder.helper_calls)
            {
                visited.clear();
                pending.clear();
                depths.clear();
                found = nullptr;
                pending.push_back(call->getMethodDecl());
                depths.push_back(1U);

                while (!pending.empty() && (found == nullptr))
                {
                    helper = pending.back();
                    depth  = depths.back();
                    pending.pop_back();
                    depths.pop_back();

                    definition = (helper == nullptr) ? nullptr : helper->getDefinition();
                    if ((definition == nullptr) || (definition->getBody() == nullptr) ||
                        !visited.insert(definition).second)
                    {
                        continue;
                    }

                    inside.uses.clear();
                    inside.helper_calls.clear();
                    static_cast<void>(inside.TraverseStmt(definition->getBody()));

                    if (!inside.uses.empty())
                    {
                        found    = inside.uses.front();
                        found_at = depth;
                        continue;
                    }

                    if (depth >= kHelperDepth)
                    {
                        continue;
                    }

                    for (const clang::CXXMemberCallExpr* deeper : inside.helper_calls)
                    {
                        pending.push_back(deeper->getMethodDecl());
                        depths.push_back(depth + 1U);
                    }
                }

                if (found != nullptr)
                {
                    reporter.report(
                        "R417", call->getExprLoc(),
                        dynamic_type_message(
                            ("calls '" + call->getMethodDecl()->getNameAsString() +
                             "', which " +
                             ((found_at == 1U) ? "" : "through a member it calls in turn ") +
                             dynamic_use_kind(found) + " every time it runs,")
                                .c_str(),
                            constructing));
                }
            }
        }

        // R417 over the default member initializers: the amplification counts the
        // initialization of a data member, a default member initializer included, as part
        // of the constructor. Each is asked where some constructor runs it: one the class
        // declares that does not initialize the member itself, a constructor template
        // whose own initializer list does not -- it stands for every constructor made
        // from it -- and the implicit default constructor of a class that declares no
        // constructor, unless the language deletes it. Two kinds run no default member
        // initializer and are not counted: a delegating constructor, which leaves the
        // member to the one it delegates to, and a defaulted copy or move constructor,
        // which copies or moves the member from its source. Until 2026-10-17 the second
        // was counted and a constructor template was not seen at all. Where a
        // constructor's definition is not in the unit, or is a template's body Clang has
        // not parsed, the question is open and nothing is said.
        void RuleVisitor::check_dynamic_type_in_member_initializers(
            const clang::CXXRecordDecl* record)
        {
            if (!analysing_cpp() || !record->isCompleteDefinition() || record->isLambda())
            {
                return;
            }

            std::vector<const clang::CXXConstructorDecl*> declared;
            const clang::CXXConstructorDecl*              constructor = nullptr;
            const clang::FunctionTemplateDecl*            pattern     = nullptr;

            for (const clang::Decl* member : record->decls())
            {
                constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(member);
                pattern     = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                if ((constructor == nullptr) && (pattern != nullptr))
                {
                    constructor =
                        llvm::dyn_cast<clang::CXXConstructorDecl>(pattern->getTemplatedDecl());
                }

                if ((constructor != nullptr) && !constructor->isImplicit() &&
                    !constructor->isDeleted())
                {
                    declared.push_back(constructor);
                }
            }

            // The implicit default constructor runs every default member initializer.
            const bool implicit_default = !record->hasUserDeclaredConstructor() &&
                                          !default_construction_deleted(record, 0U);

            bool                             runs       = false;
            bool                             named      = false;
            bool                             unknown    = false;
            const clang::FunctionDecl*       definition = nullptr;
            const clang::CXXConstructorDecl* defined    = nullptr;

            for (const clang::FieldDecl* field : record->fields())
            {
                if (!field->hasInClassInitializer() ||
                    (field->getInClassInitializer() == nullptr))
                {
                    continue;
                }

                runs    = implicit_default;
                unknown = false;
                for (const clang::CXXConstructorDecl* candidate : declared)
                {
                    // The initializer list is the definition's, which may be written
                    // outside the class or in another unit; one this unit cannot see
                    // leaves the question open, and nothing is said.
                    definition = candidate->getDefinition();
                    defined    = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(definition);
                    if ((defined == nullptr) || defined->isLateTemplateParsed())
                    {
                        unknown = true;
                        break;
                    }

                    if (defined->isDelegatingConstructor() ||
                        (defined->isDefaulted() && defined->isCopyOrMoveConstructor()))
                    {
                        continue;
                    }

                    named = false;
                    for (const clang::CXXCtorInitializer* init : defined->inits())
                    {
                        named = named || (init->isWritten() && (init->getMember() == field));
                    }

                    runs = runs || !named;
                }

                if (!unknown && runs)
                {
                    report_dynamic_type_uses(field->getInClassInitializer(), true);
                }
            }
        }

        // R433 · MISRA C++:2023 Rule 18.5.1 — reports an exception that can
        // leave a noexcept function.
        //
        // noexcept does not stop an exception being raised; it says what happens if one
        // tries to leave. The program is terminated through std::terminate, and whether
        // the stack is unwound first is the implementation's choice — so destructors may
        // or may not run, which is the difference between a clean shutdown and dangling
        // resources.
        //
        // The rule reaches functions that are *implicitly* noexcept too, which in
        // practice means every destructor, and those are where the finding is usually
        // worth most.
        //
        // Undecidable because a called function may throw and this unit cannot always
        // tell. What is decided is the throw written in the function's own body and not
        // caught there — the standard's f5 — while a call that might throw is passed
        // over, which is its f3 and is the half that needs to see other functions.
        void RuleVisitor::check_escaping_exception(const clang::FunctionDecl* function)
        {
            if (!analysing_cpp() || !function->isThisDeclarationADefinition() ||
                (function->getBody() == nullptr))
            {
                return;
            }

            const auto* prototype = function->getType()->getAs<clang::FunctionProtoType>();
            if (prototype == nullptr)
            {
                return;
            }

            // isNothrow insists the specification has been worked out, which a defaulted
            // special member's has not — and dereferences null rather than saying so.
            const clang::ExceptionSpecificationType kind = prototype->getExceptionSpecType();
            if ((kind == clang::EST_Unevaluated) || (kind == clang::EST_Uninstantiated) ||
                !prototype->isNothrow())
            {
                return;
            }

            EscapingThrowFinder finder;

            // A function-try-block wraps the whole body, so a throw inside it is caught
            // exactly as one inside an ordinary try is. TraverseStmt on the body reaches
            // the CXXTryStmt and the finder handles it.
            static_cast<void>(
                finder.TraverseStmt(const_cast<clang::Stmt*>(function->getBody())));

            for (const clang::CXXThrowExpr* thrown : finder.escaping)
            {
                reporter.report("R433", thrown->getExprLoc(), escaping_exception_message());
            }
        }

        /*
         *   --- R341 · MISRA C++:2023 Rule 6.8.1 -----------------------------------------
         *
         *   An object must not be reached while it is outside its lifetime: once it has
         *   been deleted, freed or destroyed explicitly, once the scope or the
         *   full-expression that held it has ended, and before its lifetime has begun --
         *   which for a union is a member other than the one last made active.
         *
         *   Undecidable, and the undecidable half is plain: whether an object has ended
         *   when control reaches a use depends on the values a pointer holds and on the
         *   paths taken, through calls this unit cannot see. What is decided here is what
         *   one function settles on its own, in five shapes:
         *
         *     1. a block, read in order, that ends the object one of its variables names
         *        -- delete, delete[], free, std::destroy_at, an explicit destructor call
         *        -- and then reaches it through that same variable (check_lifetime_in_block);
         *     2. a union a block owns, written through one member and then read
         *        through another whose bytes hold no object of the type read
         *        (check_union_lifetime);
         *     3. a reference bound to what an assignment, or another member function
         *        that hands back its own object, returns from a temporary the
         *        declaration itself destroys, or bound to a temporary the compiler's
         *        own lifetime warnings say dies there (check_dangling_references);
         *     4. a return that hands the caller storage of the function's own frame or
         *        of a temporary, where it is not Rule 6.8.2's own syntax
         *        (check_returned_storage);
         *     5. a pointer or a view used after the scope of what it refers to has ended,
         *        or returned while it refers to an object of the frame -- the standard's
         *        own examples under Rules 6.8.2 and 6.8.3 -- from Clang's lifetime
         *        analysis, kept only where it is definite and the loan certainly taken
         *        (check_lifetime_flow).
         *
         *   What counts as reaching the object is an ACCESS: reading or writing it, or a
         *   subobject of it, calling one of its non-static member functions, copying or
         *   moving it, a typeid or a dynamic_cast of it, or deleting it again where its
         *   destructor does something. Taking its address, binding a reference to it,
         *   passing a pointer to it on, comparing or copying that pointer are not
         *   accesses, and a static member or an enumerator named through it reads
         *   nothing of it.
         *
         *   Every shape stands down on a variable whose address, or a non-const
         *   reference to which, is handed anywhere in the function, or which a lambda
         *   captures by reference: code this rule cannot see could then give it a new
         *   value (LifetimeUses). The census is an allow-list -- a use not recognised
         *   counts as such a hand-off -- so it can cost a finding and never make one.
         *   In a lambda's body a variable of the function around it counts as handed
         *   off too: the code that may change it is that function's, which this body's
         *   census does not see. And every shape reports only an access in code that
         *   can run -- reached from the function's entry in its control-flow graph.
         */

        // How one use of a local variable leaves it.
        enum class VariableUse : uint8_t
        {
            Read,        // its value read, a const member called on it, a copy made of it
            Assigned,    // given a whole new value where the use is written
            PartWritten, // a subobject written, or a member that is not const called on it
            Escapes      // a way to change it handed elsewhere, or a use not recognised
        };

        // What a variable the rule follows gives access to.
        enum class Tracked : uint8_t
        {
            Pointer,  // a raw pointer: the object it addresses
            View,     // a view or an iterator: the object it refers into
            Object,   // an object of class type itself
            Reference // a reference: the object it is bound to
        };

        // How an object a block's variable names was ended.
        enum class EndKind : uint8_t
        {
            Released,  // delete, delete[] or free: the storage is gone as well
            Destroyed, // an explicit destructor or std::destroy_at: the storage stays
            Dangling   // left referring to a temporary its own full-expression destroyed
        };

        struct LifetimeUses
        {
            // Every local and parameter of the function, with the most a use did to it.
            std::unordered_map<const clang::VarDecl*, VariableUse> worst;

            // And each use on its own, where it is written -- a capture by reference
            // has no reference of its own and is recorded with none.
            std::unordered_map<const clang::VarDecl*,
                               std::vector<std::pair<const clang::DeclRefExpr*, VariableUse>>>
                each;

            // Where the function's code can run: the blocks of its control-flow graph
            // reached from the entry, and where each statement lies in them. 'graph'
            // is false where no graph could be built, and then nothing is taken to run.
            bool                                       graph  = false;
            const clang::CFG*                          cfg    = nullptr;
            const clang::CFGStmtMap*                   places = nullptr;
            std::unordered_set<const clang::CFGBlock*> reached;

            // Whether the body throws in the operand of noexcept, which nothing evaluates
            // and the graph builds as a throw all the same (throws_in_noexcept_operand):
            // where it does, no way the graph says the function is left is trusted.
            bool noexcept_throw = false;

            bool escapes(const clang::VarDecl* variable) const
            {
                const auto found = worst.find(variable);

                return (found != worst.end()) && (found->second == VariableUse::Escapes);
            }

            // Whether a node lies in code that can run.
            bool runs(const clang::Stmt* node) const
            {
                if (!graph || (places == nullptr) || (node == nullptr))
                {
                    return false;
                }

                const clang::CFGBlock* block = places->getBlock(node);

                return (block != nullptr) && (reached.count(block) != 0U);
            }

            // Whether code this function cannot see may give the variable a new value: a
            // hand-off of it, or -- for a view, whose members are its value -- a member
            // that is not const called on it or a part of it written.
            bool may_be_repointed(const clang::VarDecl* variable, Tracked tracked) const
            {
                const auto found = worst.find(variable);
                if (found == worst.end())
                {
                    return false;
                }

                return (found->second == VariableUse::Escapes) ||
                       ((tracked == Tracked::View) &&
                        (found->second == VariableUse::PartWritten));
            }
        };

        namespace
        {
            constexpr uint32_t kLifetimeClimb = 48U;

            // The one node a use sits in. A braced list in C++ has two forms that share
            // their elements, so an element has two parents; the conversion the semantic
            // form wraps it in is the one that says what happens to it (walk_parent_of
            // makes the same choice). No parent at all, or two that are not a list's two
            // forms, answers nothing.
            bool sole_parent(clang::ASTContext& context, const clang::DynTypedNode& node,
                             clang::DynTypedNode& parent)
            {
                const clang::DynTypedNodeList parents = context.getParents(node);
                const clang::DynTypedNode*    chosen  = nullptr;
                const clang::Stmt*            each    = nullptr;

                if (parents.empty())
                {
                    return false;
                }

                if (parents.size() == 1U)
                {
                    parent = parents[0];
                    return true;
                }

                for (const clang::DynTypedNode& candidate : parents)
                {
                    each = candidate.get<clang::Stmt>();
                    if ((each != nullptr) && llvm::isa<clang::InitListExpr>(each))
                    {
                        continue;
                    }

                    if (chosen != nullptr)
                    {
                        return false;
                    }

                    chosen = &candidate;
                }

                parent = (chosen != nullptr) ? *chosen : parents[0];

                return true;
            }

            bool sole_parent(clang::ASTContext& context, const clang::Stmt* node,
                             clang::DynTypedNode& parent)
            {
                return sole_parent(context, clang::DynTypedNode::create(*node), parent);
            }

            // Whether a parameter of this type lets the callee change the argument bound
            // to it: a reference that is not to const, an rvalue reference included.
            VariableUse bound_to_parameter(clang::QualType parameter)
            {
                if (parameter.isNull())
                {
                    return VariableUse::Escapes;
                }

                if (!parameter->isReferenceType())
                {
                    return VariableUse::Read; // a copy -- a class is copied by its constructor
                }

                if (parameter->isLValueReferenceType() &&
                    parameter->getPointeeType().isConstQualified())
                {
                    return VariableUse::Read;
                }

                return VariableUse::Escapes;
            }

            // An argument of a call, as the parameter it binds to sees it. The implicit
            // object of a member operator is the object the operator is called on.
            VariableUse bound_by_call(const clang::CallExpr* call, const clang::Expr* argument,
                                      bool part)
            {
                uint32_t index = 0U;
                bool     seen  = false;

                for (index = 0U; index < call->getNumArgs(); ++index)
                {
                    if (call->getArg(index) == argument)
                    {
                        seen = true;
                        break;
                    }
                }

                if (!seen)
                {
                    return VariableUse::Escapes; // the callee itself
                }

                const clang::FunctionDecl* callee = call->getDirectCallee();
                const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
                const auto* op     = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);

                if ((op != nullptr) && (method != nullptr) &&
                    !method->isExplicitObjectMemberFunction() && !method->isStatic() &&
                    (index == 0U))
                {
                    if (op->getOperator() == clang::OO_Equal)
                    {
                        return part ? VariableUse::PartWritten : VariableUse::Assigned;
                    }

                    return method->isConst() ? VariableUse::Read : VariableUse::PartWritten;
                }

                if (callee == nullptr)
                {
                    return VariableUse::Escapes; // a call through a pointer: nothing known
                }

                const uint32_t leading = leading_object_arguments(call);
                if ((index < leading) || ((index - leading) >= callee->getNumParams()))
                {
                    return VariableUse::Escapes; // an ellipsis takes it with no type
                }

                return bound_to_parameter(callee->getParamDecl(index - leading)->getType());
            }

            VariableUse bound_by_constructor(const clang::CXXConstructExpr* construct,
                                             const clang::Expr*             argument)
            {
                const clang::CXXConstructorDecl* constructor = construct->getConstructor();
                uint32_t                         index       = 0U;

                if (constructor == nullptr)
                {
                    return VariableUse::Escapes;
                }

                for (index = 0U; index < construct->getNumArgs(); ++index)
                {
                    if (construct->getArg(index) == argument)
                    {
                        break;
                    }
                }

                if ((index >= construct->getNumArgs()) ||
                    (index >= constructor->getNumParams()))
                {
                    return VariableUse::Escapes;
                }

                return bound_to_parameter(constructor->getParamDecl(index)->getType());
            }

            // A reference a declaration binds to the variable. A range-for statement
            // binds its hidden range variable to what it iterates and then only calls
            // begin and end on it, which change nothing the variable holds.
            VariableUse bound_by_declaration(const clang::VarDecl* declaration)
            {
                const clang::QualType type = declaration->getType();

                if (type.isNull())
                {
                    return VariableUse::Escapes;
                }

                if (!type->isReferenceType())
                {
                    return VariableUse::Read;
                }

                if (declaration->isImplicit() && declaration->getDeclName().isIdentifier() &&
                    declaration->getName().starts_with("__range"))
                {
                    return VariableUse::Read;
                }

                if (type->isLValueReferenceType() && type->getPointeeType().isConstQualified())
                {
                    return VariableUse::Read;
                }

                return VariableUse::Escapes;
            }

            // Whether an expression -- '&a', or 'std::addressof ( a )' -- is what
            // std::destroy_at is handed: the end of the object, as 'a.~X ()' is, and no
            // hand-off of it to code the rule cannot follow.
            bool handed_to_destroy_at(clang::ASTContext& context, const clang::Expr* address)
            {
                const clang::Expr*             current = address;
                clang::DynTypedNode            node;
                const clang::Stmt*             parent = nullptr;
                const clang::ImplicitCastExpr* cast   = nullptr;
                const clang::CallExpr*         call   = nullptr;
                uint32_t                       depth  = 0U;

                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, node))
                    {
                        return false;
                    }

                    parent = node.get<clang::Stmt>();
                    if (llvm::isa_and_nonnull<clang::ParenExpr>(parent))
                    {
                        current = llvm::cast<clang::Expr>(parent);
                        continue;
                    }

                    cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
                    if ((cast != nullptr) && (cast->getCastKind() == clang::CK_NoOp))
                    {
                        current = cast;
                        continue;
                    }

                    call = llvm::dyn_cast_or_null<clang::CallExpr>(parent);

                    return (call != nullptr) && (call->getNumArgs() == 1U) &&
                           (call->getArg(0U) == current) &&
                           RuleVisitor::names_std_function(call, "destroy_at");
                }

                return false;
            }

            // How one reference to a local variable leaves it, read off what encloses it.
            // An allow-list: a node not named below counts as a hand-off, so a construct
            // nobody thought of costs the rule a finding rather than making a false one.
            VariableUse classify_variable_use(clang::ASTContext&        context,
                                              const clang::DeclRefExpr* reference)
            {
                const clang::Expr*  current = reference;
                clang::DynTypedNode node;
                const clang::Stmt*  parent = nullptr;
                bool                part   = false; // the use has gone into a subobject
                uint32_t            depth  = 0U;

                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, node))
                    {
                        return VariableUse::Escapes;
                    }

                    if (const auto* declaration = node.get<clang::VarDecl>())
                    {
                        return bound_by_declaration(declaration);
                    }

                    parent = node.get<clang::Stmt>();
                    if (parent == nullptr)
                    {
                        return VariableUse::Escapes;
                    }

                    if (llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = llvm::cast<clang::Expr>(parent);
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                    {
                        const clang::CastKind kind = cast->getCastKind();

                        if (kind == clang::CK_LValueToRValue)
                        {
                            return VariableUse::Read;
                        }

                        if ((kind == clang::CK_NoOp) || (kind == clang::CK_DerivedToBase) ||
                            (kind == clang::CK_UncheckedDerivedToBase))
                        {
                            current = cast;
                            continue;
                        }

                        // An array member whose element is reached: 'u.b[ 0 ]'.
                        clang::DynTypedNode above;
                        const auto* subscript = ((kind == clang::CK_ArrayToPointerDecay) &&
                                                 sole_parent(context, cast, above))
                                                    ? above.get<clang::ArraySubscriptExpr>()
                                                    : nullptr;
                        if ((subscript != nullptr) && (subscript->getBase() == cast))
                        {
                            part    = true;
                            current = subscript;
                            continue;
                        }

                        return VariableUse::Escapes;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(parent))
                    {
                        if (cast->isGLValue())
                        {
                            current = cast; // the same object under another name
                            continue;
                        }

                        return VariableUse::Read; // a value made from it
                    }

                    if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                    {
                        if (op->isIncrementDecrementOp())
                        {
                            return part ? VariableUse::PartWritten : VariableUse::Assigned;
                        }

                        // The object's own address handed to std::destroy_at ends it, as
                        // its destructor called by name does, and goes nowhere else.
                        if (!part && (op->getOpcode() == clang::UO_AddrOf) &&
                            handed_to_destroy_at(context, op))
                        {
                            return VariableUse::PartWritten;
                        }

                        return VariableUse::Escapes; // the address, above all
                    }

                    if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
                    {
                        if (op->getLHS() == current)
                        {
                            if (op->isAssignmentOp())
                            {
                                return part ? VariableUse::PartWritten : VariableUse::Assigned;
                            }

                            return (op->getOpcode() == clang::BO_Comma) ? VariableUse::Read
                                                                        : VariableUse::Escapes;
                        }

                        if (op->getOpcode() == clang::BO_Comma)
                        {
                            current = op;
                            continue;
                        }

                        return VariableUse::Escapes;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent))
                    {
                        if ((member->getBase() != current) || member->isArrow())
                        {
                            return VariableUse::Escapes;
                        }

                        const clang::ValueDecl* named = member->getMemberDecl();

                        if (llvm::isa<clang::FieldDecl>(named))
                        {
                            part    = true;
                            current = member;
                            continue;
                        }

                        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(named))
                        {
                            return (method->isStatic() || method->isConst())
                                       ? VariableUse::Read
                                       : VariableUse::PartWritten;
                        }

                        return VariableUse::Read; // a static member or an enumerator
                    }

                    if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                    {
                        if (!part && (call->getNumArgs() == 1U) &&
                            (call->getArg(0U) == current) &&
                            RuleVisitor::names_std_function(call, "addressof") &&
                            handed_to_destroy_at(context, call))
                        {
                            return VariableUse::PartWritten;
                        }

                        return bound_by_call(call, current, part);
                    }

                    if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(parent))
                    {
                        return bound_by_constructor(construct, current);
                    }

                    if (llvm::isa<clang::ReturnStmt>(parent) ||
                        llvm::isa<clang::CXXThrowExpr>(parent) ||
                        llvm::isa<clang::UnaryExprOrTypeTraitExpr>(parent) ||
                        llvm::isa<clang::CXXTypeidExpr>(parent) ||
                        llvm::isa<clang::CXXNoexceptExpr>(parent))
                    {
                        return VariableUse::Read;
                    }

                    return VariableUse::Escapes;
                }

                return VariableUse::Escapes;
            }

            // Every reference to a variable in one statement, as the code there runs: a
            // lambda contributes the captures it makes where it is written and never its
            // body, which runs when the lambda is called; an operand nothing evaluates
            // contributes nothing. A capture by reference is recorded apart, being a
            // hand-off of the variable. Nothing else is filtered, so callers choose.
            class LifetimeReferences : public clang::RecursiveASTVisitor<LifetimeReferences>
            {
            public:
                std::vector<const clang::DeclRefExpr*> references;
                std::vector<const clang::VarDecl*>     captured_by_reference;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
                {
                    clang::LambdaExpr::capture_init_iterator initializer =
                        lambda->capture_init_begin();

                    for (const clang::LambdaCapture& capture : lambda->captures())
                    {
                        if (initializer == lambda->capture_init_end())
                        {
                            break;
                        }

                        if (capture.capturesVariable() &&
                            (capture.getCaptureKind() == clang::LCK_ByRef) &&
                            !lambda->isInitCapture(&capture))
                        {
                            if (const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(
                                    capture.getCapturedVar()))
                            {
                                captured_by_reference.push_back(variable);
                            }
                        }
                        else if (*initializer != nullptr)
                        {
                            static_cast<void>(TraverseStmt(*initializer));
                        }

                        ++initializer;
                    }

                    return true;
                }

                // A local class's members are functions of their own, asked separately.
                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool TraverseCXXNoexceptExpr(clang::CXXNoexceptExpr*)
                {
                    return true;
                }

                bool TraverseDecltypeTypeLoc(clang::DecltypeTypeLoc, bool)
                {
                    return true;
                }

                bool TraverseCXXTypeidExpr(clang::CXXTypeidExpr* expr)
                {
                    if (!expr->isTypeOperand() && !expr->isPotentiallyEvaluated())
                    {
                        return true;
                    }

                    return clang::RecursiveASTVisitor<
                        LifetimeReferences>::TraverseCXXTypeidExpr(expr);
                }

                bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr)
                {
                    if (!expr->isArgumentType() &&
                        !expr->getArgumentExpr()->getType()->isVariableArrayType())
                    {
                        return true;
                    }

                    return clang::RecursiveASTVisitor<
                        LifetimeReferences>::TraverseUnaryExprOrTypeTraitExpr(expr);
                }

                bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                {
                    if (llvm::isa<clang::VarDecl>(reference->getDecl()))
                    {
                        references.push_back(reference);
                    }

                    return true;
                }
            };

            // Whether an expression designates the object or subobject it names in a way
            // that ACCESSES it, read off what encloses it: read, written, a non-static
            // member called on it, copied or moved from, a typeid that looks at it or a
            // dynamic_cast. A reference bound to it, its address, a pointer to it passed
            // on, and a static member named through it are not.
            bool object_access(clang::ASTContext& context, const clang::Expr* object)
            {
                const clang::Expr*  current = object;
                clang::DynTypedNode node;
                const clang::Stmt*  parent = nullptr;
                uint32_t            depth  = 0U;

                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, node))
                    {
                        return false;
                    }

                    parent = node.get<clang::Stmt>();
                    if (parent == nullptr)
                    {
                        return false; // a declaration binds a reference to it
                    }

                    if (llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = llvm::cast<clang::Expr>(parent);
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                    {
                        const clang::CastKind kind = cast->getCastKind();

                        if (kind == clang::CK_LValueToRValue)
                        {
                            return true;
                        }

                        if ((kind == clang::CK_NoOp) || (kind == clang::CK_DerivedToBase) ||
                            (kind == clang::CK_UncheckedDerivedToBase))
                        {
                            current = cast;
                            continue;
                        }

                        clang::DynTypedNode above;
                        const auto* subscript = ((kind == clang::CK_ArrayToPointerDecay) &&
                                                 sole_parent(context, cast, above))
                                                    ? above.get<clang::ArraySubscriptExpr>()
                                                    : nullptr;
                        if ((subscript != nullptr) && (subscript->getBase() == cast))
                        {
                            current = subscript;
                            continue;
                        }

                        return false;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(parent))
                    {
                        if (cast->isGLValue())
                        {
                            current = cast;
                            continue;
                        }

                        return false;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent))
                    {
                        if ((member->getBase() != current) || member->isArrow())
                        {
                            return false;
                        }

                        if (llvm::isa<clang::FieldDecl>(member->getMemberDecl()))
                        {
                            current = member;
                            continue;
                        }

                        const auto* method =
                            llvm::dyn_cast<clang::CXXMethodDecl>(member->getMemberDecl());

                        return (method != nullptr) && !method->isStatic();
                    }

                    if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
                    {
                        if ((op->getLHS() == current) && op->isAssignmentOp())
                        {
                            return true;
                        }

                        if ((op->getLHS() == current) && op->isPtrMemOp())
                        {
                            current = op;
                            continue;
                        }

                        if ((op->getOpcode() == clang::BO_Comma) && (op->getRHS() == current))
                        {
                            current = op;
                            continue;
                        }

                        return false;
                    }

                    if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                    {
                        return op->isIncrementDecrementOp();
                    }

                    if (const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(parent))
                    {
                        const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                            call->getDirectCallee());

                        return (method != nullptr) && !method->isStatic() &&
                               (call->getNumArgs() > 0U) && (call->getArg(0U) == current);
                    }

                    if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(parent))
                    {
                        const clang::CXXConstructorDecl* constructor =
                            construct->getConstructor();

                        return (constructor != nullptr) &&
                               constructor->isCopyOrMoveConstructor() &&
                               (construct->getNumArgs() > 0U) &&
                               (construct->getArg(0U) == current);
                    }

                    if (const auto* typeid_expr = llvm::dyn_cast<clang::CXXTypeidExpr>(parent))
                    {
                        return typeid_expr->isPotentiallyEvaluated();
                    }

                    return llvm::isa<clang::CXXDynamicCastExpr>(parent);
                }

                return false;
            }

            // Whether a reference to a variable the rule follows reaches the object the
            // variable gives access to. 'returned' is set where a raw pointer's value is
            // returned as it stands.
            bool reaches_object(clang::ASTContext& context, const clang::DeclRefExpr* reference,
                                Tracked tracked, bool& returned)
            {
                const clang::Expr*  current = reference;
                clang::DynTypedNode node;
                const clang::Stmt*  parent = nullptr;
                uint32_t            depth  = 0U;

                returned = false;

                if ((tracked == Tracked::Object) || (tracked == Tracked::Reference))
                {
                    return object_access(context, reference);
                }

                // The pointer's value, or the view itself, carried through what passes it on
                // unchanged.
                bool value_read = (tracked == Tracked::View);

                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, node))
                    {
                        return false;
                    }

                    parent = node.get<clang::Stmt>();
                    if (parent == nullptr)
                    {
                        return false;
                    }

                    if (llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = llvm::cast<clang::Expr>(parent);
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                    {
                        const clang::CastKind kind = cast->getCastKind();

                        if ((kind == clang::CK_LValueToRValue) && !value_read)
                        {
                            value_read = true;
                            current    = cast;
                            continue;
                        }

                        if ((kind == clang::CK_NoOp) || (kind == clang::CK_DerivedToBase) ||
                            (kind == clang::CK_UncheckedDerivedToBase))
                        {
                            current = cast;
                            continue;
                        }

                        return false;
                    }

                    if (!value_read)
                    {
                        return false; // the pointer variable itself, not its value
                    }

                    if (tracked == Tracked::View)
                    {
                        if (const auto* call =
                                llvm::dyn_cast<clang::CXXOperatorCallExpr>(parent))
                        {
                            const clang::OverloadedOperatorKind op = call->getOperator();

                            return (call->getNumArgs() > 0U) && (call->getArg(0U) == current) &&
                                   ((op == clang::OO_Star) || (op == clang::OO_Arrow) ||
                                    (op == clang::OO_Subscript));
                        }

                        const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent);
                        if ((member == nullptr) || (member->getBase() != current) ||
                            member->isArrow())
                        {
                            return false;
                        }

                        const auto* method =
                            llvm::dyn_cast<clang::CXXMethodDecl>(member->getMemberDecl());
                        if ((method == nullptr) || !method->getDeclName().isIdentifier())
                        {
                            return false;
                        }

                        const llvm::StringRef name = method->getName();

                        return (name == "at") || (name == "front") || (name == "back");
                    }

                    if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                    {
                        return (op->getOpcode() == clang::UO_Deref) &&
                               object_access(context, op);
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent))
                    {
                        if (!member->isArrow() || (member->getBase() != current))
                        {
                            return false;
                        }

                        if (llvm::isa<clang::FieldDecl>(member->getMemberDecl()))
                        {
                            return object_access(context, member);
                        }

                        const auto* method =
                            llvm::dyn_cast<clang::CXXMethodDecl>(member->getMemberDecl());

                        return (method != nullptr) && !method->isStatic();
                    }

                    if (const auto* subscript =
                            llvm::dyn_cast<clang::ArraySubscriptExpr>(parent))
                    {
                        return (subscript->getBase() == current) &&
                               object_access(context, subscript);
                    }

                    // Deleting it again runs its destructor on an object whose lifetime has
                    // ended -- an access where the destructor does something.
                    if (const auto* deletion = llvm::dyn_cast<clang::CXXDeleteExpr>(parent))
                    {
                        const clang::QualType       destroyed = deletion->getDestroyedType();
                        const clang::CXXRecordDecl* record =
                            destroyed.isNull() ? nullptr : destroyed->getAsCXXRecordDecl();

                        return (record != nullptr) && record->hasDefinition() &&
                               !record->hasTrivialDestructor();
                    }

                    if (llvm::isa<clang::ReturnStmt>(parent))
                    {
                        returned = true;
                        return false;
                    }

                    return llvm::isa<clang::CXXDynamicCastExpr>(parent);
                }

                return false;
            }

            // What a variable of this type gives access to, if it is one the rule follows.
            bool tracked_kind_of(const clang::VarDecl* variable, Tracked& tracked)
            {
                const clang::QualType type = variable->getType();

                if (type.isNull() || type->isDependentType())
                {
                    return false;
                }

                if (type->isReferenceType())
                {
                    tracked = Tracked::Reference;
                    return true;
                }

                if (type->isPointerType() && !type->isFunctionPointerType())
                {
                    tracked = Tracked::Pointer;
                    return true;
                }

                if (type->isRecordType() && clang::lifetimes::isGslPointerType(type))
                {
                    tracked = Tracked::View;
                    return true;
                }

                if (type->getAsCXXRecordDecl() != nullptr)
                {
                    tracked = Tracked::Object;
                    return true;
                }

                return false;
            }

            // Whether a function is the C library's, of this name: declared in a system
            // header, at file scope or in namespace std.
            bool is_library_function(const clang::SourceManager& sources,
                                     const clang::FunctionDecl* callee, llvm::StringRef name)
            {
                if ((callee == nullptr) || !callee->getDeclName().isIdentifier() ||
                    (callee->getName() != name))
                {
                    return false;
                }

                const clang::DeclContext* scope = callee->getDeclContext()->getRedeclContext();
                const auto*               space = llvm::dyn_cast<clang::NamespaceDecl>(scope);

                if (!scope->isTranslationUnit() &&
                    ((space == nullptr) || !space->isStdNamespace()))
                {
                    return false;
                }

                return sources.isInSystemHeader(
                    sources.getExpansionLoc(callee->getCanonicalDecl()->getLocation()));
            }

            // The local variable an expression names, as the end of an object is written
            // on it: 'p' in 'delete p', 'free ( p )', 'p->~X ()'.
            const clang::VarDecl* named_local(const clang::Expr* expr)
            {
                const auto* reference =
                    (expr != nullptr)
                        ? llvm::dyn_cast<clang::DeclRefExpr>(expr->IgnoreParenImpCasts())
                        : nullptr;
                const auto* variable =
                    (reference != nullptr)
                        ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                        : nullptr;

                if ((variable == nullptr) || !variable->hasLocalStorage() ||
                    (variable->getTLSKind() != clang::VarDecl::TLS_None) ||
                    variable->getType()->isReferenceType())
                {
                    return nullptr;
                }

                return variable;
            }

            // The local object variable whose own address an expression is: '&a' or
            // 'std::addressof ( a )' -- the whole object, never a part of it.
            const clang::VarDecl* object_at_address(const clang::Expr* expr)
            {
                const clang::Expr* address =
                    (expr != nullptr) ? expr->IgnoreParenImpCasts() : nullptr;

                if (const auto* op = llvm::dyn_cast_or_null<clang::UnaryOperator>(address))
                {
                    return (op->getOpcode() == clang::UO_AddrOf) ? named_local(op->getSubExpr())
                                                                 : nullptr;
                }

                const auto* call = llvm::dyn_cast_or_null<clang::CallExpr>(address);
                if ((call != nullptr) && (call->getNumArgs() == 1U) &&
                    RuleVisitor::names_std_function(call, "addressof"))
                {
                    return named_local(call->getArg(0U));
                }

                return nullptr;
            }

            // Whether a call may create an object in storage this function cannot follow: a
            // call into the project's own code, which may reach the storage through any
            // alias; a call through a pointer; the library functions that create objects
            // where they are told to -- construct_at, the allocator's construct, the
            // uninitialized algorithms, memcpy, memmove and realloc, start_lifetime_as -- a
            // library call that runs code the project supplies (since 2026-10-22); and a
            // placement new. A storage-keeping end is undone by any of them.
            class StorageCreators : public clang::RecursiveASTVisitor<StorageCreators>
            {
            public:
                const clang::SourceManager*     sources = nullptr;
                std::vector<const clang::Stmt*> creators;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool VisitCXXNewExpr(clang::CXXNewExpr* expr)
                {
                    if (expr->getNumPlacementArgs() > 0U)
                    {
                        creators.push_back(expr);
                    }

                    return true;
                }

                bool VisitCXXConstructExpr(clang::CXXConstructExpr* construct)
                {
                    const clang::CXXConstructorDecl* constructor = construct->getConstructor();

                    if ((constructor != nullptr) && !constructor->isTrivial() &&
                        !in_system_header(constructor))
                    {
                        creators.push_back(construct);
                    }

                    return true;
                }

                bool VisitCallExpr(clang::CallExpr* call)
                {
                    const clang::FunctionDecl* callee = call->getDirectCallee();

                    if ((callee == nullptr) || !in_system_header(callee) || creates(callee) ||
                        runs_callable(call, callee))
                    {
                        creators.push_back(call);
                    }

                    return true;
                }

            private:
                // Whether a library call runs code the project supplies, which may then do
                // anything a call into the project's code may: a call operator --
                // std::function's, a binder's, a reference_wrapper's -- or a function handed
                // something callable, as std::invoke, std::apply and the algorithms are.
                static bool runs_callable(const clang::CallExpr*     call,
                                          const clang::FunctionDecl* callee)
                {
                    if (callee->getOverloadedOperator() == clang::OO_Call)
                    {
                        return true;
                    }

                    for (const clang::Expr* argument : call->arguments())
                    {
                        if ((argument != nullptr) && is_callable(argument->getType()))
                        {
                            return true;
                        }
                    }

                    return false;
                }

                // A function, a pointer to one or to a member function, or an object of a
                // class with a call operator of its own or of a base -- a closure among them.
                static bool is_callable(clang::QualType type)
                {
                    if (type.isNull() || type->isDependentType())
                    {
                        return false;
                    }

                    type = type.getNonReferenceType();

                    return type->isFunctionType() || type->isFunctionPointerType() ||
                           type->isMemberFunctionPointerType() ||
                           has_call_operator(type->getAsCXXRecordDecl(), 0U);
                }

                static bool has_call_operator(const clang::CXXRecordDecl* record,
                                              uint32_t                    depth)
                {
                    const clang::FunctionDecl* function = nullptr;

                    if ((record == nullptr) || !record->hasDefinition() || (depth > 16U))
                    {
                        return false;
                    }

                    record = record->getDefinition();
                    if (record->isLambda())
                    {
                        return true;
                    }

                    for (const clang::Decl* member : record->decls())
                    {
                        function = member->getAsFunction();
                        if ((function != nullptr) &&
                            (function->getOverloadedOperator() == clang::OO_Call))
                        {
                            return true;
                        }
                    }

                    for (const clang::CXXBaseSpecifier& base : record->bases())
                    {
                        if (has_call_operator(base.getType()->getAsCXXRecordDecl(), depth + 1U))
                        {
                            return true;
                        }
                    }

                    return false;
                }

                bool in_system_header(const clang::Decl* declaration) const
                {
                    return sources->isInSystemHeader(sources->getExpansionLoc(
                        declaration->getCanonicalDecl()->getLocation()));
                }

                static bool creates(const clang::FunctionDecl* callee)
                {
                    if (!callee->getDeclName().isIdentifier())
                    {
                        return false;
                    }

                    const llvm::StringRef name = callee->getName();

                    return (name == "construct_at") || (name == "construct") ||
                           name.starts_with("uninitialized_") || (name == "memcpy") ||
                           (name == "memmove") || (name == "realloc") ||
                           name.starts_with("start_lifetime_as");
                }
            };

            // Whether a node lies inside another, climbing from it no further than a
            // limit node.
            bool lies_within(clang::ASTContext& context, const clang::Stmt* node,
                             const clang::Stmt* ancestor, const clang::Stmt* limit)
            {
                clang::DynTypedNode current = clang::DynTypedNode::create(*node);
                clang::DynTypedNode parent;
                uint32_t            depth = 0U;

                for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                {
                    if (current.get<clang::Stmt>() == ancestor)
                    {
                        return true;
                    }

                    if ((current.get<clang::Stmt>() == limit) ||
                        !sole_parent(context, current, parent))
                    {
                        return false;
                    }

                    current = parent;
                }

                return false;
            }

            // What strips a value of the nodes that pass it on unchanged, down to the
            // expression that produces it.
            const clang::Expr* produced_value(const clang::Expr* expr)
            {
                const clang::Expr* current = expr;
                uint32_t           depth   = 0U;

                for (depth = 0U; (current != nullptr) && (depth < kLifetimeClimb); ++depth)
                {
                    current = current->IgnoreParens();

                    if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(current))
                    {
                        current = cleanups->getSubExpr();
                        continue;
                    }

                    if (const auto* bind = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(current))
                    {
                        current = bind->getSubExpr();
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(current))
                    {
                        // A conversion a member function performs is a call: what it is
                        // called on is the input.
                        if ((cast->getCastKind() == clang::CK_UserDefinedConversion) ||
                            (cast->getCastKind() == clang::CK_ConstructorConversion))
                        {
                            current = cast->getSubExpr();
                            continue;
                        }

                        current = cast->getSubExpr();
                        continue;
                    }

                    break;
                }

                return current;
            }

            // The inputs a call's value can come from: its object, for a member, and its
            // arguments.
            void call_inputs(const clang::Expr* call, std::vector<const clang::Expr*>& inputs)
            {
                inputs.clear();

                if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
                {
                    if (member->getImplicitObjectArgument() != nullptr)
                    {
                        inputs.push_back(member->getImplicitObjectArgument());
                    }

                    for (const clang::Expr* argument : member->arguments())
                    {
                        inputs.push_back(argument);
                    }

                    return;
                }

                if (const auto* plain = llvm::dyn_cast<clang::CallExpr>(call))
                {
                    for (const clang::Expr* argument : plain->arguments())
                    {
                        inputs.push_back(argument);
                    }

                    return;
                }

                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(call))
                {
                    for (const clang::Expr* argument : construct->arguments())
                    {
                        inputs.push_back(argument);
                    }
                }
            }

            // Whether a conditional, a new-expression or a lambda appears anywhere in an
            // expression -- each a second source, or a binding that is not the variable's.
            class MixedSourceFinder : public clang::RecursiveASTVisitor<MixedSourceFinder>
            {
            public:
                bool found = false;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    found = true;
                    return false;
                }

                bool VisitConditionalOperator(clang::ConditionalOperator*)
                {
                    found = true;
                    return false;
                }

                bool VisitBinaryConditionalOperator(clang::BinaryConditionalOperator*)
                {
                    found = true;
                    return false;
                }

                bool VisitCXXNewExpr(clang::CXXNewExpr*)
                {
                    found = true;
                    return false;
                }
            };

            // Whether a location lies inside an expression's range, as the file is read.
            bool location_within(const clang::SourceManager& sources,
                                 clang::SourceLocation where, const clang::Stmt* node)
            {
                if (where.isInvalid() || (node == nullptr))
                {
                    return false;
                }

                const clang::SourceLocation place = sources.getExpansionLoc(where);
                const clang::SourceLocation begin =
                    sources.getExpansionRange(node->getBeginLoc()).getBegin();
                const clang::SourceLocation end =
                    sources.getExpansionRange(node->getEndLoc()).getEnd();

                if (begin.isInvalid() || end.isInvalid())
                {
                    return false;
                }

                return !sources.isBeforeInTranslationUnit(place, begin) &&
                       !sources.isBeforeInTranslationUnit(end, place);
            }

            // Whether one place comes before another, as the file is read.
            bool comes_before(const clang::SourceManager& sources, clang::SourceLocation first,
                              clang::SourceLocation second)
            {
                return sources.isBeforeInTranslationUnit(sources.getExpansionLoc(first),
                                                         sources.getExpansionLoc(second));
            }

            uint32_t line_of(const clang::SourceManager& sources, clang::SourceLocation where)
            {
                return sources.getExpansionLineNumber(where);
            }

            std::string name_of(const clang::VarDecl* variable)
            {
                return variable->getDeclName().isIdentifier() ? variable->getName().str()
                                                              : std::string("the variable");
            }

            // Every block of a function, as the code there runs: a lambda's body and a
            // local class's members are functions of their own, asked separately.
            class LifetimeBlocks : public clang::RecursiveASTVisitor<LifetimeBlocks>
            {
            public:
                std::vector<const clang::CompoundStmt*> blocks;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool VisitCompoundStmt(clang::CompoundStmt* block)
                {
                    blocks.push_back(block);
                    return true;
                }
            };

            // Every local reference a function declares with an initializer, every
            // return statement it holds, every goto, and every case or default label with
            // the switch it belongs to -- again outside its lambdas and local classes. A
            // goto whose target cannot be told, or a computed one, is 'indirect'.
            class LifetimeStatements : public clang::RecursiveASTVisitor<LifetimeStatements>
            {
            public:
                std::vector<const clang::VarDecl*>    references;
                std::vector<const clang::ReturnStmt*> returns;
                std::vector<const clang::GotoStmt*>   gotos;
                std::vector<std::pair<const clang::SwitchStmt*, const clang::SwitchCase*>>
                     cases;
                bool indirect = false;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool VisitVarDecl(clang::VarDecl* variable)
                {
                    if (variable->hasLocalStorage() &&
                        !llvm::isa<clang::ParmVarDecl>(variable) && !variable->isImplicit() &&
                        variable->getType()->isReferenceType() &&
                        (variable->getInit() != nullptr))
                    {
                        references.push_back(variable);
                    }

                    return true;
                }

                bool VisitReturnStmt(clang::ReturnStmt* statement)
                {
                    returns.push_back(statement);
                    return true;
                }

                bool VisitGotoStmt(clang::GotoStmt* statement)
                {
                    if ((statement->getLabel() == nullptr) ||
                        (statement->getLabel()->getStmt() == nullptr))
                    {
                        indirect = true;
                    }

                    gotos.push_back(statement);
                    return true;
                }

                bool VisitIndirectGotoStmt(clang::IndirectGotoStmt*)
                {
                    indirect = true;
                    return true;
                }

                bool VisitSwitchStmt(clang::SwitchStmt* statement)
                {
                    const clang::SwitchCase* label = statement->getSwitchCaseList();

                    for (; label != nullptr; label = label->getNextSwitchCase())
                    {
                        cases.emplace_back(statement, label);
                    }

                    return true;
                }
            };

            // Whether a member function hands back the object it was called on, as
            // shape 3 needs to know: the copy or the move assignment the compiler
            // declares or that is defaulted, or a member whose body in this unit returns
            // '*this' on every return.
            class ReturnedValues : public clang::RecursiveASTVisitor<ReturnedValues>
            {
            public:
                std::vector<const clang::Expr*> values;
                bool                            missing = false;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool VisitReturnStmt(clang::ReturnStmt* statement)
                {
                    if (statement->getRetValue() == nullptr)
                    {
                        missing = true;
                    }
                    else
                    {
                        values.push_back(statement->getRetValue());
                    }

                    return true;
                }
            };

            bool returns_own_object(const clang::CXXMethodDecl* method)
            {
                if ((method == nullptr) || method->isStatic() ||
                    method->isExplicitObjectMemberFunction())
                {
                    return false;
                }

                const clang::QualType returned = method->getReturnType();
                if (returned.isNull() || !returned->isReferenceType())
                {
                    return false;
                }

                const clang::CXXRecordDecl* record =
                    returned->getPointeeType()->getAsCXXRecordDecl();
                if ((record == nullptr) ||
                    (record->getCanonicalDecl() != method->getParent()->getCanonicalDecl()))
                {
                    return false;
                }

                if ((method->isCopyAssignmentOperator() ||
                     method->isMoveAssignmentOperator()) &&
                    (method->isImplicit() || method->isDefaulted()))
                {
                    return true;
                }

                const clang::FunctionDecl* definition = nullptr;
                if (!method->hasBody(definition) || (definition == nullptr) ||
                    (definition->getBody() == nullptr) ||
                    llvm::cast<clang::DeclContext>(definition)->isDependentContext())
                {
                    return false;
                }

                ReturnedValues returns;
                static_cast<void>(
                    returns.TraverseStmt(const_cast<clang::Stmt*>(definition->getBody())));

                if (returns.missing || returns.values.empty())
                {
                    return false;
                }

                for (const clang::Expr* value : returns.values)
                {
                    const auto* deref =
                        llvm::dyn_cast<clang::UnaryOperator>(value->IgnoreParenImpCasts());
                    if ((deref == nullptr) || (deref->getOpcode() != clang::UO_Deref) ||
                        !llvm::isa<clang::CXXThisExpr>(
                            deref->getSubExpr()->IgnoreParenImpCasts()))
                    {
                        return false;
                    }
                }

                return true;
            }

            // A member call's method, and the object it is called on, read through the
            // nodes that pass a glvalue on unchanged.
            bool member_call_on(const clang::Expr* value, const clang::CXXMethodDecl*& method,
                                const clang::Expr*& object)
            {
                const clang::Expr* current = value;
                uint32_t           depth   = 0U;

                method = nullptr;
                object = nullptr;

                for (depth = 0U; (current != nullptr) && (depth < kLifetimeClimb); ++depth)
                {
                    current = current->IgnoreParens();

                    if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(current))
                    {
                        current = cleanups->getSubExpr();
                        continue;
                    }

                    const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current);
                    if ((cast != nullptr) && (cast->getCastKind() == clang::CK_NoOp))
                    {
                        current = cast->getSubExpr();
                        continue;
                    }

                    break;
                }

                if (const auto* op =
                        llvm::dyn_cast_or_null<clang::CXXOperatorCallExpr>(current))
                {
                    method =
                        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(op->getDirectCallee());
                    object = (op->getNumArgs() > 0U) ? op->getArg(0U) : nullptr;
                }
                else if (const auto* call =
                             llvm::dyn_cast_or_null<clang::CXXMemberCallExpr>(current))
                {
                    method = call->getMethodDecl();
                    object = call->getImplicitObjectArgument();
                }

                return (method != nullptr) && (object != nullptr) && !method->isStatic() &&
                       !method->isExplicitObjectMemberFunction();
            }

            // Whether an object expression is a temporary its own full-expression
            // destroys -- not one a reference extends, which the materialization records.
            bool dying_temporary(const clang::Expr* object)
            {
                const clang::Expr* current = object;
                uint32_t           depth   = 0U;

                for (depth = 0U; (current != nullptr) && (depth < kLifetimeClimb); ++depth)
                {
                    current = current->IgnoreParens();

                    const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current);
                    if ((cast != nullptr) &&
                        ((cast->getCastKind() == clang::CK_NoOp) ||
                         (cast->getCastKind() == clang::CK_DerivedToBase) ||
                         (cast->getCastKind() == clang::CK_UncheckedDerivedToBase)))
                    {
                        current = cast->getSubExpr();
                        continue;
                    }

                    break;
                }

                const auto* temporary =
                    llvm::dyn_cast_or_null<clang::MaterializeTemporaryExpr>(current);

                return (temporary != nullptr) &&
                       (temporary->getStorageDuration() == clang::SD_FullExpression);
            }

            // What a statement ends, if it is itself the end of an object one of the
            // function's variables names: 'delete p', 'delete[] p', 'free ( p )',
            // 'std::destroy_at ( p )' on a class, 'p->~X ()' and 'a.~X ()'. Only a
            // statement that IS the end counts, so it is made on every path through it.
            bool lifetime_ending_of(const clang::SourceManager& sources,
                                    const clang::Stmt*          statement,
                                    const clang::VarDecl*& variable, EndKind& kind,
                                    Tracked& tracked)
            {
                const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
                if (expression == nullptr)
                {
                    return false;
                }

                const clang::Expr* top = expression->IgnoreParens();
                if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(top))
                {
                    top = cleanups->getSubExpr()->IgnoreParens();
                }

                if (const auto* deletion = llvm::dyn_cast<clang::CXXDeleteExpr>(top))
                {
                    variable = named_local(deletion->getArgument());
                    kind     = EndKind::Released;
                    tracked  = Tracked::Pointer;

                    return (variable != nullptr) && variable->getType()->isPointerType();
                }

                if (const auto* call = llvm::dyn_cast<clang::CXXMemberCallExpr>(top))
                {
                    const auto* member =
                        llvm::dyn_cast<clang::MemberExpr>(call->getCallee()->IgnoreParens());
                    if ((member == nullptr) ||
                        !llvm::isa_and_nonnull<clang::CXXDestructorDecl>(call->getMethodDecl()))
                    {
                        return false;
                    }

                    variable = named_local(member->getBase());
                    kind     = EndKind::Destroyed;
                    tracked  = member->isArrow() ? Tracked::Pointer : Tracked::Object;

                    if (variable == nullptr)
                    {
                        return false;
                    }

                    return member->isArrow()
                               ? variable->getType()->isPointerType()
                               : (variable->getType()->getAsCXXRecordDecl() != nullptr);
                }

                const auto* call = llvm::dyn_cast<clang::CallExpr>(top);
                if ((call == nullptr) || (call->getNumArgs() != 1U))
                {
                    return false;
                }

                // std::destroy_at handed an object variable's own address ends that object,
                // as 'a.~X ()' does.
                if (RuleVisitor::names_std_function(call, "destroy_at"))
                {
                    const clang::VarDecl* object = object_at_address(call->getArg(0U));
                    if ((object != nullptr) &&
                        (object->getType()->getAsCXXRecordDecl() != nullptr))
                    {
                        variable = object;
                        kind     = EndKind::Destroyed;
                        tracked  = Tracked::Object;

                        return true;
                    }
                }

                variable = named_local(call->getArg(0U));
                tracked  = Tracked::Pointer;
                if ((variable == nullptr) || !variable->getType()->isPointerType())
                {
                    return false;
                }

                // A pseudo-destructor of a scalar ends nothing before C++20, and the
                // standard library's destroy_at is that call: only a class is asked.
                if (RuleVisitor::names_std_function(call, "destroy_at"))
                {
                    kind = EndKind::Destroyed;

                    return variable->getType()->getPointeeType()->getAsCXXRecordDecl() !=
                           nullptr;
                }

                kind = EndKind::Released;

                return is_library_function(sources, call->getDirectCallee(), "free");
            }

            // Whether a creator in the statement may have run before a reference in it: it
            // does unless the reference is part of what the creator is called on, or
            // with, which is evaluated before the call is made.
            bool created_before(clang::ASTContext& context, const clang::DeclRefExpr* reference,
                                const std::vector<const clang::Stmt*>& creators,
                                const clang::Stmt*                     statement)
            {
                for (const clang::Stmt* creator : creators)
                {
                    if (!lies_within(context, reference, creator, statement))
                    {
                        return true;
                    }
                }

                return false;
            }

            // --- An object destroyed by name, and then by its scope ----------------------

            // How the scope of an object destroyed by name is left, destroying it again.
            enum class LeftBy : uint8_t
            {
                BlockEnd,   // the closing brace of its block
                Return,     // a return statement
                Jump,       // a break, a continue or a goto out of its scope
                Throw,      // a throw whose exception leaves its scope
                Propagated, // an exception no handler of a try statement catches
                CallEnd,    // the end of the call, for a parameter
                ScopeEnd    // the end of a scope of some other kind: a for, an if
            };

            struct DestroyedAgain
            {
                LeftBy                how   = LeftBy::ScopeEnd;
                clang::SourceLocation where = {};
            };

            // The way a scope is left, read off what the graph says ends the lifetime there.
            DestroyedAgain left_by(const clang::Stmt* trigger)
            {
                if (const auto* block = llvm::dyn_cast_or_null<clang::CompoundStmt>(trigger))
                {
                    return DestroyedAgain{ LeftBy::BlockEnd, block->getRBracLoc() };
                }

                if (llvm::isa_and_nonnull<clang::ReturnStmt>(trigger))
                {
                    return DestroyedAgain{ LeftBy::Return, trigger->getBeginLoc() };
                }

                if (llvm::isa_and_nonnull<clang::BreakStmt>(trigger) ||
                    llvm::isa_and_nonnull<clang::ContinueStmt>(trigger) ||
                    llvm::isa_and_nonnull<clang::GotoStmt>(trigger))
                {
                    return DestroyedAgain{ LeftBy::Jump, trigger->getBeginLoc() };
                }

                return DestroyedAgain{ LeftBy::ScopeEnd, (trigger != nullptr)
                                                             ? trigger->getEndLoc()
                                                             : clang::SourceLocation() };
            }

            // The throw a block of the graph ends in, if it does.
            const clang::CXXThrowExpr* thrown_in(const clang::CFGBlock& block)
            {
                const clang::CXXThrowExpr* thrown = nullptr;

                for (const clang::CFGElement& element : block)
                {
                    if (const auto each = element.getAs<clang::CFGStmt>())
                    {
                        if (const auto* expr =
                                llvm::dyn_cast<clang::CXXThrowExpr>(each->getStmt()))
                        {
                            thrown = expr;
                        }
                    }
                }

                return thrown;
            }

            // How far a handler can be shown to catch an exception: certainly, certainly
            // not, or by a conversion the test below does not model.
            enum class Catches : uint8_t
            {
                Yes,
                No,
                Unknown
            };

            // The type of the exception object a throw creates -- the operand converted
            // as [except.throw] converts it, which Clang's tree already holds -- or a null
            // type where it is not known: a rethrow, a dependent operand.
            clang::QualType exception_type_of(const clang::CXXThrowExpr* thrown)
            {
                const clang::Expr* operand = thrown->getSubExpr();
                clang::QualType    type;

                if ((operand == nullptr) || operand->isTypeDependent())
                {
                    return {};
                }

                type = operand->getType();
                if (type.isNull() || type->isDependentType())
                {
                    return {};
                }

                return type.getNonReferenceType().getCanonicalType().getUnqualifiedType();
            }

            // Whether an object of one class type is caught by a handler of another: the
            // same class, or one it derives from. Access and ambiguity, which also decide
            // it, are not asked -- a handler they would refuse is taken to catch.
            Catches derives_from(clang::QualType derived, clang::QualType base)
            {
                const clang::CXXRecordDecl* from = derived->getAsCXXRecordDecl();
                const clang::CXXRecordDecl* to   = base->getAsCXXRecordDecl();

                if ((from == nullptr) || (to == nullptr))
                {
                    return Catches::No; // a class and something that is not one
                }

                if (!from->hasDefinition() || !to->hasDefinition())
                {
                    return Catches::Unknown;
                }

                from = from->getDefinition();
                to   = to->getDefinition();

                return ((from == to) || from->isDerivedFrom(to)) ? Catches::Yes : Catches::No;
            }

            // Whether a handler matches an exception object of a type, as C++17
            // [except.handle]/3 matches one: catch ( ...) everything; otherwise the same
            // type, a base class, or for a handler of pointer type a pointer that converts
            // to it -- to void, to a base, adding qualifiers -- or a null pointer constant.
            // No arithmetic conversion takes place, so 'catch ( int64_t )' does not catch
            // 'throw 1'. A multi-level pointer, a pointer to member or to function is
            // Unknown.
            Catches handler_matches(const clang::CXXCatchStmt* handler,
                                    clang::QualType            exception)
            {
                clang::QualType caught;
                clang::QualType target;
                clang::QualType source;

                if (handler->getExceptionDecl() == nullptr)
                {
                    return Catches::Yes; // catch ( ...)
                }

                caught = handler->getCaughtType();
                if (exception.isNull() || caught.isNull() || caught->isDependentType())
                {
                    return Catches::Unknown;
                }

                caught = caught.getNonReferenceType().getCanonicalType().getUnqualifiedType();
                if (caught == exception)
                {
                    return Catches::Yes;
                }

                if (caught->isRecordType() || exception->isRecordType())
                {
                    return derives_from(exception, caught);
                }

                if (caught->isMemberPointerType() || exception->isMemberPointerType())
                {
                    return Catches::Unknown;
                }

                if (!caught->isPointerType())
                {
                    return Catches::No; // arithmetic, an enumeration, nullptr_t
                }

                if (exception->isNullPtrType())
                {
                    return Catches::Yes;
                }

                if (!exception->isPointerType())
                {
                    return Catches::No;
                }

                target = caught->getPointeeType().getCanonicalType();
                source = exception->getPointeeType().getCanonicalType();

                if (target->isFunctionType() || source->isFunctionType() ||
                    target->isPointerType() || source->isPointerType() ||
                    target->isMemberPointerType() || source->isMemberPointerType())
                {
                    return Catches::Unknown;
                }

                if (target->isVoidType() ||
                    (target.getUnqualifiedType() == source.getUnqualifiedType()))
                {
                    return Catches::Yes;
                }

                if (target->isRecordType() && source->isRecordType())
                {
                    return derives_from(source, target);
                }

                return Catches::No;
            }

            // The try statements a try block holds, a lambda's and a local class's apart.
            class TryStatements : public clang::RecursiveASTVisitor<TryStatements>
            {
            public:
                std::vector<const clang::CXXTryStmt*> tries;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool VisitCXXTryStmt(clang::CXXTryStmt* statement)
                {
                    tries.push_back(statement);
                    return true;
                }
            };

            // Whether the exception a throw in a try statement's try block creates
            // certainly passes every handler on its way out of it: the try statement's
            // own, and those of each try statement inside the try block whose try block
            // holds the throw. Answered no wherever a handler might catch it, and for a
            // throw whose exception's type is not known.
            bool passes_handlers(const clang::SourceManager& sources,
                                 const clang::CXXThrowExpr*  thrown,
                                 const clang::CXXTryStmt*    attempt)
            {
                TryStatements         nested;
                const clang::QualType exception = exception_type_of(thrown);
                uint32_t              index     = 0U;

                if (exception.isNull())
                {
                    return false;
                }

                static_cast<void>(nested.TraverseStmt(
                    const_cast<clang::CompoundStmt*>(attempt->getTryBlock())));
                nested.tries.push_back(attempt);

                for (const clang::CXXTryStmt* each : nested.tries)
                {
                    if ((each != attempt) &&
                        !location_within(sources, thrown->getBeginLoc(), each->getTryBlock()))
                    {
                        continue;
                    }

                    for (index = 0U; index < each->getNumHandlers(); ++index)
                    {
                        if (handler_matches(each->getHandler(index), exception) != Catches::No)
                        {
                            return false;
                        }
                    }
                }

                return true;
            }

            // R341-D6: whether an object whose destructor a statement calls by name is
            // destroyed again where its scope is left, along a path of the function's graph
            // from that statement on which nothing may create an object in its storage. The
            // graph ends every automatic object's lifetime as an element (AddLifetime) at
            // the closing brace, a return, a break, a continue and a goto; a throw it does not
            // follow out of a scope, so a throw's edge to the exit, or to a try statement
            // whose try block declares the object, is taken as the exception destroying it;
            // and the edge past a try statement's handlers only where a throw the search
            // reached in its try block passes them all (passes_handlers). Anything
            // StorageCreators names on the way -- a call into the project's code, a call
            // through a pointer, a placement new, a non-trivial constructor of the project's,
            // the library's object-creating functions and its calls that run the project's
            // code -- ends the path, as it undoes the end in the block scan; a call to a
            // function that does not return ends it too. 'found' is the earliest place, as
            // the file is read, where it happens. A body that throws in the operand of
            // noexcept is not searched (LifetimeUses::noexcept_throw).
            bool destroyed_again(const clang::SourceManager& sources, const LifetimeUses& uses,
                                 const clang::Stmt* statement, const clang::VarDecl* variable,
                                 DestroyedAgain& found)
            {
                using Pending = std::pair<const clang::CFGBlock*, size_t>;

                std::vector<Pending>                       pending;
                std::unordered_set<const clang::CFGBlock*> entered;
                std::vector<DestroyedAgain>                places;
                std::vector<const clang::CXXTryStmt*>      unmatched;
                StorageCreators                            creators;
                Pending                                    next{ nullptr, 0U };
                clang::CFGBlock::const_iterator            element;
                const clang::CFGBlock*                     start     = nullptr;
                const clang::CFGBlock*                     successor = nullptr;
                const clang::CXXThrowExpr*                 thrown    = nullptr;
                const clang::CXXTryStmt*                   attempt   = nullptr;
                size_t                                     index     = 0U;
                size_t                                     at        = 0U;
                bool                                       seen      = false;
                bool                                       stopped   = false;
                bool                                       certain   = false;

                if ((uses.cfg == nullptr) || (uses.places == nullptr) || (statement == nullptr))
                {
                    return false;
                }

                start = uses.places->getBlock(statement);
                if (start == nullptr)
                {
                    return false;
                }

                // The statement's own element, the last of those it is made of.
                for (element = start->begin(), at = 0U; element != start->end();
                     ++element, ++at)
                {
                    if (const auto each = element->getAs<clang::CFGStmt>())
                    {
                        if (each->getStmt() == statement)
                        {
                            index = at;
                            seen  = true;
                        }
                    }
                }

                if (!seen)
                {
                    return false;
                }

                creators.sources = &sources;
                pending.emplace_back(start, index + 1U);

                while (!pending.empty())
                {
                    next = pending.back();
                    pending.pop_back();

                    stopped = false;

                    for (element = std::next(next.first->begin(),
                                             static_cast<std::ptrdiff_t>(next.second));
                         !stopped && (element != next.first->end()); ++element)
                    {
                        if (const auto ends = element->getAs<clang::CFGLifetimeEnds>())
                        {
                            if (ends->getVarDecl() == variable)
                            {
                                places.push_back(left_by(ends->getTriggerStmt()));
                                stopped = true;
                            }
                            continue;
                        }

                        if (const auto allocator = element->getAs<clang::CFGNewAllocator>())
                        {
                            stopped =
                                (allocator->getAllocatorExpr() != nullptr) &&
                                (allocator->getAllocatorExpr()->getNumPlacementArgs() > 0U);
                            continue;
                        }

                        if (const auto each = element->getAs<clang::CFGStmt>())
                        {
                            creators.creators.clear();
                            static_cast<void>(creators.TraverseStmt(
                                const_cast<clang::Stmt*>(each->getStmt())));
                            stopped = !creators.creators.empty();
                        }
                    }

                    if (stopped || next.first->hasNoReturnElement())
                    {
                        continue;
                    }

                    thrown = thrown_in(*next.first);

                    for (const clang::CFGBlock::AdjacentBlock& adjacent : next.first->succs())
                    {
                        successor = adjacent.getReachableBlock();
                        if (successor == nullptr)
                        {
                            continue; // an edge a constant condition never takes
                        }

                        // The function left with the object's lifetime never ended in the
                        // graph: an exception unwinds it, destroying the object.
                        if (successor == &uses.cfg->getExit())
                        {
                            attempt = llvm::dyn_cast_or_null<clang::CXXTryStmt>(
                                next.first->getTerminatorStmt());

                            if (thrown != nullptr)
                            {
                                places.push_back(
                                    DestroyedAgain{ LeftBy::Throw, thrown->getBeginLoc() });
                            }
                            else if (attempt != nullptr)
                            {
                                unmatched.push_back(attempt); // settled below
                            }
                            else if (llvm::isa<clang::ParmVarDecl>(variable))
                            {
                                // A parameter's lifetime is not ended in the graph where
                                // the body runs off its end: the call ends it.
                                places.push_back(DestroyedAgain{ LeftBy::CallEnd, {} });
                            }
                            continue;
                        }

                        // A throw caught by a try statement whose try block declares the
                        // object leaves the object's scope on its way to the handler.
                        attempt = llvm::dyn_cast_or_null<clang::CXXTryStmt>(
                            successor->getTerminatorStmt());
                        if ((thrown != nullptr) && (attempt != nullptr) &&
                            location_within(sources, variable->getLocation(),
                                            attempt->getTryBlock()))
                        {
                            places.push_back(
                                DestroyedAgain{ LeftBy::Throw, thrown->getBeginLoc() });
                            continue;
                        }

                        if (entered.insert(successor).second)
                        {
                            pending.emplace_back(successor, 0U);
                        }
                    }
                }

                // The graph lets every exception past a try statement with no handler for
                // everything, whatever was thrown. That way out is one the program can take
                // only where a throw the search reached inside the try block throws an
                // exception no handler on its way out can be shown to catch; until
                // 2026-10-22 it was taken for any.
                entered.insert(start);
                for (const clang::CXXTryStmt* each : unmatched)
                {
                    for (const clang::CFGBlock* block : entered)
                    {
                        thrown = thrown_in(*block);
                        if ((thrown != nullptr) &&
                            location_within(sources, thrown->getBeginLoc(),
                                            each->getTryBlock()) &&
                            passes_handlers(sources, thrown, each))
                        {
                            places.push_back(
                                DestroyedAgain{ LeftBy::Propagated, each->getBeginLoc() });
                            break;
                        }
                    }
                }

                if (places.empty())
                {
                    return false;
                }

                // The earliest place, as the file is read, where the scope is certainly left;
                // an exception the graph lets past a try statement's handlers only where
                // there is no other.
                found = places.front();
                for (const DestroyedAgain& place : places)
                {
                    certain = place.how != LeftBy::Propagated;

                    if ((certain && (found.how == LeftBy::Propagated)) ||
                        ((certain == (found.how != LeftBy::Propagated)) &&
                         place.where.isValid() &&
                         (found.where.isInvalid() ||
                          comes_before(sources, place.where, found.where))))
                    {
                        found = place;
                    }
                }

                return true;
            }

            // --- The union half ---------------------------------------------------------

            // How a statement touches a union a block owns, through one reference to it.
            enum class UnionTouch : uint8_t
            {
                None,      // the union as a whole, read or copied
                Read,      // a member's value read
                Write,     // a member given a value by the built-in assignment
                ReadWrite, // a member read and written at once: '+=', '++'
                Other      // anything else, after which nothing is assumed
            };

            UnionTouch union_touch(clang::ASTContext&        context,
                                   const clang::DeclRefExpr* reference,
                                   const clang::FieldDecl*& member, const clang::Expr*& end)
            {
                const clang::Expr*  current = reference;
                clang::DynTypedNode node;
                const clang::Stmt*  parent = nullptr;
                uint32_t            depth  = 0U;

                member = nullptr;
                end    = nullptr;

                if (!sole_parent(context, current, node))
                {
                    return UnionTouch::Other;
                }

                const auto* access = node.get<clang::MemberExpr>();
                if ((access == nullptr) || access->isArrow() ||
                    (access->getBase() != current) ||
                    !llvm::isa<clang::FieldDecl>(access->getMemberDecl()))
                {
                    return (classify_variable_use(context, reference) == VariableUse::Read)
                               ? UnionTouch::None
                               : UnionTouch::Other;
                }

                member  = llvm::cast<clang::FieldDecl>(access->getMemberDecl());
                current = access;

                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, node))
                    {
                        return UnionTouch::Other;
                    }

                    parent = node.get<clang::Stmt>();
                    if (parent == nullptr)
                    {
                        return UnionTouch::Other;
                    }

                    if (llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = llvm::cast<clang::Expr>(parent);
                        continue;
                    }

                    if (const auto* inner = llvm::dyn_cast<clang::MemberExpr>(parent))
                    {
                        if ((inner->getBase() != current) || inner->isArrow() ||
                            !llvm::isa<clang::FieldDecl>(inner->getMemberDecl()))
                        {
                            return UnionTouch::Other;
                        }

                        current = inner;
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                    {
                        if (cast->getCastKind() == clang::CK_LValueToRValue)
                        {
                            end = current;
                            return UnionTouch::Read;
                        }

                        if (cast->getCastKind() == clang::CK_NoOp)
                        {
                            current = cast;
                            continue;
                        }

                        clang::DynTypedNode above;
                        const auto*         subscript =
                            ((cast->getCastKind() == clang::CK_ArrayToPointerDecay) &&
                             sole_parent(context, cast, above))
                                ? above.get<clang::ArraySubscriptExpr>()
                                : nullptr;
                        if ((subscript != nullptr) && (subscript->getBase() == cast))
                        {
                            current = subscript;
                            continue;
                        }

                        return UnionTouch::Other;
                    }

                    if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
                    {
                        if ((op->getLHS() == current) && (op->getOpcode() == clang::BO_Assign))
                        {
                            end = current;
                            return UnionTouch::Write;
                        }

                        if ((op->getLHS() == current) && op->isCompoundAssignmentOp())
                        {
                            end = current;
                            return UnionTouch::ReadWrite;
                        }

                        return UnionTouch::Other;
                    }

                    if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                    {
                        if (op->isIncrementDecrementOp())
                        {
                            end = current;
                            return UnionTouch::ReadWrite;
                        }
                    }

                    return UnionTouch::Other;
                }

                return UnionTouch::Other;
            }

            // Where in the union a member chain reads, in bytes from its start. Fails on a
            // bit-field, on an element whose index is not a constant and on a virtual
            // base; a member of a base class is read where that base lies in the class.
            bool union_read_offset(clang::ASTContext& context, const clang::Expr* end,
                                   int64_t& offset)
            {
                const clang::Expr*          current = end;
                uint32_t                    depth   = 0U;
                const int64_t               bits = static_cast<int64_t>(context.getCharWidth());
                const clang::CXXRecordDecl* derived = nullptr;
                const clang::CXXRecordDecl* base    = nullptr;

                offset = 0;

                for (depth = 0U; (current != nullptr) && (depth < kLifetimeClimb); ++depth)
                {
                    current = current->IgnoreParens();

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current))
                    {
                        if ((cast->getCastKind() == clang::CK_DerivedToBase) ||
                            (cast->getCastKind() == clang::CK_UncheckedDerivedToBase))
                        {
                            derived = cast->getSubExpr()->getType()->getAsCXXRecordDecl();

                            for (const clang::CXXBaseSpecifier* step : cast->path())
                            {
                                base = step->getType()->getAsCXXRecordDecl();

                                if ((derived == nullptr) || (base == nullptr) ||
                                    step->isVirtual() || derived->isInvalidDecl() ||
                                    !derived->isCompleteDefinition() ||
                                    derived->isDependentType())
                                {
                                    return false;
                                }

                                offset += context.getASTRecordLayout(derived)
                                              .getBaseClassOffset(base)
                                              .getQuantity();
                                derived = base;
                            }
                        }

                        current = cast->getSubExpr();
                        continue;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        const auto* field =
                            llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                        if ((field == nullptr) || field->isBitField())
                        {
                            return false;
                        }

                        const clang::RecordDecl* record = field->getParent();
                        if (record->isUnion())
                        {
                            return true; // every member of the union begins at its start
                        }

                        if (record->isInvalidDecl() || !record->isCompleteDefinition() ||
                            record->isDependentType())
                        {
                            return false;
                        }

                        offset += static_cast<int64_t>(
                                      context.getASTRecordLayout(record).getFieldOffset(
                                          field->getFieldIndex())) /
                                  bits;
                        current = member->getBase();
                        continue;
                    }

                    if (const auto* element =
                            llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        const std::optional<llvm::APSInt> index =
                            const_value(element->getIdx(), context);
                        const int64_t size = type_size_bytes(element->getType(), context);

                        if (!index.has_value() || index->isNegative() || (size <= 0))
                        {
                            return false;
                        }

                        offset += index->getExtValue() * size;
                        current = element->getBase();
                        continue;
                    }

                    return false;
                }

                return false;
            }

            // The scalar objects a member of a union holds, each with its offset from the
            // start of the union. A nested union, a bit-field and anything too large to
            // list make the answer unknown.
            void union_member_leaves(clang::ASTContext& context, clang::QualType type,
                                     int64_t                                           base,
                                     std::vector<std::pair<int64_t, clang::QualType>>& leaves,
                                     bool&                                             unknown)
            {
                constexpr std::size_t kLeafLimit = 512U;

                if (unknown || type.isNull())
                {
                    unknown = true;
                    return;
                }

                const clang::QualType canonical = type.getCanonicalType().getUnqualifiedType();

                if (leaves.size() > kLeafLimit)
                {
                    unknown = true;
                    return;
                }

                if (const auto* array = context.getAsConstantArrayType(canonical))
                {
                    const int64_t size  = type_size_bytes(array->getElementType(), context);
                    const int64_t count = static_cast<int64_t>(array->getZExtSize());
                    int64_t       index = 0;

                    if ((size <= 0) || (count > static_cast<int64_t>(kLeafLimit)))
                    {
                        unknown = true;
                        return;
                    }

                    for (index = 0; index < count; ++index)
                    {
                        union_member_leaves(context, array->getElementType(),
                                            base + (index * size), leaves, unknown);
                    }

                    return;
                }

                if (canonical->isArrayType())
                {
                    unknown = true;
                    return;
                }

                if (const auto* record = canonical->getAsRecordDecl())
                {
                    if (record->isUnion() || record->isInvalidDecl() ||
                        !record->isCompleteDefinition() || record->isDependentType())
                    {
                        unknown = true;
                        return;
                    }

                    const clang::ASTRecordLayout& layout = context.getASTRecordLayout(record);
                    const int64_t bits = static_cast<int64_t>(context.getCharWidth());
                    const clang::CXXRecordDecl* inherited = nullptr;

                    // A base class's members lie where the base does; a virtual base, or a
                    // class with a pointer to its virtual functions, has a layout this
                    // does not read.
                    if (const auto* full = llvm::dyn_cast<clang::CXXRecordDecl>(record))
                    {
                        if (full->isDynamicClass() || (full->getNumVBases() != 0U))
                        {
                            unknown = true;
                            return;
                        }

                        for (const clang::CXXBaseSpecifier& step : full->bases())
                        {
                            inherited = step.getType()->getAsCXXRecordDecl();
                            if (inherited == nullptr)
                            {
                                unknown = true;
                                return;
                            }

                            union_member_leaves(
                                context, step.getType(),
                                base + layout.getBaseClassOffset(inherited).getQuantity(),
                                leaves, unknown);
                        }
                    }

                    for (const clang::FieldDecl* field : record->fields())
                    {
                        if (field->isBitField())
                        {
                            unknown = true;
                            return;
                        }

                        union_member_leaves(context, field->getType(),
                                            base + (static_cast<int64_t>(layout.getFieldOffset(
                                                        field->getFieldIndex())) /
                                                    bits),
                                            leaves, unknown);
                    }

                    return;
                }

                leaves.emplace_back(base, canonical);
            }

            bool is_character_access_type(clang::QualType type)
            {
                const auto* builtin = type->getAs<clang::BuiltinType>();

                if (type->isStdByteType())
                {
                    return true;
                }

                return (builtin != nullptr) &&
                       ((builtin->getKind() == clang::BuiltinType::Char_U) ||
                        (builtin->getKind() == clang::BuiltinType::Char_S) ||
                        (builtin->getKind() == clang::BuiltinType::UChar));
            }

            // Whether two integer types differ only in signedness.
            bool signedness_counterparts(clang::ASTContext& context, clang::QualType first,
                                         clang::QualType second)
            {
                const auto* one = first->getAs<clang::BuiltinType>();
                const auto* two = second->getAs<clang::BuiltinType>();

                if ((one == nullptr) || (two == nullptr) || !one->isInteger() ||
                    !two->isInteger() || first->isBooleanType() || second->isBooleanType())
                {
                    return false;
                }

                return context.getCorrespondingUnsignedType(first) ==
                       context.getCorrespondingUnsignedType(second);
            }

            // Whether two enumerations are laid out alike: the same underlying type, which
            // is what makes them layout-compatible and so a common initial sequence of two
            // structures that hold them at the same place.
            bool layout_compatible_enumerations(clang::ASTContext& context,
                                                clang::QualType first, clang::QualType second)
            {
                const auto* one = first->getAs<clang::EnumType>();
                const auto* two = second->getAs<clang::EnumType>();

                if ((one == nullptr) || (two == nullptr) || (one->getDecl() == nullptr) ||
                    (two->getDecl() == nullptr))
                {
                    return false;
                }

                // A fixed underlying type is known from any declaration; another one only
                // from the definition.
                const clang::EnumDecl* declared_one =
                    (one->getDecl()->getDefinition() != nullptr)
                        ? one->getDecl()->getDefinition()
                        : one->getDecl();
                const clang::EnumDecl* declared_two =
                    (two->getDecl()->getDefinition() != nullptr)
                        ? two->getDecl()->getDefinition()
                        : two->getDecl();

                const clang::QualType under_one = declared_one->getIntegerType();
                const clang::QualType under_two = declared_two->getIntegerType();

                return !under_one.isNull() && !under_two.isNull() &&
                       context.hasSameUnqualifiedType(under_one, under_two);
            }

            // Whether the bytes a read of an inactive member covers hold an object the
            // read may reach: one of the active member's scalar objects starting where the
            // read starts, of the type read or of its counterpart in signedness, or -- two
            // enumerations -- of an enumeration laid out as the one read. A read through a
            // character type, or one whose place or the active member's objects cannot be
            // told, is passed over. An enumeration read where an integer or a floating
            // object lives, or the other way round, is not: neither type may reach an
            // object of the other.
            bool union_read_reaches_object(clang::ASTContext&      context,
                                           const clang::FieldDecl* active,
                                           const clang::Expr*      end)
            {
                const clang::QualType read =
                    end->getType().getCanonicalType().getUnqualifiedType();
                int64_t offset  = 0;
                bool    unknown = false;

                std::vector<std::pair<int64_t, clang::QualType>> leaves;

                if (read.isNull() || is_character_access_type(read) ||
                    !union_read_offset(context, end, offset))
                {
                    return true;
                }

                union_member_leaves(context, active->getType(), 0, leaves, unknown);
                if (unknown)
                {
                    return true;
                }

                for (const auto& leaf : leaves)
                {
                    if (leaf.first != offset)
                    {
                        continue;
                    }

                    if ((leaf.second == read) ||
                        layout_compatible_enumerations(context, leaf.second, read) ||
                        signedness_counterparts(context, leaf.second, read))
                    {
                        return true;
                    }
                }

                return false;
            }

            // --- The flow half ----------------------------------------------------------

            // What Clang's lifetime analysis reported for one function, definite only.
            class LifetimeReports : public clang::lifetimes::LifetimeSafetyReporter
            {
            public:
                struct Report
                {
                    const clang::Expr*    issue = nullptr;
                    const clang::Expr*    use   = nullptr;
                    clang::SourceLocation expiry;
                    bool                  returned = false;
                };

                std::vector<Report> reports;

            public:
                void reportUseAfterFree(const clang::Expr* issue, const clang::Expr* use,
                                        clang::SourceLocation        freed,
                                        clang::lifetimes::Confidence confidence) override
                {
                    if ((confidence == clang::lifetimes::Confidence::Definite) &&
                        (issue != nullptr) && (use != nullptr))
                    {
                        reports.push_back(Report{ issue, use, freed, false });
                    }
                }

                void reportUseAfterReturn(const clang::Expr* issue, const clang::Expr* escape,
                                          clang::SourceLocation        expiry,
                                          clang::lifetimes::Confidence confidence) override
                {
                    if ((confidence == clang::lifetimes::Confidence::Definite) &&
                        (issue != nullptr) && (escape != nullptr))
                    {
                        reports.push_back(Report{ issue, escape, expiry, true });
                    }
                }
            };

            bool pointer_like(clang::QualType type)
            {
                if (type.isNull() || type->isDependentType())
                {
                    return false;
                }

                const clang::QualType object = type.getNonReferenceType();

                return (object->isPointerType() && !object->isFunctionPointerType()) ||
                       (object->isRecordType() && clang::lifetimes::isGslPointerType(object));
            }

            // Every way a pointer-like variable is given a value in a function, and every
            // pointer-like name it reaches that is not a plain local of its own -- a global,
            // a static, a reference standing for something else.
            class PointerWrites : public clang::RecursiveASTVisitor<PointerWrites>
            {
            public:
                const clang::FunctionDecl*      function = nullptr;
                std::vector<const clang::Stmt*> writes;
                std::vector<const clang::Expr*> foreign;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                {
                    const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());

                    if ((variable != nullptr) && pointer_like(variable->getType()) &&
                        (!variable->hasLocalStorage() ||
                         variable->getType()->isReferenceType() ||
                         (variable->getDeclContext() != function)))
                    {
                        foreign.push_back(reference);
                    }

                    return true;
                }

                // A pointer kept in a member or an element: the object holding it may be
                // reached by code the census does not follow, since it is no pointer.
                bool VisitMemberExpr(clang::MemberExpr* member)
                {
                    if (pointer_like(member->getType()))
                    {
                        foreign.push_back(member);
                    }

                    return true;
                }

                bool VisitArraySubscriptExpr(clang::ArraySubscriptExpr* element)
                {
                    if (pointer_like(element->getType()))
                    {
                        foreign.push_back(element);
                    }

                    return true;
                }

                bool VisitBinaryOperator(clang::BinaryOperator* op)
                {
                    if (op->isAssignmentOp() && writes_pointer(op->getLHS()))
                    {
                        writes.push_back(op);
                    }

                    return true;
                }

                bool VisitUnaryOperator(clang::UnaryOperator* op)
                {
                    if (op->isIncrementDecrementOp() && writes_pointer(op->getSubExpr()))
                    {
                        writes.push_back(op);
                    }

                    return true;
                }

                bool VisitCXXOperatorCallExpr(clang::CXXOperatorCallExpr* call)
                {
                    if ((call->getNumArgs() > 0U) && call->isAssignmentOp() &&
                        writes_pointer(call->getArg(0U)))
                    {
                        writes.push_back(call);
                    }

                    return true;
                }

                bool VisitVarDecl(clang::VarDecl* variable)
                {
                    if (variable->hasLocalStorage() && pointer_like(variable->getType()) &&
                        (variable->getInit() != nullptr))
                    {
                        writes.push_back(variable->getInit());
                    }

                    return true;
                }

            private:
                static bool writes_pointer(const clang::Expr* target)
                {
                    const auto* reference =
                        llvm::dyn_cast<clang::DeclRefExpr>(target->IgnoreParenImpCasts());
                    const auto* variable =
                        (reference != nullptr)
                            ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                            : nullptr;

                    return (variable != nullptr) && pointer_like(variable->getType());
                }
            };

            void blocks_reached(const clang::CFG&                           graph,
                                std::unordered_set<const clang::CFGBlock*>& reached)
            {
                std::vector<const clang::CFGBlock*> pending;
                const clang::CFGBlock*              block = nullptr;

                pending.push_back(&graph.getEntry());

                while (!pending.empty())
                {
                    block = pending.back();
                    pending.pop_back();

                    if ((block == nullptr) || !reached.insert(block).second)
                    {
                        continue;
                    }

                    for (const clang::CFGBlock::AdjacentBlock& next : block->succs())
                    {
                        if (next.isReachable())
                        {
                            pending.push_back(next.getReachableBlock());
                        }
                    }
                }
            }

            // The innermost statement enclosing both nodes, no further out than 'top'.
            const clang::Stmt* common_ancestor(clang::ASTContext& context,
                                               const clang::Stmt* first,
                                               const clang::Stmt* second,
                                               const clang::Stmt* top)
            {
                std::unordered_set<const void*> enclosing;
                clang::DynTypedNode             current = clang::DynTypedNode::create(*first);
                clang::DynTypedNode             parent;
                uint32_t                        depth = 0U;

                for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                {
                    enclosing.insert(current.getMemoizationData());

                    if ((current.get<clang::Stmt>() == top) ||
                        !sole_parent(context, current, parent))
                    {
                        break;
                    }

                    current = parent;
                }

                current = clang::DynTypedNode::create(*second);

                for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                {
                    if ((current.get<clang::Stmt>() != nullptr) &&
                        (enclosing.count(current.getMemoizationData()) != 0U))
                    {
                        return current.get<clang::Stmt>();
                    }

                    if ((current.get<clang::Stmt>() == top) ||
                        !sole_parent(context, current, parent))
                    {
                        return nullptr;
                    }

                    current = parent;
                }

                return nullptr;
            }

            // Whether control reaches a node every time it reaches 'ancestor': nothing on
            // the way out of it is a branch, a loop, a case, a label, a handler, a try, a
            // lambda, an arm of '?:' or the right operand of '&&' or '||'.
            bool unconditional_within(clang::ASTContext& context, const clang::Stmt* node,
                                      const clang::Stmt* ancestor)
            {
                clang::DynTypedNode current = clang::DynTypedNode::create(*node);
                clang::DynTypedNode parent;
                const clang::Stmt*  above = nullptr;
                const clang::Stmt*  child = nullptr;
                uint32_t            depth = 0U;

                for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                {
                    child = current.get<clang::Stmt>();
                    if (child == ancestor)
                    {
                        return true;
                    }

                    if (!sole_parent(context, current, parent))
                    {
                        return false;
                    }

                    above = parent.get<clang::Stmt>();

                    if (const auto* branch = llvm::dyn_cast_or_null<clang::IfStmt>(above))
                    {
                        if ((child != nullptr) && (child != branch->getCond()) &&
                            (child != branch->getInit()) &&
                            (child != branch->getConditionVariableDeclStmt()))
                        {
                            return false;
                        }
                    }
                    else if (const auto* choice =
                                 llvm::dyn_cast_or_null<clang::SwitchStmt>(above))
                    {
                        if ((child != nullptr) && (child != choice->getCond()) &&
                            (child != choice->getInit()))
                        {
                            return false;
                        }
                    }
                    else if (const auto* select =
                                 llvm::dyn_cast_or_null<clang::AbstractConditionalOperator>(
                                     above))
                    {
                        if (child != select->getCond())
                        {
                            return false;
                        }
                    }
                    else if (const auto* logical =
                                 llvm::dyn_cast_or_null<clang::BinaryOperator>(above))
                    {
                        if (logical->isLogicalOp() && (child == logical->getRHS()))
                        {
                            return false;
                        }
                    }
                    else if ((above != nullptr) &&
                             (llvm::isa<clang::WhileStmt>(above) ||
                              llvm::isa<clang::DoStmt>(above) ||
                              llvm::isa<clang::ForStmt>(above) ||
                              llvm::isa<clang::CXXForRangeStmt>(above) ||
                              llvm::isa<clang::SwitchCase>(above) ||
                              llvm::isa<clang::LabelStmt>(above) ||
                              llvm::isa<clang::CXXTryStmt>(above) ||
                              llvm::isa<clang::CXXCatchStmt>(above) ||
                              llvm::isa<clang::LambdaExpr>(above) ||
                              llvm::isa<clang::CoroutineBodyStmt>(above) ||
                              llvm::isa<clang::CoroutineSuspendExpr>(above)))
                    {
                        return false;
                    }

                    current = parent;
                }

                return false;
            }

            // Whether a loan is taken from one source alone: no call on the way to the
            // statement takes two or more inputs that may each carry a loan -- a glvalue
            // bound by reference, a pointer or a view -- the left operand of an assignment
            // aside, and no conditional chooses between two.
            bool single_borrow(clang::ASTContext& context, const clang::Stmt* issue)
            {
                clang::DynTypedNode             current = clang::DynTypedNode::create(*issue);
                clang::DynTypedNode             parent;
                const clang::Stmt*              above = nullptr;
                std::vector<const clang::Expr*> inputs;
                uint32_t                        count = 0U;
                uint32_t                        depth = 0U;
                std::size_t                     index = 0U;

                for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, parent))
                    {
                        return true;
                    }

                    above = parent.get<clang::Stmt>();
                    if ((above == nullptr) || !llvm::isa<clang::Expr>(above))
                    {
                        return true; // the statement, or the declaration it initializes
                    }

                    if (llvm::isa<clang::AbstractConditionalOperator>(above))
                    {
                        return false;
                    }

                    if (llvm::isa<clang::CallExpr>(above) ||
                        llvm::isa<clang::CXXConstructExpr>(above))
                    {
                        call_inputs(llvm::cast<clang::Expr>(above), inputs);
                        count = 0U;

                        const auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(above);
                        const bool  assignment = (op != nullptr) && op->isAssignmentOp();

                        for (index = 0U; index < inputs.size(); ++index)
                        {
                            if (assignment && (index == 0U))
                            {
                                continue;
                            }

                            const clang::Expr* input = inputs[index];

                            if (input->isGLValue() || pointer_like(input->getType()))
                            {
                                ++count;
                            }
                        }

                        if (count >= 2U)
                        {
                            return false;
                        }
                    }

                    current = parent;
                }

                return true;
            }

            // The variable an expression names directly, through the nodes that pass a
            // value on unchanged.
            const clang::VarDecl* referenced_variable(const clang::Expr* expr)
            {
                const clang::Expr* value = produced_value(expr);
                uint32_t           depth = 0U;

                // A view returned by value is copied out of the variable that holds it.
                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    const auto* copy = llvm::dyn_cast_or_null<clang::CXXConstructExpr>(value);
                    if ((copy == nullptr) || (copy->getNumArgs() != 1U) ||
                        (copy->getConstructor() == nullptr) ||
                        !copy->getConstructor()->isCopyOrMoveConstructor())
                    {
                        break;
                    }

                    value = produced_value(copy->getArg(0U));
                }

                const auto* reference =
                    (value != nullptr) ? llvm::dyn_cast<clang::DeclRefExpr>(value) : nullptr;

                return (reference != nullptr)
                           ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                           : nullptr;
            }

            // How the lifetime analysis took a loan of a variable: its address, a reference
            // bound to it, or a call on it or with it -- a member such as data(), get() or
            // begin(), a conversion to a view, an argument bound by reference.
            enum class LoanTaken : uint8_t
            {
                Address,
                Reference,
                Call
            };

            // The variable a loan was taken from, read off the expression that issued it,
            // with how it was taken; null where the expression names no variable.
            const clang::VarDecl* loan_source(clang::ASTContext& context,
                                              const clang::Expr* issue, LoanTaken& taken)
            {
                const clang::Expr*  stripped  = issue->IgnoreParens();
                const auto*         reference = llvm::dyn_cast<clang::DeclRefExpr>(stripped);
                const clang::Expr*  current   = reference;
                clang::DynTypedNode node;
                const clang::Stmt*  parent = nullptr;
                uint32_t            depth  = 0U;

                taken = LoanTaken::Call;

                // The issuing expression may be the '&' itself.
                const auto* address = llvm::dyn_cast<clang::UnaryOperator>(stripped);
                if ((address != nullptr) && (address->getOpcode() == clang::UO_AddrOf))
                {
                    taken     = LoanTaken::Address;
                    reference = llvm::dyn_cast<clang::DeclRefExpr>(
                        address->getSubExpr()->IgnoreParenImpCasts());

                    return (reference != nullptr)
                               ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                               : nullptr;
                }

                if (reference == nullptr)
                {
                    return nullptr;
                }

                for (depth = 0U; depth < kLifetimeClimb; ++depth)
                {
                    if (!sole_parent(context, current, node))
                    {
                        break;
                    }

                    if (const auto* declaration = node.get<clang::VarDecl>())
                    {
                        if (!declaration->getType().isNull() &&
                            declaration->getType()->isReferenceType())
                        {
                            taken = LoanTaken::Reference;
                        }

                        break;
                    }

                    parent = node.get<clang::Stmt>();

                    if ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = llvm::cast<clang::Expr>(parent);
                        continue;
                    }

                    const auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
                    if ((cast != nullptr) &&
                        ((cast->getCastKind() == clang::CK_NoOp) ||
                         (cast->getCastKind() == clang::CK_DerivedToBase) ||
                         (cast->getCastKind() == clang::CK_UncheckedDerivedToBase)))
                    {
                        current = cast;
                        continue;
                    }

                    const auto* op = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
                    if ((op != nullptr) && (op->getOpcode() == clang::UO_AddrOf))
                    {
                        taken = LoanTaken::Address;
                    }

                    break;
                }

                return llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
            }

            // Whether control can reach the stretch of code between a loan and its use
            // other than from the loan, or pass over a write in it -- which the guards'
            // reading of that stretch in the order it is written assumes it cannot: a
            // label in the stretch that a goto from before the loan jumps to, or that a
            // goto inside it jumps forward to past a write of a pointer-like local; and a
            // case or default label in it whose switch begins before the loan. A goto that
            // leaves the loan's own scope for a label before the use, Rule 6.8.3's own
            // way out of a block, is neither.
            bool entered_past_loan(const clang::SourceManager& sources,
                                   const clang::Expr* issue, const clang::Stmt* until,
                                   const LifetimeStatements&              statements,
                                   const std::vector<const clang::Stmt*>& writes)
            {
                const clang::SourceLocation from   = issue->getBeginLoc();
                const clang::SourceLocation to     = until->getBeginLoc();
                const clang::LabelStmt*     target = nullptr;

                const auto in_stretch = [&sources, from, to](clang::SourceLocation where)
                {
                    return comes_before(sources, from, where) &&
                           !comes_before(sources, to, where);
                };

                for (const clang::GotoStmt* jump : statements.gotos)
                {
                    target =
                        (jump->getLabel() != nullptr) ? jump->getLabel()->getStmt() : nullptr;
                    if (target == nullptr)
                    {
                        return true;
                    }

                    if (!in_stretch(target->getBeginLoc()))
                    {
                        continue;
                    }

                    if (!comes_before(sources, from, jump->getBeginLoc()))
                    {
                        return true; // into the stretch from before the loan
                    }

                    if (comes_before(sources, target->getBeginLoc(), jump->getBeginLoc()))
                    {
                        continue; // back to a place the loan was already taken before
                    }

                    for (const clang::Stmt* write : writes)
                    {
                        if (comes_before(sources, jump->getBeginLoc(), write->getBeginLoc()) &&
                            comes_before(sources, write->getBeginLoc(), target->getBeginLoc()))
                        {
                            return true;
                        }
                    }
                }

                for (const auto& entry : statements.cases)
                {
                    if (in_stretch(entry.second->getBeginLoc()) &&
                        comes_before(sources, entry.first->getBeginLoc(), from))
                    {
                        return true;
                    }
                }

                return false;
            }

            // Whether a scope's objects end at a goto that leaves it for a label after it,
            // at or before the use: the analysis places such an end at the goto, not at
            // the closing brace -- Rule 6.8.3's own block left through goto.
            bool leaves_by_goto(const clang::SourceManager& sources,
                                const clang::CompoundStmt* scope, clang::SourceLocation expiry,
                                const clang::Stmt* until, const LifetimeStatements& statements)
            {
                const clang::LabelStmt* target = nullptr;

                for (const clang::GotoStmt* jump : statements.gotos)
                {
                    target =
                        (jump->getLabel() != nullptr) ? jump->getLabel()->getStmt() : nullptr;

                    if ((target != nullptr) &&
                        (sources.getExpansionLoc(jump->getEndLoc()) ==
                         sources.getExpansionLoc(expiry)) &&
                        location_within(sources, jump->getBeginLoc(), scope) &&
                        comes_before(sources, scope->getRBracLoc(), target->getBeginLoc()) &&
                        !comes_before(sources, until->getBeginLoc(), target->getBeginLoc()))
                    {
                        return true;
                    }
                }

                return false;
            }

            // --- Messages ---------------------------------------------------------------

            std::string ended_access_message(const std::string& name, EndKind kind,
                                             Tracked tracked, uint32_t line)
            {
                const std::string object = (tracked == Tracked::Object)
                                               ? ("'" + name + "'")
                                               : ("the object '" + name + "' points to");

                if (kind == EndKind::Released)
                {
                    return "this reaches " + object + ", which was deleted or freed on line " +
                           std::to_string(line) +
                           ". Its lifetime and its storage ended there, so the access is "
                           "undefined, whatever the bytes still look like.";
                }

                if (kind == EndKind::Destroyed)
                {
                    return "this reaches " + object +
                           " after its destructor was called "
                           "explicitly on line " +
                           std::to_string(line) +
                           ". The storage is still there, but no object lives in it until one "
                           "is created there again, so the access is undefined even where the "
                           "destructor does nothing.";
                }

                return "this reaches, through '" + name +
                       "', a temporary object that was destroyed at the end of the full-"
                       "expression on line " +
                       std::to_string(line) +
                       " which left it referring there. Nothing lives where it refers any "
                       "more, "
                       "so the access is undefined.";
            }

            std::string destroyed_again_message(const clang::SourceManager& sources,
                                                const std::string&          name,
                                                const DestroyedAgain&       again)
            {
                const std::string line =
                    again.where.isValid()
                        ? (" on line " + std::to_string(line_of(sources, again.where)))
                        : std::string();
                std::string way;

                switch (again.how)
                {
                case LeftBy::BlockEnd:
                    way = "when its block ends" + line;
                    break;
                case LeftBy::Return:
                    way = "at the return" + line;
                    break;
                case LeftBy::Jump:
                    way = "at the jump" + line + " out of its scope";
                    break;
                case LeftBy::Throw:
                    way = "when the exception thrown" + line + " leaves its scope";
                    break;
                case LeftBy::Propagated:
                    way = "when an exception no handler of the try statement" + line +
                          " catches leaves its scope";
                    break;
                case LeftBy::CallEnd:
                    way = "when the call it is a parameter of ends";
                    break;
                default:
                    way = "when its scope ends" + line;
                    break;
                }

                return "the destructor of '" + name + "' is called here by name, and '" + name +
                       "' is destroyed again " + way +
                       ", with no object of its type created in its storage in between: its "
                       "destructor then runs on an object whose lifetime has already ended, "
                       "which is undefined.";
            }

            // Whether destroying an object of this type does anything: a destructor that is
            // not trivial runs code on the object, which is an access; a trivial one reads
            // and writes nothing.
            bool destruction_does_something(const clang::VarDecl* variable)
            {
                const clang::QualType       type = variable->getType();
                const clang::CXXRecordDecl* record =
                    type.isNull() ? nullptr : type->getAsCXXRecordDecl();

                return (record != nullptr) && record->hasDefinition() &&
                       !record->hasTrivialDestructor();
            }

            std::string returned_deleted_message(const std::string& name, uint32_t line)
            {
                return "this returns '" + name +
                       "', whose object was deleted or freed on line " + std::to_string(line) +
                       ": the caller receives a pointer to storage that holds no object, and "
                       "any use it makes of it reaches an object outside its lifetime.";
            }

            std::string union_member_message(const std::string& read, const std::string& active)
            {
                return "this reads union member '" + read + "', but '" + active +
                       "' is the member whose lifetime this block last began. The bytes '" +
                       read +
                       "' covers hold no object of the type read, so the access reaches an "
                       "object that has not begun its lifetime, which is undefined.";
            }

            std::string dangling_reference_message(const std::string& name, bool assignment,
                                                   uint32_t line)
            {
                return "'" + name + "' is bound to " +
                       (assignment ? std::string("the object a member function called on a "
                                                 "temporary hands back, and that temporary")
                                   : std::string("a temporary object that")) +
                       " is destroyed at the end of its declaration on line " +
                       std::to_string(line) + ": every use of '" + name +
                       "' reaches an object that no longer exists, which is undefined.";
            }

            std::string returned_storage_message(bool temporary)
            {
                return std::string("this returns a pointer, a reference or a view into ") +
                       (temporary ? "a temporary object destroyed at the end of this statement"
                                  : "an object of this function's own frame, destroyed as the "
                                    "function returns") +
                       ": the caller receives a way to reach an object that no longer exists, "
                       "and "
                       "the first access through it is undefined.";
            }

            // 'owned' says the loan was taken through a call on the object -- data(),
            // get(), begin(), a conversion to a view -- so that what the pointer refers to
            // is held by it, and destroyed with it, rather than being the object itself.
            std::string after_scope_message(const std::string& name, const std::string& source,
                                            bool owned, uint32_t line)
            {
                if (owned)
                {
                    return "this reaches, through '" + name + "', what " + source +
                           " held, and its scope ended on line " + std::to_string(line) +
                           ". What it held was destroyed with it there and '" + name +
                           "' was given no other value since, so the access is undefined.";
                }

                return "this reaches, through '" + name + "', the object " + source +
                       " whose scope ended on line " + std::to_string(line) +
                       ". The object was destroyed there and '" + name +
                       "' was given no other value since, so the access is undefined.";
            }

            std::string escaped_frame_message(const std::string& name,
                                              const std::string& source, bool owned)
            {
                if (owned)
                {
                    return "this returns '" + name + "', which still refers into what " +
                           source + " holds; " + source +
                           " is an object of this function's own frame and destroys what it "
                           "holds as the function returns, so the caller receives a way to "
                           "reach an object that no longer exists.";
                }

                return "this returns '" + name + "', which still refers to " + source +
                       ", an object of this function's own frame that is destroyed as the "
                       "function returns: the caller receives a way to reach an object that no "
                       "longer exists.";
            }
        } // namespace

        namespace
        {
            void note_use(LifetimeUses& uses, const clang::VarDecl* variable, VariableUse use)
            {
                const auto found = uses.worst.find(variable);

                if (found == uses.worst.end())
                {
                    uses.worst.emplace(variable, use);
                }
                else if (static_cast<uint8_t>(use) > static_cast<uint8_t>(found->second))
                {
                    found->second = use;
                }
            }

            // Whether an object that manages what a pointer refers into -- a vector, a
            // string, a unique_ptr -- may have handed it on: any use of the object
            // outside 'except' that the census does not read as a plain read. Moved from,
            // swapped, released, reset, given a new value, a member that is not const
            // called on it, captured by reference: each can leave what the pointer refers
            // to in another owner, alive after this one dies. The loan itself, inside
            // 'except', is not counted, being how the pointer was made.
            bool owner_handed_on(const clang::SourceManager& sources, const LifetimeUses& uses,
                                 const clang::VarDecl* owner, const clang::Stmt* except)
            {
                const auto found = uses.each.find(owner);
                if (found == uses.each.end())
                {
                    return false;
                }

                for (const auto& use : found->second)
                {
                    if (use.second == VariableUse::Read)
                    {
                        continue;
                    }

                    if ((use.first != nullptr) && (except != nullptr) &&
                        location_within(sources, use.first->getBeginLoc(), except))
                    {
                        continue;
                    }

                    return true;
                }

                return false;
            }

            // Whether a member function's declared value is a reference to an object of its
            // own class -- the shape of an assignment operator -- whatever its body does.
            bool hands_back_own_type(const clang::CXXMethodDecl* method)
            {
                if (method == nullptr)
                {
                    return false;
                }

                const clang::QualType returned = method->getReturnType();
                if (returned.isNull() || !returned->isReferenceType())
                {
                    return false;
                }

                const clang::CXXRecordDecl* record =
                    returned->getPointeeType()->getAsCXXRecordDecl();

                return (record != nullptr) &&
                       (record->getCanonicalDecl() == method->getParent()->getCanonicalDecl());
            }

            // The input of a call as the binding sees it: parentheses, the conversions that
            // pass a glvalue on and a temporary's binding stripped -- but not the
            // materialization of a temporary, which is what the test looks for.
            const clang::Expr* bound_input(const clang::Expr* input)
            {
                const clang::Expr* current = input;
                uint32_t           depth   = 0U;

                for (depth = 0U; (current != nullptr) && (depth < kLifetimeClimb); ++depth)
                {
                    current = current->IgnoreParens();

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current))
                    {
                        if ((cast->getCastKind() == clang::CK_NoOp) ||
                            (cast->getCastKind() == clang::CK_DerivedToBase) ||
                            (cast->getCastKind() == clang::CK_UncheckedDerivedToBase))
                        {
                            current = cast->getSubExpr();
                            continue;
                        }
                    }

                    if (const auto* bind = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(current))
                    {
                        current = bind->getSubExpr();
                        continue;
                    }

                    break;
                }

                return current;
            }

            // Whether a statement is itself the read-and-write of one member chain.
            bool statement_rewrites(const clang::Stmt* statement, const clang::Expr* end)
            {
                const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
                if ((expression == nullptr) || (end == nullptr))
                {
                    return false;
                }

                const clang::Expr* top = expression->IgnoreParens();
                if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(top))
                {
                    return op->isCompoundAssignmentOp() &&
                           (op->getLHS()->IgnoreParens() == end);
                }

                if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(top))
                {
                    return op->isIncrementDecrementOp() &&
                           (op->getSubExpr()->IgnoreParens() == end);
                }

                return false;
            }

            // The return statement an expression is the value of, or part of.
            const clang::ReturnStmt* enclosing_return(clang::ASTContext& context,
                                                      const clang::Expr* expr,
                                                      const clang::Stmt* top)
            {
                clang::DynTypedNode current = clang::DynTypedNode::create(*expr);
                clang::DynTypedNode parent;
                uint32_t            depth = 0U;

                for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                {
                    if (const auto* statement = current.get<clang::ReturnStmt>())
                    {
                        return statement;
                    }

                    if ((current.get<clang::Stmt>() == top) ||
                        !sole_parent(context, current, parent))
                    {
                        return nullptr;
                    }

                    current = parent;
                }

                return nullptr;
            }
        } // namespace

        // R341 · MISRA C++:2023 Rule 6.8.1 — see the note above LifetimeUses. Asked of a
        // definition the compiler built whole: on a function holding an error, a
        // statement the compiler dropped may be the one that gave a variable a value
        // again or created an object anew, and every shape here answers from what the
        // function does NOT do between an end and a use.
        void RuleVisitor::check_object_lifetime(clang::FunctionDecl* function,
                                                const clang::Stmt*   whole)
        {
            if (!analysing_cpp() || (function == nullptr) || (whole == nullptr) ||
                function->isDefaulted() ||
                llvm::cast<clang::DeclContext>(function)->isDependentContext())
            {
                return;
            }

            const clang::SourceManager& sources = context.getSourceManager();

            if (sources.isInSystemHeader(sources.getExpansionLoc(function->getLocation())) ||
                in_recovered_function(function))
            {
                return;
            }

            LifetimeUses       uses;
            LifetimeReferences census;
            LifetimeBlocks     blocks;
            VariableUse        use = VariableUse::Read;

            static_cast<void>(census.TraverseStmt(const_cast<clang::Stmt*>(whole)));

            for (const clang::DeclRefExpr* reference : census.references)
            {
                const auto* variable = llvm::cast<clang::VarDecl>(reference->getDecl());
                if (!variable->hasLocalStorage())
                {
                    continue;
                }

                // A lambda's body names the variables of the function around it, which
                // that function -- and every other lambda of it -- may change in code this
                // body's census never sees: each counts as handed off here.
                use = (variable->getDeclContext() != function)
                          ? VariableUse::Escapes
                          : classify_variable_use(context, reference);

                note_use(uses, variable, use);
                uses.each[variable].emplace_back(reference, use);
            }

            for (const clang::VarDecl* variable : census.captured_by_reference)
            {
                note_use(uses, variable, VariableUse::Escapes);
                uses.each[variable].emplace_back(nullptr, VariableUse::Escapes);
            }

            // Where the code can run. A use the graph does not reach -- a branch a
            // constant condition never takes, the statement after a return -- reaches no
            // object, and where no graph is built nothing is reported at all.
            clang::AnalysisDeclContext* analysis = analysis_for(function);
            if ((analysis != nullptr) && (analysis->getCFG() != nullptr))
            {
                uses.graph  = true;
                uses.cfg    = analysis->getCFG();
                uses.places = analysis->getCFGStmtMap();
                blocks_reached(*analysis->getCFG(), uses.reached);
            }

            uses.noexcept_throw = throws_in_noexcept_operand(whole);

            static_cast<void>(blocks.TraverseStmt(const_cast<clang::Stmt*>(whole)));

            for (const clang::CompoundStmt* block : blocks.blocks)
            {
                check_lifetime_in_block(block, uses, function);
                check_union_lifetime(block, uses);
            }

            check_dangling_references(whole, uses, function);
            check_returned_storage(whole, uses, function);
            check_lifetime_flow(function, whole, uses);
        }

        // Shape 1, and the declaration and assignment half of shape 3: one block read in
        // order, the way Rule 22.6's scan reads it (check_use_after_close). An end counts
        // where the statement IS the end; a later statement's references to the variable
        // are then judged, after whatever that statement assigns to it is settled. The
        // scan forgets what it holds at a label, a case or a default, after a jump, and
        // for a variable a statement gives a new value. Where the storage stays -- an
        // explicit destructor, std::destroy_at -- any call into code the rule cannot
        // follow, a placement new and the library's object-creating functions undo the
        // end too, since any of them may create an object there again; a reference
        // inside the arguments of such a call is evaluated before it and still counts.
        void RuleVisitor::check_lifetime_in_block(const clang::CompoundStmt* block,
                                                  const LifetimeUses&        uses,
                                                  const clang::FunctionDecl* function)
        {
            struct Ending
            {
                EndKind  kind    = EndKind::Released;
                Tracked  tracked = Tracked::Pointer;
                uint32_t line    = 0U;
            };

            const clang::SourceManager& sources = context.getSourceManager();
            std::unordered_map<const clang::VarDecl*, Ending> ended;
            std::unordered_set<const clang::VarDecl*>         assigned;
            LifetimeReferences                                finder;
            StorageCreators                                   creators;
            const clang::VarDecl*                             variable = nullptr;
            EndKind                                           kind     = EndKind::Released;
            Tracked                                           tracked  = Tracked::Pointer;
            bool                                              returned = false;
            const clang::Expr*                                target   = nullptr;
            const clang::Expr*                                value    = nullptr;
            DestroyedAgain                                    again;
            const bool                                        coroutine =
                llvm::isa_and_nonnull<clang::CoroutineBodyStmt>(function->getBody());

            creators.sources = &sources;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement) || contains_label(statement))
                {
                    ended.clear();
                }

                if (!ended.empty())
                {
                    finder.references.clear();
                    finder.captured_by_reference.clear();
                    static_cast<void>(finder.TraverseStmt(const_cast<clang::Stmt*>(statement)));

                    creators.creators.clear();
                    static_cast<void>(
                        creators.TraverseStmt(const_cast<clang::Stmt*>(statement)));

                    // A new value given in this statement is settled before its uses are
                    // judged. An object reached through operator= is an access, not a new
                    // value: assigning to an object that no longer exists is undefined.
                    assigned.clear();
                    for (const clang::DeclRefExpr* reference : finder.references)
                    {
                        const auto* named = llvm::cast<clang::VarDecl>(reference->getDecl());
                        const auto  found = ended.find(named);

                        if ((found != ended.end()) &&
                            (found->second.tracked != Tracked::Object) &&
                            (classify_variable_use(context, reference) ==
                             VariableUse::Assigned))
                        {
                            assigned.insert(named);
                        }
                    }

                    for (const clang::DeclRefExpr* reference : finder.references)
                    {
                        const auto* named = llvm::cast<clang::VarDecl>(reference->getDecl());
                        const auto  found = ended.find(named);

                        if ((found == ended.end()) || (assigned.count(named) != 0U))
                        {
                            continue;
                        }

                        if (((found->second.kind == EndKind::Destroyed) &&
                             created_before(context, reference, creators.creators,
                                            statement)) ||
                            !uses.runs(reference))
                        {
                            continue;
                        }

                        if (reaches_object(context, reference, found->second.tracked, returned))
                        {
                            reporter.report("R341", reference->getBeginLoc(),
                                            ended_access_message(
                                                name_of(named), found->second.kind,
                                                found->second.tracked, found->second.line));
                        }
                        else if (returned && (found->second.kind == EndKind::Released))
                        {
                            reporter.report(
                                "R341", reference->getBeginLoc(),
                                returned_deleted_message(name_of(named), found->second.line));
                        }
                    }

                    for (const clang::VarDecl* named : assigned)
                    {
                        ended.erase(named);
                    }

                    if (!creators.creators.empty())
                    {
                        for (auto each = ended.begin(); each != ended.end();)
                        {
                            each = (each->second.kind == EndKind::Destroyed) ? ended.erase(each)
                                                                             : std::next(each);
                        }
                    }
                }

                // What this statement ends, or leaves on a temporary.
                if (lifetime_ending_of(sources, statement, variable, kind, tracked))
                {
                    if (!uses.escapes(variable))
                    {
                        ended[variable] =
                            Ending{ kind, tracked, line_of(sources, statement->getBeginLoc()) };

                        // R341-D6: an object destroyed by name is destroyed again by its
                        // scope, its destructor running on an object whose lifetime is over
                        // -- an access where that destructor does anything. Reported at the
                        // call, the second destruction having no expression of its own.
                        if ((kind == EndKind::Destroyed) && (tracked == Tracked::Object) &&
                            !coroutine && !uses.noexcept_throw &&
                            destruction_does_something(variable) && uses.runs(statement) &&
                            destroyed_again(sources, uses, statement, variable, again))
                        {
                            reporter.report(
                                "R341", statement->getBeginLoc(),
                                destroyed_again_message(sources, name_of(variable), again));
                        }
                    }
                }
                else if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement))
                {
                    for (const clang::Decl* each : declaration->decls())
                    {
                        const auto* local = llvm::dyn_cast<clang::VarDecl>(each);
                        if ((local == nullptr) || !local->hasLocalStorage() ||
                            (local->getInit() == nullptr) || !tracked_kind_of(local, tracked) ||
                            ((tracked != Tracked::Pointer) && (tracked != Tracked::View)) ||
                            uses.may_be_repointed(local, tracked))
                        {
                            continue;
                        }

                        if (dangling_binding(local->getInit(),
                                             LifetimeWarning::DanglingVariable, function, uses))
                        {
                            ended[local] = Ending{ EndKind::Dangling, tracked,
                                                   line_of(sources, statement->getBeginLoc()) };
                        }
                    }
                }
                else if (const auto* expression = llvm::dyn_cast<clang::Expr>(statement))
                {
                    const clang::Expr* top = expression->IgnoreParens();
                    if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(top))
                    {
                        top = cleanups->getSubExpr()->IgnoreParens();
                    }

                    target = nullptr;
                    value  = nullptr;

                    if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(top))
                    {
                        if (op->getOpcode() == clang::BO_Assign)
                        {
                            target = op->getLHS();
                            value  = op->getRHS();
                        }
                    }
                    else if (const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(top))
                    {
                        if ((call->getOperator() == clang::OO_Equal) &&
                            (call->getNumArgs() == 2U))
                        {
                            target = call->getArg(0U);
                            value  = call->getArg(1U);
                        }
                    }

                    const clang::VarDecl* local = named_local(target);
                    if ((local != nullptr) && tracked_kind_of(local, tracked) &&
                        ((tracked == Tracked::Pointer) || (tracked == Tracked::View)) &&
                        !uses.may_be_repointed(local, tracked) &&
                        dangling_binding(value, LifetimeWarning::DanglingAssignment, function,
                                         uses))
                    {
                        ended[local] = Ending{ EndKind::Dangling, tracked,
                                               line_of(sources, statement->getBeginLoc()) };
                    }
                }

                if (is_jump(statement))
                {
                    ended.clear();
                }
            }
        }

        // Shape 2: a union the block owns, read through a member whose bytes hold no object
        // of the type read. What a statement makes active is what the scan of Rule 19.3
        // takes (assigned_union_member_of, initialised_union_member_of): a plain
        // assignment through a member -- an element of an array member included, which
        // begins that member's lifetime -- or the member an initializer list sets. A
        // statement's reads are judged against what was active before its own write, so
        // 'a.j = a.i' reads the member that is active. Any other write, a member called
        // on it or a part of it bound by reference makes what is active unknown, and a
        // union handed to code the rule cannot see is not asked at all.
        void RuleVisitor::check_union_lifetime(const clang::CompoundStmt* block,
                                               const LifetimeUses&        uses)
        {
            struct Touch
            {
                const clang::VarDecl*   object = nullptr;
                UnionTouch              what   = UnionTouch::None;
                const clang::FieldDecl* member = nullptr;
                const clang::Expr*      end    = nullptr;
            };

            std::unordered_map<const clang::VarDecl*, const clang::FieldDecl*> active;
            std::vector<Touch>                                                 touches;
            std::vector<const clang::VarDecl*>                                 objects;
            LifetimeReferences                                                 finder;
            const clang::FieldDecl*                                            member = nullptr;
            const clang::FieldDecl* initial                                           = nullptr;
            const clang::VarDecl*   written                                           = nullptr;
            const clang::VarDecl*   declared                                          = nullptr;

            const auto judge = [this, &touches, &uses](const clang::VarDecl*   object,
                                                       const clang::FieldDecl* held,
                                                       const Touch*            only)
            {
                for (const Touch& touch : touches)
                {
                    if ((touch.object != object) || (touch.member == held) ||
                        ((only == nullptr) && (touch.what != UnionTouch::Read)) ||
                        ((only != nullptr) && (&touch != only)))
                    {
                        continue;
                    }

                    if (union_read_reaches_object(context, held, touch.end) ||
                        !uses.runs(touch.end))
                    {
                        continue;
                    }

                    reporter.report("R341", touch.end->getBeginLoc(),
                                    union_member_message(touch.member->getNameAsString(),
                                                         held->getNameAsString()));
                }
            };

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement) || contains_label(statement))
                {
                    active.clear();
                }

                finder.references.clear();
                finder.captured_by_reference.clear();
                static_cast<void>(finder.TraverseStmt(const_cast<clang::Stmt*>(statement)));

                touches.clear();
                objects.clear();

                for (const clang::DeclRefExpr* reference : finder.references)
                {
                    const auto* object = llvm::cast<clang::VarDecl>(reference->getDecl());
                    if (!object->getType()->isUnionType() || !has_automatic_storage(object) ||
                        uses.escapes(object))
                    {
                        continue;
                    }

                    Touch touch;
                    touch.object = object;
                    touch.what   = union_touch(context, reference, touch.member, touch.end);
                    touches.push_back(touch);

                    if (std::find(objects.begin(), objects.end(), object) == objects.end())
                    {
                        objects.push_back(object);
                    }
                }

                member   = nullptr;
                initial  = nullptr;
                written  = assigned_union_member_of(statement, member);
                declared = (written == nullptr)
                               ? initialised_union_member_of(statement, initial)
                               : nullptr;

                for (const clang::VarDecl* object : { written, declared })
                {
                    if ((object != nullptr) &&
                        (std::find(objects.begin(), objects.end(), object) == objects.end()))
                    {
                        objects.push_back(object);
                    }
                }

                for (const clang::VarDecl* object : objects)
                {
                    if (uses.escapes(object))
                    {
                        continue;
                    }

                    uint32_t     writes = 0U;
                    const Touch* lone   = nullptr;

                    for (const Touch& touch : touches)
                    {
                        if ((touch.object == object) && (touch.what != UnionTouch::Read) &&
                            (touch.what != UnionTouch::None))
                        {
                            ++writes;
                            lone = &touch;
                        }
                    }

                    const auto held  = active.find(object);
                    const bool known = (held != active.end()) && (held->second != nullptr);

                    if (object == written)
                    {
                        if ((writes == 1U) && known)
                        {
                            judge(object, held->second, nullptr);
                        }

                        if ((writes == 1U) && (member != nullptr))
                        {
                            active[object] = member;
                        }
                        else
                        {
                            active.erase(object);
                        }

                        continue;
                    }

                    if (object == declared)
                    {
                        active[object] = initial;
                        continue;
                    }

                    if (writes > 0U)
                    {
                        if ((writes == 1U) && known && (lone->what == UnionTouch::ReadWrite) &&
                            statement_rewrites(statement, lone->end))
                        {
                            judge(object, held->second, lone);
                        }

                        active.erase(object);
                        continue;
                    }

                    if (known)
                    {
                        judge(object, held->second, nullptr);
                    }
                }

                if (is_jump(statement))
                {
                    active.clear();
                }
            }
        }

        // Shape 3: a local reference that dangles from its own declaration -- bound to
        // what a member function returns from a temporary the declaration destroys,
        // where that value is the temporary itself (returns_object_of_temporary), or
        // bound to a temporary the compiler's lifetime warning says dies there and that
        // is the binding's only source (dangling_binding). A reference is never given
        // another object, so every access through it is reported.
        void RuleVisitor::check_dangling_references(const clang::Stmt*         whole,
                                                    const LifetimeUses&        uses,
                                                    const clang::FunctionDecl* function)
        {
            const clang::SourceManager& sources = context.getSourceManager();
            LifetimeStatements          statements;
            LifetimeReferences          census;

            static_cast<void>(statements.TraverseStmt(const_cast<clang::Stmt*>(whole)));
            if (statements.references.empty())
            {
                return;
            }

            static_cast<void>(census.TraverseStmt(const_cast<clang::Stmt*>(whole)));

            for (const clang::VarDecl* variable : statements.references)
            {
                if (llvm::isa<clang::DecompositionDecl>(variable))
                {
                    continue;
                }

                const bool assignment = returns_object_of_temporary(variable->getInit());
                if (!assignment &&
                    !dangling_binding(variable->getInit(), LifetimeWarning::DanglingVariable,
                                      function, uses))
                {
                    continue;
                }

                const uint32_t line = line_of(sources, variable->getLocation());

                for (const clang::DeclRefExpr* reference : census.references)
                {
                    if ((reference->getDecl() == variable) &&
                        object_access(context, reference) && uses.runs(reference))
                    {
                        reporter.report(
                            "R341", reference->getBeginLoc(),
                            dangling_reference_message(name_of(variable), assignment, line));
                    }
                }
            }
        }

        // Shape 4: a return that hands back storage the return itself ends. The
        // compiler's own return warnings say which do, and four tests decide which of
        // those are this rule's: not one Rule 6.8.2 states -- an object of the frame
        // designated by '&', a decay, a cast or a conditional, or named under a reference
        // return, which R342 reports (designates_local_by_letter); not one a member called on a
        // temporary hands back, which shape 3's own test decides instead of the compiler's
        // guess about a user-declared operator; and only where every source of the value is
        // what dies (dangling_binding).
        void RuleVisitor::check_returned_storage(const clang::Stmt*         whole,
                                                 const LifetimeUses&        uses,
                                                 const clang::FunctionDecl* function)
        {
            LifetimeStatements          statements;
            const clang::SourceManager& sources = context.getSourceManager();
            const clang::CXXMethodDecl* method  = nullptr;
            const clang::Expr*          object  = nullptr;

            static_cast<void>(statements.TraverseStmt(const_cast<clang::Stmt*>(whole)));

            const clang::QualType declared  = function->getReturnType();
            const bool            reference = !declared.isNull() && declared->isReferenceType();

            for (const clang::ReturnStmt* statement : statements.returns)
            {
                const clang::Expr* value = statement->getRetValue();
                if ((value == nullptr) || !uses.runs(statement))
                {
                    continue;
                }

                if ((returned_lambda(value) != nullptr) ||
                    designates_local_by_letter(value, reference))
                {
                    continue;
                }

                if (reference && returns_object_of_temporary(value))
                {
                    reporter.report("R341", statement->getReturnLoc(),
                                    returned_storage_message(true));
                    continue;
                }

                if (member_call_on(value, method, object) && dying_temporary(object) &&
                    hands_back_own_type(method))
                {
                    continue; // shape 3's test did not settle it, and the warning is a guess
                }

                for (const LifetimeDiagnostic& record : diagnostics.lifetime)
                {
                    if (((record.kind != LifetimeWarning::ReturnedLocal) &&
                         (record.kind != LifetimeWarning::ReturnedTemporary)) ||
                        !location_within(sources, record.where, statement) ||
                        !lifetime_warning_applies(record, function))
                    {
                        continue;
                    }

                    if (dangling_binding(value, record.kind, function, uses))
                    {
                        reporter.report("R341", statement->getReturnLoc(),
                                        returned_storage_message(
                                            record.kind == LifetimeWarning::ReturnedTemporary));
                    }

                    break;
                }
            }
        }

        // Shape 5: Clang's lifetime analysis over the function's graph
        // (clang::lifetimes::runLifetimeSafetyAnalysis), which follows a loan -- the
        // address of an automatic object, a reference or a view taken of it -- through the
        // local pointers and views it is copied into, and says where one is used after the
        // object's scope ended, or returned while it holds a loan of the frame. Only a
        // DEFINITE report is taken, and only where three more things hold, because the
        // analysis calls definite a use reached on every path from the end while the
        // pointer MAY hold the loan:
        //
        //   - no pointer or view of the function is handed to code the rule cannot see,
        //     or has a member that is not const called on it (LifetimeUses), since that
        //     code could give it another value the analysis never sees;
        //   - the loan is taken from one source, on a path that runs every time the
        //     enclosing statement of the loan and the use runs -- no branch, loop, case,
        //     label, handler or lambda between -- and no pointer-like local is given a
        //     value under a condition, and no pointer-like name that is not a plain local
        //     is reached, between the loan and the use;
        //   - the loan is taken in code that can run, no goto jumps into the stretch
        //     between the loan and the use from before the loan or over a write in it,
        //     and no switch begun before the loan has a label in that stretch
        //     (entered_past_loan); a computed goto stands the function down;
        //   - the loan is of an object of this frame: taken by '&' or a reference bound
        //     to it, or through a call on an object that holds what the call hands back
        //     -- data(), get(), begin() of a vector, a string or a unique_ptr -- and that
        //     is used nowhere else but as it is read. A view, a span or an iterator
        //     holds nothing, so a call on one hands back what it refers to, which is not
        //     the frame's; an object that holds may hand what it holds on -- moved away,
        //     swapped, released -- and it then outlives the holder.
        //
        // An access is what counts, as everywhere in this rule: a pointer passed on or
        // compared after the scope is not one. A use-after-return whose loan lies inside
        // the return itself is the return path's (check_returned_storage).
        void RuleVisitor::check_lifetime_flow(clang::FunctionDecl* function,
                                              const clang::Stmt*   whole,
                                              const LifetimeUses&  uses)
        {
            if (llvm::isa<clang::CoroutineBodyStmt>(whole))
            {
                return;
            }

            LifetimeStatements statements;
            static_cast<void>(statements.TraverseStmt(const_cast<clang::Stmt*>(whole)));
            if (statements.indirect)
            {
                return;
            }

            for (const auto& entry : uses.worst)
            {
                const clang::QualType type = entry.first->getType();
                if (!pointer_like(type))
                {
                    continue;
                }

                if ((entry.second == VariableUse::Escapes) ||
                    ((entry.second == VariableUse::PartWritten) &&
                     type.getNonReferenceType()->isRecordType()))
                {
                    return;
                }
            }

            clang::AnalysisDeclContext* analysis = analysis_for(function);
            if (analysis == nullptr)
            {
                return;
            }

            const clang::CFG* graph = analysis->getCFG();
            if (graph == nullptr)
            {
                return;
            }

            LifetimeReports                       reports;
            clang::lifetimes::LifetimeSafetyStats stats;
            clang::lifetimes::runLifetimeSafetyAnalysis(*analysis, &reports, stats, false);
            if (reports.reports.empty())
            {
                return;
            }

            const clang::SourceManager& sources = context.getSourceManager();
            const clang::CFGStmtMap*    places  = analysis->getCFGStmtMap();
            if (places == nullptr)
            {
                return;
            }

            std::unordered_set<const clang::CFGBlock*> reached;
            PointerWrites                              writes;
            Tracked                                    tracked  = Tracked::Pointer;
            bool                                       returned = false;
            LoanTaken                                  taken    = LoanTaken::Call;
            const clang::VarDecl*                      source   = nullptr;

            blocks_reached(*graph, reached);
            writes.function = function;
            static_cast<void>(writes.TraverseStmt(const_cast<clang::Stmt*>(whole)));

            for (const LifetimeReports::Report& report : reports.reports)
            {
                const clang::CFGBlock* block = places->getBlock(report.issue);
                if ((block == nullptr) || (reached.count(block) == 0U))
                {
                    continue;
                }

                const clang::Stmt*    until    = nullptr;
                const clang::VarDecl* variable = nullptr;

                if (!report.returned)
                {
                    const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(report.use);
                    if (reference == nullptr)
                    {
                        reference = llvm::dyn_cast<clang::DeclRefExpr>(
                            report.use->IgnoreParenImpCasts());
                    }

                    variable = (reference != nullptr)
                                   ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                                   : nullptr;
                    if ((variable == nullptr) || !has_automatic_storage(variable) ||
                        variable->getType()->isReferenceType() ||
                        (variable->getDeclContext() != function) ||
                        !tracked_kind_of(variable, tracked) ||
                        ((tracked != Tracked::Pointer) && (tracked != Tracked::View)) ||
                        !reaches_object(context, reference, tracked, returned))
                    {
                        continue;
                    }

                    until = reference;
                }
                else
                {
                    const clang::ReturnStmt* statement =
                        enclosing_return(context, report.use, whole);
                    if ((statement == nullptr) || (statement->getRetValue() == nullptr) ||
                        location_within(sources, report.issue->getBeginLoc(), statement))
                    {
                        continue;
                    }

                    variable = referenced_variable(statement->getRetValue());
                    if ((variable == nullptr) || !variable->hasLocalStorage() ||
                        (variable->getDeclContext() != function) ||
                        (!pointer_like(variable->getType()) &&
                         !variable->getType()->isReferenceType()))
                    {
                        continue;
                    }

                    until = statement;
                }

                // The use, or the return, in code that can run as well as the loan: a use
                // only dead code holds reaches nothing.
                const clang::CFGBlock* reached_at = places->getBlock(until);
                if ((reached_at == nullptr) || (reached.count(reached_at) == 0U))
                {
                    continue;
                }

                // What the loan was taken from: an object of this frame by its address or
                // a reference, or what such an object holds through a call on it, while
                // the object hands nothing it holds on.
                source = loan_source(context, report.issue, taken);
                if ((source == nullptr) || !has_automatic_storage(source) ||
                    source->getType()->isReferenceType() ||
                    (source->getDeclContext() != function) ||
                    ((taken == LoanTaken::Call) &&
                     (pointer_like(source->getType()) ||
                      owner_handed_on(sources, uses, source, report.issue))))
                {
                    continue;
                }

                const clang::Stmt* shared =
                    common_ancestor(context, report.issue, until, whole);
                if ((shared == nullptr) ||
                    !unconditional_within(context, report.issue, shared) ||
                    !single_borrow(context, report.issue) ||
                    !comes_before(sources, report.issue->getBeginLoc(), until->getBeginLoc()) ||
                    entered_past_loan(sources, report.issue, until, statements, writes.writes))
                {
                    continue;
                }

                if (!report.returned)
                {
                    // The scope that ended holds the loan and not the use, and closes
                    // between them.
                    bool                scoped  = false;
                    clang::DynTypedNode current = clang::DynTypedNode::create(*report.issue);
                    clang::DynTypedNode parent;
                    uint32_t            depth = 0U;

                    for (depth = 0U; depth < 4U * kLifetimeClimb; ++depth)
                    {
                        if ((current.get<clang::Stmt>() == shared) ||
                            !sole_parent(context, current, parent))
                        {
                            break;
                        }

                        const auto* scope = parent.get<clang::CompoundStmt>();
                        if ((scope != nullptr) && (scope != shared) &&
                            ((sources.getExpansionLoc(scope->getRBracLoc()) ==
                              sources.getExpansionLoc(report.expiry)) ||
                             leaves_by_goto(sources, scope, report.expiry, until, statements)))
                        {
                            scoped = true;
                        }

                        current = parent;
                    }

                    if (!scoped || !comes_before(sources, report.expiry, until->getBeginLoc()))
                    {
                        continue;
                    }
                }

                bool clean = true;

                for (const clang::Stmt* write : writes.writes)
                {
                    if (comes_before(sources, report.issue->getBeginLoc(),
                                     write->getBeginLoc()) &&
                        comes_before(sources, write->getBeginLoc(), until->getBeginLoc()) &&
                        !unconditional_within(context, write, shared))
                    {
                        clean = false;
                        break;
                    }
                }

                for (const clang::Expr* foreign : writes.foreign)
                {
                    if (comes_before(sources, report.issue->getBeginLoc(),
                                     foreign->getBeginLoc()) &&
                        comes_before(sources, foreign->getBeginLoc(), until->getBeginLoc()))
                    {
                        clean = false;
                        break;
                    }
                }

                if (!clean)
                {
                    continue;
                }

                if (report.returned)
                {
                    reporter.report(
                        "R341", llvm::cast<clang::ReturnStmt>(until)->getReturnLoc(),
                        escaped_frame_message(name_of(variable), "'" + name_of(source) + "'",
                                              taken == LoanTaken::Call));
                }
                else
                {
                    reporter.report("R341", until->getBeginLoc(),
                                    after_scope_message(name_of(variable),
                                                        "'" + name_of(source) + "'",
                                                        taken == LoanTaken::Call,
                                                        line_of(sources, report.expiry)));
                }
            }
        }

        // Whether a value's only sources die where the compiler's lifetime warning of
        // this kind says they do. The warning must fall inside the value; nothing in it
        // may choose between two sources or bind into an object made by 'new'; and the
        // call that produces the value must take nothing that may carry a loan other
        // than temporaries its full-expression destroys -- or, for a return, objects of
        // this frame -- beside plain values and string literals. 'std::max ( 1, 2 )' is
        // such a call and 'std::max ( x, 2 )' is not: the reference may be bound to x.
        bool RuleVisitor::dangling_binding(const clang::Expr* value, LifetimeWarning kind,
                                           const clang::FunctionDecl* function,
                                           const LifetimeUses&        uses) const
        {
            const clang::SourceManager& sources = context.getSourceManager();
            bool                        warned  = false;
            const clang::CXXMethodDecl* method  = nullptr;
            const clang::Expr*          object  = nullptr;

            if (value == nullptr)
            {
                return false;
            }

            for (const LifetimeDiagnostic& record : diagnostics.lifetime)
            {
                if ((record.kind == kind) && location_within(sources, record.where, value) &&
                    lifetime_warning_applies(record, function))
                {
                    warned = true;
                    break;
                }
            }

            if (!warned)
            {
                return false;
            }

            MixedSourceFinder mixed;
            static_cast<void>(mixed.TraverseStmt(const_cast<clang::Expr*>(value)));
            if (mixed.found)
            {
                return false;
            }

            if (member_call_on(value, method, object) && dying_temporary(object) &&
                hands_back_own_type(method))
            {
                return returns_object_of_temporary(value);
            }

            const clang::Expr* produced = produced_value(value);
            if (produced == nullptr)
            {
                return false;
            }

            if (const auto* temporary =
                    llvm::dyn_cast<clang::MaterializeTemporaryExpr>(produced))
            {
                return temporary->getStorageDuration() == clang::SD_FullExpression;
            }

            std::vector<const clang::Expr*> inputs;
            bool                            dying = false;

            call_inputs(produced, inputs);

            for (const clang::Expr* input : inputs)
            {
                const clang::Expr* bound = bound_input(input);

                if (const auto* temporary =
                        llvm::dyn_cast<clang::MaterializeTemporaryExpr>(bound))
                {
                    if (temporary->getStorageDuration() != clang::SD_FullExpression)
                    {
                        return false;
                    }

                    dying = true;
                    continue;
                }

                if (llvm::isa<clang::StringLiteral>(bound->IgnoreParenImpCasts()))
                {
                    continue; // static storage
                }

                const clang::QualType type = input->getType();

                if (input->isPRValue() && !type.isNull() &&
                    (type->isRecordType() || type->isArithmeticType() ||
                     type->isEnumeralType() || type->isNullPtrType()))
                {
                    continue; // a value, or a fresh object
                }

                const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(bound);
                const auto* local = (reference != nullptr)
                                        ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                                        : nullptr;

                // An object of the frame dies as the function returns -- unless it is an
                // object that manages what the value points into, handed on before the
                // return: a vector moved away, a unique_ptr released (owner_handed_on).
                if ((kind == LifetimeWarning::ReturnedLocal) && (local != nullptr) &&
                    has_automatic_storage(local) && !local->getType()->isReferenceType() &&
                    (local->getDeclContext() == function) &&
                    ((local->getType()->getAsCXXRecordDecl() == nullptr) ||
                     !owner_handed_on(sources, uses, local, value)))
                {
                    dying = true;
                    continue;
                }

                return false;
            }

            return dying;
        }

        // Whether a lifetime warning the compiler issued is about this function's code.
        // A warning issued while a template was being instantiated is about that
        // instantiation alone, though it carries the pattern's place, which every other
        // instantiation of the template shares: in one specialization a member hands back
        // storage of a temporary, and in another the same call on another type does not.
        // So it applies only to a function the compiler was instantiating when it warned,
        // or to one written inside such a function -- a lambda's body. A warning issued
        // outside any instantiation applies wherever its place is.
        bool RuleVisitor::lifetime_warning_applies(const LifetimeDiagnostic&  record,
                                                   const clang::FunctionDecl* function) const
        {
            const clang::Decl* scope = function;
            uint32_t           depth = 0U;

            if (record.instantiating.empty())
            {
                return true;
            }

            for (depth = 0U; (scope != nullptr) && (depth < kLifetimeClimb); ++depth)
            {
                if (std::find(record.instantiating.begin(), record.instantiating.end(),
                              scope->getCanonicalDecl()) != record.instantiating.end())
                {
                    return true;
                }

                scope = llvm::dyn_cast_or_null<clang::Decl>(scope->getDeclContext());
            }

            return false;
        }

        // Shape 3's test: whether a value is what a member function returns from a
        // temporary its full-expression destroys, where that value is the temporary
        // itself -- the copy or the move assignment the compiler declares or that is
        // defaulted, or a member whose body in this unit returns '*this' on every return.
        // The standard's own 'auto & b = ( X{} = a );' is the first; the compiler warns of
        // neither, and of a user-declared operator returning anything it does warn,
        // which this test overrides.
        bool RuleVisitor::returns_object_of_temporary(const clang::Expr* value) const
        {
            const clang::CXXMethodDecl* method = nullptr;
            const clang::Expr*          object = nullptr;

            return (value != nullptr) && member_call_on(value, method, object) &&
                   dying_temporary(object) && returns_own_object(method);
        }

        // Whether a returned value is Rule 6.8.2's by its own letter: a pointer to, or
        // under a reference return a reference to, an object of the frame, as R342 reads
        // the value as written (frame_objects_returned, rules_cpp_objects.cpp). Those are
        // Mandatory, and under the Required R341 they would become deviable. Since
        // 2026-10-22 the predicate is R342's own, so the two rules divide the returns
        // exactly: what R342 reports, R341 leaves, and what R342 does not -- a temporary
        // made from a local, a dynamic_cast, a trip through an integer -- R341 asks. A
        // conditional some arm of which is the frame's, and std::move or std::forward of
        // a local, are R342's as well since the user's answers of the same day: the first
        // R341 never reported, every source not being what dies, and the second it
        // reported as a call until then.
        bool RuleVisitor::designates_local_by_letter(const clang::Expr* value,
                                                     bool               reference) const
        {
            std::vector<const clang::NamedDecl*> objects;
            bool                                 every = true;

            return frame_objects_returned(value, true, objects, every) ||
                   (reference && frame_objects_returned(value, false, objects, every));
        }
    } // namespace detail
} // namespace envy_ast
