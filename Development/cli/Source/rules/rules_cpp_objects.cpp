/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_objects.cpp
* Description: Detectors for the MISRA C++:2023 guidelines about how objects,
*              enumerations and classes are declared.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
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
        // Whether a declaration is one of the parameters Clang manufactures for a
        // function *type* written inside a declarator — the 'const char*' in
        // 'char* (*lookup)(const char*)'.
        //
        // This is a guard two rules need and neither would have thought to ask for.
        // Such a parameter is a real ParmVarDecl in the tree, and its DeclContext is the
        // translation unit, because there is no function for it to belong to: nothing
        // was declared, only a type was written. So every test of the form "is this
        // declared at namespace scope" answers yes for it, and both R328 and R340 did —
        // two findings for every function pointer in the unit, wherever it was written.
        // Measured on a nineteen-line probe: eight false positives, from an alias, a
        // parameter, a local and a data member.
        //
        // A parameter is never a namespace-scope declaration whatever context it claims,
        // so the question is asked here once rather than worked around at each rule.
        bool RuleVisitor::is_function_type_parameter(const clang::Decl* declaration)
        {
            if (declaration == nullptr)
            {
                return false;
            }

            return llvm::isa<clang::ParmVarDecl>(declaration);
        }

        // R339 · Rule 6.7.1 and R340 · Rule 6.7.2 — a variable that outlives the call
        // that uses it. A local with static storage duration gives its function hidden
        // state, so one call's result depends on the calls before it; a variable at
        // namespace scope, or a static data member, can be changed from anywhere that
        // can see it, and parts of the initialization order between such objects are
        // unspecified. Both rules exempt what cannot change: constexpr always, and
        // const where the initialization happens during translation.
        void RuleVisitor::check_cpp_static_storage(const clang::VarDecl* variable)
        {
            if (is_function_type_parameter(variable))
            {
                return;
            }

            if (variable->isConstexpr() || variable->getType().isConstQualified())
            {
                return;
            }

            if (variable->isStaticLocal())
            {
                reporter.report("R339", variable->getLocation(),
                                "This local variable has static storage duration, so it "
                                "survives between calls and gives the function state a "
                                "caller cannot see: one call's result depends on the "
                                "calls before it, and two concurrent calls race.");
                return;
            }

            // A namespace-scope variable, or a static data member. Both are what the
            // rule calls a global; a block-scope object with no linkage is not.
            const bool namespace_scope =
                variable->getDeclContext()->isFileContext() && !variable->isStaticLocal();
            const bool static_member = variable->isStaticDataMember();

            if (!namespace_scope && !static_member)
            {
                return;
            }

            // The amplification says *defined* in namespace scope, so a non-defining
            // extern declaration is not itself the breach — the definition it refers to
            // is, and reporting both would report one object twice. A static data
            // member's in-class declaration is the exception: its out-of-class
            // definition may be in another unit, so the declaration is where this unit
            // can say anything at all.
            if (!static_member &&
                (variable->isThisDeclarationADefinition() == clang::VarDecl::DeclarationOnly))
            {
                return;
            }

            reporter.report("R340", variable->getLocation(),
                            "This is a global variable: anything that can see it may "
                            "change it, and the interactions that follow are visible at "
                            "no call site. Where such an object is initialized at run "
                            "time, the order relative to other globals is unspecified as "
                            "well.");
        }

        /* R328 · Rule 6.0.3 — the global namespace should hold only main, namespace
         * declarations and declarations with C language linkage. Putting each name in a
         * namespace that suits it narrows what lookup can find, so what it does find is
         * what the author meant — and in a header it stops the order of inclusion from
         * changing behaviour.
         *
         * The amplification adds two constructs that declare no name in the global
         * namespace and are prohibited there anyway, because they make another
         * namespace's names *appear* to be in it: a **using-directive** and an **inline
         * namespace**. Both were in the catalog entry from the first cut and neither was
         * detected until 2026-09-05 — the inline-namespace branch was written but
         * unreachable, every caller passing a function, a variable or a class, and the
         * using-directive clause had no code at all.
         *
         * What reaches this function, and from where:
         *
         *   FunctionDecl          VisitFunctionDecl        rules_functions.cpp
         *   VarDecl               VisitVarDecl             rules_functions.cpp
         *   CXXRecordDecl         VisitCXXRecordDecl       rules_cpp_declarations.cpp
         *   NamespaceDecl         VisitNamespaceDecl       below
         *   UsingDirectiveDecl    VisitUsingDirectiveDecl  below
         *
         * The exemption list below names kinds no caller passes today. It is kept
         * because it states the standard's own carve-out, and because a namespace alias
         * is the one of them the closing else would not stop on its own — it is a
         * NamedDecl, so deleting the row would turn a namespace alias into a finding the
         * moment anything routed one here.
         *
         * Anything an anonymous namespace declares is outside the rule as well, and that
         * falls out of the internal-linkage test rather than needing a case of its own:
         * such names appear global but have no external linkage, which is the standard's
         * own reason for permitting them.
         */
        void RuleVisitor::check_global_namespace_declaration(const clang::Decl* declaration)
        {
            if (declaration->isImplicit() ||
                is_function_type_parameter(llvm::dyn_cast<clang::VarDecl>(declaration)))
            {
                return;
            }

            const clang::DeclContext* owner = declaration->getDeclContext();
            if ((owner == nullptr) || !owner->isTranslationUnit())
            {
                return;
            }

            if (const auto* space = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                check_global_inline_namespace(space);
                return;
            }

            if (llvm::isa<clang::UsingDirectiveDecl>(declaration))
            {
                // The implicit directive Clang synthesises for an anonymous namespace has
                // already gone above, on isImplicit() — it is the one using-directive in
                // an ordinary unit that nobody wrote, and its location is invalid besides.
                report_once("R328", declaration->getBeginLoc(),
                            "This using-directive is written at global scope, so every "
                            "name the namespace it names holds is found by unqualified "
                            "lookup in the global namespace as though it had been declared "
                            "there. Write it inside the namespace, function or block that "
                            "needs those names.");
                return;
            }

            if (llvm::isa<clang::NamespaceAliasDecl>(declaration) ||
                llvm::isa<clang::StaticAssertDecl>(declaration) ||
                llvm::isa<clang::EmptyDecl>(declaration) ||
                llvm::isa<clang::LinkageSpecDecl>(declaration))
            {
                return;
            }

            if (const auto* introduced = llvm::dyn_cast<clang::UsingDecl>(declaration))
            {
                /*
                 *   The rule's MAIN sentence, not its amplification: a using-declaration
                 *   introduces a name into the global namespace, and the permitted set
                 *   there is closed — main, a namespace, a declaration with C language
                 *   linkage, plus the amplification's own carve-outs. This is none of
                 *   them. (The standard's example marks exactly this shape.)
                 *
                 *   **Reported at the introduced name, not at the `using` keyword**, and
                 *   that is the one place this clause differs from its two siblings.
                 *   C++17 permits a declarator list — `using N::a, N::b;` — which Clang
                 *   models as two UsingDecls sharing one begin location. `report_once`
                 *   keys on the rule and the spelling location alone, so reporting at
                 *   getBeginLoc() would silently drop the second of two violations;
                 *   getLocation() is per introduced name, which is what the rule counts.
                 *
                 *   **Neither of the two exemptions below transfers to this form, and
                 *   both were checked rather than assumed.** A using-declaration naming
                 *   an entity with internal linkage is still reported: the name it puts
                 *   in the global namespace is found by unqualified lookup there, which
                 *   is the harm the rule names, and note 2's carve-out is for names
                 *   declared *inside* an anonymous namespace rather than dragged out of
                 *   one. A using-declaration naming an `extern "C"` function is reported
                 *   for the plainer reason that it is not itself a declaration with C
                 *   language linkage — the language does not let a using-declaration
                 *   carry a linkage specifier at all. Both fall out of the code as
                 *   written, because getFormalLinkage() is None for every UsingDecl
                 *   whatever it names; they are stated here so that the behaviour is a
                 *   decision rather than an accident of that fact.
                 *
                 *   The message spells no name: `using N::operator+;` is legal here and
                 *   its DeclarationName is not an identifier, so getName() would
                 *   dereference null in a release build.
                 */
                report_once("R328", introduced->getLocation(),
                            "This using-declaration is written at global scope, so the "
                            "name it introduces is found by unqualified lookup in the "
                            "global namespace as though it had been declared there. Write "
                            "it inside the namespace, function or block that needs the "
                            "name.");
                return;
            }

            if (const auto* named = llvm::dyn_cast<clang::NamedDecl>(declaration))
            {
                const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                if (((function != nullptr) && function->isExternC()) ||
                    ((variable != nullptr) && variable->isExternC()))
                {
                    return; // a declaration with C language linkage
                }

                if ((function != nullptr) && function->isMain())
                {
                    return;
                }

                if (named->getFormalLinkage() == clang::Linkage::Internal)
                {
                    return; // an anonymous namespace's names, and other internal ones
                }
            }
            else
            {
                return; // not something the rule names
            }

            report_once("R328", declaration->getBeginLoc(),
                        "This declares a name in the global namespace. Only main, "
                        "namespaces and declarations with C language linkage belong there; "
                        "everything else narrows what lookup can find by living in a "
                        "namespace of its own.");
        }

        /* R328 · Rule 6.0.3, the inline-namespace half. An inline namespace declares its
         * own name into the enclosing namespace like any other, which is permitted; what
         * the rule objects to is the second thing it does, which is to make every name
         * *inside* it visible to unqualified lookup one scope out. Written at global
         * scope that is the global namespace, so the construct achieves exactly what the
         * rule forbids while declaring nothing there itself.
         *
         * Two decisions, both settled against the tree rather than reasoned:
         *
         * **An unnamed namespace is exempt even when it is written inline.** Note 2 of
         * the rule permits an anonymous namespace precisely because its names have no
         * external linkage however global they look, and inline in front of one adds
         * nothing — an unnamed namespace is implicitly used in its enclosing scope
         * already, which is why Clang synthesises a using-directive for it and not for an
         * inline namespace. Reporting it would contradict the note the rule states
         * itself.
         *
         * **Only the first declaration is reported.** A reopening need not write inline —
         * the language requires the keyword on the original definition and permits it on
         * an extension only if the original had it — but Clang normalises the flag onto
         * every redeclaration, so isInline() answers yes on a line reading plainly
         * "namespace VEE {". Reporting those would put a finding on a line that looks
         * compliant and is not where anything has to change. Measured: the reopening
         * prints inline in an AST dump and carries prev to the original.
         *
         * That is the opposite choice to R397's, deliberately. R397 asks which *file* an
         * occurrence landed in, so it must look at every occurrence; this asks where the
         * *keyword* was written, and the language guarantees that is the first
         * declaration. Neither rule can borrow the other's answer.
         */
        void RuleVisitor::check_global_inline_namespace(const clang::NamespaceDecl* space)
        {
            if (!space->isInline() || space->isAnonymousNamespace() || !space->isFirstDecl())
            {
                return;
            }

            // getBeginLoc is the inline keyword, which is the token that has to go;
            // getLocation would be the namespace name.
            report_once("R328", space->getBeginLoc(),
                        "This is an inline namespace at global scope. It declares no name "
                        "there itself, but unqualified lookup in the global namespace "
                        "finds everything inside it, which is the effect the rule exists "
                        "to prevent. Nest it inside a namespace of its own.");
        }

        // R338 · Rule 6.5.2 — where an entity is meant to have internal linkage, it
        // should be given it in one way: declared in an anonymous namespace, without
        // static and without extern. The static keyword carries that meaning but several
        // others too, so a reader has to work out which is intended; an anonymous
        // namespace says one thing and works uniformly for every kind of entity.
        // Variables declared const or constexpr are outside the rule.
        void RuleVisitor::check_internal_linkage_form(const clang::NamedDecl* declaration)
        {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            if ((variable == nullptr) && (function == nullptr))
            {
                return;
            }

            if (variable != nullptr)
            {
                if (variable->isConstexpr() || variable->getType().isConstQualified())
                {
                    return;
                }

                if (!variable->getDeclContext()->isFileContext() || variable->isStaticLocal())
                {
                    return;
                }

                if (variable->getStorageClass() != clang::SC_Static)
                {
                    return;
                }
            }
            else
            {
                if (!function->getDeclContext()->isFileContext() ||
                    (function->getStorageClass() != clang::SC_Static))
                {
                    return;
                }
            }

            report_once("R338", declaration->getLocation(),
                        "This uses static to give the entity internal linkage. The keyword "
                        "means several other things as well, so which is intended has to be "
                        "worked out; an anonymous namespace says only this, and says it the "
                        "same way for every kind of entity.");
        }

        /*
         *   R397 · Rule 10.3.1 — a header must not contain an unnamed namespace.
         *
         *   Every translation unit that includes the header gets an unnamed namespace of
         *   its own, so each name declared inside it is a different entity in every
         *   including unit — one object per source file where a reader sees one shared
         *   object, and a write through one of them invisible to the rest.
         *
         *   The guideline constrains the *presence* of the namespace and not what it
         *   holds, so an empty one violates it too; it names no scope, so one nested
         *   inside a named namespace or written inline is equally within it. The standard
         *   states neither an exception nor an amplification, and it is Advisory because
         *   the harm is a mismatch with what a reader expects rather than undefined
         *   behaviour.
         *
         *   **"Header" is a question about inclusion, not about the file's name** — the
         *   standard defines it as any file drawn in while preprocessing, whatever it is
         *   called. So the test is that the construct is not in the unit's own main file,
         *   and a .cpp included by another .cpp is a header for as long as it is being
         *   included. The same file compiled on its own is not, which is why writing the
         *   namespace in an implementation file is the compliant form — and it is what
         *   Rule 6.5.1 recommends doing.
         *
         *   Three things this deliberately does not do, each of which looks like care:
         *
         *   **It does not follow the redeclaration chain.** Every unnamed namespace at
         *   one scope in a unit belongs to a single chain, and the chain crosses the file
         *   boundary: write `namespace { }` in the .cpp above the #include and the
         *   header's node becomes a *redeclaration* of the main file's, so
         *   `getCanonicalDecl()` points into the .cpp and a canonical-keyed detector
         *   reports nothing at all for a header that plainly violates the rule. Measured,
         *   not reasoned. Every written occurrence is reported at its own location
         *   instead, and the repeats are collapsed by the two layers that already exist:
         *   `RuleReporter` per unit, `drop_duplicate_locations` across units — which also
         *   covers a header included twice without a guard.
         *
         *   **It tests the *expansion* location.** `getFileID` on a macro identifier
         *   resolves to the macro's own entry and never to the main file's, so a
         *   namespace opened by a macro expanded in the .cpp would read as though it were
         *   in a header: a false positive on ordinary code.
         *
         *   **It does not filter on `isInline()` or `isImplicit()`.** An inline unnamed
         *   namespace is still unnamed and the language admits it. Clang synthesises no
         *   implicit `NamespaceDecl` — what it makes for an unnamed namespace is an
         *   implicit `UsingDirectiveDecl`, which this method never sees. Nor is
         *   `in_template_instantiation()` wanted: a namespace cannot be declared inside a
         *   class or a function, so the depth is provably zero here.
         *
         *   The message carries nothing derived from the including unit, because it is
         *   part of both dedup keys: vary it per unit and a header stops collapsing to
         *   one finding and reports once per includer instead.
         *
         *   One case is out of reach and is stated rather than worked around: a header
         *   compiled *as* a translation unit is its own main file, so an unnamed
         *   namespace in it is not reported. That is the same blind spot R087 and R333
         *   already have, and reaching it means naming a header in a compilation
         *   database — `-r` walks up only source extensions.
         */
        bool RuleVisitor::VisitNamespaceDecl(clang::NamespaceDecl* space)
        {
            if (space == nullptr)
            {
                return true;
            }

            // R328 (6.0.3) — an inline namespace opened at global scope. Asked here
            // because this is the only visitor a NamespaceDecl reaches; the two rules
            // share the node and nothing else.
            check_global_namespace_declaration(space);

            if (!space->isAnonymousNamespace())
            {
                return true;
            }

            const clang::SourceManager& sources = context.getSourceManager();

            // getBeginLoc is the `namespace` keyword (or the `inline` before it);
            // getLocation would be the opening brace, which can be on the next line. The
            // end of the range is deliberately not touched: it is invalid on an
            // unterminated namespace in a unit whose parse reported errors, and such
            // units are analysed.
            const clang::SourceLocation where = space->getBeginLoc();
            const clang::SourceLocation site  = sources.getExpansionLoc(where);

            if (site.isInvalid() || (sources.getFileID(site) == sources.getMainFileID()))
            {
                return true;
            }

            reporter.report("R397", where,
                            "This is an unnamed namespace in a header. Every translation "
                            "unit that includes the header gets one of its own, so each "
                            "name declared here is a separate entity per including file "
                            "rather than the single shared one it looks like. An "
                            "implementation file is where an unnamed namespace belongs.");

            return true;
        }

        // R328 (6.0.3) — a using-directive written in the global namespace. It is the
        // one construct of the rule that has a node of its own, so it has a visitor of
        // its own; everything the rule decides about it is in
        // check_global_namespace_declaration, above, including the isImplicit() guard
        // that keeps out the directive Clang synthesises for an anonymous namespace.
        bool RuleVisitor::VisitUsingDirectiveDecl(clang::UsingDirectiveDecl* directive)
        {
            if (directive == nullptr)
            {
                return true;
            }

            check_global_namespace_declaration(directive);

            return true;
        }

        /*
         *   R328 · Rule 6.0.3 — a using-declaration at global scope, the third and last
         *   of the rule's clauses.
         *
         *   RuleVisitor already reaches this node: a UsingDecl walks up to VisitNamedDecl,
         *   which chapter 5 overrides, so Rule 5.10.1 has been reading the introduced name
         *   all along. What was missing was one call — a live node, a live rule, and
         *   nothing joining them.
         *
         *   The implicit UsingShadowDecl Clang hangs off every using-declaration is never
         *   traversed (RecursiveASTVisitor skips implicit declarations and RuleVisitor does
         *   not override shouldVisitImplicitCode), so one written declaration reports once
         *   and there is no shadow to filter out.
         */
        bool RuleVisitor::VisitUsingDecl(clang::UsingDecl* declaration)
        {
            if (declaration == nullptr)
            {
                return true;
            }

            check_global_namespace_declaration(declaration);

            return true;
        }

        // R393 · Rule 10.1.2 — the volatile qualifier must be applied only where it means
        // something. On a local variable, a parameter, a return type, a member function
        // or a structured binding, the language permits it and what it is supposed to
        // guarantee is neither well defined nor widely understood. A pointer or reference
        // to a volatile object is the useful form. Several of these uses are deprecated
        // in C++20 and planned for removal.
        void RuleVisitor::check_volatile_use(const clang::DeclaratorDecl* declaration)
        {
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(declaration);
            if ((method != nullptr) && method->getMethodQualifiers().hasVolatile())
            {
                report_once("R393", method->getLocation(),
                            "This member function is volatile-qualified. What that is "
                            "supposed to guarantee is neither well defined nor widely "
                            "understood, and the use is deprecated from C++20.");
                return;
            }

            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            if (function != nullptr)
            {
                if (function->getReturnType().isVolatileQualified())
                {
                    report_once("R393", function->getLocation(),
                                "This function's return type is volatile-qualified, which "
                                "says nothing about the value the caller receives.");
                }
                return;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if ((variable == nullptr) || !variable->getType().isVolatileQualified())
            {
                return;
            }

            const bool parameter = llvm::isa<clang::ParmVarDecl>(variable);
            const bool local     = variable->hasLocalStorage() && !parameter;
            const bool binding   = llvm::isa<clang::DecompositionDecl>(variable);

            if (!parameter && !local && !binding)
            {
                return; // an object at namespace scope is the useful case
            }

            report_once("R393", variable->getLocation(),
                        "The volatile qualifier here applies to a local object, a parameter "
                        "or a structured binding. What it guarantees in those positions is "
                        "not well defined — a pointer or reference to a volatile object is "
                        "the form that means something.");
        }

        // R353 · Rule 7.11.1 — the null pointer constant must be written as nullptr.
        // A literal zero has type int, so it takes part in overload resolution as an
        // integer and the overload chosen need not be the pointer one; NULL is a macro
        // for one of those zeroes and inherits the problem.
        //
        // The conversion is what identifies it: Clang marks the implicit cast from an
        // integer constant to a pointer as NullToPointer, and an explicit nullptr does
        // not produce one.
        void RuleVisitor::check_null_pointer_constant(const clang::CastExpr* cast)
        {
            if (cast->getCastKind() != clang::CK_NullToPointer)
            {
                return;
            }

            const clang::Expr* source = cast->getSubExpr();
            if ((source == nullptr) || source->getType()->isNullPtrType())
            {
                return; // already nullptr
            }

            reporter.report("R353", cast->getBeginLoc(),
                            "This writes the null pointer constant as an integer — the "
                            "literal 0, or the NULL macro that expands to one. A zero of "
                            "integer type takes part in overload resolution as an "
                            "integer, so the function chosen need not be the one taking "
                            "a pointer. Write nullptr.");
        }

        // R464 · MISRA C++:2023 Rule 22.4.1 — only the literal zero may be assigned to
        // errno. Library functions set it to a non-zero value to report a failure, and
        // the program may clear it before such a call; what it must not do is use it as
        // a channel of its own. The value is global and shared, so a project writing
        // into it is overwriting the library's reports and racing with them.
        //
        // MISRA C's Rule 22.8 resembles this and asks something different — that errno
        // be *cleared before* an errno-setting call — so the two are separate detectors.
        void RuleVisitor::check_errno_assignment(const clang::BinaryOperator* op)
        {
            if (!op->isAssignmentOp())
            {
                return;
            }

            const clang::Expr* target = op->getLHS()->IgnoreParenImpCasts();
            if (!names_errno(target))
            {
                return;
            }

            const clang::Expr* value   = op->getRHS()->IgnoreParenImpCasts();
            const auto*        literal = llvm::dyn_cast<clang::IntegerLiteral>(value);
            if ((op->getOpcode() == clang::BO_Assign) && (literal != nullptr) &&
                (literal->getValue() == 0U))
            {
                return; // clearing it, which the rule permits
            }

            reporter.report("R464", op->getOperatorLoc(),
                            "Only the literal zero may be assigned to errno. It is where the "
                            "library reports its failures, so writing anything else into it "
                            "overwrites those reports — and C++ has better ways for a "
                            "project to report its own.");
        }

        // errno is a macro that expands to a modifiable lvalue, typically a dereference
        // of a per-thread pointer, so the *name* is what identifies it: the assignment's
        // left side begins inside an expansion of the macro called errno.
        bool RuleVisitor::names_errno(const clang::Expr* expr) const
        {
            const clang::SourceLocation location = expr->getBeginLoc();
            if (!location.isMacroID())
            {
                return false;
            }

            return clang::Lexer::getImmediateMacroName(location, context.getSourceManager(),
                                                       context.getLangOpts()) == "errno";
        }

        // R391 · Rule 10.0.1 — one declarator per declaration. Where several share a
        // declaration the reader has to distribute the type over them by hand, and a
        // pointer or reference declarator binds to its own name rather than to the
        // list. A structured binding is one declarator however many names it introduces.
        bool RuleVisitor::VisitDeclStmt(clang::DeclStmt* statement)
        {
            // R326 (C++ 6.0.1) — a block scope declaration that reads as something
            // other than what it is. Asked of every declaration statement, including a
            // single one, which is where the most vexing parse lives.
            check_visually_ambiguous_declaration(statement);

            if (statement->isSingleDecl())
            {
                return true;
            }

            std::size_t variables = 0U;
            for (const clang::Decl* declaration : statement->decls())
            {
                if (llvm::isa<clang::VarDecl>(declaration) &&
                    !llvm::isa<clang::DecompositionDecl>(declaration))
                {
                    ++variables;
                }
            }

            if (variables > 1U)
            {
                reporter.report("R391", statement->getBeginLoc(),
                                "This declaration introduces more than one variable. The "
                                "type has to be distributed over the names by hand, and "
                                "a pointer or reference declarator binds to its own name "
                                "rather than to the whole list — declare one at a time.");
            }

            return true;
        }

        // R394 · Rule 10.2.1 and R395 · Rule 10.2.2 — how an enumeration is declared.
        //
        // Without an explicit underlying type an unscoped enumeration takes one the
        // implementation chooses and a scoped one silently takes int, so the width
        // available for arithmetic on the enumerators is not visible where they are
        // declared. The rule excepts an enumeration whose enumerators all take their
        // default values, which is the "set of symbolic names" case rather than the
        // "small integers" one.
        //
        // An unscoped enumeration additionally injects its enumerators into the
        // surrounding scope and converts to an integer unasked; declared as a class
        // member it is outside that rule, since any hiding it causes is reported by the
        // rule on hidden names and the idiom predates scoped enumerations.
        void RuleVisitor::check_cpp_enum_declaration(const clang::EnumDecl* declaration)
        {
            if (!declaration->isCompleteDefinition())
            {
                return;
            }

            if (!declaration->isFixed() && !all_enumerators_are_default(declaration))
            {
                reporter.report("R394", declaration->getLocation(),
                                "This enumeration has no explicit underlying type, so the "
                                "width available for arithmetic on its enumerators is "
                                "chosen by the implementation — and for a scoped "
                                "enumeration is silently int. State the type after the "
                                "name.");
            }

            if (!declaration->isScoped() &&
                !llvm::isa<clang::CXXRecordDecl>(declaration->getDeclContext()))
            {
                reporter.report("R395", declaration->getLocation(),
                                "This is an unscoped enumeration: its enumerators are "
                                "injected into the surrounding scope, where they can hide "
                                "a name declared further out, and they convert to "
                                "integers unasked. Declare it as an enum class.");
            }
        }

        // Whether every enumerator takes the value the language would give it — the
        // exception to the explicit-underlying-type rule, and the case where the
        // enumeration is a set of names rather than a set of numbers.
        bool RuleVisitor::all_enumerators_are_default(const clang::EnumDecl* declaration)
        {
            for (const clang::EnumConstantDecl* constant : declaration->enumerators())
            {
                if (constant->getInitExpr() != nullptr)
                {
                    return false;
                }
            }

            return true;
        }

        // R399 · Rule 11.3.1 — a variable of array type. A C-style array has no value
        // semantics and its length lives outside its type, so nothing can check an
        // index against it once it has decayed. An array of const character type
        // initialized from a string literal is permitted: the terminator carries the
        // length and the storage cannot be written.
        void RuleVisitor::check_array_variable(const clang::VarDecl* variable)
        {
            const clang::Type* type = variable->getType().getTypePtrOrNull();
            if ((type == nullptr) || !type->isArrayType())
            {
                return;
            }

            if (llvm::isa<clang::ParmVarDecl>(variable))
            {
                return; // a parameter of array type is a pointer, not an array variable
            }

            const clang::QualType element =
                context.getAsArrayType(variable->getType())->getElementType();
            if (element.isConstQualified() && element->isCharType() &&
                (variable->getInit() != nullptr) &&
                llvm::isa<clang::StringLiteral>(variable->getInit()->IgnoreParenImpCasts()))
            {
                return; // const char array from a string literal
            }

            reporter.report("R399", variable->getLocation(),
                            "This declares a variable of array type. Its length is not "
                            "part of what gets passed on — the array decays to a pointer "
                            "and nothing can check an index against it — and it cannot be "
                            "assigned or returned. std::array carries both the elements "
                            "and the size.");
        }

        // R414 · Rule 14.1.1 — a class either maintains an invariant, in which case its
        // data is private and its behaviour is the interface, or it groups values, in
        // which case the data is public and the type is simple. Holding both designs in
        // mind at once is what a mixture asks of a reader. Protected data is the worst
        // case of all: every derived class may reach it directly, and with it the
        // invariant the base established.
        void RuleVisitor::check_member_access_uniformity(const clang::CXXRecordDecl* record)
        {
            bool has_public  = false;
            bool has_private = false;

            for (const clang::FieldDecl* field : record->fields())
            {
                switch (field->getAccess())
                {
                case clang::AS_public:
                    has_public = true;
                    break;
                case clang::AS_private:
                case clang::AS_protected:
                    has_private = true;
                    break;
                default:
                    break;
                }
            }

            if (has_public && has_private)
            {
                reporter.report("R414", record->getLocation(),
                                "This class has both public and non-public data members. "
                                "A class either keeps its state private and exposes "
                                "behaviour, or groups values and exposes them — a mixture "
                                "asks a reader to hold both designs in mind at once.");
            }
        }

        // R419 · Rule 15.1.3 — a converting constructor or a conversion operator that is
        // not explicit lets the compiler convert wherever it sees fit: in argument
        // passing, in initialization, in a comparison. Marked explicit, the conversion
        // is still available where it is asked for by name. Copy and move constructors
        // are outside the rule.
        void RuleVisitor::check_implicit_conversion_member(const clang::FunctionDecl* function)
        {
            if (const auto* conversion = llvm::dyn_cast<clang::CXXConversionDecl>(function))
            {
                if (!conversion->isExplicit())
                {
                    reporter.report("R419", conversion->getLocation(),
                                    "This conversion operator is not explicit, so the "
                                    "compiler will apply it on its own wherever the "
                                    "target type is wanted — at places where nothing in "
                                    "the source says a conversion happens.");
                }
                return;
            }

            const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function);
            if (constructor == nullptr)
            {
                return;
            }

            if (constructor->isCopyOrMoveConstructor() || constructor->isExplicit())
            {
                return;
            }

            if (!constructor->isConvertingConstructor(false))
            {
                return; // cannot be called with a single argument
            }

            reporter.report("R419", constructor->getLocation(),
                            "This constructor can be called with one argument and is not "
                            "explicit, so it doubles as an implicit conversion: the "
                            "compiler will build this type from that one wherever it is "
                            "convenient, with nothing at those places saying so.");
        }

        // R342 · MISRA C++:2023 Rule 6.8.2 — a function must not hand back a reference
        // or a pointer to one of its own automatic objects. The object is destroyed as
        // the function returns, so the caller receives an address into storage that no
        // longer holds anything, and the first use of it is undefined.
        //
        // Mandatory, and — unusually for a lifetime question — Decidable. The standard
        // says why: this rule and Rule 6.8.3 are the two *syntactic* slices of the
        // lifetime problem, deliberately narrow so that a tool can settle them, with
        // everything else left to the undecidable Rule 6.8.1. So the walk stops where
        // the syntax stops: the standard's own example marks a local pointer variable
        // loaded with an address and then returned compliant *with this rule*, because
        // following a pointer's value is the analysis this rule was carved out to avoid.
        //
        // Four shapes, all from the amplification:
        //
        //   1. the address of a local, '&x', std::addressof, or an array that decays;
        //   2. a reference to a local, returned from a function whose return type is a
        //      reference — which C cannot express and which writes no '&' at all;
        //   3. a by-value parameter, an automatic object like any other; and
        //   4. a returned lambda that captures a local by reference or captures its
        //      address, since the closure outlives the frame the capture points into.
        //
        // The first two are asked of the value as written, through whatever hands the same
        // storage on unchanged (frame_objects_returned): a cast to another pointer or
        // reference to it, std::move and std::forward, which are such a cast, the right
        // operand of a comma, a constant that moves the address to another element of the
        // array it points into and an amount that cannot be computed, read as the
        // subscript it spells, what an address of the frame leads to, a structured binding
        // into a copy of a structure or an array the function made, and a conditional
        // either arm of which is such an object -- on the executions that choose that arm
        // the function hands back its own object, and the finding says so. The fourth
        // reads each capture's initializer the same way (check_returned_lambda).
        //
        // A throw counts as a return unless this function catches it, which the
        // traversal answers with try_block_depth, counted per function.
        void RuleVisitor::check_returned_local(const clang::Expr*    value,
                                               clang::SourceLocation location, bool thrown)
        {
            std::vector<const clang::NamedDecl*> objects;
            bool                                 every = true;

            if (!analysing_cpp() || (value == nullptr))
            {
                return;
            }

            check_returned_lambda(value, location);

            // The pointer half: a value that still carries an address (is_address_value),
            // so that the address of a local converted to bool -- which hands the caller
            // a truth value, not an address -- is not reported (it was until 2026-10-22).
            if (frame_objects_returned(value, true, objects, every))
            {
                reporter.report("R342", location,
                                returned_locals_message(objects, false, thrown, every));
                return;
            }

            if (thrown)
            {
                return; // a throw carries a value; only its address form is in scope
            }

            // The reference half. There is no operator to look for — the expression is
            // the object itself — so what separates it from an ordinary return by value
            // is the function's declared return type, which is why the traversal carries
            // a stack of them.
            const clang::QualType returned = current_return_type();
            if (returned.isNull() || !returned->isReferenceType())
            {
                return;
            }

            if (frame_objects_returned(value, false, objects, every))
            {
                reporter.report("R342", location,
                                returned_locals_message(objects, true, false, every));
            }
        }

        namespace
        {
            constexpr uint32_t kReturnedWalk = 64U;

            // The largest constant an address is moved by that the walk follows; a larger
            // one could not stay within any object, and this keeps the sum of a chain of
            // them clear of overflow.
            constexpr int64_t kOffsetLimit = static_cast<int64_t>(1) << 40;

            // What the walk found: each object of the frame the value may be, and whether
            // a conditional on the way has an arm that is none of them -- a static, the
            // caller's object, a null pointer -- so that the frame's object is handed back
            // only on the executions that choose it.
            struct FrameObjects
            {
                std::vector<const clang::NamedDecl*> found;
                bool                                 partly = false;
            };

            bool frame_address_of(clang::ASTContext& context, const clang::Expr* expr,
                                  FrameObjects& objects, uint32_t depth,
                                  const clang::NamedDecl* named, int64_t moved, bool moving);

            // A cast that hands on a pointer to the same storage as its operand: to
            // another pointer type, to a base or a derived class, adding or removing a
            // qualifier. Not a dynamic_cast, which may yield a null pointer, and not a
            // trip through an integer or to bool, which leaves no pointer to hand back.
            bool keeps_address(const clang::CastExpr* cast)
            {
                const clang::QualType type = cast->getType();

                switch (cast->getCastKind())
                {
                case clang::CK_NoOp:
                case clang::CK_BitCast:
                case clang::CK_DerivedToBase:
                case clang::CK_UncheckedDerivedToBase:
                case clang::CK_BaseToDerived:
                case clang::CK_AddressSpaceConversion:
                    return !type.isNull() && type->isPointerType();
                default:
                    return false;
                }
            }

            // A cast whose result is the same object as its operand, as an lvalue or an
            // xvalue: 'static_cast< T && >( x )', 'static_cast< Base & >( d )',
            // 'const_cast', 'reinterpret_cast' to a reference. A cast that makes a value
            // makes a temporary, which is not the frame's object.
            bool keeps_object(const clang::CastExpr* cast)
            {
                const clang::Expr* operand = cast->getSubExpr();

                if ((operand == nullptr) || !cast->isGLValue() || !operand->isGLValue())
                {
                    return false;
                }

                switch (cast->getCastKind())
                {
                case clang::CK_NoOp:
                case clang::CK_DerivedToBase:
                case clang::CK_UncheckedDerivedToBase:
                case clang::CK_BaseToDerived:
                case clang::CK_LValueBitCast:
                case clang::CK_AddressSpaceConversion:
                    return true;
                default:
                    return false;
                }
            }

            // Adds to 'moved' the constant number of elements an integer added to or
            // subtracted from an address moves it by. False where the integer is not a
            // constant this build can compute, or is too large to stay within any object.
            bool add_constant_offset(clang::ASTContext& context, const clang::Expr* integer,
                                     bool subtracted, int64_t& moved)
            {
                const std::optional<llvm::APSInt> value = const_value(integer, context);
                std::optional<int64_t>            step;

                if (!value.has_value())
                {
                    return false;
                }

                step = value->tryExtValue();
                if (!step.has_value() || (*step > kOffsetLimit) || (*step < -kOffsetLimit))
                {
                    return false;
                }

                moved += subtracted ? -*step : *step;
                return true;
            }

            // Whether an address 'moved' elements on from the first element of an array
            // still points to one of its elements -- not before the first, and not at or
            // past the end, which points to no element (C++17 [basic.compound]/3).
            bool stays_within(clang::ASTContext& context, clang::QualType array, int64_t moved)
            {
                const clang::ConstantArrayType* sized =
                    array.isNull() ? nullptr : context.getAsConstantArrayType(array);

                return (sized != nullptr) && (moved >= 0) &&
                       (static_cast<uint64_t>(moved) < sized->getZExtSize());
            }

            bool frame_object_of(clang::ASTContext& context, const clang::Expr* expr,
                                 FrameObjects& objects, uint32_t depth,
                                 const clang::NamedDecl* named);

            // One arm of a conditional, walked as the conditional is: as a pointer value
            // ('address') or as the object a glvalue designates.
            bool frame_arm(clang::ASTContext& context, const clang::Expr* arm,
                           FrameObjects& objects, uint32_t depth, bool address)
            {
                return address
                           ? frame_address_of(context, arm, objects, depth, nullptr, 0, false)
                           : frame_object_of(context, arm, objects, depth, nullptr);
            }

            // A conditional: true where either arm is an object of the frame, both arms
            // being walked so that every one is named. An arm that is none marks the value
            // as handed back only where the other is chosen -- on some execution the
            // function still hands back its own object, which is what Rule 6.8.2 forbids
            // (until then only a conditional every arm of which was the frame's was
            // reported). A condition with a value this build can compute chooses one arm
            // on every execution, so only that arm is walked: the other is handed back on
            // none.
            bool some_arm_is_frame_object(clang::ASTContext&                context,
                                          const clang::ConditionalOperator* select,
                                          FrameObjects& objects, uint32_t depth, bool address)
            {
                bool decided      = false;
                bool chosen_true  = false;
                bool chosen_false = false;

                if (const_bool(select->getCond(), decided, context))
                {
                    return frame_arm(context,
                                     decided ? select->getTrueExpr() : select->getFalseExpr(),
                                     objects, depth, address);
                }

                chosen_true =
                    frame_arm(context, select->getTrueExpr(), objects, depth, address);
                chosen_false =
                    frame_arm(context, select->getFalseExpr(), objects, depth, address);

                if (chosen_true != chosen_false)
                {
                    objects.partly = true;
                }

                return chosen_true || chosen_false;
            }

            // std::move and std::forward of one argument, which C++17 [forward] defines
            // as 'static_cast< T && >' of it -- or, for forward< T & >, its lvalue: the
            // same object, an xvalue or an lvalue, as a cast that keeps the object is.
            bool hands_on_its_argument(const clang::CallExpr* call)
            {
                return call->isGLValue() && (call->getNumArgs() == 1U) &&
                       (RuleVisitor::names_std_function(call, "move") ||
                        RuleVisitor::names_std_function(call, "forward"));
            }

            // The object of the frame an lvalue or xvalue designates: a local or a
            // by-value parameter named, a member or an element of one, the object a frame
            // address leads to ('*&x', '( &s )->m', '( &x )[ 0 ]'), a structured binding
            // into a copy the function made, through a cast that keeps the object, through
            // std::move and std::forward, which are such a cast (since 2026-10-22), and the
            // right operand of a comma; for a conditional, either arm
            // (some_arm_is_frame_object). A member that is a reference, or a static member
            // named through an object, designates storage the object does not hold; a variable
            // a lambda captures belongs to the function around it, or to the closure, never to
            // the lambda's own frame; and nothing that depends on a template parameter is asked
            // -- 'T x' is a reference where T is one -- the instantiations, and a generic
            // lambda's specializations (check_returned_locals_in), answering. A reference
            // variable designates what it was bound to, so a forwarding reference or a
            // reference parameter handed on by std::forward or std::move is not the frame's. An
            // element whose index is a constant outside the array is no element of it, and
            // is not asked.
            //
            // 'named' is the structured binding the walk came through, if any: the name the
            // finding gives the object.
            bool frame_object_of(clang::ASTContext& context, const clang::Expr* expr,
                                 FrameObjects& objects, uint32_t depth,
                                 const clang::NamedDecl* named)
            {
                const clang::Expr*        current   = expr;
                const clang::FieldDecl*   field     = nullptr;
                const clang::DeclRefExpr* reference = nullptr;
                const clang::VarDecl*     variable  = nullptr;
                const clang::CallExpr*    call      = nullptr;
                clang::QualType           declared;
                int64_t                   index = 0;

                for (; (current != nullptr) && (depth < kReturnedWalk); ++depth)
                {
                    current = current->IgnoreParens();

                    if (current->isTypeDependent() || current->isValueDependent())
                    {
                        return false;
                    }

                    if (const auto* full = llvm::dyn_cast<clang::FullExpr>(current))
                    {
                        current = full->getSubExpr();
                        continue;
                    }

                    if (const auto* select =
                            llvm::dyn_cast<clang::ConditionalOperator>(current))
                    {
                        return (named == nullptr) && select->isGLValue() &&
                               some_arm_is_frame_object(context, select, objects, depth + 1U,
                                                        false);
                    }

                    if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(current))
                    {
                        if ((op->getOpcode() != clang::BO_Comma) || !op->isGLValue())
                        {
                            return false;
                        }

                        current = op->getRHS();
                        continue;
                    }

                    if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(current))
                    {
                        return (named == nullptr) && (op->getOpcode() == clang::UO_Deref) &&
                               frame_address_of(context, op->getSubExpr(), objects, depth + 1U,
                                                nullptr, 0, false);
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(current))
                    {
                        if (!keeps_object(cast))
                        {
                            return false;
                        }

                        current = cast->getSubExpr();
                        continue;
                    }

                    // 'std::move ( x )' is 'static_cast< T && >( x )' by definition, and
                    // was R341's until 2026-10-22, read as a call.
                    call = llvm::dyn_cast<clang::CallExpr>(current);
                    if (call != nullptr)
                    {
                        if (!hands_on_its_argument(call))
                        {
                            return false;
                        }

                        current = call->getArg(0U);
                        continue;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(current))
                    {
                        field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());

                        if ((field == nullptr) || field->getType()->isReferenceType())
                        {
                            return false;
                        }

                        if (member->isArrow())
                        {
                            return (named == nullptr) &&
                                   frame_address_of(context, member->getBase(), objects,
                                                    depth + 1U, nullptr, 0, false);
                        }

                        current = member->getBase();
                        continue;
                    }

                    // An element: of an array of the frame, which decays, or of what a frame
                    // address leads to. A pointer variable's 'p[ i ]' reaches what p points
                    // at, whose lifetime is not this frame's. 'a[ k ]' is '*( a + k )', so a
                    // constant index is held to the array as an address moved by it is; an
                    // index this build cannot compute is taken to name an element, as R342
                    // has always read '&a[ i ]'.
                    if (const auto* element =
                            llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                    {
                        index = 0;

                        if (add_constant_offset(context, element->getIdx(), false, index))
                        {
                            return frame_address_of(context, element->getBase(), objects,
                                                    depth + 1U, named, index, true);
                        }

                        return frame_address_of(context, element->getBase(), objects,
                                                depth + 1U, named, 0, false);
                    }

                    reference = llvm::dyn_cast<clang::DeclRefExpr>(current);
                    if ((reference == nullptr) ||
                        reference->refersToEnclosingVariableOrCapture())
                    {
                        return false;
                    }

                    // A structured binding names a part of the object it decomposes, which
                    // is the frame's where that object is a copy the function made.
                    if (const auto* binding =
                            llvm::dyn_cast<clang::BindingDecl>(reference->getDecl()))
                    {
                        if ((named != nullptr) || !binding->getDeclName().isIdentifier())
                        {
                            return false;
                        }

                        named   = binding;
                        current = binding->getBinding();
                        continue;
                    }

                    variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                    if ((variable == nullptr) || variable->isInitCapture())
                    {
                        return false;
                    }

                    if (named == nullptr)
                    {
                        if (!variable->getDeclName().isIdentifier())
                        {
                            return false;
                        }

                        named = variable;
                    }

                    declared = variable->getType();
                    if (declared.isNull() || declared->isReferenceType() ||
                        declared->isDependentType() ||
                        !RuleVisitor::has_automatic_storage(variable))
                    {
                        return false;
                    }

                    if (std::find(objects.found.begin(), objects.found.end(), named) ==
                        objects.found.end())
                    {
                        objects.found.push_back(named);
                    }

                    return true;
                }

                return false;
            }

            // The objects of the frame a pointer value addresses: '&x', std::addressof, an
            // array that decays, through a cast that keeps the address and the right
            // operand of a comma; for a conditional, either arm (some_arm_is_frame_object).
            // An address moved by adding or subtracting a constant is followed only where
            // it still points to an element of the array that decayed to it, '&a[ j ]'
            // counting from a's first element -- or, for any other '&x', not moved at all:
            // one at or past the end, or before the start, points to no object of the
            // frame. An amount this build cannot compute is read as a subscript it cannot
            // compute is: 'a + i' and 'a - i' are '&a[ i ]' and '&a[ -i ]', which R342 has
            // always reported, so they are followed as that spelling is -- unmoved by
            // anything the walk came through, and not after a constant move, as '&a[ i ] +
            // 1' is not (until then neither was asked).
            //
            // 'moved' is the number of elements the arithmetic the walk came through moves
            // the address by, and 'moving' whether there was any.
            bool frame_address_of(clang::ASTContext& context, const clang::Expr* expr,
                                  FrameObjects& objects, uint32_t depth,
                                  const clang::NamedDecl* named, int64_t moved, bool moving)
            {
                const clang::Expr*               current = expr;
                const clang::Expr*               pointer = nullptr;
                const clang::Expr*               integer = nullptr;
                const clang::CallExpr*           call    = nullptr;
                const clang::ArraySubscriptExpr* element = nullptr;
                clang::QualType                  left;
                clang::QualType                  right;

                for (; (current != nullptr) && (depth < kReturnedWalk); ++depth)
                {
                    current = current->IgnoreParens();

                    if (current->isTypeDependent() || current->isValueDependent())
                    {
                        return false;
                    }

                    if (const auto* full = llvm::dyn_cast<clang::FullExpr>(current))
                    {
                        current = full->getSubExpr();
                        continue;
                    }

                    if (const auto* select =
                            llvm::dyn_cast<clang::ConditionalOperator>(current))
                    {
                        return (named == nullptr) && !moving &&
                               some_arm_is_frame_object(context, select, objects, depth + 1U,
                                                        true);
                    }

                    if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(current))
                    {
                        if (op->getOpcode() == clang::BO_Comma)
                        {
                            current = op->getRHS();
                            continue;
                        }

                        if ((op->getOpcode() != clang::BO_Add) &&
                            (op->getOpcode() != clang::BO_Sub))
                        {
                            return false;
                        }

                        // 'a + k', 'k + a' and 'a - k': which operand is the address.
                        left    = op->getLHS()->getType();
                        right   = op->getRHS()->getType();
                        pointer = nullptr;
                        integer = nullptr;

                        if (!left.isNull() && left->isPointerType() && !right.isNull() &&
                            right->isIntegralOrUnscopedEnumerationType())
                        {
                            pointer = op->getLHS();
                            integer = op->getRHS();
                        }
                        else if ((op->getOpcode() == clang::BO_Add) && !right.isNull() &&
                                 right->isPointerType() && !left.isNull() &&
                                 left->isIntegralOrUnscopedEnumerationType())
                        {
                            pointer = op->getRHS();
                            integer = op->getLHS();
                        }

                        if (pointer == nullptr)
                        {
                            return false;
                        }

                        // An amount this build cannot compute: the spelling of '&p[ i ]'.
                        if (!const_value(integer, context).has_value())
                        {
                            if (moved != 0)
                            {
                                return false;
                            }

                            moving  = false;
                            current = pointer;
                            continue;
                        }

                        if (!add_constant_offset(context, integer,
                                                 op->getOpcode() == clang::BO_Sub, moved))
                        {
                            return false;
                        }

                        moving  = true;
                        current = pointer;
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(current))
                    {
                        if (cast->getCastKind() == clang::CK_ArrayToPointerDecay)
                        {
                            return (!moving ||
                                    stays_within(context, cast->getSubExpr()->getType(),
                                                 moved)) &&
                                   frame_object_of(context, cast->getSubExpr(), objects,
                                                   depth + 1U, named);
                        }

                        // A cast that changes what the address points to changes the
                        // size of the elements the arithmetic counted.
                        if (!keeps_address(cast) ||
                            (moving && (cast->getCastKind() != clang::CK_NoOp)))
                        {
                            return false;
                        }

                        current = cast->getSubExpr();
                        continue;
                    }

                    if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(current))
                    {
                        // '&a[ j ] + k' is 'a + ( j + k )'.
                        element = (moving && (op->getOpcode() == clang::UO_AddrOf))
                                      ? llvm::dyn_cast<clang::ArraySubscriptExpr>(
                                            op->getSubExpr()->IgnoreParens())
                                      : nullptr;
                        if ((element != nullptr) &&
                            add_constant_offset(context, element->getIdx(), false, moved))
                        {
                            current = element->getBase();
                            continue;
                        }

                        return (named == nullptr) && (moved == 0) &&
                               (op->getOpcode() == clang::UO_AddrOf) &&
                               frame_object_of(context, op->getSubExpr(), objects, depth + 1U,
                                               nullptr);
                    }

                    // std::addressof is '&' that no overloaded operator can intercept.
                    call = llvm::dyn_cast<clang::CallExpr>(current);

                    return (named == nullptr) && (moved == 0) && (call != nullptr) &&
                           (call->getNumArgs() == 1U) &&
                           RuleVisitor::names_std_function(call, "addressof") &&
                           frame_object_of(context, call->getArg(0U), objects, depth + 1U,
                                           nullptr);
                }

                return false;
            }
        } // namespace

        // Rule 6.8.2's own syntax, and the one predicate both R342 and R341 read, so that
        // the returns are divided between the two exactly: R342 reports every one this
        // answers yes to, and R341 leaves every one of them alone (rules_cpp_lifetime.cpp).
        // A pointer value is asked only where it still carries an address
        // (is_address_value) -- the address of a local converted to bool does not, which
        // C's Rule 18.6 asks the same way; the walk below follows only what keeps a pointer
        // type, so an '_Atomic' pointer is not followed here, as it was not before -- and a
        // reference value only where it designates the frame's object itself, never a
        // temporary made from it: in 'const int64_t & f() { int32_t x; return x; }' the
        // caller is handed a converted copy, which Rule 6.8.1 covers. A conditional is the
        // frame's where either arm is, and 'every' says whether each arm is.
        bool RuleVisitor::frame_objects_returned(const clang::Expr* value, bool address,
                                                 std::vector<const clang::NamedDecl*>& objects,
                                                 bool& every) const
        {
            FrameObjects walked;
            bool         found = false;

            objects.clear();
            every = true;

            if (value == nullptr)
            {
                return false;
            }

            if (address)
            {
                found = is_address_value(value) &&
                        frame_address_of(context, value, walked, 0U, nullptr, 0, false);
            }
            else
            {
                found = frame_object_of(context, value, walked, 0U, nullptr);
            }

            if (!found || walked.found.empty())
            {
                return false;
            }

            objects = walked.found;
            every   = !walked.partly;
            return true;
        }

        namespace
        {
            // A value that leaves a function: what a return hands back, or what a throw
            // carries out of it.
            struct LeavingValue
            {
                const clang::Expr*    value  = nullptr;
                clang::SourceLocation where  = {};
                bool                  thrown = false;
            };

            // The returns of one body, and the throws no try block of the body encloses
            // -- the ones R342 counts as returns, as the traversal's try_block_depth does.
            // A lambda's body and a local class's members are functions of their own.
            class LeavingValues : public clang::RecursiveASTVisitor<LeavingValues>
            {
            public:
                std::vector<LeavingValue> leaving;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool TraverseCXXTryStmt(clang::CXXTryStmt* statement)
                {
                    uint32_t index   = 0U;
                    bool     proceed = true;

                    ++tries;
                    proceed = TraverseStmt(statement->getTryBlock());
                    --tries;

                    for (index = 0U; proceed && (index < statement->getNumHandlers()); ++index)
                    {
                        proceed = TraverseStmt(statement->getHandler(index));
                    }

                    return proceed;
                }

                bool VisitReturnStmt(clang::ReturnStmt* statement)
                {
                    leaving.push_back(LeavingValue{ statement->getRetValue(),
                                                    statement->getBeginLoc(), false });
                    return true;
                }

                bool VisitCXXThrowExpr(clang::CXXThrowExpr* expr)
                {
                    if ((tries == 0U) && (expr->getSubExpr() != nullptr))
                    {
                        leaving.push_back(
                            LeavingValue{ expr->getSubExpr(), expr->getBeginLoc(), true });
                    }
                    return true;
                }

            private:
                uint32_t tries = 0U;
            };
        } // namespace

        // R342 asked of a body the traversal never enters: a generic lambda's
        // specialization, implicit code whose returns no VisitReturnStmt sees. Its
        // pattern answers nothing that depends on the lambda's parameters
        // (frame_object_of), so each specialization is asked here, under its own
        // return type -- 'auto v' is a copy where the call deduced it, and a reference
        // where one was named.
        void RuleVisitor::check_returned_locals_in(const clang::FunctionDecl* function,
                                                   const clang::Stmt*         body)
        {
            LeavingValues values;

            if ((function == nullptr) || (body == nullptr))
            {
                return;
            }

            static_cast<void>(values.TraverseStmt(const_cast<clang::Stmt*>(body)));

            return_types.push_back(function->getReturnType());

            for (const LeavingValue& each : values.leaving)
            {
                check_returned_local(each.value, each.where, each.thrown);
            }

            return_types.pop_back();
        }

        // The lambda half. A closure that captures a local by reference, or that stores
        // its address in an init-capture, carries that address out of the frame exactly
        // as returning it would — and reads as ordinary code, since neither '&' nor a
        // pointer type need appear at the return.
        //
        // What a capture holds is read off its initializer, which the lambda's
        // introducer evaluates in the function returning it, by the walk a returned
        // value takes (frame_objects_returned): a capture by reference refers to the
        // object its initializer designates, and an init-capture by copy holds the
        // address its initializer computes. So a reference captured by reference --
        // 'int32_t & r' as '[&r]', '[&]' naming it, '[&v = *p]', '[&self = *this]' --
        // refers to the object the reference is bound to, which is the caller's or
        // nobody's frame (C++17 [expr.prim.lambda.capture]/12, and the guideline's own
        // reference parameter, which it does not apply to); and in a lambda returned
        // from another lambda, a variable the outer one captured -- the enclosing
        // function's object, or a member of the outer closure -- and an init-capture of
        // the outer one are not the outer one's frame. All of them were reported until
        // 2026-10-22.
        void RuleVisitor::check_returned_lambda(const clang::Expr*    value,
                                                clang::SourceLocation location)
        {
            const clang::LambdaExpr* lambda = returned_lambda(value);
            if (lambda == nullptr)
            {
                return;
            }

            clang::LambdaExpr::const_capture_init_iterator initializer =
                lambda->capture_init_begin();
            std::vector<const clang::NamedDecl*> objects;
            const clang::Expr*                   init         = nullptr;
            bool                                 by_reference = false;
            bool                                 every        = true;

            for (const clang::LambdaCapture& capture : lambda->captures())
            {
                if (initializer == lambda->capture_init_end())
                {
                    break;
                }

                init = *initializer;
                ++initializer;

                if (!capture.capturesVariable() || (init == nullptr))
                {
                    continue; // 'this', '*this' and a variable-length array's bound
                }

                // A capture by reference hands out the object its initializer designates;
                // one by copy, of which only an init-capture can hold an address, the
                // address its initializer computes.
                by_reference = capture.getCaptureKind() == clang::LCK_ByRef;
                if (frame_objects_returned(init, !by_reference, objects, every))
                {
                    reporter.report(
                        "R342", location,
                        returned_locals_message(objects, by_reference, false, every));
                }
            }
        }

        // The lambda a return statement hands back, or nullptr. Only a lambda returned
        // directly counts: the rule is about returning a closure, and one passed to a
        // function on the way out is that function's business rather than this one's.
        const clang::LambdaExpr* RuleVisitor::returned_lambda(const clang::Expr* value)
        {
            const clang::Expr* current = value;

            for (;;)
            {
                if (current == nullptr)
                {
                    return nullptr;
                }

                current = current->IgnoreParenImpCasts();

                if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(current))
                {
                    current = cleanups->getSubExpr();
                    continue;
                }

                if (const auto* temporary =
                        llvm::dyn_cast<clang::CXXBindTemporaryExpr>(current))
                {
                    current = temporary->getSubExpr();
                    continue;
                }

                // The closure is copied into the return slot, so a copy constructor can
                // stand between the return and the lambda that fed it.
                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(current))
                {
                    if (construct->getNumArgs() != 1U)
                    {
                        return nullptr;
                    }

                    current = construct->getArg(0);
                    continue;
                }

                return llvm::dyn_cast<clang::LambdaExpr>(current);
            }
        }

        // Whether a declaration is an object this function's frame owns — a local or a
        // by-value parameter, which the amplification names explicitly.
        //
        // Static and thread-local objects are excluded because their storage outlives
        // the call: the rule says automatic storage duration and means it. Note this is
        // narrower than MISRA C Rule 18.6, which asks about any object that ceases to
        // exist and so counts a thread-local one too.
        bool RuleVisitor::has_automatic_storage(const clang::VarDecl* variable)
        {
            if (variable == nullptr)
            {
                return false;
            }

            return variable->hasLocalStorage() &&
                   (variable->getTLSKind() == clang::VarDecl::TLS_None);
        }

        clang::QualType RuleVisitor::current_return_type() const
        {
            return return_types.empty() ? clang::QualType() : return_types.back();
        }

        std::string RuleVisitor::returned_local_message(llvm::StringRef name, bool reference,
                                                        bool thrown)
        {
            return std::string("This ") + (thrown ? "throws" : "returns") + " a " +
                   (reference ? "reference to" : "pointer to") + " '" + name.str() +
                   "', which this function's own frame owns. The object is destroyed as "
                   "the function returns, so what the caller receives addresses storage "
                   "that no longer holds anything, and the first use of it is undefined.";
        }

        // The message for a value that may be any of several of the frame's objects -- a
        // conditional over two locals. One object, every arm the frame's, is the message
        // above, word for word. Where an arm is not the frame's -- 'c ? &local: nullptr'
        // -- the finding says that the frame's object is handed back on the executions
        // that choose it.
        std::string RuleVisitor::returned_locals_message(
            const std::vector<const clang::NamedDecl*>& objects, bool reference, bool thrown,
            bool every)
        {
            const std::string kind = std::string("This ") + (thrown ? "throws" : "returns") +
                                     " a " + (reference ? "reference to" : "pointer to") + " '";
            std::string       names;
            size_t            index = 0U;

            if ((objects.size() == 1U) && every)
            {
                return returned_local_message(objects.front()->getName(), reference, thrown);
            }

            for (index = 0U; index < objects.size(); ++index)
            {
                if (index > 0U)
                {
                    names += ((index + 1U) == objects.size()) ? "' or to '" : "', to '";
                }
                names += objects[index]->getName().str();
            }

            if (every)
            {
                return kind + names +
                       "', whichever is chosen, and this function's own frame owns each of "
                       "them. Every one is destroyed as the function returns, so what the "
                       "caller receives addresses storage that no longer holds anything, and "
                       "the first use of it is undefined.";
            }

            if (objects.size() == 1U)
            {
                return kind + names +
                       "' wherever the conditional chooses it, and this function's own frame "
                       "owns it. The object is destroyed as the function returns, so on those "
                       "executions what the caller receives addresses storage that no longer "
                       "holds anything, and the first use of it is undefined.";
            }

            return kind + names +
                   "' wherever the conditional chooses one of them, and this function's own "
                   "frame owns each of them. Every one is destroyed as the function returns, "
                   "so on those executions what the caller receives addresses storage that no "
                   "longer holds anything, and the first use of it is undefined.";
        }

        // R326 · MISRA C++:2023 Rule 6.0.1 — a block scope declaration must not be
        // visually ambiguous. Two shapes are, and both come from the same place: a
        // function declaration and an object definition initialized with parentheses
        // are hard to tell apart by eye, and the grammar resolves the ambiguity in the
        // way the reader usually did not mean.
        //
        //   'A a1();' looks like an object built with no constructor arguments. It is a
        //   declaration of a *function* a1 returning A and taking none — the most vexing
        //   parse, and it compiles silently, so nothing but a later use says otherwise.
        //
        //   'int32_t ( j );' looks like the construction of a temporary from j. It
        //   declares an object called j, using parentheses the grammar allows around a
        //   declarator and nobody writes on purpose.
        //
        // Lambdas are outside the rule and need no code for it: a lambda is an object of
        // closure type, not a function declaration, so it never reaches the first test.
        //
        // Braces avoid the whole problem, which is what the rule's own note recommends.
        void RuleVisitor::check_visually_ambiguous_declaration(const clang::DeclStmt* statement)
        {
            if (!analysing_cpp())
            {
                return;
            }

            for (const clang::Decl* declaration : statement->decls())
            {
                if (llvm::isa<clang::FunctionDecl>(declaration))
                {
                    reporter.report("R326", declaration->getBeginLoc(),
                                    "This declares a function inside a block. Written with "
                                    "parentheses it is barely distinguishable from the "
                                    "definition of an object — the grammar reads it as a "
                                    "function and compiles it silently. Declare functions "
                                    "at namespace scope, and initialize objects with "
                                    "braces.");
                    continue;
                }

                if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                {
                    if (has_parenthesised_declarator(variable))
                    {
                        reporter.report("R326", variable->getLocation(),
                                        "The name in this declaration is wrapped in "
                                        "parentheses the grammar allows but nothing needs. "
                                        "It reads as the construction of a temporary from "
                                        "something already declared, and is in fact a "
                                        "declaration of that name.");
                    }
                }
            }
        }

        // Whether a declarator's name is surrounded by redundant parentheses.
        //
        // Nothing in the tree records them as such — the type is the same either way and
        // the name is the same name — so the question is answered from the source. The
        // tell is where the *type's* source range ends: with parentheses it runs past
        // the name, because the parenthesised declarator is part of the type location.
        //
        // That alone is not enough, because a pointer-to-function or a
        // pointer-to-array declarator is parenthesised too and needs to be: 'int32_t
        // (*fp)(int32_t)' is not this rule's subject. What separates them is what stands
        // between the parenthesis and the name — a '*', an '&' or a nested declarator
        // there makes the parentheses load-bearing, and nothing there makes them
        // redundant. So the text from the start of the type up to the name is read, and
        // the parentheses count only when the last '(' in it is followed by the name
        // itself.
        bool RuleVisitor::has_parenthesised_declarator(const clang::VarDecl* variable) const
        {
            const clang::TypeSourceInfo* type_info = variable->getTypeSourceInfo();
            if (type_info == nullptr)
            {
                return false;
            }

            const clang::SourceManager& manager = context.getSourceManager();
            const clang::SourceLocation type_begin =
                type_info->getTypeLoc().getSourceRange().getBegin();
            const clang::SourceLocation name = variable->getLocation();

            if (type_begin.isInvalid() || name.isInvalid() || type_begin.isMacroID() ||
                name.isMacroID() ||
                (manager.getFileID(type_begin) != manager.getFileID(name)) ||
                !manager.isBeforeInTranslationUnit(type_begin, name))
            {
                return false;
            }

            const llvm::StringRef before = clang::Lexer::getSourceText(
                clang::CharSourceRange::getCharRange(type_begin, name), manager,
                context.getLangOpts());

            const std::size_t opening = before.rfind('(');
            if (opening == llvm::StringRef::npos)
            {
                return false;
            }

            return before.substr(opening + 1U).trim().empty();
        }

        // R401 · MISRA C++:2023 Rule 11.6.1 — a variable should be given its value where
        // it is defined.
        //
        // The rationale is about program states rather than about undefined behaviour,
        // and it is worth restating because it explains the exemptions. A variable that
        // is first uninitialized and then assigned has two states where one would do,
        // and only one of them is the state the code is about. The rule's stated intent
        // is not that a variable be given *some* value, but that it be given *its*
        // value — the one it will hold when it is next read. Where that value is not
        // available yet, the answer is to move the definition down to where it is,
        // which narrows the variable's scope as a side effect.
        //
        // Three exemptions, and all three are properties of the declaration:
        //
        //   1. a variable of class type is initialized by its default constructor, so it
        //      already has a value and an initializer would add nothing;
        //   2. a parameter is initialized by its argument; and
        //   3. a variable with static — or thread — storage duration is zero-initialized
        //      by the language before anything can read it.
        //
        // Note what this rule is not. Rule 11.6.2 asks whether an object is *read*
        // before being set, which is a question about paths and is Mandatory; this one
        // asks only whether the definition carries an initializer, which is a question
        // about one declaration. A variable assigned on every path before it is read
        // satisfies 11.6.2 and still breaches this rule, and the standard's own first
        // example is exactly that.
        void RuleVisitor::check_explicit_initializer(const clang::VarDecl* variable)
        {
            if (!analysing_cpp() || variable->isImplicit() ||
                !variable->isThisDeclarationADefinition() || (variable->getInit() != nullptr))
            {
                return;
            }

            // A parameter is initialized by its argument — and this also excludes the
            // parameters Clang manufactures for a function type written in a declarator.
            if (llvm::isa<clang::ParmVarDecl>(variable) || variable->isExceptionVariable())
            {
                return;
            }

            // A range-based for statement's loop variable is initialized by the range,
            // element by element — the language writes it as '= *__begin'. In a
            // template's pattern whose range is dependent Clang builds no initializer
            // for it until the template is instantiated, so the pattern's variable has
            // none and would be read as defined without a value. A structured binding
            // there is the same declaration, and has no name of its own to print.
            if (variable->isCXXForRangeDecl())
            {
                return;
            }

            // Static and thread storage duration: zero-initialized before anything runs.
            if (!variable->hasLocalStorage() ||
                (variable->getTLSKind() != clang::VarDecl::TLS_None))
            {
                return;
            }

            if (!defined_without_value(variable))
            {
                return;
            }

            reporter.report("R401", variable->getLocation(),
                            "'" + variable->getName().str() +
                                "' is defined without a value. That leaves two states "
                                "where one would do, and only the later one is what the "
                                "code is about — the rule asks not that the variable be "
                                "given some value here, but that it be given the value it "
                                "will actually be read with. Where that value is not "
                                "known yet, move the definition down to where it is.");
        }

        // Whether a variable is given no value where it is defined: it carries no
        // initializer, and it is not of class type — nor an array of one — whose
        // default constructor is the initialization, asking for an initializer as well
        // being asking for the code that constructor exists to avoid.
        //
        // In a template's pattern a variable whose type depends on a template parameter
        // cannot answer that: 'T x;' is a finding where T is std::int32_t and none where
        // it is std::string, and Clang builds no initializer for it until it knows which
        // — so 'std::vector< T > v;' would be read as defined without a value although
        // no instantiation of it can be anything but a class. The instantiations answer,
        // each at the pattern's place, and the traversal reads every one the unit makes,
        // so the pattern is not asked. A template nothing instantiates is not asked
        // either — the user's decision of 2026-10-18, as Rule 11.6.2 declines a
        // dependent body (23.1).
        //
        // The exception is a generic lambda: its call operator is a template whose
        // specializations the traversal never reaches, so they are asked here, each
        // holding the same variable at the same place, and the variable is defined
        // without a value where it is in any of them. Where the innermost generic lambda
        // has none — one written in another template's pattern, whose calls are resolved
        // only in an instantiation — the next one out is asked.
        bool RuleVisitor::defined_without_value(const clang::VarDecl* variable) const
        {
            const clang::DeclContext*          scope    = nullptr;
            const clang::CXXMethodDecl*        method   = nullptr;
            const clang::FunctionTemplateDecl* generic  = nullptr;
            const clang::VarDecl*              same     = nullptr;
            bool                               answered = false;

            if (variable->getInit() != nullptr)
            {
                return false;
            }

            if (!variable->getType()->isInstantiationDependentType())
            {
                return !context.getBaseElementType(variable->getType())->isRecordType();
            }

            for (scope = variable->getDeclContext();
                 (scope != nullptr) && !scope->isFileContext(); scope = scope->getParent())
            {
                method  = llvm::dyn_cast<clang::CXXMethodDecl>(scope);
                generic = ((method != nullptr) && method->getParent()->isLambda())
                              ? method->getDescribedFunctionTemplate()
                              : nullptr;
                if (generic != nullptr)
                {
                    for (const clang::FunctionDecl* specialization : generic->specializations())
                    {
                        same = same_variable_in(specialization->getBody(), variable);
                        if (same != nullptr)
                        {
                            answered = true;
                            if (defined_without_value(same))
                            {
                                return true;
                            }
                        }
                    }

                    if (answered)
                    {
                        return false;
                    }
                }
            }

            return false;
        }

        // The variable an instantiated body holds where the pattern holds this one.
        // Instantiating keeps every declaration at the place it was written, so the
        // place is the key. Null where the body holds none: a branch 'if constexpr'
        // discarded, or a declaration in a local class, which this does not enter.
        const clang::VarDecl* RuleVisitor::same_variable_in(const clang::Stmt*    body,
                                                            const clang::VarDecl* variable)
        {
            std::vector<const clang::Stmt*> pending;
            const clang::Stmt*              statement   = nullptr;
            const clang::DeclStmt*          declaration = nullptr;
            const clang::VarDecl*           candidate   = nullptr;

            if (body != nullptr)
            {
                pending.push_back(body);
            }

            while (!pending.empty())
            {
                statement = pending.back();
                pending.pop_back();

                declaration = llvm::dyn_cast<clang::DeclStmt>(statement);
                if (declaration != nullptr)
                {
                    for (const clang::Decl* declared : declaration->decls())
                    {
                        candidate = llvm::dyn_cast<clang::VarDecl>(declared);
                        if ((candidate != nullptr) &&
                            (candidate->getLocation() == variable->getLocation()))
                        {
                            return candidate;
                        }
                    }
                }

                // A lambda's children are its captures' initializers and its body.
                for (const clang::Stmt* child : statement->children())
                {
                    if (child != nullptr)
                    {
                        pending.push_back(child);
                    }
                }
            }

            return nullptr;
        }
    } // namespace detail
} // namespace envy_ast
