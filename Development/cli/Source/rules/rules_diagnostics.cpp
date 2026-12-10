/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_diagnostics.cpp
* Description: The sixth detection surface — guidelines answered from Clang's
*              own diagnostics, because the construct they forbid never reaches
*              a syntax tree, or because the compiler's own evaluation is the
*              only exact answer.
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

#include <cstddef>
#include <cstdint>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <clang/AST/DeclBase.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/DiagnosticIDs.h>
#include <clang/Basic/DiagnosticLex.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Basic/DiagnosticSema.h>
#include <clang/Basic/IdentifierTable.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Sema/Sema.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>

#include "rule_reporter.hpp"
#include "rules.hpp"

namespace envy_ast
{
    namespace
    {
        /*
         *   A diagnostic consumer that watches for the few diagnostics that answer a
         *   guideline, and forwards everything to the consumer that was already
         *   installed so that ordinary compiler output is unaffected.
         *
         *   Chaining rather than replacing matters: the tool still has to report a
         *   parse failure the way it always did, and a unit whose parse reported
         *   errors is still analysed.
         */
        class DiagnosticRules : public clang::DiagnosticConsumer
        {
        public:
            DiagnosticRules(std::unique_ptr<clang::DiagnosticConsumer> owned,
                            clang::DiagnosticConsumer* borrowed, Violations& out,
                            const Catalog& catalog, RuleLanguage language,
                            DirectiveDiagnostics& directives, std::vector<unsigned> remapped,
                            clang::CompilerInstance& compiler)
                : owned(std::move(owned)), next(this->owned ? this->owned.get() : borrowed),
                  out(out), catalog(catalog), language(language), directives(directives),
                  remapped(std::move(remapped)), compiler(compiler)
            {
            }

        public:
            void BeginSourceFile(const clang::LangOptions&  options,
                                 const clang::Preprocessor* preprocessor) override
            {
                if (next != nullptr)
                {
                    next->BeginSourceFile(options, preprocessor);
                }
            }

            void EndSourceFile() override
            {
                if (next != nullptr)
                {
                    next->EndSourceFile();
                }
            }

            void finish() override
            {
                if (next != nullptr)
                {
                    next->finish();
                }
            }

            void HandleDiagnostic(clang::DiagnosticsEngine::Level level,
                                  const clang::Diagnostic&        info) override
            {
                DiagnosticConsumer::HandleDiagnostic(level, info);

                note_parse_error(level, info);
                examine(info);

                // A warning the build did not ask for, turned on here as a remark so
                // that a rule can read it: it belongs to this surface, not to the
                // compiler output a user sees.
                if ((level == clang::DiagnosticsEngine::Remark) && is_remapped(info.getID()))
                {
                    owe_undef_prefix(info);

                    return;
                }

                if (next != nullptr)
                {
                    next->HandleDiagnostic(level, info);
                }
            }

        private:
            // Where the compiler could not build the tree (built_with_errors). An error
            // of the language is recorded, and so is every fatal one; a warning or an
            // extension the build made an error is not, the compiler building exactly
            // what it builds when it only warns -- 'return;' in a non-void C function is
            // such an extension, and Rule 17.4 reads the tree right there. A fatal error
            // with no place of its own, as "too many errors" is, falls where the error
            // that brought it did: from there on nothing more is diagnosed.
            void note_parse_error(clang::DiagnosticsEngine::Level level,
                                  const clang::Diagnostic&        info)
            {
                if (level < clang::DiagnosticsEngine::Error)
                {
                    return;
                }

                const bool fatal = (level == clang::DiagnosticsEngine::Fatal);
                if (!fatal &&
                    info.getDiags()->getDiagnosticIDs()->isWarningOrExtension(info.getID()))
                {
                    return;
                }

                ParseError error;
                error.where = info.getLocation();
                error.fatal = fatal;
                if (error.where.isInvalid() && fatal && !directives.errors.empty())
                {
                    error.where = directives.errors.back().where;
                }

                directives.errors.push_back(error);
            }

