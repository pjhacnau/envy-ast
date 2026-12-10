/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: essential_type.hpp
* Description: MISRA's essential type model — the classification chapter 10 is
*              built on, and which several other chapters refer to.
*
* Comment: The standard type C gives an expression does not describe what the
*          expression *means*.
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
********************************************************************************
*/

#pragma once

#include <string>

#include <clang/AST/ASTContext.h>
#include <clang/AST/Expr.h>
#include <clang/AST/Type.h>

namespace envy_ast
{
    namespace detail
    {
        /*
         *   The essential type categories of Section 5.10.2. `None` covers everything
         *   the model does not classify — pointers above all, which it excludes
         *   explicitly, and any expression whose category cannot be established.
         */
        enum class EssentialCategory
        {
            None,
            Boolean,
            Character,
            Enum,
            Signed,
            Unsigned,
            RealFloating,
            ComplexFloating
        };

        /**
         * @brief  Name the typedef this project uses as its Boolean type.
         * @param  name A typedef name (e.g. "bool_t"), or empty for none.
         *
         * C90 has no Boolean type and C99's `bool` is a <stdbool.h> macro for `_Bool`,
         * so a bare-metal project defines its own — `typedef uint8_t bool_t;` and a pair
         * of TRUE/FALSE macros. Nothing in the source marks that typedef as meaning
         * truth rather than a small number, so the model cannot find it: to Clang it is
         * `unsigned char`, and every essentially-Boolean clause of chapter 10 goes quiet
         * on exactly the codebases those clauses were written for. The standard assumes
         * it will be told, speaking of a type "defined as essentially Boolean"; this is
         * where it is told.
         *
         * Set once, before analysis begins. It is configuration fixed for a whole run,
         * so the per-TU worker threads only read it. Threading it through instead would
         * put a parameter on every essential-type call site in five chapters, for a
         * value that never varies within a run.
         */
        void set_boolean_type_name(const std::string& name);

        /**
         * @brief  The name set by set_boolean_type_name, empty if none.
         */
        const std::string& boolean_type_name();

        /**
         * @brief  The essential type category a standard type maps to (Section 5.10.2).
         * @param  type A type as declared.
         * @return Its category, or None for a type the model does not classify.
         */
        EssentialCategory essential_category_of_type(clang::QualType type);

        /**
         * @brief  The essential type category of an expression (Appendix D).
         *
         * Implicit conversions are stripped first: they are exactly the artefacts the
         * model exists to see past. A comparison or logical operator is essentially
         * Boolean whatever the language says its type is; an integer constant is signed
         * or unsigned by its written form; an explicit cast takes the category of the
         * type cast to; and an arithmetic expression takes its category from its
         * operands.
         *
         * @param  expr    The expression to classify (may be null).
         * @param  context The AST context, for evaluating constants.
         * @return Its category, or None if the model does not classify it.
         */
        EssentialCategory essential_category_of(const clang::Expr* expr,
                                                clang::ASTContext& context);

        /**
         * @brief The essential category of the value a compound assignment stores.
         * @param op      The compound assignment, which may be null or another operator.
         * @param context The AST context.
         * @return        The category of the notional 'x op y', or None.
         *
         * MISRA reads 'x op= y' as 'x = x op y'. Neither the node's own category (the
         * destination) nor the right operand's answers that.
         */
        EssentialCategory assigned_value_category(const clang::BinaryOperator* op,
                                                  clang::ASTContext&           context);

        /**
         * @brief Which named enumerated type an expression belongs to.
         * @param expr The expression, which may be null.
         * @return     The canonical EnumDecl, or null where there is no answer.
         *
         * Appendix D.5 makes every named enumeration its own essential type, which the
         * single Enum category cannot express. Rule 10.4 needs the distinction.
         */
        const clang::EnumDecl* essential_enumeration_of(const clang::Expr* expr);

        /**
         * @brief  A human-readable name for a category, for use in a message.
         */
        const char* essential_category_name(EssentialCategory category);

        /**
         * @brief  Whether a category is one of the two floating categories.
         */
        bool is_floating_category(EssentialCategory category);

        /**
         * @brief  Whether a category is one of the two plain integer categories.
         */
        bool is_numeric_integer_category(EssentialCategory category);

        /**
         * @brief Whether Rule 10.2 permits this additive form with character data.
         * @param kind  The operator, which decides as much as the operands do.
         * @param left  The left operand's essential category.
         * @param right The right operand's essential category.
         * @return      True where the standard permits the form.
         */
        bool character_additive_is_permitted(clang::BinaryOperatorKind kind,
                                             EssentialCategory left, EssentialCategory right);

