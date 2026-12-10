/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: cpp_type.cpp
* Description: The numeric type MISRA C++:2023's built-in type rules reason in —
*              implementation.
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
#include "cpp_type.hpp"

#include <cstdint>

#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/AST/Expr.h>
#include <clang/AST/Type.h>

namespace envy_ast
{
    namespace detail
    {
        NumericType numeric_type_of(clang::QualType type, const clang::ASTContext& context)
        {
            NumericType result;

            result.kind = numeric_kind_of(type);
            if (result.kind == NumericKind::None)
            {
                return result;
            }

            const clang::QualType adjusted = built_in_rule_type(type.getNonReferenceType())
                                                 .getCanonicalType()
                                                 .getUnqualifiedType();

            result.width = type_width(adjusted, context);
            if (result.width == 0U)
            {
                result.kind = NumericKind::None;
                return result;
            }

            result.type = adjusted;

            return result;
        }

        NumericType numeric_type_of_field(const clang::FieldDecl*  field,
                                          const clang::ASTContext& context)
        {
            NumericType result;

            if (field == nullptr)
            {
                return result;
            }

            result = numeric_type_of(field->getType(), context);
            if (!field->isBitField() || (result.kind == NumericKind::None) ||
                (result.kind == NumericKind::Floating))
            {
                return result;
            }

            // A width written in terms of a template parameter has no value until the
            // template is instantiated, and getBitWidthValue requires one.
            if (!field->hasConstantIntegerBitWidth())
            {
                result.kind = NumericKind::None;
                return result;
            }

            const uint32_t bits    = field->getBitWidthValue();
            uint32_t       rounded = 64U;

            if (bits <= 8U)
            {
                rounded = 8U;
            }
            else if (bits <= 16U)
            {
                rounded = 16U;
            }
            else if (bits <= 32U)
            {
                rounded = 32U;
            }

            if (static_cast<uint64_t>(rounded) >= result.width)
            {
                // The declared type is already one of the smallest that hold the field,
                // and where two types of that width tie -- 'unsigned long' and 'unsigned
                // int' on this target -- the rule does not choose the other: 'unsigned
                // long full: 32' passed to an 'unsigned long' parameter converts nothing.
                result.field_width = bits;

                return result;
            }

            const clang::QualType smallest = context.getIntTypeForBitwidth(
                rounded, (result.kind == NumericKind::Signed) ? 1U : 0U);
            if (smallest.isNull())
            {
                return result;
            }

            result.type        = smallest.getCanonicalType().getUnqualifiedType();
            result.width       = rounded;
            result.field_width = bits;

            return result;
        }

        NumericType numeric_type_of_expr(const clang::Expr*       expr,
                                         const clang::ASTContext& context)
        {
            if ((expr == nullptr) || expr->isTypeDependent())
            {
                return NumericType();
            }

            const clang::FieldDecl* field = expr->getSourceBitField();
            if (field != nullptr)
            {
                return numeric_type_of_field(field, context);
            }

            return numeric_type_of(expr->getType(), context);
        }

        bool same_numeric_type(const NumericType& left, const NumericType& right)
        {
            return (left.kind != NumericKind::None) && (right.kind != NumericKind::None) &&
                   (left.type == right.type);
        }

        bool promotes_otherwise(const NumericType& type, const clang::ASTContext& context)
        {
            const uint64_t int_width = context.getIntWidth(context.IntTy);

            return (type.field_width != 0U) && (type.kind == NumericKind::Unsigned) &&
                   (type.width >= int_width) &&
                   (static_cast<uint64_t>(type.field_width) < int_width);
        }

        clang::QualType usual_arithmetic_type(clang::QualType left, clang::QualType right,
                                              const clang::ASTContext& context)
        {
            if (left.isNull() || right.isNull())
            {
                return clang::QualType();
            }

            const clang::QualType a = left.getCanonicalType().getUnqualifiedType();
            const clang::QualType b = right.getCanonicalType().getUnqualifiedType();

            const bool a_real = a->isRealFloatingType();
            const bool b_real = b->isRealFloatingType();

            if ((!a_real && !a->isIntegerType()) || (!b_real && !b->isIntegerType()))
            {
                return clang::QualType(); // a complex, vector or enumeration type
            }

            if (a == b)
            {
                return a;
            }

            if (a_real && b_real)
            {
                return (context.getFloatingTypeOrder(a, b) >= 0) ? a : b;
            }

            if (a_real)
            {
                return a;
            }

            if (b_real)
            {
                return b;
            }

            const bool a_signed = a->isSignedIntegerType();
            const bool b_signed = b->isSignedIntegerType();

            if (a_signed == b_signed)
            {
                return (context.getIntegerTypeOrder(a, b) >= 0) ? a : b;
            }

            const clang::QualType unsigned_type = a_signed ? b : a;
            const clang::QualType signed_type   = a_signed ? a : b;

            if (context.getIntegerTypeOrder(unsigned_type, signed_type) >= 0)
            {
                return unsigned_type;
            }

            if (context.getIntWidth(signed_type) > context.getIntWidth(unsigned_type))
            {
                return signed_type;
            }

            return context.getCorrespondingUnsignedType(signed_type);
        }
    } // namespace detail
} // namespace envy_ast
