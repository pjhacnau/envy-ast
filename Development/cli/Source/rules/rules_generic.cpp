/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_generic.cpp
* Description: Detectors for MISRA C:2025 chapter 23 (Generic selections) — the
*              discipline the C11 _Generic construct is to be used under.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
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
        // Chapter 23's own node. Every rule in the chapter applies to it, so they are
        // evaluated together in written order.
        bool RuleVisitor::VisitGenericSelectionExpr(clang::GenericSelectionExpr* expr)
        {
            check_generic_in_macro(expr);
            check_generic_controlling_side_effects(expr);
            check_generic_association_types(expr);
            check_generic_default_position(expr);
            check_generic_pointer_default(expr);
            check_generic_essential_type(expr);

            // Chapter 8: R031 (8.14) and R034 (8.2) on each type an association names --
            // a type name written in an expression, as in a cast or sizeof. The default
            // association names none, and check_written_type passes a null over.
            uint32_t index = 0U;

            for (index = 0U; index < expr->getNumAssocs(); ++index)
            {
                check_written_type(expr->getAssociation(index).getTypeSourceInfo(),
                                   expr->getGenericLoc());
            }

            return true;
        }

        // R194 · MISRA C:2025 Rule 23.1 — a generic selection belongs in the body of a
        // function-like macro, with one of the macro's arguments supplying the
        // controlling expression. Written out directly the type of that expression is
        // already known where it stands, so the selection decides nothing; its whole
        // purpose is to let a macro adapt to whatever the caller hands it.
        //
        // Both halves are visible in the source locations: the construct is in a macro
        // when its own location is a macro location, and the macro's argument was
        // expanded into the controlling expression when some part of that expression
        // is a macro-argument expansion.
        void RuleVisitor::check_generic_in_macro(const clang::GenericSelectionExpr* expr)
        {
            const clang::SourceManager& sources = context.getSourceManager();

            if (!expr->getGenericLoc().isMacroID())
            {
                reporter.report("R194", expr->getGenericLoc(), generic_macro_message());
                return;
            }

            const clang::Expr* controlling = generic_controlling_expr(expr);
            if ((controlling != nullptr) && !holds_macro_argument(controlling, sources))
            {
                reporter.report("R194", expr->getGenericLoc(),
                                generic_macro_argument_message());
            }
        }

        // R195 · MISRA C:2025 Rule 23.2 — the controlling expression is never evaluated,
        // only its type taken, so anything it appears to do simply does not happen and
        // nothing in the syntax warns the reader. Where the expression comes from a
        // macro argument this is Rule 23.7's business instead (the argument is normally
        // repeated in the result, where it *is* evaluated), so only the written-out case
        // is judged here.
        void RuleVisitor::check_generic_controlling_side_effects(
            const clang::GenericSelectionExpr* expr)
        {
            const clang::Expr* controlling = generic_controlling_expr(expr);
            if (controlling == nullptr)
            {
                return;
            }

            if (holds_macro_argument(controlling, context.getSourceManager()))
            {
                return;
            }

            if (count_side_effects(controlling) != 0U)
            {
                reporter.report("R195", controlling->getBeginLoc(),
                                generic_side_effect_message());
            }
        }

        // R196 · MISRA C:2025 Rule 23.3 — a selection made only of a default association
        // decides nothing, since the default result is produced whatever the type is.
        //
        // R197 · MISRA C:2025 Rule 23.4 — an association may only name a type the
        // controlling expression could actually have. That expression loses its
        // qualifiers and decays before the comparison, so an association naming a
        // qualified or array type can never be selected; an unnamed structure or union
        // definition can never be matched either, since no other declaration shares its
        // identity. Both checks walk the same association list.
        void
        RuleVisitor::check_generic_association_types(const clang::GenericSelectionExpr* expr)
        {
            uint32_t named = 0U;

            for (uint32_t index = 0U; index < expr->getNumAssocs(); ++index)
            {
                const clang::QualType association = expr->getAssociation(index).getType();
                if (association.isNull())
                {
                    continue; // the default association names no type
                }

                ++named;

                const clang::SourceLocation location =
                    expr->getAssociation(index).getTypeSourceInfo()->getTypeLoc().getBeginLoc();

                if (association.hasQualifiers() || association->isArrayType() ||
                    is_unnamed_record(association))
                {
                    reporter.report("R197", location, generic_association_type_message());
                }
            }

            if (named == 0U)
            {
                reporter.report("R196", expr->getGenericLoc(),
                                generic_no_association_message());
            }
        }

        // R201 · MISRA C:2025 Rule 23.8 — a default association must be written first or
        // last. Buried among the type-specific entries it is easy to miss, so a reader
        // has to work through the whole list to learn whether an unmatched type is
        // handled at all.
        void
        RuleVisitor::check_generic_default_position(const clang::GenericSelectionExpr* expr)
        {
            const uint32_t count = expr->getNumAssocs();

            for (uint32_t index = 0U; index < count; ++index)
            {
                if (!expr->getAssociation(index).getType().isNull())
                {
                    continue; // a type-specific association may sit anywhere
                }

                if ((index != 0U) && (index != (count - 1U)))
                {
                    reporter.report("R201", expr->getDefaultLoc(),
                                    generic_default_position_message());
                }

                return; // the language permits only one default association
            }
        }

        // R198 · MISRA C:2025 Rule 23.5 — a generic selection matches types exactly and
        // applies no conversion, so a pointer that would convert implicitly to a listed
        // type in any other context falls silently through to the default instead. That
        // is decidable per use: the selection is resolved where it is written, so the
        // question is whether a pointer landed on the default association while a type
        // it *would* have converted to was on offer.
        //
        // "Would have converted" is the part that has to be exact. C converts one object
        // pointer to another implicitly in only two cases, and a pointer the language
        // would refuse to convert is not what this rule is about — listing 'int *' and
        // passing a 'struct S *' is a plain type mismatch the default is there to catch.
        void RuleVisitor::check_generic_pointer_default(const clang::GenericSelectionExpr* expr)
        {
            if (expr->isResultDependent())
            {
                return;
            }

            const clang::Expr* controlling = generic_controlling_expr(expr);
            if ((controlling == nullptr) || !controlling->getType()->isPointerType())
            {
                return;
            }

            if (!expr->getAssociation(expr->getResultIndex()).getType().isNull())
            {
                return; // an association named a type and it matched
            }

            const clang::QualType pointee = controlling->getType()->getPointeeType();

            for (uint32_t index = 0U; index < expr->getNumAssocs(); ++index)
            {
                const clang::QualType association = expr->getAssociation(index).getType();
                if (association.isNull() || !association->isPointerType())
                {
                    continue;
                }

                if (converts_implicitly(pointee, association->getPointeeType()))
                {
                    reporter.report("R198", expr->getGenericLoc(),
                                    generic_pointer_default_message());
                    return;
                }
            }
        }

        // Whether a pointer to @p from converts implicitly to a pointer to @p to. C
        // allows exactly two such conversions between object pointers: to or from the
        // generic pointer, and to a more-qualified version of the same type. Anything
        // else needs a cast, so a selection that does not list it is not relying on the
        // default to catch it.
        bool RuleVisitor::converts_implicitly(clang::QualType from, clang::QualType to)
        {
            if (from->isVoidType() || to->isVoidType())
            {
                return true;
            }

            return from.getCanonicalType().getUnqualifiedType() ==
                   to.getCanonicalType().getUnqualifiedType();
        }

        // R199 · MISRA C:2025 Rule 23.6 — the controlling expression's essential type
        // must agree with the type the language gives it. Where the two differ, the
        // association chosen is the one the language's rules pick rather than the one
        // the essential type model implies, so the selection quietly contradicts the
        // type discipline the rest of the code is written under: a comparison has
        // essentially Boolean type but standard type int, and a character constant has
        // essentially character type but likewise standard type int.
        //
        // The rule's exception is an integer constant expression that is neither a
        // character constant nor essentially Boolean — there the mismatch is inherent to
        // how C types its constants and says nothing about the programmer's intent.
        void RuleVisitor::check_generic_essential_type(const clang::GenericSelectionExpr* expr)
        {
            const clang::Expr* controlling = generic_controlling_expr(expr);
            if (controlling == nullptr)
            {
                return;
            }

            const EssentialCategory essential = essential_category_of(controlling, context);
            const EssentialCategory standard =
                essential_category_of_type(controlling->getType());

            if ((essential == EssentialCategory::None) ||
                (standard == EssentialCategory::None) || (essential == standard))
            {
                return;
            }

            if ((essential != EssentialCategory::Boolean) &&
                (essential != EssentialCategory::Character) &&
                is_const_int(controlling, context))
            {
                return; // the rule's own exception
            }

            reporter.report("R199", controlling->getBeginLoc(),
                            generic_essential_type_message(essential_category_name(essential),
                                                           essential_category_name(standard)));
        }

        // The controlling expression, or nullptr for the C2x form that names a type
        // instead. Implicit conversions are stripped: the lvalue conversion Clang
        // records there is the language's doing, and the rules are about what was
        // written.
        const clang::Expr*
        RuleVisitor::generic_controlling_expr(const clang::GenericSelectionExpr* expr)
        {
            if (!expr->isExprPredicate())
            {
                return nullptr;
            }

            return expr->getControllingExpr()->IgnoreParenImpCasts();
        }

        // Whether any part of an expression was written as a macro argument.
        //
        // Rules 23.1 and 23.2 both turn on the macro's argument being expanded *into*
        // the controlling expression, which is not the same as its being the whole of
        // it. The standard's own compliant idiom for Rule 23.5 writes '1 ? (X): (void
        // *) (X)' there: the outermost node is a conditional operator the macro body
        // spells out, and only its operands come from the argument. A test on the
        // expression's own location therefore reported the shape the standard
        // recommends, which is why the whole subtree is searched.
        bool RuleVisitor::holds_macro_argument(const clang::Stmt*          node,
                                               const clang::SourceManager& sources)
        {
            if (node == nullptr)
            {
                return false;
            }

            if (sources.isMacroArgExpansion(node->getBeginLoc()))
            {
                return true;
            }

            for (const clang::Stmt* child : node->children())
            {
                if (holds_macro_argument(child, sources))
                {
                    return true;
                }
            }

            return false;
        }

        // True for a structure or union type declared without a tag and without a
        // typedef name — one no other declaration can name, so no controlling
        // expression can ever have it.
        bool RuleVisitor::is_unnamed_record(clang::QualType type)
        {
            const auto* record = type->getAs<clang::RecordType>();
            if (record == nullptr)
            {
                return false;
            }

            const clang::RecordDecl* declaration = record->getDecl();

            return declaration->getIdentifier() == nullptr &&
                   declaration->getTypedefNameForAnonDecl() == nullptr;
        }

        std::string RuleVisitor::generic_macro_message()
        {
            return "This generic selection is written out directly rather than in the body "
                   "of a function-like macro; the type of its controlling expression is "
                   "already known here, so the selection decides nothing.";
        }

        std::string RuleVisitor::generic_macro_argument_message()
        {
            return "The controlling expression of this generic selection does not come "
                   "from a macro argument, so the selection cannot adapt to what a caller "
                   "passes — which is the only thing the construct is for.";
        }

        std::string RuleVisitor::generic_side_effect_message()
        {
            return "The controlling expression of a generic selection is never evaluated, "
                   "only its type taken, so this side effect does not happen — and nothing "
                   "in the syntax says so.";
        }

        std::string RuleVisitor::generic_no_association_message()
        {
            return "This generic selection lists no association naming a type, so the "
                   "default result is produced whatever the controlling expression is and "
                   "the construct decides nothing.";
        }

        std::string RuleVisitor::generic_association_type_message()
        {
            return "This association names a type the controlling expression can never "
                   "have: that expression loses its qualifiers and decays before the match "
                   "is made, and an unnamed structure or union is a type nothing else can "
                   "name. The association can never be selected.";
        }

        std::string RuleVisitor::generic_pointer_default_message()
        {
            return "This pointer reached the default association even though the list "
                   "offers a pointer type; a generic selection matches exactly and applies "
                   "no conversion, so a pointer a reader expects to match falls through "
                   "silently.";
        }

        std::string RuleVisitor::generic_default_position_message()
        {
            return "The default association is written between the type-specific ones; "
                   "put it first or last, so whether an unmatched type is handled can be "
                   "seen without reading the whole list.";
        }

        std::string RuleVisitor::generic_essential_type_message(const char* essential,
                                                                const char* standard)
        {
            return "The controlling expression's essential type (" + std::string(essential) +
                   ") differs from the type the language gives it (" + std::string(standard) +
                   "), so the association selected is not the one the essential type model "
                   "implies.";
        }
    } // namespace detail
} // namespace envy_ast
