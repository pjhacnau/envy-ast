/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_unused.cpp
* Description: Detectors for MISRA C:2025 chapter 2 (Unused code) — declarations
*              and code that nothing reaches.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R056 · MISRA C:2025 Rule 2.6 — a label that nothing jumps to. It points at
        // control flow that was changed but not finished, and the reader is left to work
        // out whether the jump was removed on purpose or by accident.
        //
        // Only ordinary labels are in scope: a case or default label is part of a switch
        // statement, not a label declaration, and never reaches this check.
        void RuleVisitor::check_unused_labels(clang::FunctionDecl* function)
        {
            LabelCollector labels;
            labels.TraverseStmt(function->getBody());

            for (const clang::LabelStmt* label : labels.declared)
            {
                if (labels.targeted.count(label->getDecl()) != 0U)
                {
                    continue;
                }

                reporter.report("R056", label->getIdentLoc(),
                                unused_label_message(label->getName()));
            }
        }

        // R057 · MISRA C:2025 Rule 2.7 — a parameter the body never reads. Either the
        // implementation has drifted from the interface, or the interface is carrying
        // something no caller needs to supply; both are worth a second look.
        //
        // A parameter with no name is left alone: it cannot be referred to at all, which
        // is Rule 8.2's concern, and reporting it twice would say nothing extra. Nor is a
        // function the compiler could not build whole asked at all: a statement it
        // dropped takes every reference written in it along, so 'unknown_t y = p;' leaves
        // p looking unread. Nor, for MISRA C++ Rule 0.2.2, is any function of a unit
        // holding an error: an error in a class template's member makes every
        // instantiation invalid, and 'Holder< std::int32_t > h{ 0, p };' in a function
        // the error is nowhere near is dropped with the use in it and no diagnostic of
        // its own. In C the measured shapes keep the use.
        void RuleVisitor::check_unused_parameters(clang::FunctionDecl* function)
        {
            if (in_recovered_function(function) ||
                (analysing_cpp() && !diagnostics.errors.empty()))
            {
                return;
            }

            std::unordered_set<const clang::VarDecl*> referenced;
            VarRefCollector                           collector;
            collector.out = &referenced;
            collector.TraverseStmt(function->getBody());

            // A C++ constructor commonly uses a parameter *only* in its member
            // initializer list, which is not part of the body — this was one of the two
            // wrong findings a C detector produced on C++ code, and it is a real use, so the
            // initializers are collected too.
            if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function))
            {
                for (const clang::CXXCtorInitializer* initializer : constructor->inits())
                {
                    collector.TraverseStmt(initializer->getInit());
                }
            }

            for (const clang::ParmVarDecl* parameter : function->parameters())
            {
                if (parameter->getName().empty())
                {
                    continue;
                }

                if (referenced.count(parameter) != 0U)
                {
                    continue;
                }

                // [[maybe_unused]] says the omission is deliberate. MISRA C++:2023
                // Rule 0.2.2 exempts it by name; C:2025 gained the attribute in C23 and
                // the same reading applies, so the test is not conditioned on language.
                if (parameter->hasAttr<clang::UnusedAttr>())
                {
                    continue;
                }

                reporter.report(twin("R057", "R305"), parameter->getLocation(),
                                unused_parameter_message(parameter->getName()));
            }
        }

        // R058 · MISRA C:2025 Rule 2.8 — an object definition nothing uses, the half a
        // single unit decides: an object declared in a block. The guideline's test is
        // whether the definition could be deleted and the program still compile, and it
        // says nothing about linkage, so a local -- automatic or static -- is as much its
        // subject as a file-scope object. The whole-program phase answered the second
        // kind alone and passed over the first, a narrowing nothing had decided, until
        // 2026-10-17.
        //
        // A block-scope object can be named only inside its own function, so the
        // question is whether any declaration of it is referred to at all -- Clang
        // records that on the declaration as it parses, every reference counting: a read,
        // a write, an operand of sizeof, '(void) x'. A name used only in a macro that is
        // never expanded, or only in code conditional compilation removed, is no
        // reference, and the object is reported: deleting it breaks nothing that is
        // compiled. Writing an object without ever reading it is a use here, as it is for
        // the file-scope half; whether such a store is dead is Rule 2.2's question and
        // needs the liveness this project does not compute.
        //
        // Not asked: a parameter (Rule 2.7's), a block-scope extern (a declaration, not a
        // definition), an object a system header's macro declares, and one carrying an
        // attribute that makes it matter outside what the program writes -- a cleanup
        // function that runs when it goes out of scope, and 'used', 'retain' and
        // 'section', which the file-scope half exempts for the same reason. An object
        // marked 'unused' is still reported: the attribute says the author knows, which is
        // what a deviation records. Nor is an object of a function the compiler could not
        // build whole: in 'int32_t x = 5; unknown_t y = x;' the second declaration is
        // dropped with the reference in it, and x would be reported for the compiler's
        // omission. Nor, since the user's decision of 2026-10-18, is a local that any
        // error of its unit may follow (error_may_follow): Rule 2.8 stands down alike for
        // every object an error comes after, of internal linkage or of none, which is what
        // lets the evidence say in one clause what was still checked. For a local it
        // reaches past what can have been lost -- every use of it is in its own function,
        // which the test above reads -- and it costs only a run that does not compile.
        //
        // C only. MISRA C++ asks the same question of a variable with limited visibility
        // as Rule 0.2.1, in rules_cpp_system.cpp.
        void RuleVisitor::check_unused_local_object(const clang::VarDecl* decl)
        {
            if (analysing_cpp() || decl->isImplicit() || llvm::isa<clang::ParmVarDecl>(decl) ||
                !decl->isLocalVarDecl() || decl->hasExternalStorage() ||
                (decl->getIdentifier() == nullptr))
            {
                return;
            }

            if (decl->isReferenced() || is_in_system_macro(decl->getLocation()))
            {
                return;
            }

            if (decl->hasAttr<clang::CleanupAttr>() || decl->hasAttr<clang::UsedAttr>() ||
                decl->hasAttr<clang::RetainAttr>() || decl->hasAttr<clang::SectionAttr>())
            {
                return;
            }

            const clang::DeclContext* owner = decl->getParentFunctionOrMethod();
            if (((owner != nullptr) &&
                 in_recovered_function(clang::Decl::castFromDeclContext(owner))) ||
                error_may_follow(diagnostics, context.getSourceManager(), decl->getLocation()))
            {
                return;
            }

            reporter.report("R058", decl->getLocation(), unused_local_message(decl->getName()));
        }

        std::string RuleVisitor::unused_local_message(llvm::StringRef name)
        {
            return "Nothing in its function refers to '" + name.str() +
                   "', so this definition could be deleted and the program would still "
                   "compile. A reviewer cannot tell whether it is left over or whether "
                   "something was meant to use it.";
        }

        std::string RuleVisitor::unused_label_message(llvm::StringRef name)
        {
            return "Nothing jumps to the label '" + name.str() +
                   "'; a label with no goto reaching it usually means control flow was "
                   "changed and this was left behind.";
        }

        std::string RuleVisitor::unused_parameter_message(llvm::StringRef name)
        {
            return "The parameter '" + name.str() +
                   "' is never read by this function. Either the implementation has "
                   "drifted from the interface, or the interface asks callers for "
                   "something it does not use.";
        }
    } // namespace detail
} // namespace envy_ast
