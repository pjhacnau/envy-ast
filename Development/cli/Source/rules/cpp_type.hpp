/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: cpp_type.hpp
* Description: The type categories MISRA C++:2023 chapter 7 reasons in, and the
*              small set of questions its rules ask of an expression.
*
* Comment: This is NOT the C essential-type model wearing a different name, and
*          the difference is why essential_type.hpp could not be reused.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <cstdint>

#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/AST/Expr.h>
#include <clang/AST/Type.h>
#include <llvm/Support/Casting.h>

namespace envy_ast
{
    namespace detail
    {
        /*
         *   Which of MISRA C++ chapter 7's categories a type belongs to.
         *
         *   Ordinary Clang predicates answer most of this, but not in one place and
         *   not with these boundaries: isCharType() says yes to signed char, and
         *   isSignedIntegerType() says yes to bool and to a plain char on a target
         *   where char is signed. Every chapter 7 rule needs the boundaries the
         *   standard drew, so they are drawn once, here.
         */
        enum class CppCategory : uint8_t
        {
            Other,       // pointers, classes, void, anything the chapter does not name
            Bool,        // bool, and nothing else
            Character,   // char, wchar_t, char8_t, char16_t, char32_t
            Enumeration, // scoped or unscoped
            Signed,      // the signed integer types, including signed char
            Unsigned,    // the unsigned integer types, including unsigned char
            Floating
        };

        /**
         * @brief The chapter 7 category of a type.
         * @param type The type, which may be null inside an uninstantiated template.
         * @return     Its category, or Other when the chapter does not name it.
         */
        inline CppCategory cpp_category_of(clang::QualType type)
        {
            if (type.isNull())
            {
                return CppCategory::Other;
            }

            const clang::Type* canonical = type.getCanonicalType().getTypePtrOrNull();
            if (canonical == nullptr)
            {
                return CppCategory::Other;
            }

            if (canonical->isBooleanType())
            {
                return CppCategory::Bool;
            }

            if (canonical->isEnumeralType())
            {
                return CppCategory::Enumeration;
            }

            if (canonical->isFloatingType())
            {
                return CppCategory::Floating;
            }

            const auto* builtin = llvm::dyn_cast<clang::BuiltinType>(canonical);
            if (builtin != nullptr)
            {
                switch (builtin->getKind())
                {
                // Plain char and the wide character types. Note that signed char
                // and unsigned char are deliberately absent: they are spelled to
                // say "small integer", and Rule 7.0.3's example agrees.
                case clang::BuiltinType::Char_S:
                case clang::BuiltinType::Char_U:
                case clang::BuiltinType::WChar_S:
                case clang::BuiltinType::WChar_U:
                case clang::BuiltinType::Char8:
                case clang::BuiltinType::Char16:
                case clang::BuiltinType::Char32:
                    return CppCategory::Character;

                default:
                    break;
                }
            }

            if (canonical->isSignedIntegerType())
            {
                return CppCategory::Signed;
            }

            if (canonical->isUnsignedIntegerType())
            {
                return CppCategory::Unsigned;
            }

            return CppCategory::Other;
        }

        /**
         * @brief Whether a type is bool.
         * @param type The type.
         * @return     True for bool and nothing else.
         */
        inline bool is_cpp_bool(clang::QualType type)
        {
            return cpp_category_of(type) == CppCategory::Bool;
        }

        /**
         * @brief Whether a type is in the character category.
         * @param type The type.
         * @return     True for char, wchar_t, char8_t, char16_t and char32_t.
         */
        inline bool is_cpp_character(clang::QualType type)
        {
            return cpp_category_of(type) == CppCategory::Character;
        }

        /**
         * @brief The enumeration a type names, or nullptr.
         * @param type The type.
         * @return     Its EnumDecl, or nullptr when the type is not an enumeration.
         */
        inline const clang::EnumDecl* enum_behind(clang::QualType type)
        {
            if (type.isNull())
            {
                return nullptr;
            }

            const auto* enumeral = type.getCanonicalType()->getAs<clang::EnumType>();

            return (enumeral != nullptr) ? enumeral->getDecl() : nullptr;
        }

        /**
         * @brief Whether a type is an unscoped enumeration with no fixed underlying type.
         * @param type The type.
         * @return     True when Rule 10.2.3 governs expressions of this type.
         *
         * Both halves matter. A *scoped* enumeration will not convert implicitly at
         * all, so the language already enforces what the rule asks; and an unscoped one
         * with a fixed underlying type has a range the program can rely on, which is
         * the whole of the rule's objection.
         */
        inline bool is_unfixed_unscoped_enum(clang::QualType type)
        {
            const clang::EnumDecl* declaration = enum_behind(type);

            return (declaration != nullptr) && !declaration->isScoped() &&
                   !declaration->isFixed();
        }

        /**
         * @brief The operand as the programmer wrote it, before any implicit conversion.
         * @param expr The expression, which may be null.
         * @return     The written operand, or null if @p expr was null.
         *
         * Chapter 7 judges the type *before* integral promotion — the whole of Rule
         * 7.0.4's reasoning is that a reader should not have to work out what promotion
         * did — so no rule here may read the type Clang handed the operator.
         */
        inline const clang::Expr* written_operand(const clang::Expr* expr)
        {
            return (expr != nullptr) ? expr->IgnoreParenImpCasts() : nullptr;
        }

