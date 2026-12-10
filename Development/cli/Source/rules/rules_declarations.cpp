/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_declarations.cpp
* Description: Detectors for MISRA C:2025 chapter 8 (Declarations and
*              definitions) — how objects and functions are declared and
*              defined.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <llvm/ADT/APSInt.h>

#include <set>
#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R033 · MISRA C:2025 Rule 8.12 — an enum declaration is chapter 8's own
        // node; no other chapter visits it, so the check lives on its own Visit
        // method rather than being called from another chapter's traversal.
        bool RuleVisitor::VisitEnumDecl(clang::EnumDecl* decl)
        {
            // MISRA C++:2023 R394 (an explicit underlying type) and R395 (unscoped
            // enumerations) — neither has a MISRA C counterpart, since C has no scoped
            // enumeration and no way to state the underlying type.
            check_cpp_enum_declaration(decl);

            // Chapter 1: R047 (1.1) — the guaranteed number of enumeration constants.
            check_enum_limits(decl);

            check_enum_values(decl);
            return true;
        }

        // The declaration specifier a declaration was written with, which is the innermost
        // TypeLoc: every layer above it comes from a declarator chunk the programmer
        // certainly wrote, and only the leaf can be the thing that was left out.
        //
        // Descending ONE layer — the function's return type — was all this did until
        // 2026-09-16, so anything with a second layer of sugar went unreported:
        // `extern *p;`, `extern a[ 4 ];`, `typedef ( *pfi )( void );`. getNextTypeLoc
        // already descends past every wrapper C can produce (qualified to unqualified,
        // pointer to pointee, paren to inner, array to element, function to return type,
        // decayed to original), and a genuine leaf — a typedef name or a tag — falls
        // back to its NameLoc, which a written declaration always has.
        //
        // The loop is bounded for the same reason every walk in this file is: a
        // pathological declarator should cost a missed finding, never a hung run.
        clang::TypeLoc RuleVisitor::declaration_specifier_of(clang::TypeLoc written)
        {
            constexpr uint32_t kSugarLimit = 64U;

            uint32_t depth = 0U;

            while (!written.isNull() && (depth < kSugarLimit))
            {
                const clang::TypeLoc inner = written.getNextTypeLoc();

                if (inner.isNull())
                {
                    break;
                }

                written = inner;
                ++depth;
            }

            return written;
        }

        // R082 · MISRA C:2025 Rule 8.1 — every declaration must state its type. C90 let a
        // declaration omit the type and take int by default; the type a reader sees is
        // then the one they assume rather than the one the language gives, and an omission
        // that was a mistake looks exactly like one that was deliberate.
        //
        // **Filed as undetectable for the whole of the project's life, on a premise that
        // turned out to be wrong.** Implicit int is a hard error in C99 and later, and the
        // register recorded that and stopped there. Clang *recovers*: it builds the
        // declaration with the int the language would have supplied and carries on, and
        // envy-ast already analyses a unit whose parse reported errors. So the declaration
        // is in the tree — what distinguishes it is that **nothing was written where the
        // type goes**, which is exactly what the record of the written type says.
        //
        // A declaration with no written type at all is left alone: that is a declaration
        // the compiler synthesised rather than one this code wrote.
        void RuleVisitor::check_implicit_type(const clang::Decl*           decl,
                                              const clang::TypeSourceInfo* info,
                                              clang::SourceLocation        where)
        {
            if ((decl == nullptr) || decl->isImplicit() || (info == nullptr))
            {
                return;
            }

            const clang::TypeLoc written = declaration_specifier_of(info->getTypeLoc());

            // getLocalSourceRange rather than getBeginLoc: the latter walks back out
            // through the sugar looking for any valid location and finds the declarator's,
            // which is always written. The local range is the leaf's own spelling, and
            // that is the thing that can be absent.
            if (written.isNull() || written.getLocalSourceRange().getBegin().isValid())
            {
                return;
            }

            reporter.report("R082", where, implicit_type_message());
        }

        void RuleVisitor::check_implicit_type(const clang::DeclaratorDecl* decl)
        {
            if (decl == nullptr)
            {
                return;
            }

            check_implicit_type(decl, decl->getTypeSourceInfo(), decl->getLocation());
        }

        // A typedef is not a DeclaratorDecl and so could never reach the check at all,
        // which is why `typedef plainint;` went unreported. The catalog entry names
        // typedefs explicitly.
        void RuleVisitor::check_implicit_type(const clang::TypedefNameDecl* alias)
        {
            if (alias == nullptr)
            {
                return;
            }

            check_implicit_type(alias, alias->getTypeSourceInfo(), alias->getLocation());
        }

        std::string RuleVisitor::implicit_type_message()
        {
            return "This declaration does not state a type, so the language supplies int. "
                   "A reader has to know that rule to know what was declared, and an "
                   "omission that was a mistake is indistinguishable from one that was "
                   "meant — later editions of the Standard removed the default entirely.";
        }

        // R031 · MISRA C:2025 Rule 8.14 — the restrict qualifier must not appear on
        // a declaration written in the analysed code: a variable, or (since a
        // parameter is a VarDecl) a function parameter.
        //
        // A parameter is asked about the type it was WRITTEN with as well. In
        // `int32_t a[ restrict 4 ]` the qualifier is on the array's index, and the
        // adjusted pointer type Clang gives the parameter carries it under a decayed
        // type's sugar where the walk below never looked -- musl writes `argv[
        // restrict ]` in its own posix_spawn, beside parameters this rule did report.
        void RuleVisitor::check_declaration_restrict(const clang::VarDecl* decl)
        {
            bool uses = type_uses_restrict(decl->getType());

            if (const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(decl))
            {
                uses = uses || type_uses_restrict(parameter->getOriginalType());
            }

            if (uses)
            {
                reporter.report("R031", decl->getLocation(), restrict_message());
            }
        }

        // R031 · Rule 8.14 again, for the declarations that are not objects: a typedef and
        // a structure or union member. The rule's text makes no exception for either,
        // and the catalog's own notes had recorded them as a gap rather than a decision.
        void RuleVisitor::check_declared_type_restrict(const clang::NamedDecl* decl,
                                                       clang::QualType         type)
        {
            if (type_uses_restrict(type))
            {
                reporter.report("R031", decl->getLocation(), restrict_message());
            }
        }

        // R031 · Rule 8.14, and R034 · Rule 8.2's prototype facet, for a type written
        // inside an EXPRESSION -- a cast, sizeof or _Alignof, a compound literal, va_arg,
        // a _Generic association. A type a system header's macro spells is the
        // library's writing, not the project's, though the reporter sees it at the
        // expansion: that is asked first, of where the TYPE is written rather than of
        // the expression. va_arg is the reason: the library's macro spells the node and
        // the caller spells the type.
        //
        // A type a PROJECT macro spells is reported once, where it is spelled -- one
        // type name to change, in the macro's definition, however many times it is
        // expanded -- as R045 reports a macro's comma.
        void RuleVisitor::check_written_type(const clang::TypeSourceInfo* info,
                                             clang::SourceLocation        expression)
        {
            if (info == nullptr)
            {
                return;
            }

            clang::SourceLocation where = info->getTypeLoc().getBeginLoc();
            if (where.isInvalid())
            {
                where = expression;
            }
            if (where.isInvalid())
            {
                return;
            }

            if (where.isMacroID() && context.getSourceManager().isInSystemMacro(where))
            {
                return;
            }

            if (type_uses_restrict(info->getType()))
            {
                report_written_type("R031", where, restrict_type_name_message());
            }

            check_function_type_forms(info->getTypeLoc(), where, false);
        }

        // A finding about a type name written in an expression: once per spelling when a
        // macro spells it, at the expansion otherwise. A token a macro PASTED is spelled
        // in Clang's scratch buffer, which is no line anybody can open, so that case
        // keeps the expansion.
        void RuleVisitor::report_written_type(const std::string&    rule_id,
                                              clang::SourceLocation where, std::string message)
        {
            const clang::SourceManager& sources = context.getSourceManager();

            if (where.isMacroID() &&
                !sources.isWrittenInScratchSpace(sources.getSpellingLoc(where)))
            {
                report_once(rule_id, where, std::move(message));
                return;
            }

            reporter.report(rule_id, where, std::move(message));
        }

        // R031 · MISRA C:2025 Rule 8.14 — restrict must not appear on a function's
        // return type either (a rarer form the parameter/variable pass would miss).
        void RuleVisitor::check_function_restrict(const clang::FunctionDecl* function)
        {
            if (type_uses_restrict(function->getReturnType()))
            {
                reporter.report("R031", function->getLocation(), restrict_message());
            }
        }

        // True if restrict is applied *directly* to this type or to any pointer or
        // array level nested inside it, so 'int *restrict p' and 'int *restrict *p'
        // are both caught. Only the locally-written qualifier counts — a restrict
        // reached through a typedef (or a standard-library declaration in a system
        // header) is not this declaration's doing, so it is not flagged here.
        bool RuleVisitor::type_uses_restrict(clang::QualType type)
        {
            clang::QualType            current  = type;
            const clang::Type*         pointee  = nullptr;
            const clang::ArrayType*    array    = nullptr;
            const clang::FunctionType* function = nullptr;

            while (!current.isNull())
            {
                if (current.isLocalRestrictQualified())
                {
                    return true;
                }

                pointee = current.getTypePtrOrNull();
                if (pointee == nullptr)
                {
                    return false;
                }

                if (pointee->isPointerType())
                {
                    current = pointee->getPointeeType();
                    continue;
                }
                if (pointee->isArrayType())
                {
                    array = pointee->getAsArrayTypeUnsafe();

                    // `a[ restrict 4 ]`: the qualifier written inside the brackets.
                    if (array->getIndexTypeQualifiers().hasRestrict())
                    {
                        return true;
                    }

                    current = array->getElementType();
                    continue;
                }

                // A function type written in the declarator -- the type a pointer to a
                // function points at -- has a return type of its own, and a restrict
                // there was missed: `int32_t *restrict (*fp)( void );` reported
                // nothing. Only the node itself is stepped into, never a typedef that
                // names one, and the parameters are declarations visited in their own
                // right. The parentheses and attributes a declarator may wrap around it
                // are sugar to look through.
                function = llvm::dyn_cast<clang::FunctionType>(pointee);
                if (function != nullptr)
                {
                    current = function->getReturnType();
                    continue;
                }
                if (llvm::isa<clang::ParenType>(pointee) ||
                    llvm::isa<clang::AttributedType>(pointee) ||
                    llvm::isa<clang::MacroQualifiedType>(pointee))
                {
                    current = pointee->getLocallyUnqualifiedSingleStepDesugaredType();
                    continue;
                }

                return false;
            }
            return false;
        }

        std::string RuleVisitor::restrict_message()
        {
            return "This declaration uses the 'restrict' qualifier; it forces you to "
                   "guarantee the pointers never address overlapping memory, and a "
                   "compiler may silently miscompile if that ever fails — declare the "
                   "pointer without 'restrict'.";
        }

        std::string RuleVisitor::restrict_type_name_message()
        {
            return "This type name uses the 'restrict' qualifier; it forces you to "
                   "guarantee the pointers never address overlapping memory, and a "
                   "compiler may silently miscompile if that ever fails — write the type "
                   "without 'restrict'.";
        }

        // R032 · MISRA C:2025 Rule 8.10 — an inline function must be static. A
        // function marked inline that still has external linkage relies on a
        // separate external definition; flag it so 'static' can be added. Inline
        // helpers from system/library headers are dropped by the main-file guard.
        void RuleVisitor::check_inline_static(const clang::FunctionDecl* function)
        {
            if (function->isInlineSpecified() && function->isExternallyVisible())
            {
                reporter.report("R032", function->getLocation(), inline_static_message());
            }
        }

        // R035 · MISRA C:2025 Rule 8.11 — an array with external linkage that is
        // declared but not defined should state its size. The rule is limited to
        // non-defining declarations (extern int a[];): a definition may fix the size
        // implicitly through an initializer, and an internal-linkage array is out of
        // scope. An array parameter decays to a pointer, so it is never an array here.
        void RuleVisitor::check_array_size(const clang::VarDecl* decl)
        {
            if (llvm::isa<clang::ParmVarDecl>(decl))
            {
                return; // an array parameter has decayed to a pointer — not this rule
            }
            if (decl->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly)
            {
                return; // 8.11 applies to non-defining declarations only
            }
            if (!decl->isExternallyVisible())
            {
                return; // external linkage only
            }

            if (context.getAsIncompleteArrayType(decl->getType()) != nullptr)
            {
                reporter.report(twin("R035", "R327"), decl->getLocation(),
                                array_size_message());
            }
        }

        // R036 · MISRA C:2025 Rule 8.8 — a declaration of an internal-linkage object
        // or function must use the static specifier. Internal linkage in C is only
        // ever inherited from an earlier static declaration, so an internal-linkage
        // declaration whose own storage class is not static is an inconsistent
        // redeclaration (static int x; extern int x;). Block-scope statics have no
        // linkage (not internal) and external entities are out of scope, so the same
        // check serves both objects and functions.
        void RuleVisitor::check_internal_static(clang::Linkage        linkage,
                                                clang::StorageClass   storage,
                                                clang::SourceLocation location)
        {
            if (linkage == clang::Linkage::Internal && storage != clang::SC_Static)
            {
                reporter.report("R036", location, internal_static_message());
            }
        }

        // R042 · MISRA C:2025 Rule 8.4 — a declaration of an external object or
        // function must be visible where it is defined. With one in scope the compiler
        // is obliged to check the definition against it — return type, qualifiers and,
        // given prototypes, the number and types of the parameters — which is the only
        // automatic check that a definition still matches the interface its callers
        // were handed. The usual arrangement is a header the defining file includes.
        //
        // "A declaration was seen first" is exactly what a null previous declaration
        // denies, so that is the whole test. Note it also gives one finding per entity
        // rather than per declaration: a tentative definition with no declaration
        // before it reports, and the real definition that follows it does not report
        // again, because by then a previous declaration exists.
        //
        // Internal linkage is out of scope (nothing outside the file can call it), and
        // main is the rule's own exception.
        void RuleVisitor::check_definition_declared(clang::Linkage linkage, bool is_definition,
                                                    bool                  has_previous,
                                                    clang::SourceLocation location)
        {
            if (!is_definition || linkage != clang::Linkage::External || has_previous)
            {
                return;
            }

            reporter.report("R042", location, definition_declared_message());
        }

        // Whether a declaration of the entity is VISIBLE where this one stands -- the
        // test Rule 8.4's title states. A previous declaration in the redeclaration chain
        // is not enough: a block-scope `extern` inside another function is in the chain
        // and went out of scope with its block, and the implicit declaration C90 makes of
        // a function called before any declaration is not one anybody wrote. Until
        // 2026-10-16 `getPreviousDecl() != nullptr` was the whole test, so a definition
        // whose only predecessor was a block-scope extern passed -- and the run exited 0.
        //
        // The whole chain is walked, not the nearest link: a file-scope prototype, then a
        // block-scope extern, then the definition has the extern nearest and is still
        // compliant.
        bool RuleVisitor::has_visible_declaration(const clang::Decl* declaration)
        {
            const clang::Decl* previous = declaration->getPreviousDecl();

            while (previous != nullptr)
            {
                if (!previous->isImplicit() && !previous->isLocalExternDecl())
                {
                    return true;
                }

                previous = previous->getPreviousDecl();
            }

            return false;
        }

        // R041 · MISRA C:2025 Rule 8.5 — one declaration of each external identifier,
        // kept in one file. The whole-program phase counts the FILES that declare an
        // identifier (rules_system.cpp); this is the half that one translation unit
        // answers by itself, and that the count cannot see:
        //
        //   - the same file declaring it twice, on two different lines -- one file,
        //     two declarations, so the count of files is one and says nothing; and
        //   - the DEFINING file repeating a declaration a header already brought into
        //     the unit. The count leaves the defining file out on purpose, so that an
        //     amalgamation inlining a header beside the definition is not reported; but
        //     a prototype written again under its own #include is not that, it is
        //     MISRA's own non-compliant example.
        //
        // Reported at the repeat: the later of two in one file, and the one in the
        // defining file otherwise, whichever came first in the unit. Only file-scope
        // declarations written in the source are counted -- a block-scope extern is
        // Rule 8.19's worse case, and an implicit one was written by nobody.
        void RuleVisitor::check_repeated_declaration(const clang::Decl* declaration)
        {
            if (!is_counted_declaration(declaration))
            {
                return;
            }

            const clang::SourceManager& sources = context.getSourceManager();
            const clang::SourceLocation here =
                sources.getExpansionLoc(declaration->getLocation());
            const clang::FileID   defining = defining_file_of(declaration);
            const clang::Decl*    previous = declaration->getPreviousDecl();
            clang::SourceLocation there;

            for (; previous != nullptr; previous = previous->getPreviousDecl())
            {
                if (!is_counted_declaration(previous))
                {
                    continue;
                }

                there = sources.getExpansionLoc(previous->getLocation());

                if (sources.getFileID(there) == sources.getFileID(here))
                {
                    if (sources.getExpansionLineNumber(there) !=
                        sources.getExpansionLineNumber(here))
                    {
                        reporter.report("R041", declaration->getLocation(),
                                        repeated_declaration_message());
                    }
                    return;
                }

                if (defining.isInvalid())
                {
                    return;
                }

                if (sources.getFileID(here) == defining)
                {
                    reporter.report("R041", declaration->getLocation(),
                                    repeated_declaration_message());
                }
                else if (sources.getFileID(there) == defining)
                {
                    reporter.report("R041", previous->getLocation(),
                                    repeated_declaration_message());
                }
                return;
            }
        }

        // A non-defining, file-scope, written declaration of an identifier with
        // external linkage: what Rule 8.5 counts.
        bool RuleVisitor::is_counted_declaration(const clang::Decl* declaration)
        {
            if (declaration->isImplicit() || declaration->isLocalExternDecl() ||
                !declaration->getLexicalDeclContext()->isFileContext())
            {
                return false;
            }

            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration))
            {
                return !function->isThisDeclarationADefinition() &&
                       (function->getFormalLinkage() == clang::Linkage::External);
            }

            if (const auto* object = llvm::dyn_cast<clang::VarDecl>(declaration))
            {
                return (object->isThisDeclarationADefinition() ==
                        clang::VarDecl::DeclarationOnly) &&
                       (object->getFormalLinkage() == clang::Linkage::External);
            }

            return false;
        }

        // The file of this unit holding the entity's definition -- a tentative one
        // counts -- or an invalid ID when the unit has none.
        clang::FileID RuleVisitor::defining_file_of(const clang::Decl* declaration) const
        {
            const clang::SourceManager& sources  = context.getSourceManager();
            const clang::FunctionDecl*  function = nullptr;
            const clang::VarDecl*       object   = nullptr;
            bool                        defines  = false;

            for (const clang::Decl* each : declaration->redecls())
            {
                function = llvm::dyn_cast<clang::FunctionDecl>(each);
                object   = llvm::dyn_cast<clang::VarDecl>(each);
                defines = ((function != nullptr) && function->isThisDeclarationADefinition()) ||
                          ((object != nullptr) && (object->isThisDeclarationADefinition() !=
                                                   clang::VarDecl::DeclarationOnly));

                if (defines)
                {
                    return sources.getFileID(sources.getExpansionLoc(each->getLocation()));
                }
            }

            return clang::FileID();
        }

        std::string RuleVisitor::repeated_declaration_message()
        {
            return "This repeats a declaration of an external identifier that this "
                   "translation unit has already declared. One declaration, in one file, "
                   "is what keeps every user and the definition reading the same "
                   "interface; a second copy can drift from the first unnoticed.";
        }

        // R088 · MISRA C:2025 Rule 8.19 — reports an external declaration written
        // in a source file rather than a header.
        //
        // The counterpart to 8.4. That rule says a definition must have a declaration
        // visible; this one says where that declaration belongs — a header, which the
        // defining file and every user include. Written directly in a .c it is a private
        // copy of the interface, free to drift out of step with the real definition
        // while nothing detects it, and it hides the dependency from anyone reading the
        // file's includes.
        //
        // Only *non-defining* declarations are reported: a definition in a source file
        // is where a definition belongs.
        //
        // **"Source file" has to be tested for here, and once did not.** While reporting
        // scope was the translation unit's own main file, the reporter's guard was
        // exactly the rule's "source file excludes header files" clause and this
        // detector leaned on it — the comment that used to be here said so. Reporting
        // scope is now every file the project owns, so the guard no longer says
        // anything about where the declaration is, and without this test the rule
        // reported every declaration in every header: 311 of them in one reference
        // build, each one a declaration sitting exactly where the rule wants it.
        //
        // The lesson is worth more than the fix: a detector may be relying on the
        // reporter's scope as *semantics* rather than as scope, and nothing distinguishes
        // the two until the scope changes.
        //
        // A declaration at block scope is caught too — the rule calls that out as the
        // worse case, since the interface is then invisible even to the rest of the file.
        void RuleVisitor::check_external_declaration(clang::Linkage linkage, bool is_definition,
                                                     clang::SourceLocation location)
        {
            if (is_definition || (linkage != clang::Linkage::External))
            {
                return;
            }

            const clang::SourceManager& sources = context.getSourceManager();
            const clang::SourceLocation where   = sources.getExpansionLoc(location);

            if (where.isInvalid() || (sources.getFileID(where) != sources.getMainFileID()))
            {
                return; // in a header, which is where the rule wants it
            }

            reporter.report("R088", location, external_declaration_message());
        }

        std::string RuleVisitor::external_declaration_message()
        {
            return "This declares an external object or function in a source file rather "
                   "than a header. The declaration is then a private copy of an interface "
                   "owned elsewhere: it can drift out of step with the definition without "
                   "anything noticing, and the dependency does not show up among the "
                   "file's includes.";
        }

        std::string RuleVisitor::definition_declared_message()
        {
            return "This defines an object or function with external linkage that no "
                   "declaration precedes, so nothing checks the definition against the "
                   "interface its callers use — declare it in a header and include that "
                   "header here.";
        }

        // R037 · MISRA C:2025 Rule 8.16 and R038 · MISRA C:2025 Rule 8.17 — the C11
        // alignment rules, checked together over an object's _Alignas specifiers.
        // Only the standard alignment specifier is counted (isAlignas()), not the GNU
        // __attribute__((aligned)). R037: an alignment given as an integer constant
        // expression that evaluates to zero. R038: more than one such specifier on
        // one declaration.
        void RuleVisitor::check_alignment(const clang::VarDecl* decl)
        {
            uint32_t                explicit_count = 0U;
            bool                    zero_flagged   = false;
            const clang::Expr*      expr           = nullptr;
            clang::Expr::EvalResult eval;
            for (const clang::AlignedAttr* attr : decl->specific_attrs<clang::AlignedAttr>())
            {
                if (!attr->isAlignas() || attr->isInherited())
                {
                    // Only the C11 _Alignas / alignas specifier written on this
                    // declaration is in scope — not one Clang copied from a redeclaration.
                    continue;
                }
                ++explicit_count;

                if (zero_flagged || !attr->isAlignmentExpr())
                {
                    continue;
                }
                expr = attr->getAlignmentExpr();
                if (const_int(expr, eval, context) && eval.Val.getInt().getExtValue() == 0)
                {
                    reporter.report("R037", decl->getLocation(), alignment_zero_message());
                    zero_flagged = true;
                }
            }

            if (explicit_count > 1U)
            {
                reporter.report("R038", decl->getLocation(), alignment_count_message());
            }
        }

        // R033 · MISRA C:2025 Rule 8.12 — within an enumerator list, a constant
        // whose value is implicit (no initialiser) must not equal another constant's
        // value. The list is short, so each implicit constant is compared against
        // every other by value; explicit constants are governed by other rules and
        // are only the *other* side of a collision here, never the reported one.
        void RuleVisitor::check_enum_values(const clang::EnumDecl* decl)
        {
            std::vector<const clang::EnumConstantDecl*> constants;
            for (const clang::EnumConstantDecl* constant : decl->enumerators())
            {
                constants.push_back(constant);
            }

            llvm::APSInt value;
            bool         collides = false;
            for (const clang::EnumConstantDecl* constant : constants)
            {
                if (constant->getInitExpr() != nullptr)
                {
                    continue; // value written explicitly — 8.12 governs implicit values
                }

                value    = constant->getInitVal();
                collides = false;
                for (const clang::EnumConstantDecl* other : constants)
                {
                    if (other != constant &&
                        llvm::APSInt::isSameValue(other->getInitVal(), value))
                    {
                        collides = true;
                        break;
                    }
                }

                if (collides)
                {
                    reporter.report(twin("R033", "R403"), constant->getLocation(),
                                    enum_value_message());
                }
            }
        }

        std::string RuleVisitor::inline_static_message()
        {
            return "This inline function has external linkage; declare it 'static' so "
                   "its definition stays local to this file — otherwise it may fail to "
                   "link, or bind to a different definition in another translation unit.";
        }

        // R034 · MISRA C:2025 Rule 8.2 — a function must be in prototype form with
        // every parameter named. Facet 1: an empty parameter list / old K&R form has
        // no written prototype, so the argument count and types go unchecked (a
        // function with no parameters must be written '(void)'). Facet 2: a prototyped
        // function with an unnamed parameter drops interface information. Both facets
        // apply to declarations and definitions; report the first that fires.
        //
        // The names are read off the parameter list as WRITTEN. A function declared
        // through a typedef of a function type -- `extern handler_t impl;` -- has no
        // parameter list of its own: Clang synthesises unnamed parameters for it, and
        // reading those reported the typedef's named parameters as missing. The typedef
        // is where its parameters were written, and it is checked where it is declared.
        void RuleVisitor::check_prototype_form(const clang::FunctionDecl* function)
        {
            if (function->isImplicit())
            {
                return; // a compiler-synthesised declaration is not the user's writing
            }

            if (!function->hasWrittenPrototype())
            {
                reporter.report("R034", function->getLocation(), prototype_form_message());
                return;
            }

            const clang::FunctionTypeLoc written = function->getFunctionTypeLoc();
            if (written.isNull())
            {
                return; // declared through a typedef, whose own declaration is checked
            }

            for (const clang::ParmVarDecl* param : written.getParams())
            {
                if ((param != nullptr) && param->getName().empty())
                {
                    reporter.report("R034", function->getLocation(), named_param_message());
                    return;
                }
            }

            // The function's return type is a declarator too, and may hold a function
            // type of its own: `int32_t ( *get_op( int32_t k) )( int32_t );`.
            check_function_type_forms(written.getReturnLoc(), function->getLocation(), true);
        }

        // R034 · MISRA C:2025 Rule 8.2 for every function TYPE, not only a function's
        // own declaration. The rule's title is about function types, and its second
        // block of examples is exactly the case this did not see: a pointer to a function
        // declared without a prototype, and a typedef of a function type with an unnamed
        // parameter. A pointer to a function, a member, a typedef, a parameter that is
        // itself a callback -- each is a declarator whose type may contain one.
        //
        // The walk follows the declarator's spine: pointers, arrays, parentheses,
        // qualifiers and attributes, and into a function type's RETURN type. It stops at
        // a typedef's name, which was checked where the typedef was declared, and it does
        // not go into a function type's parameters, which are declarations of their own
        // and are visited as such -- so one function type is reported once, at the
        // declaration that wrote it.
        //
        // @p declaration says whether the type belongs to a declaration (where both facets
        // apply) or to an expression -- a cast, sizeof, a compound literal -- where only
        // the prototype facet is asked. An unnamed parameter in the type of a cast breaks
        // the rule's letter, but the standard gives no example of it, and it is not
        // reported: the user kept that reading on 2026-10-17 (73.1).
        void RuleVisitor::check_function_type_forms(clang::TypeLoc        root,
                                                    clang::SourceLocation where,
                                                    bool                  declaration)
        {
            clang::TypeLoc              current = root;
            clang::FunctionProtoTypeLoc proto;

            if (where.isMacroID() && context.getSourceManager().isInSystemMacro(where))
            {
                return;
            }

            while (!current.isNull())
            {
                if (current.getAs<clang::TypedefTypeLoc>())
                {
                    return;
                }

                if (current.getAs<clang::FunctionNoProtoTypeLoc>())
                {
                    if (declaration)
                    {
                        reporter.report("R034", where, prototype_form_message());
                    }
                    else
                    {
                        report_written_type("R034", where, prototype_form_message());
                    }

                    return;
                }

                proto = current.getAs<clang::FunctionProtoTypeLoc>();
                if (proto && declaration && has_unnamed_parameter(proto))
                {
                    reporter.report("R034", where, named_param_message());

                    return;
                }

                current = current.getNextTypeLoc();
            }
        }

        bool RuleVisitor::has_unnamed_parameter(clang::FunctionProtoTypeLoc proto)
        {
            for (const clang::ParmVarDecl* param : proto.getParams())
            {
                if ((param != nullptr) && param->getName().empty())
                {
                    return true;
                }
            }

            return false;
        }

        // The declarators R034 walks, one hook for each kind of declaration that has a
        // written type: an object or a parameter, a member, and a typedef.
        void RuleVisitor::check_declarator_function_types(const clang::DeclaratorDecl* decl)
        {
            const clang::TypeSourceInfo* info = decl->getTypeSourceInfo();
            if ((info == nullptr) || decl->isImplicit())
            {
                return;
            }

            check_function_type_forms(info->getTypeLoc(), decl->getLocation(), true);
        }

        void RuleVisitor::check_typedef_function_types(const clang::TypedefNameDecl* alias)
        {
            const clang::TypeSourceInfo* info = alias->getTypeSourceInfo();
            if ((info == nullptr) || alias->isImplicit())
            {
                return;
            }

            check_function_type_forms(info->getTypeLoc(), alias->getLocation(), true);
        }

        // R086 · MISRA C:2025 Rule 8.13 — a pointer should address a const-qualified
        // type wherever it can. Starting from const and dropping the qualifier only
        // where a write really happens says which pointers are allowed to change what
        // they address, and lets the compiler enforce the rest.
        //
        // The rule is classified Undecidable, but its amplification is not: a pointer
        // must be left unqualified only if it is used to modify an object, or copied
        // into another pointer that is not const-qualified. Both are things one function
        // body says outright, and that is what this reads.
        //
        // Two scoping decisions keep it sound. Only pointers whose every use is in this
        // function are judged — parameters and block-scope objects — because a
        // file-scope pointer can be written through from a translation unit this pass
        // never sees. And a parameter is judged only where the function's own address
        // cannot escape: it must have internal linkage and be named nowhere but at a
        // call, since qualifying a parameter changes the function's type and would break
        // an assignment to a function pointer.
        void RuleVisitor::check_const_pointers(const clang::FunctionDecl* function)
        {
            const auto* body = llvm::dyn_cast_or_null<clang::CompoundStmt>(function->getBody());
            if (body == nullptr)
            {
                return;
            }

            std::vector<const clang::VarDecl*> candidates;
            LocalPointerCollector              locals;
            std::size_t                        index = 0U;

            locals.out = &candidates;
            locals.TraverseStmt(const_cast<clang::CompoundStmt*>(body));

            if (may_qualify_parameters(function))
            {
                for (index = 0U; index < function->getNumParams(); ++index)
                {
                    candidates.push_back(function->getParamDecl(index));
                }
            }

            for (const clang::VarDecl* candidate : candidates)
            {
                if (!is_const_candidate(candidate) || pointer_is_written(candidate, body))
                {
                    continue;
                }

                reporter.report("R086", candidate->getLocation(),
                                const_pointer_message(candidate->getName()));
            }
        }

        // Whether qualifying this function's parameters can be done without changing
        // anything outside it. A parameter's type is part of the function's type, so a
        // function whose address may be taken — anywhere, including a unit this pass
        // does not see — is left alone.
        bool RuleVisitor::may_qualify_parameters(const clang::FunctionDecl* function)
        {
            if (function->getFormalLinkage() != clang::Linkage::Internal)
            {
                return false;
            }

            collect_addressed_functions();

            return addressed_functions.count(function->getCanonicalDecl()) == 0U;
        }

        // Built once, on the first function that asks. The set is a property of the
        // translation unit, not of any one function.
        void RuleVisitor::collect_addressed_functions()
        {
            if (addressed_functions_collected)
            {
                return;
            }
            addressed_functions_collected = true;

            FunctionAddressCollector collector;

            collector.out = &addressed_functions;
            collector.TraverseDecl(context.getTranslationUnitDecl());
        }

        // Whether a declaration is a pointer this rule has anything to say about.
        bool RuleVisitor::is_const_candidate(const clang::VarDecl* declaration) const
        {
            const clang::QualType type = declaration->getType();
            if (!type->isPointerType() || is_va_list_type(type))
            {
                return false;
            }

            const clang::QualType pointee = type->getPointeeType();

            // A function type has no const-qualified form, so there is nothing to ask
            // for there.
            return !pointee.isConstQualified() && !pointee->isFunctionType();
        }

        // Whether anything in a body writes through the pointer, or lets it reach a
        // pointer that is not const-qualified. Either answer means the qualifier cannot
        // be applied, and the rule asks for nothing.
        bool RuleVisitor::pointer_is_written(const clang::VarDecl* pointer,
                                             const clang::Stmt*    body) const
        {
            PointerRefCollector collector;

            collector.target = pointer;
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            for (const clang::DeclRefExpr* use : collector.uses)
            {
                if (pointer_use_disqualifies(use, false))
                {
                    return true;
                }
            }

            return false;
        }

        // What one use of the pointer does with it, read by walking outwards from the
        // reference until something decides.
        //
        // The walk carries one fact: whether it has passed *through* a dereference. That
        // is what separates the two halves of the amplification. Before a dereference
        // the expression is still the pointer, so what matters is where it is being
        // copied to; after one it is the object addressed, so what matters is whether it
        // is being modified. A walk may start on either side: a pointer's own use starts
        // before one, and the object a const member hands back by reference -- reached
        // from a reference parameter's deep reading -- starts after one.
        bool RuleVisitor::pointer_use_disqualifies(const clang::Expr* use, bool indirect) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = nullptr;
            const clang::Expr* value   = nullptr;
            ObjectCallEffect   effect  = ObjectCallEffect::Reads;
            clang::QualType    parameter;

            for (;;)
            {
                parent = walk_parent_of(current);
                if (parent == nullptr)
                {
                    return initializer_target_unqualified(current, indirect);
                }

                // Transparent: the value flows onwards unchanged, and where it lands
                // is what decides.
                if (llvm::isa<clang::ParenExpr>(parent) ||
                    llvm::isa<clang::ConditionalOperator>(parent))
                {
                    current = parent;
                    continue;
                }

                if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                {
                    // A value read OUT of the object addressed. A scalar -- 'p->len',
                    // '*p' -- is a copy, and nothing done to a copy writes anything:
                    // until 2026-10-16 the walk went on carrying "past a dereference",
                    // so 'buf[ p->len ] = 0U' read as a write through p.
                    //
                    // A POINTER the object holds is followed instead, as p itself is:
                    // '*p->buf = 0', 'p->next->len = 0' and 'q = p->buf; *q = 0' all
                    // count as p being used to modify an object. That is the deep
                    // reading, and it is the narrower one -- C's const is shallow, so
                    // each of those compiles with p pointing at const, and the shallow
                    // reading would report them. The user took the deep reading on
                    // 2026-10-17 (73.1), and C++'s reference parameters follow it
                    // since (reference_use_writes_deep).
                    if (indirect && (cast->getCastKind() == clang::CK_LValueToRValue))
                    {
                        if (!cast->getType()->isPointerType())
                        {
                            return false;
                        }

                        indirect = false;
                        current  = parent;
                        continue;
                    }

                    // An array member decaying, `p->name`, is a pointer INTO the object
                    // -- the `&p->name[ 0 ]` of the address-of case below -- and where
                    // it lands decides, as for p itself.
                    if (indirect && (cast->getCastKind() == clang::CK_ArrayToPointerDecay))
                    {
                        indirect = false;
                    }

                    current = parent;
                    continue;
                }

                if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                {
                    if (op->getOpcode() == clang::UO_Deref)
                    {
                        indirect = true;
                        current  = parent;
                        continue;
                    }

                    if (op->getOpcode() == clang::UO_AddrOf)
                    {
                        // '&p' hands out the pointer itself, which can be written
                        // through somewhere this cannot see. '&p[i]' and '&p->m' are
                        // different: an address INTO what p points at, which is the
                        // pointer p + i by another spelling, so the walk goes on with
                        // that pointer and asks where it lands.
                        if (!indirect)
                        {
                            return true;
                        }

                        indirect = false;
                        current  = parent;
                        continue;
                    }

                    if (op->isIncrementDecrementOp())
                    {
                        // '(*p)++' writes the object. 'p++' moves p, and its value is
                        // p again -- so '*p++ = x' writes through it and the walk has
                        // to follow that value. Where the value is thrown away,
                        // 'p++;' on its own, nothing else happens to it.
                        if (indirect)
                        {
                            return true;
                        }

                        if (is_value_discarded(op))
                        {
                            return false;
                        }

                        current = parent;
                        continue;
                    }

                    current = parent;
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(parent))
                {
                    // Containment rather than identity: the walk has already stepped
                    // through whatever conversions sit between the reference and the
                    // subscript, so the two are equal only by accident.
                    if (contains(element->getBase(), current))
                    {
                        indirect = true;
                    }
                    current = parent;
                    continue;
                }

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent))
                {
                    if (member->isArrow())
                    {
                        indirect = true;
                    }
                    current = parent;
                    continue;
                }

                if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
                {
                    // The comma operator yields its right operand, which flows on; its
                    // left is evaluated and thrown away.
                    if (op->getOpcode() == clang::BO_Comma)
                    {
                        if (!contains(op->getRHS(), current))
                        {
                            return false;
                        }

                        current = parent;
                        continue;
                    }

                    // 'p + 1', '1 + p' and 'p - 1' are pointers into what p addresses,
                    // so where THEY land decides, exactly as for p: '*(p + 1) = 0'
                    // writes through p. Reading this as a plain operand -- what the
                    // walk did until 2026-10-16 -- reported every pointer written to
                    // at an offset. Only the pointer operand qualifies: an offset
                    // read out of the object ('*p + 1') is a value, and 'q - p' is not
                    // a pointer at all.
                    if (op->isAdditiveOp() && !indirect && op->getType()->isPointerType())
                    {
                        current = parent;
                        continue;
                    }

                    // A pointer to member applied to the object: `p->*pm` and `( *p ).*pm`
                    // name a part of what p addresses, as `p->m` and `( *p ).m` do, and
                    // what is done with that part decides -- `p->*pm = 5` writes through
                    // p, and `( p->*f )()` is the call below. Read as an ordinary operand
                    // until 2026-10-18, which reported both. The pointer to member itself
                    // addresses nothing of the object.
                    if (op->isPtrMemOp())
                    {
                        if (!contains(op->getLHS(), current))
                        {
                            return false;
                        }

                        if (op->getOpcode() == clang::BO_PtrMemI)
                        {
                            indirect = true;
                        }
                        current = parent;
                        continue;
                    }

                    if (!op->isAssignmentOp())
                    {
                        return false; // an ordinary operand, which is a read
                    }

                    if (contains(op->getLHS(), current))
                    {
                        // '*p = x' writes the object. 'p = x' moves p -- and the
                        // assignment's value is p again, which can go on to be copied:
                        // `libc.auxv = auxv = v;` puts auxv into a pointer that is not
                        // const-qualified. Only a value thrown away ends the walk here.
                        if (indirect)
                        {
                            return true;
                        }

                        if (is_value_discarded(op))
                        {
                            return false;
                        }

                        current = parent;
                        continue;
                    }

                    return indirect ? false : !const_pointee(op->getLHS()->getType());
                }

                if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(parent))
                {
                    if (!indirect)
                    {
                        return !const_pointee(cast->getType());
                    }

                    // The object itself cast to a REFERENCE -- `static_cast< E & >( *d )`
                    // -- is still the object, and what is done with it decides; a
                    // reference to const reads it. A cast to anything else is a copy.
                    // The expression's type is never a reference, so the written type
                    // is asked.
                    if (!cast->getTypeAsWritten()->isReferenceType())
                    {
                        return false;
                    }

                    if (cast->getTypeAsWritten().getNonReferenceType().isConstQualified())
                    {
                        return !const_pointee(cast->getTypeAsWritten());
                    }

                    current = parent;
                    continue;
                }

                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                {
                    if (!indirect)
                    {
                        return !const_parameter(call, current);
                    }

                    // The object addressed, handed to a call. In C that is a copy and
                    // only reads it. In C++ it may be the object a non-const member
                    // function is called on, or bound to a reference parameter, and
                    // either is a modification -- C++ Rule 10.1.1 says so of the
                    // implicit this of a non-const member in so many words, and marks
                    // `x.begin()` compliant although a const begin() exists. A const
                    // member that hands back a reference or pointer to non-const is
                    // followed through what it returns, as a pointer member is above.
                    if (!is_cpp)
                    {
                        return false;
                    }

                    effect = object_call_effect(call, current);

                    if (effect == ObjectCallEffect::Modifies)
                    {
                        return true;
                    }

                    if (effect == ObjectCallEffect::Reads)
                    {
                        return false;
                    }

                    indirect = (effect == ObjectCallEffect::YieldsReference);
                    current  = parent;
                    continue;
                }

                // An argument of a constructor, which takes it as a call takes one: the
                // pointer itself lands in the parameter, and where it lands decides; the
                // object addressed, bound to a reference to non-const, may be modified,
                // and a pointer it holds bound to `T * const &` reaches what that
                // addresses -- a reference to const, or a copy, only reads it. That is
                // `std::string s( p->name )`, `Item copy = *p`, and in an initializer
                // list `name_( p->name )`, `item_( *p )`, a base's `BaseC( p )` and a
                // delegated `Deleg( p )`. Until 2026-10-18 the walk gave up at a
                // constructor, which the reference path did not: `name_( r.name )` was
                // reported where `name_( p->name )` was not.
                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(parent))
                {
                    parameter = construct_parameter(construct, current);
                    if (parameter.isNull())
                    {
                        return true; // the variadic part, or nothing to read
                    }

                    if (!indirect)
                    {
                        return !const_pointee(parameter);
                    }

                    return parameter->isReferenceType() &&
                           (!parameter.getNonReferenceType().isConstQualified() ||
                            !const_pointee(parameter));
                }

                // The range a range-based for walks, reached as the loop's own child. The
                // elements are what the loop's variable makes of them.
                if (const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(parent))
                {
                    value = llvm::dyn_cast<clang::Expr>(current);

                    if (!indirect || (value == nullptr) || (loop->getRangeInit() == nullptr) ||
                        !contains(loop->getRangeInit(), current))
                    {
                        return true;
                    }

                    return range_loop_may_modify(loop);
                }

                // An element of a braced list. A scalar read out of the object is copied
                // into it, which writes nothing -- C++ keeps the unconverted member in the
                // list's written form, so `Size s = { p->width, p->height };` reaches
                // here without passing a read. Unless the aggregate has a reference
                // member: `Ref q = { p->x };` BINDS an `int32_t &` to the object, and
                // `q.r = 5` then writes it. Which member an element lands in is not read
                // here, so any reference member anywhere in the aggregate stops the
                // walk. Anything else held in a list, the pointer itself above all, is
                // not followed.
                if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(parent))
                {
                    // A reference bound with braces, `const Node &c{ *p }`, binds its one
                    // element, and the reference declared decides.
                    if (list->isGLValue() && (list->getNumInits() == 1U))
                    {
                        current = parent;
                        continue;
                    }

                    value = llvm::dyn_cast<clang::Expr>(current);

                    return !(indirect && (value != nullptr) &&
                             value->getType()->isScalarType() &&
                             !value->getType()->isPointerType() &&
                             !holds_reference_member(list->getType()));
                }

                if (const auto* statement = llvm::dyn_cast<clang::ReturnStmt>(parent))
                {
                    // Handed back to the caller, the pointer can be written through
                    // only if the function's return type lets it be -- and the object
                    // itself, returned as a reference to non-const, can be written by
                    // the caller: `int32_t &f( int32_t *p) { return *p; }`.
                    return returns_writable_pointer(statement, indirect);
                }

                // A context that only reads: a controlling expression, or the operand
                // of an operator that yields something other than the pointer.
                if (llvm::isa<clang::IfStmt>(parent) || llvm::isa<clang::WhileStmt>(parent) ||
                    llvm::isa<clang::DoStmt>(parent) || llvm::isa<clang::ForStmt>(parent) ||
                    llvm::isa<clang::SwitchStmt>(parent) ||
                    llvm::isa<clang::UnaryExprOrTypeTraitExpr>(parent))
                {
                    // sizeof and _Alignof do not evaluate their operand at all, so
                    // nothing can be written through it there.
                    return false;
                }

                // Anything else is a node this walk does not read — an atomic
                // operation, an initializer list, a statement expression. The
                // qualifier is not offered there, which under-reports rather than
                // asking for a change that would not compile.
                return true;
            }
        }

        // Whether the function a return statement belongs to hands back a pointer the
        // caller may write through -- or, with @p indirect, the object itself as a
        // reference the caller may write through. Asked of the enclosing FUNCTION: a
        // return inside a lambda or a block answers for that closure instead, whose type
        // this does not read, so it is taken as writable -- the answer that asks for
        // nothing.
        bool RuleVisitor::returns_writable_pointer(const clang::ReturnStmt* statement,
                                                   bool                     indirect) const
        {
            clang::DynTypedNodeList    parents = context.getParents(*statement);
            clang::DynTypedNode        node;
            const clang::FunctionDecl* function = nullptr;
            clang::QualType            returned;

            while (!parents.empty())
            {
                node     = parents[0];
                function = node.get<clang::FunctionDecl>();

                if ((function != nullptr) && !indirect)
                {
                    return !const_pointee(function->getReturnType());
                }

                if (function != nullptr)
                {
                    // A copy of the object cannot write it; a reference to it can, unless
                    // it is a reference to const -- which still reaches what a pointer
                    // the object holds addresses.
                    returned = function->getReturnType();
                    if (!returned->isReferenceType())
                    {
                        return false;
                    }

                    return !returned.getNonReferenceType().isConstQualified() ||
                           !const_pointee(returned);
                }

                if ((node.get<clang::LambdaExpr>() != nullptr) ||
                    (node.get<clang::BlockExpr>() != nullptr) ||
                    (node.get<clang::Decl>() != nullptr))
                {
                    return true;
                }

                parents = context.getParents(node);
            }

            return true;
        }

        // What a C++ call does with the object @p argument designates. Bound to a
        // reference to non-const, or the object a member function that is not const is
        // called on, it is modified -- C++ Rule 10.1.1's amplification counts both, and
        // a const twin of the member does not change that. A pointer the object holds,
        // bound to a reference parameter, lands in that reference's pointer. A call with
        // no declaration to read is taken as one that writes.
        ObjectCallEffect RuleVisitor::object_call_effect(const clang::CallExpr* call,
                                                         const clang::Stmt*     argument) const
        {
            if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
            {
                // The walk arrives at the call from the callee -- `w->touch` names the
                // object and the member together -- so the callee is what is asked.
                if (contains(member->getCallee(), argument))
                {
                    return member_call_effect(member);
                }
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if (callee == nullptr)
            {
                return ObjectCallEffect::Modifies;
            }

            const auto*     method = llvm::dyn_cast<clang::CXXMethodDecl>(callee);
            const uint32_t  offset = leading_object_arguments(call);
            uint32_t        index  = 0U;
            clang::QualType parameter;

            // An overloaded operator that is a member takes its object as argument 0.
            if ((offset != 0U) && (call->getNumArgs() != 0U) &&
                contains(call->getArg(0U), argument))
            {
                return member_call_effect(method);
            }

            for (index = offset; index < call->getNumArgs(); ++index)
            {
                if (!contains(call->getArg(index), argument))
                {
                    continue;
                }

                if ((index - offset) >= callee->getNumParams())
                {
                    return ObjectCallEffect::Reads; // the variadic part: a copy
                }

                parameter = callee->getParamDecl(index - offset)->getType();

                if (!parameter->isReferenceType())
                {
                    return ObjectCallEffect::Reads; // passed by value: a copy
                }

                // `T * const &` bound to a pointer the object holds: the reference is
                // const, the pointer it reaches is not, and the walk's deep reading
                // asks about the pointer.
                if (!parameter.getNonReferenceType().isConstQualified() ||
                    !const_pointee(parameter))
                {
                    return ObjectCallEffect::Modifies;
                }

                return ObjectCallEffect::Reads;
            }

            return ObjectCallEffect::Reads;
        }

        // A member function called on the object. One that is not const modifies it,
        // whatever overloads sit beside it: a non-const object takes the non-const
        // member, and C++ Rule 10.1.1 counts that call as a modification -- its own
        // example marks `x.begin()` compliant on exactly that ground. Until 2026-10-16 a
        // const twin made the call "followed through what it returns", which reported
        // `( *v )[ 0 ]` through a pointer where `v[ 0 ]` through a reference was
        // silent, and pinned the false positive in a fixture.
        //
        // A const member reads the object, unless it hands back a reference or a
        // pointer to non-const -- then what is done with that is followed, as for a
        // pointer the object holds.
        ObjectCallEffect RuleVisitor::member_call_effect(const clang::CXXMethodDecl* method)
        {
            if ((method == nullptr) || !method->isConst())
            {
                return ObjectCallEffect::Modifies;
            }

            return const_member_effect(method->getReturnType());
        }

        // The same for a member call as written: one through a pointer to member
        // function names no method, and the pointer's type says whether the function is
        // const -- `( a.*f )()` with `void ( Node::*f )() const` reads a. Until 2026-10-18
        // such a call was taken as modifying, whatever the type said.
        ObjectCallEffect RuleVisitor::member_call_effect(const clang::CXXMemberCallExpr* call)
        {
            if (call->getMethodDecl() != nullptr)
            {
                return member_call_effect(call->getMethodDecl());
            }

            const clang::FunctionProtoType* type = member_pointer_call_type(call);
            if ((type == nullptr) || !type->getMethodQuals().hasConst())
            {
                return ObjectCallEffect::Modifies;
            }

            return const_member_effect(type->getReturnType());
        }

        // What a const member function's result makes of the object it was called on: a
        // reference or a pointer to non-const hands a part of it on, and is followed.
        ObjectCallEffect RuleVisitor::const_member_effect(clang::QualType returned)
        {
            if (returned->isReferenceType() &&
                !returned.getNonReferenceType().isConstQualified())
            {
                return ObjectCallEffect::YieldsReference;
            }

            if (returned->isPointerType() && !const_pointee(returned))
            {
                return ObjectCallEffect::YieldsPointer;
            }

            return ObjectCallEffect::Reads;
        }

        // The parameter a constructor's @p argument lands in; a null type where it is in
        // the variadic part, or is not one of the arguments.
        clang::QualType
        RuleVisitor::construct_parameter(const clang::CXXConstructExpr* construct,
                                         const clang::Stmt*             argument)
        {
            const clang::CXXConstructorDecl* constructor = construct->getConstructor();
            uint32_t                         index       = 0U;

            for (index = 0U; index < construct->getNumArgs(); ++index)
            {
                if (!contains(construct->getArg(index), argument))
                {
                    continue;
                }

                if ((constructor == nullptr) || (index >= constructor->getNumParams()))
                {
                    return clang::QualType();
                }

                return constructor->getParamDecl(index)->getType();
            }

            return clang::QualType();
        }

        uint32_t leading_object_arguments(const clang::CallExpr* call)
        {
            const auto* method =
                llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call->getDirectCallee());

            // An explicit object parameter takes the object itself, as parameter 0.
            return (llvm::isa<clang::CXXOperatorCallExpr>(call) && (method != nullptr) &&
                    !method->isExplicitObjectMemberFunction())
                       ? 1U
                       : 0U;
        }

        const clang::FunctionProtoType*
        member_pointer_call_type(const clang::CXXMemberCallExpr* call)
        {
            const auto* selection =
                llvm::dyn_cast<clang::BinaryOperator>(call->getCallee()->IgnoreParens());
            if ((selection == nullptr) || !selection->isPtrMemOp())
            {
                return nullptr;
            }

            const clang::QualType pointer = selection->getRHS()->getType();
            if (pointer.isNull())
            {
                return nullptr;
            }

            const auto* member = pointer->getAs<clang::MemberPointerType>();

            return (member == nullptr)
                       ? nullptr
                       : member->getPointeeType()->getAs<clang::FunctionProtoType>();
        }

        // Whether an aggregate has a reference member anywhere -- in a member, a base,
        // or an element of an array member -- through which a braced list can bind a
        // reference to the object a value was read from. Bounded like every walk here.
        bool RuleVisitor::holds_reference_member(clang::QualType type)
        {
            constexpr uint32_t kDepthLimit = 16U;

            std::vector<std::pair<clang::QualType, uint32_t>> pending;
            std::pair<clang::QualType, uint32_t>              item;
            clang::QualType                                   each;
            const clang::ArrayType*                           array  = nullptr;
            const clang::CXXRecordDecl*                       record = nullptr;

            pending.emplace_back(type, 0U);

            while (!pending.empty())
            {
                item = pending.back();
                pending.pop_back();

                if (item.first.isNull() || (item.second > kDepthLimit))
                {
                    continue;
                }

                each  = item.first;
                array = each->getAsArrayTypeUnsafe();
                while (array != nullptr)
                {
                    each  = array->getElementType();
                    array = each->getAsArrayTypeUnsafe();
                }

                if (each->isReferenceType())
                {
                    return true;
                }

                record = each->getAsCXXRecordDecl();
                if ((record == nullptr) || !record->hasDefinition())
                {
                    continue;
                }

                record = record->getDefinition();

                for (const clang::FieldDecl* field : record->fields())
                {
                    pending.emplace_back(field->getType(), item.second + 1U);
                }

                for (const clang::CXXBaseSpecifier& base : record->bases())
                {
                    pending.emplace_back(base.getType(), item.second + 1U);
                }
            }

            return false;
        }

        // A declaration's initializer has a VarDecl for a parent rather than a
        // statement, so the walk ends there and the destination is read from the object
        // being declared.
        //
        // Past a dereference the initialiser is the object itself, still an lvalue --
        // a value read out of it has already ended the walk, or turned it back into a
        // pointer, before it gets here. A copy cannot write the object; a reference to
        // non-const bound to it can, and a const reference to a pointer the object
        // holds still reaches what that pointer addresses.
        bool RuleVisitor::initializer_target_unqualified(const clang::Stmt* node,
                                                         bool               indirect) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*node);
            if (parents.empty())
            {
                return false;
            }

            // A constructor's member initializer is a destination of the same kind: the
            // member is declared with the type the value lands in. Only R392 asks about
            // one, a pointer the constructor's own body never sees otherwise.
            const clang::CXXCtorInitializer* initializer = member_initializer_of(node, parents);
            if (initializer != nullptr)
            {
                const clang::QualType member = initializer->getMember()->getType();

                if (!indirect)
                {
                    return !const_pointee(member);
                }

                if (!member->isReferenceType())
                {
                    return false;
                }

                return !member.getNonReferenceType().isConstQualified() ||
                       !const_pointee(member);
            }

            const auto* declaration = parents[0].get<clang::VarDecl>();
            if (declaration == nullptr)
            {
                return false;
            }

            const clang::QualType declared = declaration->getType();

            if (indirect)
            {
                if (!declared->isReferenceType())
                {
                    return false;
                }

                if (declared.getNonReferenceType().isConstQualified())
                {
                    return !const_pointee(declared);
                }

                // The range of a range-based for is bound to a reference the language
                // declares, `auto&& __range`, which is not const whenever the object is
                // not -- so what the loop does with the elements decides instead.
                const clang::CXXForRangeStmt* loop = range_loop_of(declaration);

                return (loop == nullptr) || range_loop_may_modify(loop);
            }

            return !const_pointee(declared);
        }

        // The written member initializer whose value @p node is, or null. The parent map
        // names the constructor rather than the initializer as the parent of the value,
        // so the constructor's initializers are searched for it.
        const clang::CXXCtorInitializer*
        RuleVisitor::member_initializer_of(const clang::Stmt*             node,
                                           const clang::DynTypedNodeList& parents)
        {
            const clang::CXXCtorInitializer* initializer =
                parents[0].get<clang::CXXCtorInitializer>();
            const auto* constructor = parents[0].get<clang::CXXConstructorDecl>();

            if ((initializer == nullptr) && (constructor != nullptr))
            {
                for (const clang::CXXCtorInitializer* each : constructor->inits())
                {
                    if (each->getInit() == node)
                    {
                        initializer = each;
                        break;
                    }
                }
            }

            if ((initializer == nullptr) || !initializer->isMemberInitializer() ||
                (initializer->getMember() == nullptr))
            {
                return nullptr;
            }

            return initializer;
        }

        // The range-based for whose implicit range variable @p declaration is, or null.
        const clang::CXXForRangeStmt*
        RuleVisitor::range_loop_of(const clang::VarDecl* declaration) const
        {
            if (!declaration->isImplicit())
            {
                return nullptr;
            }

            clang::DynTypedNodeList parents = context.getParents(*declaration);

            const clang::DeclStmt* statement =
                parents.empty() ? nullptr : parents[0].get<clang::DeclStmt>();
            if (statement == nullptr)
            {
                return nullptr;
            }

            parents = context.getParents(*statement);
            if (parents.empty())
            {
                return nullptr;
            }

            const auto* loop = parents[0].get<clang::CXXForRangeStmt>();

            return ((loop != nullptr) && (loop->getRangeStmt() == statement)) ? loop : nullptr;
        }

        // Whether a range-based for modifies the range it walks, or the elements of it,
        // for the pointer walk: range_loop_writes below, and -- the deep reading, as for
        // a pointer member -- a variable that copies a pointer to non-const out of the
        // range. A loop whose statements cannot be read is taken as one that modifies.
        bool RuleVisitor::range_loop_may_modify(const clang::CXXForRangeStmt* loop)
        {
            const clang::VarDecl* each = loop->getLoopVariable();
            if ((each == nullptr) || !const_pointee(each->getType()))
            {
                return true;
            }

            return range_loop_writes(loop, true);
        }

        // Whether a range-based for modifies the range it walks:
        //
        //   - its variable is a reference to non-const; or
        //   - the begin() the loop calls is a non-const member, or a free begin() taking
        //     the range by reference to non-const. That is the implicit this of a
        //     non-const member function, which C++ Rule 10.1.1 counts as a modification
        //     whether or not a const begin() exists beside it -- a non-const range takes
        //     the non-const one. Until 2026-10-16 a const begin() anywhere in the class
        //     was taken as the answer, which reported a loop over a std::vector through
        //     a pointer, and the reference path never saw the call at all.
        //
        // An array is walked with no call, so only the variable decides.
        bool range_loop_writes(const clang::CXXForRangeStmt* loop, bool unreadable)
        {
            const clang::VarDecl* each = loop->getLoopVariable();
            if ((each == nullptr) || (loop->getRangeInit() == nullptr))
            {
                return unreadable;
            }

            const clang::QualType element = each->getType();
            if (element->isReferenceType() && !element.getNonReferenceType().isConstQualified())
            {
                return true;
            }

            const clang::QualType range = loop->getRangeInit()->getType();
            if (range.isNull())
            {
                return unreadable;
            }

            if (range.getNonReferenceType()->isArrayType())
            {
                return false;
            }

            const auto* begins = llvm::dyn_cast_or_null<clang::DeclStmt>(loop->getBeginStmt());
            const auto* begin  = ((begins != nullptr) && begins->isSingleDecl())
                                     ? llvm::dyn_cast<clang::VarDecl>(begins->getSingleDecl())
                                     : nullptr;
            const clang::Expr* call = ((begin != nullptr) && (begin->getInit() != nullptr))
                                          ? begin->getInit()->IgnoreImplicit()
                                          : nullptr;

            if (const auto* construct = llvm::dyn_cast_or_null<clang::CXXConstructExpr>(call))
            {
                call = (construct->getNumArgs() == 1U) ? construct->getArg(0U)->IgnoreImplicit()
                                                       : nullptr;
            }

            if (const auto* member = llvm::dyn_cast_or_null<clang::CXXMemberCallExpr>(call))
            {
                const clang::CXXMethodDecl* method = member->getMethodDecl();

                return (method == nullptr) ? unreadable : !method->isConst();
            }

            const auto* free_call = llvm::dyn_cast_or_null<clang::CallExpr>(call);
            const clang::FunctionDecl* callee =
                (free_call != nullptr) ? free_call->getDirectCallee() : nullptr;
            if ((callee == nullptr) || (callee->getNumParams() == 0U))
            {
                return unreadable;
            }

            const clang::QualType parameter = callee->getParamDecl(0U)->getType();

            return parameter->isReferenceType() &&
                   !parameter.getNonReferenceType().isConstQualified();
        }

        // Whether a type is a pointer to something const-qualified. A type that is not a
        // pointer at all answers true: the pointer has been converted to something else
        // — an integer, a Boolean test — which cannot write through it.
        //
        // A reference is looked through: a pointer bound to `T * const &` lands in a
        // pointer to T all the same. Until 2026-10-16 the reference answered "not a
        // pointer", so `v.push_back( n )` into a `std::vector< Node * >` and
        // `contains( n )` taking `const T &` with T a pointer both read as harmless --
        // and adding the qualifier to n would not have compiled.
        bool RuleVisitor::const_pointee(clang::QualType type)
        {
            if (!type.isNull() && type->isReferenceType())
            {
                type = type.getNonReferenceType();
            }

            if (type.isNull() || !type->isPointerType())
            {
                // A null type means the destination could not be read at all — the
                // result went nowhere this pass follows — and a non-pointer means the
                // pointer has been converted to something that cannot write through it.
                // Neither is a reason to ask for anything.
                return true;
            }

            return type->getPointeeType().isConstQualified();
        }

        // Whether the parameter an argument lands on addresses a const-qualified type.
        // A call through a pointer with no declaration to read, or an argument in the
        // variadic part, has no parameter to ask — and is treated as though the
        // destination were unqualified.
        bool RuleVisitor::const_parameter(const clang::CallExpr* call,
                                          const clang::Stmt*     argument) const
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if (callee == nullptr)
            {
                return false;
            }

            // A lambda, a functor or a std::function called is a member operator, whose
            // object is argument 0: `set( &a, 5 )` passes `&a` to parameter 0. Until
            // 2026-10-18 the arguments were paired from 0, and `&a` was read against the
            // `int32_t` after the pointer it lands in.
            const uint32_t offset = leading_object_arguments(call);
            uint32_t       index  = 0U;

            for (index = offset; index < call->getNumArgs(); ++index)
            {
                if (!contains(call->getArg(index), argument))
                {
                    continue;
                }

                if ((index - offset) >= callee->getNumParams())
                {
                    return false; // the variadic part: no parameter type to read
                }

                return const_pointee(callee->getParamDecl(index - offset)->getType());
            }

            return false; // the callee expression itself, or an argument not matched
        }

        // The parent of a node, where that parent is a statement.
        const clang::Stmt* RuleVisitor::parent_statement_of(const clang::Stmt* node) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*node);
            if (parents.empty())
            {
                return nullptr;
            }

            return parents[0].get<clang::Stmt>();
        }

        // The parent the walks of Rules 8.13 and 10.1.1 go on to from @p node. An element
        // of a braced list the compiler converted -- copied into a member of class type
        // above all -- has two parents in a C++ unit: the list, where it is held as
        // written, and the conversion the compiler built around it, which says what is
        // made of it. The parent map names the list first, and the conversion is taken
        // instead: `Outer o{ r.inner, 1 }` copies r.inner, which reads it, where the list
        // said only that something was held in a list and the walks took that as handing
        // it on. A C unit keeps the parent map's order, so that the C walk, Rule 8.13's,
        // reads its lists as it always has.
        const clang::Stmt* RuleVisitor::walk_parent_of(const clang::Stmt* node) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*node);
            if (parents.empty())
            {
                return nullptr;
            }

            const clang::Stmt* first = parents[0].get<clang::Stmt>();
            if (!is_cpp || !llvm::isa_and_nonnull<clang::InitListExpr>(first))
            {
                return first;
            }

            for (const clang::DynTypedNode& each : parents)
            {
                if ((each.get<clang::Stmt>() != nullptr) &&
                    !llvm::isa<clang::InitListExpr>(each.get<clang::Stmt>()))
                {
                    return each.get<clang::Stmt>();
                }
            }

            return first;
        }

        std::string RuleVisitor::const_pointer_message(llvm::StringRef name)
        {
            return "Nothing writes through '" + name.str() +
                   "', and it is not copied into a pointer that could, so it should "
                   "address a const-qualified type. Beginning from const and dropping "
                   "the qualifier only where a write happens lets the compiler enforce "
                   "the rest.";
        }

        // R050 · MISRA C:2025 Rule 1.5 — a feature the C Standard has announced as
        // obsolescent must not be used. Such a feature is still legal, but the Standard
        // has said it is a candidate for withdrawal, so code using one is on a path to
        // not compiling.
        //
        // The rule's amplification points at Appendix F, which is a closed list of ten
        // features — and the appendix names, for most of them, another guideline that
        // reports the same thing. **Five are already reported under their own rule**:
        // internal linkage without static (8.8), an empty parameter list and a K&R
        // definition (8.2), gets (21.6) and realloc with a zero size (21.3). Two cannot
        // be reached at all: the significance of an external name is the
        // implementation's business, which the appendix says outright, and ungetc at
        // file position zero needs a value.
        //
        // That leaves the three this rule reports, and they are the three nothing else
        // covers: a storage-class specifier written somewhere other than first (here),
        // ATOMIC_VAR_INIT, and redefining bool, true or false (both on the preprocessor
        // layer, since a macro exists nowhere else).
        //
        // The placement clause is read from the source rather than the tree: Clang keeps
        // no record of the order the declaration specifiers were written in, so the
        // first token of the declaration is fetched and compared. A declaration that
        // begins with an identifier is asked whether that identifier is the typedef
        // name its type is written with -- 'int32_t static x;', which is the form this
        // clause takes in code that follows Dir 4.6, and which until 2026-10-17 was
        // passed over. Any other identifier, an attribute macro say, still is.
        //
        // The rule applies to C99 and later: MISRA C:2025 does not ask it of C90, whose
        // future directions are not the list its Appendix F draws from.
        void
        RuleVisitor::check_storage_class_position(const clang::Decl*  declaration,
                                                  clang::StorageClass storage,
                                                  clang::ThreadStorageClassSpecifier thread)
        {
            if ((storage == clang::SC_None) && (thread == clang::TSCS_unspecified))
            {
                return;
            }

            if (!context.getLangOpts().C99)
            {
                return; // Rule 1.5 does not apply to C90
            }

            const clang::SourceLocation begin = declaration->getBeginLoc();
            if (begin.isInvalid() || begin.isMacroID())
            {
                return;
            }

            clang::Token first;
            if (clang::Lexer::getRawToken(begin, first, context.getSourceManager(),
                                          context.getLangOpts(), true))
            {
                return; // the text could not be read back
            }

            const std::string spelling = clang::Lexer::getSpelling(
                first, context.getSourceManager(), context.getLangOpts());

            if (is_storage_class_keyword(spelling))
            {
                return; // written first, which is what the Standard asks for
            }

            if (!is_leading_declaration_specifier(spelling) &&
                !begins_with_typedef_name(declaration, begin))
            {
                return; // a macro this cannot see through, or nothing it can classify
            }

            report_once("R050", begin, storage_class_position_message());
        }

        // Whether the first token of a declaration is the typedef name its type is
        // written with: the leftmost part of the written type, followed past pointers,
        // arrays, a function's return type, parentheses and qualifiers, is a typedef
        // named at exactly that place.
        bool RuleVisitor::begins_with_typedef_name(const clang::Decl*    declaration,
                                                   clang::SourceLocation begin)
        {
            const auto* declarator = llvm::dyn_cast<clang::DeclaratorDecl>(declaration);
            if ((declarator == nullptr) || (declarator->getTypeSourceInfo() == nullptr))
            {
                return false;
            }

            clang::TypeLoc current = declarator->getTypeSourceInfo()->getTypeLoc();
            uint32_t       depth   = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                if (current.isNull())
                {
                    return false;
                }

                if (const auto alias = current.getAs<clang::TypedefTypeLoc>())
                {
                    return alias.getNameLoc() == begin;
                }

                if (const auto qualified = current.getAs<clang::QualifiedTypeLoc>())
                {
                    current = qualified.getUnqualifiedLoc();
                }
                else if (const auto pointer = current.getAs<clang::PointerTypeLoc>())
                {
                    current = pointer.getPointeeLoc();
                }
                else if (const auto array = current.getAs<clang::ArrayTypeLoc>())
                {
                    current = array.getElementLoc();
                }
                else if (const auto function = current.getAs<clang::FunctionTypeLoc>())
                {
                    current = function.getReturnLoc();
                }
                else if (const auto parenthesised = current.getAs<clang::ParenTypeLoc>())
                {
                    current = parenthesised.getInnerLoc();
                }
                else if (const auto attributed = current.getAs<clang::AttributedTypeLoc>())
                {
                    current = attributed.getModifiedLoc();
                }
                else
                {
                    return false;
                }
            }

            return false;
        }

        bool RuleVisitor::is_storage_class_keyword(llvm::StringRef spelling)
        {
            return (spelling == "static") || (spelling == "extern") || (spelling == "auto") ||
                   (spelling == "register") || (spelling == "typedef") ||
                   (spelling == "_Thread_local") || (spelling == "thread_local");
        }

        // The keywords that may legitimately begin a declaration and are not storage
        // classes. Anything outside this list is left alone: an identifier there may be
        // a typedef name, but it may equally be an attribute macro, and the two cannot
        // be told apart from the token.
        bool RuleVisitor::is_leading_declaration_specifier(llvm::StringRef spelling)
        {
            return (spelling == "const") || (spelling == "volatile") ||
                   (spelling == "restrict") || (spelling == "inline") ||
                   (spelling == "_Noreturn") || (spelling == "_Atomic") ||
                   (spelling == "_Alignas") || (spelling == "signed") ||
                   (spelling == "unsigned") || (spelling == "short") || (spelling == "long") ||
                   (spelling == "int") || (spelling == "char") || (spelling == "float") ||
                   (spelling == "double") || (spelling == "void") || (spelling == "_Bool") ||
                   (spelling == "_Complex") || (spelling == "struct") ||
                   (spelling == "union") || (spelling == "enum");
        }

        std::string RuleVisitor::storage_class_position_message()
        {
            return "The storage-class specifier is not written first in this declaration. "
                   "The C Standard lists that placement among the features it has announced "
                   "as obsolescent, so it is a candidate for withdrawal — put the specifier "
                   "at the front.";
        }

        std::string RuleVisitor::enum_value_message()
        {
            return "This enumerator takes its value implicitly, and that value already "
                   "belongs to another constant in the same enumeration; give it an "
                   "explicit, distinct value — a hidden duplicate is almost always a "
                   "mistake.";
        }

        std::string RuleVisitor::prototype_form_message()
        {
            return "This function is not in prototype form: an empty parameter list "
                   "leaves the number and types of arguments unchecked — write '(void)' "
                   "for a function that takes no parameters, or list the parameter types.";
        }

        std::string RuleVisitor::named_param_message()
        {
            return "This function has an unnamed parameter; name every parameter so the "
                   "interface is documented and a declaration and its definition can be "
                   "checked against each other.";
        }

        std::string RuleVisitor::array_size_message()
        {
            return "This array has external linkage but is declared without a size; "
                   "state the size explicitly so the declaration can be checked against "
                   "the definition and its bounds analysed.";
        }

        std::string RuleVisitor::internal_static_message()
        {
            return "This declaration has internal linkage but omits the 'static' "
                   "specifier; C carries the linkage forward from an earlier static "
                   "declaration, so write 'static' here too to keep the linkage clear.";
        }

        std::string RuleVisitor::alignment_zero_message()
        {
            return "This declaration requests an alignment of zero, which has no effect "
                   "and only obscures the intent; drop the alignment specifier — through "
                   "the preprocessor if it is conditional — rather than aligning to zero.";
        }

        std::string RuleVisitor::alignment_count_message()
        {
            return "This declaration carries more than one alignment specifier; C keeps "
                   "only the strictest, so combine the requirements into a single "
                   "specifier to keep the intended alignment clear.";
        }

        // R392 · MISRA C++:2023 Rule 10.1.1 — the target of a pointer or reference
        // parameter should be const-qualified where the function does not change it.
        //
        // The qualifier is a statement in the interface rather than a note in the body:
        // a caller reading the declaration learns whether their object can come back
        // altered, and the compiler enforces the answer. Leaving it off says the object
        // may be written when it will not be, which is the least useful thing a
        // signature can say.
        //
        // **Related to MISRA C Rule 8.13 but not a twin, and the difference is not only
        // references.** The C detector additionally declines to speak about a function
        // whose address may be taken, because in C a parameter's type is part of the
        // function's type and changing it can break a call through a pointer. The C++
        // rule states three exceptions and that is not among them, so applying the C
        // guard here would have narrowed the rule to functions with internal linkage —
        // which in C++ is almost none of them, leaving the detector inert.
        //
        // The three exceptions are the standard's own:
        //
        //   1. the target is not an object type — a function or void has no const form
        //      to ask for;
        //   2. the parameter is passed on to a pointer or reference whose target is not
        //      const, so the qualifier could not be added without changing that too; and
        //   3. the target is modified within the function, which is the whole reason a
        //      non-const parameter would be right.
        //
        // Only *named* parameters, as the amplification says: an unnamed one cannot be
        // used at all, so nothing turns on its qualification.
        void RuleVisitor::check_cpp_const_parameters(const clang::FunctionDecl* function)
        {
            const clang::Stmt* body = function->getBody();
            if (!analysing_cpp() || (body == nullptr) || in_template_instantiation())
            {
                return;
            }

            // The guideline's other two exceptions, and both are about a signature the
            // author does not get to choose. A virtual function's is fixed by the base
            // that declared it, so adding const to an override changes nothing except
            // whether it still overrides. A template's — and that of anything declared
            // inside one — is shaped by whatever interface the template is written
            // against; isTemplated() answers exactly "within the scope of a template
            // parameter", which is the standard's own phrasing for the pair.
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
            if (function->isTemplated() || ((method != nullptr) && method->isVirtual()))
            {
                return;
            }

            const clang::ParmVarDecl* parameter = nullptr;
            std::size_t               index     = 0U;

            for (index = 0U; index < function->getNumParams(); ++index)
            {
                parameter = function->getParamDecl(index);

                if (parameter->getName().empty())
                {
                    continue; // an unnamed parameter cannot be used, so nothing turns on it
                }

                const clang::QualType type      = parameter->getType();
                const bool            reference = type->isLValueReferenceType();

                if (!reference && !type->isPointerType())
                {
                    continue;
                }

                const clang::QualType target = type->getPointeeType();

                // Exception 1 — nothing that is not an object has a const-qualified form
                // to ask for.
                if (target.isConstQualified() || target->isFunctionType() ||
                    target->isVoidType())
                {
                    continue;
                }

                // Exceptions 2 and 3, which for a pointer are the walk Rule 8.13 already
                // does — before a dereference the question is where the pointer is copied
                // to, after one it is whether the object is written.
                // Returning the parameter as something the caller may write through is
                // exception 2 by another route: the qualifier cannot be added here
                // without changing the return type too.
                if (returns_writable_handle(function, parameter))
                {
                    continue;
                }

                // Exceptions 2 and 3 by the route a constructor takes: its initializer
                // list, which is not part of the body, so the walks below never see it.
                // Binding the parameter to a member that is a reference or pointer to
                // non-const -- `buf_( p )`, `buf_( &r )`, and by the deep reading
                // `data_( p->data )` and `data_( r.data )` -- means the qualifier cannot
                // be added here without adding it to the member too; and a non-const
                // member called on the object there modifies it, as in the body.
                if (initializers_modify(function, parameter, reference))
                {
                    continue;
                }

                const bool modified = reference ? reference_target_is_modified(parameter, body)
                                                : pointer_is_written(parameter, body);
                if (modified)
                {
                    continue;
                }

                reporter.report(
                    "R392", parameter->getLocation(),
                    "'" + parameter->getName().str() +
                        "' could point at a const-qualified type: nothing in this function "
                        "changes what it refers to. As written the signature says the "
                        "caller's object may come back altered when it will not, and the "
                        "compiler cannot hold anyone to that.");
            }
        }

        // Whether a constructor's written initializers modify what a parameter addresses,
        // or hand it on to something through which it can be. The initializer list is
        // part of the constructor though not of its body, so each written initializer is
        // read as the body is: for a pointer, each use by the pointer walk; for a
        // reference, by MutationFinder and the deep reading -- and a member initializer
        // is a destination the walks read as they read a declaration's
        // (initializer_target_unqualified). Until 2026-10-18 only a member that is a
        // pointer or reference to non-const, named by the parameter itself, was asked:
        // `buf_( &r )` was reported where `buf_( p )` was not -- fmt's `writer(
        // buffer<char> &buf )` on the spdlog build -- and so were `data_( p->data )`
        // under the deep reading and `count_( v.grow() )`, a non-const member called on
        // the object. See the call site for why these are exceptions 2 and 3.
        bool RuleVisitor::initializers_modify(const clang::FunctionDecl* function,
                                              const clang::ParmVarDecl*  parameter,
                                              bool                       reference) const
        {
            const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function);
            if (constructor == nullptr)
            {
                return false;
            }

            std::set<const clang::VarDecl*> subject;
            MutationFinder                  finder;
            PointerRefCollector             collector;
            const clang::Expr*              value = nullptr;

            subject.insert(parameter);
            finder.targets           = &subject;
            finder.count_range_loops = true;
            finder.leave_addresses   = true;
            collector.target         = parameter;

            // Every written initializer -- a member's, a base's, a delegated
            // constructor's -- is walked, and the uses they hold are read after.
            for (const clang::CXXCtorInitializer* initializer : constructor->inits())
            {
                value = initializer->getInit();
                if (!initializer->isWritten() || (value == nullptr))
                {
                    continue;
                }

                if (reference)
                {
                    finder.TraverseStmt(const_cast<clang::Expr*>(value));
                }
                collector.TraverseStmt(const_cast<clang::Expr*>(value));
            }

            if (finder.escaped)
            {
                return true;
            }

            for (const clang::DeclRefExpr* use : collector.uses)
            {
                if (reference ? reference_use_writes_deep(use)
                              : pointer_use_disqualifies(use, false))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether anything in the body can change what a reference parameter refers to.
        //
        // A reference is the object, so — unlike a pointer — there is no indirection to
        // walk through: every one of the three ways C++ has of changing something applies
        // to the name directly, which is exactly what MutationFinder answers -- with the
        // begin() a range-based for calls on it counted too, which the traversal would
        // otherwise never see (`for ( int32_t e: v )` over a `std::vector &` is the
        // implicit this of a non-const member, compliant by the rule's own example).
        //
        // And a POINTER the object holds, read and then written through or passed on to
        // a pointer that is not const, counts as the parameter being used to modify an
        // object -- the deep reading the pointer walk gives `p->ptr`, which the user
        // took for both paths on 2026-10-17. MutationFinder sees only the object itself,
        // so until then `T &r` with `*r.ptr = 0` was reported where `T *p` with `*p->ptr
        // = 0` was not; reference_use_writes_deep asks each use of the name for that
        // half. An address of the object is the third, and is left to the same walk
        // (MutationFinder::leave_addresses): `&r` is the pointer p by another spelling,
        // so where it lands decides, as it does for p -- `const T *q = &r` reads, `T *q
        // = &r` hands the object on. MutationFinder read the address's own type, which
        // made every `&r` a modification.
        bool RuleVisitor::reference_target_is_modified(const clang::ParmVarDecl* parameter,
                                                       const clang::Stmt*        body) const
        {
            std::set<const clang::VarDecl*> subject;
            MutationFinder                  finder;
            PointerRefCollector             collector;

            subject.insert(parameter);
            finder.targets           = &subject;
            finder.count_range_loops = true;
            finder.leave_addresses   = true;
            finder.TraverseStmt(const_cast<clang::Stmt*>(body));

            if (finder.escaped)
            {
                return true;
            }

            collector.target = parameter;
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            for (const clang::DeclRefExpr* use : collector.uses)
            {
                if (reference_use_writes_deep(use))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether one use of a reference parameter reaches a pointer the object holds
        // and that pointer is written through or passed on to one that is not const --
        // the deep half of the reading, which MutationFinder does not see. The walk
        // starts at the object, a reference being the object, and goes outwards through
        // what is still the object: a member, a parenthesis, a conversion that keeps it
        // an lvalue. There it hands over to the pointer walk Rule 8.13 and the pointer
        // path use:
        //
        //   - a pointer read out of the object ('r.ptr', 'r' itself for a `T *&`), or an
        //     array member decaying into a pointer into it, is followed as a pointer;
        //   - a const member that hands back a pointer, or a reference, to non-const is
        //     followed through what it returns, as the pointer path follows it;
        //   - a pointer the object holds bound to a `T * const &` parameter reaches what
        //     that pointer addresses, as object_call_effect says for the pointer path;
        //   - the address of the object, or of a part of it, is followed as a pointer,
        //     as `p` is -- the pointer `&r` is the reference's spelling of it;
        //   - the range of a range-based for, and the initializer of a declaration or of
        //     a member, are read as the pointer walk reads them past a dereference.
        //
        // Anything else is MutationFinder's to answer -- an assignment to the object, a
        // non-const member called on it, a non-const reference bound to it -- and is not
        // asked here. The one thing this takes from MutationFinder is the address, which
        // it counted as a modification wherever it landed.
        bool RuleVisitor::reference_use_writes_deep(const clang::DeclRefExpr* use) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = nullptr;
            const clang::Expr* value   = nullptr;
            ObjectCallEffect   effect  = ObjectCallEffect::Reads;
            clang::QualType    parameter;

            for (;;)
            {
                parent = walk_parent_of(current);
                if (parent == nullptr)
                {
                    return initializer_target_unqualified(current, true);
                }

                if (llvm::isa<clang::ParenExpr>(parent) || llvm::isa<clang::MemberExpr>(parent))
                {
                    current = parent;
                    continue;
                }

                // A member named through a pointer to member, `r.*pm`, is still the
                // object; the pointer to member itself is not.
                if (const auto* selection = llvm::dyn_cast<clang::BinaryOperator>(parent))
                {
                    if ((selection->getOpcode() != clang::BO_PtrMemD) ||
                        !contains(selection->getLHS(), current))
                    {
                        return false;
                    }

                    current = parent;
                    continue;
                }

                // A braced list. A reference bound with braces, `const Node &c{ r }`,
                // binds its one element and the reference declared decides; an element
                // of an aggregate is read as the pointer walk reads one past a
                // dereference -- a scalar copied in reads it, anything else held in the
                // list, the object bound to a reference member above all, is taken as
                // handed on. Until 2026-10-18 a list ended the walk as a read, which
                // reported `ref_{ n }` into a `Node &` member and `RefAgg a{ n }`.
                if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(parent))
                {
                    if (list->isGLValue() && (list->getNumInits() == 1U))
                    {
                        current = parent;
                        continue;
                    }

                    value = llvm::dyn_cast<clang::Expr>(current);

                    return !((value != nullptr) && value->getType()->isScalarType() &&
                             !value->getType()->isPointerType() &&
                             !holds_reference_member(list->getType()));
                }

                // An argument of a constructor: a pointer the object holds, bound to a
                // reference that reaches what it addresses, as for a call below; the
                // object itself bound to a reference to non-const is MutationFinder's.
                if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(parent))
                {
                    parameter = construct_parameter(construct, current);
                    value     = llvm::dyn_cast<clang::Expr>(current);

                    return !parameter.isNull() && parameter->isReferenceType() &&
                           (!parameter.getNonReferenceType().isConstQualified() ||
                            !const_pointee(parameter)) &&
                           (value != nullptr) && value->getType()->isPointerType();
                }

                if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(parent))
                {
                    if (contains(choice->getCond(), current))
                    {
                        return false;
                    }

                    current = parent;
                    continue;
                }

                // The address of the object, or of a part of it, is a pointer into it,
                // and where it lands decides -- MutationFinder leaves it here for that.
                if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                {
                    return (op->getOpcode() == clang::UO_AddrOf) &&
                           pointer_use_disqualifies(op, false);
                }

                if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                {
                    if ((cast->getCastKind() == clang::CK_LValueToRValue) ||
                        (cast->getCastKind() == clang::CK_ArrayToPointerDecay))
                    {
                        return cast->getType()->isPointerType() &&
                               pointer_use_disqualifies(cast, false);
                    }

                    current = parent;
                    continue;
                }

                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                {
                    effect = object_call_effect(call, current);

                    if ((effect == ObjectCallEffect::YieldsReference) ||
                        (effect == ObjectCallEffect::YieldsPointer))
                    {
                        return pointer_use_disqualifies(
                            call, effect == ObjectCallEffect::YieldsReference);
                    }

                    value = llvm::dyn_cast<clang::Expr>(current);

                    return (effect == ObjectCallEffect::Modifies) && (value != nullptr) &&
                           value->getType()->isPointerType();
                }

                if (const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(parent))
                {
                    return (loop->getRangeInit() != nullptr) &&
                           contains(loop->getRangeInit(), current) &&
                           range_loop_may_modify(loop);
                }

                return false;
            }
        }

        // Whether the function hands this parameter back through a return type the
        // caller could write through. The qualifier could not be added without changing
        // the return type as well, which is exception 2 arriving by another route.
        bool RuleVisitor::returns_writable_handle(const clang::FunctionDecl* function,
                                                  const clang::ParmVarDecl*  parameter) const
        {
            const clang::QualType returned = function->getReturnType();
            if ((!returned->isLValueReferenceType() && !returned->isPointerType()) ||
                returned->getPointeeType().isConstQualified())
            {
                return false;
            }

            ParameterReturnFinder finder;

            finder.target = parameter;
            finder.TraverseStmt(const_cast<clang::Stmt*>(function->getBody()));

            return finder.found;
        }
    } // namespace detail
} // namespace envy_ast