            // The same choice RuleVisitor::twin makes, for the same reason: only
            // where the two standards state the same requirement.
            const char* twin(const char* c_id, const char* cpp_id) const
            {
                return (language == RuleLanguage::CPlusPlus) ? cpp_id : c_id;
            }

            bool is_remapped(unsigned id) const
            {
                for (const unsigned candidate : remapped)
                {
                    if (candidate == id)
                    {
                        return true;
                    }
                }

                return false;
            }

            // The build's -Wundef-prefix warning, which turning -Wundef on took away.
            // Clang issues the prefix warning for an undefined identifier only while
            // -Wundef itself is ignored where the identifier is evaluated; with -Wundef
            // a remark here, it stays silent, and a build that asked for
            // -Wundef-prefix=CFG_ -- or made it an error -- would lose its own warning
            // to an analysis that promised not to change its output. So the warning
            // the build would have seen is recorded, and the preprocessor layer issues
            // it through the engine once the controlling expression has been evaluated:
            // through the engine, so that the build's own severity applies to it, -w
            // and -Werror included, and an error still counts as one.
            void owe_undef_prefix(const clang::Diagnostic& info)
            {
                if ((info.getID() != clang::diag::warn_pp_undef_identifier) ||
                    (info.getNumArgs() == 0U) ||
                    (info.getArgKind(0U) != clang::DiagnosticsEngine::ak_identifierinfo) ||
                    (info.getArgIdentifier(0U) == nullptr))
                {
                    return;
                }

                const clang::IdentifierInfo* const identifier = info.getArgIdentifier(0U);
                const llvm::StringRef              name       = identifier->getName();

                for (const std::string& prefix :
                     info.getDiags()->getDiagnosticOptions().UndefPrefixes)
                {
                    if (name.starts_with(prefix))
                    {
                        directives.undef_prefix_owed.emplace_back(info.getLocation(),
                                                                  identifier);

                        return;
                    }
                }
            }

            // The directive a location sits in, read off the source line: the '#' that
            // begins it, and the name written after it. A line continued from the one
            // above by a backslash belongs to the directive that line began, so the
            // walk back steps over every such splice. Empty when the line does not
            // begin with '#', which is how a diagnostic raised outside a directive is
            // told apart from one raised inside it.
            static bool directive_at(const clang::SourceManager& sources,
                                     clang::SourceLocation       location,
                                     clang::SourceLocation& hash, std::string& name)
            {
                const clang::SourceLocation file_location = sources.getExpansionLoc(location);
                if (file_location.isInvalid())
                {
                    return false;
                }

                const std::pair<clang::FileID, uint32_t> decomposed =
                    sources.getDecomposedLoc(file_location);

                bool                  invalid = false;
                const llvm::StringRef buffer =
                    sources.getBufferData(decomposed.first, &invalid);
                if (invalid || (decomposed.second > buffer.size()))
                {
                    return false;
                }

                std::size_t start  = decomposed.second;
                std::size_t splice = 0U;

                while (true)
                {
                    while ((start > 0U) && (buffer[start - 1U] != '\n'))
                    {
                        --start;
                    }

                    // The line above ends in a backslash: this line continues it.
                    splice = (start >= 2U) ? (start - 2U) : 0U;
                    if ((start >= 2U) && (buffer[splice] == '\r') && (splice > 0U))
                    {
                        --splice;
                    }

                    if ((start < 2U) || (buffer[splice] != '\\'))
                    {
                        break;
                    }

                    start = splice;
                }

                std::size_t at = start;
                while ((at < buffer.size()) && ((buffer[at] == ' ') || (buffer[at] == '\t')))
                {
                    ++at;
                }

                if ((at >= buffer.size()) || (buffer[at] != '#'))
                {
                    return false;
                }

                hash = sources.getComposedLoc(decomposed.first, static_cast<unsigned>(at));

                ++at;
                while ((at < buffer.size()) && ((buffer[at] == ' ') || (buffer[at] == '\t')))
                {
                    ++at;
                }

                name.clear();
                while ((at < buffer.size()) &&
                       (((buffer[at] >= 'a') && (buffer[at] <= 'z')) || (buffer[at] == '_')))
                {
                    name.push_back(buffer[at]);
                    ++at;
                }

                return true;
            }