        /**
         * @brief Whether an expression names a bit-field exactly one bit wide.
         * @param expr The expression, which may be null.
         * @return     True when it does.
         *
         * Rules 7.0.1 and 7.0.2 both except this, in the same words and for the same
         * reason: writing a Boolean into a one-bit register field, and reading it back,
         * is how hardware is addressed and there is nothing to be confused about.
         */
        inline bool is_single_bit_field(const clang::Expr* expr)
        {
            const clang::Expr* written = written_operand(expr);
            if (written == nullptr)
            {
                return false;
            }

            const clang::FieldDecl* field = written->getSourceBitField();

            // A width that depends on a template parameter has no value to read, and
            // getBitWidthValue requires one.
            return (field != nullptr) && field->hasConstantIntegerBitWidth() &&
                   (field->getBitWidthValue() == 1U);
        }

        /*
         *   The three numeric kinds MISRA C++'s built-in type rules tell apart, and the
         *   answer for everything else.
         *
         *   Rules 7.0.5 and 7.0.6 speak of numeric types only: the integral category,
         *   signed char and unsigned char among it, and the floating one. A Boolean, a
         *   character and an unscoped enumeration with no fixed underlying type are
         *   other rules' business -- 7.0.1, 7.0.3 and 10.2.3 -- so that one operand is
         *   one finding.
         */
        enum class NumericKind : uint8_t
        {
            None,     // not a numeric type
            Signed,   // a signed integer type
            Unsigned, // an unsigned integer type
            Floating  // float, double, long double
        };

        /*
         *   A numeric type as the built-in type rules consider it: cv- and
         *   ref-qualifiers dropped, aliases of one type equal, an unscoped
         *   enumeration with a fixed underlying type read as that type, and a
         *   bit-field read as the smallest integer type of its signedness able to
         *   hold every value it can hold -- 'uint32_t b: 2' is an 8-bit unsigned
         *   type, and where the declared type is one of the smallest, as 'unsigned
         *   long b: 32' is beside 'unsigned int' on this target, the declared type.
         *   'field_width' keeps the bit-field's own width, which Rule 7.0.6 measures
         *   a constant against.
         */
        struct NumericType
        {
            NumericKind     kind        = NumericKind::None;
            uint64_t        width       = 0U;
            uint32_t        field_width = 0U;
            clang::QualType type;
        };

        /**
         * @brief The type the built-in type rules read an expression of a type as.
         * @param type The type, which may be null or dependent.
         * @return     The underlying type of an unscoped enumeration with a fixed
         *             underlying type; @p type itself otherwise.
         */
        inline clang::QualType built_in_rule_type(clang::QualType type)
        {
            const clang::EnumDecl* declaration = enum_behind(type);
            if ((declaration != nullptr) && !declaration->isScoped() && declaration->isFixed())
            {
                return declaration->getIntegerType();
            }

            return type;
        }

        /**
         * @brief Which numeric kind a type is, as the built-in type rules read it.
         * @param type The type, which may be null, dependent or a reference.
         * @return     Its kind, or None for a type that is not numeric.
         */
        inline NumericKind numeric_kind_of(clang::QualType type)
        {
            if (type.isNull())
            {
                return NumericKind::None;
            }

            const clang::QualType plain = type.getNonReferenceType();
            if (plain.isNull() || plain->isDependentType())
            {
                return NumericKind::None;
            }

            switch (cpp_category_of(built_in_rule_type(plain)))
            {
            case CppCategory::Signed:
                return NumericKind::Signed;

            case CppCategory::Unsigned:
                return NumericKind::Unsigned;

            case CppCategory::Floating:
                return NumericKind::Floating;

            default:
                return NumericKind::None;
            }
        }

        /**
         * @brief A type as the built-in type rules consider it.
         * @param type    The type, which may be null, dependent or a reference.
         * @param context The AST context, for the width.
         * @return        The numeric type, whose kind is None when @p type is not one.
         */
        NumericType numeric_type_of(clang::QualType type, const clang::ASTContext& context);

        /**
         * @brief A member's type as the built-in type rules consider it, bit-fields
         *        read as the smallest integer type that holds them.
         * @param field   The member.
         * @param context The AST context.
         * @return        The numeric type, whose kind is None when the member is not
         *                numeric or its width depends on a template parameter.
         */
        NumericType numeric_type_of_field(const clang::FieldDecl*  field,
                                          const clang::ASTContext& context);

        /**
         * @brief An expression's type as the built-in type rules consider it.
         * @param expr    The expression as written, which may be null.
         * @param context The AST context.
         * @return        The numeric type of the bit-field it reads, or of its type.
         */
        NumericType numeric_type_of_expr(const clang::Expr*       expr,
                                         const clang::ASTContext& context);

        /**
         * @brief Whether two numeric types are one type to the built-in type rules.
         * @param left  One type.
         * @param right The other.
         * @return      True when both are numeric and their adjusted types are equal.
         */
        bool same_numeric_type(const NumericType& left, const NumericType& right);

        /**
         * @brief Whether the standard's reading of a bit-field promotes it otherwise
         *        than the language does.
         * @param type    The numeric type of an operand.
         * @param context The AST context.
         * @return        True for an unsigned bit-field the language promotes to int
         *                and the standard reads as an unsigned type of int's width.
         *
         * The language promotes every bit-field narrower than int to int; the standard
         * reads 'uint32_t addr: 24' as a 32-bit unsigned type, which is not promoted at
         * all. Every other bit-field is promoted alike either way.
         */
        bool promotes_otherwise(const NumericType& type, const clang::ASTContext& context);

        /**
         * @brief The type the usual arithmetic conversions give two promoted operands.
         * @param left    One promoted operand type.
         * @param right   The other.
         * @param context The AST context.
         * @return        The common type, canonical; null when either is not arithmetic.
         */
        clang::QualType usual_arithmetic_type(clang::QualType left, clang::QualType right,
                                              const clang::ASTContext& context);
    } // namespace detail
} // namespace envy_ast
