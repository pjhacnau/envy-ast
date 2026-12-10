/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_casts.cpp
* Description: Detectors for the MISRA C++:2023 guidelines on what an explicit
*              cast may convert, and on what may be passed through an ellipsis.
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
* 10.12.2026    Iaroslav Zaikin      An array a system macro
*                                    hands on is the
*                                    library's, unless the
*                                    macro is a function's
********************************************************************************
*/

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // Explicit casts already have a visitor, for chapter 10's essential type model
        // (rules_essential.cpp); this is called from it, so the node is traversed once
        // and each standard's rules are reported from it. The language gate keeps them
        // apart.
        void RuleVisitor::check_cpp_explicit_cast(const clang::ExplicitCastExpr* expr)
        {
            const clang::QualType target      = expr->getTypeAsWritten();
            const clang::Expr*    source_expr = expr->getSubExpr();
            if (source_expr == nullptr)
            {
                return;
            }

            // A cast written inside a standard-library macro is that library's, not
            // this project's — SIG_IGN expands to a cast of an integer to a handler
            // pointer, and reporting it as a function-pointer cast at the line that
            // expands the macro is a false positive. Chapter 21 draws the same line.
            if (is_in_system_macro(expr->getBeginLoc()))
            {
                return;
            }

            // A cast to void discards a value rather than converting it — it is how
            // Rule 0.1.2 says the result is deliberately unwanted, so none of these
            // rules is about it.
            if (target->isVoidType())
            {
                return;
            }

            const clang::QualType source = source_expr->getType();

            check_qualifier_removal(expr, source, target);
            check_function_pointer_cast(expr, source, target);
            check_cast_to_pointer(expr, source, target);
            check_pointer_to_integer(expr, source, target);
            check_virtual_base_cast(expr, source, target);
        }

        // R359 · Rule 8.2.1 — a cast from a virtual base to a derived class must use
        // dynamic_cast, for pointers and references alike. Only that cast can find the
        // derived object, because the offset from a virtual base is not known
        // statically; the others are undefined behaviour. Since C++17 a static_cast from
        // a virtual base is ill-formed, but not every compiler diagnoses it, which is
        // why the rule covers all the forms rather than relying on the compiler.
        void RuleVisitor::check_virtual_base_cast(const clang::ExplicitCastExpr* expr,
                                                  clang::QualType                source,
                                                  clang::QualType                target)
        {
            if (llvm::isa<clang::CXXDynamicCastExpr>(expr))
            {
                return;
            }

            const clang::CXXRecordDecl* from =
                source->getPointeeCXXRecordDecl() != nullptr
                    ? source->getPointeeCXXRecordDecl()
                    : source.getNonReferenceType()->getAsCXXRecordDecl();
            const clang::CXXRecordDecl* to =
                target->getPointeeCXXRecordDecl() != nullptr
                    ? target->getPointeeCXXRecordDecl()
                    : target.getNonReferenceType()->getAsCXXRecordDecl();

            if ((from == nullptr) || (to == nullptr) || (from == to))
            {
                return;
            }

            if (!to->hasDefinition() || !is_virtual_base_of(from, to))
            {
                return;
            }

            reporter.report("R359", expr->getBeginLoc(),
                            "This casts down from a virtual base without dynamic_cast. The "
                            "offset from a virtual base is not known statically, so only "
                            "dynamic_cast can find the derived object — the other forms are "
                            "undefined behaviour.");
        }

        // Whether 'base' is reached from 'derived' through a virtual base specifier,
        // at any depth.
        bool RuleVisitor::is_virtual_base_of(const clang::CXXRecordDecl* base,
                                             const clang::CXXRecordDecl* derived)
        {
            if (!derived->hasDefinition())
            {
                return false;
            }

            for (const clang::CXXBaseSpecifier& specifier : derived->vbases())
            {
                const clang::CXXRecordDecl* candidate =
                    specifier.getType()->getAsCXXRecordDecl();
                if ((candidate != nullptr) &&
                    (candidate->getCanonicalDecl() == base->getCanonicalDecl()))
                {
                    return true;
                }
            }

            return false;
        }

        namespace
        {
            // Whether @p type, or the type a reference of it refers to, is a pointer to
            // function; no for a null type.
            bool points_to_function(clang::QualType type)
            {
                return !type.isNull() &&
                       RuleVisitor::is_function_pointer_like(type.getNonReferenceType());
            }

            // The type of the parameter @p argument initializes in @p call: the callee's
            // declaration where the call names one, and otherwise the function type it
            // calls through a pointer, a reference or a pointer to member. A null type
            // where the argument is in the variadic part, is not one of the call's
            // arguments, or the type called cannot be read.
            //
            // An overloaded operator that is a member takes its object as argument 0, so
            // `std::cout << std::boolalpha` passes the function as argument 1 to
            // parameter 0 (leading_object_arguments).
            clang::QualType call_parameter_type(const clang::CallExpr* call,
                                                const clang::Expr*     argument)
            {
                const uint32_t                  offset = leading_object_arguments(call);
                const clang::FunctionDecl*      callee = call->getDirectCallee();
                const clang::FunctionProtoType* type   = nullptr;
                clang::QualType                 called;
                uint32_t                        index = offset;

                while ((index < call->getNumArgs()) && (call->getArg(index) != argument))
                {
                    ++index;
                }

                if (index >= call->getNumArgs())
                {
                    return clang::QualType(); // the callee, or not one of the arguments
                }

                if (callee != nullptr)
                {
                    return ((index - offset) < callee->getNumParams())
                               ? callee->getParamDecl(index - offset)->getType()
                               : clang::QualType();
                }

                if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
                {
                    type = member_pointer_call_type(member);
                }
                else
                {
                    called = call->getCallee()->IgnoreParenImpCasts()->getType();
                    if (!called.isNull() && called->isPointerType())
                    {
                        called = called->getPointeeType();
                    }

                    type =
                        called.isNull() ? nullptr : called->getAs<clang::FunctionProtoType>();
                }

                if ((type == nullptr) || ((index - offset) >= type->getNumParams()))
                {
                    return clang::QualType();
                }

                return type->getParamType(index - offset);
            }

            // The same for a constructor's @p argument.
            clang::QualType construct_parameter_type(const clang::CXXConstructExpr* construct,
                                                     const clang::Expr*             argument)
            {
                const clang::CXXConstructorDecl* constructor = construct->getConstructor();
                uint32_t                         index       = 0U;

                while ((index < construct->getNumArgs()) &&
                       (construct->getArg(index) != argument))
                {
                    ++index;
                }

                if ((constructor == nullptr) || (index >= construct->getNumArgs()) ||
                    (index >= constructor->getNumParams()))
                {
                    return clang::QualType();
                }

                return constructor->getParamDecl(index)->getType();
            }

            // Whether @p value, the pointer a function has just been converted to, lands
            // where Rule 7.11.3 calls the conversion appropriate -- or where the rule is
            // not about it at all, as the callee of a call. It is appropriate through a
            // static_cast, and where it initializes or is assigned to an object of
            // pointer-to-function type: a variable, or a parameter, which the standard's
            // own example counts, calling `std::cout << std::boolalpha` an assignment to
            // pointer-to-function type. A reference to such a pointer binds a temporary
            // that is one. Until 2026-10-18 a parameter was not asked, and every function
            // passed as a callback was reported.
            //
            // The walk goes out through parentheses and the implicit nodes around the
            // value -- a conversion that drops noexcept, the temporary a reference binds
            // and the cleanups around it. @p converted says a conversion on the way has
            // made the value something other than a pointer to function, and from there
            // only a static_cast makes it appropriate: a function converted to a pointer
            // and then to bool, or to a pointer to void, which Clang allows on this
            // target, is the example's non-compliant `<< f` and the `if ( f )` of the
            // rationale, while `static_cast< bool >( f )` is a conversion the cast
            // performs, and was silent before. Until 2026-10-18 any second
            // conversion ended the walk without a finding.
            bool lands_appropriately(clang::ASTContext& context, const clang::Expr* value,
                                     bool converted, uint32_t depth)
            {
                constexpr uint32_t kDepthLimit = 16U;
                const clang::Expr* above       = nullptr;

                if (depth >= kDepthLimit)
                {
                    return false;
                }

                for (const clang::DynTypedNode& parent : context.getParents(*value))
                {
                    if (parent.get<clang::CXXStaticCastExpr>() != nullptr)
                    {
                        return true;
                    }

                    above = parent.get<clang::Expr>();
                    if ((above != nullptr) &&
                        (llvm::isa<clang::ParenExpr>(above) ||
                         llvm::isa<clang::ImplicitCastExpr>(above) ||
                         llvm::isa<clang::MaterializeTemporaryExpr>(above) ||
                         llvm::isa<clang::ExprWithCleanups>(above)))
                    {
                        if (lands_appropriately(
                                context, above,
                                converted || !points_to_function(above->getType()), depth + 1U))
                        {
                            return true;
                        }

                        continue;
                    }

                    if (converted)
                    {
                        continue;
                    }

                    if (const auto* call = parent.get<clang::CallExpr>())
                    {
                        if ((call->getCallee()->IgnoreParens() == value) ||
                            points_to_function(call_parameter_type(call, value)))
                        {
                            return true;
                        }

                        continue;
                    }

                    if (const auto* construct = parent.get<clang::CXXConstructExpr>())
                    {
                        if (points_to_function(construct_parameter_type(construct, value)))
                        {
                            return true;
                        }

                        continue;
                    }

                    if (const auto* variable = parent.get<clang::VarDecl>())
                    {
                        if (points_to_function(variable->getType()))
                        {
                            return true;
                        }

                        continue;
                    }

                    if (const auto* assignment = parent.get<clang::BinaryOperator>())
                    {
                        if (assignment->isAssignmentOp() &&
                            points_to_function(assignment->getLHS()->getType()))
                        {
                            return true;
                        }
                    }
                }

                return false;
            }

            // Whether @p cast calls the conversion function a lambda's closure has when the
            // lambda captures nothing, which yields a pointer to a function of the lambda's
            // signature. The standard's example judges that conversion as it judges a
            // function's: it marks `void ( *p )() = lam;` compliant, and `+lam` and `if (
            // lam )` non-compliant. A conversion function a class declares for itself is
            // the class's own, and the rule does not speak of it.
            bool converts_closure_to_pointer(const clang::ImplicitCastExpr* cast)
            {
                const clang::CXXConversionDecl* conversion = nullptr;

                if (cast->getCastKind() != clang::CK_UserDefinedConversion)
                {
                    return false;
                }

                conversion = llvm::dyn_cast_or_null<clang::CXXConversionDecl>(
                    cast->getConversionFunction());

                return (conversion != nullptr) && conversion->getParent()->isLambda() &&
                       points_to_function(cast->getType());
            }
        } // namespace

        // R355 · Rule 7.11.3 — a function converts to a pointer to function only where
        // that is plainly what is meant: inside a static_cast, or where it initializes or
        // is assigned to an object of pointer-to-function type, a parameter included.
        // Elsewhere the conversion produces well-formed code that reads ambiguously — a
        // bare function name as a condition may mean a test that its address is not
        // null, or a call whose parentheses were forgotten.
        //
        // A lambda that captures nothing converts to a pointer to function as well,
        // through its closure's conversion function, and the standard's example judges it
        // the same way (converts_closure_to_pointer). Until 2026-10-18 only the decay was
        // asked, and no conversion of a lambda was reported.
        //
        // The callee of a call decays too, and is of course not what the rule is about.
        // Where the contexts are is lands_appropriately's to say.
        void RuleVisitor::check_function_decay(const clang::ImplicitCastExpr* cast)
        {
            bool closure = false;

            if (!analysing_cpp())
            {
                return;
            }

            if (cast->getCastKind() != clang::CK_FunctionToPointerDecay)
            {
                closure = converts_closure_to_pointer(cast);
                if (!closure)
                {
                    return;
                }
            }

            if (lands_appropriately(context, cast, false, 0U))
            {
                return;
            }

            report_at_use(
                "R355", cast->getBeginLoc(),
                closure ? "A lambda is converted to a pointer to function here without "
                          "saying so. The pointer is never null, so a test of it is "
                          "always true, and an operator applied to the lambda reads like "
                          "a call whose parentheses were forgotten — write static_cast, "
                          "or hand the lambda to an object or a parameter of "
                          "pointer-to-function type."
                        : "A function is converted to a pointer here without saying so. A "
                          "bare function name in this position reads either as a test of "
                          "its address or as a call whose parentheses were forgotten — "
                          "take its address with &, write static_cast, or hand it to an "
                          "object or a parameter of pointer-to-function type.");
        }

        // R354 · MISRA C++:2023 Rule 7.11.2 — an array passed as a function argument
        // must not decay to a pointer. The decay drops the bound, and the bound is the
        // only thing that made a bounds error detectable: the callee receives an address
        // and no way to tell how many elements stand behind it.
        //
        // C++ has answers C does not, which is why this rule exists here and nowhere in
        // MISRA C. A reference to an array of fixed size keeps the bound; a function
        // template over the bound accepts any size and deduces it; and a wrapper class
        // constructed from the array does the same without a template — which is what
        // std::span is.
        //
        // The exception is the standard's own and is about a sentinel rather than a
        // bound: a string literal ends in a null character, so a callee taking a pointer
        // to character can find the end without being told the length. Note it is the
        // *literal* that is excepted and not an array initialized from one — an array
        // holding "Hello" decays exactly as any other array does.
        void RuleVisitor::check_array_decay(const clang::ImplicitCastExpr* cast)
        {
            if (!analysing_cpp() || (cast->getCastKind() != clang::CK_ArrayToPointerDecay))
            {
                return;
            }

            const clang::Expr* call = call_taking_argument(cast);
            if (call == nullptr)
            {
                return; // the rule is about arguments; other decays are Rule 11.3.1's
            }

            if (llvm::isa<clang::StringLiteral>(cast->getSubExpr()->IgnoreParens()))
            {
                return; // the sentinel exception
            }

            // A call a system header's macro writes, parentheses and all, is the
            // library's, and so is an array such a macro names: glibc's assert hands
            // __PRETTY_FUNCTION__ to __assert_fail, and va_start hands the va_list -- an
            // array on x86-64 -- to a builtin, whichever object the project named. The
            // test is the closing parenthesis, so a call the project writes through a
            // macro that names only the callee stays the project's. So does a macro
            // named as the library function it stands for (library_macro_at): glibc's
            // setjmp( env) writes _setjmp (env), and is the project's call of setjmp,
            // as Microsoft's setjmp, which names _setjmp alone, is.
            if (reporter.written_by_implementation(cast->getBeginLoc()) ||
                (reporter.written_by_implementation(call->getEndLoc()) &&
                 (library_macro_at(call, context).function == nullptr)))
            {
                return;
            }

            reporter.report("R354", cast->getBeginLoc(),
                            "This array decays to a pointer as it is passed, so its bound "
                            "does not reach the callee and no bounds error in there can be "
                            "detected. Take a reference to an array of known size, deduce "
                            "the size with a template parameter, or pass a type that "
                            "carries the length with it.");
        }

        // The call or construction an expression is passed to as an argument, or null
        // where it is not one. Walks out through the wrappers an argument acquires —
        // parentheses, further implicit conversions, the materialisation of a temporary —
        // and stops at the first node that is neither, so a value merely *containing* a
        // call is not mistaken for an argument of one.
        const clang::Expr* RuleVisitor::call_taking_argument(const clang::Expr* expr) const
        {
            const clang::Stmt* current = expr;
            const clang::Stmt* parent  = nullptr;

            for (;;)
            {
                parent = parent_statement_of(current);
                if (parent == nullptr)
                {
                    return nullptr;
                }

                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                {
                    return (call->getCallee() != current) ? call : nullptr;
                }

                // A constructor is a function, and its arguments lose a bound in the
                // same way.
                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(parent))
                {
                    return construct;
                }

                if (llvm::isa<clang::ParenExpr>(parent) ||
                    llvm::isa<clang::ImplicitCastExpr>(parent) ||
                    llvm::isa<clang::MaterializeTemporaryExpr>(parent))
                {
                    current = parent;
                    continue;
                }

                return nullptr;
            }
        }

        // R361 · Rule 8.2.3 — a cast must not strip const or volatile from what is
        // reached through a pointer or a reference. Removing const may let the program
        // write to an object the compiler believes is read-only, which on some targets
        // faults; removing volatile lets the optimiser drop accesses that were written
        // precisely because they must happen.
        //
        // Both indirections are covered, which is where this parts company with MISRA
        // C's Rule 11.8: C has no references, so its rule speaks only of pointers.
        void RuleVisitor::check_qualifier_removal(const clang::ExplicitCastExpr* expr,
                                                  clang::QualType                source,
                                                  clang::QualType                target)
        {
            clang::QualType from = source;
            clang::QualType to   = target;

            if (from->isReferenceType() || to->isReferenceType())
            {
                // A reference cast reaches the referenced type; the source expression's
                // type is that type already, since an lvalue is not spelled with '&'.
                from = from.getNonReferenceType();
                to   = to.getNonReferenceType();
            }
            else if (from->isPointerType() && to->isPointerType())
            {
                from = from->getPointeeType();
                to   = to->getPointeeType();
            }
            else
            {
                return; // neither indirection: nothing is being reached through
            }

            const bool loses_const    = from.isConstQualified() && !to.isConstQualified();
            const bool loses_volatile = from.isVolatileQualified() && !to.isVolatileQualified();

            if (!loses_const && !loses_volatile)
            {
                return;
            }

            reporter.report("R361", expr->getBeginLoc(),
                            loses_const
                                ? "This cast removes const from the type it reaches. The "
                                  "qualifier was a statement about the object, and writing "
                                  "through the result is undefined — on targets that put "
                                  "such objects in read-only memory, it faults."
                                : "This cast removes volatile from the type it reaches, so "
                                  "the optimiser may now drop accesses that were written "
                                  "precisely because they must happen.");
        }

        // R362 · Rule 8.2.4 — a pointer to function must not be cast to or from any
        // other type; a pointer to member counts as one. Nothing guarantees that a
        // function pointer and an object pointer have the same representation, so the
        // conversion may be undefined in either direction.
        //
        // The standard conversions the rule permits are excluded by construction: this
        // looks at the type *as written* against the operand's type, so a cast that
        // merely spells out a function-to-pointer decay, a noexcept drop or a null
        // pointer conversion has a function pointer on both sides and is not reported.
        void RuleVisitor::check_function_pointer_cast(const clang::ExplicitCastExpr* expr,
                                                      clang::QualType                source,
                                                      clang::QualType                target)
        {
            const bool from_function = is_function_pointer_like(source);
            const bool to_function   = is_function_pointer_like(target);

            if (from_function == to_function)
            {
                return; // both or neither: nothing crosses the boundary
            }

            // A function converting to a pointer to itself is the decay the rule allows.
            if (source->isFunctionType() && to_function)
            {
                return;
            }

            // The null pointer constant may be converted to any pointer.
            if (source->isNullPtrType())
            {
                return;
            }

            reporter.report("R362", expr->getBeginLoc(),
                            "This cast converts between a pointer to function and another "
                            "type. Nothing requires the two to have the same "
                            "representation, so what comes back may not be callable — or "
                            "may not address what it appears to.");
        }

        bool RuleVisitor::is_function_pointer_like(clang::QualType type)
        {
            if (type->isMemberFunctionPointerType())
            {
                return true;
            }

            return type->isPointerType() && type->getPointeeType()->isFunctionType();
        }

        // R364 · Rule 8.2.6 — an integer, an enumeration or a pointer to void must not
        // be cast to a pointer type. Nothing guarantees the value denotes a correctly
        // aligned object of the destination type. The round trip through a pointer to
        // void and back is defined by the language, but is prohibited here too, because
        // whether the type on the way out matches the one on the way in cannot be
        // decided by inspection.
        void RuleVisitor::check_cast_to_pointer(const clang::ExplicitCastExpr* expr,
                                                clang::QualType source, clang::QualType target)
        {
            if (!target->isPointerType() || source->isNullPtrType())
            {
                return;
            }

            // A pointer to function is Rule 8.2.4's business, not this one.
            if (is_function_pointer_like(target))
            {
                return;
            }

            // Casts between pointers to void, whatever their qualification, are outside
            // the rule.
            const bool target_is_void = target->getPointeeType()->isVoidType();
            const bool source_is_void =
                source->isPointerType() && source->getPointeeType()->isVoidType();
            if (target_is_void && source_is_void)
            {
                return;
            }

            const bool from_integer = source->isIntegerType() || source->isEnumeralType();
            if (!from_integer && !source_is_void)
            {
                return;
            }

            reporter.report("R364", expr->getBeginLoc(),
                            from_integer
                                ? "This casts an integer or enumeration to a pointer. "
                                  "Nothing says the value addresses a correctly aligned "
                                  "object of that type — where a memory-mapped register "
                                  "makes this unavoidable, it belongs in one named place."
                                : "This casts a pointer to void back to an object pointer. "
                                  "The round trip is well defined only if the type coming "
                                  "out is the one that went in, and nothing here can "
                                  "establish that.");
        }

        // R365 · Rule 8.2.7 and R366 · Rule 8.2.8 — casting a pointer to an integer.
        //
        // The advisory rule asks that it not be done at all: once a pointer is an
        // integer, neither a reader nor a tool can follow what it addresses. The
        // required rule accepts that hardware access sometimes makes it unavoidable and
        // constrains the destination: only the two standard pointer-sized integer types
        // are guaranteed to hold every value an object pointer can take, and the cast
        // must *name* one of them, since an alias that happens to resolve to one says
        // nothing to the reader.
        void RuleVisitor::check_pointer_to_integer(const clang::ExplicitCastExpr* expr,
                                                   clang::QualType                source,
                                                   clang::QualType                target)
        {
            if (!source->isPointerType() || !target->isIntegerType())
            {
                return;
            }

            if (target->isBooleanType())
            {
                return; // a truth test is Rule 7.0.2's business
            }

            reporter.report("R365", expr->getBeginLoc(),
                            "This casts a pointer to an integer. What it addresses is no "
                            "longer something a reader or a tool can follow, and any "
                            "pointer analysis downstream of it is unreliable.");

            if (is_function_pointer_like(source))
            {
                return; // Rule 8.2.8 speaks of object pointers
            }

            if (names_pointer_sized_integer(expr))
            {
                return;
            }

            reporter.report("R366", expr->getBeginLoc(),
                            "An object pointer is cast to an integer that is not named as "
                            "std::uintptr_t or std::intptr_t. Those are the only types "
                            "guaranteed to represent every value such a pointer can take; "
                            "any other may silently lose part of the address.");
        }

        // Whether the cast's type-id is spelled as one of the two pointer-sized integer
        // types. The spelling is what the rule asks for, so the type as written is
        // inspected rather than what it resolves to: a project alias that happens to be
        // the right width tells the reader nothing.
        bool RuleVisitor::names_pointer_sized_integer(const clang::ExplicitCastExpr* expr) const
        {
            // Walk the sugar a step at a time rather than following typedefs only:
            // std::uintptr_t is introduced by a using-declaration in the standard
            // header, so the typedef sits behind a wrapper that a TypedefType test
            // walks straight past. The same shape cost a missed finding in
            // is_va_list_type; here it cost a false one.
            clang::QualType written = expr->getTypeAsWritten();
            while (!written.isNull())
            {
                if (const auto* typedef_type =
                        llvm::dyn_cast<clang::TypedefType>(written.getTypePtr()))
                {
                    const llvm::StringRef name = typedef_type->getDecl()->getName();
                    if ((name == "uintptr_t") || (name == "intptr_t"))
                    {
                        return true;
                    }
                }

                const clang::QualType next = written.getSingleStepDesugaredType(context);
                if (next == written)
                {
                    break;
                }
                written = next;
            }

            return false;
        }

        // R369 · Rule 8.2.11 — an argument passed through an ellipsis must have a type
        // that survives it. A class with virtual functions, with non-trivial copy or
        // move operations, or with a non-trivial destructor is only conditionally
        // supported there and what happens is implementation-defined: the default
        // argument promotions apply, and nothing constructs or destroys the copy the
        // callee reads.
        void RuleVisitor::check_ellipsis_arguments(const clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || !callee->isVariadic())
            {
                return;
            }

            const unsigned int named = callee->getNumParams();
            for (unsigned int index = named; index < call->getNumArgs(); ++index)
            {
                const clang::Expr* argument        = call->getArg(index)->IgnoreParenImpCasts();
                const clang::CXXRecordDecl* record = argument->getType()->getAsCXXRecordDecl();
                if ((record == nullptr) || !record->isCompleteDefinition())
                {
                    continue;
                }

                if (!record->isPolymorphic() && record->hasTrivialCopyConstructor() &&
                    record->hasTrivialMoveConstructor() && record->hasTrivialDestructor())
                {
                    continue;
                }

                reporter.report("R369", argument->getBeginLoc(),
                                "This argument is passed through an ellipsis, and its type "
                                "has a virtual function, a non-trivial copy or move, or a "
                                "non-trivial destructor. Passing such a type that way is "
                                "only conditionally supported, and nothing constructs or "
                                "destroys the copy the callee reads.");
            }
        }
    } // namespace detail
} // namespace envy_ast
