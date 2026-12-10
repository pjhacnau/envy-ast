/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_types.cpp
* Description: MISRA C++:2023 chapter 7 — the rules that constrain which
*              conversions between type categories a program may perform.
*
* Comment: The categories are in cpp_type.hpp, which explains why the C
*          essential-type model could not be reused.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      A cast of an
*                                    enumeration to itself
*                                    is not reported
* 10.12.2026    Iaroslav Zaikin      A bit-field width is
*                                    read only once it is
*                                    constant
********************************************************************************
*/

#include <cstdint>

#include <string>

#include <clang/AST/ASTContext.h>
#include <clang/Basic/SourceManager.h>
#include <clang/AST/Expr.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ExprConcepts.h>
#include <clang/AST/OperationKinds.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/Type.h>
#include <clang/AST/TypeLoc.h>
#include <llvm/Support/Casting.h>

#include <optional>

#include <llvm/ADT/APSInt.h>

#include "const_eval.hpp"
#include "cpp_type.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            std::string from_bool_message(const std::string& target)
            {
                return "this converts a bool to " + target +
                       ". A Boolean does take part in integral promotion, so the code "
                       "compiles, but almost every occurrence is a mistake — a bitwise "
                       "operator written where a logical one was meant is the classic "
                       "one, and this is where it shows. Where the numeric values are "
                       "genuinely wanted, say which they are: 'b ? 1 : 0' states it, and "
                       "a cast leaves the reader to look the answer up.";
            }

            std::string character_conversion_message(bool from_character)
            {
                return from_character
                           ? "this uses the numeric value behind a character. What that "
                             "value means depends on the encoding, which is outside both "
                             "the program and the language — so the arithmetic is only "
                             "correct for whichever encoding the author had in mind. "
                             "<cctype> classifies and converts case safely, and "
                             "std::char_traits gives the numeric form where a hash or "
                             "similar really needs it."
                           : "this turns a number into a character. Which character it "
                             "becomes depends on the encoding in use, which the language "
                             "does not fix — so the result is only what was intended on "
                             "the machine the author had in mind. "
                             "std::char_traits::to_char_type states the conversion where "
                             "it is genuinely wanted.";
            }
            std::string to_bool_message(const std::string& source, bool contextual)
            {
                return std::string("this converts ") + source + " to bool" +
                       (contextual ? " as a condition" : "") +
                       ". The conversion reads every non-zero value as true, which is "
                       "the wrong reading for an interface that returns a count or a "
                       "status code rather than a truth value — and it is what turns an "
                       "assignment accidentally written as a condition into a test that "
                       "always passes. Write the comparison out: the expression should "
                       "already have type bool before it gets here.";
            }

            std::string signed_bit_operand_message(const char*        role,
                                                   const std::string& spelling)
            {
                return std::string("the ") + role + " of this operator has type '" + spelling +
                       "', which is signed. A bit operation is only guaranteed to mean "
                       "what it looks like while it stays clear of the sign bit: a left "
                       "shift of a signed value can overflow even when the value is "
                       "positive, and right-shifting a negative one gives an "
                       "implementation-defined answer. Cast the operand to the unsigned "
                       "type of the width intended.";
            }

            std::string shift_count_message(const std::string& count, uint32_t width)
            {
                return "this shifts by " + count + ", and the left operand is only " +
                       std::to_string(width) +
                       " bits wide before promotion. A shift count at or beyond the "
                       "width of the promoted left operand is undefined behaviour, and a "
                       "negative one is too. The width to count against is the one "
                       "written, not the one promotion produces — which is the reason to "
                       "cast the left operand to the width intended.";
            }

            std::string unscoped_enum_message(const std::string& name, const char* where)
            {
                return "'" + name +
                       "' is an unscoped enumeration with no fixed underlying type, and "
                       "this uses its numeric value " +
                       where +
                       ". The implementation chooses the underlying type from the "
                       "enumerators, so both the width and the signedness of that value "
                       "are its decision and the arithmetic has no portable meaning. "
                       "Such a type is a set of named alternatives; treating it as one "
                       "keeps it out of trouble, and where a number really is wanted, a "
                       "fixed underlying type says which.";
            }

            std::string enum_switch_message(const std::string& name)
            {
                return "this switches on '" + name +
                       "', an unscoped enumeration with no fixed underlying type, and at "
                       "least one case constant is not one of its enumerators. Matching "
                       "against anything else asks what number the enumerator has, which "
                       "the implementation chooses.";
            }

            std::string enum_cast_target_message(const std::string& name)
            {
                return "this casts to '" + name +
                       "', an unscoped enumeration with no fixed underlying type. The "
                       "range of such a type is the implementation's decision, so a value "
                       "outside it is undefined rather than merely surprising. Give the "
                       "enumeration a fixed underlying type and the range becomes "
                       "something the program can rely on.";
            }

        } // namespace

        // Whether the construct being judged was written inside a macro that came from
        // a system header.
        //
        // Every chapter 7 rule needs this and no C rule ever did, because the C rules
        // reason about what an expression *means* while these reason about the
        // conversions the language performed — and a library macro performs plenty on
        // the user's behalf. The UCRT spells assert as
        //
        //     (void)( ( !!(expr)) || ( _wassert( ... ), 0))
        //
        // whose second operand is an int contextually converted to bool: a textbook
        // Rule 7.0.2 finding, reported at the user's assert() because that is where the
        // macro was expanded, and impossible for them to do anything about.
        //
        // isInSystemMacro asks the right question — is the *spelling* in a system
        // header — where isInSystemHeader would answer about the expansion and say no.
        // Note the guard is deliberately narrow: a macro the project itself wrote is
        // the project's to fix, and stays reported.
        bool RuleVisitor::written_in_system_macro(const clang::Expr* expr) const
        {
            return (expr != nullptr) &&
                   context.getSourceManager().isInSystemMacro(expr->getExprLoc());
        }

        // Whether this conversion sits under an equality operator whose two operands,
        // as written, have the same category — the exception both 7.0.1 and 7.0.3 grant.
        //
        // The promotion an equality operator applies is benign in both cases: comparing
        // two Booleans, or two characters of one type, asks a question about the values
        // that the promotion cannot change the answer to. The test has to look at the
        // operands *as written*, because by the time the operator has them they have
        // both been promoted to int and the question is no longer askable.
        bool RuleVisitor::in_same_category_equality(const clang::Expr* conversion,
                                                    CppCategory        category) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*conversion);
            if (parents.empty())
            {
                return false;
            }

            const auto* op = parents[0].get<clang::BinaryOperator>();
            if ((op == nullptr) || !op->isEqualityOp())
            {
                return false;
            }

            const clang::Expr* left  = written_operand(op->getLHS());
            const clang::Expr* right = written_operand(op->getRHS());
            if ((left == nullptr) || (right == nullptr))
            {
                return false;
            }

            const clang::QualType left_type  = left->getType();
            const clang::QualType right_type = right->getType();

            if ((cpp_category_of(left_type) != category) ||
                (cpp_category_of(right_type) != category))
            {
                return false;
            }

            // For characters the standard says "the same character type", so char and
            // wchar_t compared against each other is still a conversion. For bool there
            // is only one type in the category, so this costs nothing there.
            //
            // Unqualified, because a qualifier is not a type category: 'const char'
            // compared with 'char' is two operands of the same character type, and
            // comparing the qualified spellings reported the fixture that says so.
            return left_type.getCanonicalType().getUnqualifiedType() ==
                   right_type.getCanonicalType().getUnqualifiedType();
        }

        // Whether an expression is an operand of something that does not evaluate it.
        //
        // Rule 7.0.3 excludes unevaluated operands outright: 'decltype( 's' + 't' )'
        // names a type and computes nothing, so no character's numeric value is used.
        // sizeof, noexcept, decltype, a requires-expression's requirements and the
        // operand of a typeid that is not a polymorphic glvalue are the reachable
        // spellings. A decltype operand IS reached -- the traversal walks the
        // expression of every DecltypeTypeLoc -- and its parent in the parent map is
        // the type, not a statement; until 2026-10-21 this walk read only statements,
        // so 'decltype( 's' + 't' )' was a Rule 7.0.3 finding.
        bool RuleVisitor::in_unevaluated_operand(const clang::Expr* expr) const
        {
            clang::DynTypedNodeList parents = context.getParents(*expr);

            while (!parents.empty())
            {
                const clang::DynTypedNode node = parents[0];

                const auto* trait = node.get<clang::UnaryExprOrTypeTraitExpr>();
                if ((trait != nullptr) && !trait->isArgumentType())
                {
                    return true;
                }

                if ((node.get<clang::CXXNoexceptExpr>() != nullptr) ||
                    (node.get<clang::RequiresExpr>() != nullptr))
                {
                    return true;
                }

                // The operand of typeid is evaluated where it is a glvalue of a
                // polymorphic class type, the one case its value decides the answer.
                const auto* type_id = node.get<clang::CXXTypeidExpr>();
                if ((type_id != nullptr) && !type_id->isPotentiallyEvaluated())
                {
                    return true;
                }

                const auto* type = node.get<clang::TypeLoc>();
                if ((type != nullptr) && !type->getAs<clang::DecltypeTypeLoc>().isNull())
                {
                    return true;
                }

                if (node.get<clang::Decl>() != nullptr)
                {
                    return false; // reached the declaration this expression belongs to
                }

                parents = context.getParents(node);
            }

            return false;
        }

        // Whether a node is in a template's pattern rather than in code with types.
        //
        // The traversal reads the pattern of every template the unit instantiates as
        // well as each instantiation, and on a standard from C++20 the pattern of one
        // nothing instantiates. A type rule cannot answer there: an operand whose type
        // is fixed may still have a value that depends on a parameter -- 'x * N',
        // 'sizeof( T) * BLOCKSIZE' -- so the exceptions for a constant cannot be
        // decided, and a parameter's type prints as written in the pattern and
        // canonically in the instantiation, which would make one place two findings.
        // Rules 7.0.5 and 7.0.6 are asked of the instantiations, each at the pattern's
        // place, and of nothing in a pattern. The walk stops at the first declaration
        // or lambda, and asks it, which covers a function template's body, a member of
        // a class template, a default argument, a default member initializer and a
        // variable template's initializer alike.
        bool RuleVisitor::in_template_pattern(const clang::Stmt* node) const
        {
            if (node == nullptr)
            {
                return false;
            }

            clang::DynTypedNodeList parents = context.getParents(*node);

            while (!parents.empty())
            {
                if (const auto* lambda = parents[0].get<clang::LambdaExpr>())
                {
                    const clang::CXXMethodDecl* call = lambda->getCallOperator();

                    return (call != nullptr) && call->isDependentContext();
                }

                if (const auto* declaration = parents[0].get<clang::Decl>())
                {
                    return declaration->isTemplated();
                }

                parents = context.getParents(parents[0]);
            }

            return false;
        }

        // Whether this conversion is the one that writes a Boolean into a one-bit
        // bit-field. Both 7.0.1 and 7.0.2 except it, in the same words.
        //
        // The conversion node is the *source* of the assignment or initialization, so
        // the bit-field is on the other side of it and has to be found through the
        // parent: the left operand of an assignment, or the field an initializer list
        // is filling.
        bool RuleVisitor::assigns_to_single_bit_field(const clang::Expr* conversion) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*conversion);
            if (parents.empty())
            {
                return false;
            }

            const auto* op = parents[0].get<clang::BinaryOperator>();
            if ((op != nullptr) && op->isAssignmentOp())
            {
                return is_single_bit_field(op->getLHS());
            }

            const auto* field = parents[0].get<clang::FieldDecl>();

            return (field != nullptr) && (field->isBitField()) &&
                   field->hasConstantIntegerBitWidth() && (field->getBitWidthValue() == 1U);
        }

        // R347 · MISRA C++:2023 Rule 7.0.1 — there shall be no conversion from bool.
        //
        // Every such conversion leaves a cast node, so one test at one place covers the
        // lot: an operand promoted for a bitwise or relational operator, an argument
        // passed to an integer parameter, a switch condition, an explicit cast.
        //
        // Three things are not conversions from bool and must not be reported. Reading
        // a bool lvalue produces a bool; discarding a value with a cast to void is not a
        // conversion of it to anything; and constructing a class from a Boolean calls a
        // constructor, which the standard's second exception allows outright.
        void RuleVisitor::check_conversion_from_bool(const clang::CastExpr* cast)
        {
            const clang::Expr* source = cast->getSubExpr();
            if (source == nullptr)
            {
                return;
            }

            const clang::QualType from = source->getType();
            const clang::QualType to   = cast->getType();

            if (!is_cpp_bool(from) || is_cpp_bool(to) || to.isNull())
            {
                return;
            }

            if (written_in_system_macro(source))
            {
                return;
            }

            if ((cast->getCastKind() == clang::CK_ToVoid) || to->isRecordType())
            {
                return;
            }

            // Clang accepts C11's '_Atomic' in C++, and a bool stored into an '_Atomic(
            // bool )' passes through a conversion to the atomic form of the same type,
            // which changes nothing about the value: still a bool. A Boolean stored into
            // an atomic of another type is converted to that type first, and that
            // conversion is the one reported.
            if (cast->getCastKind() == clang::CK_NonAtomicToAtomic)
            {
                return;
            }

            if (in_same_category_equality(cast, CppCategory::Bool) ||
                assigns_to_single_bit_field(cast))
            {
                return;
            }

            reporter.report("R347", source->getExprLoc(), from_bool_message(to.getAsString()));
        }

        // Where a conversion to bool sits, which is the whole of Rule 7.0.2's
        // difficulty: the same conversion is excepted in one place and reported in
        // another. 'if ( p )' is how a pointer is tested and the standard says so;
        // 'bool b = p;' is the mistake it is about.
        //
        // A class type never arrives here. Where it has an explicit operator bool the
        // conversion is a member call, not a cast, so exception 1 and the class half of
        // exception 2 cost no code; and where it has none, the program does not compile.
        RuleVisitor::BoolContext
        RuleVisitor::bool_conversion_context(const clang::Expr* conversion) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*conversion);
            if (parents.empty())
            {
                return BoolContext::Assignment;
            }

            const clang::DynTypedNode parent = parents[0];

            if (const auto* loop = parent.get<clang::WhileStmt>())
            {
                if (loop->getCond() == conversion)
                {
                    // Exception 4. The alternative to 'while ( T x = f() )' is a
                    // declaration outside the loop, which widens the object's scope for
                    // no gain — and the if-statement does not need the exception,
                    // because C++17 gave it an init-statement of its own.
                    return (loop->getConditionVariable() != nullptr)
                               ? BoolContext::WhileDeclaration
                               : BoolContext::Contextual;
                }
            }

            if (const auto* branch = parent.get<clang::IfStmt>())
            {
                return (branch->getCond() == conversion) ? BoolContext::Contextual
                                                         : BoolContext::Assignment;
            }

            if (const auto* loop = parent.get<clang::DoStmt>())
            {
                return (loop->getCond() == conversion) ? BoolContext::Contextual
                                                       : BoolContext::Assignment;
            }

            if (const auto* loop = parent.get<clang::ForStmt>())
            {
                return (loop->getCond() == conversion) ? BoolContext::Contextual
                                                       : BoolContext::Assignment;
            }

            if (const auto* op = parent.get<clang::BinaryOperator>())
            {
                return op->isLogicalOp() ? BoolContext::Contextual : BoolContext::Assignment;
            }

            if (const auto* op = parent.get<clang::UnaryOperator>())
            {
                return (op->getOpcode() == clang::UO_LNot) ? BoolContext::Contextual
                                                           : BoolContext::Assignment;
            }

            if (const auto* choice = parent.get<clang::ConditionalOperator>())
            {
                return (choice->getCond() == conversion) ? BoolContext::Contextual
                                                         : BoolContext::Assignment;
            }

            return BoolContext::Assignment;
        }

        // R348 · MISRA C++:2023 Rule 7.0.2 — there shall be no conversion to bool.
        //
        // The conversion reads any non-zero value as true, which is not what an
        // interface returning a count or a POSIX-style status code means by its result —
        // and it is what makes an assignment accidentally written as a condition into a
        // test that always passes.
        //
        // Three exceptions, and each is a different shape. A pointer in a *contextual*
        // conversion is idiomatic and permitted, though the same pointer assigned to a
        // bool is not. A one-bit bit-field converts either way. And a while-loop whose
        // condition is a declaration is excepted because the compliant alternative
        // widens the object's scope — an if-statement gets no such exception, since
        // C++17 gave it an init-statement instead.
        void RuleVisitor::check_conversion_to_bool(const clang::CastExpr* cast)
        {
            const clang::Expr* source = cast->getSubExpr();
            if ((source == nullptr) || !is_cpp_bool(cast->getType()))
            {
                return;
            }

            const clang::QualType from = source->getType();
            if (from.isNull() || is_cpp_bool(from))
            {
                return; // reading a bool lvalue, or qualifying one
            }

            // Reading an '_Atomic( bool )' -- C11's qualifier, which Clang accepts in C++
            // -- converts the atomic to the bool it holds, as reading a bool lvalue does.
            // An atomic of another type is read as that type, and its conversion to bool
            // follows as a node of its own.
            if (cast->getCastKind() == clang::CK_AtomicToNonAtomic)
            {
                return;
            }

            // A dependent operand has no type yet, so whether anything is converted at
            // all is not known here — 'std::is_integral<T>::value' is already a bool and
            // reads as a conversion from '<dependent type>'. The instantiation is where
            // the question has an answer, and it is asked there.
            if (from->isDependentType())
            {
                return;
            }

            if (written_in_system_macro(source))
            {
                return;
            }

            if (is_single_bit_field(source))
            {
                return;
            }

            const BoolContext where = bool_conversion_context(cast);
            if (where == BoolContext::WhileDeclaration)
            {
                return;
            }

            if ((where == BoolContext::Contextual) &&
                (from->isPointerType() || from->isMemberPointerType()))
            {
                return;
            }

            reporter.report(
                "R348", source->getExprLoc(),
                to_bool_message(from.getAsString(), where == BoolContext::Contextual));
        }

        // The width of an operand's type *before* integral promotion, which is the width
        // Rule 7.0.4 measures a shift count against. Zero when there is no answer.
        namespace
        {
            uint32_t written_width_of(const clang::Expr* operand, clang::ASTContext& context)
            {
                const clang::Expr* written = written_operand(operand);
                if (written == nullptr)
                {
                    return 0U;
                }

                const clang::QualType type = written->getType();
                if (type.isNull() || !type->isIntegerType() || type->isDependentType())
                {
                    return 0U;
                }

                return static_cast<uint32_t>(type_width(type, context));
            }
        } // namespace

        void RuleVisitor::report_signed_bit_operand(const clang::Expr* operand,
                                                    const char*        role)
        {
            const clang::Expr* written = written_operand(operand);
            if (written == nullptr)
            {
                return;
            }

            const clang::QualType type = written->getType();
            if (type.isNull() || type->isDependentType() || written_in_system_macro(written))
            {
                return;
            }

            // Only the *signed integer* category. A Boolean operand is Rule 7.0.1's
            // finding and its rationale says so outright; an unscoped enumeration is
            // Rule 10.2.3's; a character is Rule 7.0.3's, because the promotion to int
            // is the conversion that rule is about. Reporting all four here would say
            // the same thing three times about one operand.
            if (cpp_category_of(type) != CppCategory::Signed)
            {
                return;
            }

            reporter.report("R350", written->getExprLoc(),
                            signed_bit_operand_message(role, type.getAsString()));
        }

        // The exception for the left operand of a shift: a non-negative constant of a
        // signed type is permitted when the shift is also constant and no set bit
        // reaches the sign bit.
        //
        // '1 << 30' is compliant on a 32-bit int and '2 << 30' is not, which is the
        // whole of the test: the highest set bit of the value, plus the shift count,
        // must stay below the sign bit.
        bool RuleVisitor::shift_left_operand_excepted(const clang::Expr* left,
                                                      const clang::Expr* right)
        {
            const clang::Expr* written_left  = written_operand(left);
            const clang::Expr* written_right = written_operand(right);

            const std::optional<llvm::APSInt> value = const_value(written_left, context);
            const std::optional<llvm::APSInt> count = const_value(written_right, context);

            if (!value.has_value() || !count.has_value())
            {
                return false;
            }

            if (value->isNegative() || count->isNegative())
            {
                return false;
            }

            const uint32_t width = written_width_of(left, context);
            if (width == 0U)
            {
                return false;
            }

            const uint64_t shift = count->getZExtValue();
            if (shift >= static_cast<uint64_t>(width))
            {
                return false; // the count itself is out of range
            }

            // getActiveBits() is one more than the index of the highest set bit, so a
            // value needing 'bits' bits ends at index bits - 1. Adding the shift must
            // leave it below the sign bit at index width - 1.
            const uint64_t bits = value->getActiveBits();

            return (bits + shift) <= (static_cast<uint64_t>(width) - 1U);
        }

        // R350 · MISRA C++:2023 Rule 7.0.4 — the operands of the bitwise and shift
        // operators shall be appropriate.
        //
        // Both operands of a binary bitwise operator, the left operand of a shift and
        // the operand of the complement must be unsigned; the compound assignment forms
        // carry the same requirement. The right operand of a shift must be either a
        // non-constant unsigned expression or a constant that names a bit the left
        // operand actually has.
        //
        // Every type is read *before* integral promotion, which is the point the
        // rationale makes: '( u8 + u16) << 2' is non-compliant because the addition has
        // already produced a signed int, and casting the left operand to the width
        // intended is what lets a reader check the code without reasoning about
        // promotion.
        void RuleVisitor::check_bitwise_operand_types(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();

            const bool bitwise = (kind == clang::BO_And) || (kind == clang::BO_Or) ||
                                 (kind == clang::BO_Xor) || (kind == clang::BO_AndAssign) ||
                                 (kind == clang::BO_OrAssign) || (kind == clang::BO_XorAssign);
            const bool shift   = (kind == clang::BO_Shl) || (kind == clang::BO_Shr) ||
                                 (kind == clang::BO_ShlAssign) || (kind == clang::BO_ShrAssign);

            if (!bitwise && !shift)
            {
                return;
            }

            // A template's pattern where an operand's type depends on a parameter: the
            // operand may be a class, so the operator may be an overload -- 'in >> value'
            // over a dependent stream is extraction in every instantiation the program
            // has, and Clang can only write it as a shift until it knows. Nor can a shift
            // be judged whose operand's VALUE depends on one: the exception for a
            // constant left operand and the range of a constant count both need the
            // value, so 'value << N' read as a count that is not a constant. Each
            // instantiation is analysed and answers at the pattern's place, which is
            // where the question has an answer.
            if (op->getLHS()->isTypeDependent() || op->getRHS()->isTypeDependent())
            {
                return;
            }

            if (shift && (op->getLHS()->isValueDependent() || op->getRHS()->isValueDependent()))
            {
                return;
            }

            if (bitwise)
            {
                report_signed_bit_operand(op->getLHS(), "left operand");
                report_signed_bit_operand(op->getRHS(), "right operand");
                return;
            }

            if (!shift_left_operand_excepted(op->getLHS(), op->getRHS()))
            {
                report_signed_bit_operand(op->getLHS(), "left operand");
            }

            const clang::Expr* right = written_operand(op->getRHS());
            if (right == nullptr)
            {
                return;
            }

            const std::optional<llvm::APSInt> count = const_value(right, context);
            if (!count.has_value())
            {
                // Not a constant, so it must be unsigned.
                report_signed_bit_operand(op->getRHS(), "shift count");
                return;
            }

            const uint32_t width = written_width_of(op->getLHS(), context);
            if (width == 0U)
            {
                return;
            }

            if (count->isNegative() || (count->getZExtValue() >= static_cast<uint64_t>(width)))
            {
                reporter.report("R350", right->getExprLoc(),
                                shift_count_message(llvm::toString(*count, 10, true), width));
            }
        }

        void RuleVisitor::check_complement_operand_type(clang::UnaryOperator* op)
        {
            if (op->getOpcode() == clang::UO_Not)
            {
                report_signed_bit_operand(op->getSubExpr(), "operand");
            }
        }

        namespace
        {
            // What Rule 7.0.5 found an operand's conversion to do.
            enum class OperandChange : uint8_t
            {
                ToSigned,   // an unsigned operand computed in a signed type
                ToUnsigned, // a signed operand computed in an unsigned type
                ToFloating  // an integral operand computed in a floating type
            };

            // How an operand's type is named: as written, with the standard's reading
            // beside it where that differs -- a bit-field read as its smallest type, or an
            // expression computed from operands the standard reads otherwise than the
            // language: a bit-field as its smallest type, an enumeration with a fixed
            // underlying type as that type.
            std::string described_operand_type(const clang::Expr* written,
                                               const NumericType& type, bool reads_otherwise)
            {
                std::string text = "'" + written->getType().getAsString() + "'";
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

            std::string promotion_message(const char* role, const std::string& written,
                                          const std::string& computed, bool promotion,
                                          OperandChange                      change,
                                          const std::optional<llvm::APSInt>& value)
            {
                std::string text = std::string("the ") + role + " of this operator has type " +
                                   written + ", and " +
                                   (promotion ? "integral promotion turns"
                                              : "the usual arithmetic conversions turn") +
                                   " it into '" + computed + "', ";

                switch (change)
                {
                case OperandChange::ToSigned:
                    text += "which is signed: an operation that would have wrapped in the "
                            "unsigned type can overflow instead, which is undefined "
                            "behaviour, and the reader has to work the promotion out to "
                            "know which.";
                    break;

                case OperandChange::ToUnsigned:
                    text += (value.has_value() && value->isNegative())
                                ? "which is unsigned, and this operand is the constant " +
                                      llvm::toString(*value, 10, true) +
                                      ", so it becomes a large positive number before the "
                                      "operator sees it."
                                : std::string("which is unsigned: a negative value becomes a "
                                              "large positive one before the operator sees "
                                              "it.");
                    break;

                case OperandChange::ToFloating:
                    text += "which is floating: the operation is not performed in the "
                            "integer type at all, and the value need not survive exactly.";
                    break;
                }

                text += " Convert the operand explicitly to the type the operation is meant "
                        "to be performed in, so that the conversion is one the reader can "
                        "see.";

                return text;
            }

            // The message of an instantiation's finding names no type, so that the
            // instantiations a unit makes, and another unit's of the same header, are one
            // finding per operand (R351-D8). A negative constant made unsigned is said so,
            // the template's arguments deciding only whether the operand is one: an
            // instantiation where it is a non-negative constant is excused, so the note
            // splits nothing an ordinary template makes.
            std::string instantiated_promotion_message(const char* role, bool negative)
            {
                return std::string("in an instantiation of this template, the ") + role +
                       " of this operator changes signedness or type category through "
                       "integral promotion or the usual arithmetic conversions; which, and "
                       "between which types, the template's arguments decide." +
                       (negative ? " In one of them it is a negative constant, so it becomes "
                                   "a large positive number before the operator sees it."
                                 : "") +
                       " Convert the operand explicitly to the type the operation is meant "
                       "to be performed in, so that every instantiation computes in a type "
                       "that is written down.";
            }

            // An expression's own type as the built-in type rules read a type: canonical,
            // unqualified, and an unscoped enumeration with a fixed underlying type read as
            // that type. A bit-field's reading is the caller's, from its declaration.
            clang::QualType language_rule_type(const clang::Expr* written)
            {
                return built_in_rule_type(written->getType().getNonReferenceType())
                    .getCanonicalType()
                    .getUnqualifiedType();
            }
        } // namespace

        // The type the built-in type rules give an expression as written, canonical: a
        // bit-field's smallest type, and for an arithmetic expression the type the
        // language's promotion and usual arithmetic conversions give it when applied to
        // the standard's types of its operands. That differs from the language's own type
        // in one case only, a bit-field the standard reads otherwise: 'addr + 1' with a
        // 24-bit unsigned field is unsigned int to the rule, and int to the language. The
        // walk follows the arithmetic, bitwise, shift, unary, conditional and comma
        // operators and stops at anything else, and every answer is kept, so each node is
        // worked out once however deep the expression.
        clang::QualType RuleVisitor::standard_type_of(const clang::Expr* written)
        {
            if ((written == nullptr) || written->isTypeDependent() ||
                written->getType().isNull())
            {
                return clang::QualType();
            }

            const auto known = standard_types.find(written);
            if (known != standard_types.end())
            {
                return known->second;
            }

            // The language's type as the built-in type rules read it: an unscoped
            // enumeration with a fixed underlying type is that type (§4.7.0.2's third
            // item), so that 'b ? d: u8', both arms an 8-bit unsigned type to the rule,
            // is one type and converts nothing.
            const clang::QualType language = language_rule_type(written);
            clang::QualType       result   = language;
            clang::QualType       worked;

            if (const clang::FieldDecl* field = written->getSourceBitField())
            {
                const NumericType numeric = numeric_type_of_field(field, context);
                if (numeric.kind != NumericKind::None)
                {
                    result = numeric.type;
                }
            }
            else if (!language->isArithmeticType())
            {
                worked = clang::QualType(); // a pointer or a class: the language's type
            }
            else if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(written))
            {
                switch (op->getOpcode())
                {
                case clang::BO_Mul:
                case clang::BO_Div:
                case clang::BO_Rem:
                case clang::BO_Add:
                case clang::BO_Sub:
                case clang::BO_And:
                case clang::BO_Xor:
                case clang::BO_Or:
                    worked = usual_arithmetic_type(
                        standard_promoted_type_of(written_operand(op->getLHS())),
                        standard_promoted_type_of(written_operand(op->getRHS())), context);
                    break;

                case clang::BO_Shl:
                case clang::BO_Shr:
                    worked = standard_promoted_type_of(written_operand(op->getLHS()));
                    break;

                case clang::BO_Comma:
                    worked = standard_type_of(written_operand(op->getRHS()));
                    break;

                default:
                    break;
                }
            }
            else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(written))
            {
                if ((unary->getOpcode() == clang::UO_Plus) ||
                    (unary->getOpcode() == clang::UO_Minus) ||
                    (unary->getOpcode() == clang::UO_Not))
                {
                    worked = standard_promoted_type_of(written_operand(unary->getSubExpr()));
                }
            }
            else if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(written))
            {
                const clang::Expr*    second      = written_operand(choice->getTrueExpr());
                const clang::Expr*    third       = written_operand(choice->getFalseExpr());
                const clang::QualType second_type = standard_type_of(second);

                worked = (second_type == standard_type_of(third))
                             ? second_type
                             : usual_arithmetic_type(standard_promoted_type_of(second),
                                                     standard_promoted_type_of(third), context);
            }

            if (!worked.isNull() && worked->isArithmeticType())
            {
                result = worked;
            }

            standard_types.emplace(written, result);

            return result;
        }

        // The type integral promotion gives an expression as the standard reads it: a
        // field the standard reads as an unsigned type of int's width is not promoted,
        // and every other one is promoted as the language promotes it.
        clang::QualType RuleVisitor::standard_promoted_type_of(const clang::Expr* written)
        {
            const clang::QualType type = standard_type_of(written);
            if (type.isNull())
            {
                return type;
            }

            const clang::FieldDecl* field = written->getSourceBitField();
            if (field != nullptr)
            {
                const NumericType numeric = numeric_type_of_field(field, context);
                if (promotes_otherwise(numeric, context))
                {
                    return numeric.type;
                }

                const clang::QualType promoted =
                    context.isPromotableBitField(const_cast<clang::Expr*>(written));
                if (!promoted.isNull())
                {
                    return promoted.getCanonicalType().getUnqualifiedType();
                }
            }

            if (context.isPromotableIntegerType(type))
            {
                return context.getPromotedIntegerType(type).getCanonicalType();
            }

            return type;
        }

        NumericType RuleVisitor::standard_numeric_type_of(const clang::Expr* written)
        {
            if ((written != nullptr) && (written->getSourceBitField() != nullptr))
            {
                return numeric_type_of_field(written->getSourceBitField(), context);
            }

            return numeric_type_of(standard_type_of(written), context);
        }

        // Whether the standard's reading of an operand differs from the language's: a
        // bit-field the standard reads as a type of another width, one it does not
        // promote where the language does, or an expression computed from one.
        bool RuleVisitor::standard_reading_differs(const clang::Expr* written)
        {
            const clang::QualType type = standard_type_of(written);
            if (type.isNull())
            {
                return false;
            }

            const clang::FieldDecl* field = written->getSourceBitField();
            if ((field != nullptr) &&
                promotes_otherwise(numeric_type_of_field(field, context), context))
            {
                return true;
            }

            return type != language_rule_type(written);
        }

        // R351 · MISRA C++:2023 Rule 7.0.5 — one operand of a built-in operator,
        // against the type the operator computes it in.
        //
        // @p computed is that type: what the operator receives once integral promotion
        // and, where @p usual, the usual arithmetic conversions are done -- the final
        // type, which is the only one the rule judges: 'u32 + u8' promotes u8 to int on
        // the way to uint32_t, and uint32_t is what is asked. The operand is read as
        // written, before any of it, and as the standard reads a type: a fixed
        // underlying type for an unscoped enumeration, the smallest type of its
        // signedness for a bit-field. A Boolean, a character and an enumeration with
        // no fixed underlying type are not numeric, and are Rules 7.0.1, 7.0.3 and
        // 10.2.3's.
        //
        // The two exceptions are both about a compile-time constant, which is the
        // C++ predicate -- getIntegerConstantExpr through const_value -- and never
        // "Clang can fold it": a signed one that is not negative may become unsigned
        // through the usual arithmetic conversions, and an integral one may become
        // floating.
        void RuleVisitor::judge_operand_conversion(const clang::Expr* operand,
                                                   clang::QualType computed, const char* role,
                                                   bool usual)
        {
            const clang::Expr* written = written_operand(operand);
            if ((written == nullptr) || computed.isNull() || computed->isDependentType())
            {
                return;
            }

            const NumericType source = standard_numeric_type_of(written);
            const NumericKind target = numeric_kind_of(computed);
            if ((source.kind == NumericKind::None) || (target == NumericKind::None) ||
                (source.kind == target))
            {
                return;
            }

            const std::optional<llvm::APSInt> value = const_value(written, context);

            OperandChange change = OperandChange::ToSigned;

            if (target == NumericKind::Floating)
            {
                if (value.has_value())
                {
                    return; // exception 2
                }

                change = OperandChange::ToFloating;
            }
            else if ((source.kind == NumericKind::Signed) && (target == NumericKind::Unsigned))
            {
                if (usual && value.has_value() && !value->isNegative())
                {
                    return; // exception 1
                }

                change = OperandChange::ToUnsigned;
            }
            else if ((source.kind != NumericKind::Unsigned) || (target != NumericKind::Signed))
            {
                return; // a floating operand is never converted to an integer here
            }

            // An unsigned constant narrower than int that a system header's macro spells
            // whole, promoted to int -- on this target <cstdint>'s UINT8_MAX and
            // UINT16_MAX carry the ui8 and ui16 suffixes and so have the types the macros
            // name, where the language says they have the promoted type, which would leave
            // nothing to promote. Reporting it would report the library's header. A
            // negative one made unsigned is a finding whatever type the header gives it,
            // and stays reported.
            const clang::SourceManager& sources = context.getSourceManager();
            if ((change == OperandChange::ToSigned) && value.has_value() &&
                sources.isInSystemMacro(written->getBeginLoc()) &&
                sources.isInSystemMacro(written->getEndLoc()) &&
                (source.width < static_cast<uint64_t>(context.getIntWidth(context.IntTy))))
            {
                return;
            }

            if (in_template_pattern(written))
            {
                return;
            }

            if (in_generated_code())
            {
                reporter.report("R351", written->getExprLoc(),
                                instantiated_promotion_message(
                                    role, (change == OperandChange::ToUnsigned) &&
                                              value.has_value() && value->isNegative()));
                return;
            }

            // Promotion alone where the operand's own promoted type is the type it is
            // computed in; the usual arithmetic conversions otherwise.
            const clang::QualType promoted = standard_promoted_type_of(written);
            const bool            by_promotion =
                !usual || (!promoted.isNull() &&
                           (promoted == computed.getCanonicalType().getUnqualifiedType()) &&
                           (change == OperandChange::ToSigned));

            reporter.report(
                "R351", written->getExprLoc(),
                promotion_message(
                    role,
                    described_operand_type(written, source, standard_reading_differs(written)),
                    computed.getUnqualifiedType().getAsString(), by_promotion, change, value));
        }

        // R351 for a binary operator and its compound assignment form, which the
        // standard reads as 'a op b'. The arithmetic, bitwise, relational, equality and
        // three-way operators perform the usual arithmetic conversions; the shifts
        // promote each operand on its own. Pointer arithmetic is passed over: the
        // language converts nothing there, though Clang promotes the integer -- the
        // standard's 'array[ u8 ]' is written as exactly that, and says so.
        void RuleVisitor::check_arithmetic_conversions(const clang::BinaryOperator* op)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const bool                      compound = op->isCompoundAssignmentOp();
            const clang::BinaryOperatorKind kind =
                compound ? clang::BinaryOperator::getOpForCompoundAssignment(op->getOpcode())
                         : op->getOpcode();

            switch (kind)
            {
            case clang::BO_Mul:
            case clang::BO_Div:
            case clang::BO_Rem:
            case clang::BO_Add:
            case clang::BO_Sub:
            case clang::BO_Shl:
            case clang::BO_Shr:
            case clang::BO_LT:
            case clang::BO_GT:
            case clang::BO_LE:
            case clang::BO_GE:
            case clang::BO_EQ:
            case clang::BO_NE:
            case clang::BO_Cmp:
            case clang::BO_And:
            case clang::BO_Xor:
            case clang::BO_Or:
                break;

            default:
                return;
            }

            const clang::Expr* left  = op->getLHS();
            const clang::Expr* right = op->getRHS();
            if ((left == nullptr) || (right == nullptr) || left->isTypeDependent() ||
                right->isTypeDependent() || written_in_system_macro(op))
            {
                return;
            }

            const clang::QualType left_type  = left->getType();
            const clang::QualType right_type = right->getType();
            if (left_type.isNull() || right_type.isNull() ||
                !left_type.getNonReferenceType()->isArithmeticType() ||
                !right_type->isArithmeticType())
            {
                return;
            }

            const bool shift = (kind == clang::BO_Shl) || (kind == clang::BO_Shr);

            // The types the operator computes in, as Clang worked them out: the operand
            // nodes it receives, or for a compound assignment the computation type of the
            // left side.
            clang::QualType left_computed = left_type;
            if (compound)
            {
                left_computed =
                    llvm::cast<clang::CompoundAssignOperator>(op)->getComputationLHSType();
            }

            clang::QualType right_computed = right_type;

            // The standard reads a bit-field as the smallest type that holds it, so an
            // unsigned field of 17 to 31 bits is a 32-bit unsigned type, which is not
            // promoted, where the language promotes it to int -- and so is an expression
            // computed from one. Where an operand reads so, the conversions are worked
            // out again from the standard's types.
            const clang::Expr* left_written  = written_operand(left);
            const clang::Expr* right_written = written_operand(right);

            if (standard_reading_differs(left_written) ||
                standard_reading_differs(right_written))
            {
                const clang::QualType left_promoted  = standard_promoted_type_of(left_written);
                const clang::QualType right_promoted = standard_promoted_type_of(right_written);

                if (shift)
                {
                    left_computed  = left_promoted;
                    right_computed = right_promoted;
                }
                else
                {
                    left_computed =
                        usual_arithmetic_type(left_promoted, right_promoted, context);
                    right_computed = left_computed;
                }
            }

            judge_operand_conversion(left, left_computed, "left operand", !shift);
            judge_operand_conversion(right, right_computed,
                                     shift ? "shift count" : "right operand", !shift);
        }

        // R351 for unary plus, minus and complement, which promote their operand and
        // perform no other conversion. The increment and decrement operators are outside
        // the rule, by its amplification.
        void RuleVisitor::check_promoted_operand(const clang::UnaryOperator* op)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const clang::UnaryOperatorKind kind = op->getOpcode();
            if ((kind != clang::UO_Minus) && (kind != clang::UO_Plus) &&
                (kind != clang::UO_Not))
            {
                return;
            }

            const clang::Expr* operand = op->getSubExpr();
            if ((operand == nullptr) || operand->isTypeDependent() ||
                operand->getType().isNull() || !operand->getType()->isArithmeticType() ||
                written_in_system_macro(op))
            {
                return;
            }

            clang::QualType    computed = operand->getType();
            const clang::Expr* written  = written_operand(operand);

            if (standard_reading_differs(written))
            {
                computed = standard_promoted_type_of(written);
            }

            judge_operand_conversion(operand, computed, "operand", false);
        }

        // R351 for the second and third operands of a conditional whose result is
        // arithmetic: of two different types they undergo the usual arithmetic
        // conversions, and of one type nothing at all -- the standard's 'b ? u8a:
        // u8b' converts neither.
        void RuleVisitor::check_conditional_conversions(const clang::ConditionalOperator* op)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const clang::QualType result = op->getType();
            if (result.isNull() || result->isDependentType() || !result->isArithmeticType())
            {
                return;
            }

            const clang::Expr* second = op->getTrueExpr();
            const clang::Expr* third  = op->getFalseExpr();
            if ((second == nullptr) || (third == nullptr) || second->isTypeDependent() ||
                third->isTypeDependent() || written_in_system_macro(op))
            {
                return;
            }

            clang::QualType second_computed = second->getType();
            clang::QualType third_computed  = third->getType();

            const clang::Expr* second_written = written_operand(second);
            const clang::Expr* third_written  = written_operand(third);

            // One type to the rule, so no conversion: the language's own one type, and
            // also two it tells apart and the rule does not -- an enumeration with a
            // fixed underlying type beside that type or another such enumeration, and a
            // bit-field beside a value of the type the rule reads it as.
            const clang::QualType second_standard = standard_type_of(second_written);
            if (!second_standard.isNull() &&
                (second_standard == standard_type_of(third_written)))
            {
                return;
            }

            if (standard_reading_differs(second_written) ||
                standard_reading_differs(third_written))
            {
                second_computed =
                    usual_arithmetic_type(standard_promoted_type_of(second_written),
                                          standard_promoted_type_of(third_written), context);
                third_computed = second_computed;
            }

            judge_operand_conversion(second, second_computed, "second operand", true);
            judge_operand_conversion(third, third_computed, "third operand", true);
        }

        // Whether a target type can hold every value the *narrowest possible* underlying
        // type of an enumeration could produce.
        //
        // The standard phrases the allowance that way rather than naming the underlying
        // type Clang actually chose, and it has to: the choice is the implementation's,
        // so a program that relied on it would stop being portable at exactly the point
        // the rule is protecting. Clang counts the bits the enumerators need, which is
        // the same question asked in the direction that has an answer.
        bool RuleVisitor::holds_every_enum_value(clang::QualType        target,
                                                 const clang::EnumDecl* source)
        {
            if (target.isNull() || (source == nullptr) || !target->isIntegerType())
            {
                return false;
            }

            const uint32_t positive = source->getNumPositiveBits();
            const uint32_t negative = source->getNumNegativeBits();
            const uint32_t width    = static_cast<uint32_t>(type_width(target, context));

            if (target->isUnsignedIntegerType())
            {
                // An unsigned target cannot hold a negative enumerator at all.
                return (negative == 0U) && (width >= positive);
            }

            // A signed target spends one bit on the sign.
            return (width >= (positive + 1U)) && (width >= negative);
        }

        void RuleVisitor::report_enum_value(const clang::Expr* operand, const char* where)
        {
            const clang::Expr* written = written_operand(operand);
            if (written == nullptr)
            {
                return;
            }

            const clang::EnumDecl* source = enum_behind(written->getType());
            if (!is_unfixed_unscoped_enum(written->getType()) || (source == nullptr))
            {
                return;
            }

            if (in_unevaluated_operand(written) || written_in_system_macro(written))
            {
                return; // the rule speaks only of an evaluated context
            }

            reporter.report("R396", written->getExprLoc(),
                            unscoped_enum_message(source->getNameAsString(), where));
        }

        // R396 · MISRA C++:2023 Rule 10.2.3 — the numeric value of an unscoped
        // enumeration with no fixed underlying type shall not be used.
        //
        // Both halves of the type matter. A *scoped* enumeration will not convert
        // implicitly at all, so the language already enforces what the rule asks; and an
        // unscoped one with a fixed underlying type has a range the program can rely on,
        // which is the whole of the objection.
        //
        // The operator clauses divide three ways. Arithmetic, bitwise, shift, logical
        // and compound assignment use the value outright. A relational or equality
        // operator is permitted only between two operands of the *same* enumeration —
        // comparing against another enumeration, or against an integer, asks what number
        // each enumerator has. And a plain assignment is permitted when the target is
        // that same enumeration or an integer wide enough for every value the narrowest
        // possible underlying type could hold, which is what makes 'int32_t i = e;'
        // compliant while 'e + 1' is not.
        void RuleVisitor::check_enum_value_use(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();

            if (op->isAssignmentOp() && !op->isCompoundAssignmentOp())
            {
                const clang::Expr* source = written_operand(op->getRHS());
                if (source == nullptr)
                {
                    return;
                }

                const clang::EnumDecl* declaration = enum_behind(source->getType());
                if (!is_unfixed_unscoped_enum(source->getType()) || (declaration == nullptr))
                {
                    return;
                }

                const clang::QualType target = op->getLHS()->getType();
                if (enum_behind(target) == declaration)
                {
                    return; // assigned to its own type
                }

                if (!holds_every_enum_value(target, declaration))
                {
                    report_enum_value(op->getRHS(), "as the source of an assignment to a "
                                                    "type that cannot hold all its values");
                }

                return;
            }

            if (op->isComparisonOp())
            {
                const clang::Expr* left  = written_operand(op->getLHS());
                const clang::Expr* right = written_operand(op->getRHS());
                if ((left == nullptr) || (right == nullptr))
                {
                    return;
                }

                // Permitted only when both operands are the same enumeration.
                const clang::EnumDecl* left_enum  = enum_behind(left->getType());
                const clang::EnumDecl* right_enum = enum_behind(right->getType());

                if ((left_enum != nullptr) && (left_enum == right_enum))
                {
                    return;
                }

                report_enum_value(op->getLHS(), "as an operand of a comparison against a "
                                                "different type");
                report_enum_value(op->getRHS(), "as an operand of a comparison against a "
                                                "different type");
                return;
            }

            const bool arithmetic = (kind == clang::BO_Add) || (kind == clang::BO_Sub) ||
                                    (kind == clang::BO_Mul) || (kind == clang::BO_Div) ||
                                    (kind == clang::BO_Rem);
            const bool bitwise =
                (kind == clang::BO_And) || (kind == clang::BO_Or) || (kind == clang::BO_Xor);
            const bool shift   = (kind == clang::BO_Shl) || (kind == clang::BO_Shr);
            const bool logical = op->isLogicalOp();

            if (!arithmetic && !bitwise && !shift && !logical && !op->isCompoundAssignmentOp())
            {
                return;
            }

            report_enum_value(op->getLHS(), "as an operand of an operator that computes "
                                            "with it");
            report_enum_value(op->getRHS(), "as an operand of an operator that computes "
                                            "with it");
        }

        // The cast clauses, which run in both directions. An enumeration of this kind
        // may be the *source* of a static_cast only to itself or to an integer wide
        // enough; and a static_cast may have such an enumeration as its *target* not at
        // all, because the range a value has to fall inside is the implementation's to
        // choose.
        void RuleVisitor::check_enum_value_cast(const clang::CastExpr* cast)
        {
            const clang::Expr* source = cast->getSubExpr();
            if ((source == nullptr) || (cast->getCastKind() == clang::CK_LValueToRValue) ||
                (cast->getCastKind() == clang::CK_ToVoid))
            {
                // Discarding a value is not using it. 'static_cast<void>( kind )' is how
                // an unused parameter is silenced, and reporting it asked the author to
                // stop doing the thing that says the value is deliberately unwanted.
                return;
            }

            const clang::QualType to = cast->getType();

            // A cast from the enumeration to itself converts no value into its range, so
            // there is no range to fall outside: libstdc++'s std::ios::openmode is such an
            // enumeration, and 'static_cast<std::ios::openmode>( std::ios::out)' is one.
            const bool identity = context.hasSameUnqualifiedType(
                to.getNonReferenceType(), source->getType().getNonReferenceType());

            if (llvm::isa<clang::ExplicitCastExpr>(cast) && is_unfixed_unscoped_enum(to) &&
                !identity)
            {
                const clang::EnumDecl* target = enum_behind(to);
                if ((target != nullptr) && !in_unevaluated_operand(cast))
                {
                    reporter.report("R396", cast->getExprLoc(),
                                    enum_cast_target_message(target->getNameAsString()));
                }
            }

            const clang::QualType  from        = source->getType();
            const clang::EnumDecl* declaration = enum_behind(from);

            if (!is_unfixed_unscoped_enum(from) || (declaration == nullptr))
            {
                return;
            }

            if (enum_behind(to) == declaration)
            {
                return;
            }

            if (holds_every_enum_value(to, declaration))
            {
                return; // an integer wide enough for every value it could take
            }

            report_enum_value(source, "as the source of a conversion to a type that "
                                      "cannot hold all its values");
        }

        // The switch clause: permitted only when every case constant is an enumerator of
        // the very enumeration being switched on. A case naming anything else has asked
        // what number the enumerator carries.
        void RuleVisitor::check_enum_switch(clang::SwitchStmt* statement)
        {
            const clang::Expr* condition = written_operand(statement->getCond());
            if (condition == nullptr)
            {
                return;
            }

            const clang::EnumDecl* declaration = enum_behind(condition->getType());
            if (!is_unfixed_unscoped_enum(condition->getType()) || (declaration == nullptr))
            {
                return;
            }

            const clang::SwitchCase* label   = statement->getSwitchCaseList();
            const clang::CaseStmt*   value   = nullptr;
            const clang::Expr*       written = nullptr;
            bool                     foreign = false;

            while (label != nullptr)
            {
                value = llvm::dyn_cast<clang::CaseStmt>(label);
                if (value != nullptr)
                {
                    written = written_operand(value->getLHS());
                    if ((written == nullptr) ||
                        (enum_behind(written->getType()) != declaration))
                    {
                        foreign = true;
                    }
                }

                label = label->getNextSwitchCase();
            }

            if (foreign)
            {
                reporter.report("R396", statement->getBeginLoc(),
                                enum_switch_message(declaration->getNameAsString()));
            }
        }

        // A switch whose condition and every case constant are the same character type.
        //
        // Rule 7.0.3 excepts "the operands of an equality operator when both have the
        // same character type", and this is that exception's construct written with
        // different syntax: a switch over a character is a chain of equality
        // comparisons, and the promotion to int can no more change the answer here than
        // it can there. The rationale is about encoding-dependence, and both sides come
        // from the same execution character set — 'switch ( c) { case '&': ... }' is
        // the safe way to dispatch on a character, not a use of its numeric value.
        //
        // This narrows the rule from its letter, which lists the exception only for the
        // equality operators. It was found by pointing the tool at real code: two
        // hand-written character dispatchers in envy-ast's own source produced 33 and 26
        // findings apiece, none of which a reader could act on.
        //
        // Marked as the switch is visited, which RecursiveASTVisitor does before its
        // children, so the cast visitor finds the answer waiting for it.
        void RuleVisitor::note_character_switch(clang::SwitchStmt* statement)
        {
            const clang::Expr* condition = written_operand(statement->getCond());
            if ((condition == nullptr) || !is_cpp_character(condition->getType()))
            {
                return;
            }

            const clang::QualType wanted =
                condition->getType().getCanonicalType().getUnqualifiedType();

            const clang::SwitchCase* label   = statement->getSwitchCaseList();
            const clang::CaseStmt*   value   = nullptr;
            const clang::Expr*       written = nullptr;

            while (label != nullptr)
            {
                value = llvm::dyn_cast<clang::CaseStmt>(label);
                if (value != nullptr)
                {
                    written = written_operand(value->getLHS());
                    if ((written == nullptr) ||
                        (written->getType().getCanonicalType().getUnqualifiedType() != wanted))
                    {
                        return; // a case of another type does ask for the numeric value
                    }
                }

                label = label->getNextSwitchCase();
            }

            mark_conversions(statement->getCond());

            label = statement->getSwitchCaseList();
            while (label != nullptr)
            {
                value = llvm::dyn_cast<clang::CaseStmt>(label);
                if (value != nullptr)
                {
                    mark_conversions(value->getLHS());
                }

                label = label->getNextSwitchCase();
            }
        }

        // Every conversion node between an expression and the operand as written.
        //
        // Marking the expression itself is not enough, and the difference cost a
        // fixture: a case constant is stored inside a ConstantExpr, so the cast that
        // promotes the character sits one node further down and never matches the
        // pointer the switch handed over.
        void RuleVisitor::mark_conversions(const clang::Expr* expr)
        {
            const clang::Expr* current = expr;

            while (current != nullptr)
            {
                if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(current))
                {
                    character_switch_conversions.insert(cast);
                    current = cast->getSubExpr();
                    continue;
                }

                if (const auto* full = llvm::dyn_cast<clang::FullExpr>(current))
                {
                    current = full->getSubExpr();
                    continue;
                }

                if (const auto* parens = llvm::dyn_cast<clang::ParenExpr>(current))
                {
                    current = parens->getSubExpr();
                    continue;
                }

                break;
            }
        }

        // R349 · MISRA C++:2023 Rule 7.0.3 — reports a character used for its
        // numeric value, or a number used as a character.
        //
        // A conversion *between* two different character types counts: the standard's
        // 'char g = L'Æ';' is non-compliant, because the value that survives depends on
        // the encoding as surely as an integer's would. Two operands of one character
        // type compared for equality do not, and neither does anything in an
        // unevaluated operand.
        void RuleVisitor::check_character_conversion(const clang::CastExpr* cast)
        {
            const clang::Expr* source = cast->getSubExpr();
            if (source == nullptr)
            {
                return;
            }

            const clang::QualType from = source->getType();
            const clang::QualType to   = cast->getType();

            const bool from_character = is_cpp_character(from);
            const bool to_character   = is_cpp_character(to);

            if ((!from_character && !to_character) || written_in_system_macro(source))
            {
                return;
            }

            // Reading an lvalue is not a conversion, and neither is qualifying one.
            if ((cast->getCastKind() == clang::CK_LValueToRValue) ||
                (cast->getCastKind() == clang::CK_NoOp) ||
                (cast->getCastKind() == clang::CK_ToVoid))
            {
                return;
            }

            if (to.isNull() || from.isNull() ||
                (from.getCanonicalType().getUnqualifiedType() ==
                 to.getCanonicalType().getUnqualifiedType()))
            {
                return;
            }

            if (in_same_category_equality(cast, CppCategory::Character) ||
                in_unevaluated_operand(cast) ||
                (character_switch_conversions.count(cast) != 0U))
            {
                return;
            }

            reporter.report("R349", source->getExprLoc(),
                            character_conversion_message(from_character));
        }
    } // namespace detail
} // namespace envy_ast
