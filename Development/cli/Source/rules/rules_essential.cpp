/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_essential.cpp
* Description: Detectors for MISRA C:2025 chapter 10 (The essential type model).
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Report a macro's
*                                    use-site violations at
*                                    each use, and name the
*                                    macro chain
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "essential_type.hpp"
#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R096 · MISRA C:2025 Rule 10.1 — an operand must not have an essential type the
        // operator has no sensible meaning for. The amplification is a table of operator
        // against essential type category; the rows implemented here are the ones that
        // need no further judgement:
        //
        //   * a Boolean used as a number — arithmetic, bitwise, shift or relational;
        //   * character data used as a number — multiplicative, bitwise or shift (the
        //     additive cases are Rule 10.2's, which is more specific);
        //   * an enumeration used as a number — arithmetic, bitwise or shift;
        //
        // Note which operators are *absent* from the last two: comparing two enumerated
        // values, or two characters, is ordering things of the same kind and the standard
        // gives both as compliant. Only a Boolean is meaningless to order, having just
        // the two values. Folding the relational operators in with the arithmetic ones
        // made `divider < min_divider` a finding on every enumerated comparison.
        //   * a floating value where the language requires an integer — the remainder,
        //     bitwise and shift operators;
        //   * anything that is not Boolean used as an operand of !, && or ||.
        //
        // Pointer expressions are outside the model altogether, so `if (!p)` raises
        // nothing here — that is Rule 11.11's concern.
        void RuleVisitor::check_operand_essential_type(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();

            if (op->isLogicalOp())
            {
                check_boolean_operand(op->getLHS(), op->getOperatorLoc());
                check_boolean_operand(op->getRHS(), op->getOperatorLoc());

                // Chapter 11: the model excludes pointers, so a pointer operand of a
                // logical operator is Rule 11.11's business rather than 10.1's.
                check_implicit_null_test(op->getLHS());
                check_implicit_null_test(op->getRHS());
                return;
            }

            const bool arithmetic = (kind == clang::BO_Mul) || (kind == clang::BO_Div) ||
                                    (kind == clang::BO_MulAssign) ||
                                    (kind == clang::BO_DivAssign);
            const bool remainder  = (kind == clang::BO_Rem) || (kind == clang::BO_RemAssign);
            const bool bitwise  = (kind == clang::BO_And) || (kind == clang::BO_Or) ||
                                  (kind == clang::BO_Xor) || (kind == clang::BO_AndAssign) ||
                                  (kind == clang::BO_OrAssign) || (kind == clang::BO_XorAssign);
            const bool shift    = op->isShiftOp() || op->isShiftAssignOp();
            const bool additive = (kind == clang::BO_Add) || (kind == clang::BO_Sub) ||
                                  (kind == clang::BO_AddAssign) ||
                                  (kind == clang::BO_SubAssign);
            const bool relational = (kind == clang::BO_LT) || (kind == clang::BO_GT) ||
                                    (kind == clang::BO_LE) || (kind == clang::BO_GE);

            if (!arithmetic && !remainder && !bitwise && !shift && !additive && !relational)
            {
                return;
            }

            const bool integer_only = remainder || bitwise || shift;
            const bool numeric      = arithmetic || additive || relational || integer_only;

            // A relational operator orders values; ordering two enumerated values or two
            // characters is meaningful, so neither category is "used as a number" there.
            const bool character_is_numeric = !additive && !relational;
            const bool enum_is_numeric      = !relational;

            check_numeric_operand(op->getLHS(), numeric, integer_only, character_is_numeric,
                                  enum_is_numeric, op->getOperatorLoc());
            check_numeric_operand(op->getRHS(), numeric, integer_only, character_is_numeric,
                                  enum_is_numeric, op->getOperatorLoc());

            // Rationales 6 and 7 -- the bit-pattern operators, whose operands must be
            // essentially unsigned. The two rationales OVERLAP on a shift's right
            // operand, which both of them name, and exception 1 carves out of that
            // overlap: only there may a non-negative integer constant expression of
            // essentially signed type stand. That is why the magnitude flag is passed for
            // the right operand of a shift and for nothing else -- bolting the exception
            // onto the clause as a whole would excuse `s8a & 2`, and leaving it off would
            // report `u8a << 1`, and MISRA gives the first as non-compliant and the
            // second as compliant.
            if (bitwise || shift)
            {
                check_bit_operand(op->getLHS(), true, false, false, op->getOperatorLoc());
                check_bit_operand(op->getRHS(), true, shift, false, op->getOperatorLoc());
            }
        }

        // The unary operators the same table covers: + and - have no meaning for a
        // Boolean, character or enumeration value, and ++ / -- none for a Boolean or an
        // enumeration value.
        void RuleVisitor::check_operand_essential_type(clang::UnaryOperator* op)
        {
            const clang::UnaryOperatorKind kind = op->getOpcode();

            if (kind == clang::UO_LNot)
            {
                check_boolean_operand(op->getSubExpr(), op->getOperatorLoc());
                check_implicit_null_test(op->getSubExpr());
                return;
            }

            const bool numeric      = (kind == clang::UO_Plus) || (kind == clang::UO_Minus) ||
                                      op->isIncrementDecrementOp();
            const bool integer_only = (kind == clang::UO_Not);

            if (!numeric && !integer_only)
            {
                return;
            }

            // The ++ and -- row of the table restricts a Boolean, an enumeration and a
            // complex value, and leaves the character column empty: stepping a
            // character is the `c + 1` that Rule 10.2 permits. Unary + and - keep it.
            // Until 2026-10-16 every `c++` was reported here while `c += 1` and
            // `c = c + 1` were not, which is the same operation spelled three ways.
            const bool character_is_numeric = !op->isIncrementDecrementOp();

            check_numeric_operand(op->getSubExpr(), numeric, integer_only, character_is_numeric,
                                  true, op->getOperatorLoc());

            // Rationale 6 again for the bitwise complement, and rationale 8 for unary
            // minus, which is its mirror image: whether `-u8a` comes out negative or a
            // very large positive value depends on how wide the implementation makes int.
            if (kind == clang::UO_Not)
            {
                check_bit_operand(op->getSubExpr(), true, false, false, op->getOperatorLoc());
            }
            else if (kind == clang::UO_Minus)
            {
                check_bit_operand(op->getSubExpr(), false, false, true, op->getOperatorLoc());
            }
        }

        // An operand of !, && or || is interpreted as a truth value, so it has to be
        // one. A pointer is outside the model and is left to Rule 11.11.
        void RuleVisitor::check_boolean_operand(const clang::Expr*    operand,
                                                clang::SourceLocation applied_by)
        {
            const EssentialCategory category = essential_category_of(operand, context);

            if ((category != EssentialCategory::None) &&
                (category != EssentialCategory::Boolean))
            {
                report_at_use("R096", operand->getBeginLoc(),
                              boolean_operand_message(essential_category_name(category)),
                              { operand }, { applied_by });
            }
        }

        // An operand used as a number must not be a Boolean, character or enumeration
        // value; one where the language requires an integer must not be floating either.
        void RuleVisitor::check_numeric_operand(const clang::Expr* operand, bool numeric,
                                                bool integer_only, bool character_is_numeric,
                                                bool                  enum_is_numeric,
                                                clang::SourceLocation applied_by)
        {
            const EssentialCategory category = essential_category_of(operand, context);

            if (numeric && ((category == EssentialCategory::Boolean) ||
                            (enum_is_numeric && (category == EssentialCategory::Enum))))
            {
                report_at_use("R096", operand->getBeginLoc(),
                              numeric_operand_message(essential_category_name(category)),
                              { operand }, { applied_by });
                return;
            }

            if (numeric && character_is_numeric && (category == EssentialCategory::Character))
            {
                report_at_use("R096", operand->getBeginLoc(),
                              numeric_operand_message(essential_category_name(category)),
                              { operand }, { applied_by });
                return;
            }

            if (integer_only && is_floating_category(category))
            {
                report_at_use("R096", operand->getBeginLoc(),
                              integer_operand_message(essential_category_name(category)),
                              { operand }, { applied_by });
            }
        }

        // Rule 10.1's rationales 6, 7 and 8, which are the rows of its table this project
        // had no clause for: a shift or bitwise operator works on a bit pattern, and only
        // an essentially unsigned operand has one the language fixes.
        //
        // The ENUMERATION half of 6 and 7 is deliberately not here. check_numeric_operand
        // already reports an enumeration operand of these operators through its own
        // clause, and `nc_ess_enum_as_number.c` pins it; a second report of the same thing
        // would only say it twice.
        void RuleVisitor::check_bit_operand(const clang::Expr* operand, bool unsigned_only,
                                            bool magnitude, bool reject_unsigned,
                                            clang::SourceLocation applied_by)
        {
            const EssentialCategory category = essential_category_of(operand, context);

            if (unsigned_only && (category == EssentialCategory::Signed))
            {
                // Exception 1: a NON-NEGATIVE INTEGER CONSTANT EXPRESSION of essentially
                // signed type may be a shift magnitude. MISRA gives `u8a << 1` as
                // compliant and `u8a << -1` as non-compliant, so the value is the whole
                // of the difference — and it is an integer constant expression the
                // exception names, not something a compiler happens to be able to fold.
                if (magnitude && is_non_negative_constant(operand))
                {
                    return;
                }

                report_at_use("R096", operand->getBeginLoc(), bit_operand_message(),
                              { operand }, { applied_by });
                return;
            }

            if (reject_unsigned && (category == EssentialCategory::Unsigned))
            {
                report_at_use("R096", operand->getBeginLoc(), unsigned_negation_message(),
                              { operand }, { applied_by });
            }
        }

        // Exception 1's own test, kept apart because "non-negative" is about the value and
        // "integer constant expression" is about the Standard's definition rather than
        // about what this build of Clang can fold.
        bool RuleVisitor::is_non_negative_constant(const clang::Expr* operand) const
        {
            const std::optional<llvm::APSInt> value = const_value(operand, context);

            return value.has_value() && !value->isNegative();
        }

        // R099 · MISRA C:2025 Rule 10.4 — both operands of an operator that performs the
        // usual arithmetic conversions must belong to the same essential type category.
        // Mixing categories makes the result turn on conversion rules that are easy to
        // misjudge — a negative signed value becoming a very large unsigned one above
        // all.
        //
        // The rule covers the binary arithmetic and relational operators and the second
        // and third operands of the conditional operator, but not the shift operators,
        // the logical operators, the comma operator, or increment and decrement. The
        // character-offset arithmetic Rule 10.2 permits is excepted here too.
        void RuleVisitor::check_same_essential_category(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();

            const bool covered =
                (kind == clang::BO_Mul) || (kind == clang::BO_Div) || (kind == clang::BO_Rem) ||
                (kind == clang::BO_Add) || (kind == clang::BO_Sub) || (kind == clang::BO_LT) ||
                (kind == clang::BO_GT) || (kind == clang::BO_LE) || (kind == clang::BO_GE) ||
                (kind == clang::BO_EQ) || (kind == clang::BO_NE) || (kind == clang::BO_And) ||
                (kind == clang::BO_Or) || (kind == clang::BO_Xor) ||
                (kind == clang::BO_MulAssign) || (kind == clang::BO_DivAssign) ||
                (kind == clang::BO_RemAssign) || (kind == clang::BO_AddAssign) ||
                (kind == clang::BO_SubAssign) || (kind == clang::BO_AndAssign) ||
                (kind == clang::BO_OrAssign) || (kind == clang::BO_XorAssign);
            if (!covered)
            {
                return;
            }

            // Rule 10.2 governs character arithmetic and permits an offset to be added
            // to, or subtracted from, character data.
            const bool additive = (kind == clang::BO_Add) || (kind == clang::BO_Sub) ||
                                  (kind == clang::BO_AddAssign) ||
                                  (kind == clang::BO_SubAssign);

            // Name the operator, and say which side is which. A line often carries
            // several operators this rule covers -- `dst[index - 1] = src[index - 1]`
            // raises it twice, on the two subtractions -- and a message that says only
            // "this operator" leaves the reader to guess which, or to read the finding
            // as being about the assignment. The location carries the column, but a
            // message should stand on its own.
            const std::string spelling = clang::BinaryOperator::getOpcodeStr(kind).str();

            compare_essential_categories(op->getLHS(), op->getRHS(), op->getOperatorLoc(),
                                         spelling, additive);
        }

        // R099 · Rule 10.4 for the conditional operator, whose second and third operands
        // the amplification names in so many words -- and which this detector's own
        // comment above claimed until 2026-10-16 while the function it describes
        // accepted nothing but a binary operator. MISRA's character exceptions are about
        // + and - and do not reach here; the real/complex one does, and says so.
        void RuleVisitor::check_conditional_categories(const clang::ConditionalOperator* op)
        {
            compare_essential_categories(op->getTrueExpr(), op->getFalseExpr(),
                                         op->getQuestionLoc(), "?:", false);
        }

        // The comparison itself, shared by the two nodes the rule covers.
        void RuleVisitor::compare_essential_categories(const clang::Expr*    left_operand,
                                                       const clang::Expr*    right_operand,
                                                       clang::SourceLocation where,
                                                       const std::string&    spelling,
                                                       bool                  character_offset)
        {
            const EssentialCategory left  = essential_category_of(left_operand, context);
            const EssentialCategory right = essential_category_of(right_operand, context);

            if ((left == EssentialCategory::None) || (right == EssentialCategory::None))
            {
                return;
            }

            if (left == right)
            {
                // One category on both sides settles the rule, with one exception: the
                // Enum category stands for many essential types, one per named
                // enumeration (Appendix D.5). Two DIFFERENT enumerations are two
                // categories as far as this rule is concerned, and MISRA gives that as a
                // non-compliant example in both directions.
                if (left != EssentialCategory::Enum)
                {
                    return;
                }

                const clang::EnumDecl* left_enum  = essential_enumeration_of(left_operand);
                const clang::EnumDecl* right_enum = essential_enumeration_of(right_operand);

                // A null on either side means the operand's enumeration could not be
                // determined -- an int-typed expression built out of enumerators, say.
                // Nothing is proved, so nothing is reported.
                if ((left_enum == nullptr) || (right_enum == nullptr) ||
                    (left_enum == right_enum))
                {
                    return;
                }

                report_at_use("R099", where,
                              mixed_enumeration_message(enumeration_name(left_enum),
                                                        enumeration_name(right_enum)),
                              { left_operand, right_operand }, { where });

                return;
            }

            if (character_offset && ((left == EssentialCategory::Character) ||
                                     (right == EssentialCategory::Character)))
            {
                return;
            }

            // Exception 3 -- a real and a complex floating operand mix with semantics
            // the language defines. MISRA's own compliant example is `cf32a += f32a`,
            // which this rule reported until 2026-10-16.
            if (is_floating_category(left) && is_floating_category(right))
            {
                return;
            }

            report_at_use("R099", where,
                          mixed_category_message(spelling.c_str(),
                                                 essential_category_name(left),
                                                 essential_category_name(right)),
                          { left_operand, right_operand }, { where });
        }

        // R097 · MISRA C:2025 Rule 10.2 — character data must not be used in general
        // arithmetic. Only two forms carry meaning: adding an integer to a character,
        // and subtracting an integer or another character from one — the operations
        // behind converting a digit to its value or applying an offset within a
        // character range. Anything else treats an encoding as a number.
        void RuleVisitor::check_character_arithmetic(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();
            const bool addition    = (kind == clang::BO_Add) || (kind == clang::BO_AddAssign);
            const bool subtraction = (kind == clang::BO_Sub) || (kind == clang::BO_SubAssign);

            if (!addition && !subtraction)
            {
                return;
            }

            const EssentialCategory left  = essential_category_of(op->getLHS(), context);
            const EssentialCategory right = essential_category_of(op->getRHS(), context);
            if ((left != EssentialCategory::Character) &&
                (right != EssentialCategory::Character))
            {
                return;
            }

            // The shared predicate, so that what this rule REPORTS and what the model
            // calls the expression's category cannot drift apart. They had: the model
            // answered "character" for every additive form involving one, including the
            // three that return the standard type.
            if (!character_additive_is_permitted(kind, left, right))
            {
                report_at_use("R097", op->getOperatorLoc(), character_arithmetic_message(),
                              { op });
            }
        }

        // R098 · MISRA C:2025 Rule 10.3 — reports an assignment to an object whose
        // essential type is narrower than the value's, or in another category. C performs
        // these conversions silently, so value, sign or precision can be lost with
        // nothing in the source to mark it.
        //
        // R101 · MISRA C:2025 Rule 10.6 — and a *composite* expression must not be
        // assigned to an object of wider essential type either: the expression was
        // already evaluated at its own width, so the wider destination only suggests a
        // range the arithmetic never had.
        void RuleVisitor::check_assignment_essential_type(clang::QualType       target,
                                                          const clang::Expr*    target_expr,
                                                          const clang::Expr*    value,
                                                          clang::SourceLocation location)
        {
            // Where the macro case falls (report_at_use). An assignment expression is a
            // construct a macro can write whole, both sides of it; an initialiser, an
            // argument or a return value converts into a destination the use declares,
            // and is reported there whatever wrote the value.
            const auto report_assignment = [&](const char* rule_id, std::string message)
            {
                if (target_expr != nullptr)
                {
                    report_at_use(rule_id, location, std::move(message), { value, target_expr },
                                  { location });
                    return;
                }

                report_at_use(rule_id, location, std::move(message));
            };

            if (target.isNull() || (value == nullptr))
            {
                return;
            }

            const EssentialCategory target_category = essential_category_of_type(target);

            // A compound assignment stores the notional 'x op y', so its category is not
            // the node's own -- which is the destination's. Everything below is unchanged
            // by that: the same judgement, reached from one more syntactic form.
            const auto*             compound = llvm::dyn_cast<clang::BinaryOperator>(value);
            const EssentialCategory value_category =
                ((compound != nullptr) && compound->isCompoundAssignmentOp())
                    ? assigned_value_category(compound, context)
                    : essential_category_of(value, context);
            if ((target_category == EssentialCategory::None) ||
                (value_category == EssentialCategory::None))
            {
                return; // pointers and anything else the model does not classify
            }

            // Through essential_width_of_destination rather than type_width, so that a
            // bit-field is measured at the width Appendix D.4 gives it and not at the
            // width of the storage unit it was declared in. Both rules below depend on
            // it, in opposite directions.
            const uint64_t target_width =
                essential_width_of_destination(target_expr, target, context);
            const uint64_t value_width = essential_width_of(value, context);

            if (target_category != value_category)
            {
                // A signed constant that the destination can represent is permitted.
                if ((value_category == EssentialCategory::Signed) &&
                    (target_category == EssentialCategory::Unsigned) &&
                    fits_target(value, target_expr, target))
                {
                    return;
                }

                report_assignment("R098", assignment_category_message(
                                              essential_category_name(value_category),
                                              essential_category_name(target_category)));
                return;
            }

            const std::string target_type = target.getAsString();

            if ((value_width > target_width) && (target_width != 0U))
            {
                report_assignment("R098", assignment_narrowing_message(value_width, target_type,
                                                                       target_width));
                return;
            }

            if ((value_width < target_width) && (value_width != 0U) &&
                is_composite_expression(value, context))
            {
                report_assignment(
                    "R101", composite_widening_message(value_width, target_type, target_width));
            }
        }

        // R098 / R101 · Rules 10.3 and 10.6 over an ARGUMENT, which is one of the
        // assigning operations both rules cover. Rule 10.3's amplification says
        // "assignment as defined in the Glossary" and its own non-compliant list carries
        // `use_uint32 ( s32a );` and `use_uint16 ( u32a );`; Rule 10.6's amplification
        // says outright that it covers the assigning operations Rule 10.3 describes, and
        // its own non-compliant example is `use_uint32 ( u16a + u16b );`.
        //
        // Three shapes are passed over, and each for a reason the language supplies
        // rather than for convenience. A call through a POINTER names no parameters to
        // compare against. A call with no PROTOTYPE declares none either, and the
        // language converts nothing. And an argument beyond the declared parameters went
        // through an ELLIPSIS, where there is no destination type at all -- Rule 17.1
        // has that construct and this rule does not.
        void RuleVisitor::check_argument_essential_type(const clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();

            if ((callee == nullptr) || !callee->hasPrototype())
            {
                return;
            }

            // A call the user did not write. <stdatomic.h> spells atomic_thread_fence as
            // a macro over a compiler builtin whose parameter is declared int, so the
            // enumerated memory order the user passes meets a signed parameter that
            // exists nowhere in the C Standard's own declaration of the function. The
            // mismatch is the header's, and isInSystemMacro asks about the SPELLING --
            // isInSystemHeader asks about the expansion and answers no, which is the same
            // distinction the assert() conversion needed.
            if (context.getSourceManager().isInSystemMacro(call->getBeginLoc()))
            {
                return;
            }

            const unsigned int declared = callee->getNumParams();
            const unsigned int supplied = call->getNumArgs();
            const unsigned int checked  = (supplied < declared) ? supplied : declared;
            unsigned int       at       = 0U;

            for (at = 0U; at < checked; ++at)
            {
                const clang::ParmVarDecl* parameter = callee->getParamDecl(at);
                const clang::Expr*        argument  = call->getArg(at);

                if ((parameter == nullptr) || (argument == nullptr))
                {
                    continue;
                }

                // No destination EXPRESSION: a parameter is not a bit-field, so the
                // declared type is the whole of what Appendix D.4 would be asked about.
                check_assignment_essential_type(parameter->getType(), nullptr, argument,
                                                argument->getBeginLoc());
            }
        }

        // Rule 10.3's first exception, which has THREE conditions: an essentially signed
        // INTEGER CONSTANT EXPRESSION, of a RANK no greater than signed int, whose VALUE
        // the destination can represent. This asked about the value alone, and asked even
        // that of the wrong node.
        bool RuleVisitor::fits_target(const clang::Expr* value, const clang::Expr* target_expr,
                                      clang::QualType target) const
        {
            if (value == nullptr)
            {
                return false;
            }

            // Ask the constant as WRITTEN. The node this rule is handed carries the
            // implicit conversion the assignment performs, so evaluating it answers with
            // the value AFTER the very conversion the exception exists to question:
            // `uint8_t u8a; u8a = -1;` folded to 255, which is not negative and does fit
            // in eight bits — so the exception covered MISRA's own non-compliant example
            // and the isNegative() guard below could never once have fired.
            const clang::Expr* written = value->IgnoreParenImpCasts();

            clang::Expr::EvalResult evaluated;
            if (!const_int(written, evaluated, context))
            {
                return false;
            }

            const llvm::APSInt number = evaluated.Val.getInt();
            if (number.isNegative())
            {
                return false;
            }

            // The rank clause, asked of the one shape whose essential type this model can
            // answer for outright. Appendix D.6.1 lowers an integer constant only when its
            // standard type is int or unsigned int, so a constant written with a wider
            // suffix keeps a rank the exception does not reach — which is why MISRA gives
            // `u8a = 6L;` as non-compliant, the value fitting and the rank being what the
            // exception names.
            //
            // Deliberately NOT asked of a larger expression: D.7.9 lowers a constant
            // expression to the rank of its RESULT, so `u8a = 6L - 0L;` is essentially
            // signed char and compliant however its operands are written. Reading the
            // standard type there would report it.
            if (llvm::isa<clang::IntegerLiteral>(written))
            {
                const clang::QualType written_type =
                    written->getType().getCanonicalType().getUnqualifiedType();

                if ((written_type != context.IntTy) && (written_type != context.UnsignedIntTy))
                {
                    return false;
                }
            }

            // The destination at the width Appendix D.4 gives it. A bit-field is as wide
            // as the type that can represent it and not as wide as the storage unit it was
            // declared in, which the caller two branches up already knew and this one did
            // not: `struct { uint32_t f: 4; } s; s.f = 300;` was measured against
            // thirty-two bits and let through.
            return number.getActiveBits() <=
                   essential_width_of_destination(target_expr, target, context);
        }

        // R102 · MISRA C:2025 Rule 10.7 — if one operand of an arithmetic operator is a
        // composite expression, the other must not have a wider essential type: the
        // composite sub-expression is computed at its own narrower width and only then
        // widened, so part of the calculation silently happens in a smaller type than
        // the expression as a whole appears to use.
        void RuleVisitor::check_composite_operand(clang::BinaryOperator* op)
        {
            // Section 5.10.3 settles the compound forms in one sentence: a compound
            // assignment is the assignment of the result of its corresponding composite
            // operator. So `u32a += ( u16a + u16b )` asks this rule exactly what
            // `u32a = u32a + ( u16a + u16b )` asks, and MISRA gives the first of those as
            // its own non-compliant example with `u32a += ( u32b + u16b )` beside it as
            // the compliant one. Chapter 10 had this gate alone among its five: R096,
            // R097, R098 and R099 all list the *Assign opcodes already.
            //
            // The SHIFT-assign forms are deliberately absent, as the plain shifts are:
            // Rule 10.7 is about operators that perform the usual arithmetic
            // conversions, and a shift performs none — its result takes its type from the
            // left operand alone (Appendix D.7.4).
            const clang::BinaryOperatorKind kind = op->getOpcode();
            const bool                      covered =
                (kind == clang::BO_Mul) || (kind == clang::BO_Div) || (kind == clang::BO_Rem) ||
                (kind == clang::BO_Add) || (kind == clang::BO_Sub) || (kind == clang::BO_And) ||
                (kind == clang::BO_Or) || (kind == clang::BO_Xor) ||
                (kind == clang::BO_MulAssign) || (kind == clang::BO_DivAssign) ||
                (kind == clang::BO_RemAssign) || (kind == clang::BO_AddAssign) ||
                (kind == clang::BO_SubAssign) || (kind == clang::BO_AndAssign) ||
                (kind == clang::BO_OrAssign) || (kind == clang::BO_XorAssign);
            if (!covered)
            {
                return;
            }

            const clang::Expr* left  = op->getLHS();
            const clang::Expr* right = op->getRHS();

            const uint64_t left_width  = essential_width_of(left, context);
            const uint64_t right_width = essential_width_of(right, context);
            if ((left_width == 0U) || (right_width == 0U))
            {
                return;
            }

            const bool left_composite  = is_composite_expression(left, context);
            const bool right_composite = is_composite_expression(right, context);

            // Exactly one of the two can hold: each requires the *other* operand to be
            // the wider one, and both cannot be wider than each other. So the side that
            // triggered is the side to name.
            const bool left_triggers  = left_composite && (right_width > left_width);
            const bool right_triggers = right_composite && (left_width > right_width);

            if (left_triggers || right_triggers)
            {
                const std::string spelling = clang::BinaryOperator::getOpcodeStr(kind).str();

                report_at_use("R102", op->getOperatorLoc(),
                              composite_operand_message(
                                  spelling.c_str(), left_triggers ? "left" : "right",
                                  left_triggers ? left_width : right_width,
                                  left_triggers ? right_width : left_width),
                              { op });
            }
        }

        // Chapter 10 owns the explicit cast node.
        bool RuleVisitor::VisitExplicitCastExpr(clang::ExplicitCastExpr* cast)
        {
            check_cast_essential_type(cast);

            // Chapter 8: R031 (8.14) and R034 (8.2) on the type the cast names.
            check_written_type(cast->getTypeInfoAsWritten(), cast->getBeginLoc());

            // MISRA C++:2023 chapter 8's cast rules — R361, R362, R364, R365 and R366.
            // They constrain the same conversions C's chapter 11 does but state each of
            // them differently, so they are their own detectors reported from the same
            // node rather than twins (rules_cpp_casts.cpp).
            check_cpp_explicit_cast(cast);

            return true;
        }

        // R100 · MISRA C:2025 Rule 10.5 — a value should not be cast to an essential type
        // of an unsuitable category. A cast normally tells the reader the conversion is
        // deliberate, but these particular conversions have no sensible meaning: a cast
        // to a Boolean type does not necessarily produce zero or one, and a cast to an
        // enumeration can produce a value the enumeration does not name.
        //
        // R103 · MISRA C:2025 Rule 10.8 — and a *composite* expression must not be cast
        // to a different category or a wider type: it has already been evaluated at its
        // own width, so a widening cast does not give the arithmetic the range it appears
        // to promise.
        void RuleVisitor::check_cast_essential_type(clang::ExplicitCastExpr* cast)
        {
            const clang::Expr*      operand = cast->getSubExpr();
            const EssentialCategory to   = essential_category_of_type(cast->getTypeAsWritten());
            const EssentialCategory from = essential_category_of(operand, context);

            if ((to == EssentialCategory::None) || (from == EssentialCategory::None))
            {
                return; // a cast to or from void, a pointer, and so on
            }

            if (is_inappropriate_cast(from, to, operand))
            {
                report_at_use("R100", cast->getBeginLoc(),
                              inappropriate_cast_message(essential_category_name(from),
                                                         essential_category_name(to)),
                              { cast });
            }

            if (!is_composite_expression(operand, context))
            {
                return;
            }

            const uint64_t to_width   = essential_width_of(cast, context);
            const uint64_t from_width = essential_width_of(operand, context);

            if ((from != to) || ((to_width > from_width) && (from_width != 0U)))
            {
                report_at_use("R103", cast->getBeginLoc(), composite_cast_message(), { cast });
            }
        }

        // The table of Rule 10.5: which conversions between essential type categories a
        // cast should not express.
        bool RuleVisitor::is_inappropriate_cast(EssentialCategory from, EssentialCategory to,
                                                const clang::Expr* operand) const
        {
            if (from == to)
            {
                return false; // including one enumeration to itself, which is redundant
            }

            // An INTEGER CONSTANT EXPRESSION with the value 0 or 1 and an essentially
            // SIGNED or essentially UNSIGNED type may be cast to a Boolean type: that is
            // how a Boolean model is written where the language has no Boolean type of
            // its own. The exception names three things and this asked about one.
            //
            // The category is what MISRA's own non-compliant example turns on: `(
            // bool_t) ENUM_0` is an enumeration constant of a named enumeration, so it
            // is essentially enum (Appendix D.6.2.1) and the exception cannot reach it —
            // but it evaluates to zero, so testing the value alone excused the very line
            // the rule is illustrated with.
            //
            // And "integer constant expression" is the Standard's predicate, not "can
            // Clang fold it": in C a const object is not one, so `const int32_t k = 1;
            // ( bool_t) k` is a cast of a variable and not of a constant. Rule 12.4 had
            // the same defect, and this was its second copy.
            if (to == EssentialCategory::Boolean)
            {
                if (is_numeric_integer_category(from))
                {
                    const std::optional<llvm::APSInt> number = const_value(operand, context);

                    if (number.has_value() && ((*number == 0) || (*number == 1)))
                    {
                        return false;
                    }
                }

                return true; // nothing else may be cast to Boolean
            }

            if (from == EssentialCategory::Boolean)
            {
                return true; // a truth value is not a number, a character or an enumerator
            }

            // Only the *destination* being an enumeration is inappropriate: the cast can
            // produce a value the enumeration does not name. Reading an enumerator as a
            // number is permitted -- its value is one the enumeration named, so nothing
            // is invented -- and the standard's own examples say so, giving a cast of an
            // enumerated value to a signed integer, and to a character, as compliant.
            // Casting one *enumeration to another* is inappropriate unless it is the same
            // enumeration, but the categories compared here do not distinguish one
            // enumeration from another, so that case is out of reach.
            if (to == EssentialCategory::Enum)
            {
                return true;
            }

            if (is_floating_category(from) && (to == EssentialCategory::Character))
            {
                return true;
            }

            if ((from == EssentialCategory::Character) && is_floating_category(to))
            {
                return true;
            }

            return false;
        }

        std::string RuleVisitor::character_arithmetic_message()
        {
            return "Character data is used in arithmetic that has no defined meaning for "
                   "it; only adding an integer offset to a character, or subtracting an "
                   "offset or another character from one, treats the data as what it is.";
        }

        std::string RuleVisitor::assignment_category_message(const char* from, const char* to)
        {
            return "A value of essentially " + std::string(from) +
                   " type is assigned to an object of essentially " + std::string(to) +
                   " type; the conversion is silent, so value, sign or precision can be "
                   "lost with nothing in the source to mark it.";
        }

        // Both of these rules are a width comparison, so both messages give the two
        // widths and name the destination. Saying only that something is "narrower"
        // leaves the reader to work out narrower than what, and the essential width is
        // frequently not the declared one -- a 4-bit field in a uint32_t storage unit is
        // essentially 8 bits (Appendix D.4), and a reader looking at the declaration
        // will reasonably conclude the tool is wrong.
        std::string RuleVisitor::assignment_narrowing_message(uint64_t           value_width,
                                                              const std::string& target_type,
                                                              uint64_t           target_width)
        {
            return "This assigns a value of essentially " + std::to_string(value_width) +
                   " bits to an object of type '" + target_type + "', essentially " +
                   std::to_string(target_width) +
                   " bits; the value is truncated silently — convert it explicitly if the "
                   "narrowing is intended.";
        }

        std::string RuleVisitor::composite_widening_message(uint64_t           value_width,
                                                            const std::string& target_type,
                                                            uint64_t           target_width)
        {
            return "This assigns an arithmetic expression evaluated at " +
                   std::to_string(value_width) + " bits to an object of type '" + target_type +
                   "', essentially " + std::to_string(target_width) +
                   " bits; the expression was already evaluated at its own width, so any "
                   "truncation or wrap-around has happened before the widening — compute it "
                   "in the wider type instead.";
        }

        // Same reasoning as the two above, with no destination to name: what this rule
        // compares is the two operands, so it is the two operand widths that go in, plus
        // which side carries the composite expression.
        std::string RuleVisitor::composite_operand_message(const char* spelling,
                                                           const char* side,
                                                           uint64_t    composite_width,
                                                           uint64_t    other_width)
        {
            return "The " + std::string(side) + " operand of '" + std::string(spelling) +
                   "' is an arithmetic expression evaluated at " +
                   std::to_string(composite_width) + " bits, while the other is essentially " +
                   std::to_string(other_width) +
                   " bits; part of the calculation is performed in a smaller type than the "
                   "expression as a whole appears to use.";
        }

        std::string RuleVisitor::inappropriate_cast_message(const char* from, const char* to)
        {
            return "This casts an essentially " + std::string(from) +
                   " value to an essentially " + std::string(to) +
                   " type, a conversion that has no sensible meaning even when written "
                   "out explicitly.";
        }

        std::string RuleVisitor::composite_cast_message()
        {
            return "An arithmetic expression is cast to a different essential type "
                   "category or to a wider type; it has already been evaluated at its own "
                   "width, so the cast does not give the calculation the range it appears "
                   "to promise.";
        }

        std::string RuleVisitor::boolean_operand_message(const char* category)
        {
            return "This operand of a logical operator is interpreted as a truth value "
                   "but has essentially " +
                   std::string(category) +
                   " type; compare it explicitly, so the code states the test it makes.";
        }

        std::string RuleVisitor::numeric_operand_message(const char* category)
        {
            return "This operand is used as a number but has essentially " +
                   std::string(category) +
                   " type, for which the operator has no defined meaning; convert it "
                   "explicitly if the arithmetic is intended.";
        }

        std::string RuleVisitor::bit_operand_message()
        {
            return "This operand of a shift or bitwise operator is essentially signed. "
                   "Such an operator works on a bit pattern, and the pattern a signed "
                   "value has is the implementation's choice rather than the language's "
                   "-- where the sign bit sits, what a right shift brings in, what "
                   "happens on overflow. An unsigned operand has one the Standard fixes.";
        }

        std::string RuleVisitor::unsigned_negation_message()
        {
            return "This applies unary minus to an essentially unsigned operand, and "
                   "whether the result is a negative value or a very large positive one "
                   "depends on the width the implementation gives int. Convert the "
                   "operand to a signed type wide enough to hold it, and the answer stops "
                   "depending on the target.";
        }

        std::string RuleVisitor::integer_operand_message(const char* category)
        {
            return "This operand has essentially " + std::string(category) +
                   " type, but the operator requires an integer; a floating value has "
                   "no bit pattern the language defines for this purpose.";
        }

        // What to call an enumeration in a message. The tag if it has one, otherwise the
        // typedef name -- 'typedef enum { ... } flt_error_t;' is how a great deal of
        // embedded C spells an enumeration, and asking only for the tag leaves the
        // reader with "an unnamed enumeration and an unnamed enumeration", which names
        // neither of the two types the finding is about.
        std::string RuleVisitor::enumeration_name(const clang::EnumDecl* enumeration)
        {
            if (enumeration == nullptr)
            {
                return std::string();
            }

            if (enumeration->getIdentifier() != nullptr)
            {
                return enumeration->getNameAsString();
            }

            const clang::TypedefNameDecl* alias = enumeration->getTypedefNameForAnonDecl();

            return (alias != nullptr) ? alias->getNameAsString() : std::string();
        }

        std::string RuleVisitor::mixed_enumeration_message(const std::string& left,
                                                           const std::string& right)
        {
            const std::string left_name  = left.empty() ? std::string("an unnamed "
                                                                      "enumeration")
                                                        : ("'" + left + "'");
            const std::string right_name = right.empty() ? std::string("an unnamed "
                                                                       "enumeration")
                                                         : ("'" + right + "'");

            return "These operands belong to two different enumerations, " + left_name +
                   " and " + right_name +
                   ". Each enumerated type is a type of its own, and the values of one "
                   "say nothing about the values of the other — the comparison "
                   "happens on the integers behind them, which is rarely what was "
                   "meant.";
        }

        std::string RuleVisitor::mixed_category_message(const char* spelling, const char* left,
                                                        const char* right)
        {
            return "The operands of '" + std::string(spelling) +
                   "' have different essential type categories: the left is " +
                   std::string(left) + ", the right is " + std::string(right) +
                   ". The result then turns on conversion rules that are easy to "
                   "misjudge — a negative signed value becoming a very large unsigned "
                   "one above all.";
        }
    } // namespace detail
} // namespace envy_ast