        /**
         * @brief The essential category of an additive expression over character data.
         * @param kind  The operator.
         * @param left  The left operand's essential category.
         * @param right The right operand's essential category.
         * @return      Character for a permitted form, signed otherwise — including
         *              character minus character, which is a count rather than a
         *              character.
         */
        EssentialCategory character_additive_category(clang::BinaryOperatorKind kind,
                                                      EssentialCategory         left,
                                                      EssentialCategory         right);

        /**
         * @brief  The width in bits of an expression's essential type.
         *
         * Not the width the language evaluates the expression at: an integer constant
         * takes the type of lowest rank that can represent its value (Appendix D.3), and
         * an operand keeps the width it had before integer promotion. This is what makes
         * "narrower" and "wider" mean what the rules intend.
         *
         * @return The width, or 0 if the expression has no essential type.
         */
        uint64_t essential_width_of(const clang::Expr* expr, clang::ASTContext& context);

        /**
         * @brief  The width in bits of an assignment destination's essential type.
         * @param  destination The expression assigned to, or nullptr where there is none
         *                     (an object's initializer, where the declared type is all
         *                     there is).
         * @param  declared    The destination's declared type.
         * @return The width, or 0 if the destination has no essential type.
         *
         * Separate from essential_width_of because a destination is reached as a type,
         * not as a value — and for one destination the two differ. **A bit-field's
         * essential type is the type able to represent it (Appendix D.4), not the
         * storage unit it was declared in**, and that width lives on the declaration
         * rather than on the type: a `uint32_t x: 8` is a QualType saying 32 bits and a
         * FieldDecl saying 8.
         *
         * Reading the declared width instead made an 8-bit value assigned to an 8-bit field
         * look like a widening assignment to 32 bits — Rule 10.6 reported it and Rule 10.3
         * missed the narrowing case in the same breath. The read side had this right; the
         * write side never went through it.
         */
        uint64_t essential_width_of_destination(const clang::Expr* destination,
                                                clang::QualType    declared,
                                                clang::ASTContext& context);

        /**
         * @brief  Whether an expression is a *composite expression* (Section 5.10.3).
         *
         * A non-constant expression that is the direct result of a composite operator:
         * multiplicative, binary additive, bitwise, shift, or a conditional whose second
         * or third operand is composite. A parenthesised composite expression, and a
         * unary + or - applied to one, are composite too. The results of assignment,
         * increment and decrement, and casts are not, and neither is any constant
         * expression.
         *
         * The distinction matters because the width an arithmetic expression is
         * evaluated at is fixed by its operands — not by what it is later assigned or
         * cast to, which is the misconception Rules 10.6 to 10.8 guard against.
         */
        bool is_composite_expression(const clang::Expr* expr, clang::ASTContext& context);

        /*
         *   A call of the Standard Library that a function-like macro of a system header
         *   writes in its own way. C 7.1.4 lets any library function be implemented as
         *   a macro as well, and glibc does so for <ctype.h> in C: 'isalpha( c)' expands
         *   to a lookup in a table and a bitwise and. What that expansion spells is the
         *   library's, and what it means is the function's: a call returning the
         *   declared type, its argument converted to the declared parameter.
         */
        struct LibraryMacroCall
        {
            const clang::FunctionDecl* function = nullptr;
            clang::SourceLocation      name;  // the macro's name where it is used
            clang::SourceLocation      close; // the parenthesis closing its arguments
        };

        /**
         * @brief  The library function whose macro one expression is the whole
         *         expansion of.
         * @param  expr The expression itself: nothing is stripped from it.
         * @return The call, with a null function where the expression is not the whole
         *         of one expansion of a system header's function-like macro named as a
         *         library function is. The macros the Standard specifies as
         *         type-generic (isnan, signbit and the rest) are not such macros, which
         *         a function of the same name -- glibc declares some -- does not
         *         describe.
         */
        LibraryMacroCall library_macro_at(const clang::Expr* expr, clang::ASTContext& context);

        /**
         * @brief  The same, where the expansion is something other than a call: one that
         *         is a call already has a callee of its own, whose declaration says what
         *         its type and its parameters are.
         */
        LibraryMacroCall library_call_expanded_at(const clang::Expr* expr,
                                                  clang::ASTContext& context);

        /**
         * @brief  The library function an expression stands for, looking through the
         *         parentheses and implicit conversions around an expansion
         *         (library_call_expanded_at); null where it stands for none.
         */
        const clang::FunctionDecl* library_function_behind_macro(const clang::Expr* expr,
                                                                 clang::ASTContext& context);

        /**
         * @brief  The argument the use of such a macro was given: the largest
         *         subexpression written between its parentheses. Null where there is not
         *         exactly one, or the function does not take exactly one.
         */
        const clang::Expr* library_macro_argument(const clang::Expr*      expansion,
                                                  const LibraryMacroCall& call,
                                                  clang::ASTContext&      context);
    } // namespace detail
} // namespace envy_ast