            // Whether a diagnostic's first argument names the include directive. The
            // extra-tokens warning carries the directive's name as its argument, so the
            // directive is known without reading the message.
            static bool names_include_directive(const clang::Diagnostic& info)
            {
                if (info.getNumArgs() == 0U)
                {
                    return false;
                }

                llvm::StringRef directive;

                if (info.getArgKind(0U) == clang::DiagnosticsEngine::ak_c_string)
                {
                    directive = info.getArgCStr(0U);
                }
                else if (info.getArgKind(0U) == clang::DiagnosticsEngine::ak_std_string)
                {
                    directive = info.getArgStdStr(0U);
                }

                return (directive == "include") || (directive == "include_next");
            }

            void examine(const clang::Diagnostic& info)
            {
                // A diagnostic with no location cannot be turned into a finding, and
                // one that is not from a real file (a command-line define, say) is not
                // the user's source.
                if (!info.hasSourceManager() || info.getLocation().isInvalid())
                {
                    return;
                }

                const unsigned        id      = info.getID();
                clang::SourceManager& sources = info.getSourceManager();
                detail::RuleReporter  reporter(sources, out, catalog, language,
                                               compiler.getLangOpts());

                // --- R148 · MISRA C:2025 Rule 20.14 -------------------------------
                //
                // A conditional inclusion must be closed in the file that opened it.
                // Clang reports the *opening* directive as unterminated, which is
                // exactly where the guideline wants the finding: the #if is what was
                // written wrongly, and the #endif elsewhere is only the consequence.
                //
                // The companion diagnostic (#endif without #if) is deliberately NOT
                // matched: it is the same defect seen from the other end, and
                // reporting both would give two findings for one construct.
                if (id == clang::diag::err_pp_unterminated_conditional)
                {
                    // A genuine twin: MISRA C++ 19.1.2 states the same requirement,
                    // spelling out that #else and #elif must sit with their #if. That
                    // wider wording needs no wider detector, because a conditional
                    // whose #else is in another file is unterminated in the file that
                    // opened it and raises this same diagnostic — probed, not assumed.
                    reporter.report(
                        twin("R148", "R440"), info.getLocation(),
                        "This conditional inclusion is not closed in the file that "
                        "opens it. What the compiler sees then depends on the order "
                        "in which files are included, and neither the reader nor the "
                        "editor of either file can see the construct whole — close "
                        "it here.");

                    return;
                }

                // The other half of Rule 20.14, which the diagnostic above cannot see:
                // an #if and its #endif in one file, with an #else or #elif of it
                // written in a file included between them. Clang says only that the
                // branch has no #if in its own file -- which is also what it says of a
                // stray #else in a file nothing includes conditionally, a plain syntax
                // error that is the declined Dir 2.1's and not this rule's. Telling the
                // two apart needs the includer's directives, which the preprocessor
                // layer has; it decides once the unit has been read
                // (PreprocessorRules::check_orphan_branches).
                if ((id == clang::diag::pp_err_else_without_if) ||
                    (id == clang::diag::pp_err_elif_without_if))
                {
                    directives.orphan_branches.push_back(info.getLocation());

                    return;
                }

                // --- R143 · MISRA C:2025 Rule 20.9 --------------------------------
                //
                // An identifier the controlling expression of #if or #elif evaluates
                // while it is not defined, which the preprocessor quietly takes as zero.
                //
                // The token layer used to answer this from the condition as written, and
                // could only approximate what the rule asks: it did not know which
                // operands '&&', '||' and '?:' leave unevaluated, it read the operand of
                // a feature-test operator reached through a wrapper macro as an
                // identifier, it asked about an #elif no branch ever evaluates, and it
                // never saw an identifier a macro brings into the condition. The
                // compiler's own evaluator issues this warning at the one point the rule
                // is about -- an undefined identifier, evaluated -- so it is the exact
                // answer, and it is the answer the review of the rule used as its
                // oracle.
                //
                // An identifier spelled inside a standard header's own macro is the
                // library's doing, not the project's: the same reasoning that keeps
                // chapter 21's banned names quiet inside the library's macros.
                //
                // The compiler issues the warning for EVERY identifier left after macro
                // replacement, and two kinds of those are #define'd: a function-like
                // macro written without its argument list, which is not replaced, and a
                // macro that names itself, whose inner occurrence is not replaced again.
                // The rule asks only whether the identifier was defined before the
                // directive is evaluated, so both are compliant -- and the message would
                // say of them what is not true. They were never reported by the token
                // scan this replaced, and were the first time this mechanism was put to
                // a probe. The warning is issued during the evaluation, so the macro
                // table asked here is the one in force there.
                if (id == clang::diag::warn_pp_undef_identifier)
                {
                    if ((info.getNumArgs() == 0U) ||
                        (info.getArgKind(0U) != clang::DiagnosticsEngine::ak_identifierinfo) ||
                        (info.getArgIdentifier(0U) == nullptr))
                    {
                        return;
                    }

                    const clang::IdentifierInfo* const identifier = info.getArgIdentifier(0U);

                    if (identifier->hasMacroDefinition() ||
                        sources.isInSystemMacro(info.getLocation()))
                    {
                        return;
                    }

                    const std::string name = identifier->getName().str();

                    // A genuine twin: MISRA C++ 19.1.3 states the same requirement.
                    reporter.report(twin("R143", "R441"), info.getLocation(),
                                    "The identifier '" + name +
                                        "' is not defined where this condition is evaluated, "
                                        "so the preprocessor silently takes it as zero — a "
                                        "misspelled or missing configuration name selects the "
                                        "wrong branch with nothing to report it.");

                    return;
                }

                // --- R137 · MISRA C:2025 Rule 20.3 --------------------------------
                //
                // The rule applies after macro replacement, and the preprocessor is
                // what performs that replacement and then matches the result against
                // the two forms the language defines. Two outcomes reach here.
                //
                // Nothing that is a header name follows the directive at all --
                // MISRA's own `#define FILENAME file2.h` / `#include FILENAME`. The
                // compiler refuses the directive, so this is the only trace it leaves.
                // The same diagnostic is raised by __has_include and by #pragma GCC
                // dependency, which this rule is not about, so the directive is read
                // off the line.
                //
                // Or a header name is followed by something more: MISRA's `#include
                // BASE EXT`, where two string literals are left for the implementation
                // to glue together, or a stray token written after the name. Either
                // way the directive matches neither form, and Clang warns that it is
                // dropping the rest.
                //
                // What Clang accepts without either complaint IS one of the two forms:
                // a single string literal, or the tokens between a '<' and a '>' that
                // the implementation combines into one name -- which the C Standard
                // makes implementation-defined rather than undefined, so it is not this
                // rule's. A macro that leaves an angled name behind was reported until
                // 2026-10-16, because the shape of the expansion was then judged by the
                // token layer, which followed only a chain of one-token macros.
                if ((id == clang::diag::err_pp_expects_filename) ||
                    ((id == clang::diag::ext_pp_extra_tokens_at_eol) &&
                     names_include_directive(info)))
                {
                    clang::SourceLocation hash;
                    std::string           directive;

                    if (!directive_at(sources, info.getLocation(), hash, directive) ||
                        ((directive != "include") && (directive != "include_next")))
                    {
                        return;
                    }

                    // A genuine twin: MISRA C++ 19.2.2 states the same requirement,
                    // after macro replacement too.
                    reporter.report(
                        twin("R137", "R443"), hash,
                        (id == clang::diag::err_pp_expects_filename)
                            ? "What follows this include directive is not a header "
                              "name, even once its macros are replaced -- neither a "
                              "quoted name nor an angled one -- so the behaviour is "
                              "undefined and the toolchain is free to do anything "
                              "with it."
                            : "Something is left after the header name in this "
                              "include directive once its macros are replaced, so "
                              "it matches neither form the language defines. One "
                              "toolchain drops the rest and another does not: name "
                              "the header with one quoted or angled name and "
                              "nothing after it.");

                    return;
                }

                // --- R149 · MISRA C:2025 Rule 20.15 -------------------------------
                //
                // The operator that tests whether a macro is defined may not itself be
                // defined or undefined. Clang refuses both directives, so no macro
                // callback ever sees one and the name test on the preprocessor layer
                // could never be reached; this is where the attempt is visible. MISRA
                // C++ states no such rule, so a C++ unit's finding is dropped by the
                // reporter's language gate.
                //
                // Asked wherever the project wrote it, as the rest of the rule is since
                // 2026-10-17: the reporter turns away a system header, the predefines
                // and the command line, which are no file the project can edit.
                if (id == clang::diag::err_defined_macro_name)
                {
                    reporter.report(
                        "R149", info.getLocation(),
                        "'defined' is the operator that asks whether a macro is "
                        "defined, and it may not be defined or undefined itself: "
                        "doing so is undefined behaviour, which is why the compiler "
                        "refuses the directive.");
                    return;
                }

                // --- R351 · MISRA C++:2023 Rule 7.0.5 ----------------------------
                //
                // The rule applies within a conditional inclusion too, where every
                // operand has the type intmax_t or uintmax_t. Nothing is promoted
                // there, nothing floating exists, an unsigned operand never becomes
                // signed, and the first exception excuses every operand that is not
                // negative -- they are all constants -- so the one conversion the rule
                // can report is a negative value the usual arithmetic conversions make
                // unsigned. The preprocessor's evaluator says so at exactly that point,
                // naming the side and the value. It does not for an operand '&&', '||'
                // or '?:' leaves unevaluated, nor for the second and third operands of
                // a '?:', and a shift performs no usual arithmetic conversions. MISRA C
                // states no such rule, so the C++ unit alone is asked.
                if ((id == clang::diag::warn_pp_convert_to_positive) &&
                    (language == RuleLanguage::CPlusPlus) &&
                    !sources.isInSystemMacro(info.getLocation()))
                {
                    const bool right =
                        (info.getNumArgs() > 0U) &&
                        (info.getArgKind(0U) != clang::DiagnosticsEngine::ak_std_string) &&
                        (info.getRawArg(0U) != 0U);

                    std::string value;
                    if ((info.getNumArgs() > 1U) &&
                        (info.getArgKind(1U) == clang::DiagnosticsEngine::ak_std_string))
                    {
                        value = info.getArgStdStr(1U);
                    }

                    reporter.report(
                        "R351", info.getLocation(),
                        std::string("the ") + (right ? "right" : "left") +
                            " operand of this operator, in a conditional inclusion, is "
                            "negative and the other is unsigned, so the usual arithmetic "
                            "conversions make it unsigned" +
                            (value.empty() ? std::string() : " -- " + value + " --") +
                            " and the condition is evaluated on a large positive number. "
                            "Write both operands with one signedness, so that the condition "
                            "tests the value it appears to.");

                    return;
                }

                // --- R341 · MISRA C++:2023 Rule 6.8.1 ----------------------------
                //
                // An object reached outside its lifetime. Six of the compiler's
                // warnings are its own exact model of when a temporary dies at the end
                // of its full-expression -- lifetime extension, and what the library's
                // views, iterators and annotated functions keep a reference to -- and
                // re-deriving that model would be the poorer trade. Each is mapped to
                // one shape, and nothing is reported here: the AST layer reports only
                // where it can see an access through what the warning describes, and
                // only where the warning's own temporary is the one source the value
                // can have (rules_cpp_lifetime.cpp). That is why this is not "report
                // what the compiler reported", which is the declined Dir 2.1:
                //
                //   - a local variable initialized to refer to a temporary its own
                //     initialization destroys, through a reference, a pointer or a view
                //     (warn_dangling_variable, warn_dangling_lifetime_pointer) -- an
                //     access through it afterwards reaches no object at all;
                //   - the same left by an assignment (warn_dangling_pointer_assignment,
                //     warn_dangling_lifetime_pointer_assignment);
                //   - a return handing back storage of the function's own frame, or of
                //     a temporary (warn_ret_stack_addr_ref, warn_ret_local_temp_addr_ref)
                //     -- the shape the standard's Rule 6.8.2 example says is this rule's
                //     once it is not Rule 6.8.2's own syntax, which R342 reports.
                //
                // The pointer warning is also issued for an object made by 'new', whose
                // temporary is a member of a living object; the AST layer's test that
                // the variable itself is what binds the temporary keeps it out.
                if (language == RuleLanguage::CPlusPlus)
                {
                    const bool returned_to_tail_call =
                        (id == clang::diag::warn_ret_stack_addr_ref) &&
                        (info.getNumArgs() > 3U) &&
                        ((info.getArgKind(3U) == clang::DiagnosticsEngine::ak_uint) ||
                         (info.getArgKind(3U) == clang::DiagnosticsEngine::ak_sint)) &&
                        (info.getRawArg(3U) != 0U);

                    LifetimeDiagnostic record;
                    record.where = info.getLocation();

                    // Which instantiation the warning is about, if any: it carries the
                    // pattern's place, which every specialization of the template
                    // shares (RuleVisitor::lifetime_warning_applies).
                    if (compiler.hasSema())
                    {
                        for (const clang::Sema::CodeSynthesisContext& synthesis :
                             compiler.getSema().CodeSynthesisContexts)
                        {
                            if (synthesis.Entity != nullptr)
                            {
                                record.instantiating.push_back(
                                    synthesis.Entity->getCanonicalDecl());
                            }
                        }
                    }

                    if ((id == clang::diag::warn_dangling_variable) ||
                        (id == clang::diag::warn_dangling_lifetime_pointer))
                    {
                        record.kind = LifetimeWarning::DanglingVariable;
                        directives.lifetime.push_back(record);
                        return;
                    }

                    if ((id == clang::diag::warn_dangling_pointer_assignment) ||
                        (id == clang::diag::warn_dangling_lifetime_pointer_assignment))
                    {
                        record.kind = LifetimeWarning::DanglingAssignment;
                        directives.lifetime.push_back(record);
                        return;
                    }

                    if ((id == clang::diag::warn_ret_stack_addr_ref) && !returned_to_tail_call)
                    {
                        record.kind = LifetimeWarning::ReturnedLocal;
                        directives.lifetime.push_back(record);
                        return;
                    }

                    if (id == clang::diag::warn_ret_local_temp_addr_ref)
                    {
                        record.kind = LifetimeWarning::ReturnedTemporary;
                        directives.lifetime.push_back(record);
                        return;
                    }
                }

                // --- R112 · MISRA C:2025 Rule 11.10 -------------------------------
                //
                // The atomic qualifier must not be applied to void.
                //
                // This diagnostic covers every type _Atomic cannot qualify — arrays,
                // functions, qualified and sizeless types among them — and only the
                // incomplete-void case is this guideline. The formatted message is
                // what separates them, which is wording-dependent in a way the ID
                // match above is not; the corpus carries a fixture for each of the
                // neighbouring cases so that a Clang upgrade breaking this shows up
                // as a failing test rather than as silence.
                if (id == clang::diag::err_atomic_specifier_bad_type)
                {
                    llvm::SmallString<128> message;
                    info.FormatDiagnostic(message);

                    const std::string text(message.str());
                    if ((text.find("incomplete") != std::string::npos) &&
                        (text.find("'void'") != std::string::npos))
                    {
                        reporter.report(
                            "R112", info.getLocation(),
                            "The atomic qualifier is applied to 'void'. The Standard "
                            "gives an atomic void type no size and no alignment, so a "
                            "pointer to one cannot be assumed to share a "
                            "representation with a pointer to any other atomic type, "
                            "and converting between them may be undefined.");
                    }
                }
            }

