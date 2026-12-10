/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_conversions.cpp
* Description: Detectors for MISRA C:2025 chapter 11 (Pointer type conversions).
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

#include <clang/Lex/Lexer.h>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            bool is_function_pointer(clang::QualType type)
            {
                return type->isPointerType() && type->getPointeeType()->isFunctionType();
            }

            bool is_void_pointer(clang::QualType type)
            {
                return type->isPointerType() && type->getPointeeType()->isVoidType();
            }

            // A pointer to a type whose definition is not visible — the opaque handle
            // idiom. A pointer to void is incomplete too, but has its own rules.
            bool is_incomplete_pointer(clang::QualType type)
            {
                return type->isPointerType() && !is_void_pointer(type) &&
                       !is_function_pointer(type) && type->getPointeeType()->isIncompleteType();
            }

            bool is_object_pointer(clang::QualType type)
            {
                return type->isPointerType() && !is_void_pointer(type) &&
                       !is_function_pointer(type) &&
                       !type->getPointeeType()->isIncompleteType();
            }

            // The integer types the Standard provides precisely so that a pointer can be
            // held in an integer, which Rules 11.4 and 11.6 except.
            //
            // Found anywhere in the typedef chain, not only at its outer name: a
            // project's `typedef uintptr_t uptr;` IS uintptr_t, and C says so -- reading
            // the outer name alone reported 28 conversions SQLite makes through exactly
            // that typedef whenever its build defines HAVE_STDINT_H. And the type has to
            // be wide enough to hold a pointer, which is the whole of what the name
            // promises: a project that declares its own `typedef unsigned int
            // uintptr_t;` on a 64-bit target has the name without the property, and its
            // conversions keep their finding.
            bool is_pointer_sized_integer(clang::QualType type, clang::ASTContext& context)
            {
                const clang::Type*        current = type.getTypePtrOrNull();
                const clang::TypedefType* alias   = nullptr;
                clang::QualType           next;
                llvm::StringRef           name;
                bool                      named = false;

                while ((current != nullptr) && !named)
                {
                    alias = llvm::dyn_cast<clang::TypedefType>(current);
                    if (alias == nullptr)
                    {
                        // Look through the sugar a qualifier or a macro adds on the way.
                        next = current->getLocallyUnqualifiedSingleStepDesugaredType();
                        if (next.getTypePtrOrNull() == current)
                        {
                            break;
                        }
                        current = next.getTypePtrOrNull();
                        continue;
                    }

                    name    = alias->getDecl()->getName();
                    named   = (name == "intptr_t") || (name == "uintptr_t");
                    current = alias->getDecl()->getUnderlyingType().getTypePtrOrNull();
                }

                if (!named)
                {
                    return false;
                }

                return type_width(type, context) >= type_width(context.VoidPtrTy, context);
            }
        } // namespace

        // Chapter 11 owns the conversion node. Every cast passes through here, whether
        // the programmer wrote one or the language inserted it.
        bool RuleVisitor::VisitCastExpr(clang::CastExpr* cast)
        {
            // R353 · MISRA C++:2023 Rule 7.11.1 — the null pointer constant written as
            // an integer rather than as nullptr. It is the conversion that identifies
            // it, which is why this sits on the cast visitor.
            check_null_pointer_constant(cast);

            // R355 · MISRA C++:2023 Rule 7.11.3 — a function decaying to a pointer
            // outside a static_cast or an assignment to a pointer-to-function object.
            if (const auto* implicit = llvm::dyn_cast<clang::ImplicitCastExpr>(cast))
            {
                check_function_decay(implicit);

                // R354 (C++ 7.11.2) — an array losing its bound as it is passed.
                check_array_decay(implicit);
            }

            check_pointer_conversion(cast);

            // MISRA C++ chapter 7 — R347 (7.0.1), R348 (7.0.2) and R349 (7.0.3), the
            // rules about which type categories a conversion may cross
            // (rules_cpp_types.cpp).
            check_conversion_from_bool(cast);
            check_conversion_to_bool(cast);
            check_character_conversion(cast);

            // R396 (C++ 10.2.3) — the same question of one more category.
            check_enum_value_cast(cast);

            // Chapter 18: R130 (18.9) — an array with temporary lifetime must not decay
            // to a pointer. The decay is a cast, so this node is where it is visible.
            check_temporary_array_decay(cast);

            // Chapter 13: R117 (13.2) — the third node that can start the check. A read
            // of a volatile or atomic object is one of the things the rule counts, and
            // this conversion is where the language records a read; the test is kept
            // narrow so the full-expression walk stays off the common path.
            if ((cast->getCastKind() == clang::CK_LValueToRValue) &&
                (cast->getSubExpr()->getType().isVolatileQualified() ||
                 cast->getSubExpr()->getType()->isAtomicType()))
            {
                check_evaluation_order(cast);
            }

            return true;
        }

        void RuleVisitor::check_pointer_conversion(clang::CastExpr* cast)
        {
            const clang::CastKind kind = cast->getCastKind();

            // Conversions that are not the rules' concern: reading an lvalue, an array
            // or function decaying to a pointer, a compiler builtin's name becoming a
            // function pointer, and discarding a value.
            if ((kind == clang::CK_LValueToRValue) || (kind == clang::CK_ArrayToPointerDecay) ||
                (kind == clang::CK_FunctionToPointerDecay) ||
                (kind == clang::CK_BuiltinFnToFnPtr) || (kind == clang::CK_ToVoid))
            {
                return;
            }

            const clang::Expr* source = cast->getSubExpr();
            if (source == nullptr)
            {
                return;
            }

            const clang::QualType from = source->getType();
            const clang::QualType to   = cast->getType();
            if (from.isNull() || to.isNull())
            {
                return;
            }

            // A null pointer constant may be converted to any pointer type; what it may
            // be written as is R111's business, checked here first.
            //
            // The destination has to be a pointer for the question to arise at all:
            // isNullPointerConstant asks whether an expression *could* serve as one, and
            // the literal 0 always could — so without this, `(_Bool)0` and `size_t n =
            // 0;` would both be read as null pointer constants.
            if (to->isPointerType() &&
                (source->isNullPointerConstant(context,
                                               clang::Expr::NPC_ValueDependentIsNotNull) !=
                 clang::Expr::NPCK_NotNull))
            {
                check_null_pointer_constant(cast, source);
                return;
            }

            const clang::SourceLocation location = cast->getBeginLoc();
            const bool explicit_cast             = llvm::isa<clang::ExplicitCastExpr>(cast);

            // A cast written out is a construct a macro can write whole, and is its
            // definition's when it does (report_at_use); an implicit conversion has its
            // target in the context, and is always the use's.
            const clang::Stmt* const written_cast = explicit_cast ? cast : nullptr;

            // R113 · Rule 11.11 — a pointer CONVERTED TO BOOL is the first of the four
            // implicit comparisons with null the amplification lists. In C it is the one
            // of the four that leaves a conversion behind -- `bool b = p;`, a pointer
            // passed or returned as a _Bool, `( bool) p` -- so it is found here rather
            // than beside the conditions; the other three have no cast to find. MISRA's
            // own example marks `( bool )( ptr )` and says it violates Rule 11.4 as well,
            // which the arithmetic branch below still reports.
            if ((kind == clang::CK_PointerToBoolean) && !is_cpp)
            {
                report_at_use("R113", source->IgnoreParenImpCasts()->getBeginLoc(),
                              implicit_null_test_message(), { written_cast });
            }

            // Which implicit conversions the rules below are asked about. Most of
            // chapter 11 is constraint violations in C unless written as a cast, so an
            // implicit one is Clang's doing rather than the programmer's -- the pointer it
            // synthesises to reach a member of an atomic object, for instance -- and is
            // left alone. Two kinds are legal implicitly and are asked:
            //
            //   - from a generic pointer, which Rule 11.5 is about and which is exactly
            //     how an allocator's result is used; and
            //   - between two pointers where a value is ASSIGNED -- an initialiser, `=`,
            //     an argument, a return -- which is where C lets a qualifier fall away
            //     with no more than a warning, and where a pointer to an incomplete type
            //     becomes a generic one. Rule 11.8 says "conversion" since Amendment 4,
            //     and MISRA's own `s_t *sptr = &astr;` is the implicit form. A
            //     comparison is NOT one of these: `p == cp` makes Clang convert one
            //     operand with no diagnostic at all, and nothing is assigned through it.
            if (!explicit_cast && !is_void_pointer(from))
            {
                if (from->isPointerType() && to->isPointerType() &&
                    (kind != clang::CK_AtomicToNonAtomic) && is_assignment_conversion(cast))
                {
                    check_qualifier_removal(from, to, location, source);

                    // R105 · Rule 11.2 — an incomplete type's pointer handed on as a
                    // generic one. The language allows it without a cast, which is why it
                    // was missed; the same conversion written as a cast was reported.
                    if (is_incomplete_pointer(from) && is_void_pointer(to))
                    {
                        report_at_use("R105", location, incomplete_pointer_message(),
                                      { written_cast });
                    }
                }

                return;
            }

            // R104 · Rule 11.1 — a pointer to a function converts only to a pointer to a
            // function of compatible type.
            if (is_function_pointer(from) || is_function_pointer(to))
            {
                if (!is_function_pointer(from) || !is_function_pointer(to) ||
                    !context.hasSameUnqualifiedType(from, to))
                {
                    report_at_use("R104", location, function_pointer_conversion_message(),
                                  { written_cast });
                }
                return;
            }

            // R107 / R109 · Rules 11.4 and 11.6 — a pointer and an arithmetic type.
            //
            // A CAST only. Rule 11.6 is about a cast in its title, and the implicit
            // conversion a generic pointer can undergo to an arithmetic type is either to
            // _Bool -- Rule 11.11's, reported above -- or a constraint violation. Until
            // 2026-10-16 `bool b = vp;` was reported here as 11.6.
            if ((from->isPointerType() && to->isArithmeticType()) ||
                (from->isArithmeticType() && to->isPointerType()))
            {
                if (!explicit_cast)
                {
                    return;
                }

                if (is_pointer_sized_integer(from, context) ||
                    is_pointer_sized_integer(to, context))
                {
                    // The integer types provided for holding a pointer -- to an OBJECT,
                    // which is what Rule 11.4's exception and Rule 11.6's name. Rule 11.2
                    // has no such exception, and a pointer to an incomplete type is not a
                    // pointer to an object in MISRA's own classification (Section 5.11),
                    // so `( uintptr_t) handle` is that rule's. Only this branch: the
                    // integer that is not a pointer-holding type stays Rule 11.4's, which
                    // is where `( struct s *) 1234` is reported.
                    if (is_incomplete_pointer(from) || is_incomplete_pointer(to))
                    {
                        report_at_use("R105", location, incomplete_pointer_message(),
                                      { written_cast });
                    }
                    return;
                }

                const bool generic = is_void_pointer(from) || is_void_pointer(to);
                report_at_use(generic ? "R109" : "R107", location,
                              generic ? void_pointer_arithmetic_message()
                                      : pointer_arithmetic_message(),
                              { written_cast });
                return;
            }

            if (!from->isPointerType() || !to->isPointerType())
            {
                return;
            }

            // R110 · Rule 11.8 — a conversion must not drop a qualifier from the type
            // addressed. Checked before the shape rules, since it applies to any pair --
            // written as a cast, or where a value is assigned (see above). An implicit
            // conversion from a generic pointer is asked only in the second case: `v ==
            // cv` converts an operand with nothing assigned, and was reported until
            // 2026-10-16.
            if (explicit_cast || is_assignment_conversion(cast))
            {
                check_qualifier_removal(from, to, location, source);
            }

            // R105 · Rule 11.2 — a pointer to an incomplete type converts to nothing else.
            if (is_incomplete_pointer(from) || is_incomplete_pointer(to))
            {
                if (!context.hasSameUnqualifiedType(from->getPointeeType(),
                                                    to->getPointeeType()))
                {
                    report_at_use("R105", location, incomplete_pointer_message(),
                                  { written_cast });
                }
                return;
            }

            // R108 · Rule 11.5 — a generic pointer should not become a pointer to an
            // object: it carries neither type nor alignment information.
            //
            // Exception 2 is the allocator's result, converted IMMEDIATELY: the
            // Standard guarantees that what malloc, calloc, realloc and aligned_alloc
            // return is suitably aligned for any object, so the conversion loses
            // nothing. Immediately means the call is the operand itself, parentheses
            // aside -- the result held in a void* first, chosen by a ?:, or cast to
            // void* on the way is a conversion of something else, and MISRA's own
            // example reports the void* held first. Explicit and implicit forms alike:
            // the standard's compliant example is the implicit one.
            if (is_void_pointer(from) && is_object_pointer(to))
            {
                if (!is_allocator_result(source))
                {
                    report_at_use("R108", location, void_pointer_conversion_message(),
                                  { written_cast });
                }
                return;
            }

            // R106 · Rule 11.3 — a pointer to one object type must not become a pointer
            // to a different one. Converting to a pointer to a character type is
            // permitted: the Standard guarantees any object's bytes may be read that way.
            if (is_object_pointer(from) && is_object_pointer(to))
            {
                const clang::QualType from_pointee = from->getPointeeType();
                const clang::QualType to_pointee   = to->getPointeeType();

                if (!context.hasSameUnqualifiedType(from_pointee, to_pointee) &&
                    !to_pointee->isCharType())
                {
                    report_at_use("R106", location, object_pointer_conversion_message(),
                                  { written_cast });
                }
            }
        }

        // Whether an expression is, parentheses aside, a direct call of one of the
        // Standard Library's four memory allocation functions -- the library's own,
        // not a project function of the same name. A freestanding build that renames
        // them (`#define malloc __libc_malloc`) is calling something else, and its
        // result keeps the finding.
        bool RuleVisitor::is_allocator_result(const clang::Expr* source) const
        {
            const auto* call = llvm::dyn_cast<clang::CallExpr>(source->IgnoreParens());
            if (call == nullptr)
            {
                return false;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
            {
                return false;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "malloc") && (name != "calloc") && (name != "realloc") &&
                (name != "aligned_alloc"))
            {
                return false;
            }

            return is_standard_library_function(callee);
        }

        // R110 · MISRA C:2025 Rule 11.8 — removing const lets a read-only object be
        // written with nothing left to diagnose it; removing volatile lets the compiler
        // cache or reorder accesses that have to reach the hardware; removing the atomic
        // qualifier reintroduces the races the qualifier exists to prevent.
        //
        // A string literal is not an object with a qualifier to lose. Its type in C is an
        // array of plain char; a build passing -Wwrite-strings has Clang give it const
        // chars instead, and then `char *s = "abc";` -- a Rule 7.4 finding already --
        // would be reported again here, as dropping a qualifier the language never gave.
        void RuleVisitor::check_qualifier_removal(clang::QualType from, clang::QualType to,
                                                  clang::SourceLocation location,
                                                  const clang::Expr*    source)
        {
            if ((source != nullptr) &&
                llvm::isa<clang::StringLiteral>(source->IgnoreParenImpCasts()))
            {
                return;
            }

            const clang::QualType from_pointee = from->getPointeeType();
            const clang::QualType to_pointee   = to->getPointeeType();
            if (from_pointee.isNull() || to_pointee.isNull())
            {
                return;
            }

            const bool drops_const =
                from_pointee.isConstQualified() && !to_pointee.isConstQualified();
            const bool drops_volatile =
                from_pointee.isVolatileQualified() && !to_pointee.isVolatileQualified();
            const bool drops_atomic =
                from_pointee->isAtomicType() && !to_pointee->isAtomicType();

            if (drops_const || drops_volatile || drops_atomic)
            {
                report_at_use("R110", location, qualifier_removal_message());
            }
        }

        // Whether a conversion happens because a value is being ASSIGNED: the
        // initialiser of an object or of an element, the right operand of `=`, an
        // argument, or a returned value -- the places C's simple assignment
        // constraints govern, and so the places it lets a qualifier fall away with only
        // a warning. A comparison, a ?: arm or an arithmetic operand is not one.
        bool RuleVisitor::is_assignment_conversion(const clang::CastExpr* cast) const
        {
            for (const clang::DynTypedNode& parent : context.getParents(*cast))
            {
                if ((parent.get<clang::VarDecl>() != nullptr) ||
                    (parent.get<clang::InitListExpr>() != nullptr) ||
                    (parent.get<clang::DesignatedInitExpr>() != nullptr) ||
                    (parent.get<clang::ReturnStmt>() != nullptr))
                {
                    return true;
                }

                if (const auto* call = parent.get<clang::CallExpr>())
                {
                    if (call->getCallee() != cast)
                    {
                        return true;
                    }
                }

                if (const auto* op = parent.get<clang::BinaryOperator>())
                {
                    if ((op->getOpcode() == clang::BO_Assign) && (op->getRHS() == cast))
                    {
                        return true;
                    }
                }
            }

            return false;
        }

        // R111 · MISRA C:2025 Rule 11.9 — where an integer null pointer constant is
        // needed it must be written as the standard macro, so that a reader can tell a
        // null pointer from an arithmetic zero. A zero written as the operand of an
        // explicit cast to a pointer type is outside the rule, and only an *integer*
        // constant is in scope.
        void RuleVisitor::check_null_pointer_constant(clang::CastExpr*   cast,
                                                      const clang::Expr* source)
        {
            // The Standard defines a null pointer constant as an integer constant
            // expression with the value zero, OR such an expression cast to void* --
            // so '( void *) 0' is the second of the two permitted spellings and not a
            // finding. The guard has to be here, on the cast being examined, because
            // the explicit cast reaches this visitor in its own right and its operand
            // is then the bare integer: testing the OPERAND for pointerness answers
            // about '( void *) 0' only when some outer conversion wraps it, which is
            // why MISRA's own compliant example was reported until 2026-09-16.
            //
            // A cast to any OTHER pointer type is not this rule's business either, and
            // until 2026-10-16 that was the opposite: '( int32_t *) 0' was reported. The
            // amplification lists the contexts the rule governs -- the value assigned to
            // a pointer, an operand of == or !=, the second or third operand of ?: --
            // and the operand of a cast is none of them. That is also why the standard
            // passes '( void *) 0': the zero there sits inside a cast, where the rule
            // does not look, and nothing in that reason depends on the pointer type
            // being void. Whether converting an integer to that pointer type is allowed
            // at all is Rule 11.4's question, and its exception 1 answers it.
            if (llvm::isa<clang::ExplicitCastExpr>(cast))
            {
                return;
            }

            const clang::Expr* written = source->IgnoreParenImpCasts();

            // The same question asked of the operand, for the conversion that wraps an
            // already-written '( void *) 0'.
            if (written->getType()->isPointerType())
            {
                return;
            }

            // Any integer constant expression with the value zero, not only the digit:
            // '( 5 - 5 )', '\0', an enumerator, '( uint8_t) 0'. The language makes each
            // of them a null pointer constant when it meets a pointer, and the
            // amplification is stated of every such expression, not of the digit alone.
            // The caller has already established that this one IS a null pointer
            // constant; what remains is that it is an integer one.
            if (!written->getType()->isIntegerType())
            {
                return;
            }

            // The exception: '{ 0 }' initialising an aggregate or a union that holds
            // pointers. Marked by VisitInitListExpr, which sees the braced list before
            // the conversion inside it.
            if (zero_initializer_literals.count(written) != 0U)
            {
                return;
            }

            if (expanded_from_null(written))
            {
                return; // written the way the rule asks
            }

            report_at_use("R111", cast->getBeginLoc(), null_pointer_constant_message(),
                          { llvm::isa<clang::ExplicitCastExpr>(cast) ? cast : nullptr });
        }

        // Whether an integer constant expression is the expansion of NULL -- the whole
        // of it, parentheses aside, as the amplification asks: 'NULL' itself, or a
        // project macro whose replacement is NULL, but not 'NULL + 0', whose zero is
        // only partly NULL's.
        bool RuleVisitor::expanded_from_null(const clang::Expr* written) const
        {
            const clang::SourceManager& sources = context.getSourceManager();
            const clang::SourceLocation begin   = written->getBeginLoc();
            const clang::SourceLocation end     = written->getEndLoc();

            if (!begin.isMacroID() || !end.isMacroID())
            {
                return false;
            }

            if ((clang::Lexer::getImmediateMacroName(begin, sources, context.getLangOpts()) !=
                 "NULL") ||
                (clang::Lexer::getImmediateMacroName(end, sources, context.getLangOpts()) !=
                 "NULL"))
            {
                return false;
            }

            return sources.getImmediateExpansionRange(begin).getBegin() ==
                   sources.getImmediateExpansionRange(end).getBegin();
        }

        // Rule 11.9's exception, recorded where the braced list is visited: a list of
        // aggregate or union type whose one written element is the digit zero. The
        // conversion inside it is visited after the list, so it finds the mark.
        //
        // The digit, and only the digit: '{ 0U }' is not the form the exception names,
        // and a scalar's braces -- 'int32_t *p = { 0 };' -- initialise no aggregate.
        void RuleVisitor::note_zero_initializer(const clang::InitListExpr* list)
        {
            const clang::IntegerLiteral* literal = zero_digit_element(list);
            if (literal == nullptr)
            {
                return;
            }

            clang::QualType type = list->getType();
            if (type.isNull() && (list->getSemanticForm() != nullptr))
            {
                type = list->getSemanticForm()->getType();
            }

            if (type.isNull() || (!type->isArrayType() && !type->isRecordType()))
            {
                return;
            }

            static_cast<void>(zero_initializer_literals.insert(literal));
        }

        // The one element of a list written '{ 0 }' -- the digit zero, parentheses
        // aside -- or null when the list is any other shape. A macro that expands to
        // the digit counts, since the written token is then exactly that; '0U', '0x0',
        // '( 0U )' and '\0' do not, being other spellings of the value rather than the
        // form two exceptions of this standard name (Rule 9.3's 1 and Rule 11.9's).
        const clang::IntegerLiteral*
        RuleVisitor::zero_digit_element(const clang::InitListExpr* list) const
        {
            if ((list == nullptr) || (list->getNumInits() != 1U))
            {
                return nullptr;
            }

            const clang::Expr* only = list->getInit(0U);
            if (only == nullptr)
            {
                return nullptr;
            }

            const auto* literal =
                llvm::dyn_cast<clang::IntegerLiteral>(only->IgnoreParenImpCasts());
            if ((literal == nullptr) || (literal_spelling(literal->getBeginLoc()) != "0"))
            {
                return nullptr;
            }

            return literal;
        }

        // R113 · MISRA C:2025 Rule 11.11 — a pointer must not be tested against null
        // implicitly. The essential type model excludes pointer expressions, so this is
        // where `if (p)` belongs: R030 and R096 deliberately leave it alone.
        void RuleVisitor::check_implicit_null_test(const clang::Expr* expr)
        {
            if (expr == nullptr)
            {
                return;
            }

            const clang::Expr* inner = expr->IgnoreParenImpCasts();
            if (inner->getType().isNull() || !inner->getType()->isPointerType())
            {
                return;
            }

            report_at_use("R113", inner->getBeginLoc(), implicit_null_test_message());
        }

        std::string RuleVisitor::function_pointer_conversion_message()
        {
            return "This converts a pointer to a function to or from something other "
                   "than a pointer to a compatible function; calling through the result "
                   "is undefined, whatever the conversion appears to promise.";
        }

        std::string RuleVisitor::incomplete_pointer_message()
        {
            return "This converts a pointer to an incomplete type; the size and "
                   "alignment of what it addresses are by definition unknown, and such a "
                   "pointer is usually an opaque handle whose representation is "
                   "deliberately hidden.";
        }

        std::string RuleVisitor::object_pointer_conversion_message()
        {
            return "This converts a pointer to one object type into a pointer to a "
                   "different one; the result may be misaligned, and accessing an object "
                   "through an incompatible pointer type is undefined even when it is not.";
        }

        std::string RuleVisitor::pointer_arithmetic_message()
        {
            return "This converts between a pointer and an arithmetic type; the integer "
                   "may not be a correctly aligned address, and the address may not fit "
                   "the integer type — use the integer types the Standard provides for "
                   "holding a pointer if the conversion is unavoidable.";
        }

        std::string RuleVisitor::void_pointer_arithmetic_message()
        {
            return "This converts between a generic pointer and an arithmetic type, "
                   "which is implementation-defined at best and undefined for any "
                   "non-integer arithmetic type.";
        }

        std::string RuleVisitor::void_pointer_conversion_message()
        {
            return "This converts a generic pointer into a pointer to an object; the "
                   "generic pointer carries neither type nor alignment information, so "
                   "the result may be misaligned or used to access an object through an "
                   "incompatible type.";
        }

        std::string RuleVisitor::qualifier_removal_message()
        {
            return "This conversion drops a const, volatile or atomic qualifier from the "
                   "type addressed, removing the guarantee the qualifier was there to "
                   "give.";
        }

        std::string RuleVisitor::null_pointer_constant_message()
        {
            return "A null pointer constant is written here as a bare integer; write it "
                   "as the standard null-pointer macro, so a reader can tell it from an "
                   "arithmetic zero.";
        }

        std::string RuleVisitor::implicit_null_test_message()
        {
            return "This tests a pointer against null implicitly; compare it with the "
                   "null-pointer constant explicitly, so the code states that a pointer "
                   "is being tested rather than relying on it being read as a truth value.";
        }
    } // namespace detail
} // namespace envy_ast
