/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_writes.cpp
* Description: Detector for MISRA C++:2023 Rule 0.1.1 (R302) -- a value written
*              to a local object that nothing goes on to use.
*
* Comment: The guideline is classified Undecidable, and what cannot be decided
*          is every way another function can reach the object: a pointer, a
*          reference, a callee writing through its parameter.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <clang/AST/ExprCXX.h>
#include <clang/AST/ExprConcepts.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Analysis/CFG.h>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // How deep a member and element chain may go, and how many constructors one
            // publication check follows, before the answer is "something else" -- which
            // lets the object go rather than reporting.
            constexpr uint32_t kPathLimit        = 8U;
            constexpr uint32_t kConstructorLimit = 6U;
            constexpr uint32_t kWholeLimit       = 16U;
            constexpr uint32_t kNoWrite          = UINT32_MAX;
            constexpr uint32_t kUntracked        = UINT32_MAX;

            // One step from an object to a part of it: a member, an element whose index
            // is a constant, or an element whose index is not.
            struct PathStep
            {
                const clang::FieldDecl* field   = nullptr;
                int64_t                 index   = 0;
                bool                    unknown = false;
            };

            using AccessPath = std::vector<PathStep>;

            bool same_step(const PathStep& left, const PathStep& right)
            {
                if ((left.field != nullptr) || (right.field != nullptr))
                {
                    return left.field == right.field;
                }

                if (left.unknown || right.unknown)
                {
                    return left.unknown && right.unknown;
                }

                return left.index == right.index;
            }

            bool same_path(const AccessPath& left, const AccessPath& right)
            {
                std::size_t index = 0U;

                if (left.size() != right.size())
                {
                    return false;
                }

                for (index = 0U; index < left.size(); ++index)
                {
                    if (!same_step(left[index], right[index]))
                    {
                        return false;
                    }
                }

                return true;
            }

            bool has_unknown(const AccessPath& path)
            {
                return std::any_of(path.begin(), path.end(),
                                   [](const PathStep& step) { return step.unknown; });
            }

            // Whether writing `written` replaces everything `target` holds: the same part
            // or one that encloses it, every index on the way known. An element written
            // at an index nobody can name overwrites nothing anyone can prove.
            bool overwrites(const AccessPath& written, const AccessPath& target)
            {
                std::size_t index = 0U;

                if (has_unknown(written) || (written.size() > target.size()))
                {
                    return false;
                }

                for (index = 0U; index < written.size(); ++index)
                {
                    if (!same_step(written[index], target[index]))
                    {
                        return false;
                    }
                }

                return true;
            }

            // How a finding names the part written: 'p.x', 'a[2]', 'a[...]'. Every part
            // named is one the code that wrote it names: an initialization writes the
            // whole object or nothing.
            std::string path_text(const clang::VarDecl* variable, const AccessPath& path)
            {
                std::string text = variable->getNameAsString();

                for (const PathStep& step : path)
                {
                    if (step.field != nullptr)
                    {
                        text += '.';
                        text += step.field->getNameAsString();
                    }
                    else if (step.unknown)
                    {
                        text += "[...]";
                    }
                    else
                    {
                        text += '[';
                        text += std::to_string(step.index);
                        text += ']';
                    }
                }

                return text;
            }

            // "line 12", "lines 12 and 15", "lines 12, 15 and 20".
            std::string line_list(std::vector<uint32_t> lines)
            {
                std::string text;
                std::size_t index = 0U;

                std::sort(lines.begin(), lines.end());
                lines.erase(std::unique(lines.begin(), lines.end()), lines.end());

                text = (lines.size() == 1U) ? "line " : "lines ";
                for (index = 0U; index < lines.size(); ++index)
                {
                    if (index != 0U)
                    {
                        text += (index + 1U == lines.size()) ? " and " : ", ";
                    }

                    text += std::to_string(lines[index]);
                }

                return text;
            }

            std::string overwrite_message(const std::string& name, uint32_t line)
            {
                return "This overwrites the value written to '" + name + "' on line " +
                       std::to_string(line) +
                       ", which nothing read in between, so that write did no work. A value "
                       "stored in a local object should be one something goes on to use; "
                       "one that is never used usually means a statement is missing or the "
                       "wrong object was written.";
            }

            std::string unused_value_message(const std::string&           name,
                                             const std::vector<uint32_t>& lines, bool destroyed)
            {
                std::string text = "The value written to '" + name +
                                   "' here is never used: on every path from here ";

                if (lines.empty())
                {
                    text += "the object reaches the end of its lifetime, or its own "
                            "declaration again, before anything observes it";
                }
                else if (!destroyed)
                {
                    text += "it is overwritten, on " + line_list(lines) +
                            ", before anything reads it";
                }
                else
                {
                    text += "it is either overwritten before anything reads it, on " +
                            line_list(lines) +
                            ", or reaches the end of its lifetime before anything observes it";
                }

                text += ". Reading a value only to update the same object, or discarding "
                        "it, is not a use of it. A value stored in a local object should be "
                        "one something goes on to use.";

                return text;
            }

            std::string parameter_message(const std::string& name)
            {
                return "This overwrites the value passed for parameter '" + name +
                       "' before anything read it, on every path from the start of the "
                       "function, so the argument a caller supplies is never used. A "
                       "parameter may go unused, but the value it is given should not be "
                       "replaced unread.";
            }

            /*
             *   Whether a constructor -- or anything one of the class's constructors,
             *   default member initializers or subobjects' constructors runs -- can hand
             *   the object's address to somebody else. Such code could later read a value
             *   through that address that this function thinks nothing reads, so an
             *   object of the class is not tracked at all.
             *
             *   A whitelist again: `this` may be used only implicitly, to name a member
             *   that is then read, assigned, or incremented -- the value of that
             *   assignment going nowhere but a read; no member function may be called,
             *   no lambda may capture `this`, and every constructor reached is asked the
             *   same question, a constructor template's specializations among them. A
             *   constructor this unit holds no body for is assumed to publish.
             */
            class Publication
            {
            public:
                Publication(clang::ASTContext&                            context,
                            std::unordered_map<const clang::Decl*, bool>& cache)
                    : context(context), cache(cache)
                {
                }

                bool record_publishes(const clang::CXXRecordDecl* record);
                bool constructor_publishes(const clang::CXXConstructorDecl* constructor);
                bool code_publishes(const clang::Stmt* code);
                bool initialization_publishes(const clang::Expr* init);

                clang::ASTContext& context;

            private:
                std::unordered_map<const clang::Decl*, bool>& cache;
                std::unordered_set<const clang::Decl*>        visiting;
                uint32_t                                      depth = 0U;
            };

            /*
             *   One scan of a constructor's initializers or body, or a default member
             *   initializer, for a use of `this` other than naming a member to read or
             *   write it.
             */
            class ThisScan : public clang::RecursiveASTVisitor<ThisScan>
            {
            public:
                explicit ThisScan(Publication& owner) : owner(owner)
                {
                }

                bool leaks = false;

            public:
                bool VisitCXXThisExpr(clang::CXXThisExpr* expr)
                {
                    if (!expr->isImplicit() || !plain_member_use(expr))
                    {
                        leaks = true;
                    }

                    return !leaks;
                }

                bool VisitCXXMemberCallExpr(clang::CXXMemberCallExpr*)
                {
                    leaks = true;
                    return false;
                }

                bool VisitCXXOperatorCallExpr(clang::CXXOperatorCallExpr* call)
                {
                    if (llvm::isa_and_nonnull<clang::CXXMethodDecl>(call->getDirectCallee()))
                    {
                        leaks = true;
                    }

                    return !leaks;
                }

                bool VisitLambdaExpr(clang::LambdaExpr* lambda)
                {
                    for (const clang::LambdaCapture& capture : lambda->captures())
                    {
                        if (capture.capturesThis())
                        {
                            leaks = true;
                        }
                    }

                    return !leaks;
                }

                bool VisitCXXConstructExpr(clang::CXXConstructExpr* expr)
                {
                    if (owner.constructor_publishes(expr->getConstructor()))
                    {
                        leaks = true;
                    }

                    return !leaks;
                }

                bool VisitCXXInheritedCtorInitExpr(clang::CXXInheritedCtorInitExpr* expr)
                {
                    if (owner.constructor_publishes(expr->getConstructor()))
                    {
                        leaks = true;
                    }

                    return !leaks;
                }

                // A default member initializer the constructor or a braced list runs is
                // not traversed by default: it belongs to the member's declaration.
                bool VisitCXXDefaultInitExpr(clang::CXXDefaultInitExpr* expr)
                {
                    if (owner.code_publishes(expr->getExpr()))
                    {
                        leaks = true;
                    }

                    return !leaks;
                }

            private:
                Publication& owner;

                const clang::Stmt* parent_of(const clang::Stmt* node) const
                {
                    const clang::DynTypedNodeList parents = owner.context.getParents(*node);

                    return (parents.size() == 1U) ? parents[0].get<clang::Stmt>() : nullptr;
                }

                // Whether the lvalue an assignment or a prefix increment of a member
                // yields goes nowhere but a read or a statement of its own -- not into a
                // reference, an address or a call that could keep it.
                bool result_harmless(const clang::Stmt* operation) const
                {
                    const clang::Stmt*             node  = operation;
                    const clang::Stmt*             above = parent_of(node);
                    const clang::ImplicitCastExpr* cast  = nullptr;
                    const clang::BinaryOperator*   comma = nullptr;

                    while ((above != nullptr) && (llvm::isa<clang::ParenExpr>(above) ||
                                                  llvm::isa<clang::FullExpr>(above)))
                    {
                        node  = above;
                        above = parent_of(node);
                    }

                    if (above == nullptr)
                    {
                        return false;
                    }

                    cast  = llvm::dyn_cast<clang::ImplicitCastExpr>(above);
                    comma = llvm::dyn_cast<clang::BinaryOperator>(above);
                    if (cast != nullptr)
                    {
                        return cast->getCastKind() == clang::CK_LValueToRValue;
                    }

                    if (const auto* to_void = llvm::dyn_cast<clang::ExplicitCastExpr>(above))
                    {
                        return to_void->getCastKind() == clang::CK_ToVoid;
                    }

                    if (comma != nullptr)
                    {
                        return (comma->getOpcode() == clang::BO_Comma) &&
                               (comma->getLHS() == node);
                    }

                    return !llvm::isa<clang::Expr>(above) &&
                           !llvm::isa<clang::ReturnStmt>(above);
                }

                // `this->m` read, assigned or incremented, through members and elements.
                bool plain_member_use(const clang::CXXThisExpr* expr) const
                {
                    const clang::Stmt*               node      = expr;
                    const clang::Stmt*               above     = parent_of(node);
                    const clang::MemberExpr*         member    = nullptr;
                    const clang::FieldDecl*          field     = nullptr;
                    const clang::ImplicitCastExpr*   cast      = nullptr;
                    const clang::ArraySubscriptExpr* subscript = nullptr;
                    uint32_t                         steps     = 0U;

                    member = llvm::dyn_cast_or_null<clang::MemberExpr>(above);
                    field  = (member != nullptr)
                                 ? llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl())
                                 : nullptr;
                    if ((field == nullptr) || (member->getBase() != node) ||
                        field->getType()->isReferenceType())
                    {
                        return false;
                    }

                    node = member;
                    for (steps = 0U; steps < kPathLimit; ++steps)
                    {
                        above = parent_of(node);
                        if (above == nullptr)
                        {
                            return false;
                        }

                        if (llvm::isa<clang::ParenExpr>(above))
                        {
                            node = above;
                            continue;
                        }

                        member = llvm::dyn_cast<clang::MemberExpr>(above);
                        if (member != nullptr)
                        {
                            field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                            if ((field == nullptr) || member->isArrow() ||
                                (member->getBase() != node) ||
                                field->getType()->isReferenceType())
                            {
                                return false;
                            }

                            node = member;
                            continue;
                        }

                        cast = llvm::dyn_cast<clang::ImplicitCastExpr>(above);
                        if (cast != nullptr)
                        {
                            if (cast->getCastKind() == clang::CK_LValueToRValue)
                            {
                                return true;
                            }

                            if (cast->getCastKind() == clang::CK_NoOp)
                            {
                                node = above;
                                continue;
                            }

                            if (cast->getCastKind() != clang::CK_ArrayToPointerDecay)
                            {
                                return false;
                            }

                            subscript = llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(
                                parent_of(cast));
                            if ((subscript == nullptr) || (subscript->getBase() != cast))
                            {
                                return false;
                            }

                            node = subscript;
                            continue;
                        }

                        if (const auto* assignment =
                                llvm::dyn_cast<clang::BinaryOperator>(above))
                        {
                            return assignment->isAssignmentOp() &&
                                   (assignment->getLHS() == node) &&
                                   result_harmless(assignment);
                        }

                        if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(above))
                        {
                            return unary->isIncrementDecrementOp() &&
                                   (unary->isPostfix() || result_harmless(unary));
                        }

                        return false;
                    }

                    return false;
                }
            };

            /*
             *   Every constructor an initialization runs -- the one that builds the object,
             *   those that build its members in place inside a braced or parenthesized
             *   list, and those its default member initializers run -- asked whether it
             *   publishes the object. A constructor building a temporary inside the
             *   initializer is asked too: it costs a finding at most.
             */
            class ConstructorsRun : public clang::RecursiveASTVisitor<ConstructorsRun>
            {
            public:
                explicit ConstructorsRun(Publication& owner) : owner(owner)
                {
                }

                bool leaks = false;

            public:
                bool VisitCXXConstructExpr(clang::CXXConstructExpr* expr)
                {
                    leaks = leaks || owner.constructor_publishes(expr->getConstructor());
                    return !leaks;
                }

                bool VisitCXXInheritedCtorInitExpr(clang::CXXInheritedCtorInitExpr* expr)
                {
                    leaks = leaks || owner.constructor_publishes(expr->getConstructor());
                    return !leaks;
                }

                bool VisitCXXDefaultInitExpr(clang::CXXDefaultInitExpr* expr)
                {
                    if (!leaks && (expr->getExpr() != nullptr))
                    {
                        static_cast<void>(TraverseStmt(expr->getExpr()));
                    }

                    return !leaks;
                }

                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

            private:
                Publication& owner;
            };

            bool Publication::code_publishes(const clang::Stmt* code)
            {
                ThisScan scan(*this);

                if (code == nullptr)
                {
                    return false;
                }

                static_cast<void>(scan.TraverseStmt(const_cast<clang::Stmt*>(code)));

                return scan.leaks;
            }

            bool Publication::initialization_publishes(const clang::Expr* init)
            {
                ConstructorsRun run(*this);

                if (init == nullptr)
                {
                    return false;
                }

                static_cast<void>(run.TraverseStmt(const_cast<clang::Expr*>(init)));

                return run.leaks;
            }

            bool
            Publication::constructor_publishes(const clang::CXXConstructorDecl* constructor)
            {
                const clang::FunctionDecl*       definition = nullptr;
                const clang::CXXConstructorDecl* defined    = nullptr;
                bool                             result     = false;

                if ((constructor == nullptr) || constructor->isTrivial() ||
                    constructor->isDeleted())
                {
                    return false;
                }

                // A constructor nothing in this unit defines runs no code here when it is
                // the compiler's: an implicit one is defined wherever it is used. One the
                // project declared and defined elsewhere is unknown.
                if (!constructor->isDefined(definition) || (definition == nullptr))
                {
                    return !constructor->isImplicit();
                }

                defined = llvm::dyn_cast<clang::CXXConstructorDecl>(definition);
                if (defined == nullptr)
                {
                    return true;
                }

                // Already being asked further up: the outer question reads the same code.
                if (visiting.count(defined) != 0U)
                {
                    return false;
                }

                if (depth >= kConstructorLimit)
                {
                    return true;
                }

                static_cast<void>(visiting.insert(defined));
                ++depth;

                for (const clang::CXXCtorInitializer* initializer : defined->inits())
                {
                    if (!result && (initializer->getInit() != nullptr))
                    {
                        result = code_publishes(initializer->getInit());
                    }
                }

                if (!result)
                {
                    result = code_publishes(defined->getBody());
                }

                --depth;
                static_cast<void>(visiting.erase(defined));

                return result;
            }

            bool Publication::record_publishes(const clang::CXXRecordDecl* record)
            {
                const clang::CXXRecordDecl*        inner     = nullptr;
                const clang::FunctionTemplateDecl* templated = nullptr;
                bool                               result    = false;

                if ((record == nullptr) || !record->hasDefinition())
                {
                    return true;
                }

                record = record->getDefinition();

                const auto known = cache.find(record);
                if (known != cache.end())
                {
                    return known->second;
                }

                cache[record] = false; // a class cannot hold itself; this only ends a cycle

                for (const clang::CXXConstructorDecl* constructor : record->ctors())
                {
                    if (!result)
                    {
                        result = constructor_publishes(constructor);
                    }
                }

                // A constructor template is not among the constructors: each of its
                // specializations the unit made is asked.
                for (const clang::Decl* member : record->decls())
                {
                    templated = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                    if (result || (templated == nullptr) ||
                        !llvm::isa<clang::CXXConstructorDecl>(templated->getTemplatedDecl()))
                    {
                        continue;
                    }

                    for (const clang::FunctionDecl* specialization :
                         templated->specializations())
                    {
                        result = result ||
                                 constructor_publishes(
                                     llvm::dyn_cast<clang::CXXConstructorDecl>(specialization));
                    }
                }

                for (const clang::FieldDecl* field : record->fields())
                {
                    if (!result && field->hasInClassInitializer())
                    {
                        result = code_publishes(field->getInClassInitializer());
                    }

                    inner = context.getBaseElementType(field->getType())->getAsCXXRecordDecl();
                    if (!result && (inner != nullptr))
                    {
                        result = record_publishes(inner);
                    }
                }

                for (const clang::CXXBaseSpecifier& base : record->bases())
                {
                    inner = base.getType()->getAsCXXRecordDecl();
                    if (!result)
                    {
                        result = (inner == nullptr) || record_publishes(inner);
                    }
                }

                cache[record] = result;

                return result;
            }

            // Whether an initialization runs a constructor that does work of its own --
            // the object's, a member's built in place by a list, or one a default member
            // initializer the list or the constructor uses runs. The value such an
            // initialization writes may go unobserved: the class may exist for what its
            // constructor does.
            class ConstructorWork : public clang::RecursiveASTVisitor<ConstructorWork>
            {
            public:
                bool found = false;

            public:
                bool VisitCXXConstructExpr(clang::CXXConstructExpr* expr)
                {
                    const clang::CXXConstructorDecl* used = expr->getConstructor();

                    found = found || (used == nullptr) || !used->isTrivial();
                    return !found;
                }

                bool VisitCXXDefaultInitExpr(clang::CXXDefaultInitExpr* expr)
                {
                    if (!found && (expr->getExpr() != nullptr))
                    {
                        static_cast<void>(TraverseStmt(expr->getExpr()));
                    }

                    return !found;
                }

                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }
            };

            bool holds_constructor_work(const clang::Expr* expr)
            {
                ConstructorWork work;

                static_cast<void>(work.TraverseStmt(const_cast<clang::Expr*>(expr)));
                return work.found;
            }

            // Whether an initializer reads the object being built: `this`, written or
            // implied, anywhere in it -- a default member initializer's own expression
            // included.
            class MentionsThis : public clang::RecursiveASTVisitor<MentionsThis>
            {
            public:
                bool found = false;

            public:
                bool VisitCXXThisExpr(clang::CXXThisExpr*)
                {
                    found = true;
                    return false;
                }

                bool VisitCXXDefaultInitExpr(clang::CXXDefaultInitExpr* expr)
                {
                    if (!found && (expr->getExpr() != nullptr))
                    {
                        static_cast<void>(TraverseStmt(expr->getExpr()));
                    }

                    return !found;
                }
            };

            // A throw, or a call that does not return, inside an operand nothing
            // evaluates. Clang's graph builds the operand of noexcept as though it ran,
            // so such a throw ends a block there and everything after it reads as
            // unreachable.
            class UnevaluatedExit : public clang::RecursiveASTVisitor<UnevaluatedExit>
            {
            public:
                bool found = false;

            public:
                bool VisitCXXThrowExpr(clang::CXXThrowExpr*)
                {
                    found = true;
                    return false;
                }

                bool VisitCallExpr(clang::CallExpr* call)
                {
                    const clang::FunctionDecl* callee = call->getDirectCallee();

                    found = (callee != nullptr) && callee->isNoReturn();
                    return !found;
                }

                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }
            };

            // Every variable a function body names anywhere at all -- an unevaluated
            // operand and a lambda's body included. One named nowhere is Rule 0.2.1's
            // subject, not this one's.
            class NamedVariables : public clang::RecursiveASTVisitor<NamedVariables>
            {
            public:
                std::unordered_set<const clang::VarDecl*> named;

            public:
                bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                {
                    if (const auto* variable =
                            llvm::dyn_cast<clang::VarDecl>(reference->getDecl()))
                    {
                        static_cast<void>(named.insert(variable));
                    }

                    return true;
                }
            };

            // What one evaluated mention of a tracked object does to it.
            enum class Access : uint8_t
            {
                None,           // names it and reads nothing of it: a static member through it
                Escape,         // anything not understood: the object is let go
                ReadObserved,   // read, and the value goes on to matter
                ReadOnly,       // read, and the value is discarded or only updates the object
                Kill,           // a part of it given a new value, the result discarded
                KillObserved,   // the same, and the value assigned is read
                Update,         // ++, -- or a compound assignment, the result discarded
                UpdateObserved, // the same, and the new value is read
                UpdateAfter // a postfix ++ or --: the old value is used, the new one is not yet
            };

            // One mention, classified: what it does, to which part, at which element.
            struct Classified
            {
                Access             kind = Access::Escape;
                AccessPath         path;
                const clang::Stmt* site = nullptr; // the graph element it is made at
            };

            // What happens to a tracked object at one point of a block.
            enum class EventKind : uint8_t
            {
                ReadObserved,
                ReadOnly,
                Write,
                Boundary // the object's declaration reached: its lifetime begins again
            };

            // One such happening, in the order the block evaluates it.
            struct Event
            {
                EventKind          kind     = EventKind::ReadObserved;
                uint32_t           variable = 0U;
                uint32_t           target   = 0U; // a write: which of the variable's parts
                uint32_t           write    = kNoWrite; // a write this rule may report
                const clang::Stmt* site     = nullptr;  // the element it is made at
            };

            // A write this rule may report, and where it sits in the graph.
            struct WriteSite
            {
                uint32_t              variable = 0U;
                uint32_t              target   = 0U;
                uint32_t              block    = 0U;
                std::size_t           position = 0U;
                const clang::Stmt*    site     = nullptr;
                clang::SourceLocation where;

                // A value an initialization gave that runs a constructor doing work of
                // its own: overwriting it unread is reported, but its never being
                // observed is not -- the class may exist for what its constructor does.
                bool may_go_unobserved = false;
            };

            // Where a path from a write stands: nothing of the object read yet; read but
            // not observed; or observed by the loop clause and not read.
            enum class Phase : uint8_t
            {
                Unread,
                Read,
                Observed
            };

            // One edge of the graph, and the loops a path along it leaves.
            struct Edge
            {
                uint32_t              to    = 0U;
                uint32_t              index = 0U; // which successor of its block
                std::vector<uint32_t> exits;      // the loops it leaves, not by returning
            };

            // What the paths from one write came to.
            struct WriteOutcome
            {
                bool                            necessary = false;
                bool                            destroyed = false;
                std::vector<const clang::Stmt*> overwrites;
            };

            // A finding of one function, before it is reported or held for agreement.
            struct WriteFinding
            {
                clang::SourceLocation where;
                std::string           message;
            };

            /*
             *   One function: its tracked objects, what each mention of them does, and the
             *   paths from each write along the function's control-flow graph.
             */
            class UnnecessaryWrites
            {
            public:
                UnnecessaryWrites(clang::ASTContext&                            context,
                                  const clang::FunctionDecl*                    function,
                                  std::unordered_map<const clang::Decl*, bool>& publishing)
                    : context(context), sources(context.getSourceManager()), function(function),
                      publication(context, publishing)
                {
                }

                bool collect();
                void analyse(const clang::CFG& graph, std::vector<WriteFinding>& findings);

                bool holds_constexpr_if() const
                {
                    return constexpr_if;
                }

            private:
                clang::ASTContext&          context;
                const clang::SourceManager& sources;
                const clang::FunctionDecl*  function = nullptr;
                Publication                 publication;

                // The walk of the body.
                std::unordered_map<const clang::Stmt*, const clang::Stmt*>        parents;
                std::vector<const clang::DeclRefExpr*>                            references;
                std::vector<const clang::VarDecl*>                                locals;
                std::unordered_map<const clang::VarDecl*, const clang::DeclStmt*> declared_in;
                std::vector<const clang::LambdaExpr*>                             lambdas;
                std::vector<const clang::CXXTryStmt*>                             tries;
                std::vector<const clang::Stmt*>                                   loops;
                std::unordered_map<const clang::Stmt*, uint32_t>                  loop_index;
                std::unordered_set<const clang::VarDecl*>                         named;
                bool unsupported  = false;
                bool constexpr_if = false;

                // The tracked objects.
                std::vector<const clang::VarDecl*>                        variables;
                std::unordered_map<const clang::VarDecl*, uint32_t>       variable_index;
                std::vector<uint8_t>                                      dropped;
                std::vector<std::vector<AccessPath>>                      targets;
                std::unordered_map<const clang::DeclRefExpr*, Classified> classified;
                std::unordered_map<const clang::Stmt*,
                                   std::vector<std::pair<uint32_t, Classified>>>
                                                   at_site;
                std::vector<std::vector<uint32_t>> loop_observers;

                // The graph.
                uint32_t                                block_count = 0U;
                uint32_t                                exit_id     = 0U;
                uint32_t                                entry_id    = 0U;
                std::vector<std::vector<Event>>         events;
                std::vector<std::vector<Edge>>          edges;
                std::vector<WriteSite>                  writes;
                std::vector<uint8_t>                    reachable;
                std::vector<uint8_t>                    can_exit;
                std::vector<uint8_t>                    halting;
                std::vector<uint8_t>                    refined;
                std::set<std::pair<uint32_t, uint32_t>> first_entries;

                void note(const clang::Stmt* node);
                bool descends(const clang::Stmt* node) const;
                bool inside(const clang::Stmt* node, const clang::Stmt* ancestor) const;
                const clang::Stmt* parent_of(const clang::Stmt* node) const;

                uint32_t tracked_index(const clang::Decl* decl) const;
                bool     candidate_variable(const clang::VarDecl* variable);
                bool     candidate_type(clang::QualType type, uint32_t depth);
                bool     plain_record(const clang::CXXRecordDecl* record, uint32_t depth);
                bool     writes_whole(const clang::Expr* init, uint32_t depth) const;
                bool     construction_writes_whole(const clang::CXXConstructExpr* construct,
                                                   uint32_t                       depth) const;
                bool     constructor_writes_whole(const clang::CXXConstructorDecl* constructor,
                                                  uint32_t                         depth) const;
                void     choose_candidates();

                Classified classify(const clang::DeclRefExpr* reference) const;
                Access read_kind(const clang::ImplicitCastExpr* cast,
                                 const clang::VarDecl* variable, const AccessPath& path) const;
                bool   designates(const clang::Expr* expr, const clang::VarDecl* variable,
                                  const AccessPath& path) const;
                bool   discarded(const clang::Stmt* expr) const;
                bool   result_only_read(const clang::Stmt* operation) const;
                bool   step_through_cast(const clang::ImplicitCastExpr* cast) const;

                void classify_references();
                void drop_try_blocks();
                void drop_unsequenced();
                void note_loop_observers();
                bool spans_iterations(uint32_t variable, const clang::Stmt* loop) const;

                uint32_t              target_of(uint32_t variable, const AccessPath& path);
                void                  add_event(uint32_t block, EventKind kind,
                                                const std::pair<uint32_t, Classified>& access,
                                                const clang::Stmt* statement, bool reportable);
                void                  build_events(const clang::CFG& graph);
                void                  build_edges(const clang::CFG& graph);
                void                  find_first_iterations(const clang::CFG& graph);
                bool                  first_test_holds(const clang::ForStmt* loop) const;
                std::vector<uint32_t> loops_of(const clang::CFGBlock* block) const;
                void                  enclosing_loops(const clang::Stmt*     statement,
                                                      std::vector<uint32_t>& into) const;

                WriteOutcome follow(uint32_t variable, uint32_t target, uint32_t block,
                                    std::size_t from) const;
                bool observed_in(uint32_t variable, const std::vector<uint32_t>& exits) const;

                bool     in_system_code(clang::SourceLocation where) const;
                uint32_t line_of(clang::SourceLocation where) const;
            };

            // The index of a tracked object, or kUntracked when a declaration is not one.
            uint32_t UnnecessaryWrites::tracked_index(const clang::Decl* decl) const
            {
                const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(decl);
                const auto  found    = (variable != nullptr) ? variable_index.find(variable)
                                                             : variable_index.end();

                return (found == variable_index.end()) ? kUntracked : found->second;
            }

            const clang::Stmt* UnnecessaryWrites::parent_of(const clang::Stmt* node) const
            {
                const auto found = parents.find(node);

                return (found == parents.end()) ? nullptr : found->second;
            }

            bool UnnecessaryWrites::inside(const clang::Stmt* node,
                                           const clang::Stmt* ancestor) const
            {
                const clang::Stmt* current = node;

                while (current != nullptr)
                {
                    if (current == ancestor)
                    {
                        return true;
                    }

                    current = parent_of(current);
                }

                return false;
            }

            bool UnnecessaryWrites::in_system_code(clang::SourceLocation where) const
            {
                return where.isInvalid() || sources.isInSystemMacro(where) ||
                       sources.isInSystemHeader(sources.getExpansionLoc(where));
            }

            uint32_t UnnecessaryWrites::line_of(clang::SourceLocation where) const
            {
                return sources.getExpansionLineNumber(where);
            }

            // What the walk records of one node, and the constructs that make the whole
            // function one this rule does not read: a jump whose target is a value, the
            // Microsoft and structured-exception extensions, setjmp (longjmp reads every
            // local), coroutines, OpenMP's captured statements, and code the compiler
            // could not build.
            void UnnecessaryWrites::note(const clang::Stmt* node)
            {
                if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(node))
                {
                    references.push_back(reference);
                }
                else if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(node))
                {
                    for (const clang::Decl* decl : declaration->decls())
                    {
                        if (decl->isInvalidDecl())
                        {
                            unsupported = true;
                        }

                        if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(decl))
                        {
                            locals.push_back(variable);
                            declared_in[variable] = declaration;
                        }
                    }
                }
                else if (llvm::isa<clang::MSAsmStmt>(node) ||
                         llvm::isa<clang::SEHTryStmt>(node) ||
                         llvm::isa<clang::SEHExceptStmt>(node) ||
                         llvm::isa<clang::SEHFinallyStmt>(node) ||
                         llvm::isa<clang::SEHLeaveStmt>(node) ||
                         llvm::isa<clang::CapturedStmt>(node) ||
                         llvm::isa<clang::CoroutineBodyStmt>(node) ||
                         llvm::isa<clang::CoreturnStmt>(node) ||
                         llvm::isa<clang::CoroutineSuspendExpr>(node) ||
                         llvm::isa<clang::IndirectGotoStmt>(node) ||
                         llvm::isa<clang::RecoveryExpr>(node) ||
                         llvm::isa<clang::PseudoObjectExpr>(node))
                {
                    unsupported = true;
                }
                else if (const auto* call = llvm::dyn_cast<clang::CallExpr>(node))
                {
                    const clang::FunctionDecl* callee = call->getDirectCallee();
                    if ((callee != nullptr) && callee->getDeclName().isIdentifier() &&
                        callee->getName().contains_insensitive("setjmp"))
                    {
                        unsupported = true;
                    }
                }
                else if (const auto* choice = llvm::dyn_cast<clang::IfStmt>(node))
                {
                    constexpr_if = constexpr_if || choice->isConstexpr();
                }
                else if (llvm::isa<clang::CXXNoexceptExpr>(node) ||
                         llvm::isa<clang::CXXTypeidExpr>(node))
                {
                    UnevaluatedExit exit;
                    static_cast<void>(exit.TraverseStmt(const_cast<clang::Stmt*>(node)));
                    unsupported = exit.found;
                }
                else if (const auto* attempt = llvm::dyn_cast<clang::CXXTryStmt>(node))
                {
                    tries.push_back(attempt);
                }
                else if (const auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(node))
                {
                    lambdas.push_back(lambda);
                }

                if (llvm::isa<clang::ForStmt>(node) || llvm::isa<clang::WhileStmt>(node) ||
                    llvm::isa<clang::DoStmt>(node) || llvm::isa<clang::CXXForRangeStmt>(node))
                {
                    loop_index[node] = static_cast<uint32_t>(loops.size());
                    loops.push_back(node);
                }
            }

            // Whether the walk goes into a node: not an operand nothing evaluates, and
            // not a lambda's body, which is a function of its own.
            bool UnnecessaryWrites::descends(const clang::Stmt* node) const
            {
                if (llvm::isa<clang::UnaryExprOrTypeTraitExpr>(node) ||
                    llvm::isa<clang::CXXNoexceptExpr>(node) ||
                    llvm::isa<clang::RequiresExpr>(node) ||
                    llvm::isa<clang::ConceptSpecializationExpr>(node) ||
                    llvm::isa<clang::GenericSelectionExpr>(node) ||
                    llvm::isa<clang::CXXUuidofExpr>(node))
                {
                    return false;
                }

                if (const auto* type_id = llvm::dyn_cast<clang::CXXTypeidExpr>(node))
                {
                    return type_id->isPotentiallyEvaluated();
                }

                return true;
            }

            bool UnnecessaryWrites::collect()
            {
                std::vector<std::pair<const clang::Stmt*, const clang::Stmt*>> pending;
                std::vector<const clang::Stmt*>                                children;
                const clang::Stmt*                                             node  = nullptr;
                const clang::Stmt*                                             above = nullptr;
                NamedVariables                                                 names;

                pending.emplace_back(function->getBody(), nullptr);
                while (!pending.empty())
                {
                    node  = pending.back().first;
                    above = pending.back().second;
                    pending.pop_back();

                    // A node reached a second way -- an init-capture's initializer is both
                    // the capture's and its variable's -- keeps the parent it was first met
                    // under.
                    if ((node == nullptr) || !parents.emplace(node, above).second)
                    {
                        continue;
                    }

                    note(node);
                    if (unsupported)
                    {
                        return false;
                    }

                    if (!descends(node))
                    {
                        continue;
                    }

                    children.clear();
                    if (const auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(node))
                    {
                        for (const clang::Expr* init : lambda->capture_inits())
                        {
                            children.push_back(init);
                        }
                    }
                    else
                    {
                        for (const clang::Stmt* child : node->children())
                        {
                            children.push_back(child);
                        }
                    }

                    for (auto child = children.rbegin(); child != children.rend(); ++child)
                    {
                        pending.emplace_back(*child, node);
                    }
                }

                static_cast<void>(names.TraverseStmt(function->getBody()));
                named = std::move(names.named);

                choose_candidates();

                return !variables.empty();
            }

            // A class whose every part this rule can follow through '.': no reference
            // member (a write through one lands in another object), no volatile and no
            // union member, at any depth.
            bool UnnecessaryWrites::plain_record(const clang::CXXRecordDecl* record,
                                                 uint32_t                    depth)
            {
                clang::QualType             type;
                const clang::CXXRecordDecl* inner = nullptr;

                if ((record == nullptr) || !record->hasDefinition() || (depth > kPathLimit))
                {
                    return false;
                }

                record = record->getDefinition();
                if (record->isUnion() || record->isLambda() || record->isDependentContext())
                {
                    return false;
                }

                for (const clang::FieldDecl* field : record->fields())
                {
                    type = field->getType();
                    if (type.isNull() || type->isReferenceType() || type->isDependentType())
                    {
                        return false;
                    }

                    type = context.getBaseElementType(type);
                    if (type.isVolatileQualified() || type->isReferenceType())
                    {
                        return false;
                    }

                    inner = type->getAsCXXRecordDecl();
                    if ((inner != nullptr) && !plain_record(inner, depth + 1U))
                    {
                        return false;
                    }
                }

                for (const clang::CXXBaseSpecifier& base : record->bases())
                {
                    inner = base.getType()->getAsCXXRecordDecl();
                    if ((inner == nullptr) || !plain_record(inner, depth + 1U))
                    {
                        return false;
                    }
                }

                return true;
            }

            // A scalar, a constant-size array of tracked types, or a trivially
            // destructible class this rule can follow -- the guideline's first two
            // kinds of object. The standard library's containers are its third and are
            // not tracked: every access to an element is a call.
            bool UnnecessaryWrites::candidate_type(clang::QualType type, uint32_t depth)
            {
                const clang::CXXRecordDecl* record = nullptr;

                if (type.isNull() || (depth > kPathLimit) || type->isDependentType() ||
                    type->isUndeducedType() || type->isReferenceType() ||
                    type.isVolatileQualified() || type->isIncompleteType())
                {
                    return false;
                }

                if (type->isScalarType())
                {
                    return true;
                }

                if (const clang::ConstantArrayType* array =
                        context.getAsConstantArrayType(type))
                {
                    return candidate_type(array->getElementType(), depth + 1U);
                }

                record = type->getAsCXXRecordDecl();
                if ((record == nullptr) ||
                    (type.isDestructedType() != clang::QualType::DK_none))
                {
                    return false;
                }

                return plain_record(record, depth) && !publication.record_publishes(record);
            }

            // A parameter or a local of automatic storage of a tracked type. Not an
            // exception variable, an init-capture, a structured binding's hidden object
            // or a constexpr one; and not one carrying the cleanup attribute, whose
            // function reads the object when its scope ends.
            bool UnnecessaryWrites::candidate_variable(const clang::VarDecl* variable)
            {
                const clang::Expr* init = variable->getInit();

                if (!variable->hasLocalStorage() || variable->isImplicit() ||
                    variable->isInvalidDecl() ||
                    llvm::isa<clang::DecompositionDecl>(variable) ||
                    variable->isExceptionVariable() || variable->isInitCapture() ||
                    variable->isConstexpr() || variable->hasAttr<clang::CleanupAttr>() ||
                    !candidate_type(variable->getType(), 0U))
                {
                    return false;
                }

                // A constant whose value is fixed where it is declared can be used where
                // nothing is evaluated -- an array bound, a template argument, a lambda
                // that does not capture it -- and those uses are not in the body.
                if (variable->getType().isConstQualified() && (init != nullptr) &&
                    !init->isValueDependent() && init->isConstantInitializer(context, false))
                {
                    return false;
                }

                // Every constructor the initialization actually runs is asked as well:
                // the class's own constructors are asked already, but a constructor
                // template's specialization, or a member's built in place, may be one
                // only this initializer names.
                return variable->getType()->isScalarType() ||
                       !publication.initialization_publishes(init);
            }

            /*
             *   Whether an initialization gives every part of the object a value this rule
             *   can show: a scalar's initializer; zeroing; a trivial copy or move; a braced
             *   or parenthesized list every element of which does; a call returning the
             *   object by value; either arm of a conditional when both do; or a constructor
             *   that does work of its own, where its member initializers -- written, or a
             *   default member initializer standing in for one -- give every member and
             *   every base a value in turn. That is one write of the whole object, as the
             *   braces of the guideline's own example are: a part written afterwards
             *   overwrites nothing, and only a write of the whole overwrites it. An
             *   initialization that gives only some parts a value -- a constructor that
             *   leaves a member to its body or uninitialized, default-initialization of a
             *   trivial class -- writes nothing this rule counts.
             */
            bool UnnecessaryWrites::writes_whole(const clang::Expr* init, uint32_t depth) const
            {
                const clang::Expr*             current = init;
                const clang::ExplicitCastExpr* cast    = nullptr;
                const clang::ArrayType*        array   = nullptr;
                clang::QualType                type;

                if ((init == nullptr) || (depth > kWholeLimit))
                {
                    return false;
                }

                // A scalar is written whole by any value: asked before the implicit
                // conversions are stripped, which may leave a function or an array.
                if (!init->getType().isNull() && init->getType()->isScalarType())
                {
                    return true;
                }

                // Through the casts that leave the same object: an explicit constructor
                // call is a functional cast around the construction.
                while (current != nullptr)
                {
                    current = current->IgnoreImplicit()->IgnoreParens();
                    cast    = llvm::dyn_cast<clang::ExplicitCastExpr>(current);
                    if ((cast == nullptr) || cast->getType().isNull() ||
                        !cast->getType()->isRecordType())
                    {
                        break;
                    }

                    if ((cast->getCastKind() != clang::CK_ConstructorConversion) &&
                        (cast->getCastKind() != clang::CK_NoOp))
                    {
                        return cast->getCastKind() == clang::CK_LValueToRValueBitCast;
                    }

                    current = cast->getSubExpr();
                }

                if (current == nullptr)
                {
                    return false;
                }

                type = current->getType();
                if (type.isNull())
                {
                    return false;
                }

                if (type->isScalarType())
                {
                    return true;
                }

                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(current))
                {
                    return construction_writes_whole(construct, depth + 1U);
                }

                if (const auto* inherited =
                        llvm::dyn_cast<clang::CXXInheritedCtorInitExpr>(current))
                {
                    return constructor_writes_whole(inherited->getConstructor(), depth + 1U);
                }

                array = type->getAsArrayTypeUnsafe();

                if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(current))
                {
                    for (const clang::Expr* element : list->inits())
                    {
                        if (!writes_whole(element, depth + 1U))
                        {
                            return false;
                        }
                    }

                    if (list->hasArrayFiller())
                    {
                        return writes_whole(list->getArrayFiller(), depth + 1U);
                    }

                    const auto* sized = llvm::dyn_cast_or_null<clang::ConstantArrayType>(array);
                    return (sized == nullptr) || (sized->getZExtSize() <= list->getNumInits());
                }

                if (const auto* list = llvm::dyn_cast<clang::CXXParenListInitExpr>(current))
                {
                    for (const clang::Expr* element : list->getInitExprs())
                    {
                        if (!writes_whole(element, depth + 1U))
                        {
                            return false;
                        }
                    }

                    if (list->getArrayFiller() != nullptr)
                    {
                        return writes_whole(list->getArrayFiller(), depth + 1U);
                    }

                    const auto* sized = llvm::dyn_cast_or_null<clang::ConstantArrayType>(array);
                    return (sized == nullptr) ||
                           (sized->getZExtSize() <= list->getInitExprs().size());
                }

                if (const auto* standing_in =
                        llvm::dyn_cast<clang::CXXDefaultInitExpr>(current))
                {
                    return writes_whole(standing_in->getExpr(), depth + 1U);
                }

                if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(current))
                {
                    return writes_whole(choice->getTrueExpr(), depth + 1U) &&
                           writes_whole(choice->getFalseExpr(), depth + 1U);
                }

                if (const auto* loop = llvm::dyn_cast<clang::ArrayInitLoopExpr>(current))
                {
                    return writes_whole(loop->getSubExpr(), depth + 1U);
                }

                if (const auto* comma = llvm::dyn_cast<clang::BinaryOperator>(current))
                {
                    return (comma->getOpcode() == clang::BO_Comma) &&
                           writes_whole(comma->getRHS(), depth + 1U);
                }

                return llvm::isa<clang::ImplicitValueInitExpr>(current) ||
                       llvm::isa<clang::CallExpr>(current) ||
                       llvm::isa<clang::StringLiteral>(current) ||
                       llvm::isa<clang::CXXStdInitializerListExpr>(current);
            }

            // A construction: zeroing writes every byte first; any other writes what its
            // constructor gives.
            bool UnnecessaryWrites::construction_writes_whole(
                const clang::CXXConstructExpr* construct, uint32_t depth) const
            {
                if (construct->getConstructor() == nullptr)
                {
                    return false;
                }

                // Before C++17 a temporary is copied into the object, and the copy may be
                // elided: what it writes is what built the temporary, as from C++17 on.
                if (construct->isElidable() && (construct->getNumArgs() >= 1U))
                {
                    return writes_whole(construct->getArg(0), depth + 1U);
                }

                return construct->requiresZeroInitialization() ||
                       constructor_writes_whole(construct->getConstructor(), depth);
            }

            /*
             *   Whether a constructor gives every member and every base of its class a
             *   value: a trivial copy or move does; a trivial default constructor does
             *   not; any other only where its body is empty, no initializer reads the
             *   object being built, and each base and each member -- an unnamed bit-field
             *   aside -- has an initializer, written or implied, that writes it whole. A
             *   delegating constructor writes what the one it delegates to writes. A class
             *   with a virtual base or an anonymous member is not followed.
             */
            bool UnnecessaryWrites::constructor_writes_whole(
                const clang::CXXConstructorDecl* constructor, uint32_t depth) const
            {
                const clang::FunctionDecl*       definition = nullptr;
                const clang::CXXConstructorDecl* defined    = nullptr;
                const clang::CompoundStmt*       body       = nullptr;
                const clang::CXXRecordDecl*      record     = nullptr;
                const clang::CXXCtorInitializer* found      = nullptr;
                MentionsThis                     mentions;

                if ((constructor == nullptr) || (depth > kWholeLimit))
                {
                    return false;
                }

                if (constructor->isTrivial())
                {
                    return !constructor->isDefaultConstructor();
                }

                if (!constructor->isDefined(definition) || (definition == nullptr))
                {
                    return false;
                }

                defined = llvm::dyn_cast<clang::CXXConstructorDecl>(definition);
                body    = (defined != nullptr)
                              ? llvm::dyn_cast_or_null<clang::CompoundStmt>(defined->getBody())
                              : nullptr;
                record  = (defined != nullptr) ? defined->getParent() : nullptr;
                if ((body == nullptr) || !body->body_empty() || (record == nullptr) ||
                    (record->getNumVBases() != 0U))
                {
                    return false;
                }

                for (const clang::CXXCtorInitializer* initializer : defined->inits())
                {
                    if (initializer->getInit() != nullptr)
                    {
                        static_cast<void>(mentions.TraverseStmt(initializer->getInit()));
                    }

                    if (mentions.found)
                    {
                        return false;
                    }

                    if (initializer->isDelegatingInitializer())
                    {
                        return writes_whole(initializer->getInit(), depth + 1U);
                    }
                }

                for (const clang::CXXBaseSpecifier& base : record->bases())
                {
                    found = nullptr;
                    for (const clang::CXXCtorInitializer* initializer : defined->inits())
                    {
                        if (initializer->isBaseInitializer() &&
                            (initializer->getBaseClass() != nullptr) &&
                            context.hasSameUnqualifiedType(
                                clang::QualType(initializer->getBaseClass(), 0U),
                                base.getType()))
                        {
                            found = initializer;
                        }
                    }

                    if ((found == nullptr) || !writes_whole(found->getInit(), depth + 1U))
                    {
                        return false;
                    }
                }

                for (const clang::FieldDecl* field : record->fields())
                {
                    if (field->isUnnamedBitField())
                    {
                        continue;
                    }

                    if (field->isAnonymousStructOrUnion())
                    {
                        return false;
                    }

                    found = nullptr;
                    for (const clang::CXXCtorInitializer* initializer : defined->inits())
                    {
                        if (initializer->isMemberInitializer() &&
                            (initializer->getMember() == field))
                        {
                            found = initializer;
                        }
                    }

                    if ((found == nullptr) || !writes_whole(found->getInit(), depth + 1U))
                    {
                        return false;
                    }
                }

                return true;
            }

            void UnnecessaryWrites::choose_candidates()
            {
                std::unordered_set<const clang::VarDecl*> initialized_from;
                NamedVariables                            names;

                // A constructor's initializers run before its body and are not in the
                // graph; a parameter one of them names is let go.
                if (const auto* constructor =
                        llvm::dyn_cast<clang::CXXConstructorDecl>(function))
                {
                    for (const clang::CXXCtorInitializer* initializer : constructor->inits())
                    {
                        static_cast<void>(names.TraverseStmt(initializer->getInit()));
                    }

                    initialized_from = std::move(names.named);
                }

                const auto consider = [this, &initialized_from](const clang::VarDecl* variable)
                {
                    const bool parameter = llvm::isa<clang::ParmVarDecl>(variable);

                    if ((variable_index.count(variable) != 0U) ||
                        !candidate_variable(variable) ||
                        (initialized_from.count(variable) != 0U))
                    {
                        return;
                    }

                    // A local named nowhere after its declaration is an unused variable,
                    // Rule 0.2.1's subject; reporting its initialization again here would
                    // say the same thing twice.
                    if (!parameter && (named.count(variable) == 0U))
                    {
                        return;
                    }

                    variable_index[variable] = static_cast<uint32_t>(variables.size());
                    variables.push_back(variable);
                    targets.push_back({ AccessPath() });
                };

                for (const clang::ParmVarDecl* parameter : function->parameters())
                {
                    consider(parameter);
                }

                for (const clang::VarDecl* local : locals)
                {
                    consider(local);
                }

                dropped.assign(variables.size(), 0U);
            }

            // The implicit conversions a read passes through without its value going
            // anywhere else: the arithmetic ones.
            bool UnnecessaryWrites::step_through_cast(const clang::ImplicitCastExpr* cast) const
            {
                switch (cast->getCastKind())
                {
                case clang::CK_NoOp:
                case clang::CK_IntegralCast:
                case clang::CK_IntegralToFloating:
                case clang::CK_FloatingToIntegral:
                case clang::CK_FloatingCast:
                case clang::CK_IntegralToBoolean:
                case clang::CK_FloatingToBoolean:
                case clang::CK_BooleanToSignedIntegral:
                    return true;
                default:
                    return false;
                }
            }

            /*
             *   Whether an expression's value is discarded where it stands: a statement
             *   of its own, a for loop's first or third clause, the left operand of a
             *   comma, a cast to void. The last statement of a statement expression is
             *   its value, and is not.
             */
            bool UnnecessaryWrites::discarded(const clang::Stmt* expr) const
            {
                const clang::Stmt* current = expr;
                const clang::Stmt* above   = parent_of(current);

                while ((above != nullptr) && (llvm::isa<clang::ParenExpr>(above) ||
                                              llvm::isa<clang::FullExpr>(above)))
                {
                    current = above;
                    above   = parent_of(current);
                }

                if (above == nullptr)
                {
                    return true;
                }

                if (const auto* block = llvm::dyn_cast<clang::CompoundStmt>(above))
                {
                    const clang::Stmt* outer = parent_of(block);

                    return !(llvm::isa_and_nonnull<clang::StmtExpr>(outer) &&
                             (block->body_back() == current));
                }

                if (const auto* statement = llvm::dyn_cast<clang::IfStmt>(above))
                {
                    return statement->getCond() != current;
                }

                if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(above))
                {
                    return loop->getCond() != current;
                }

                if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(above))
                {
                    return loop->getCond() != current;
                }

                if (const auto* statement = llvm::dyn_cast<clang::SwitchStmt>(above))
                {
                    return statement->getCond() != current;
                }

                if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(above))
                {
                    return loop->getCond() != current;
                }

                if (const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(above))
                {
                    return loop->getBody() == current;
                }

                if (llvm::isa<clang::SwitchCase>(above) || llvm::isa<clang::LabelStmt>(above) ||
                    llvm::isa<clang::AttributedStmt>(above))
                {
                    return true;
                }

                if (const auto* comma = llvm::dyn_cast<clang::BinaryOperator>(above))
                {
                    if (comma->getOpcode() == clang::BO_Comma)
                    {
                        return (comma->getLHS() == current) || discarded(comma);
                    }

                    return false;
                }

                if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(above))
                {
                    return cast->getCastKind() == clang::CK_ToVoid;
                }

                return false;
            }

            /*
             *   Whether the object an assignment, a compound assignment, a prefix
             *   increment or a class's trivial assignment yields -- the object it wrote --
             *   is only read where its value is used: converted to a value, or copied
             *   whole by a trivial copy or assignment, through parentheses and a comma's
             *   right operand. Anything else -- a reference bound to it, its address, an
             *   argument to a reference parameter, a member of it named, either operand
             *   of a conditional -- may keep the object, and lets it go.
             */
            bool UnnecessaryWrites::result_only_read(const clang::Stmt* operation) const
            {
                const clang::Stmt*               current     = operation;
                const clang::Stmt*               above       = parent_of(current);
                const clang::CXXConstructorDecl* constructor = nullptr;
                const clang::CXXMethodDecl*      method      = nullptr;

                while (above != nullptr)
                {
                    if (llvm::isa<clang::ParenExpr>(above) || llvm::isa<clang::FullExpr>(above))
                    {
                        current = above;
                        above   = parent_of(current);
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(above))
                    {
                        if (cast->getCastKind() != clang::CK_NoOp)
                        {
                            return cast->getCastKind() == clang::CK_LValueToRValue;
                        }

                        current = above;
                        above   = parent_of(current);
                        continue;
                    }

                    if (const auto* comma = llvm::dyn_cast<clang::BinaryOperator>(above))
                    {
                        if ((comma->getOpcode() != clang::BO_Comma) ||
                            (comma->getRHS() != current))
                        {
                            return false;
                        }

                        if (discarded(comma))
                        {
                            return true;
                        }

                        current = above;
                        above   = parent_of(current);
                        continue;
                    }

                    if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(above))
                    {
                        constructor = construct->getConstructor();
                        return (constructor != nullptr) && constructor->isTrivial() &&
                               constructor->isCopyOrMoveConstructor() &&
                               (construct->getNumArgs() >= 1U) &&
                               (construct->getArg(0) == current);
                    }

                    if (const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(above))
                    {
                        method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                            call->getDirectCallee());
                        return (call->getOperator() == clang::OO_Equal) &&
                               (call->getNumArgs() == 2U) && (method != nullptr) &&
                               method->isTrivial() &&
                               (method->isCopyAssignmentOperator() ||
                                method->isMoveAssignmentOperator()) &&
                               (call->getArg(1) == current);
                    }

                    return false;
                }

                return false;
            }

            // Whether an expression names exactly `path` of `variable`, every index
            // known: the object a read's value flows back into.
            bool UnnecessaryWrites::designates(const clang::Expr*    expr,
                                               const clang::VarDecl* variable,
                                               const AccessPath&     path) const
            {
                AccessPath                  steps;
                const clang::Expr*          current = expr;
                std::optional<llvm::APSInt> index;
                PathStep                    step;

                while (current != nullptr)
                {
                    current = current->IgnoreParens();

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current))
                    {
                        if ((cast->getCastKind() != clang::CK_NoOp) &&
                            (cast->getCastKind() != clang::CK_ArrayToPointerDecay) &&
                            (cast->getCastKind() != clang::CK_DerivedToBase) &&
                            (cast->getCastKind() != clang::CK_UncheckedDerivedToBase))
                        {
                            return false;
                        }

                        current = cast->getSubExpr();
                        continue;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        step       = PathStep();
                        step.field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                        if (member->isArrow() || (step.field == nullptr))
                        {
                            return false;
                        }

                        steps.push_back(step);
                        current = member->getBase();
                        continue;
                    }

                    if (const auto* subscript =
                            llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        index = const_value(subscript->getIdx(), context);
                        if (!index.has_value() || (index->getSignificantBits() > 63U))
                        {
                            return false;
                        }

                        step       = PathStep();
                        step.index = index->getExtValue();
                        steps.push_back(step);
                        current = subscript->getBase();
                        continue;
                    }

                    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(current))
                    {
                        if (reference->getDecl() != variable)
                        {
                            return false;
                        }

                        std::reverse(steps.begin(), steps.end());

                        return !has_unknown(path) && same_path(steps, path);
                    }

                    return false;
                }

                return false;
            }

            /*
             *   A read, and whether its value goes on to matter. Walking up through the
             *   operators that make one number out of another, it is a read that does
             *   not observe when the number it becomes is stored back into the same part
             *   of the same object by an assignment whose own value is discarded -- `h =
             *   h + 1`, `h ^= h >> 3U` -- or when the read itself is discarded or cast to
             *   void. Everything else observes: a value that reaches a condition, an
             *   index, a call, another object, or anything not listed here.
             */
            Access UnnecessaryWrites::read_kind(const clang::ImplicitCastExpr* cast,
                                                const clang::VarDecl*          variable,
                                                const AccessPath&              path) const
            {
                const clang::Stmt* current = cast;
                const clang::Stmt* above   = nullptr;
                bool               walking = true;

                while (walking)
                {
                    above   = parent_of(current);
                    walking = false;

                    if (above == nullptr)
                    {
                        return Access::ReadObserved;
                    }

                    if (llvm::isa<clang::ParenExpr>(above))
                    {
                        walking = true;
                    }
                    else if (const auto* implicit =
                                 llvm::dyn_cast<clang::ImplicitCastExpr>(above))
                    {
                        walking = step_through_cast(implicit);
                    }
                    else if (const auto* explicit_cast =
                                 llvm::dyn_cast<clang::ExplicitCastExpr>(above))
                    {
                        walking =
                            explicit_cast->getType()->isArithmeticType() &&
                            ((explicit_cast->getCastKind() == clang::CK_NoOp) ||
                             (explicit_cast->getCastKind() == clang::CK_IntegralCast) ||
                             (explicit_cast->getCastKind() == clang::CK_IntegralToFloating) ||
                             (explicit_cast->getCastKind() == clang::CK_FloatingToIntegral) ||
                             (explicit_cast->getCastKind() == clang::CK_FloatingCast) ||
                             (explicit_cast->getCastKind() == clang::CK_IntegralToBoolean) ||
                             (explicit_cast->getCastKind() == clang::CK_FloatingToBoolean));
                    }
                    else if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(above))
                    {
                        switch (binary->getOpcode())
                        {
                        case clang::BO_Add:
                        case clang::BO_Sub:
                            walking = binary->getType()->isArithmeticType() ||
                                      binary->getType()->isPointerType();
                            break;
                        case clang::BO_Mul:
                        case clang::BO_And:
                        case clang::BO_Or:
                        case clang::BO_Xor:
                        case clang::BO_LT:
                        case clang::BO_GT:
                        case clang::BO_LE:
                        case clang::BO_GE:
                        case clang::BO_EQ:
                        case clang::BO_NE:
                            walking = binary->getType()->isArithmeticType();
                            break;
                        case clang::BO_Shl:
                        case clang::BO_Shr:
                        case clang::BO_Div:
                        case clang::BO_Rem:
                            walking = binary->getLHS() == current;
                            break;
                        default:
                            break;
                        }
                    }
                    else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(above))
                    {
                        walking = (unary->getOpcode() == clang::UO_Minus) ||
                                  (unary->getOpcode() == clang::UO_Plus) ||
                                  (unary->getOpcode() == clang::UO_Not) ||
                                  (unary->getOpcode() == clang::UO_LNot);
                    }

                    if (walking)
                    {
                        current = above;
                    }
                }

                if (const auto* assignment = llvm::dyn_cast<clang::BinaryOperator>(above))
                {
                    if (assignment->isAssignmentOp() && (assignment->getRHS() == current) &&
                        designates(assignment->getLHS(), variable, path) &&
                        discarded(assignment))
                    {
                        return Access::ReadOnly;
                    }
                }

                if (current == cast)
                {
                    if (const auto* to_void = llvm::dyn_cast<clang::ExplicitCastExpr>(above))
                    {
                        if (to_void->getCastKind() == clang::CK_ToVoid)
                        {
                            return Access::ReadOnly;
                        }
                    }

                    if (discarded(cast))
                    {
                        return Access::ReadOnly;
                    }
                }

                return Access::ReadObserved;
            }

            /*
             *   What one evaluated mention of a tracked object does to it. Up through
             *   parentheses, member steps that name a data member, subscripts of the
             *   array itself and the casts that change nothing, to the first node that
             *   uses what is named -- and that node must be one of the list below, or the
             *   object is let go. An assignment, a compound assignment or a prefix
             *   increment whose value is used yields the object itself, and is on the
             *   list only where that value is read (result_only_read); a postfix one
             *   yields the value it had, which is read and observed, and the value it
             *   writes is followed as any other (R302-D13).
             */
            Classified UnnecessaryWrites::classify(const clang::DeclRefExpr* reference) const
            {
                Classified         result;
                const auto*        variable = llvm::cast<clang::VarDecl>(reference->getDecl());
                const clang::Stmt* current  = reference;
                const clang::Stmt* above    = nullptr;
                const clang::ArraySubscriptExpr* subscript = nullptr;
                const clang::ValueDecl*          named     = nullptr;
                bool                             to_base   = false;
                std::optional<llvm::APSInt>      index;
                PathStep                         step;

                result.site = reference;

                while (true)
                {
                    above = parent_of(current);
                    if (above == nullptr)
                    {
                        return result;
                    }

                    if (llvm::isa<clang::ParenExpr>(above))
                    {
                        current = above;
                        continue;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(above))
                    {
                        named = member->getMemberDecl();
                        if ((member->getBase() != current) || member->isArrow())
                        {
                            return result;
                        }

                        // A static member or an enumerator reached through the object
                        // evaluates the object and reads nothing of it.
                        if (llvm::isa<clang::VarDecl>(named) ||
                            llvm::isa<clang::EnumConstantDecl>(named))
                        {
                            result.kind = Access::None;
                            return result;
                        }

                        to_base    = false;
                        step       = PathStep();
                        step.field = llvm::dyn_cast<clang::FieldDecl>(named);
                        if ((step.field == nullptr) ||
                            step.field->getType()->isReferenceType() ||
                            (result.path.size() >= kPathLimit))
                        {
                            return result;
                        }

                        result.path.push_back(step);
                        current = above;
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(above))
                    {
                        // A base's member is named through the base: its field says which.
                        // What the base as a whole is given is not followed (to_base).
                        if ((cast->getCastKind() == clang::CK_DerivedToBase) ||
                            (cast->getCastKind() == clang::CK_UncheckedDerivedToBase))
                        {
                            to_base = true;
                            current = above;
                            continue;
                        }

                        if (cast->getCastKind() == clang::CK_NoOp)
                        {
                            current = above;
                            continue;
                        }

                        if (cast->getCastKind() == clang::CK_LValueToRValue)
                        {
                            result.kind = read_kind(cast, variable, result.path);
                            return result;
                        }

                        if (cast->getCastKind() != clang::CK_ArrayToPointerDecay)
                        {
                            return result;
                        }

                        // An array's decay is how a subscript reaches an element; anywhere
                        // else it is the array becoming a pointer somebody may use.
                        subscript =
                            llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(parent_of(cast));
                        if ((subscript == nullptr) || (subscript->getBase() != cast) ||
                            (result.path.size() >= kPathLimit))
                        {
                            return result;
                        }

                        step  = PathStep();
                        index = const_value(subscript->getIdx(), context);
                        if (index.has_value() && (index->getSignificantBits() <= 63U))
                        {
                            step.index = index->getExtValue();
                        }
                        else
                        {
                            step.unknown = true;
                        }

                        result.path.push_back(step);
                        current = subscript;
                        continue;
                    }

                    break;
                }

                // `current` is the glvalue naming the object, or a part of it.
                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(above))
                {
                    if (!unary->isIncrementDecrementOp())
                    {
                        return result;
                    }

                    result.site = unary;
                    if (discarded(unary))
                    {
                        result.kind = Access::Update;
                    }
                    else if (unary->isPostfix())
                    {
                        result.kind = Access::UpdateAfter;
                    }
                    else if (result_only_read(unary))
                    {
                        result.kind = Access::UpdateObserved;
                    }

                    return result;
                }

                if (const auto* compound = llvm::dyn_cast<clang::CompoundAssignOperator>(above))
                {
                    if (compound->getLHS() != current)
                    {
                        return result;
                    }

                    result.site = compound;
                    if (discarded(compound))
                    {
                        result.kind = Access::Update;
                    }
                    else if (result_only_read(compound))
                    {
                        result.kind = Access::UpdateObserved;
                    }

                    return result;
                }

                if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(above))
                {
                    if ((binary->getOpcode() == clang::BO_Assign) &&
                        (binary->getLHS() == current))
                    {
                        result.site = binary;
                        if (discarded(binary))
                        {
                            result.kind = Access::Kill;
                        }
                        else if (result_only_read(binary))
                        {
                            result.kind = Access::KillObserved;
                        }
                    }
                    else if ((binary->getOpcode() == clang::BO_Comma) &&
                             (binary->getLHS() == current))
                    {
                        // A mention discarded on the left of a comma is a read, as a
                        // statement of its own is: the guideline's own table says so.
                        result.kind = Access::ReadOnly;
                    }

                    return result;
                }

                // A class's own assignment, when it is trivial: a copy of every byte and
                // nothing else. A defaulted one that is not trivial runs the members' own.
                if (const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(above))
                {
                    const auto* method =
                        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call->getDirectCallee());

                    if ((call->getOperator() == clang::OO_Equal) &&
                        (call->getNumArgs() == 2U) && (method != nullptr) &&
                        method->isTrivial() &&
                        (method->isCopyAssignmentOperator() ||
                         method->isMoveAssignmentOperator()))
                    {
                        // A base's assignment reached on the object writes the base and
                        // leaves the rest: no part this rule names.
                        if ((call->getArg(0) == current) && !to_base)
                        {
                            result.site = call;
                            if (discarded(call))
                            {
                                result.kind = Access::Kill;
                            }
                            else if (result_only_read(call))
                            {
                                result.kind = Access::KillObserved;
                            }
                        }
                        else if (call->getArg(1) == current)
                        {
                            result.kind = Access::ReadObserved;
                        }
                    }

                    return result;
                }

                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(above))
                {
                    const clang::CXXConstructorDecl* constructor = construct->getConstructor();

                    if ((constructor != nullptr) && constructor->isTrivial() &&
                        constructor->isCopyOrMoveConstructor() &&
                        (construct->getNumArgs() >= 1U) && (construct->getArg(0) == current))
                    {
                        result.kind = Access::ReadObserved;
                    }

                    return result;
                }

                if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(above))
                {
                    if (cast->getCastKind() == clang::CK_ToVoid)
                    {
                        result.kind = Access::ReadOnly;
                    }

                    return result;
                }

                if (!llvm::isa<clang::Expr>(above) && discarded(current))
                {
                    result.kind = Access::ReadOnly;
                }

                return result;
            }

            void UnnecessaryWrites::classify_references()
            {
                Classified classification;
                uint32_t   tracked = kUntracked;

                for (const clang::DeclRefExpr* reference : references)
                {
                    tracked = tracked_index(reference->getDecl());
                    if (tracked == kUntracked)
                    {
                        continue;
                    }

                    classification = classify(reference);
                    if (classification.kind == Access::Escape)
                    {
                        dropped[tracked] = 1U;
                    }

                    classified[reference] = classification;
                    if ((classification.kind != Access::None) &&
                        (classification.kind != Access::Escape))
                    {
                        at_site[classification.site].emplace_back(tracked, classification);
                    }
                }

                // A capture by reference, written or implied: the lambda may read the
                // object whenever it is called.
                for (const clang::LambdaExpr* lambda : lambdas)
                {
                    for (const clang::LambdaCapture& capture : lambda->captures())
                    {
                        if (!capture.capturesVariable() ||
                            (capture.getCaptureKind() != clang::LCK_ByRef))
                        {
                            continue;
                        }

                        tracked = tracked_index(capture.getCapturedVar());
                        if (tracked != kUntracked)
                        {
                            dropped[tracked] = 1U;
                        }
                    }
                }
            }

            /*
             *   The graph has no edge from a call that throws to the handler that catches
             *   it, so a value set before such a call and read in the handler would look
             *   unread. An object mentioned in a handler, or declared outside a try block
             *   and mentioned inside it, is let go.
             */
            void UnnecessaryWrites::drop_try_blocks()
            {
                uint32_t handler = 0U;
                uint32_t tracked = kUntracked;

                std::unordered_map<const clang::VarDecl*,
                                   const clang::DeclStmt*>::const_iterator declared;

                for (const clang::CXXTryStmt* attempt : tries)
                {
                    for (const clang::DeclRefExpr* reference : references)
                    {
                        tracked = tracked_index(reference->getDecl());
                        if ((tracked == kUntracked) || !inside(reference, attempt))
                        {
                            continue;
                        }

                        for (handler = 0U; handler < attempt->getNumHandlers(); ++handler)
                        {
                            if (inside(reference, attempt->getHandler(handler)))
                            {
                                dropped[tracked] = 1U;
                            }
                        }

                        declared = declared_in.find(variables[tracked]);
                        if (inside(reference, attempt->getTryBlock()) &&
                            ((declared == declared_in.end()) ||
                             !inside(declared->second, attempt->getTryBlock())))
                        {
                            dropped[tracked] = 1U;
                        }
                    }
                }
            }

            /*
             *   The graph lists one order for operands the language does not order -- a
             *   call's arguments, the operands of most built-in operators -- and, for an
             *   overloaded assignment, the opposite of the order C++17 gives. A tracked
             *   object written in one such operand and mentioned in another is let go.
             */
            void UnnecessaryWrites::drop_unsequenced()
            {
                std::unordered_map<uint32_t, std::vector<const clang::DeclRefExpr*>> mentions;
                std::unordered_set<const clang::Stmt*>                               chain;
                const clang::Stmt* node    = nullptr;
                Access             kind    = Access::None;
                bool               written = false;

                for (const auto& entry : classified)
                {
                    mentions[variable_index.at(
                                 llvm::cast<clang::VarDecl>(entry.first->getDecl()))]
                        .push_back(entry.first);
                }

                for (const auto& entry : mentions)
                {
                    if (dropped[entry.first] != 0U)
                    {
                        continue;
                    }

                    for (const clang::DeclRefExpr* write : entry.second)
                    {
                        kind    = classified.at(write).kind;
                        written = (kind == Access::Kill) || (kind == Access::KillObserved) ||
                                  (kind == Access::Update) ||
                                  (kind == Access::UpdateObserved) ||
                                  (kind == Access::UpdateAfter);
                        if (!written || (dropped[entry.first] != 0U))
                        {
                            continue;
                        }

                        chain.clear();
                        for (node = write; node != nullptr; node = parent_of(node))
                        {
                            static_cast<void>(chain.insert(node));
                        }

                        for (const clang::DeclRefExpr* other : entry.second)
                        {
                            if (other == write)
                            {
                                continue;
                            }

                            node = other;
                            while ((node != nullptr) && (chain.count(node) == 0U))
                            {
                                node = parent_of(node);
                            }

                            if (node == nullptr)
                            {
                                continue;
                            }

                            if (llvm::isa<clang::CallExpr>(node) ||
                                llvm::isa<clang::CXXConstructExpr>(node) ||
                                llvm::isa<clang::CXXNewExpr>(node))
                            {
                                dropped[entry.first] = 1U;
                            }
                            else if (const auto* binary =
                                         llvm::dyn_cast<clang::BinaryOperator>(node))
                            {
                                if (!binary->isAssignmentOp() && !binary->isLogicalOp() &&
                                    (binary->getOpcode() != clang::BO_Comma) &&
                                    (binary->getOpcode() != clang::BO_Shl) &&
                                    (binary->getOpcode() != clang::BO_Shr))
                                {
                                    dropped[entry.first] = 1U;
                                }
                            }
                        }
                    }
                }
            }

            // Whether an object lives across the iterations of a loop: declared outside
            // it, or in a for statement's own first clause, which runs once.
            bool UnnecessaryWrites::spans_iterations(uint32_t           variable,
                                                     const clang::Stmt* loop) const
            {
                const auto declared = declared_in.find(variables[variable]);

                if (declared == declared_in.end())
                {
                    return true; // a parameter
                }

                if (const auto* counted = llvm::dyn_cast<clang::ForStmt>(loop))
                {
                    if (counted->getInit() == declared->second)
                    {
                        return true;
                    }
                }

                if (const auto* ranged = llvm::dyn_cast<clang::CXXForRangeStmt>(loop))
                {
                    if (ranged->getInit() == declared->second)
                    {
                        return true;
                    }
                }

                return !inside(declared->second, loop);
            }

            // The loop clause's second half: which objects each loop observes.
            void UnnecessaryWrites::note_loop_observers()
            {
                const clang::Stmt*                   node     = nullptr;
                uint32_t                             variable = 0U;
                decltype(loop_index)::const_iterator loop;

                loop_observers.assign(loops.size(), {});

                for (const auto& entry : classified)
                {
                    if ((entry.second.kind != Access::ReadObserved) &&
                        (entry.second.kind != Access::KillObserved) &&
                        (entry.second.kind != Access::UpdateObserved) &&
                        (entry.second.kind != Access::UpdateAfter))
                    {
                        continue;
                    }

                    variable =
                        variable_index.at(llvm::cast<clang::VarDecl>(entry.first->getDecl()));
                    for (node = entry.first; node != nullptr; node = parent_of(node))
                    {
                        loop = loop_index.find(node);
                        if ((loop != loop_index.end()) && spans_iterations(variable, node))
                        {
                            loop_observers[loop->second].push_back(variable);
                        }
                    }
                }

                for (std::vector<uint32_t>& observers : loop_observers)
                {
                    std::sort(observers.begin(), observers.end());
                    observers.erase(std::unique(observers.begin(), observers.end()),
                                    observers.end());
                }
            }

            uint32_t UnnecessaryWrites::target_of(uint32_t variable, const AccessPath& path)
            {
                std::vector<AccessPath>& known = targets[variable];
                std::size_t              index = 0U;

                for (index = 0U; index < known.size(); ++index)
                {
                    if (same_path(known[index], path))
                    {
                        return static_cast<uint32_t>(index);
                    }
                }

                known.push_back(path);
                return static_cast<uint32_t>(known.size() - 1U);
            }

            // One event of an access at a graph element; a write this rule may report is
            // recorded with where it sits.
            void UnnecessaryWrites::add_event(uint32_t block, EventKind kind,
                                              const std::pair<uint32_t, Classified>& access,
                                              const clang::Stmt* statement, bool reportable)
            {
                Event     event;
                WriteSite write;

                event.kind     = kind;
                event.variable = access.first;
                event.site     = statement;
                if (kind == EventKind::Write)
                {
                    event.target = target_of(access.first, access.second.path);
                    if (reportable)
                    {
                        write.variable = access.first;
                        write.target   = event.target;
                        write.block    = block;
                        write.position = events[block].size();
                        write.site     = statement;
                        write.where    = statement->getBeginLoc();
                        event.write    = static_cast<uint32_t>(writes.size());
                        writes.push_back(write);
                    }
                }

                events[block].push_back(event);
            }

            /*
             *   Every access as events in the graph, in its order, and the check in both
             *   directions: an access no element holds, an element no access answers for,
             *   or one element met twice lets the object go.
             */
            void UnnecessaryWrites::build_events(const clang::CFG& graph)
            {
                std::unordered_map<const clang::Stmt*, uint32_t>    seen_sites;
                std::unordered_map<const clang::VarDecl*, uint32_t> seen_declarations;
                std::optional<clang::CFGStmt>                       element_statement;
                const clang::Stmt*                                  statement = nullptr;
                const clang::VarDecl*                               variable  = nullptr;
                const clang::Expr*                                  init      = nullptr;
                uint32_t                                            id        = 0U;
                uint32_t                                            tracked   = kUntracked;
                decltype(at_site)::const_iterator                   accesses;
                decltype(seen_sites)::const_iterator                count;
                Event                                               event;
                WriteSite                                           write;

                events.assign(block_count, {});

                for (const clang::CFGBlock* block : graph)
                {
                    id = block->getBlockID();
                    for (const clang::CFGElement& element : *block)
                    {
                        element_statement = element.getAs<clang::CFGStmt>();
                        if (!element_statement.has_value())
                        {
                            continue;
                        }

                        statement = element_statement->getStmt();
                        if (const auto* declaration =
                                llvm::dyn_cast<clang::DeclStmt>(statement))
                        {
                            for (const clang::Decl* decl : declaration->decls())
                            {
                                tracked = tracked_index(decl);
                                if (tracked == kUntracked)
                                {
                                    continue;
                                }

                                variable = variables[tracked];
                                ++seen_declarations[variable];

                                event          = Event();
                                event.kind     = EventKind::Boundary;
                                event.variable = tracked;
                                event.site     = declaration;
                                events[id].push_back(event);

                                init = variable->getInit();
                                if ((init == nullptr) || !writes_whole(init, 0U))
                                {
                                    continue;
                                }

                                write          = WriteSite();
                                write.variable = tracked;
                                write.target   = target_of(tracked, AccessPath());
                                write.block    = id;
                                write.position = events[id].size();
                                write.site     = declaration;
                                write.where    = variable->getLocation();
                                write.may_go_unobserved =
                                    !variable->getType()->isScalarType() &&
                                    holds_constructor_work(init);

                                event          = Event();
                                event.kind     = EventKind::Write;
                                event.variable = tracked;
                                event.target   = write.target;
                                event.site     = declaration;
                                event.write    = static_cast<uint32_t>(writes.size());
                                writes.push_back(write);
                                events[id].push_back(event);
                            }

                            continue;
                        }

                        if (const auto* reference =
                                llvm::dyn_cast<clang::DeclRefExpr>(statement))
                        {
                            tracked = tracked_index(reference->getDecl());
                            if ((tracked != kUntracked) && (classified.count(reference) == 0U))
                            {
                                dropped[tracked] = 1U;
                            }
                        }

                        accesses = at_site.find(statement);
                        if (accesses == at_site.end())
                        {
                            continue;
                        }

                        ++seen_sites[statement];
                        for (const auto& access : accesses->second)
                        {
                            switch (access.second.kind)
                            {
                            case Access::ReadObserved:
                                add_event(id, EventKind::ReadObserved, access, statement,
                                          false);
                                break;
                            case Access::ReadOnly:
                                add_event(id, EventKind::ReadOnly, access, statement, false);
                                break;
                            case Access::Kill:
                                add_event(id, EventKind::Write, access, statement, true);
                                break;
                            case Access::KillObserved:
                                add_event(id, EventKind::Write, access, statement, false);
                                add_event(id, EventKind::ReadObserved, access, statement,
                                          false);
                                break;
                            case Access::Update:
                                add_event(id, EventKind::ReadOnly, access, statement, false);
                                add_event(id, EventKind::Write, access, statement, true);
                                break;
                            case Access::UpdateObserved:
                                add_event(id, EventKind::ReadObserved, access, statement,
                                          false);
                                add_event(id, EventKind::Write, access, statement, false);
                                add_event(id, EventKind::ReadObserved, access, statement,
                                          false);
                                break;
                            case Access::UpdateAfter:
                                add_event(id, EventKind::ReadObserved, access, statement,
                                          false);
                                add_event(id, EventKind::Write, access, statement, true);
                                break;
                            default:
                                break;
                            }
                        }
                    }
                }

                for (const auto& site : at_site)
                {
                    count = seen_sites.find(site.first);
                    if ((count == seen_sites.end()) || (count->second != 1U))
                    {
                        for (const auto& access : site.second)
                        {
                            dropped[access.first] = 1U;
                        }
                    }
                }

                for (const auto& declaration : seen_declarations)
                {
                    if (declaration.second != 1U)
                    {
                        dropped[variable_index.at(declaration.first)] = 1U;
                    }
                }
            }

            // Every loop a statement is in, itself included.
            void UnnecessaryWrites::enclosing_loops(const clang::Stmt*     statement,
                                                    std::vector<uint32_t>& into) const
            {
                const clang::Stmt*                   node = statement;
                decltype(loop_index)::const_iterator loop;

                // A declaration statement the graph made for one of several declarators
                // is not in the tree; the one that holds the declaration is.
                if (const auto* declaration =
                        llvm::dyn_cast_or_null<clang::DeclStmt>(statement))
                {
                    if ((parents.count(declaration) == 0U) &&
                        (declaration->decl_begin() != declaration->decl_end()))
                    {
                        const auto* variable =
                            llvm::dyn_cast<clang::VarDecl>(*declaration->decl_begin());
                        const auto held = (variable != nullptr) ? declared_in.find(variable)
                                                                : declared_in.end();
                        node            = (held != declared_in.end()) ? held->second : nullptr;
                    }
                }

                if ((node == nullptr) || (parents.count(node) == 0U))
                {
                    return;
                }

                while (node != nullptr)
                {
                    loop = loop_index.find(node);
                    if (loop != loop_index.end())
                    {
                        into.push_back(loop->second);
                    }

                    node = parent_of(node);
                }
            }

            // Whether a block ends the function by a return, a throw or a call that does
            // not return -- leaving whatever loops it is in without reaching their end.
            bool leaves_function(const clang::CFGBlock* block)
            {
                std::optional<clang::CFGStmt> element_statement;

                if (block->hasNoReturnElement())
                {
                    return true;
                }

                for (const clang::CFGElement& element : *block)
                {
                    element_statement = element.getAs<clang::CFGStmt>();
                    if (element_statement.has_value() &&
                        (llvm::isa<clang::ReturnStmt>(element_statement->getStmt()) ||
                         llvm::isa<clang::CXXThrowExpr>(element_statement->getStmt())))
                    {
                        return true;
                    }
                }

                return false;
            }

            /*
             *   Whether a block ends in a call that does not return and unwinds nothing:
             *   exit, abort and their kin, a builtin that stops the program, or a function
             *   that is noexcept as well as noreturn. The program ends there, or the path
             *   cannot happen, and the object is never destroyed -- so by the letter a
             *   value reaching such a call is neither destroyed nor overwritten unread. A
             *   function that does not return and may throw does unwind, and destroys it.
             */
            bool halts_without_unwinding(const clang::CFGBlock* block)
            {
                std::optional<clang::CFGStmt>     element_statement;
                const clang::CallExpr*            call   = nullptr;
                const clang::FunctionDecl*        callee = nullptr;
                const clang::FunctionProtoType*   proto  = nullptr;
                clang::ExceptionSpecificationType kind   = clang::EST_None;
                llvm::StringRef                   name;

                if (!block->hasNoReturnElement())
                {
                    return false;
                }

                for (const clang::CFGElement& element : *block)
                {
                    element_statement = element.getAs<clang::CFGStmt>();
                    call   = element_statement.has_value()
                                 ? llvm::dyn_cast<clang::CallExpr>(element_statement->getStmt())
                                 : nullptr;
                    callee = (call != nullptr) ? call->getDirectCallee() : nullptr;
                    if ((callee == nullptr) || !callee->isNoReturn())
                    {
                        continue;
                    }

                    name = callee->getDeclName().isIdentifier() ? callee->getName() : "";
                    if ((callee->getBuiltinID() != 0U) && !name.contains("longjmp"))
                    {
                        return true;
                    }

                    if (((name == "exit") || (name == "_Exit") || (name == "_exit") ||
                         (name == "quick_exit") || (name == "abort") ||
                         (name == "terminate")) &&
                        (callee->isInStdNamespace() || callee->isExternC() ||
                         callee->getDeclContext()->getRedeclContext()->isTranslationUnit()))
                    {
                        return true;
                    }

                    proto = callee->getType()->getAs<clang::FunctionProtoType>();
                    kind = (proto != nullptr) ? proto->getExceptionSpecType() : clang::EST_None;
                    if ((proto != nullptr) && (kind != clang::EST_Unevaluated) &&
                        (kind != clang::EST_Uninstantiated) && proto->isNothrow())
                    {
                        return true;
                    }
                }

                return false;
            }

            // The loops a block is in, judged by what it holds; a block that holds
            // nothing is in none, which can only add a loop's exit where there is none
            // -- an observation, never a finding.
            std::vector<uint32_t>
            UnnecessaryWrites::loops_of(const clang::CFGBlock* block) const
            {
                std::vector<uint32_t>         found;
                std::optional<clang::CFGStmt> element_statement;

                for (const clang::CFGElement& element : *block)
                {
                    element_statement = element.getAs<clang::CFGStmt>();
                    if (element_statement.has_value())
                    {
                        enclosing_loops(element_statement->getStmt(), found);
                    }
                }

                enclosing_loops(block->getTerminatorStmt(), found);
                enclosing_loops(block->getLabel(), found);
                enclosing_loops(block->getLoopTarget(), found);

                std::sort(found.begin(), found.end());
                found.erase(std::unique(found.begin(), found.end()), found.end());

                return found;
            }

            void UnnecessaryWrites::build_edges(const clang::CFG& graph)
            {
                std::vector<std::vector<uint32_t>>  membership(block_count);
                std::vector<const clang::CFGBlock*> by_id(block_count, nullptr);
                std::vector<const clang::CFGBlock*> pending;
                const clang::CFGBlock*              next  = nullptr;
                uint32_t                            index = 0U;
                Edge                                edge;

                halting.assign(block_count, 0U);
                for (const clang::CFGBlock* block : graph)
                {
                    membership[block->getBlockID()] = loops_of(block);
                    by_id[block->getBlockID()]      = block;
                    halting[block->getBlockID()]    = halts_without_unwinding(block) ? 1U : 0U;
                }

                edges.assign(block_count, {});
                for (const clang::CFGBlock* block : graph)
                {
                    index = 0U;
                    for (const clang::CFGBlock::AdjacentBlock& adjacent : block->succs())
                    {
                        next = (adjacent.getReachableBlock() != nullptr)
                                   ? adjacent.getReachableBlock()
                                   : adjacent.getPossiblyUnreachableBlock();
                        if (next != nullptr)
                        {
                            edge       = Edge();
                            edge.to    = next->getBlockID();
                            edge.index = index;

                            // Leaving a loop other than by leaving the function is reaching
                            // the end of that iteration statement -- a loop's own end that
                            // falls into the function's end among them; a return, a throw
                            // or a call that does not return is not.
                            if ((edge.to != exit_id) || !leaves_function(block))
                            {
                                std::set_difference(membership[block->getBlockID()].begin(),
                                                    membership[block->getBlockID()].end(),
                                                    membership[edge.to].begin(),
                                                    membership[edge.to].end(),
                                                    std::back_inserter(edge.exits));
                            }

                            edges[block->getBlockID()].push_back(edge);
                        }

                        ++index;
                    }
                }

                // The blocks from which the function can still be left: a region with
                // none -- a loop nothing breaks out of -- is where a path can go on for
                // ever.
                std::vector<std::vector<uint32_t>> predecessors(block_count);
                for (index = 0U; index < block_count; ++index)
                {
                    for (const Edge& out : edges[index])
                    {
                        predecessors[out.to].push_back(index);
                    }
                }

                std::vector<uint32_t> backwards;
                can_exit.assign(block_count, 0U);
                can_exit[exit_id] = 1U;
                backwards.push_back(exit_id);
                while (!backwards.empty())
                {
                    index = backwards.back();
                    backwards.pop_back();
                    for (const uint32_t before : predecessors[index])
                    {
                        if (can_exit[before] == 0U)
                        {
                            can_exit[before] = 1U;
                            backwards.push_back(before);
                        }
                    }
                }

                reachable.assign(block_count, 0U);
                reachable[entry_id] = 1U;
                pending.push_back(&graph.getEntry());
                while (!pending.empty())
                {
                    next = pending.back();
                    pending.pop_back();
                    for (const Edge& out : edges[next->getBlockID()])
                    {
                        if ((reachable[out.to] == 0U) && (by_id[out.to] != nullptr))
                        {
                            reachable[out.to] = 1U;
                            pending.push_back(by_id[out.to]);
                        }
                    }
                }
            }

            /*
             *   `for ( int32_t i = 0; i < 10; ++i )`: whether the first test holds, so
             *   that the loop is known to be entered. Decided in the type the comparison
             *   is made in -- the counter's first value converted as the comparison
             *   converts it -- and only for a counter of integer type declared by the
             *   loop's own first clause and compared with a constant.
             */
            bool UnnecessaryWrites::first_test_holds(const clang::ForStmt* loop) const
            {
                const auto* init = llvm::dyn_cast_or_null<clang::DeclStmt>(loop->getInit());
                const clang::VarDecl*        counter = nullptr;
                const clang::BinaryOperator* test    = nullptr;
                const clang::Expr*           bound   = nullptr;
                bool                         on_left = false;
                std::optional<llvm::APSInt>  start;
                std::optional<llvm::APSInt>  limit;
                clang::QualType              compared;
                uint64_t                     width = 0U;

                if ((init == nullptr) || !init->isSingleDecl() || (loop->getCond() == nullptr))
                {
                    return false;
                }

                counter = llvm::dyn_cast<clang::VarDecl>(init->getSingleDecl());
                if ((counter == nullptr) || (counter->getInit() == nullptr) ||
                    counter->getType().isVolatileQualified() ||
                    !counter->getType()->isIntegerType() ||
                    counter->getType()->isBooleanType() || counter->getType()->isEnumeralType())
                {
                    return false;
                }

                test = llvm::dyn_cast<clang::BinaryOperator>(loop->getCond()->IgnoreParens());
                if ((test == nullptr) || !test->isComparisonOp())
                {
                    return false;
                }

                const auto* left =
                    llvm::dyn_cast<clang::DeclRefExpr>(test->getLHS()->IgnoreParenImpCasts());
                const auto* right =
                    llvm::dyn_cast<clang::DeclRefExpr>(test->getRHS()->IgnoreParenImpCasts());
                if ((left != nullptr) && (left->getDecl() == counter))
                {
                    on_left = true;
                    bound   = test->getRHS();
                }
                else if ((right != nullptr) && (right->getDecl() == counter))
                {
                    bound = test->getLHS();
                }
                else
                {
                    return false;
                }

                compared = test->getLHS()->getType().getCanonicalType().getUnqualifiedType();
                if (compared.isNull() || !compared->isIntegerType() ||
                    (compared !=
                     test->getRHS()->getType().getCanonicalType().getUnqualifiedType()))
                {
                    return false;
                }

                width = type_width(compared, context);
                start = const_value(counter->getInit(), context);
                limit = const_value(bound, context);
                if ((width == 0U) || !start.has_value() || !limit.has_value())
                {
                    return false;
                }

                // The counter's value converted to the comparison's type: extended by its
                // own signedness, then read in that type's.
                *start = start->extOrTrunc(static_cast<uint32_t>(width));
                start->setIsSigned(compared->isSignedIntegerType());
                *limit = limit->extOrTrunc(static_cast<uint32_t>(width));
                limit->setIsSigned(compared->isSignedIntegerType());

                const llvm::APSInt& first  = on_left ? *start : *limit;
                const llvm::APSInt& second = on_left ? *limit : *start;

                switch (test->getOpcode())
                {
                case clang::BO_LT:
                    return first < second;
                case clang::BO_GT:
                    return first > second;
                case clang::BO_LE:
                    return first <= second;
                case clang::BO_GE:
                    return first >= second;
                case clang::BO_EQ:
                    return first == second;
                case clang::BO_NE:
                    return first != second;
                default:
                    return false;
                }
            }

            // The condition blocks of the for loops whose first test holds, and the one
            // edge into each that comes from the loop's first clause.
            void UnnecessaryWrites::find_first_iterations(const clang::CFG& graph)
            {
                std::optional<clang::CFGStmt> last;
                const clang::CFGBlock*        before      = nullptr;
                const clang::ForStmt*         loop        = nullptr;
                const clang::Decl*            counter     = nullptr;
                const clang::DeclStmt*        declaration = nullptr;

                refined.assign(block_count, 0U);

                for (const clang::CFGBlock* block : graph)
                {
                    loop = llvm::dyn_cast_or_null<clang::ForStmt>(block->getTerminatorStmt());
                    if ((loop == nullptr) || (block->succ_size() != 2U) ||
                        !first_test_holds(loop))
                    {
                        continue;
                    }

                    counter = llvm::cast<clang::DeclStmt>(loop->getInit())->getSingleDecl();

                    for (const clang::CFGBlock::AdjacentBlock& adjacent : block->preds())
                    {
                        before = (adjacent.getReachableBlock() != nullptr)
                                     ? adjacent.getReachableBlock()
                                     : adjacent.getPossiblyUnreachableBlock();
                        if ((before == nullptr) || (before->succ_size() != 1U) ||
                            before->empty())
                        {
                            continue;
                        }

                        last        = before->back().getAs<clang::CFGStmt>();
                        declaration = last.has_value()
                                          ? llvm::dyn_cast<clang::DeclStmt>(last->getStmt())
                                          : nullptr;
                        if ((declaration != nullptr) && declaration->isSingleDecl() &&
                            (declaration->getSingleDecl() == counter))
                        {
                            refined[block->getBlockID()] = 1U;
                            static_cast<void>(first_entries.emplace(before->getBlockID(),
                                                                    block->getBlockID()));
                        }
                    }
                }
            }

            bool UnnecessaryWrites::observed_in(uint32_t                     variable,
                                                const std::vector<uint32_t>& exits) const
            {
                for (const uint32_t loop : exits)
                {
                    if (std::binary_search(loop_observers[loop].begin(),
                                           loop_observers[loop].end(), variable))
                    {
                        return true;
                    }
                }

                return false;
            }

            /*
             *   Every path from a write, until each settles. A node is a block entered in a
             *   phase, and for a counted loop's condition, whether it was entered from the
             *   loop's first clause. A path that settles nowhere -- one that goes round a
             *   cycle for ever, ends in a block with nowhere to go, or stops the program
             *   without unwinding it -- never destroys the object and never overwrites it,
             *   so it makes the write necessary.
             */
            WriteOutcome UnnecessaryWrites::follow(uint32_t variable, uint32_t target,
                                                   uint32_t block, std::size_t from) const
            {
                struct Visit
                {
                    uint32_t    node  = 0U;
                    uint32_t    block = 0U;
                    std::size_t from  = 0U;
                    Phase       phase = Phase::Unread;
                    bool        first = false;
                    bool        start = false;
                };

                WriteOutcome                               outcome;
                std::vector<uint8_t>                       queued(block_count * 6U, 0U);
                std::vector<uint8_t>                       crossed(block_count * 6U, 0U);
                std::vector<std::pair<uint32_t, uint32_t>> links;
                std::vector<Visit>                         work;
                std::vector<uint32_t>                      incoming(block_count * 6U, 0U);
                std::vector<uint32_t>                      ready;
                Visit                                      visit;
                Visit                                      next;
                Phase                                      phase     = Phase::Unread;
                bool                                       settled   = false;
                std::size_t                                index     = 0U;
                uint32_t                                   remaining = 0U;
                uint32_t                                   current   = 0U;
                const std::vector<Event>*                  list      = nullptr;
                const Event*                               event     = nullptr;
                const AccessPath&                          part = targets[variable][target];

                std::vector<std::pair<uint32_t, uint32_t>>::const_iterator link;

                const auto node_of = [](uint32_t at, Phase in, bool first)
                { return ((at * 3U) + static_cast<uint32_t>(in)) * 2U + (first ? 1U : 0U); };

                visit.block = block;
                visit.from  = from;
                visit.start = true;
                work.push_back(visit);

                while (!work.empty())
                {
                    visit = work.back();
                    work.pop_back();
                    phase   = visit.phase;
                    settled = false;

                    list = &events[visit.block];
                    for (index = visit.from; (index < list->size()) && !settled; ++index)
                    {
                        event = &(*list)[index];
                        if (event->variable != variable)
                        {
                            continue;
                        }

                        switch (event->kind)
                        {
                        case EventKind::ReadObserved:
                            outcome.necessary = true;
                            return outcome;
                        case EventKind::ReadOnly:
                            if (phase == Phase::Observed)
                            {
                                outcome.necessary = true;
                                return outcome;
                            }
                            phase = Phase::Read;
                            break;
                        case EventKind::Write:
                            if ((phase != Phase::Read) &&
                                overwrites(targets[variable][event->target], part))
                            {
                                if (std::find(outcome.overwrites.begin(),
                                              outcome.overwrites.end(),
                                              event->site) == outcome.overwrites.end())
                                {
                                    outcome.overwrites.push_back(event->site);
                                }

                                settled = true;
                            }
                            break;
                        case EventKind::Boundary:
                            if (phase == Phase::Observed)
                            {
                                outcome.necessary = true;
                                return outcome;
                            }
                            outcome.destroyed = true;
                            settled           = true;
                            break;
                        }
                    }

                    if (settled)
                    {
                        continue;
                    }

                    // The program stops here without destroying the object: by the letter
                    // the write is neither destroyed nor overwritten on this path.
                    if (halting[visit.block] != 0U)
                    {
                        outcome.necessary = true;
                        return outcome;
                    }

                    if (visit.block == exit_id)
                    {
                        if (phase == Phase::Observed)
                        {
                            outcome.necessary = true;
                            return outcome;
                        }

                        outcome.destroyed = true;
                        continue;
                    }

                    // Crossed without settling, in a region the function cannot be left
                    // from: a cycle of such blocks is a path that goes on for ever. A loop
                    // that can be left is taken to be left -- its iterations are counted
                    // in values the graph does not hold, and a counter of one never read
                    // is what the guideline's own example reports.
                    if (!visit.start && (can_exit[visit.block] == 0U))
                    {
                        crossed[visit.node] = 1U;
                    }

                    if (edges[visit.block].empty())
                    {
                        outcome.necessary = true; // nowhere to go: it never ends
                        return outcome;
                    }

                    for (const Edge& edge : edges[visit.block])
                    {
                        if (visit.first && (edge.index != 0U))
                        {
                            continue; // the first test holds: the body is entered
                        }

                        next       = Visit();
                        next.block = edge.to;
                        next.phase = phase;
                        if (observed_in(variable, edge.exits))
                        {
                            if (phase == Phase::Read)
                            {
                                outcome.necessary = true;
                                return outcome;
                            }

                            next.phase = Phase::Observed;
                        }

                        next.first = (refined[edge.to] != 0U) &&
                                     (first_entries.count({ visit.block, edge.to }) != 0U);
                        next.node  = node_of(edge.to, next.phase, next.first);

                        if (!visit.start)
                        {
                            links.emplace_back(visit.node, next.node);
                        }

                        if (queued[next.node] == 0U)
                        {
                            queued[next.node] = 1U;
                            work.push_back(next);
                        }
                    }
                }

                // A cycle among the blocks crossed without settling, none of which can
                // reach the end of the function, is a path that never settles.
                for (const auto& crossing : links)
                {
                    if ((crossed[crossing.first] != 0U) && (crossed[crossing.second] != 0U))
                    {
                        ++incoming[crossing.second];
                    }
                }

                for (index = 0U; index < crossed.size(); ++index)
                {
                    if (crossed[index] != 0U)
                    {
                        ++remaining;
                        if (incoming[index] == 0U)
                        {
                            ready.push_back(static_cast<uint32_t>(index));
                        }
                    }
                }

                std::sort(links.begin(), links.end());
                while (!ready.empty())
                {
                    current = ready.back();
                    ready.pop_back();
                    --remaining;

                    link = std::lower_bound(links.cbegin(), links.cend(),
                                            std::make_pair(current, uint32_t{ 0U }));
                    for (; (link != links.cend()) && (link->first == current); ++link)
                    {
                        if ((crossed[link->second] != 0U) && (--incoming[link->second] == 0U))
                        {
                            ready.push_back(link->second);
                        }
                    }
                }

                outcome.necessary = remaining != 0U;

                return outcome;
            }

            void UnnecessaryWrites::analyse(const clang::CFG&          graph,
                                            std::vector<WriteFinding>& findings)
            {
                WriteOutcome                    outcome;
                std::vector<uint32_t>           lines;
                std::vector<const clang::Stmt*> sites;
                std::string                     name;
                clang::SourceLocation           where;
                uint32_t                        tracked = kUntracked;

                classify_references();
                drop_try_blocks();
                drop_unsequenced();

                block_count = graph.getNumBlockIDs();
                entry_id    = graph.getEntry().getBlockID();
                exit_id     = graph.getExit().getBlockID();

                build_events(graph);
                if (std::all_of(dropped.begin(), dropped.end(),
                                [](uint8_t gone) { return gone != 0U; }))
                {
                    return;
                }

                note_loop_observers();
                build_edges(graph);
                find_first_iterations(graph);

                for (const WriteSite& write : writes)
                {
                    if ((dropped[write.variable] != 0U) || (reachable[write.block] == 0U) ||
                        in_system_code(write.where))
                    {
                        continue;
                    }

                    outcome =
                        follow(write.variable, write.target, write.block, write.position + 1U);
                    if (outcome.necessary || (outcome.overwrites.empty() && !outcome.destroyed))
                    {
                        continue;
                    }

                    // [[maybe_unused]] says the object may go unobserved: the half of the
                    // rule about a value nothing observes is not asked of it, the half about
                    // a value overwritten unread still is.
                    if (outcome.destroyed &&
                        (write.may_go_unobserved ||
                         variables[write.variable]->hasAttr<clang::UnusedAttr>()))
                    {
                        continue;
                    }

                    name = path_text(variables[write.variable],
                                     targets[write.variable][write.target]);

                    // Overwritten unread, and at one place: reported where it is
                    // overwritten, which is the line that shows the value was lost.
                    if (!outcome.destroyed && (outcome.overwrites.size() == 1U) &&
                        (outcome.overwrites.front() != write.site))
                    {
                        where = outcome.overwrites.front()->getBeginLoc();
                        if (!in_system_code(where))
                        {
                            findings.push_back(WriteFinding{
                                where, overwrite_message(name, line_of(write.where)) });
                        }

                        continue;
                    }

                    lines.clear();
                    for (const clang::Stmt* site : outcome.overwrites)
                    {
                        lines.push_back(line_of(site->getBeginLoc()));
                    }

                    findings.push_back(WriteFinding{
                        write.where, unused_value_message(name, lines, outcome.destroyed) });
                }

                // The value a caller passes may go unobserved; one that every path
                // overwrites before reading it is reported where it is overwritten.
                for (const clang::ParmVarDecl* parameter : function->parameters())
                {
                    tracked = tracked_index(parameter);
                    if ((tracked == kUntracked) || (dropped[tracked] != 0U))
                    {
                        continue;
                    }

                    outcome = follow(tracked, 0U, entry_id, 0U);
                    if (outcome.necessary || outcome.destroyed || outcome.overwrites.empty())
                    {
                        continue;
                    }

                    sites = outcome.overwrites;
                    std::sort(sites.begin(), sites.end(),
                              [this](const clang::Stmt* left, const clang::Stmt* right)
                              {
                                  return sources.isBeforeInTranslationUnit(
                                      left->getBeginLoc(), right->getBeginLoc());
                              });

                    for (const clang::Stmt* site : sites)
                    {
                        where = site->getBeginLoc();
                        if (!in_system_code(where))
                        {
                            findings.push_back(WriteFinding{
                                where, parameter_message(parameter->getNameAsString()) });
                        }
                    }
                }
            }
        } // namespace

        /*
         *   R302 · MISRA C++:2023 Rule 0.1.1 — a value should not be written to a local
         *   object unless something can go on to use it.
         *
         *   Asked of every definition the traversal reaches and of every lambda's body,
         *   once each. A unit holding an error is not asked at all: the compiler drops
         *   what it cannot build, a use with it, and in C++ an error in a class template
         *   can cost a function a use with no diagnostic of its own -- the answer this
         *   rule gives is about an absence, as Rules 0.2.1 and 0.2.2 are, and stands down
         *   where they do (75.4).
         *
         *   Code the compiler generated from a template is held back until the traversal
         *   is over: a finding there is reported, at the pattern's place, only where every
         *   instantiation of that template the unit made found it and the pattern holds no
         *   constexpr if (report_unnecessary_write_patterns). Generated code with no
         *   pattern to agree with is not reported at all.
         */
        void RuleVisitor::check_unnecessary_writes(clang::FunctionDecl* function)
        {
            const clang::SourceManager& sources = context.getSourceManager();
            std::vector<WriteFinding>   findings;
            std::set<std::pair<clang::SourceLocation::UIntTy, std::string>> mine;
            const clang::FunctionDecl*                                      pattern = nullptr;
            const clang::CFG*                                               graph   = nullptr;
            clang::AnalysisDeclContext*                                     flow    = nullptr;
            std::pair<clang::SourceLocation, uint32_t>*                     slot    = nullptr;

            if (!is_cpp || (function == nullptr) || !function->isThisDeclarationADefinition() ||
                (function->getBody() == nullptr) ||
                llvm::cast<clang::DeclContext>(function)->isDependentContext() ||
                function->isDefaulted() ||
                llvm::isa<clang::CoroutineBodyStmt>(function->getBody()) ||
                sources.isInSystemHeader(sources.getExpansionLoc(function->getLocation())) ||
                !diagnostics.errors.empty())
            {
                return;
            }

            if (!written_functions.insert(function).second)
            {
                return;
            }

            UnnecessaryWrites analysis(context, function, write_publishing);
            if (analysis.collect())
            {
                flow  = analysis_for(function);
                graph = (flow != nullptr) ? flow->getCFG() : nullptr;
                if (graph != nullptr)
                {
                    analysis.analyse(*graph, findings);
                }
            }

            if (!in_generated_code())
            {
                for (const WriteFinding& finding : findings)
                {
                    reporter.report("R302", finding.where, finding.message);
                }

                return;
            }

            pattern = function->getTemplateInstantiationPattern();
            if (pattern == nullptr)
            {
                return;
            }

            const auto known = write_pattern_index.find(pattern);
            if (known == write_pattern_index.end())
            {
                write_pattern_index[pattern] = write_patterns.size();
                write_patterns.emplace_back();
            }

            WritePatternFindings& entry = write_patterns[write_pattern_index.at(pattern)];

            ++entry.instantiations;
            entry.constexpr_if = entry.constexpr_if || analysis.holds_constexpr_if();

            for (const WriteFinding& finding : findings)
            {
                if (mine.emplace(finding.where.getRawEncoding(), finding.message).second)
                {
                    slot = &entry.findings[{ finding.where.getRawEncoding(), finding.message }];
                    slot->first = finding.where;
                    ++slot->second;
                }
            }
        }

        void RuleVisitor::report_unnecessary_write_patterns()
        {
            for (const WritePatternFindings& entry : write_patterns)
            {
                if (entry.constexpr_if)
                {
                    continue;
                }

                for (const auto& finding : entry.findings)
                {
                    if (finding.second.second == entry.instantiations)
                    {
                        reporter.report("R302", finding.second.first, finding.first.second);
                    }
                }
            }
        }
    } // namespace detail
} // namespace envy_ast
