/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_declarations.cpp
* Description: Detectors for the MISRA C++:2023 guidelines that constrain casts,
*              class declarations and overloads — the ones with no MISRA C rule
*              to ride on.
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
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R360 · MISRA C++:2023 Rule 8.2.2 — a C-style cast converts almost anything to
        // almost anything without saying why, and is hard to pick out when reading. The
        // named casts each constrain what they will convert and each state an intent.
        //
        // A cast to void is permitted: it is how a discarded value is marked (Rule
        // 0.1.2), and there is no named cast that reads better for it.
        bool RuleVisitor::VisitCStyleCastExpr(clang::CStyleCastExpr* expr)
        {
            if (expr->getType()->isVoidType())
            {
                return true;
            }

            if (is_in_system_macro(expr->getBeginLoc()))
            {
                return true;
            }

            reporter.report("R360", expr->getBeginLoc(), c_style_cast_message());
            return true;
        }

        // A cast the *standard library* wrote, not this project. SIG_IGN is the case
        // that found this: it expands to a C-style cast of a small integer to a handler
        // pointer, so signal( x, SIG_IGN) — which MISRA C++ explicitly permits — was
        // reported as a C-style cast at the line that expands the macro. The
        // preprocessor layer and chapter 21 already draw this distinction the same way:
        // a macro the project defines is its own business, one from a system header is
        // not.
        bool RuleVisitor::is_in_system_macro(clang::SourceLocation location) const
        {
            return context.getSourceManager().isInSystemMacro(location);
        }

        // The functional-notation form of the same thing — T(x). The rule excludes
        // notation using braces, and any form that resolves to a constructor call:
        // those construct an object rather than reinterpreting one, which is why Clang
        // gives them nodes of their own and only the cast form arrives here.
        bool RuleVisitor::VisitCXXFunctionalCastExpr(clang::CXXFunctionalCastExpr* expr)
        {
            if (expr->getLParenLoc().isInvalid())
            {
                return true; // brace notation: T{ x }
            }

            if (expr->getType()->isVoidType())
            {
                return true;
            }

            // The rule excludes functional notation that *results in a constructor
            // call*: T( x) there builds an object rather than reinterpreting one, and
            // is the ordinary way to write a temporary. Clang still wraps such a
            // construction in a functional-cast node, so the exclusion has to be made
            // here — without it every std::unique_ptr< T >( p) was reported as a
            // C-style cast, which is how this was found.
            const clang::Expr* constructed = expr->getSubExpr();
            if ((constructed != nullptr) &&
                llvm::isa<clang::CXXConstructExpr>(constructed->IgnoreImplicit()))
            {
                return true;
            }

            reporter.report("R360", expr->getBeginLoc(), c_style_cast_message());
            return true;
        }

        std::string RuleVisitor::c_style_cast_message()
        {
            return "This is a C-style or functional-notation cast: it will convert "
                   "almost any type to almost any other without a check, and says "
                   "nothing about why. Use const_cast, static_cast, dynamic_cast or "
                   "reinterpret_cast, which each constrain the conversion and name the "
                   "intent.";
        }

        // R363 · MISRA C++:2023 Rule 8.2.5 — reinterpret_cast reads the bits of one type
        // as another, which for unrelated types is undefined behaviour. Two conversions
        // the language does define are permitted by exception: any object pointer to a
        // pointer to void, char, unsigned char or std::byte, and a pointer to an integer
        // wide enough to hold it.
        bool RuleVisitor::VisitCXXReinterpretCastExpr(clang::CXXReinterpretCastExpr* expr)
        {
            if (is_permitted_reinterpret(expr))
            {
                return true;
            }

            reporter.report("R363", expr->getBeginLoc(),
                            "reinterpret_cast reads the representation of one type as "
                            "another; between unrelated types that is undefined "
                            "behaviour. Where the conversion is genuinely needed, a "
                            "pointer to void, char, unsigned char or std::byte, or an "
                            "integer wide enough to hold a pointer, are the forms the "
                            "language defines.");
            return true;
        }

        bool
        RuleVisitor::is_permitted_reinterpret(const clang::CXXReinterpretCastExpr* expr) const
        {
            const clang::QualType target = expr->getType();
            const clang::QualType source = expr->getSubExpr()->getType();

            // Exception 2: a pointer to an integer large enough to represent it.
            if (target->isIntegerType() && source->isPointerType())
            {
                const uint64_t held = type_width(target, context);
                const uint64_t want = type_width(source, context);

                return (held != 0U) && (want != 0U) && (held >= want);
            }

            if (!target->isPointerType() || !source->isPointerType())
            {
                return false;
            }

            // Exception 1: an object pointer to a pointer to one of the byte-like
            // types, cv-qualification aside.
            const clang::QualType pointee = target->getPointeeType();
            if (pointee->isVoidType())
            {
                return true;
            }

            const auto* builtin = pointee->getAs<clang::BuiltinType>();
            if (builtin != nullptr)
            {
                return (builtin->getKind() == clang::BuiltinType::Char_S) ||
                       (builtin->getKind() == clang::BuiltinType::Char_U) ||
                       (builtin->getKind() == clang::BuiltinType::UChar) ||
                       (builtin->getKind() == clang::BuiltinType::Char8);
            }

            // std::byte is named by the exception too, and it is not a builtin: it is a
            // scoped enumeration. It is also the answer to a conflict between two rules
            // — 8.2.5 permits a cast to unsigned char, while 6.9.2 forbids writing that
            // type name at all, so std::byte is the spelling that satisfies both.
            const clang::TagDecl* tag = pointee->getAsTagDecl();
            if ((tag == nullptr) || (tag->getName() != "byte"))
            {
                return false;
            }

            const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
                tag->getDeclContext()->getRedeclContext());
            return (space != nullptr) && space->isStdNamespace();
        }

        // R367 · MISRA C++:2023 Rule 8.2.9 — typeid applied to an expression of
        // polymorphic class type is evaluated at run time, so whether the side effects
        // inside that expression happen is not something the reader can settle; it is
        // also the only case in which typeid can throw. Applying typeid to a *type* is
        // outside the rule, and Clang tells the two apart directly.
        bool RuleVisitor::VisitCXXTypeidExpr(clang::CXXTypeidExpr* expr)
        {
            if (expr->isTypeOperand())
            {
                return true;
            }

            const clang::Expr* operand = expr->getExprOperand();
            if (operand == nullptr)
            {
                return true;
            }

            const clang::CXXRecordDecl* record = operand->getType()->getAsCXXRecordDecl();
            if ((record == nullptr) || !record->isPolymorphic())
            {
                return true;
            }

            reporter.report("R367", expr->getBeginLoc(),
                            "The operand of typeid has polymorphic class type, so it is "
                            "evaluated at run time: whether any side effect inside it "
                            "happens cannot be read off the source, and this is the one "
                            "form of typeid that can throw. Name the type instead.");
            return true;
        }

        // R398 · MISRA C++:2023 Rule 10.4.1 — the asm declaration is conditionally
        // supported and its behaviour is implementation-defined. Note this is *not* the
        // C twin's requirement: C Dir 4.3 asks that assembly be encapsulated, not that
        // it be absent, so the two rules are reported by separate detectors.
        // File-scope assembly is visited for Dir 4.3 (R204) in rules_directives.cpp;
        // that method calls this, so there is one traversal of the node and two rules
        // reported from it — the C one asking for encapsulation, the C++ one forbidding
        // the declaration. The language gate keeps each on its own units.
        void RuleVisitor::check_asm_declaration(clang::SourceLocation location)
        {
            reporter.report("R398", location, asm_declaration_message());
        }

        bool RuleVisitor::VisitGCCAsmStmt(clang::GCCAsmStmt* statement)
        {
            reporter.report("R398", statement->getBeginLoc(), asm_declaration_message());
            return true;
        }

        // The operators Rule 16.6.1 calls symmetrical.
        bool RuleVisitor::is_symmetrical_operator(clang::OverloadedOperatorKind kind)
        {
            switch (kind)
            {
            case clang::OO_Plus:
            case clang::OO_Minus:
            case clang::OO_Star:
            case clang::OO_Slash:
            case clang::OO_Percent:
            case clang::OO_Caret:
            case clang::OO_Amp:
            case clang::OO_Pipe:
            case clang::OO_Less:
            case clang::OO_Greater:
            case clang::OO_LessEqual:
            case clang::OO_GreaterEqual:
            case clang::OO_EqualEqual:
            case clang::OO_ExclaimEqual:
            case clang::OO_AmpAmp:
            case clang::OO_PipePipe:
                return true;

            default:
                return false;
            }
        }

        // R454 · Rule 21.2.4 — the offsetof macro reaches past a type's interface to its
        // representation, and is undefined behaviour outright when the member named is a
        // bit-field, a static data member or a member function.
        bool RuleVisitor::VisitOffsetOfExpr(clang::OffsetOfExpr* expr)
        {
            reporter.report("R454", expr->getBeginLoc(),
                            "This uses offsetof, which reads a type's representation rather "
                            "than its interface — and is undefined outright where the member "
                            "named is a bit-field, a static data member or a member "
                            "function.");
            return true;
        }

        std::string RuleVisitor::asm_declaration_message()
        {
            return "The asm declaration is conditionally supported and whatever it does "
                   "is implementation-defined. Modern toolchains provide intrinsics for "
                   "most of what assembly was reached for, and those remain part of the "
                   "language the compiler understands.";
        }

        // R404 · MISRA C++:2023 Rule 12.2.1 — where bit-fields are allocated within a
        // storage unit, and whether one may straddle a boundary, are both
        // implementation-defined, so the same declarations can produce different layouts
        // on two compilers. Harmless while fields are only ever named; not harmless when
        // the absolute positions matter, which is exactly when bit-fields get used.
        void RuleVisitor::check_bitfield_declared(const clang::FieldDecl* field)
        {
            reporter.report("R404", field->getLocation(),
                            "This declares a bit-field. How bit-fields are packed into a "
                            "storage unit, and whether one may cross a boundary, are "
                            "implementation-defined, so the layout is not portable — use "
                            "a whole object of a fixed-width type, or read and write the "
                            "bits explicitly.");
        }

        // R408 · MISRA C++:2023 Rule 13.1.1 — virtual inheritance brings behaviour that
        // is easy to get wrong and hard to see: in a diamond a name can be selected by
        // dominance rather than by the lookup a reader performs, and the virtual base is
        // initialized by the most derived class rather than by the class that names it.
        bool RuleVisitor::VisitCXXRecordDecl(clang::CXXRecordDecl* decl)
        {
            if (!decl->isThisDeclarationADefinition())
            {
                return true;
            }

            // R414 · Rule 14.1.1 — data members must not be a mixture of public and
            // non-public.
            check_member_access_uniformity(decl);

            // R415 · Rule 15.0.1 — the coherent set of special member functions, which
            // is the largest single guideline in the standard (rules_cpp_special.cpp).
            check_special_member_coherence(decl);

            // R328 (6.0.3) — a class declared straight into the global namespace is as
            // much a name there as a function is.
            check_global_namespace_declaration(decl);

            // R409 (13.1.2) and R421 (15.1.5) — the hierarchy, and the constructor set.
            check_mixed_virtual_inheritance(decl);

            // R335 (6.4.2) — a name here that stops member lookup before it reaches an
            // inherited function of the same name.
            check_concealed_base_functions(decl);
            check_initializer_list_constructor(decl);

            // R420 (15.1.4) — the constructors nobody wrote: the implicit default one,
            // and those a using-declaration inherits.
            check_synthesized_constructors(decl);

            // R417 (15.1.1) — a default member initializer is part of every constructor
            // that does not initialize the member itself.
            check_dynamic_type_in_member_initializers(decl);

            // R336 (6.4.3) — in an instantiated class whose template has a dependent base,
            // a name lookup bound outside the class that the base declares
            // (rules_cpp_classes.cpp).
            check_dependent_base_lookup(decl);

            // R472 (28.3.1) — a class of the project a container, a searcher or a negator
            // of the library is given as its comparison (rules_cpp_predicates.cpp).
            check_container_comparison(decl);

            for (const clang::CXXBaseSpecifier& base : decl->bases())
            {
                if (base.isVirtual())
                {
                    reporter.report("R408", base.getBeginLoc(),
                                    "This base class is inherited virtually. A virtual "
                                    "base changes the order in which bases are "
                                    "initialized and allows a name to be selected by "
                                    "dominance rather than by ordinary lookup, neither "
                                    "of which is visible where the hierarchy is used.");
                }
            }

            return true;
        }

        // R423 · Rule 16.5.1 and R424 · Rule 16.5.2 — an overloaded logical operator is
        // an ordinary function call, so both operands are always evaluated and the
        // short-circuiting the spelling promises is gone; an overloaded address-of
        // breaks the identity a reader relies on, and taking the address of an object
        // whose complete type overloads it is unspecified behaviour.
        //
        // R426 · Rule 17.8.1 — an explicit specialization of a function template is
        // considered only after overload resolution has already chosen a primary
        // template, and loses outright to a non-template that matches equally well, so
        // it is frequently not the function that gets called. An ordinary overload does
        // the job where the reader expects it.
        void RuleVisitor::check_cpp_function_declaration(const clang::FunctionDecl* function)
        {
            const clang::OverloadedOperatorKind kind = function->getOverloadedOperator();
            if ((kind == clang::OO_AmpAmp) || (kind == clang::OO_PipePipe))
            {
                reporter.report("R423", function->getLocation(),
                                "This overloads a logical operator. An overloaded && or "
                                "|| is an ordinary function call, so both operands are "
                                "always evaluated — the short-circuiting the spelling "
                                "promises does not happen, and nothing at the call site "
                                "says so.");
            }
            else if ((kind == clang::OO_Amp) && (function->getNumParams() == 0U))
            {
                // A member operator& with no parameters is the unary address-of; the
                // binary form is bitwise AND, which this rule does not constrain.
                reporter.report("R424", function->getLocation(),
                                "This overloads the address-of operator. Taking the "
                                "address of an object whose complete type does so is "
                                "unspecified behaviour where the type is incomplete at "
                                "that point, and dereferencing the result need no longer "
                                "give back the object. std::addressof returns the "
                                "address without either risk.");
            }

            // R425 · Rule 16.6.1 — a symmetrical operator should be a non-member. The
            // binary arithmetic, bitwise, relational, equality and logical operators are
            // symmetrical in the sense that their two operands ought to be treated
            // alike, and a member implementation cannot do that: the left operand is the
            // object and only the right one is open to implicit conversion.
            if (is_symmetrical_operator(kind) && llvm::isa<clang::CXXMethodDecl>(function) &&
                !llvm::cast<clang::CXXMethodDecl>(function)->isStatic() &&
                (function->getNumParams() == 1U))
            {
                reporter.report("R425", function->getLocation(),
                                "This symmetrical operator is a member function, so its two "
                                "operands are not treated alike: the left one must already "
                                "be this type, while the right one may be converted to it. "
                                "a + b then compiles where b + a does not, or resolves "
                                "elsewhere. Declare it as a non-member.");
            }

            if (function->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization)
            {
                reporter.report("R426", function->getLocation(),
                                "This explicitly specializes a function template. Such a "
                                "specialization is considered only after overload "
                                "resolution has chosen a primary template, and is never "
                                "chosen over a non-template that matches as well, so it "
                                "is often not the function that runs. Write an ordinary "
                                "overload instead.");
            }
        }
    } // namespace detail
} // namespace envy_ast