        private:
            // The consumer that was installed before this one. It is owned when the
            // engine owned it and we took it over, and merely borrowed when it did
            // not; either way everything is forwarded so ordinary compiler output is
            // unaffected.
            std::unique_ptr<clang::DiagnosticConsumer> owned;
            clang::DiagnosticConsumer*                 next;
            Violations&                                out;
            const Catalog&                             catalog;

            // The unit's language, so the reporter can drop a finding whose rule
            // belongs to the other standard.
            RuleLanguage language;

            // Where an orphaned branch is recorded for the preprocessor layer.
            DirectiveDiagnostics& directives;

            // The warnings this unit turned into remarks because the build had not
            // asked for them; a remark of one of these is consumed, not forwarded.
            std::vector<unsigned> remapped;

            // The unit's compiler, whose Sema says what is being instantiated when a
            // lifetime warning arrives.
            clang::CompilerInstance& compiler;
        };
    } // namespace

    bool built_with_errors(const DirectiveDiagnostics& diagnostics,
                           const clang::SourceManager& sources, const clang::Decl* scope)
    {
        if (diagnostics.errors.empty() || (scope == nullptr))
        {
            return false;
        }

        // The stretch of the unit the declaration was written in, as the compiler read
        // it: a function a macro writes is the macro's expansion.
        const clang::SourceRange    range = scope->getSourceRange();
        const clang::SourceLocation begin =
            sources.getExpansionRange(range.getBegin()).getBegin();
        const clang::SourceLocation end = sources.getExpansionRange(range.getEnd()).getEnd();
        clang::SourceLocation       where;

        for (const ParseError& error : diagnostics.errors)
        {
            if (error.where.isInvalid() || begin.isInvalid() || end.isInvalid())
            {
                return true; // nowhere to place it, so it may be anywhere
            }

            where = sources.getExpansionLoc(error.where);

            // A fatal error before the end: nothing after it was diagnosed at all.
            if (error.fatal && !sources.isBeforeInTranslationUnit(end, where))
            {
                return true;
            }

            if (!sources.isBeforeInTranslationUnit(where, begin) &&
                !sources.isBeforeInTranslationUnit(end, where))
            {
                return true;
            }
        }

        return false;
    }

