/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_expressions.cpp
* Description: Detectors for MISRA C:2025 chapter 12 (Expressions) — operator
*              and expression discipline.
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
* 10.12.2026    Iaroslav Zaikin      The comma Clang writes
*                                    in recovery passed over
********************************************************************************
*/

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R043 · MISRA C:2025 Rule 12.5 — chapter 12's sizeof / alignof node. Only
        // the sizeof form matters here.
        bool RuleVisitor::VisitUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr)
        {
            // Dir 4.8: R208 — asking a record's size or alignment needs its definition.
            note_record_completeness(expr->isArgumentType()
                                         ? expr->getArgumentType()
                                         : expr->getArgumentExpr()->getType());

            check_sizeof_array_param(expr);
            check_sizeof_parentheses(expr);
            check_cpp_sizeof_parentheses(expr);

            // Chapter 8: R031 (8.14) and R034 (8.2) on a type name given as the operand.
            // Chapter 18: R129 (18.8) — 'sizeof( int32_t[ n ] )' names a variable-length
            // array type as plainly as a declaration does, and the rule bans the type;
            // until 2026-10-16 only declarations were asked. An expression operand names
            // no type, and the object it reads was reported where it was declared.
            if (expr->isArgumentType())
            {
                check_written_type(expr->getArgumentTypeInfo(), expr->getBeginLoc());
                check_variable_length_array(expr->getArgumentType(), expr->getBeginLoc());
            }

            // Chapter 13: R121 (13.6) — the operand of sizeof must contain no side
            // effect, since it is normally not evaluated at all.
            check_sizeof_side_effects(expr);

            return true;
        }

        // R043 · MISRA C:2025 Rule 12.5 — sizeof applied to a function parameter that
        // was declared as an array. The language adjusts such a parameter to a
        // pointer, so sizeof measures the pointer, not the array — almost never what
        // the code intends. The array bound survives on the parameter's original
        // type, so that is what distinguishes it from a plain pointer parameter.
        void RuleVisitor::check_sizeof_array_param(clang::UnaryExprOrTypeTraitExpr* expr)
        {
            if (expr->getKind() != clang::UETT_SizeOf || expr->isArgumentType())
            {
                return; // alignof, or sizeof(type-name) — not sizeof of an object
            }

            const clang::Expr* operand = expr->getArgumentExpr()->IgnoreParenImpCasts();
            const auto*        ref     = llvm::dyn_cast<clang::DeclRefExpr>(operand);
            if (ref == nullptr)
            {
                return;
            }

            const auto* param = llvm::dyn_cast<clang::ParmVarDecl>(ref->getDecl());
            if (param != nullptr && param->getOriginalType()->isArrayType())
            {
                reporter.report("R043", expr->getBeginLoc(), sizeof_array_param_message());
            }
        }

        std::string RuleVisitor::sizeof_array_param_message()
        {
            return "sizeof is applied to a function parameter declared as an array; the "
                   "parameter is really a pointer, so this measures a pointer, not the "
                   "array — pass the element count as a separate parameter instead.";
        }

        // R044 · MISRA C:2025 Rule 12.2 — the right operand of a shift must lie in
        // [0, width-1] of the left operand's ESSENTIAL type. Decidable only when the
        // shift amount is a constant, so a variable amount is left alone.
        //
        // The width is the essential type model's, which is what the rule names and
        // what every rule in chapter 10 already reads: a uint8_t keeps eight bits
        // through promotion, a bit-field has the width Appendix D.4 gives it, and a
        // constant has the type of lowest rank that holds it -- so `1u << 10u`, MISRA's
        // own non-compliant example, is eight bits shifted ten. Until 2026-10-16 the
        // width was the C type of the operand with its implicit conversions stripped,
        // which saw a narrow OBJECT but not a narrow constant or a narrow composite.
        //
        // Two messages, because the two cases are different statements. Beyond the
        // width of the type the shift is actually performed in, the behaviour is
        // undefined. Within it but beyond the essential width it is defined, and what
        // the rule objects to is that the result depends on the width promotion gives
        // the operand rather than on any type the source states.
        //
        // A shift SPELLED in a system header's macro is the library's, not the
        // project's, though the reporter would see it at the expansion: `CTL_CODE`,
        // `FIONBIO` and `_IOW` shift narrow constants in exactly the way the essential
        // width now reads, and none of it is code the project can change. The width
        // made that reachable, so the guard R045 has came with it. A project macro is
        // still reported at each expansion -- its amount may come from the argument.
        void RuleVisitor::check_shift_range(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();
            if (kind != clang::BO_Shl && kind != clang::BO_Shr && kind != clang::BO_ShlAssign &&
                kind != clang::BO_ShrAssign)
            {
                return;
            }

            const clang::SourceLocation where = op->getOperatorLoc();
            if (where.isMacroID() && context.getSourceManager().isInSystemMacro(where))
            {
                return;
            }

            clang::Expr::EvalResult amount;
            if (!const_int(op->getRHS(), amount, context))
            {
                return; // a non-constant shift amount is undecidable here
            }

            const clang::Expr* lhs = op->getLHS()->IgnoreParenImpCasts();
            if (!lhs->getType()->isIntegerType())
            {
                return;
            }

            const uint64_t width = essential_width_of(op->getLHS(), context);
            if (width == 0U)
            {
                return; // the model has no width for it, so nothing is proved
            }

            // The type the shift is carried out in: the promoted left operand, which for
            // a compound assignment is its computation type.
            clang::QualType performed = op->getType();
            if (const auto* compound = llvm::dyn_cast<clang::CompoundAssignOperator>(op))
            {
                performed = compound->getComputationLHSType();
            }

            const int64_t  shift    = amount.Val.getInt().getExtValue();
            const uint64_t promoted = type_width(performed, context);
            if ((shift >= 0) && (static_cast<uint64_t>(shift) < width))
            {
                return;
            }

            const bool undefined = (shift < 0) || (static_cast<uint64_t>(shift) >= promoted);

            reporter.report("R044", where,
                            undefined ? shift_range_message()
                                      : essential_shift_range_message());
        }

        std::string RuleVisitor::shift_range_message()
        {
            return "The shift amount is outside the range of the left operand's type "
                   "(0 to one less than its width in bits); a negative or too-large shift "
                   "is undefined — widen the left operand with a cast, or correct the "
                   "amount.";
        }

        std::string RuleVisitor::essential_shift_range_message()
        {
            return "The shift amount is not less than the width of the left operand's "
                   "essential type. The shift itself is carried out in the wider type "
                   "promotion gives the operand, so the bits it moves past that width are "
                   "kept only because of how wide this implementation makes int — state "
                   "the wider type with a cast or a suffix, or correct the amount.";
        }

        // R045 · MISRA C:2025 Rule 12.3 — the comma operator sequences two expressions,
        // discarding the first. Only the operator itself is a BinaryOperator with the
        // comma opcode; the commas that separate function arguments or declarators are
        // not, so they are never seen here. The commas commonly written in the clauses
        // of a for statement are comma operators and are flagged.
        //
        // A comma a MACRO supplies is still a comma somebody wrote, and the rule has no
        // exception for it. Until 2026-10-16 every comma reached through a macro was
        // passed over, to spare the one inside the standard assert -- which also passed
        // over a project macro's own body and a comma written by hand inside a macro's
        // argument, `ID( ( a, b) )`. Only a comma SPELLED in a system header is now
        // excused, and the rest are reported where they are spelled, once: a project
        // macro expanded forty times is one comma to change, in its definition.
        void RuleVisitor::check_comma_operator(clang::BinaryOperator* op)
        {
            if (op->getOpcode() != clang::BO_Comma)
            {
                return;
            }

            const clang::SourceLocation where = op->getOperatorLoc();
            if (where.isMacroID() && context.getSourceManager().isInSystemMacro(where))
            {
                return; // the library's own comma, inside assert and its like
            }

            if (is_recovery_trap(
                    llvm::dyn_cast<clang::CallExpr>(op->getLHS()->IgnoreImpCasts())))
            {
                return; // the compiler's, written in place of an argument (is_recovery_trap)
            }

            // C++ 8.19.1 — a comma used as the operator of a fold expression is outside
            // the rule, which its amplification says outright. An instantiation spells
            // the expanded fold as ordinary comma operators whose operator location is
            // the fold's ellipsis, and that token is how one is told apart.
            if (is_cpp && (literal_spelling(where) == "..."))
            {
                return;
            }

            report_once(twin("R045", "R378"), where, comma_operator_message());
        }

        std::string RuleVisitor::comma_operator_message()
        {
            return "This is a use of the comma operator, which evaluates and discards "
                   "its left expression; it is easily confused with a separating comma "
                   "and is clearer written as separate statements.";
        }

        // R046 · MISRA C:2025 Rule 12.6 — the '.' / '->' operators must not reach into a
        // member of an atomic structure or union. Such an object has to be read and
        // written as a whole (through the atomic functions or plain assignment); a
        // direct member access bypasses the atomic protection and reintroduces the
        // data race. The base object's type (the pointee, for '->') is the atomic one.
        bool RuleVisitor::VisitMemberExpr(clang::MemberExpr* expr)
        {
            // Dir 4.8: R208 — reaching a member is the definition being used.
            note_record_completeness(expr->getBase()->getType());

            check_atomic_member(expr);

            // Chapter 22: R178 (22.5) — 'pf->member' reaches through a stream pointer,
            // which is the standard's own second non-compliant form.
            if (expr->isArrow())
            {
                check_file_dereference(expr, expr->getBase()->IgnoreParenImpCasts()->getType());
            }

            return true;
        }

        // R114 · MISRA C:2025 Rule 12.1 — the conditional operator is chapter 12's other
        // node; its three operands are all in scope of the precedence clause.
        bool RuleVisitor::VisitConditionalOperator(clang::ConditionalOperator* op)
        {
            // R029 (14.3) / R301 (C++ 0.0.2) — the first operand of ?: is a controlling
            // expression in BOTH languages.
            check_conditional_invariant(op->getCond(), op->getQuestionLoc());

            // Chapter 10: R096 (10.1) — the first operand decides which of the other two
            // is evaluated, so it is interpreted as a truth value exactly as an operand
            // of !, && or || is, and the rule's table requires it to be one. MISRA gives
            // both `ena ? A: B` and `u8a ? A: B` as non-compliant; this node was not
            // asked at all until 2026-09-17, so neither was reported.
            check_boolean_operand(op->getCond(), op->getQuestionLoc());

            // And a pointer used the same way is Rule 11.11's, not this rule's — the
            // model excludes pointers, so 10.1 has nothing to say about `p ? a: b`.
            check_implicit_null_test(op->getCond());

            // R099 (10.4) — the second and third operands are in the rule's scope too.
            check_conditional_categories(op);

            // R351 (C++ 7.0.5) — and so are they for the usual arithmetic conversions,
            // where their types differ.
            check_conditional_conversions(op);

            check_conditional_precedence(op);
            check_cpp_parenthesisation(op);
            return true;
        }

        void RuleVisitor::check_atomic_member(clang::MemberExpr* expr)
        {
            clang::QualType base_type = expr->getBase()->IgnoreParenImpCasts()->getType();
            if (expr->isArrow())
            {
                base_type = base_type->getPointeeType();
            }

            if (!base_type.isNull() && base_type->isAtomicType())
            {
                reporter.report("R046", expr->getBeginLoc(), atomic_member_message());
            }
        }

        std::string RuleVisitor::atomic_member_message()
        {
            return "This accesses a member of an atomic object directly with '.' or "
                   "'->'; read or write the whole object through the atomic functions "
                   "(or plain assignment) instead, so the atomic protection is kept.";
        }

        // The precedence a construct has for the purposes of Rule 12.1. These are the
        // standard's own numbers, chosen there to let the rule be stated concisely; they
        // are not the precedence levels other descriptions of C use, and the rule is
        // written in terms of them, so they are reproduced exactly.
        //
        // "The precedence of an expression is the precedence of the element at the root
        // of its parse tree" — so a parenthesised expression is a primary (16), which is
        // what makes parentheses the fix the rule asks for.
        uint32_t RuleVisitor::misra_precedence(const clang::Expr* expr)
        {
            if (llvm::isa<clang::ParenExpr>(expr) || llvm::isa<clang::DeclRefExpr>(expr) ||
                llvm::isa<clang::IntegerLiteral>(expr) ||
                llvm::isa<clang::FloatingLiteral>(expr) ||
                llvm::isa<clang::CharacterLiteral>(expr) ||
                llvm::isa<clang::StringLiteral>(expr) ||
                llvm::isa<clang::GenericSelectionExpr>(expr))
            {
                return 16U; // primary
            }

            if (llvm::isa<clang::ArraySubscriptExpr>(expr) ||
                llvm::isa<clang::CallExpr>(expr) || llvm::isa<clang::MemberExpr>(expr) ||
                llvm::isa<clang::CompoundLiteralExpr>(expr))
            {
                return 15U; // postfix
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expr))
            {
                return unary->isPostfix() ? 15U : 14U;
            }

            if (llvm::isa<clang::UnaryExprOrTypeTraitExpr>(expr))
            {
                return 14U; // sizeof, _Alignof
            }

            if (llvm::isa<clang::ExplicitCastExpr>(expr))
            {
                return 13U;
            }

            if (llvm::isa<clang::ConditionalOperator>(expr))
            {
                return 2U;
            }

            const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expr);
            if (binary == nullptr)
            {
                return 16U; // anything else is treated as a primary
            }

            switch (binary->getOpcode())
            {
            case clang::BO_Mul:
            case clang::BO_Div:
            case clang::BO_Rem:
                return 12U;
            case clang::BO_Add:
            case clang::BO_Sub:
                return 11U;
            case clang::BO_Shl:
            case clang::BO_Shr:
                return 10U;
            case clang::BO_LT:
            case clang::BO_GT:
            case clang::BO_LE:
            case clang::BO_GE:
                return 9U;
            case clang::BO_EQ:
            case clang::BO_NE:
                return 8U;
            case clang::BO_And:
                return 7U;
            case clang::BO_Xor:
                return 6U;
            case clang::BO_Or:
                return 5U;
            case clang::BO_LAnd:
                return 4U;
            case clang::BO_LOr:
                return 3U;
            case clang::BO_Comma:
                return 0U;
            default:
                return 1U; // assignment, simple or compound
            }
        }

        // R114 · MISRA C:2025 Rule 12.1 — where an expression combines operators of
        // different precedence, parentheses should state the intended grouping. C has a
        // large set of operators whose relative precedence is frequently not what a
        // reader assumes, the bitwise operators binding more loosely than the
        // comparisons being the classic trap.
        //
        // The rule does not ask for parentheses everywhere; it states a compromise. An
        // expression whose own precedence is 2 to 12 needs them around an operand whose
        // precedence is below 13 *and* above its own. That leaves 'a + b + c' alone (the
        // operand ties, so it is not greater), leaves a primary or a postfix operand
        // alone (13 or above), and asks for them in 'a << b + c', where the addition
        // binds tighter than a reader may expect.
        void RuleVisitor::check_operator_precedence(clang::BinaryOperator* op)
        {
            const uint32_t own = misra_precedence(op);
            if ((own < 2U) || (own > 12U))
            {
                return;
            }

            check_precedence_operand(op->getLHS(), own);
            check_precedence_operand(op->getRHS(), own);
        }

        // The conditional operator has precedence 2, so all three of its operands are in
        // scope of the same clause.
        void RuleVisitor::check_conditional_precedence(clang::ConditionalOperator* op)
        {
            const uint32_t own = misra_precedence(op);

            check_precedence_operand(op->getCond(), own);
            check_precedence_operand(op->getTrueExpr(), own);
            check_precedence_operand(op->getFalseExpr(), own);
        }

        void RuleVisitor::check_precedence_operand(const clang::Expr* operand, uint32_t own)
        {
            const clang::Expr* inner = operand->IgnoreImpCasts();
            const uint32_t     level = misra_precedence(inner);

            if ((level < 13U) && (level > own))
            {
                report_once("R114", inner->getExprLoc(), precedence_message());
            }
        }

        // R114's other clause: the operand of sizeof should be enclosed in parentheses.
        // 'sizeof x + y' reads as though the addition were measured, when in fact only x
        // is — so the standard asks for whichever of the two groupings was meant to be
        // written out.
        void RuleVisitor::check_sizeof_parentheses(clang::UnaryExprOrTypeTraitExpr* expr)
        {
            if ((expr->getKind() != clang::UETT_SizeOf) || expr->isArgumentType())
            {
                return;
            }

            if (!llvm::isa<clang::ParenExpr>(expr->getArgumentExpr()->IgnoreImpCasts()))
            {
                report_once("R114", expr->getBeginLoc(), sizeof_parentheses_message());
            }
        }

        // Is this expression sitting in the branch of a conditional operator that the
        // condition does not select, and so never evaluated?
        //
        // MISRA gives '( 0u == 0u) ? 0u: ( 0u - 1u )' as compliant for Rule 12.4: the
        // subtraction wraps, and it is never performed, so there is no wrap-around in
        // the program. The visitor reaches the subtraction on its own and cannot see
        // that from the node itself, so the enclosing conditional has to be found.
        //
        // Only the conditional operator is handled, which is the shape the standard's
        // own example uses. The short-circuit operators leave their right operand
        // unevaluated in the same way, and MISRA C Rule 2.1 already reports that as
        // unreachable code.
        bool RuleVisitor::in_unevaluated_branch(const clang::Expr* expression)
        {
            if (expression == nullptr)
            {
                return false;
            }

            // A bound, because a parent chain is walked once per candidate finding and
            // an expression nested beyond this is not the shape being looked for.
            constexpr uint32_t kMaxDepth = 16U;

            const clang::Stmt* child   = expression;
            auto               parents = context.getParents(*expression);
            uint32_t           depth   = 0U;

            while (!parents.empty() && (depth < kMaxDepth))
            {
                const clang::DynTypedNode node = parents[0];

                if (const auto* conditional = node.get<clang::ConditionalOperator>())
                {
                    bool taken = false;

                    if (const_bool(conditional->getCond(), taken, context))
                    {
                        const clang::Stmt* dead =
                            taken ? conditional->getFalseExpr() : conditional->getTrueExpr();

                        if (child == dead)
                        {
                            return true;
                        }
                    }
                }

                child   = node.get<clang::Stmt>();
                parents = context.getParents(node);
                ++depth;
            }

            return false;
        }

        // R115 · MISRA C:2025 Rule 12.4 — a constant expression must not wrap around when
        // evaluated in an unsigned type. Unsigned arithmetic never overflows; it reduces
        // silently modulo the type's range, which may well be deliberate at run time but
        // almost never is for a value the compiler works out, where it usually means an
        // arithmetic mistake or a constant that no longer fits the type it was written
        // for.
        //
        // Decided by doing the arithmetic twice: once as the language does it, and once
        // exactly, at a width no C integer type can overflow. If the exact result will
        // not fit in the result type, the language's answer differs from the written
        // one, and that is the wrap-around.
        void RuleVisitor::check_constant_wraparound(clang::BinaryOperator* op)
        {
            const clang::QualType type = op->getType();
            if (type.isNull() || !type->isUnsignedIntegerType())
            {
                return;
            }

            const clang::BinaryOperatorKind kind = op->getOpcode();
            if ((kind != clang::BO_Add) && (kind != clang::BO_Sub) && (kind != clang::BO_Mul) &&
                (kind != clang::BO_Shl))
            {
                return;
            }

            // "Constant expression" is the LANGUAGE's notion, not "whatever the
            // compiler can fold". In C a const-qualified object is read-only storage and
            // not a constant expression, so 'const uint32_t c = 0xffffffffu; c + 1u'
            // wraps at run time and is outside this rule -- MISRA gives it as compliant
            // and it was reported until 2026-09-16. is_const_int asks
            // Expr::isIntegerConstantExpr, which answers per language mode, so the C++
            // twin still sees the const object as the constant it is there.
            if (!is_const_int(op, context))
            {
                return;
            }

            // Written but never performed: the branch of a conditional the condition
            // does not select.
            if (in_unevaluated_branch(op))
            {
                return;
            }

            clang::Expr::EvalResult left;
            clang::Expr::EvalResult right;
            if (!const_int(op->getLHS(), left, context) ||
                !const_int(op->getRHS(), right, context))
            {
                return; // no value to compute the exact arithmetic from
            }

            constexpr uint32_t wide        = 256U;
            const llvm::APSInt left_value  = left.Val.getInt();
            const llvm::APSInt right_value = right.Val.getInt();

            const llvm::APInt a =
                left_value.isSigned() ? left_value.sext(wide) : left_value.zext(wide);
            const llvm::APInt b =
                right_value.isSigned() ? right_value.sext(wide) : right_value.zext(wide);
            llvm::APInt exact(wide, 0U);

            switch (kind)
            {
            case clang::BO_Add:
                exact = a + b;
                break;
            case clang::BO_Sub:
                exact = a - b;
                break;
            case clang::BO_Mul:
                exact = a * b;
                break;
            default:
            {
                const uint64_t amount = b.getLimitedValue(wide);
                if (amount >= wide)
                {
                    return; // the shift itself is undefined; Rule 12.2's concern
                }
                exact = a.shl(static_cast<uint32_t>(amount));
                break;
            }
            }

            const uint64_t width = type_width(type, context);
            if (exact.isNegative() || (exact.getActiveBits() > width))
            {
                report_at_use(twin("R115", "R379"), op->getOperatorLoc(),
                              constant_wraparound_message(), { op });
            }
        }

        std::string RuleVisitor::precedence_message()
        {
            return "This operand binds more tightly than the operator around it, and C's "
                   "relative precedence is not always what a reader assumes; put "
                   "parentheses round it so the intended grouping is stated rather than "
                   "inferred.";
        }

        std::string RuleVisitor::sizeof_parentheses_message()
        {
            return "The operand of sizeof is not parenthesised, so how far it reaches has "
                   "to be inferred from precedence; write 'sizeof (x)' or 'sizeof (x + y)' "
                   "to say which was meant.";
        }

        std::string RuleVisitor::constant_wraparound_message()
        {
            return "This constant expression wraps around in an unsigned type: the value "
                   "the compiler computes is reduced modulo the type's range, so it is not "
                   "the value written. Almost always an arithmetic mistake, or a constant "
                   "that no longer fits its type.";
        }

        // The ranking a construct has for the purposes of MISRA C++:2023 Rule 8.0.1.
        //
        // **Not the same table as Rule 12.1's**, which is why this is a separate
        // function rather than a reuse. The C++ scale runs 0 to 14 and collapses every
        // primary, postfix, unary and cast expression into a single "Other" rank of 14,
        // where the C scale separates them across 13 to 16; and C++ ranks `throw`, which
        // C has no operator for. The standard says outright that its numbers were chosen
        // to let the rule be stated concisely and are not the precedence levels the
        // language reference uses, so they are reproduced exactly rather than derived.
        //
        // Two notes from the table itself: an alternative token spelling ranks as its
        // primary form, which needs no code because Clang has already resolved it; and
        // the additive row is the *binary* operators only — unary plus and minus rank 14
        // along with everything else unlisted.
        uint32_t RuleVisitor::cpp_operator_ranking(const clang::Expr* expr)
        {
            if (llvm::isa<clang::ConditionalOperator>(expr))
            {
                return 3U;
            }

            if (llvm::isa<clang::CXXThrowExpr>(expr))
            {
                return 1U;
            }

            const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expr);
            if (binary == nullptr)
            {
                return CPP_RANKING_OTHER;
            }

            switch (binary->getOpcode())
            {
            case clang::BO_Mul:
            case clang::BO_Div:
            case clang::BO_Rem:
                return 13U;
            case clang::BO_Add:
            case clang::BO_Sub:
                return 12U;
            case clang::BO_Shl:
            case clang::BO_Shr:
                return 11U;
            case clang::BO_LT:
            case clang::BO_GT:
            case clang::BO_LE:
            case clang::BO_GE:
                return 10U;
            case clang::BO_EQ:
            case clang::BO_NE:
                return 9U;
            case clang::BO_And:
                return 8U;
            case clang::BO_Xor:
                return 7U;
            case clang::BO_Or:
                return 6U;
            case clang::BO_LAnd:
                return 5U;
            case clang::BO_LOr:
                return 4U;
            case clang::BO_Comma:
                return 0U;
            default:
                return 2U; // assignment, simple or compound
            }
        }

        // R356 · MISRA C++:2023 Rule 8.0.1 — parentheses should make an expression's
        // meaning appropriately explicit.
        //
        // C++ has a great many operators and their relative precedences are not
        // intuitive; the classic trap is that the bitwise operators bind more loosely
        // than the comparisons, so 'flags & MASK == 0' tests the wrong thing entirely.
        //
        // The rule is a compromise rather than a demand for parentheses everywhere, and
        // the amplification states it exactly: an expression is appropriately explicit
        // when its own ranking is 0, 1, 2 or 14 — the ends of the scale, where nothing
        // can bind more loosely — or when **each operand** is parenthesized, ranks 14, or
        // ranks no higher than the expression itself.
        //
        // That last clause is what leaves 'a + b - c + d' alone: every operand ties with
        // the expression rather than exceeding it. And a parenthesized operand needs no
        // separate test, because a parenthesized expression is not an operator and so
        // ranks 14 by the table's own first row — which is precisely what makes
        // parentheses the fix the rule asks for.
        void RuleVisitor::check_cpp_parenthesisation(const clang::Expr* expr)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const uint32_t own = cpp_operator_ranking(expr);
            if ((own < 3U) || (own >= CPP_RANKING_OTHER))
            {
                return; // ranking 0, 1, 2 or 14: appropriately explicit as it stands
            }

            if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(expr))
            {
                check_cpp_ranked_operand(conditional->getCond(), own);
                check_cpp_ranked_operand(conditional->getTrueExpr(), own);
                check_cpp_ranked_operand(conditional->getFalseExpr(), own);
                return;
            }

            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expr))
            {
                check_cpp_ranked_operand(binary->getLHS(), own);
                check_cpp_ranked_operand(binary->getRHS(), own);
            }
        }

        void RuleVisitor::check_cpp_ranked_operand(const clang::Expr* operand, uint32_t own)
        {
            const clang::Expr* inner = operand->IgnoreImpCasts();
            const uint32_t     rank  = cpp_operator_ranking(inner);

            if ((rank > own) && (rank < CPP_RANKING_OTHER))
            {
                report_once("R356", inner->getExprLoc(),
                            "This operand binds more tightly than the operator around it, "
                            "and nothing here says so. C++ has a great many operators "
                            "whose relative precedence is not what a reader assumes — "
                            "parenthesise the operand so the grouping is stated rather "
                            "than remembered.");
            }
        }

        // The rule's additional clause, and the example it gives is the whole argument:
        // 'sizeof x + y' reads as though the sum were being measured when only x is, so
        // the standard asks for whichever of the two groupings was meant.
        void RuleVisitor::check_cpp_sizeof_parentheses(clang::UnaryExprOrTypeTraitExpr* expr)
        {
            if (!analysing_cpp() || (expr->getKind() != clang::UETT_SizeOf) ||
                expr->isArgumentType())
            {
                return;
            }

            if (!llvm::isa<clang::ParenExpr>(expr->getArgumentExpr()->IgnoreImpCasts()))
            {
                report_once("R356", expr->getBeginLoc(),
                            "The operand of sizeof is not parenthesised, so what is being "
                            "measured is decided by precedence rather than stated: "
                            "'sizeof x + y' measures x and then adds y, which is not what "
                            "it looks like.");
            }
        }
    } // namespace detail
} // namespace envy_ast
