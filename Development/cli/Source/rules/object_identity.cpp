/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: object_identity.cpp
* Description: Whether two lvalues written in one expression designate the same
*              object, decided from how they are written.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "object_identity.hpp"

#include <optional>

#include <clang/AST/Decl.h>
#include <clang/AST/ExprCXX.h>
#include <llvm/ADT/APSInt.h>

#include "const_eval.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // What the comparison looks through: parentheses, and the conversions the
            // language inserts -- an array decaying to a pointer, a pointer read before
            // it is followed, an index widened before it is used. None of them changes
            // which object is designated.
            const clang::Expr* strip(const clang::Expr* expr)
            {
                return (expr == nullptr) ? nullptr : expr->IgnoreParenImpCasts();
            }

            // A member that is an object: a field, or a static data member named
            // through an object. A member function is not.
            bool is_object_member(const clang::MemberExpr* member)
            {
                const clang::ValueDecl* declared = member->getMemberDecl();

                return llvm::isa<clang::FieldDecl>(declared) ||
                       llvm::isa<clang::VarDecl>(declared);
            }

            // The value of an index, where it is a constant.
            std::optional<llvm::APSInt> constant_index(const clang::Expr* index,
                                                       clang::ASTContext& context)
            {
                std::optional<llvm::APSInt> value = const_value(index, context);
                if (value.has_value())
                {
                    value->setIsSigned(true);
                }

                return value;
            }

            // Two indices select the same element when both are the same constant, or
            // both read the same object; a constant against an object is undecided and
            // answers no.
            bool same_index(const clang::Expr* first, const clang::Expr* second,
                            clang::ASTContext& context)
            {
                const std::optional<llvm::APSInt> first_value = constant_index(first, context);
                const std::optional<llvm::APSInt> second_value =
                    constant_index(second, context);

                if (first_value.has_value() || second_value.has_value())
                {
                    return first_value.has_value() && second_value.has_value() &&
                           llvm::APSInt::isSameValue(*first_value, *second_value);
                }

                return same_lvalue(first, second, context);
            }
        } // namespace

        bool is_comparable_object(const clang::Expr* expr)
        {
            const clang::Expr* stripped = strip(expr);
            if (stripped == nullptr)
            {
                return false;
            }

            if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(stripped))
            {
                return llvm::isa<clang::VarDecl>(reference->getDecl());
            }

            if (llvm::isa<clang::CXXThisExpr>(stripped))
            {
                return true; // 'this' itself cannot be modified, so it is always one value
            }

            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(stripped))
            {
                return is_object_member(member) && is_comparable_object(member->getBase());
            }

            if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(stripped))
            {
                return is_comparable_object(element->getBase());
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(stripped))
            {
                return (unary->getOpcode() == clang::UO_Deref) &&
                       is_comparable_object(unary->getSubExpr());
            }

            return false;
        }

        bool same_lvalue(const clang::Expr* first, const clang::Expr* second,
                         clang::ASTContext& context)
        {
            const clang::Expr* left  = strip(first);
            const clang::Expr* right = strip(second);

            if ((left == nullptr) || (right == nullptr) ||
                (left->getStmtClass() != right->getStmtClass()))
            {
                return false;
            }

            if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(left))
            {
                const auto* other    = llvm::cast<clang::DeclRefExpr>(right);
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                const auto* other_variable = llvm::dyn_cast<clang::VarDecl>(other->getDecl());

                return (variable != nullptr) && (other_variable != nullptr) &&
                       (variable->getCanonicalDecl() == other_variable->getCanonicalDecl());
            }

            if (llvm::isa<clang::CXXThisExpr>(left))
            {
                return true;
            }

            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(left))
            {
                const auto* other = llvm::cast<clang::MemberExpr>(right);
                if (!is_object_member(member) || (member->getMemberDecl()->getCanonicalDecl() !=
                                                  other->getMemberDecl()->getCanonicalDecl()))
                {
                    return false;
                }

                // A static data member is one object however it is reached.
                if (llvm::isa<clang::VarDecl>(member->getMemberDecl()))
                {
                    return true;
                }

                return (member->isArrow() == other->isArrow()) &&
                       same_lvalue(member->getBase(), other->getBase(), context);
            }

            if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(left))
            {
                const auto* other = llvm::cast<clang::ArraySubscriptExpr>(right);

                return same_lvalue(element->getBase(), other->getBase(), context) &&
                       same_index(element->getIdx(), other->getIdx(), context);
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(left))
            {
                const auto* other = llvm::cast<clang::UnaryOperator>(right);

                return (unary->getOpcode() == clang::UO_Deref) &&
                       (other->getOpcode() == clang::UO_Deref) &&
                       same_lvalue(unary->getSubExpr(), other->getSubExpr(), context);
            }

            return false;
        }

        std::string object_spelling(const clang::Expr* expr, clang::ASTContext& context)
        {
            const clang::Expr* stripped = strip(expr);
            std::string        spelled;

            if (stripped == nullptr)
            {
                return spelled;
            }

            if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(stripped))
            {
                spelled = reference->getDecl()->getNameAsString();
            }
            else if (const auto* self = llvm::dyn_cast<clang::CXXThisExpr>(stripped))
            {
                spelled = self->isImplicit() ? std::string() : std::string("this");
            }
            else if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(stripped))
            {
                const std::string base = object_spelling(member->getBase(), context);
                const std::string name = member->getMemberDecl()->getNameAsString();
                const bool        deref_base =
                    llvm::isa<clang::UnaryOperator>(strip(member->getBase()));

                // An implicit 'this' is not written and is not spelled; an anonymous
                // structure or union adds a step with no name of its own.
                if (base.empty())
                {
                    spelled = name;
                }
                else if (name.empty())
                {
                    spelled = base;
                }
                else
                {
                    spelled = (deref_base ? "(" + base + ")" : base) +
                              (member->isArrow() ? "->" : ".") + name;
                }
            }
            else if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(stripped))
            {
                const std::optional<llvm::APSInt> value =
                    constant_index(element->getIdx(), context);
                const std::string index = value.has_value()
                                              ? llvm::toString(*value, 10, true)
                                              : object_spelling(element->getIdx(), context);

                spelled = object_spelling(element->getBase(), context) + "[ " + index + " ]";
            }
            else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(stripped))
            {
                spelled = "*" + object_spelling(unary->getSubExpr(), context);
            }

            return spelled;
        }
    } // namespace detail
} // namespace envy_ast
