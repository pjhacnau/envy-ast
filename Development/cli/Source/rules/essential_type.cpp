/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: essential_type.cpp
* Description: The essential type model — implementation.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      A library function's
*                                    own macro read as a
*                                    call of the function
* 10.12.2026    Iaroslav Zaikin      A bit-field width is
*                                    read only once it is
*                                    constant
********************************************************************************
*/

#include "const_eval.hpp"
#include "essential_type.hpp"

#include <cstdint>

#include <clang/Basic/SourceManager.h>
#include <clang/Lex/Lexer.h>

#include <llvm/ADT/APSInt.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/Casting.h>

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // The project's own Boolean typedef, if it declared one. Written once before
            // the per-TU threads start and only read afterwards -- see the note on
            // set_boolean_type_name in the header.
            std::string g_boolean_type_name;

            // Whether a type is spelled with the configured Boolean typedef, anywhere in
            // its typedef chain. The chain matters: a project that writes
            // `typedef bool_t flag_t;` means the same thing by both names, and the
            // canonical type is `unsigned char` either way, so only the spelling can say.
            bool names_configured_boolean(clang::QualType type)
            {
                if (g_boolean_type_name.empty() || type.isNull())
                {
                    return false;
                }

                const clang::Type*        current = type.getTypePtrOrNull();
                const clang::TypedefType* alias   = nullptr;

                while (current != nullptr)
                {
                    alias = llvm::dyn_cast<clang::TypedefType>(current);
                    if (alias == nullptr)
                    {
                        return false;
                    }

                    if (alias->getDecl()->getName() == g_boolean_type_name)
                    {
                        return true;
                    }

                    current = alias->getDecl()->getUnderlyingType().getTypePtrOrNull();
                }

                return false;
            }

            // Whether a character constant holds a single character, read off its
            // spelling: the AST keeps the value and not the count, and the value cannot
            // tell 'ab' from a single character whose code needs more than eight bits.
            // An escape sequence is one character however many characters spell it. A
            // constant of a wide or Unicode form is left as one character, which is how
            // the model has always read it; only the plain form is counted.
            bool is_single_character_constant(const clang::CharacterLiteral* literal,
                                              clang::ASTContext&             context)
            {
                if (literal->getKind() != clang::CharacterLiteralKind::Ascii)
                {
                    return true;
                }

                const clang::SourceManager& sources = context.getSourceManager();
                const clang::SourceLocation where =
                    sources.getSpellingLoc(literal->getBeginLoc());

                llvm::SmallVector<char, 16> buffer;
                bool                        invalid = false;
                const llvm::StringRef       text    = clang::Lexer::getSpelling(
                    where, buffer, sources, context.getLangOpts(), &invalid);

                const std::size_t open = text.find('\'');
                if (invalid || (open == llvm::StringRef::npos))
                {
                    return true;
                }

                std::size_t index = open + 1U;
                uint32_t    count = 0U;
                char        next  = '\0';

                while ((index < text.size()) && (text[index] != '\''))
                {
                    ++count;

                    if (text[index] != '\\')
                    {
                        ++index;
                        continue;
                    }

                    ++index; // past the backslash
                    if (index >= text.size())
                    {
                        break;
                    }

                    next = text[index];
                    ++index;

                    if ((next == 'x') || (next == 'u') || (next == 'U'))
                    {
                        while ((index < text.size()) && llvm::isHexDigit(text[index]))
                        {
                            ++index;
                        }
                    }
                    else if ((next >= '0') && (next <= '7'))
                    {
                        // Up to three octal digits in all, the first already consumed.
                        if ((index < text.size()) && (text[index] >= '0') &&
                            (text[index] <= '7'))
                        {
                            ++index;

                            if ((index < text.size()) && (text[index] >= '0') &&
                                (text[index] <= '7'))
                            {
                                ++index;
                            }
                        }
                    }
                }

                return count <= 1U;
            }
        } // namespace

        // Which unary operators hand their operand's essential type on, and for which
        // operand categories. Only three do, and each only within its own category:
        // unary + for a signed or unsigned operand (D.7.6), unary - for a signed one
        // (D.7.7), and ~ for an unsigned one (D.7.5); the two real-arithmetic ones also
        // carry a floating operand, whose standard type is already that type. Everything
        // else -- a dereference, an address-of, an increment, and those three outside
        // their category -- takes its own standard type.
        //
        // Category and width both ask this, and share it deliberately: the two
        // disagreeing about one construct is how the bit-field defect happened.
        bool unary_carries_operand_type(clang::UnaryOperatorKind kind,
                                        EssentialCategory        operand)
        {
            if ((kind == clang::UO_Plus) &&
                (is_numeric_integer_category(operand) || is_floating_category(operand)))
            {
                return true;
            }

            if ((kind == clang::UO_Minus) &&
                ((operand == EssentialCategory::Signed) || is_floating_category(operand)))
            {
                return true;
            }

            return (kind == clang::UO_Not) && (operand == EssentialCategory::Unsigned);
        }

        void set_boolean_type_name(const std::string& name)
        {
            g_boolean_type_name = name;
        }

        const std::string& boolean_type_name()
        {
            return g_boolean_type_name;
        }

        // The Standard's own Boolean constants. In C99 <stdbool.h> defines `true` as 1 and
        // `false` as 0, so what reaches the tree is an ordinary int literal and the model
        // would call it essentially signed -- which makes `while ( true )` a Rule 14.4
        // violation, where it is compliant. The two names carry Boolean meaning and the
        // model says so.
        //
        // The macro must be the Standard's, not a project's own spelling of the
        // name. The test is where the literal was WRITTEN -- the spelling location
        // of a token produced by expanding <stdbool.h>'s macro is inside that header,
        // which is a system header, while a project's `#define true 1` spells its 1
        // in the project's own file. That distinction is load-bearing: a project
        // defining `TRUE` as `(1U)` and assigning it to a bool_t object makes a real Rule
        // 10.3 finding, one embedded reference build 256 times, and the compliant fix is to
        // type the macro rather than to have the analyser assume its meaning.
        //
        // C++ never reaches this: there `true` is a keyword and the node is a
        // CXXBoolLiteralExpr, whose type is already Boolean.
        bool is_standard_boolean_constant(const clang::Expr* inner, clang::ASTContext& context)
        {
            const auto* literal = llvm::dyn_cast<clang::IntegerLiteral>(inner);

            if (literal == nullptr)
            {
                return false;
            }

            const clang::SourceLocation location = literal->getBeginLoc();

            if (!location.isMacroID())
            {
                return false;
            }

            const clang::SourceManager& sources = context.getSourceManager();
            const llvm::StringRef       name =
                clang::Lexer::getImmediateMacroName(location, sources, context.getLangOpts());

            if ((name != "true") && (name != "false"))
            {
                return false;
            }

            return sources.isInSystemHeader(sources.getSpellingLoc(location));
        }

        // Whether an enumeration is the one the project's configured Boolean typedef
        // names. Appendix D.6.2 gives such an enumeration's constants the essential type
        // essentially Boolean, which is the only way 'B_TRUE' can be the Boolean true
        // that an object of the same typedef already is (names_configured_boolean).
        // Until 2026-10-17 they read as an enumeration of their own, so a project that
        // declared 'typedef enum { B_FALSE, B_TRUE } bool_t;' and said so had
        // 'while ( B_TRUE )' reported by Rule 14.4 and Rule 14.3, and 'flag = B_TRUE;'
        // by Rule 10.3, on code the configured model calls Boolean on both sides.
        //
        // Two spellings are recognised, the two that define the type and the
        // enumeration in one declaration: an anonymous enumeration given the
        // configured name by its typedef, and a tagged one whose own declaration ends
        // in that typedef. A typedef written apart from the enumeration, or a chain of
        // them, is not looked for: the constants then keep the enumeration's essential
        // type, as they did before.
        bool defines_configured_boolean(const clang::EnumDecl* enumeration)
        {
            if (g_boolean_type_name.empty() || (enumeration == nullptr))
            {
                return false;
            }

            const clang::TypedefNameDecl* alias = enumeration->getTypedefNameForAnonDecl();
            if (alias != nullptr)
            {
                return alias->getName() == g_boolean_type_name;
            }

            alias = llvm::dyn_cast_or_null<clang::TypedefNameDecl>(
                enumeration->getNextDeclInContext());
            if ((alias == nullptr) || (alias->getName() != g_boolean_type_name))
            {
                return false;
            }

            const auto* named = alias->getUnderlyingType()->getAs<clang::EnumType>();

            return (named != nullptr) &&
                   (named->getDecl()->getCanonicalDecl() == enumeration->getCanonicalDecl());
        }

        // Appendix D.5's test for a NAMED enumerated type, which is what decides whether
        // an enumeration is a category of its own or merely a way of spelling a set of
        // related integers.
        //
        // A tag names it, and so does a typedef. The third way is the one this project
        // read wrongly until 2026-09-16: an enumeration **used in the definition of an
        // object, a function or a type** is named too, and `enum { M1 } obj;` is exactly
        // that. Reading only the first two put the two halves of the model in
        // disagreement -- the OBJECT's type answered Enum through
        // essential_category_of_type, which has no such branch, while the ENUMERATOR
        // answered Signed here -- so `obj == M1` was reported as mixing an enumeration
        // with a signed value. It is one type on both sides and the finding was false.
        //
        // isEmbeddedInDeclarator is the whole of that third clause rather than an
        // approximation of it: an enumeration with no tag and no typedef name cannot be
        // named again anywhere, so a declarator is the only place its type can be used.
        bool is_named_enumeration(const clang::EnumDecl* enumeration)
        {
            return (enumeration != nullptr) &&
                   ((enumeration->getIdentifier() != nullptr) ||
                    (enumeration->getTypedefNameForAnonDecl() != nullptr) ||
                    enumeration->isEmbeddedInDeclarator());
        }

        // Which enumerated type an expression belongs to, or null where the question has
        // no answer.
        //
        // Appendix D.5 gives every named enumerated type its OWN essential type, distinct
        // from every other -- even one whose tag is the same name in an inner scope. The
        // model's single Enum category cannot express that, so comparing two different
        // enumerations looked like comparing a category with itself and Rule 10.4 was
        // silent on it. MISRA gives both directions as non-compliant examples.
        //
        // Two hazards here, and both are load-bearing.
        //
        // An enumerator is typed int by the language and carries its enumeration only
        // through its declaration context, which is why that case is asked first rather
        // than through the node's type.
        //
        // And a node whose essential category is Enum need not have enumeration TYPE at
        // all: a conditional over two enumerators, a shift, or a bitwise operator between
        // them is typed int, and the category survives where the type does not. Chaining
        // off getAs<EnumType>() without testing it is a null dereference, which takes the
        // whole run down with exit 3 rather than answering wrongly.
        const clang::EnumDecl* essential_enumeration_of(const clang::Expr* expr)
        {
            if (expr == nullptr)
            {
                return nullptr;
            }

            const clang::Expr* inner = expr->IgnoreParenImpCasts();

            if (const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(inner))
            {
                if (const auto* constant =
                        llvm::dyn_cast<clang::EnumConstantDecl>(ref->getDecl()))
                {
                    const auto* enumeration =
                        llvm::dyn_cast<clang::EnumDecl>(constant->getDeclContext());

                    return is_named_enumeration(enumeration) ? enumeration->getCanonicalDecl()
                                                             : nullptr;
                }
            }

            const clang::QualType type = inner->getType();

            if (type.isNull())
            {
                return nullptr;
            }

            const auto* enumeration_type = type->getAs<clang::EnumType>();

            if (enumeration_type == nullptr)
            {
                return nullptr;
            }

            const clang::EnumDecl* enumeration = enumeration_type->getDecl();

            return is_named_enumeration(enumeration) ? enumeration->getCanonicalDecl()
                                                     : nullptr;
        }

        EssentialCategory essential_category_of_type(clang::QualType type)
        {
            if (type.isNull())
            {
                return EssentialCategory::None;
            }

            const clang::QualType canonical = type.getCanonicalType();

            // The model does not apply to expressions of pointer type (Section 5.10.1).
            if (canonical->isPointerType() || canonical->isFunctionType() ||
                canonical->isArrayType())
            {
                return EssentialCategory::None;
            }

            // Before the canonical tests: the project's Boolean typedef canonically *is*
            // an integer type, so asking the canonical type would always answer wrongly.
            if (names_configured_boolean(type))
            {
                return EssentialCategory::Boolean;
            }

            if (canonical->isBooleanType())
            {
                return EssentialCategory::Boolean;
            }

            if (canonical->isEnumeralType())
            {
                return EssentialCategory::Enum;
            }

            if (canonical->isAnyComplexType())
            {
                return EssentialCategory::ComplexFloating;
            }

            if (canonical->isRealFloatingType())
            {
                return EssentialCategory::RealFloating;
            }

            const auto* builtin = canonical->getAs<clang::BuiltinType>();
            if (builtin != nullptr)
            {
                // Plain char is its own category: it is neither the signed nor the
                // unsigned character type, and which it behaves as is
                // implementation-defined. That is the distinction the model exists to
                // keep — character data is not numeric data.
                if ((builtin->getKind() == clang::BuiltinType::Char_S) ||
                    (builtin->getKind() == clang::BuiltinType::Char_U))
                {
                    return EssentialCategory::Character;
                }
            }

            if (canonical->isSignedIntegerType())
            {
                return EssentialCategory::Signed;
            }

            if (canonical->isUnsignedIntegerType())
            {
                return EssentialCategory::Unsigned;
            }

            return EssentialCategory::None;
        }

        namespace
        {
            // The category an arithmetic expression takes from its operands. Where the
            // two agree there is nothing to decide; where they do not, the result
            // follows the value that survives the conversion — which is what makes a
            // mixed expression worth reporting in the first place (Rule 10.4).
            EssentialCategory combine(EssentialCategory left, EssentialCategory right)
            {
                if (left == right)
                {
                    return left;
                }

                if ((left == EssentialCategory::ComplexFloating) ||
                    (right == EssentialCategory::ComplexFloating))
                {
                    return EssentialCategory::ComplexFloating;
                }

                if ((left == EssentialCategory::RealFloating) ||
                    (right == EssentialCategory::RealFloating))
                {
                    return EssentialCategory::RealFloating;
                }

                if ((left == EssentialCategory::Character) ||
                    (right == EssentialCategory::Character))
                {
                    // Adding an offset to a character yields a character (Rule 10.2).
                    return EssentialCategory::Character;
                }

                if ((left == EssentialCategory::Unsigned) ||
                    (right == EssentialCategory::Unsigned))
                {
                    return EssentialCategory::Unsigned;
                }

                if ((left == EssentialCategory::None) || (right == EssentialCategory::None))
                {
                    return EssentialCategory::None;
                }

                return EssentialCategory::Signed;
            }
        } // namespace

        // Which additive forms Rule 10.2 permits character data to take part in, and what
        // such an expression's essential type then is. **One function, because two
        // answers that must agree were being computed in two places and did not.**
        //
        // The rule's reading settles every row:
        //
        //     cha  = '0' + u8a;    compliant, character   -- a digit from a value
        //     cha  = s8a + '0';    compliant, character   -- either way round
        //     s32a = cha - '0';    compliant, SIGNED      -- "convert cha to ordinal"
        //     cha  = '0' - s8a;    compliant, character   -- an offset within a range
        //     s16a = s16a - 'a';   NON-compliant          -- "returns standard type"
        //     cha  = cha  + ':';   NON-compliant          -- "returns standard type"
        //     cha  = '0' + fla;    NON-compliant          -- "returns standard type"
        //
        // Two things follow, and the model got both wrong until 2026-09-17. **Character
        // minus character is a COUNT, not a character** -- it is the one permitted form
        // whose result is the standard type, and it is the shape every "convert a digit
        // to its value" line in real code is made of. And **a form the rule does not
        // permit yields the standard type too**: the standard says so in as many words
        // beside three of its own examples, and combine() answered "character" for all of
        // them because it is given two categories and no operator.
        //
        // The consequence was wrong wording on correct findings rather than wrong
        // findings: Rule 10.3 reported `c += 'a' - 'A'` as assigning *character* to an
        // unsigned object when the value is a number. R097 has always judged the
        // permitted forms correctly; it is the CATEGORY that disagreed with it.
        bool character_additive_is_permitted(clang::BinaryOperatorKind kind,
                                             EssentialCategory left, EssentialCategory right)
        {
            const bool addition = (kind == clang::BO_Add) || (kind == clang::BO_AddAssign);

            if (addition)
            {
                // One side character, the other an integer offset.
                return ((left == EssentialCategory::Character) &&
                        is_numeric_integer_category(right)) ||
                       ((right == EssentialCategory::Character) &&
                        is_numeric_integer_category(left));
            }

            // Subtraction: the character has to be the value being reduced, and what is
            // taken away may be an offset or another character.
            return (left == EssentialCategory::Character) &&
                   (is_numeric_integer_category(right) ||
                    (right == EssentialCategory::Character));
        }

        EssentialCategory character_additive_category(clang::BinaryOperatorKind kind,
                                                      EssentialCategory         left,
                                                      EssentialCategory         right)
        {
            const bool subtraction = (kind == clang::BO_Sub) || (kind == clang::BO_SubAssign);

            // The ordinal case. Permitted, and the only permitted form that is not a
            // character: the difference between two characters is how far apart they are.
            if (subtraction && (left == EssentialCategory::Character) &&
                (right == EssentialCategory::Character))
            {
                return EssentialCategory::Signed;
            }

            if (character_additive_is_permitted(kind, left, right))
            {
                return EssentialCategory::Character;
            }

            // Everything else "returns standard type", which for an integer promotion is
            // essentially signed. Rule 10.2 reports the form; this only says what it is.
            return EssentialCategory::Signed;
        }

        // The essential category of the value a COMPOUND assignment stores, which is not
        // the category of the expression.
        //
        // MISRA reads 'x op= y' as 'x = x op y', so what is assigned is the notional
        // 'x op y' -- and neither of the obvious shortcuts answers it. Asking
        // essential_category_of for the compound node returns the LHS, because the value
        // of an assignment expression IS the destination after the store and that is the
        // right answer to a different question. Asking for the RHS alone is wrong too:
        // 'cha += 1' assigns character to character and
        // is compliant, while the right operand on its own is essentially signed and reads
        // as a category change.
        //
        // A compound shift takes its category from the left operand alone. The plain
        // shift follows Appendix D.7.4 -- the standard type unless the left operand is
        // essentially unsigned -- since 2026-10-16; the compound one is left as it was,
        // because its width half reads the left operand alone too, and moving one half
        // without the other is the defect this model keeps paying for.
        //
        // The type the STANDARD would give a binary operation. For a compound assignment
        // that is not the node's own type: the language has already converted the result
        // back to the destination, so `middle += counter` reports uint16_t where the
        // addition it stands for is performed in int. MISRA reads `x op= y` as
        // `x = x op y`, so the notional operator's type is the one Appendix D is about,
        // and Clang records it.
        clang::QualType computation_type_of(const clang::BinaryOperator* op)
        {
            if (const auto* compound = llvm::dyn_cast<clang::CompoundAssignOperator>(op))
            {
                return compound->getComputationResultType();
            }

            return op->getType();
        }

        // The WIDTH half needs nothing: essential_width_of already excludes the assignment
        // operators from its comparison/logical guard and so returns max(LHS, RHS) for a
        // compound node, and the left operand alone for a shift-assign. Do not "tidy" that
        // exclusion away -- it is load-bearing for this.
        EssentialCategory assigned_value_category(const clang::BinaryOperator* op,
                                                  clang::ASTContext&           context)
        {
            if ((op == nullptr) || !op->isCompoundAssignmentOp())
            {
                return EssentialCategory::None;
            }

            const EssentialCategory left = essential_category_of(op->getLHS(), context);

            if (op->isShiftAssignOp())
            {
                return left;
            }

            const EssentialCategory right = essential_category_of(op->getRHS(), context);

            // The permitted character forms first, exactly as the plain binary path does
            // them: `cha += 1` reads as `cha = cha + 1` and is MISRA's own COMPLIANT
            // example, so clause 5 must not reach it.
            if (((op->getOpcode() == clang::BO_AddAssign) ||
                 (op->getOpcode() == clang::BO_SubAssign)) &&
                ((left == EssentialCategory::Character) ||
                 (right == EssentialCategory::Character)))
            {
                return character_additive_category(op->getOpcode(), left, right);
            }

            // Appendix D.7.9 clause 5, asked here as well as of a plain binary operator,
            // because `x op= y` stores the notional `x op y` and that expression's
            // essential type is the standard type wherever the two categories differ.
            // MISRA states the consequence itself: it gives `s8a += u8a` as violating
            // Rule 10.4 "and also Rule 10.3".
            if ((left != right) && (left != EssentialCategory::None) &&
                (right != EssentialCategory::None))
            {
                return essential_category_of_type(computation_type_of(op));
            }

            return combine(left, right);
        }

        // Appendix D.7.8 -- the conditional operator, whose four clauses this answers as
        // one question: does the result carry the operands' own essential type, or does it
        // fall to the standard type?
        //
        // Clause 1 wants the SAME essential type, clauses 2 and 3 let two essentially
        // signed or two essentially unsigned operands differ in rank, and clause 4 sends
        // everything else to the standard type. The model used to hand this node to
        // combine(), which is D.7.9's usual-arithmetic-conversions table and governs a
        // different set of operators: it ABSORBS where D.7.8 falls back, answering
        // character for character-with-signed and unsigned for enumeration-with-unsigned.
        // So `int32_t a = flag ? cha: s32a;` read as a character assigned to a signed
        // object and `int32_t b = flag ? ea: eb;` as an enumeration assigned to one,
        // where both are compliant and both are plain C.
        //
        // Two enumerations of the same category need not be the same TYPE, which is what
        // clause 1 asks and what Rule 10.4 had to be taught to ask; asking
        // the category alone here would put that conflation back one node away.
        bool conditional_carries_operand_type(const clang::ConditionalOperator* conditional,
                                              clang::ASTContext&                context)
        {
            if (conditional == nullptr)
            {
                return false;
            }

            const EssentialCategory when_true =
                essential_category_of(conditional->getTrueExpr(), context);
            const EssentialCategory when_false =
                essential_category_of(conditional->getFalseExpr(), context);

            if ((when_true != when_false) || (when_true == EssentialCategory::None))
            {
                return false; // clause 4
            }

            if (is_numeric_integer_category(when_true))
            {
                return true; // clauses 2 and 3, where the ranks may differ
            }

            if (when_true == EssentialCategory::Enum)
            {
                return essential_enumeration_of(conditional->getTrueExpr()) ==
                       essential_enumeration_of(conditional->getFalseExpr());
            }

            return true; // clause 1 for the categories that carry one type
        }

        EssentialCategory essential_category_of(const clang::Expr* expr,
                                                clang::ASTContext& context)
        {
            if (expr == nullptr)
            {
                return EssentialCategory::None;
            }

            // A library call a system header's macro writes as something else: the
            // function's declared type, as for its call (library_call_expanded_at).
            if (const clang::FunctionDecl* function =
                    library_function_behind_macro(expr, context))
            {
                return essential_category_of_type(function->getReturnType());
            }

            // Implicit conversions are precisely the artefacts the model sees past:
            // the integer promotion that makes unsigned char + unsigned char an int,
            // the conversion of a character constant, and so on.
            const clang::Expr* inner = expr->IgnoreParenImpCasts();

            // <stdbool.h>'s true and false, which reach the tree as plain int literals.
            if (is_standard_boolean_constant(inner, context))
            {
                return EssentialCategory::Boolean;
            }

            // A comparison or a logical operator yields a Boolean value, whatever type
            // the language gives the result.
            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(inner))
            {
                if (binary->isComparisonOp() || binary->isLogicalOp())
                {
                    return EssentialCategory::Boolean;
                }

                if (binary->isShiftOp())
                {
                    // Appendix D.7.4: a shift whose left operand is essentially UNSIGNED
                    // takes that operand's essential type; any other takes the STANDARD
                    // type, which promotion makes at least int. The width half has said
                    // so since 2026-09-17; this half went on handing back the left
                    // operand's category, so `int32_t v = 'a' << 8;` read as a character
                    // stored in a signed object -- a Rule 10.3 finding on a value that is
                    // an int. A character, Boolean or enumeration operand is still Rule
                    // 10.1's to report; what the shift yields is a signed int.
                    const EssentialCategory left =
                        essential_category_of(binary->getLHS(), context);

                    if ((left == EssentialCategory::Unsigned) ||
                        (left == EssentialCategory::None))
                    {
                        return left;
                    }

                    return essential_category_of_type(binary->getType());
                }

                if (binary->isShiftAssignOp())
                {
                    // The value of an assignment is the destination after the store.
                    return essential_category_of(binary->getLHS(), context);
                }

                if (binary->isAssignmentOp())
                {
                    return essential_category_of(binary->getLHS(), context);
                }

                if (binary->getOpcode() == clang::BO_Comma)
                {
                    return essential_category_of(binary->getRHS(), context);
                }

                const EssentialCategory left = essential_category_of(binary->getLHS(), context);
                const EssentialCategory right =
                    essential_category_of(binary->getRHS(), context);

                // Additive character arithmetic is the one place the result depends on the
                // OPERATOR as well as the operands, and combine() is given no operator.
                if (((binary->getOpcode() == clang::BO_Add) ||
                     (binary->getOpcode() == clang::BO_Sub)) &&
                    ((left == EssentialCategory::Character) ||
                     (right == EssentialCategory::Character)))
                {
                    return character_additive_category(binary->getOpcode(), left, right);
                }

                // Appendix D.7.9 clause 5, the one combine() cannot state: where the
                // operands are not both essentially signed, not both essentially unsigned
                // and not one of the two character forms above, the result is the
                // STANDARD type -- which is to say the type the usual arithmetic
                // conversions actually produce, read back through the model.
                //
                // combine() ABSORBS instead, returning unsigned whenever either operand
                // is. So `uint32_t n = *p + 1;` -- an unsigned byte and a signed constant
                // -- answered "unsigned", and the width half of this model, which now
                // answers "the standard type", would have disagreed with it about one
                // node. Reading the node's own type is what keeps them together, and it
                // is self-adjusting: `size_t - 1` is unsigned because the conversions make
                // it so, and `uint8_t + 1` is signed for the same reason.
                //
                // Rule 10.4 already reports such a line for mixing categories; this is
                // about what the line's value then IS.
                //
                // An UNCLASSIFIED operand is not a fifth category to differ from, and an
                // expression built from one is unclassified too. The model deliberately
                // says nothing about a pointer -- "pointer expressions are outside the
                // model altogether" is what chapter 10 is written on -- so `aData + n`
                // has no essential type and neither the category clause below nor
                // combine() should invent one for it.
                //
                // combine() DOES invent one: its None test sits below its unsigned test,
                // so combine( None, Unsigned) answers unsigned and SQLite's `aData +
                // pOld->cellOffset` was compared, and measured, as though it were an
                // integer. Answering None here is the model saying what it already says
                // everywhere else.
                if ((left == EssentialCategory::None) || (right == EssentialCategory::None))
                {
                    return EssentialCategory::None;
                }

                // Reading the node's own type would put a pointer difference into the
                // model as essentially signed, which is why the clause is reached only
                // once both operands are classified.
                if (left != right)
                {
                    return essential_category_of_type(inner->getType());
                }

                return combine(left, right);
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(inner))
            {
                if (unary->getOpcode() == clang::UO_LNot)
                {
                    return EssentialCategory::Boolean;
                }

                const EssentialCategory operand =
                    essential_category_of(unary->getSubExpr(), context);

                if (unary_carries_operand_type(unary->getOpcode(), operand))
                {
                    return operand;
                }
            }

            if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(inner))
            {
                if (conditional_carries_operand_type(conditional, context))
                {
                    return essential_category_of(conditional->getTrueExpr(), context);
                }

                return essential_category_of_type(inner->getType()); // D.7.8 clause 4
            }

            // An explicit cast states the intended type outright.
            if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(inner))
            {
                return essential_category_of_type(cast->getTypeAsWritten());
            }

            // A character constant is character data, though the language types it int --
            // provided it holds ONE character. 'ab' is a multi-character constant, whose
            // essential type is its standard type (Appendix D.6.3), and falls through.
            if (const auto* character = llvm::dyn_cast<clang::CharacterLiteral>(inner))
            {
                if (is_single_character_constant(character, context))
                {
                    return EssentialCategory::Character;
                }
            }

            // An integer constant takes the signed or unsigned type of lowest rank that
            // can hold its value (Appendix D.3), so what matters here is which of the
            // two it is — the written form decides, not the int the language gives it.
            if (const auto* integer = llvm::dyn_cast<clang::IntegerLiteral>(inner))
            {
                return integer->getType()->isUnsignedIntegerType() ? EssentialCategory::Unsigned
                                                                   : EssentialCategory::Signed;
            }

            // A named enumeration is a category of its own; an enumeration constant
            // carries its enumeration's essential type even though the language types
            // it int.
            if (const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(inner))
            {
                if (const auto* constant =
                        llvm::dyn_cast<clang::EnumConstantDecl>(ref->getDecl()))
                {
                    const auto* enumeration =
                        llvm::dyn_cast<clang::EnumDecl>(constant->getDeclContext());

                    // An anonymous enumeration is a way of writing a set of related
                    // integers and takes its standard type (Appendix D.5).
                    if (!is_named_enumeration(enumeration))
                    {
                        return EssentialCategory::Signed;
                    }

                    // One that defines the project's Boolean type gives its constants
                    // that type (Appendix D.6.2).
                    if (defines_configured_boolean(enumeration))
                    {
                        return EssentialCategory::Boolean;
                    }

                    return EssentialCategory::Enum;
                }
            }

            // A bit-field's essential type follows the type it is implemented with
            // (Appendix D.4); its category is that type's category.
            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(inner))
            {
                const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                if ((field != nullptr) && field->isBitField())
                {
                    return essential_category_of_type(field->getType());
                }
            }

            return essential_category_of_type(inner->getType());
        }

        const char* essential_category_name(EssentialCategory category)
        {
            switch (category)
            {
            case EssentialCategory::Boolean:
                return "Boolean";
            case EssentialCategory::Character:
                return "character";
            case EssentialCategory::Enum:
                return "enumeration";
            case EssentialCategory::Signed:
                return "signed";
            case EssentialCategory::Unsigned:
                return "unsigned";
            case EssentialCategory::RealFloating:
                return "floating";
            case EssentialCategory::ComplexFloating:
                return "complex floating";
            default:
                return "unclassified";
            }
        }

        bool is_floating_category(EssentialCategory category)
        {
            return (category == EssentialCategory::RealFloating) ||
                   (category == EssentialCategory::ComplexFloating);
        }

        bool is_numeric_integer_category(EssentialCategory category)
        {
            return (category == EssentialCategory::Signed) ||
                   (category == EssentialCategory::Unsigned);
        }

        namespace
        {
            // The type of lowest rank that can represent a constant's value
            // (Appendix D.3): 0..255 needs 8 bits, and so on. Using the int the language
            // gives every small constant would make almost every assignment look like a
            // narrowing one.
            uint64_t width_for_constant(const llvm::APSInt& value)
            {
                const uint64_t candidates[] = { 8U, 16U, 32U, 64U };
                uint64_t       index        = 0U;

                for (index = 0U; index < 4U; ++index)
                {
                    const unsigned bits = static_cast<unsigned>(candidates[index]);
                    if (value.isNegative())
                    {
                        if (value.getSignificantBits() <= bits)
                        {
                            return candidates[index];
                        }
                    }
                    else if (value.getActiveBits() <= (value.isSigned() ? (bits - 1U) : bits))
                    {
                        return candidates[index];
                    }
                }

                return 64U;
            }

            // The same rank, asked in the ESSENTIAL category rather than in the type the
            // language gives the folded value. In C a uint8_t or a uint16_t operand
            // promotes to int, so an expression that is essentially UNSIGNED folds to a
            // SIGNED constant -- and width_for_constant then answers with the STLR where
            // Appendix D.7.9 asks for the UTLR. The two differ by a whole rank wherever
            // the top bit is set: UTLR( 255) is eight bits and STLR( 255) is sixteen, so
            // reading the rank off C's own type would have reported `u8a = ( uint8_t)
            // 0xF0U | ( uint8_t) 0x0FU;`, which MISRA permits.
            //
            // A negative value has no unsigned rank at all, so it keeps the signed
            // reading whatever the category says.
            uint64_t width_for_constant_in(const llvm::APSInt& value,
                                           EssentialCategory   category)
            {
                llvm::APSInt read = value;

                if ((category == EssentialCategory::Unsigned) && !read.isNegative())
                {
                    read.setIsUnsigned(true);

                    return width_for_constant(read);
                }

                // Widen before flipping, or an unsigned value with its top bit set would
                // be read as a small negative one and measured a rank too narrow.
                if (read.isUnsigned())
                {
                    read = read.extend(read.getBitWidth() + 1U);
                    read.setIsSigned(true);
                }

                return width_for_constant(read);
            }

            // A bit-field's essential type is the lowest-rank type able to represent it
            // (Appendix D.4) -- the UTLR for an unsigned field, the STLR for a signed one
            // -- and *not* the type it is declared with. Both come to the same rounding:
            // a field of N bits needs the smallest standard width that holds N. So a
            // 4-bit field declared uint32_t is essentially uint8_t, and reading it into a
            // uint8_t object loses nothing. Taking the declared width instead made every
            // such read look like a narrowing assignment.
            uint64_t width_for_bit_field(uint64_t bits)
            {
                const uint64_t candidates[] = { 8U, 16U, 32U, 64U };
                uint64_t       index        = 0U;

                for (index = 0U; index < 4U; ++index)
                {
                    if (bits <= candidates[index])
                    {
                        return candidates[index];
                    }
                }

                return 64U;
            }

            // Appendix D.6.1 lowers an integer constant to its type of lowest rank only
            // when the constant's *standard* type is signed or unsigned int. A suffix
            // that gives it a wider standard type -- 1UL, 0x3FFUL -- keeps that type,
            // which is what Appendix D says generally: an expression's essential type
            // differs from its standard type only where the standard type is int.
            bool has_plain_int_type(const clang::Expr* expr, const clang::ASTContext& context)
            {
                const clang::QualType type =
                    expr->getType().getCanonicalType().getUnqualifiedType();

                return (type == context.IntTy) || (type == context.UnsignedIntTy);
            }
        } // namespace

        uint64_t essential_width_of(const clang::Expr* expr, clang::ASTContext& context)
        {
            if (expr == nullptr)
            {
                return 0U;
            }

            if (const clang::FunctionDecl* function =
                    library_function_behind_macro(expr, context))
            {
                return type_width(function->getReturnType(), context);
            }

            const clang::Expr* inner = expr->IgnoreParenImpCasts();

            // An essentially Boolean expression is one bit of information, whatever type
            // the language gives it — a comparison yields int in C, and taking that as
            // its width would make every assignment of a comparison to a _Bool object
            // look like a narrowing one.
            if (essential_category_of(inner, context) == EssentialCategory::Boolean)
            {
                return type_width(context.BoolTy, context);
            }

            // A character constant is character data one character wide, though the
            // language gives it type int — taking that as its width would make
            // `char c = '\0';` look like a narrowing assignment. A multi-character
            // constant is the int it is typed as (Appendix D.6.3), so `'ab' << 8` is a
            // sixteen-bit pattern in a thirty-two-bit int and not eight bits shifted out.
            if (const auto* character = llvm::dyn_cast<clang::CharacterLiteral>(inner))
            {
                if (is_single_character_constant(character, context))
                {
                    return type_width(context.CharTy, context);
                }

                return type_width(inner->getType(), context);
            }

            // A constant whose standard type is int takes the type of lowest rank that
            // can hold it; one written with a wider suffix keeps the type it was given.
            clang::Expr::EvalResult evaluated;
            if (llvm::isa<clang::IntegerLiteral>(inner) && has_plain_int_type(inner, context) &&
                const_int(inner, evaluated, context))
            {
                return width_for_constant(evaluated.Val.getInt());
            }

            // An enumeration constant of an ANONYMOUS enumeration is the signed type of
            // lowest rank that represents its value (Appendix D.6.2.2), and the appendix
            // gives its own worked example: three constants of one such enumeration have
            // three different essential types, because their values do. The language
            // types every enumeration constant int whatever the enumeration is
            // implemented with, and reading that back made `int8_t s8a = K1;` -- MISRA's
            // own COMPLIANT example for Rule 10.3 -- look like a 32-bit value truncated
            // into eight.
            //
            // The predicate is the one the CATEGORY half already asks, so the two halves
            // of this model cannot answer differently about the same enumeration: D.5
            // names an enumerated type three ways, and an enumeration embedded in a
            // declarator is named by that alone.
            if (const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(inner))
            {
                if (const auto* enumerator =
                        llvm::dyn_cast<clang::EnumConstantDecl>(ref->getDecl()))
                {
                    const auto* enumeration =
                        llvm::dyn_cast<clang::EnumDecl>(enumerator->getDeclContext());

                    if (!is_named_enumeration(enumeration) &&
                        has_plain_int_type(inner, context))
                    {
                        return width_for_constant_in(enumerator->getInitVal(),
                                                     EssentialCategory::Signed);
                    }
                }
            }

            // A bit-field is as wide as the type that can represent it, not as wide as
            // the storage unit it was declared in (Appendix D.4).
            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(inner))
            {
                const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                if ((field != nullptr) && field->isBitField() &&
                    field->hasConstantIntegerBitWidth())
                {
                    return width_for_bit_field(
                        static_cast<uint64_t>(field->getBitWidthValue()));
                }
            }

            // An arithmetic expression is evaluated at the width of its operands.
            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(inner))
            {
                if (binary->isShiftOp() || binary->isShiftAssignOp())
                {
                    // Appendix D.7.4 answers in two halves and only one was implemented.
                    // Where the left operand is essentially UNSIGNED the result carries
                    // its essential type -- the half at the bottom of this block. Where
                    // it is not, the essential type is the STANDARD type, which the usual
                    // promotions make at least int.
                    //
                    // Handing back the left operand's own lowered width instead made
                    // `int32_t mask = 1 << n;` a Rule 10.6 finding: the literal one was
                    // measured at eight bits and the object at thirty-two, so a composite
                    // looked widened on assignment. Nothing is widened -- the shift is
                    // performed in int and stored in an int -- and that spelling is one of
                    // the commonest in C.
                    if (essential_category_of(binary->getLHS(), context) !=
                        EssentialCategory::Unsigned)
                    {
                        const uint64_t standard = type_width(inner->getType(), context);
                        const uint64_t promoted = type_width(context.IntTy, context);

                        return (standard > promoted) ? standard : promoted;
                    }

                    // D.7.4.1a: where both operands are constant the result's own rank
                    // decides, exactly as it does for the arithmetic operators below.
                    if (has_plain_int_type(inner, context))
                    {
                        const std::optional<llvm::APSInt> folded = const_value(inner, context);

                        if (folded.has_value())
                        {
                            return width_for_constant_in(*folded, EssentialCategory::Unsigned);
                        }
                    }

                    return essential_width_of(binary->getLHS(), context);
                }

                // Appendix D.7.2 -- the result is the RIGHT operand's, which the CATEGORY
                // half of this model already said and the width half did not. Falling
                // through to max( left, right) below made `int32_t n = flag ? ( *p = 1.0,
                // 1): f();` read as a 64-bit value, the left operand being a double the
                // comma operator discards.
                if (binary->getOpcode() == clang::BO_Comma)
                {
                    return essential_width_of(binary->getRHS(), context);
                }

                if (!binary->isComparisonOp() && !binary->isLogicalOp())
                {
                    // Additive character arithmetic that does NOT yield a character
                    // "returns standard type", and the standard type is the promoted
                    // one -- so the width is the promoted width too, not the eight bits
                    // its operands were written in. **Category and width are separate
                    // questions and both have to be answered**, which is the lesson
                    // already paid for once with bit-fields: correcting the
                    // category of 'cha - '0'' to signed and leaving the width at eight
                    // made `int d = *s - '0'` -- MISRA's own compliant "convert to
                    // ordinal" example -- look like a composite widened on assignment,
                    // and Rule 10.6 reported nine of them across the reference set.
                    const EssentialCategory left_kind =
                        essential_category_of(binary->getLHS(), context);
                    const EssentialCategory right_kind =
                        essential_category_of(binary->getRHS(), context);

                    const uint64_t left  = essential_width_of(binary->getLHS(), context);
                    const uint64_t right = essential_width_of(binary->getRHS(), context);
                    const uint64_t wider = (left > right) ? left : right;

                    // The compound spellings are listed with the plain ones because
                    // `cha += 1` reads as `cha = cha + 1` and is MISRA's own COMPLIANT
                    // example; omitting them sent it to clause 5 below, which answered
                    // with the computation's standard type and made it a 32-bit value
                    // truncated into a char.
                    if (((binary->getOpcode() == clang::BO_Add) ||
                         (binary->getOpcode() == clang::BO_Sub) ||
                         (binary->getOpcode() == clang::BO_AddAssign) ||
                         (binary->getOpcode() == clang::BO_SubAssign)) &&
                        ((left_kind == EssentialCategory::Character) ||
                         (right_kind == EssentialCategory::Character)))
                    {
                        // Appendix D.7.9 clauses 1 and 2 -- the permitted character forms,
                        // whose result IS a character and whose width is therefore its
                        // operands' and not the promoted one. They have to be answered
                        // here, before clause 5 below, because clause 5 sees two differing
                        // categories in exactly these expressions: `shifted = letter + 1;`
                        // is MISRA's own compliant shape and falling through to the
                        // standard type made it a 32-bit value truncated into a char.
                        if (character_additive_category(binary->getOpcode(), left_kind,
                                                        right_kind) ==
                            EssentialCategory::Character)
                        {
                            return wider;
                        }

                        // And the forms it does not permit "return standard type", which
                        // is the one the usual arithmetic conversions produce: at least
                        // int, because promotion raises anything narrower, and wider than
                        // int when an operand already is. Returning int flat made
                        // `y = 10*y + c - '0'` -- where y is 64 bits -- look like a 32-bit
                        // composite widened on assignment.
                        const uint64_t promoted = type_width(context.IntTy, context);

                        return (wider > promoted) ? wider : promoted;
                    }

                    // Appendix D.7.9.3a and 4a. Where the whole expression is an integer
                    // constant expression and its two operands share one numeric
                    // category, the essential type is the type of lowest rank that
                    // represents the RESULT -- not the wider of the two operands. Both
                    // directions: `( uint16_t) 2U + ( uint16_t) 3U` is the UTLR of five
                    // and may be assigned to a uint8_t, while `( uint16_t) 50000U + (
                    // uint16_t) 50000U` is the UTLR of one hundred thousand and may not
                    // be assigned to a uint16_t.
                    //
                    // The guard is what Appendix D.7 opens with -- an expression's
                    // essential type differs from its standard type only where the
                    // standard type is int or unsigned int -- and it is also what keeps
                    // `( uint16_t) ( 2U + 3U )` at sixteen bits, a cast being none of
                    // D.7's operators.
                    //
                    // This clause is also what keeps the anonymous-enumeration lowering
                    // above honest, and neither belongs without the other: with the
                    // constants lowered and this missing, `int8_t s8a = K100 + K100;`
                    // would read as two eight-bit operands and fall silent, where the STLR
                    // of two hundred is sixteen bits and the assignment does narrow.
                    if ((left_kind == right_kind) && is_numeric_integer_category(left_kind) &&
                        has_plain_int_type(inner, context))
                    {
                        const std::optional<llvm::APSInt> folded = const_value(inner, context);

                        if (folded.has_value())
                        {
                            return width_for_constant_in(*folded, left_kind);
                        }
                    }

                    // Appendix D.7.9 clause 5. Clauses 1 and 2 are the character forms
                    // above, 3 and 4 the both-signed and both-unsigned ones -- and
                    // everything else is the STANDARD type, not the wider operand.
                    // `uint32_t c = u16a + s16a;` is evaluated in int and read as sixteen
                    // bits, so a composite that is not widened at all looked widened on
                    // assignment. Rule 10.4 already has something to say about the line;
                    // that is no reason for Rule 10.6 to say a wrong thing about it too.
                    // The same question the category half asks, and the same answer: an
                    // expression with a pointer operand has no essential width either.
                    // Taking max( 0, 16) for `aData + pOld->cellOffset` measured a
                    // pointer at sixteen bits and let Rule 10.7 compare it with the
                    // operand beside it.
                    if ((left_kind == EssentialCategory::None) ||
                        (right_kind == EssentialCategory::None))
                    {
                        return 0U;
                    }

                    if (left_kind != right_kind)
                    {
                        return type_width(computation_type_of(binary), context);
                    }

                    return wider;
                }
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(inner))
            {
                // The same question the category asks, answered the same way.
                if (unary_carries_operand_type(
                        unary->getOpcode(),
                        essential_category_of(unary->getSubExpr(), context)))
                {
                    // Appendix D.7.5.1a and D.7.7.1a state for the bitwise complement and
                    // for unary minus what D.7.9 states for the binary operators: where
                    // the operand is an integer constant expression the rank of the
                    // RESULT decides, not the rank of the operand.
                    //
                    // `int8_t b = -128;` is the shape that makes this worth having. As a
                    // signed quantity the operand 128 needs sixteen bits and the whole
                    // expression needs eight, so reading the operand made one of the
                    // plainest lines in C a narrowing assignment.
                    if (has_plain_int_type(inner, context))
                    {
                        const std::optional<llvm::APSInt> folded = const_value(inner, context);

                        if (folded.has_value())
                        {
                            return width_for_constant_in(*folded,
                                                         essential_category_of(inner, context));
                        }
                    }

                    return essential_width_of(unary->getSubExpr(), context);
                }
            }

            // Appendix D.7.8: where the second and third operands share an essential type
            // the result has it, and where both are essentially signed or both essentially
            // unsigned it is the one of higher rank. The CATEGORY half of this model
            // already combined the two arms; the width half did not, so `int8_t x = flag ?
            // 1: 2;` read as a 32-bit value truncated into eight -- the int the usual
            // arithmetic conversions produce, which is precisely the standard type
            // Appendix D exists to see past.
            if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(inner))
            {
                if (conditional_carries_operand_type(conditional, context))
                {
                    const uint64_t left =
                        essential_width_of(conditional->getTrueExpr(), context);
                    const uint64_t right =
                        essential_width_of(conditional->getFalseExpr(), context);

                    return (left > right) ? left : right;
                }

                // Clause 4 falls through to the standard type, which is what the code
                // below the conditional branches already answers.
            }

            clang::QualType type = inner->getType();
            if (type.isNull() || type->isIncompleteType() || type->isVoidType())
            {
                return 0U;
            }

            // For a complex type the width is that of the corresponding real type
            // (Section 5.10.2, note 5).
            if (const auto* complex_type = type->getAs<clang::ComplexType>())
            {
                type = complex_type->getElementType();
            }

            if (essential_category_of_type(type) == EssentialCategory::None)
            {
                return 0U;
            }

            return type_width(type, context);
        }

        uint64_t essential_width_of_destination(const clang::Expr* destination,
                                                clang::QualType    declared,
                                                clang::ASTContext& context)
        {
            // A bit-field is as wide as the type that can represent it, not as wide as
            // the storage unit it was declared in (Appendix D.4). The bit count is on
            // the declaration; the QualType only ever says uint32_t.
            if (destination != nullptr)
            {
                const clang::Expr* inner = destination->IgnoreParenImpCasts();
                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(inner))
                {
                    const auto* field =
                        llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                    if ((field != nullptr) && field->isBitField() &&
                        field->hasConstantIntegerBitWidth())
                    {
                        return width_for_bit_field(
                            static_cast<uint64_t>(field->getBitWidthValue()));
                    }
                }
            }

            if (declared.isNull())
            {
                return 0U;
            }

            return type_width(declared, context);
        }

        bool is_composite_expression(const clang::Expr* expr, clang::ASTContext& context)
        {
            if (expr == nullptr)
            {
                return false;
            }

            // A constant expression is never composite, however it is written; nor is a
            // library call, however its macro writes it.
            if (is_const_int(expr, context) ||
                (library_function_behind_macro(expr, context) != nullptr))
            {
                return false;
            }

            const clang::Expr* inner = expr->IgnoreParenImpCasts();

            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(inner))
            {
                const clang::BinaryOperatorKind kind = binary->getOpcode();

                return (kind == clang::BO_Mul) || (kind == clang::BO_Div) ||
                       (kind == clang::BO_Rem) || (kind == clang::BO_Add) ||
                       (kind == clang::BO_Sub) || (kind == clang::BO_And) ||
                       (kind == clang::BO_Or) || (kind == clang::BO_Xor) ||
                       (kind == clang::BO_Shl) || (kind == clang::BO_Shr);
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(inner))
            {
                const clang::UnaryOperatorKind kind = unary->getOpcode();

                if (kind == clang::UO_Not)
                {
                    return true; // the bitwise complement is a composite operator
                }

                // A unary + or - applied to a composite expression is composite too.
                if ((kind == clang::UO_Plus) || (kind == clang::UO_Minus))
                {
                    return is_composite_expression(unary->getSubExpr(), context);
                }

                return false;
            }

            if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(inner))
            {
                return is_composite_expression(conditional->getTrueExpr(), context) ||
                       is_composite_expression(conditional->getFalseExpr(), context);
            }

            return false;
        }

        namespace
        {
            // The macros the Standard specifies as type-generic, in <math.h>. A function
            // of one of these names is an implementation's extension taking a double --
            // glibc declares some -- and says nothing of the macro, which takes any
            // floating type.
            constexpr const char* TYPE_GENERIC_MACROS[] = {
                "fpclassify",  "isfinite",    "isinf",         "isnan",
                "isnormal",    "signbit",     "isgreater",     "isgreaterequal",
                "isless",      "islessequal", "islessgreater", "isunordered",
                "iscanonical", "issignaling", "issubnormal",   "iszero"
            };

            // The library function of a name, where the unit declares one at file scope
            // in a system header.
            const clang::FunctionDecl* library_function_named(llvm::StringRef    name,
                                                              clang::ASTContext& context)
            {
                const clang::SourceManager& sources = context.getSourceManager();

                if (name.empty())
                {
                    return nullptr;
                }

                for (const char* const generic : TYPE_GENERIC_MACROS)
                {
                    if (name == generic)
                    {
                        return nullptr;
                    }
                }

                for (const clang::NamedDecl* found :
                     context.getTranslationUnitDecl()->lookup(&context.Idents.get(name)))
                {
                    const auto* function = llvm::dyn_cast<clang::FunctionDecl>(found);
                    if ((function != nullptr) &&
                        sources.isInSystemHeader(function->getCanonicalDecl()->getLocation()))
                    {
                        return function;
                    }
                }

                return nullptr;
            }

            // Where a location inside a macro was written in the text 'within' names:
            // followed out through the macros that wrote it, a token of an argument to
            // where the argument was written and any other to where its macro was used.
            // Invalid where it never reaches that text.
            clang::SourceLocation written_in(clang::SourceLocation       location,
                                             clang::FileID               within,
                                             const clang::SourceManager& sources)
            {
                while (location.isValid() && (sources.getFileID(location) != within))
                {
                    if (!location.isMacroID())
                    {
                        return {};
                    }

                    location = sources.getImmediateMacroCallerLoc(location);
                }

                return location;
            }
        } // namespace

        LibraryMacroCall library_call_expanded_at(const clang::Expr* expr,
                                                  clang::ASTContext& context)
        {
            if ((expr == nullptr) || llvm::isa<clang::CallExpr>(expr->IgnoreParenImpCasts()))
            {
                return {};
            }

            return library_macro_at(expr, context);
        }

        LibraryMacroCall library_macro_at(const clang::Expr* expr, clang::ASTContext& context)
        {
            const clang::SourceManager& sources  = context.getSourceManager();
            const clang::LangOptions&   language = context.getLangOpts();
            LibraryMacroCall            call;

            if (expr == nullptr)
            {
                return call;
            }

            clang::SourceLocation first = expr->getBeginLoc();
            clang::SourceLocation last  = expr->getEndLoc();

            if (!first.isMacroID() || !last.isMacroID() || !sources.isInSystemMacro(first))
            {
                return call;
            }

            // Out through the macros whose expansion the expression begins and ends, the
            // innermost first: glibc's isalpha expands to __isctype, which writes the
            // expression, so the first name met is __isctype's and the second isalpha's.
            while (first.isMacroID() && last.isMacroID())
            {
                clang::SourceLocation outer_first;
                clang::SourceLocation outer_last;

                // The end is asked of the place just past the last token, as
                // Lexer::isAtEndOfMacroExpansion asks it.
                const unsigned int length = clang::Lexer::MeasureTokenLength(
                    sources.getSpellingLoc(last), sources, language);

                if ((length == 0U) ||
                    !sources.isAtStartOfImmediateMacroExpansion(first, &outer_first) ||
                    !sources.isAtEndOfImmediateMacroExpansion(last.getLocWithOffset(length),
                                                              &outer_last) ||
                    (sources.getImmediateExpansionRange(first).getAsRange() !=
                     sources.getImmediateExpansionRange(last).getAsRange()))
                {
                    return call; // part of an expansion, or two expansions side by side
                }

                if (!sources.isMacroArgExpansion(first) &&
                    sources.isInSystemHeader(sources.getSpellingLoc(first)))
                {
                    call.function = library_function_named(
                        clang::Lexer::getImmediateMacroName(first, sources, language), context);
                    if (call.function != nullptr)
                    {
                        call.name  = outer_first;
                        call.close = outer_last;
                        return call;
                    }
                }

                first = outer_first;
                last  = outer_last;
            }

            return call;
        }

        const clang::FunctionDecl* library_function_behind_macro(const clang::Expr* expr,
                                                                 clang::ASTContext& context)
        {
            const clang::Expr* current = expr;

            while (current != nullptr)
            {
                const LibraryMacroCall call = library_call_expanded_at(current, context);
                if (call.function != nullptr)
                {
                    return call.function;
                }

                if (const auto* paren = llvm::dyn_cast<clang::ParenExpr>(current))
                {
                    current = paren->getSubExpr();
                }
                else if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current))
                {
                    current = cast->getSubExpr();
                }
                else
                {
                    current = nullptr;
                }
            }

            return nullptr;
        }

        const clang::Expr* library_macro_argument(const clang::Expr*      expansion,
                                                  const LibraryMacroCall& call,
                                                  clang::ASTContext&      context)
        {
            const clang::SourceManager&               sources = context.getSourceManager();
            llvm::SmallVector<const clang::Stmt*, 16> pending;
            const clang::Expr*                        found = nullptr;
            clang::SourceLocation                     found_begin;
            clang::SourceLocation                     found_end;

            if ((expansion == nullptr) || (call.function == nullptr) ||
                (call.function->getNumParams() != 1U))
            {
                return nullptr;
            }

            const clang::FileID within = sources.getFileID(call.name);
            if (sources.getFileID(call.close) != within)
            {
                return nullptr;
            }

            const unsigned int name  = sources.getFileOffset(call.name);
            const unsigned int close = sources.getFileOffset(call.close);

            // Written between the macro's parentheses: what the macro's own text writes
            // is traced to its name, and an argument's tokens to where they were written.
            const auto between_parentheses = [&](clang::SourceLocation location)
            {
                const clang::SourceLocation written = written_in(location, within, sources);
                if (written.isInvalid())
                {
                    return false;
                }

                const unsigned int offset = sources.getFileOffset(written);

                return (offset > name) && (offset < close);
            };

            // The first such subexpression of the expansion, in the order written, whose
            // children are not looked into; another written elsewhere makes two.
            pending.push_back(expansion);
            while (!pending.empty())
            {
                const clang::Stmt* node = pending.pop_back_val();
                if (node == nullptr)
                {
                    continue;
                }

                const auto* candidate = llvm::dyn_cast<clang::Expr>(node);
                if ((candidate != nullptr) && (candidate != expansion) &&
                    between_parentheses(candidate->getBeginLoc()) &&
                    between_parentheses(candidate->getEndLoc()))
                {
                    const clang::SourceLocation begin =
                        written_in(candidate->getBeginLoc(), within, sources);
                    const clang::SourceLocation end =
                        written_in(candidate->getEndLoc(), within, sources);

                    if (found == nullptr)
                    {
                        found       = candidate;
                        found_begin = begin;
                        found_end   = end;
                    }
                    else if ((begin != found_begin) || (end != found_end))
                    {
                        return nullptr; // two arguments
                    }

                    continue;
                }

                const auto                               children = node->children();
                llvm::SmallVector<const clang::Stmt*, 8> ordered(children.begin(),
                                                                 children.end());
                for (auto child = ordered.rbegin(); child != ordered.rend(); ++child)
                {
                    pending.push_back(*child);
                }
            }

            return found;
        }
    } // namespace detail
} // namespace envy_ast