    bool error_may_follow(const DirectiveDiagnostics& diagnostics,
                          const clang::SourceManager& sources, clang::SourceLocation where)
    {
        const clang::SourceLocation place =
            where.isValid() ? sources.getExpansionLoc(where) : where;
        clang::SourceLocation error_at;

        for (const ParseError& error : diagnostics.errors)
        {
            if (error.where.isInvalid() || place.isInvalid())
            {
                return true; // nowhere to place it, so it may be anywhere
            }

            error_at = sources.getExpansionLoc(error.where);

            // An error at the place or after it, whatever its kind.
            if (!sources.isBeforeInTranslationUnit(error_at, place))
            {
                return true;
            }

            // A fatal one before it: from there on nothing is diagnosed, so an error
            // after the place would not have been seen.
            if (error.fatal)
            {
                return true;
            }
        }

        return false;
    }

    void install_diagnostic_rules(clang::CompilerInstance& compiler, Violations& out,
                                  const Catalog& catalog, DirectiveDiagnostics& directives)
    {
        clang::DiagnosticsEngine& diagnostics = compiler.getDiagnostics();

        /*
         *   The two warnings a rule reads but a build does not ask for by default:
         *   -Wundef (Rule 20.9) and the extra tokens after a directive (Rule 20.3, on
         *   by default but switched off by -w or -Wno-extra-tokens). Where the build
         *   has left one off, it is turned on as a REMARK -- not as a warning, because
         *   -Werror would then make it an error and a unit the build compiles would be
         *   counted as one that failed to parse. A remark is outside -w and -Werror
         *   alike, and it is consumed by the consumer below rather than shown. Where
         *   the build asked for the warning itself, its own setting stands, the
         *   diagnostic is forwarded as before, and the rule reads it on the way past.
         */
        std::vector<unsigned> remapped;

        for (const unsigned id :
             { static_cast<unsigned>(clang::diag::warn_pp_undef_identifier),
               static_cast<unsigned>(clang::diag::ext_pp_extra_tokens_at_eol) })
        {
            if (diagnostics.isIgnored(id, clang::SourceLocation()))
            {
                diagnostics.setSeverity(id, clang::diag::Severity::Remark,
                                        clang::SourceLocation());
                remapped.push_back(id);
            }
        }

        // And one a C++ unit's Rule 7.0.5 reads: a negative value the preprocessor's
        // evaluator makes unsigned. On by default, in no warning group, so only -w
        // switches it off -- and then it is a remark, consumed like the two above.
        if (compiler.getLangOpts().CPlusPlus)
        {
            const unsigned id = clang::diag::warn_pp_convert_to_positive;
            if (diagnostics.isIgnored(id, clang::SourceLocation()))
            {
                diagnostics.setSeverity(id, clang::diag::Severity::Remark,
                                        clang::SourceLocation());
                remapped.push_back(id);
            }
        }

        // And the six lifetime warnings a C++ unit's Rule 6.8.1 reads, all on by default.
        // They are turned into remarks only where the build silenced every warning of the
        // families they belong to -- -w, or -Wno-dangling -- because two of them do more
        // than report: while the pointer warning is on, the compiler runs its analysis of
        // views and iterators, and while the assignment warning is on, its analysis of
        // assignments, and each of those issues other warnings of the same families.
        // Turned on as a remark beside a sibling the build kept, either would add a
        // warning to the build's output, and under -Werror a parse failure. So where the
        // build kept some of the family and dropped others, nothing is turned on, and the
        // rule reads only what the build itself is shown.
        if (compiler.getLangOpts().CPlusPlus)
        {
            const unsigned lifetime_warnings[] = {
                static_cast<unsigned>(clang::diag::warn_dangling_variable),
                static_cast<unsigned>(clang::diag::warn_dangling_lifetime_pointer),
                static_cast<unsigned>(clang::diag::warn_dangling_pointer_assignment),
                static_cast<unsigned>(clang::diag::warn_dangling_lifetime_pointer_assignment),
                static_cast<unsigned>(clang::diag::warn_ret_stack_addr_ref),
                static_cast<unsigned>(clang::diag::warn_ret_local_temp_addr_ref)
            };

            llvm::SmallVector<clang::diag::kind, 64> family;
            static_cast<void>(diagnostics.getDiagnosticIDs()->getDiagnosticsInGroup(
                clang::diag::Flavor::WarningOrError, "dangling", family));
            static_cast<void>(diagnostics.getDiagnosticIDs()->getDiagnosticsInGroup(
                clang::diag::Flavor::WarningOrError, "return-stack-address", family));

            bool silenced = !family.empty();

            for (const clang::diag::kind id : family)
            {
                if (!diagnostics.isIgnored(id, clang::SourceLocation()))
                {
                    silenced = false;
                    break;
                }
            }

            for (const unsigned id : lifetime_warnings)
            {
                if (!diagnostics.isIgnored(id, clang::SourceLocation()))
                {
                    silenced = false;
                    break;
                }
            }

            if (silenced)
            {
                for (const unsigned id : lifetime_warnings)
                {
                    diagnostics.setSeverity(id, clang::diag::Severity::Remark,
                                            clang::SourceLocation());
                    remapped.push_back(id);
                }
            }
            else
            {
                // Some of the six silenced, and not the whole family: what they would
                // have said is not read, and the evidence says the guideline was
                // checked in part.
                for (const unsigned id : lifetime_warnings)
                {
                    if (diagnostics.isIgnored(id, clang::SourceLocation()))
                    {
                        directives.lifetime_partly_silenced = true;
                        break;
                    }
                }
            }
        }

        /*
         *   Ownership, and it is the one thing here that is easy to get wrong in a
         *   way that only shows up as a crash much later.
         *
         *   setClient() destroys the consumer the engine currently owns. Handing the
         *   new consumer a raw pointer to the old one and then calling setClient
         *   would therefore leave it forwarding to freed memory. takeClient() lifts
         *   ownership out first and returns null when the engine did not own it, in
         *   which case the pointer stays valid because somebody else is holding it.
         */
        std::unique_ptr<clang::DiagnosticConsumer> previous = diagnostics.takeClient();
        clang::DiagnosticConsumer* const           borrowed =
            previous ? nullptr : diagnostics.getClient();

        diagnostics.setClient(new DiagnosticRules(std::move(previous), borrowed, out, catalog,
                                                  compiler.getLangOpts().CPlusPlus
                                                      ? RuleLanguage::CPlusPlus
                                                      : RuleLanguage::C,
                                                  directives, std::move(remapped), compiler),
                              /* ShouldOwnClient */ true);
    }
} // namespace envy_ast
