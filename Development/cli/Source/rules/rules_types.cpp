/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_types.cpp
* Description: Detectors for MISRA C:2025 chapter 6 (Types) — the bit-field
*              rules.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      A bit-field width is
*                                    read only once it is
*                                    constant
********************************************************************************
*/

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R073 · MISRA C:2025 Rule 6.1 — a bit-field must be declared with a type whose
        // signedness is explicit. Plain int, plain char and an enumeration all leave it
        // to the implementation whether the top bit is a sign bit, so a field can read
        // back negative on one compiler and positive on another.
        //
        // The Boolean type is permitted, and so is a typedef that names an appropriate
        // type — the rule says as much, which is also what makes the fixed-width types
        // the natural way to write a bit-field. Until 2026-10-17 ANY typedef was taken as
        // appropriate without a look at what it named, and the type was judged from its
        // text, which a macro hides: 'typedef int s_t;', a typedef of plain char or of
        // an enumeration, and a field written through '#define PLAIN int' were all
        // passed. Now the written type is followed through every typedef to where the
        // type itself is spelled, and asked there.
        //
        // One family of system typedef is taken on its name, as before: <stdint.h>'s
        // signed integer types. The library defines int32_t as a signed type by
        // definition, and some implementations spell it 'typedef int int32_t;' -- MSVC's
        // header does, and Clang's freestanding one through a predefined macro that
        // expands to plain int. Whether a bit-field of such a type is plain int for this
        // rule is a reading of the rule the user has not been asked to make, so the
        // names stay accepted. Every other typedef, a system header's included -- the
        // Windows SDK's BOOL is plain int -- is followed.
        //
        // C90's narrower set -- signed int and unsigned int only -- is not applied: the
        // rule's C99 set is asked of every edition, as it always was here, and that
        // narrowing waits on the user. R405 · MISRA C++:2023 Rule 12.2.2 — a bit-field
        // must have a type whose width and signedness are known. Signed and unsigned
        // integer types are appropriate, as is bool, and so is an enumeration with a
        // fixed underlying integer type provided every enumerator fits in the field.
        //
        // The character types are not: it is implementation-defined whether plain char
        // and wchar_t are signed, and the fixed-width character types exist to hold code
        // points rather than numbers. An unscoped enumeration without a fixed underlying
        // type is not appropriate either, since both its signedness and the number of
        // bits it needs are then implementation-defined.
        //
        // This is *not* MISRA C's Rule 6.1, which is why it has a detector of its own:
        // the two standards allow different sets, and C judges the type as written while
        // C++ asks what the type is.
        void RuleVisitor::check_cpp_bitfield_type(const clang::FieldDecl* field)
        {
            const clang::QualType type = field->getType();
            if (type.isNull() || type->isBooleanType())
            {
                return;
            }

            if (const clang::EnumType* enumeration = type->getAs<clang::EnumType>())
            {
                const clang::EnumDecl* declaration = enumeration->getDecl();
                if (!declaration->isFixed())
                {
                    reporter.report("R405", field->getLocation(),
                                    "This bit-field has an enumeration type with no fixed "
                                    "underlying type, so both its signedness and the number "
                                    "of bits it needs are chosen by the implementation.");
                    return;
                }

                if (!enumerators_fit(declaration, field))
                {
                    reporter.report("R405", field->getLocation(),
                                    "This bit-field is too narrow for every enumerator of "
                                    "its type, so some of them cannot be stored in it.");
                }

                return;
            }

            if (is_plain_char(type) || type->isWideCharType() || type->isChar16Type() ||
                type->isChar32Type())
            {
                reporter.report("R405", field->getLocation(),
                                "This bit-field has a character type. Whether plain char and "
                                "wchar_t are signed is implementation-defined, and the "
                                "fixed-width character types exist to hold code points "
                                "rather than numbers — use an integer type that states its "
                                "signedness.");
                return;
            }

            if (!type->isIntegerType())
            {
                reporter.report("R405", field->getLocation(),
                                "This bit-field does not have an integer, enumeration or "
                                "bool type.");
            }
        }

        // Whether every enumerator of the type fits in the field's width.
        bool RuleVisitor::enumerators_fit(const clang::EnumDecl*  declaration,
                                          const clang::FieldDecl* field) const
        {
            // A width that depends on a template parameter has no value to compare
            // until the template is instantiated, and getBitWidthValue requires one.
            if (!field->hasConstantIntegerBitWidth())
            {
                return true;
            }

            const unsigned int width = field->getBitWidthValue();
            if (width == 0U)
            {
                return true;
            }

            for (const clang::EnumConstantDecl* constant : declaration->enumerators())
            {
                const llvm::APSInt value = constant->getInitVal();
                if (value.getActiveBits() > width)
                {
                    return false;
                }
            }

            return true;
        }

        void RuleVisitor::check_bitfield_type(const clang::FieldDecl* field)
        {
            const clang::TypeSourceInfo* info = field->getTypeSourceInfo();
            if (info == nullptr)
            {
                return;
            }

            if (!is_appropriate_bitfield_type(info->getTypeLoc()))
            {
                reporter.report("R073", field->getLocation(), bitfield_type_message());
            }
        }

        // Whether a bit-field type, as written, is one the rule permits -- answered
        // where the type is finally spelled, through qualifiers, parentheses and every
        // typedef on the way. A form this cannot follow to a builtin type (typeof, say)
        // is passed over rather than guessed at.
        bool RuleVisitor::is_appropriate_bitfield_type(clang::TypeLoc written) const
        {
            clang::TypeLoc                current = written;
            clang::TypedefTypeLoc         alias;
            const clang::TypedefNameDecl* name    = nullptr;
            const clang::TypeSourceInfo*  aliased = nullptr;
            uint32_t                      depth   = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                if (current.isNull())
                {
                    return true;
                }

                if (const auto qualified = current.getAs<clang::QualifiedTypeLoc>())
                {
                    current = qualified.getUnqualifiedLoc();
                    continue;
                }

                if (const auto parenthesised = current.getAs<clang::ParenTypeLoc>())
                {
                    current = parenthesised.getInnerLoc();
                    continue;
                }

                if (const auto attributed = current.getAs<clang::AttributedTypeLoc>())
                {
                    current = attributed.getModifiedLoc();
                    continue;
                }

                if (const auto macro = current.getAs<clang::MacroQualifiedTypeLoc>())
                {
                    current = macro.getInnerLoc();
                    continue;
                }

                alias = current.getAs<clang::TypedefTypeLoc>();
                if (alias.isNull())
                {
                    break;
                }

                name = alias.getDecl();
                if ((name == nullptr) || is_signed_stdint_typedef(name))
                {
                    return true;
                }

                aliased = name->getTypeSourceInfo();
                if (aliased == nullptr)
                {
                    return true;
                }

                current = aliased->getTypeLoc();
            }

            const clang::QualType type = current.getType();
            if (type.isNull() || type->isBooleanType())
            {
                return true;
            }

            if (type->isEnumeralType() || is_plain_char(type))
            {
                return false;
            }

            const auto builtin = current.getAs<clang::BuiltinTypeLoc>();
            if (builtin.isNull() || !type->isIntegerType())
            {
                return true; // not judged here, or a constraint the compiler catches
            }

            return builtin.hasWrittenSignSpec();
        }

        // One of <stdint.h>'s signed integer typedefs, declared by the implementation:
        // intN_t, int_leastN_t, int_fastN_t, intmax_t or intptr_t, in a system header.
        bool RuleVisitor::is_signed_stdint_typedef(const clang::TypedefNameDecl* name) const
        {
            if ((name->getIdentifier() == nullptr) ||
                !context.getSourceManager().isInSystemHeader(name->getLocation()))
            {
                return false;
            }

            llvm::StringRef spelled = name->getName();
            if (!spelled.consume_front("int") || !spelled.consume_back("_t"))
            {
                return false;
            }

            if ((spelled == "max") || (spelled == "ptr"))
            {
                return true;
            }

            if (!spelled.consume_front("_least"))
            {
                static_cast<void>(spelled.consume_front("_fast"));
            }

            return !spelled.empty() &&
                   llvm::all_of(spelled,
                                [](char digit) { return (digit >= '0') && (digit <= '9'); });
        }

        // Plain char is a third type, distinct from both signed char and unsigned char,
        // and which of the two it behaves as is implementation-defined — so a plain char
        // bit-field can never satisfy 6.1.
        bool RuleVisitor::is_plain_char(clang::QualType type)
        {
            const auto* builtin = type->getAs<clang::BuiltinType>();

            return (builtin != nullptr) &&
                   ((builtin->getKind() == clang::BuiltinType::Char_S) ||
                    (builtin->getKind() == clang::BuiltinType::Char_U));
        }

        // R074 · MISRA C:2025 Rule 6.2 — a named bit-field one bit wide must not have a
        // signed type: its only bit is the sign bit, so the field can represent nothing
        // but zero and minus one, never the value one the code appears to store. An
        // unnamed field is padding and holds no value, so it is outside the rule.
        void RuleVisitor::check_single_bit_signed(const clang::FieldDecl* field)
        {
            if (field->getName().empty())
            {
                return;
            }

            const clang::QualType type = field->getType();
            if (type.isNull() || !type->isSignedIntegerType())
            {
                return;
            }

            const clang::Expr* width = field->getBitWidth();
            if (width == nullptr)
            {
                return;
            }

            clang::Expr::EvalResult bits;
            if (!const_int(width, bits, context))
            {
                return;
            }

            if (bits.Val.getInt() == 1)
            {
                reporter.report(twin("R074", "R406"), field->getLocation(),
                                single_bit_signed_message());
            }
        }

        // R075 · MISRA C:2025 Rule 6.3 — a union must not declare a bit-field member.
        // How bit-fields are allocated within their storage unit is
        // implementation-defined, so overlaying one with the union's other members gives
        // a layout that cannot be reasoned about portably. A structure that happens to
        // be a union member is a sub-object of its own and is not affected, which
        // testing the field's immediate parent gives for free.
        void RuleVisitor::check_bitfield_in_union(const clang::FieldDecl* field)
        {
            const clang::RecordDecl* parent = field->getParent();

            if ((parent != nullptr) && parent->isUnion())
            {
                reporter.report("R075", field->getLocation(), bitfield_union_message());
            }
        }

        std::string RuleVisitor::bitfield_type_message()
        {
            return "This bit-field's type does not state its signedness, so whether the "
                   "top bit is a sign bit is left to the implementation; declare it with "
                   "an explicitly signed or unsigned integer type, or with the Boolean "
                   "type for a single flag.";
        }

        std::string RuleVisitor::single_bit_signed_message()
        {
            return "This named bit-field is one bit wide and has a signed type, so its "
                   "only bit is the sign bit: it can hold zero and minus one, never the "
                   "value one it appears to store. Make it unsigned, or use the Boolean "
                   "type.";
        }

        std::string RuleVisitor::bitfield_union_message()
        {
            return "This bit-field is a member of a union; how bit-fields are placed "
                   "within their storage unit is implementation-defined, so what the "
                   "union's other members see cannot be reasoned about portably.";
        }
    } // namespace detail
} // namespace envy_ast
