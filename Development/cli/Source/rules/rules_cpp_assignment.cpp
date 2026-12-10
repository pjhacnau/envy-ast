/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_assignment.cpp
* Description: Detector for MISRA C++:2023 Rule 7.0.6 (R352) -- what an
*              assignment between numeric types may convert.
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

#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/Builtins.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/APSInt.h>
#include <llvm/Support/Casting.h>

#include "const_eval.hpp"
#include "cpp_type.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // Which clause an assignment failed, which the message says.
            enum class AssignmentFailure : uint8_t
            {
                Category,   // integral to floating, or floating to integral
                Signedness, // signed to unsigned, or unsigned to signed
                Narrowing,  // a narrower target
                Widening,   // a wider target, from a source that is not a name
                Constant,   // an integer constant the target cannot hold
                NotExact,   // an argument not of its parameter's own type
                NotPromoted // an argument through an ellipsis not of its promoted type
            };

            const char* place_noun(RuleVisitor::AssignmentPlace place)
            {
                switch (place)
                {
                case RuleVisitor::AssignmentPlace::Assignment:
                    return "assignment";

                case RuleVisitor::AssignmentPlace::Initialization:
                    return "initialization";

                case RuleVisitor::AssignmentPlace::Argument:
                    return "argument";

                case RuleVisitor::AssignmentPlace::Return:
                    return "return";

                case RuleVisitor::AssignmentPlace::CaseLabel:
                    return "case label";

                case RuleVisitor::AssignmentPlace::DefaultArgument:
                    return "default argument";
                }

                return "assignment";
            }

            // How a source or a target's type is named: as written, with the standard's
            // reading beside it where that differs -- a bit-field read as its smallest
            // type, or an expression computed from operands the standard reads otherwise
            // than the language: a bit-field as its smallest type, an enumeration with a
            // fixed underlying type as that type.
            std::string described_type(clang::QualType written, const NumericType& type,
                                       bool reads_otherwise)
            {
                std::string text =
                    "'" + written.getNonReferenceType().getUnqualifiedType().getAsString() +
                    "'";
                if (type.field_width != 0U)
                {
                    text += " (a " + std::to_string(type.field_width) +
                            "-bit field, which the rule reads as '" + type.type.getAsString() +
                            "')";
                }
                else if (reads_otherwise && !type.type.isNull())
                {
                    text += " (which the rule reads as '" + type.type.getAsString() +
                            "', reading a bit-field among its operands as its smallest type "
                            "and an enumeration with a fixed underlying type as that type)";
                }

                return text;
            }

            std::string assignment_message(RuleVisitor::AssignmentPlace place,
                                           AssignmentFailure failure, const std::string& source,
                                           const std::string&                 target,
                                           const std::optional<llvm::APSInt>& value)
            {
                const std::string where = place_noun(place);

                switch (failure)
                {
                case AssignmentFailure::NotExact:
                    return "this argument has type " + source + " and its parameter type " +
                           target +
                           ". Where a parameter is not overload-independent -- the call names "
                           "its function in a way another declaration can join, or the "
                           "overloads it could choose differ at this position -- an argument "
                           "must have exactly the parameter's type, because an implicit "
                           "conversion here lets a declaration added elsewhere change which "
                           "function is called without a word. Pass a value of the "
                           "parameter's own type.";

                case AssignmentFailure::NotPromoted:
                    return "this argument passes through an ellipsis, where promotion turns "
                           "its type " +
                           source + " into " + target +
                           ". The rule asks for a value that already has the promoted type, "
                           "so that the conversion is written down rather than left to the "
                           "call.";

                case AssignmentFailure::Constant:
                    return "this " + where + " gives the constant " +
                           (value.has_value() ? llvm::toString(*value, 10, value->isSigned())
                                              : std::string("value")) +
                           " to a target of type " + target +
                           ", which cannot hold it, so the value stored is not the value "
                           "written.";

                case AssignmentFailure::Category:
                    return "this " + where + " gives a value of type " + source +
                           " to a target of type " + target +
                           ", across type categories -- integral and floating -- which the "
                           "rule permits implicitly only for an integer constant the target "
                           "can hold. Convert it explicitly where the change is intended.";

                case AssignmentFailure::Signedness:
                    return "this " + where + " gives a value of type " + source +
                           " to a target of type " + target +
                           ", which differ in signedness: a negative value would become a "
                           "large positive one, or a large one negative, with nothing written "
                           "to say so. Convert it explicitly where the change is intended.";

                case AssignmentFailure::Narrowing:
                    return "this " + where + " gives a value of type " + source +
                           " to a target of type " + target +
                           ", which is narrower, so a value outside its range is changed "
                           "rather than kept. Convert it explicitly where the narrowing is "
                           "intended.";

                case AssignmentFailure::Widening:
                    return "this " + where + " gives a value of type " + source +
                           " to a target of type " + target +
                           ", which is wider. The rule permits that only for a source that is "
                           "an id-expression -- a name -- and this one is not, so what it "
                           "holds may have been computed in the narrower type before it was "
                           "widened. Convert the operands to the wider type first, or name "
                           "the value.";
                }

                return std::string();
            }

            std::string instantiated_assignment_message(RuleVisitor::AssignmentPlace place)
            {
                return std::string("in an instantiation of this template, this ") +
                       place_noun(place) +
                       " converts between numeric types in a way the rule does not permit; "
                       "how, and between which types, the template's arguments decide. Write "
                       "the conversion explicitly, or use the target's own type, so that every "
                       "instantiation assigns a value whose type is written down.";
            }

            // Whether an integer constant fits a target, which clause 3 asks: any value
            // in a floating type's range, a value an integer type or a bit-field's own
            // width can represent.
            bool constant_fits(const llvm::APSInt& value, const NumericType& target)
            {
                if (target.kind == NumericKind::Floating)
                {
                    return true; // every integer constant is inside a floating type's range
                }

                const uint64_t width    = (target.field_width != 0U)
                                              ? static_cast<uint64_t>(target.field_width)
                                              : target.width;
                const bool     negative = value.isSigned() && value.isNegative();

                if (target.kind == NumericKind::Signed)
                {
                    return negative
                               ? (static_cast<uint64_t>(value.getSignificantBits()) <= width)
                               : ((static_cast<uint64_t>(value.getActiveBits()) + 1U) <= width);
                }

                return !negative && (static_cast<uint64_t>(value.getActiveBits()) <= width);
            }

            // Whether a source is an id-expression: a name, qualified or not, of a
            // variable, a parameter, an enumerator, or a member named from inside its
            // class without 'this->'. A member access, a subscript, an indirection, a
            // call, a cast and a parenthesised name are not (R352-D1).
            //
            // A member of an anonymous union or structure is named the same way, though
            // Clang reaches it through the unnamed member that holds it: inside the class
            // the chain ends at the implicit 'this', and at namespace or block scope at the
            // unnamed variable an anonymous union declares. Nobody can write either step,
            // so the name alone was written, and it is an id-expression.
            bool is_id_expression(const clang::Expr* written)
            {
                constexpr uint32_t kDepthLimit = 16U;

                if (llvm::isa<clang::DeclRefExpr>(written))
                {
                    return true;
                }

                const auto* member = llvm::dyn_cast<clang::MemberExpr>(written);

                for (uint32_t depth = 0U; (member != nullptr) && (depth < kDepthLimit); ++depth)
                {
                    if (member->isImplicitAccess())
                    {
                        return true;
                    }

                    const clang::Expr* base   = member->getBase()->IgnoreParenImpCasts();
                    const auto*        holder = llvm::dyn_cast<clang::MemberExpr>(base);

                    if (holder != nullptr)
                    {
                        // Only the unnamed member of an anonymous union or structure is
                        // a step nobody wrote.
                        const auto* field =
                            llvm::dyn_cast<clang::FieldDecl>(holder->getMemberDecl());
                        if ((field == nullptr) || !field->isAnonymousStructOrUnion())
                        {
                            return false;
                        }

                        member = holder;
                        continue;
                    }

                    // The unnamed variable an anonymous union at namespace or block scope
                    // declares.
                    const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(base);
                    if (reference == nullptr)
                    {
                        return false;
                    }

                    const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                    const clang::QualType type =
                        (variable != nullptr) ? variable->getType() : clang::QualType();
                    const clang::RecordDecl* record =
                        type.isNull() ? nullptr : type->getAsRecordDecl();

                    return (record != nullptr) && record->isAnonymousStructOrUnion() &&
                           variable->getDeclName().isEmpty();
                }

                return false;
            }

            // Whether the object a call to an explicit-object member function is made on
            // is the implicit '*this' -- the call written by the function's name alone,
            // inside the class, which is no more qualified than the same call to a member
            // with an implicit object parameter. Clang writes the object as argument 0,
            // '*' over an implicit 'this', copied first where the parameter takes it by
            // value.
            bool object_is_implicit_this(const clang::Expr* object)
            {
                constexpr uint32_t kDepthLimit = 8U;

                const clang::Expr* plain = object;

                for (uint32_t depth = 0U; (plain != nullptr) && (depth < kDepthLimit); ++depth)
                {
                    plain = plain->IgnoreImplicit();

                    const auto* copy = llvm::dyn_cast<clang::CXXConstructExpr>(plain);
                    if ((copy == nullptr) || (copy->getNumArgs() != 1U) ||
                        (copy->getConstructor() == nullptr) ||
                        !copy->getConstructor()->isCopyOrMoveConstructor())
                    {
                        break;
                    }

                    plain = copy->getArg(0U);
                }

                const auto* indirection = llvm::dyn_cast_or_null<clang::UnaryOperator>(plain);
                if ((indirection == nullptr) || (indirection->getOpcode() != clang::UO_Deref))
                {
                    return false;
                }

                const auto* self = llvm::dyn_cast<clang::CXXThisExpr>(
                    indirection->getSubExpr()->IgnoreParenImpCasts());

                return (self != nullptr) && self->isImplicit();
            }

            // What one overload says about a call's argument: whether it could serve the
            // call at all, and if so whether its parameter at the argument's position --
            // counted among the parameters that are not an explicit object -- is the
            // type of the one chosen.
            enum class OverloadAnswer : uint8_t
            {
                NotCallable, // not callable with that many arguments, or deleted
                Same,        // callable, and the same parameter type
                Differs,     // callable, and another parameter type or a dependent one
                Unknown      // not a function the question can be asked of
            };

            clang::QualType plain_type(clang::QualType type)
            {
                return type.getNonReferenceType().getCanonicalType().getUnqualifiedType();
            }

            OverloadAnswer overload_parameter(const clang::NamedDecl* found, uint32_t arguments,
                                              uint32_t index, clang::QualType selected)
            {
                const clang::NamedDecl*    declaration = found->getUnderlyingDecl();
                const clang::FunctionDecl* function    = nullptr;

                if (const auto* pattern =
                        llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
                {
                    function = pattern->getTemplatedDecl();
                }
                else
                {
                    function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                }

                if (function == nullptr)
                {
                    return OverloadAnswer::Unknown;
                }

                if (function->isDeleted())
                {
                    return OverloadAnswer::NotCallable; // the standard's own "not callable"
                }

                const uint32_t parameters = function->getNumNonObjectParams();
                const uint32_t required   = function->getMinRequiredExplicitArguments();
                const bool     pack =
                    (parameters > 0U) &&
                    function->getNonObjectParameter(parameters - 1U)->isParameterPack();

                if ((arguments < required) ||
                    ((arguments > parameters) && !function->isVariadic() && !pack))
                {
                    return OverloadAnswer::NotCallable;
                }

                if ((index >= parameters) || (pack && (index >= (parameters - 1U))))
                {
                    return OverloadAnswer::Differs; // an ellipsis or a pack takes it
                }

                const clang::QualType parameter =
                    function->getNonObjectParameter(index)->getType();
                if (parameter.isNull() || parameter->isDependentType())
                {
                    // A parameter that depends on a function template's own parameter is
                    // never the same type, the amplification says.
                    return OverloadAnswer::Differs;
                }

                return (plain_type(parameter) == plain_type(selected))
                           ? OverloadAnswer::Same
                           : OverloadAnswer::Differs;
            }

            // The overloads name lookup in a class finds for a name: the class's own,
            // its using-declarations' among them, or where it declares none, its bases'.
            void collect_overloads(const clang::CXXRecordDecl*           record,
                                   clang::DeclarationName                name,
                                   std::vector<const clang::NamedDecl*>& out, uint32_t depth)
            {
                constexpr uint32_t kDepthLimit = 16U;

                if ((record == nullptr) || (depth > kDepthLimit))
                {
                    return;
                }

                const clang::CXXRecordDecl* definition = record->getDefinition();
                if (definition == nullptr)
                {
                    return;
                }

                const clang::DeclContext::lookup_result found = definition->lookup(name);
                if (!found.empty())
                {
                    for (const clang::NamedDecl* declaration : found)
                    {
                        out.push_back(declaration);
                    }

                    return;
                }

                for (const clang::CXXBaseSpecifier& base : definition->bases())
                {
                    collect_overloads(base.getType()->getAsCXXRecordDecl(), name, out,
                                      depth + 1U);
                }
            }

            // Whether a non-extensible call's argument is overload-independent: every
            // overload the naming class offers that is callable with @p arguments has
            // the same parameter type at @p index as the one chosen. Inaccessible
            // overloads count, as overload resolution counts them (R352-D7). A set the
            // lookup cannot settle answers yes, which can only make the argument judged
            // by the ordinary clauses -- whose findings the exact-type clause also makes
            // -- so imprecision there can lose a finding and never make one.
            bool overload_independent(const clang::CXXRecordDecl* naming,
                                      clang::DeclarationName name, uint32_t arguments,
                                      uint32_t index, clang::QualType selected)
            {
                std::vector<const clang::NamedDecl*> found;
                collect_overloads(naming, name, found, 0U);

                if (found.empty())
                {
                    return true;
                }

                for (const clang::NamedDecl* declaration : found)
                {
                    switch (overload_parameter(declaration, arguments, index, selected))
                    {
                    case OverloadAnswer::Unknown:
                        return true;

                    case OverloadAnswer::Differs:
                        return false;

                    case OverloadAnswer::NotCallable:
                    case OverloadAnswer::Same:
                        break;
                    }
                }

                return true;
            }

            bool callable_with_one_argument(const clang::FunctionDecl* function)
            {
                const uint32_t parameters = function->getNumParams();
                const bool pack = (parameters > 0U) &&
                                  function->getParamDecl(parameters - 1U)->isParameterPack();

                return (function->getMinRequiredArguments() <= 1U) &&
                       ((parameters >= 1U) || function->isVariadic() || pack);
            }

            // The constructor a call really runs: an inheriting constructor's is the
            // base's it was inherited from.
            const clang::CXXConstructorDecl*
            constructor_behind(const clang::CXXConstructorDecl* constructor)
            {
                if (constructor->isInheritingConstructor())
                {
                    const clang::CXXConstructorDecl* inherited =
                        constructor->getInheritedConstructor().getConstructor();
                    if (inherited != nullptr)
                    {
                        return inherited->getCanonicalDecl();
                    }
                }

                return constructor->getCanonicalDecl();
            }

            // The exception: a constructor callable with one numeric argument, in a class
            // with no other constructor callable with one argument but copy and move,
            // may take a wider version of an argument's type. An inheriting constructor
            // is judged by the base's it came from, and the using-declaration that
            // brought it is not "another" constructor.
            bool constructor_widening_permitted(const clang::CXXConstructorDecl* constructor)
            {
                const clang::CXXConstructorDecl* self = constructor_behind(constructor);

                if ((self->getNumParams() == 0U) || !callable_with_one_argument(self) ||
                    (numeric_kind_of(self->getParamDecl(0U)->getType()) == NumericKind::None))
                {
                    return false;
                }

                const clang::CXXRecordDecl* record = constructor->getParent();
                if (record == nullptr)
                {
                    return false;
                }

                const clang::Decl*               target    = nullptr;
                const clang::CXXConstructorDecl* other     = nullptr;
                bool                             template_ = false;

                for (const clang::Decl* member : record->decls())
                {
                    target    = member;
                    template_ = false;

                    if (const auto* shadow =
                            llvm::dyn_cast<clang::ConstructorUsingShadowDecl>(member))
                    {
                        target = shadow->getTargetDecl();
                    }

                    other = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(target);
                    if (const auto* pattern =
                            llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(target))
                    {
                        other = llvm::dyn_cast<clang::CXXConstructorDecl>(
                            pattern->getTemplatedDecl());
                        template_ = true;
                    }

                    if ((other == nullptr) || (constructor_behind(other) == self) ||
                        other->isDeleted())
                    {
                        continue;
                    }

                    if (!template_ && other->isCopyOrMoveConstructor())
                    {
                        continue;
                    }

                    if (callable_with_one_argument(other))
                    {
                        return false;
                    }
                }

                return true;
            }

            // Every list and parenthesised list a new-expression initializes with, to the
            // bottom: an allocated object is not a variable (R352-D7).
            void collect_allocation_lists(const clang::Expr*                      expr,
                                          std::unordered_set<const clang::Expr*>& out,
                                          uint32_t                                depth)
            {
                constexpr uint32_t kDepthLimit = 32U;

                if ((expr == nullptr) || (depth > kDepthLimit))
                {
                    return;
                }

                const clang::Expr* plain = expr->IgnoreImplicit();

                if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(plain))
                {
                    out.insert(list);
                    if (list->getSyntacticForm() != nullptr)
                    {
                        out.insert(list->getSyntacticForm());
                    }

                    if (list->getSemanticForm() != nullptr)
                    {
                        out.insert(list->getSemanticForm());
                    }

                    const clang::InitListExpr* semantic =
                        (list->getSemanticForm() != nullptr) ? list->getSemanticForm() : list;
                    for (const clang::Expr* element : semantic->inits())
                    {
                        collect_allocation_lists(element, out, depth + 1U);
                    }

                    return;
                }

                if (const auto* parens = llvm::dyn_cast<clang::CXXParenListInitExpr>(plain))
                {
                    out.insert(parens);
                    for (const clang::Expr* element : parens->getInitExprs())
                    {
                        collect_allocation_lists(element, out, depth + 1U);
                    }
                }
            }
        } // namespace

        // R352 · MISRA C++:2023 Rule 7.0.6 — the judgement every assignment context
        // comes to: @p source assigned to a target of numeric type @p target, declared
        // as @p target_written, under @p site's regime.
        void RuleVisitor::judge_numeric_assignment(const clang::Expr*    source,
                                                   clang::QualType       target_written,
                                                   const NumericType&    target,
                                                   const AssignmentSite& site)
        {
            if ((source == nullptr) || (target.kind == NumericKind::None))
            {
                return;
            }

            // The source as written, before the assignment's own conversion: implicit
            // casts, temporaries and full-expression wrappers off, and a braced list of
            // one scalar read as its element -- the regime of the context that holds it
            // applies, a call's included (the fidelity review's amendment 5). A
            // conversion function or a converting constructor ends the walk: the source
            // is then a class, which is not numeric.
            const clang::Expr* written       = source;
            bool               parenthesised = false;

            while (written != nullptr)
            {
                if (const auto* parens = llvm::dyn_cast<clang::ParenExpr>(written))
                {
                    parenthesised = true;
                    written       = parens->getSubExpr();
                    continue;
                }

                if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(written))
                {
                    if ((cast->getCastKind() == clang::CK_UserDefinedConversion) ||
                        (cast->getCastKind() == clang::CK_ConstructorConversion))
                    {
                        return;
                    }

                    written = cast->getSubExpr();
                    continue;
                }

                if (const auto* full = llvm::dyn_cast<clang::FullExpr>(written))
                {
                    written = full->getSubExpr();
                    continue;
                }

                if (const auto* temporary =
                        llvm::dyn_cast<clang::MaterializeTemporaryExpr>(written))
                {
                    written = temporary->getSubExpr();
                    continue;
                }

                if (const auto* bound = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(written))
                {
                    written = bound->getSubExpr();
                    continue;
                }

                if (const auto* parameter =
                        llvm::dyn_cast<clang::SubstNonTypeTemplateParmExpr>(written))
                {
                    written = parameter->getReplacement();
                    continue;
                }

                if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(written))
                {
                    const clang::QualType listed = list->getType();
                    if (listed.isNull() || listed->isRecordType() || listed->isArrayType())
                    {
                        return; // an aggregate's elements are judged where the list is
                    }

                    if (list->getNumInits() != 1U)
                    {
                        return; // '{}' value-initializes, and converts nothing
                    }

                    written = list->getInit(0U);
                    continue;
                }

                break;
            }

            if ((written == nullptr) ||
                context.getSourceManager().isInSystemHeader(
                    context.getSourceManager().getExpansionLoc(written->getBeginLoc())) ||
                llvm::isa<clang::CXXDefaultArgExpr>(written) ||
                llvm::isa<clang::CXXDefaultInitExpr>(written) ||
                llvm::isa<clang::ImplicitValueInitExpr>(written) ||
                llvm::isa<clang::NoInitExpr>(written) ||
                llvm::isa<clang::ParenListExpr>(written) || written->getType().isNull() ||
                written->isTypeDependent() || written->isValueDependent())
            {
                return;
            }

            const NumericType from = standard_numeric_type_of(written);
            if (from.kind == NumericKind::None)
            {
                return;
            }

            const std::optional<llvm::APSInt> value   = const_value(written, context);
            AssignmentFailure                 failure = AssignmentFailure::Category;

            if (site.regime != AssignmentRegime::Ordinary)
            {
                if (same_numeric_type(from, target))
                {
                    return;
                }

                if (site.widening_permitted && (from.kind == target.kind) &&
                    (from.width < target.width))
                {
                    return; // the constructor exception
                }

                failure = (site.regime == AssignmentRegime::ExactType)
                              ? AssignmentFailure::NotExact
                              : AssignmentFailure::NotPromoted;
            }
            else
            {
                const bool named = site.named || (!parenthesised && is_id_expression(written));

                if ((from.kind == target.kind) && (from.width == target.width))
                {
                    return; // clause 1
                }

                if ((from.kind == target.kind) && (from.width < target.width) && named)
                {
                    return; // clause 2
                }

                const bool from_integral   = from.kind != NumericKind::Floating;
                const bool target_integral = target.kind != NumericKind::Floating;

                if (value.has_value())
                {
                    if (constant_fits(*value, target))
                    {
                        return; // clause 3
                    }

                    failure = AssignmentFailure::Constant;
                }
                else if (from_integral != target_integral)
                {
                    failure = AssignmentFailure::Category;
                }
                else if (from.kind != target.kind)
                {
                    failure = AssignmentFailure::Signedness;
                }
                else if (from.width > target.width)
                {
                    failure = AssignmentFailure::Narrowing;
                }
                else
                {
                    failure = AssignmentFailure::Widening;
                }
            }

            // Nothing is assigned in an operand that is never evaluated, and nothing in a
            // template's pattern can be judged: its instantiations are, at its place.
            if (in_unevaluated_operand(source))
            {
                return;
            }

            const bool pattern =
                (site.owner != nullptr)
                    ? site.owner->isTemplated()
                    : in_template_pattern((site.anchor != nullptr) ? site.anchor : source);
            if (pattern)
            {
                return;
            }

            if (in_generated_code())
            {
                reporter.report("R352", written->getBeginLoc(),
                                instantiated_assignment_message(site.place));
                return;
            }

            const clang::QualType shown_target =
                target_written.isNull() ? target.type : target_written;

            reporter.report(
                "R352", written->getBeginLoc(),
                assignment_message(
                    site.place, failure,
                    described_type(written->getType(), from, standard_reading_differs(written)),
                    described_type(shown_target, target, false), value));
        }

        // The built-in '=', whose target is its left operand -- a bit-field read by its
        // width. Compound assignment is not an assignment here: Rule 7.0.5 reads
        // 'x += y' as 'x + y'.
        void RuleVisitor::check_assignment_conversion(const clang::BinaryOperator* op)
        {
            if (!analysing_cpp() || (op->getOpcode() != clang::BO_Assign) ||
                op->isTypeDependent() || written_in_system_macro(op))
            {
                return;
            }

            const clang::Expr* left   = op->getLHS();
            const NumericType  target = numeric_type_of_expr(left, context);

            AssignmentSite site;
            site.place  = AssignmentPlace::Assignment;
            site.anchor = op;

            judge_numeric_assignment(op->getRHS(), left->getType(), target, site);
        }

        // A variable's initializer, and a parameter's default argument.
        //
        // A reference variable is judged at the type it refers to: the standard ignores
        // ref-qualifiers, and a temporary of that type is initialized from the source
        // (R352-D5). A default argument is judged once, where it is written, by the
        // ordinary clauses (R352-D4); at each call it is a CXXDefaultArgExpr, passed
        // over. A range-based for's variable is initialized from the element the
        // iterator designates, which is read as named, so that widening it is permitted
        // and every other change is not (R352-D6). A structured binding is not one of
        // the standard's assignments, and the variables a range-based for declares for
        // itself are implicit.
        void RuleVisitor::check_variable_conversion(const clang::VarDecl* decl)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const clang::SourceManager& sources = context.getSourceManager();

            if (const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(decl))
            {
                if (!parameter->hasDefaultArg() || parameter->hasUnparsedDefaultArg() ||
                    parameter->hasUninstantiatedDefaultArg() ||
                    parameter->getType()->isReferenceType() ||
                    sources.isInSystemMacro(parameter->getLocation()))
                {
                    return;
                }

                AssignmentSite site;
                site.place = AssignmentPlace::DefaultArgument;
                site.owner = parameter;

                judge_numeric_assignment(parameter->getDefaultArg(), parameter->getType(),
                                         numeric_type_of(parameter->getType(), context), site);
                return;
            }

            if (decl->isImplicit() || llvm::isa<clang::DecompositionDecl>(decl) ||
                !decl->hasInit() || sources.isInSystemMacro(decl->getLocation()))
            {
                return;
            }

            const NumericType target = numeric_type_of(decl->getType(), context);
            if (target.kind == NumericKind::None)
            {
                return;
            }

            AssignmentSite site;
            site.place = AssignmentPlace::Initialization;
            site.owner = decl;
            site.named = decl->isCXXForRangeDecl();

            judge_numeric_assignment(decl->getInit(), decl->getType(), target, site);
        }

        // A default member initializer, judged once where it is written; at each
        // constructor it is a CXXDefaultInitExpr, passed over.
        void RuleVisitor::check_member_default_conversion(const clang::FieldDecl* field)
        {
            if (!analysing_cpp() || !field->hasInClassInitializer() ||
                (field->getInClassInitializer() == nullptr))
            {
                return;
            }

            AssignmentSite site;
            site.place = AssignmentPlace::Initialization;
            site.owner = field;

            judge_numeric_assignment(field->getInClassInitializer(), field->getType(),
                                     numeric_type_of_field(field, context), site);
        }

        // The member initializers a constructor writes. A base or a delegating one is a
        // constructor call, and VisitCXXConstructExpr reads it.
        void RuleVisitor::check_member_initializer_conversions(
            const clang::CXXConstructorDecl* constructor)
        {
            if (!analysing_cpp())
            {
                return;
            }

            AssignmentSite site;
            site.place = AssignmentPlace::Initialization;
            site.owner = constructor;

            for (const clang::CXXCtorInitializer* initializer : constructor->inits())
            {
                if (!initializer->isWritten() || !initializer->isAnyMemberInitializer() ||
                    (initializer->getInit() == nullptr) ||
                    llvm::isa<clang::ParenListExpr>(initializer->getInit()))
                {
                    continue;
                }

                const clang::FieldDecl* member = initializer->getAnyMember();
                if (member == nullptr)
                {
                    continue;
                }

                judge_numeric_assignment(initializer->getInit(), member->getType(),
                                         numeric_type_of_field(member, context), site);
            }
        }

        // One element of an aggregate's or an array's initialization, against the
        // member or element it initializes. A nested list is read here, whether the
        // source wrote its braces or brace elision made it: Clang gives an elided list
        // the locations of its first and last elements, so the two cannot be told
        // apart, and a written one, visited again on its own, gives the same findings
        // at the same places, which the reporter keeps once. A class element a list
        // constructs is a constructor call the traversal never reaches, because it
        // exists only in the list's semantic form (the feasibility review's amendment
        // 4), and is asked here.
        void RuleVisitor::judge_list_element(const clang::Expr* element,
                                             clang::QualType    declared,
                                             const NumericType& target,
                                             const clang::Stmt* anchor)
        {
            if (element == nullptr)
            {
                return;
            }

            const clang::Expr* plain = element->IgnoreImplicit();

            if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(plain))
            {
                const clang::QualType listed = list->getType();
                if (!listed.isNull() && (listed->isRecordType() || listed->isArrayType()))
                {
                    judge_list_elements(
                        (list->isSemanticForm() || (list->getSemanticForm() == nullptr))
                            ? list
                            : list->getSemanticForm(),
                        anchor);
                    return;
                }
            }

            if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(plain))
            {
                check_constructor_argument_conversions(construct);
                return;
            }

            if (target.kind == NumericKind::None)
            {
                return;
            }

            AssignmentSite site;
            site.place  = AssignmentPlace::Initialization;
            site.anchor = anchor;

            judge_numeric_assignment(element, declared, target, site);
        }

        void RuleVisitor::judge_list_elements(const clang::InitListExpr* list,
                                              const clang::Stmt*         anchor)
        {
            const clang::QualType type = list->getType();
            if (type.isNull() || type->isDependentType())
            {
                return;
            }

            const clang::QualType canonical = type.getCanonicalType();

            if (const clang::ArrayType* array = context.getAsArrayType(canonical))
            {
                const clang::QualType element = array->getElementType();
                const NumericType     target  = numeric_type_of(element, context);

                for (const clang::Expr* initializer : list->inits())
                {
                    judge_list_element(initializer, element, target, anchor);
                }

                return;
            }

            const clang::RecordDecl* record = canonical->getAsRecordDecl();
            if (record == nullptr)
            {
                return; // a scalar's list belongs to the context that holds it
            }

            if (record->isUnion())
            {
                const clang::FieldDecl* field = list->getInitializedFieldInUnion();
                if ((field != nullptr) && (list->getNumInits() >= 1U))
                {
                    judge_list_element(list->getInit(0U), field->getType(),
                                       numeric_type_of_field(field, context), anchor);
                }

                return;
            }

            uint32_t    index = 0U;
            const auto* cxx   = llvm::dyn_cast<clang::CXXRecordDecl>(record);
            if ((cxx != nullptr) && cxx->hasDefinition())
            {
                index = cxx->getNumBases();
            }

            for (uint32_t base = 0U; (base < index) && (base < list->getNumInits()); ++base)
            {
                judge_list_element(list->getInit(base), clang::QualType(), NumericType(),
                                   anchor);
            }

            for (const clang::FieldDecl* field : record->fields())
            {
                if (field->isUnnamedBitField())
                {
                    continue;
                }

                if (index >= list->getNumInits())
                {
                    break;
                }

                judge_list_element(list->getInit(index), field->getType(),
                                   numeric_type_of_field(field, context), anchor);
                ++index;
            }
        }

        // A braced list of an aggregate or an array, element by element, from its
        // semantic form. A list a new-expression initializes with is passed over.
        void RuleVisitor::check_list_conversions(const clang::InitListExpr* list)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const clang::InitListExpr* semantic =
                (list->isSemanticForm() || (list->getSemanticForm() == nullptr))
                    ? list
                    : list->getSemanticForm();

            if ((allocation_initializers.count(list) != 0U) ||
                (allocation_initializers.count(semantic) != 0U) ||
                semantic->isTypeDependent() ||
                context.getSourceManager().isInSystemMacro(list->getLBraceLoc()))
            {
                return;
            }

            judge_list_elements(semantic, list);
        }

        // C++20's parenthesised aggregate initialization, which initializes a variable
        // exactly as the braced form does (the fidelity review's amendment 8).
        bool RuleVisitor::VisitCXXParenListInitExpr(clang::CXXParenListInitExpr* list)
        {
            if (!analysing_cpp() || (allocation_initializers.count(list) != 0U) ||
                list->isTypeDependent())
            {
                return true;
            }

            const clang::QualType type = list->getType();
            if (type.isNull() || type->isDependentType())
            {
                return true;
            }

            const clang::QualType              canonical = type.getCanonicalType();
            const llvm::ArrayRef<clang::Expr*> elements  = list->getUserSpecifiedInitExprs();

            if (const clang::ArrayType* array = context.getAsArrayType(canonical))
            {
                const clang::QualType element = array->getElementType();
                const NumericType     target  = numeric_type_of(element, context);

                for (const clang::Expr* initializer : elements)
                {
                    judge_list_element(initializer, element, target, list);
                }

                return true;
            }

            const clang::RecordDecl* record = canonical->getAsRecordDecl();
            if (record == nullptr)
            {
                return true;
            }

            if (record->isUnion())
            {
                const clang::FieldDecl* field = list->getInitializedFieldInUnion();
                if ((field != nullptr) && !elements.empty())
                {
                    judge_list_element(elements.front(), field->getType(),
                                       numeric_type_of_field(field, context), list);
                }

                return true;
            }

            uint32_t    index = 0U;
            const auto* cxx   = llvm::dyn_cast<clang::CXXRecordDecl>(record);
            if ((cxx != nullptr) && cxx->hasDefinition())
            {
                index = cxx->getNumBases();
            }

            for (const clang::FieldDecl* field : record->fields())
            {
                if (field->isUnnamedBitField())
                {
                    continue;
                }

                if (index >= elements.size())
                {
                    break;
                }

                judge_list_element(elements[index], field->getType(),
                                   numeric_type_of_field(field, context), list);
                ++index;
            }

            return true;
        }

        // A value returned by value, against the function's return type -- a lambda's
        // own, through current_return_type.
        void RuleVisitor::check_return_conversion(const clang::ReturnStmt* statement)
        {
            if (!analysing_cpp() || (statement->getRetValue() == nullptr) ||
                context.getSourceManager().isInSystemMacro(statement->getReturnLoc()))
            {
                return;
            }

            const clang::QualType type = current_return_type();
            if (type.isNull() || type->isDependentType() || type->isReferenceType() ||
                type->isVoidType())
            {
                return;
            }

            AssignmentSite site;
            site.place  = AssignmentPlace::Return;
            site.anchor = statement;

            judge_numeric_assignment(statement->getRetValue(), type,
                                     numeric_type_of(type, context), site);
        }

        // A case label, against the adjusted type of the switch's condition -- the type
        // the language converts the condition to, promotion included, which is the
        // C++ term the standard uses (R352-D3, as the fidelity review amended it). A
        // label whose value does not fit that type is ill-formed, so on code that
        // compiles the clause finds only labels of another type whose value fits, which
        // are compliant, and it reports on a tree the compiler recovered.
        void RuleVisitor::check_case_label_conversions(const clang::SwitchStmt* statement)
        {
            const clang::Expr* condition = statement->getCond();
            if (!analysing_cpp() || (condition == nullptr) || condition->isTypeDependent() ||
                context.getSourceManager().isInSystemMacro(statement->getSwitchLoc()))
            {
                return;
            }

            const NumericType target = numeric_type_of(condition->getType(), context);
            if (target.kind == NumericKind::None)
            {
                return;
            }

            AssignmentSite site;
            site.place = AssignmentPlace::CaseLabel;

            for (const clang::SwitchCase* label = statement->getSwitchCaseList();
                 label != nullptr; label        = label->getNextSwitchCase())
            {
                const auto* value = llvm::dyn_cast<clang::CaseStmt>(label);
                if (value == nullptr)
                {
                    continue;
                }

                site.anchor = value;
                judge_numeric_assignment(value->getLHS(), condition->getType(), target, site);

                if (value->getRHS() != nullptr)
                {
                    judge_numeric_assignment(value->getRHS(), condition->getType(), target,
                                             site);
                }
            }
        }

        // The arguments of a call. Passed by value, each is an assignment to its
        // parameter; through an ellipsis, to its promoted type.
        //
        // Which regime: a call through a pointer to function or to member function is
        // overload-independent; a non-extensible one -- a qualified member call, the
        // explicit-object form of one whose object is written, a qualified call to a
        // static member, or a call to operator() -- is where its overloads agree at the
        // position; every other call
        // is extensible, and its argument must have the parameter's own type. That
        // includes an unqualified call inside the class, which the standard's own
        // example calls non-compliant; a call through a reference to function, which
        // the letter does not name (R352-D8); and an overloaded operator other than
        // operator(), member-only ones among them (R352-D2). A call a system header's
        // macro writes is the library's; one whose callee alone a system macro names --
        // Windows' MessageBox for MessageBoxA -- is the project's, so the guard is on the
        // parentheses (the fidelity review's amendment 7).
        void RuleVisitor::check_argument_conversions(const clang::CallExpr* call)
        {
            if (!analysing_cpp() || llvm::isa<clang::UserDefinedLiteral>(call) ||
                call->isTypeDependent())
            {
                return;
            }

            const clang::SourceManager& sources = context.getSourceManager();
            const auto* operation = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);
            const clang::SourceLocation written_at =
                (operation != nullptr) ? operation->getOperatorLoc() : call->getRParenLoc();
            if (sources.isInSystemMacro(written_at) ||
                sources.isInSystemHeader(sources.getExpansionLoc(call->getBeginLoc())))
            {
                return; // the library's call, or one in the library's own code
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();

            // A compiler builtin spelled '__builtin_' is not a function anyone declared,
            // and nor is one no declaration was ever written for -- MSVC's '__noop',
            // whose arguments are not even evaluated, and which MFC's TRACE and ATL's
            // ATLTRACE expand to in a release build. A library function Clang also knows
            // as a builtin, memcpy and the like, is declared, and so is an intrinsic a
            // header declares, _BitScanReverse among them; both are judged.
            if ((callee != nullptr) && (callee->getBuiltinID() != 0U))
            {
                bool written_somewhere = false;

                for (const clang::FunctionDecl* declaration : callee->redecls())
                {
                    if (!declaration->isImplicit())
                    {
                        written_somewhere = true;
                    }
                }

                if (!written_somewhere ||
                    (!context.BuiltinInfo.isPredefinedLibFunction(callee->getBuiltinID()) &&
                     callee->getDeclName().isIdentifier() &&
                     callee->getName().starts_with("__builtin")))
                {
                    return;
                }
            }

            const clang::FunctionProtoType* prototype       = nullptr;
            bool                            through_pointer = false;

            if (callee != nullptr)
            {
                prototype = callee->getType()->getAs<clang::FunctionProtoType>();
            }
            else if (const auto* member_call = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
            {
                prototype       = member_pointer_call_type(member_call);
                through_pointer = true;
            }
            else
            {
                const clang::Expr* target = call->getCallee()->IgnoreParenImpCasts();
                if (target == nullptr)
                {
                    return;
                }

                clang::QualType type        = target->getType();
                const auto*     indirection = llvm::dyn_cast<clang::UnaryOperator>(target);

                if ((indirection != nullptr) && (indirection->getOpcode() == clang::UO_Deref))
                {
                    through_pointer = true;
                }

                if (!type.isNull() && type->isPointerType())
                {
                    through_pointer = true;
                    type            = type->getPointeeType();
                }

                prototype = type.isNull() ? nullptr : type->getAs<clang::FunctionProtoType>();
            }

            if (prototype == nullptr)
            {
                return;
            }

            const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
            const bool  explicit_object =
                (method != nullptr) && method->isExplicitObjectMemberFunction();
            const uint32_t offset = leading_object_arguments(call);

            // Non-extensible, and the class whose overloads a lookup would find.
            bool                        non_extensible = false;
            const clang::CXXRecordDecl* naming         = nullptr;
            clang::DeclarationName      name;

            if ((callee != nullptr) && !through_pointer)
            {
                const clang::Expr* target = call->getCallee()->IgnoreParenImpCasts();

                if (operation != nullptr)
                {
                    if ((operation->getOperator() == clang::OO_Call) && (method != nullptr) &&
                        (call->getNumArgs() > 0U) && !call->getArg(0U)->getType().isNull())
                    {
                        non_extensible = true;
                        naming         = call->getArg(0U)->getType()->getAsCXXRecordDecl();
                        name           = callee->getDeclName();
                    }
                }
                else if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(target))
                {
                    if (!member->isImplicitAccess() || member->hasQualifier())
                    {
                        non_extensible = true;
                        naming         = llvm::dyn_cast<clang::CXXRecordDecl>(
                            member->getFoundDecl().getDecl()->getDeclContext());
                        name = member->getMemberNameInfo().getName();
                    }
                }
                else if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(target))
                {
                    // An explicit-object member function is called through a plain
                    // DeclRefExpr however the call was written: 's.f( x )' and
                    // 'this->f( x )' name their object, and 'f( x )' inside the class
                    // leaves it the implicit '*this', which is the unqualified call the
                    // standard's own example calls extensible.
                    const bool object_written = explicit_object && (call->getNumArgs() > 0U) &&
                                                !object_is_implicit_this(call->getArg(0U));

                    if ((method != nullptr) && (object_written || reference->hasQualifier()))
                    {
                        non_extensible = true;
                        naming         = llvm::dyn_cast<clang::CXXRecordDecl>(
                            reference->getFoundDecl()->getDeclContext());
                        name = reference->getNameInfo().getName();
                    }
                }
            }

            // How many arguments the call wrote, which is what "callable with the same
            // number of arguments" counts: not its object, and not a default argument.
            uint32_t written = 0U;
            for (uint32_t index = offset; index < call->getNumArgs(); ++index)
            {
                if (!llvm::isa<clang::CXXDefaultArgExpr>(call->getArg(index)))
                {
                    ++written;
                }
            }

            if (explicit_object && (written > 0U))
            {
                --written; // the object, which an explicit object parameter takes
            }

            const uint32_t parameters = prototype->getNumParams();

            AssignmentSite site;
            site.place  = AssignmentPlace::Argument;
            site.anchor = call;

            for (uint32_t index = offset; index < call->getNumArgs(); ++index)
            {
                const clang::Expr* argument  = call->getArg(index);
                const uint32_t     parameter = index - offset;

                if (llvm::isa<clang::CXXDefaultArgExpr>(argument) ||
                    (explicit_object && (parameter == 0U)))
                {
                    continue;
                }

                if (parameter >= parameters)
                {
                    if (prototype->isVariadic())
                    {
                        site.regime = AssignmentRegime::Ellipsis;
                        judge_ellipsis_argument(argument, site);
                    }

                    continue;
                }

                const clang::QualType type = prototype->getParamType(parameter);
                if (type.isNull() || type->isReferenceType() || type->isDependentType())
                {
                    continue; // by value only, the definition says
                }

                const NumericType target = numeric_type_of(type, context);
                if (target.kind == NumericKind::None)
                {
                    continue;
                }

                site.regime = AssignmentRegime::ExactType;
                if (through_pointer)
                {
                    site.regime = AssignmentRegime::Ordinary;
                }
                else if (non_extensible &&
                         overload_independent(naming, name, written,
                                              explicit_object ? (parameter - 1U) : parameter,
                                              type))
                {
                    site.regime = AssignmentRegime::Ordinary;
                }

                judge_numeric_assignment(argument, type, target, site);
            }
        }

        // An argument passed through an ellipsis, against its promoted type: the type
        // the call converted it to, or where the standard reads the argument otherwise
        // -- a bit-field read as an unsigned type of int's width -- the promoted type in
        // the standard's reading, which for such a field is its own.
        void RuleVisitor::judge_ellipsis_argument(const clang::Expr*    argument,
                                                  const AssignmentSite& site)
        {
            const clang::Expr* written = written_operand(argument);
            clang::QualType    target  = argument->getType();

            if ((written != nullptr) && !written->getType().isNull() &&
                written->getType()->isIntegralOrUnscopedEnumerationType() &&
                standard_reading_differs(written))
            {
                target = standard_promoted_type_of(written);
            }

            judge_numeric_assignment(argument, target, numeric_type_of(target, context), site);
        }

        // The arguments of a constructor call -- explicit, temporary, list, a base's or
        // a delegating one, or the implicit converting call that turns an argument into
        // a class. A constructor is not one of the non-extensible calls, so each
        // argument must have its parameter's own type (R352-D2), under the exception for
        // a constructor callable with one numeric argument. Copy and move constructors
        // take references, which are not assignments.
        void
        RuleVisitor::check_constructor_argument_conversions(const clang::CXXConstructExpr* expr)
        {
            const clang::CXXConstructorDecl* constructor = expr->getConstructor();
            const clang::SourceManager&      sources     = context.getSourceManager();
            if (!analysing_cpp() || (constructor == nullptr) || (expr->getNumArgs() == 0U) ||
                constructor->isCopyOrMoveConstructor() || expr->isTypeDependent() ||
                sources.isInSystemMacro(expr->getLocation()) ||
                sources.isInSystemHeader(sources.getExpansionLoc(expr->getBeginLoc())))
            {
                return;
            }

            const auto* prototype = constructor->getType()->getAs<clang::FunctionProtoType>();
            if (prototype == nullptr)
            {
                return;
            }

            const uint32_t parameters = prototype->getNumParams();

            AssignmentSite site;
            site.place  = AssignmentPlace::Argument;
            site.anchor = expr;

            bool asked     = false;
            bool permitted = false;

            for (uint32_t index = 0U; index < expr->getNumArgs(); ++index)
            {
                const clang::Expr* argument = expr->getArg(index);
                if (llvm::isa<clang::CXXDefaultArgExpr>(argument))
                {
                    continue;
                }

                if (index >= parameters)
                {
                    if (prototype->isVariadic())
                    {
                        site.regime             = AssignmentRegime::Ellipsis;
                        site.widening_permitted = false;
                        judge_ellipsis_argument(argument, site);
                    }

                    continue;
                }

                const clang::QualType type = prototype->getParamType(index);
                if (type.isNull() || type->isReferenceType() || type->isDependentType())
                {
                    continue;
                }

                const NumericType target = numeric_type_of(type, context);
                if (target.kind == NumericKind::None)
                {
                    continue;
                }

                if (!asked)
                {
                    permitted = constructor_widening_permitted(constructor);
                    asked     = true;
                }

                site.regime             = AssignmentRegime::ExactType;
                site.widening_permitted = permitted;
                judge_numeric_assignment(argument, type, target, site);
            }
        }

        // What a new-expression initializes with, recorded before its children are
        // visited (the traversal is pre-order) so that the list visitor passes it over.
        void RuleVisitor::note_allocation_initializer(const clang::CXXNewExpr* expr)
        {
            if (analysing_cpp() && expr->hasInitializer())
            {
                collect_allocation_lists(expr->getInitializer(), allocation_initializers, 0U);
            }
        }
    } // namespace detail
} // namespace envy_ast
