/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_special.cpp
* Description: MISRA C++:2023 Rule 15.0.1 (R415) — a class must provide a
*              coherent set of special member functions.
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

#include <string>

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Stmt.h>
#include <clang/Basic/Specifiers.h>
#include <llvm/Support/Casting.h>

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            std::string empty_destructor_message()
            {
                return "this destructor is written out but does nothing. A destructor "
                       "with a body is what tells the rule the class manages a resource, "
                       "and one that manages nothing has said so misleadingly — it also "
                       "suppresses the move operations the compiler would otherwise "
                       "provide. Write '= default' instead, which says the same thing to "
                       "a reader and a different thing to the language.";
            }

            std::string missing_destructor_message(const char* which)
            {
                return std::string("this class writes its own ") + which +
                       ", so it is doing something the compiler could not do for it — "
                       "and yet leaves the destructor to the compiler. Whatever the "
                       "copy or move is looking after has to be released as well; if "
                       "there is genuinely nothing to release, the operation probably "
                       "does not need writing either.";
            }

            std::string public_base_message(const std::string& name)
            {
                return "'" + name +
                       "' is used here as a public base, and it can be deleted through a "
                       "pointer to it without running the derived destructor — its own "
                       "destructor is public and not virtual. Either give it a public "
                       "virtual destructor and make it unmovable, so deletion through the "
                       "base is correct, or make the destructor protected, so nobody "
                       "outside the hierarchy can attempt it.";
            }

            std::string category_message(const char* have, const char* lack)
            {
                return std::string("this class is ") + have + " but not " + lack +
                       ", which is not one of the three combinations the rule permits. A "
                       "type is unmovable, move-only or copy-enabled, and a copyable type "
                       "is always movable — anything else means an object can be created "
                       "one way and not the other, which no caller expects.";
            }

            // The standard's own word, and the hinge of the rule: user-provided and not
            // defaulted. '= default' and '= delete' are declared but not customized, and
            // an implicit member is neither.
            bool is_customized(const clang::FunctionDecl* member)
            {
                return (member != nullptr) && member->isUserProvided() &&
                       !member->isDefaulted() && !member->isDeleted();
            }

            // Whether a destructor's body does anything at all.
            //
            // "At least one statement that is neither a compound statement nor a null
            // statement" — so nested braces and stray semicolons do not count, which the
            // standard's example makes a point of by nesting an empty block containing
            // only ';' and calling it still empty.
            bool body_does_something(const clang::Stmt* body)
            {
                const auto* block = llvm::dyn_cast_or_null<clang::CompoundStmt>(body);
                if (block == nullptr)
                {
                    return body != nullptr; // a function-try-block, or something else
                }

                for (const clang::Stmt* statement : block->body())
                {
                    if (statement == nullptr)
                    {
                        continue;
                    }

                    if (llvm::isa<clang::NullStmt>(statement))
                    {
                        continue;
                    }

                    if (llvm::isa<clang::CompoundStmt>(statement))
                    {
                        if (body_does_something(statement))
                        {
                            return true;
                        }
                        continue;
                    }

                    return true;
                }

                return false;
            }
        } // namespace

        // The copy or move member of a given kind that the class declares, or nullptr.
        const clang::CXXMethodDecl*
        RuleVisitor::declared_special_member(const clang::CXXRecordDecl* record,
                                             SpecialMemberKind           kind)
        {
            const clang::CXXConstructorDecl* constructor = nullptr;

            for (const clang::CXXConstructorDecl* candidate : record->ctors())
            {
                constructor = candidate;
                if (constructor->isImplicit())
                {
                    continue;
                }

                if ((kind == SpecialMemberKind::CopyConstructor) &&
                    constructor->isCopyConstructor())
                {
                    return constructor;
                }

                if ((kind == SpecialMemberKind::MoveConstructor) &&
                    constructor->isMoveConstructor())
                {
                    return constructor;
                }
            }

            if ((kind == SpecialMemberKind::CopyConstructor) ||
                (kind == SpecialMemberKind::MoveConstructor))
            {
                return nullptr;
            }

            for (const clang::CXXMethodDecl* method : record->methods())
            {
                if (method->isImplicit())
                {
                    continue;
                }

                if ((kind == SpecialMemberKind::CopyAssignment) &&
                    method->isCopyAssignmentOperator())
                {
                    return method;
                }

                if ((kind == SpecialMemberKind::MoveAssignment) &&
                    method->isMoveAssignmentOperator())
                {
                    return method;
                }
            }

            return nullptr;
        }

        // R415 · MISRA C++:2023 Rule 15.0.1 — special member functions shall be provided
        // appropriately.
        //
        // Four requirement groups, of which three are answered from declarations here.
        // A class must satisfy every group that applies to it, so the checks are
        // independent and a class can breach more than one.
        void RuleVisitor::check_special_member_coherence(const clang::CXXRecordDecl* record)
        {
            if (!analysing_cpp() || !record->isThisDeclarationADefinition() ||
                record->isLambda() || in_template_instantiation())
            {
                return;
            }

            check_customized_destructor(record);
            check_special_member_categories(record);
            check_public_base_destructor(record);
        }

        // Two requirements about the destructor, which are two sides of the same idea:
        // a destructor with a body is how a class says it manages a resource, so an
        // empty one says it misleadingly, and a class that customizes a copy or move
        // must customize the destructor too.
        void RuleVisitor::check_customized_destructor(const clang::CXXRecordDecl* record)
        {
            const clang::CXXDestructorDecl* destructor = record->getDestructor();

            if (is_customized(destructor) && destructor->isThisDeclarationADefinition() &&
                !body_does_something(destructor->getBody()))
            {
                reporter.report("R415", destructor->getLocation(), empty_destructor_message());
            }

            // A customized copy or move operation obliges a customized destructor.
            static const struct
            {
                SpecialMemberKind kind;
                const char*       name;
            } OPERATIONS[] = { { SpecialMemberKind::CopyConstructor, "copy constructor" },
                               { SpecialMemberKind::MoveConstructor, "move constructor" },
                               { SpecialMemberKind::CopyAssignment, "copy assignment" },
                               { SpecialMemberKind::MoveAssignment, "move assignment" } };

            if (is_customized(destructor))
            {
                return; // the obligation is already met
            }

            for (const auto& operation : OPERATIONS)
            {
                const clang::CXXMethodDecl* member =
                    declared_special_member(record, operation.kind);

                if (is_customized(member))
                {
                    reporter.report("R415", member->getLocation(),
                                    missing_destructor_message(operation.name));
                    return; // one finding per class: the fix is the same for all of them
                }
            }
        }

        // The copyability and movability categories — a class is unmovable, move-only or
        // copy-enabled, and nothing else.
        //
        // Deciding std::is_copy_constructible_v in general wants the trait machinery Sema
        // has and an AST consumer does not, so only the mismatches the *declarations*
        // settle are reported. Both of these are unambiguous: an explicitly deleted
        // member cannot be used whatever the rest of the class looks like, and an
        // explicitly declared one that is not deleted can.
        void RuleVisitor::check_special_member_categories(const clang::CXXRecordDecl* record)
        {
            const clang::CXXMethodDecl* copy_constructor =
                declared_special_member(record, SpecialMemberKind::CopyConstructor);
            const clang::CXXMethodDecl* move_constructor =
                declared_special_member(record, SpecialMemberKind::MoveConstructor);
            const clang::CXXMethodDecl* copy_assignment =
                declared_special_member(record, SpecialMemberKind::CopyAssignment);

            const bool copies = (copy_constructor != nullptr) && !copy_constructor->isDeleted();
            const bool moves  = (move_constructor != nullptr) && !move_constructor->isDeleted();
            const bool refuses_moving =
                (move_constructor != nullptr) && move_constructor->isDeleted();
            const bool refuses_copying =
                (copy_constructor != nullptr) && copy_constructor->isDeleted();

            // Copy-constructible but not move-constructible. Every category that allows
            // copying requires moving, so this is in none of them — the standard's own
            // NonMovable.
            if (copies && refuses_moving)
            {
                reporter.report("R415", record->getLocation(),
                                category_message("copy-constructible", "move-constructible"));
                return;
            }

            // Copy-assignable but not copy-constructible. Only the copy-enabled category
            // permits copy assignment, and it requires copy construction.
            if ((copy_assignment != nullptr) && !copy_assignment->isDeleted() &&
                refuses_copying && !moves)
            {
                reporter.report("R415", record->getLocation(),
                                category_message("copy-assignable", "copy-constructible"));
            }
        }

        // A class used as a public base must be safe to delete through, or impossible to
        // delete through: either an unmovable class with a public virtual destructor, or
        // a class with a protected non-virtual destructor.
        //
        // Only the clear-cut failure is reported — a public, non-virtual destructor,
        // which satisfies neither. Where the destructor is public and virtual the
        // remaining question is whether the base is unmovable, which is the category
        // computation this file does not attempt; silence there is the safe direction.
        //
        // An aggregate is excepted by name, so that a tag or mix-in type can still be
        // inherited from for the empty base optimization.
        void RuleVisitor::check_public_base_destructor(const clang::CXXRecordDecl* record)
        {
            const clang::CXXRecordDecl*     base       = nullptr;
            const clang::CXXDestructorDecl* destructor = nullptr;

            for (const clang::CXXBaseSpecifier& specifier : record->bases())
            {
                if (specifier.getAccessSpecifier() != clang::AS_public)
                {
                    continue;
                }

                base = specifier.getType()->getAsCXXRecordDecl();
                if ((base == nullptr) || !base->hasDefinition() || base->isAggregate())
                {
                    continue;
                }

                destructor = base->getDestructor();
                if (destructor == nullptr)
                {
                    continue; // no destructor to reason about
                }

                if (destructor->isVirtual() || (destructor->getAccess() == clang::AS_protected))
                {
                    continue;
                }

                // Reported at the derived class, because that is where the decision to
                // inherit was made and where a reader can act on it.
                reporter.report("R415", specifier.getBeginLoc(),
                                public_base_message(base->getNameAsString()));
            }
        }
    } // namespace detail
} // namespace envy_ast
