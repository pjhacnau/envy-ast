/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: analyzer.cpp
* Description: Clang tooling driver implementation.
*
* Comment: One ClangTool run per translation unit, so a single parse failure is
*          isolated, reported, and reflected in the result without aborting the
*          rest of the run.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Parse a unit for the
*                                    target its compiler's
*                                    name states; refuse
*                                    driver errors
* 05.12.2026    Iaroslav Zaikin      Report a macro's
*                                    use-site violations at
*                                    each use, and name the
*                                    macro chain
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      std::min, max and clamp
*                                    bind the argument they
*                                    return on every library
********************************************************************************
*/

#include "analyzer.hpp"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_set>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/DiagnosticIDs.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Driver/ToolChain.h>
#include <clang/Driver/Types.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Lex/PPCallbacks.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Tooling/ArgumentsAdjusters.h>
#include <clang/Tooling/CompilationDatabase.h>
#include <clang/Tooling/JSONCompilationDatabase.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/IntrusiveRefCntPtr.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/VirtualFileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Triple.h>

#include <cache/cache.hpp>
#include <config/config.hpp>
#include <install/install.hpp>
#include <metrics/metrics.hpp>
#include <platform/platform.hpp>
#include <rules/rules.hpp>
#include <sourcetext/sourcetext.hpp>

namespace envy_ast
{
    /*
     *   Frontend plumbing: a consumer that runs the rule set once the AST is built,
     *   an action that installs it — together with the preprocessor-level detectors,
     *   which have to be attached before the source is read — and a factory that
     *   threads the shared violation sink through Clang's tooling API (which owns the
     *   action instances).
     */
    namespace
    {
        // Which language a translation unit is written in. envy-ast runs one rule set per
        // unit — the C detectors were written against a C syntax tree and say nothing
        // true about a C++ one (nine findings on 35 lines of ordinary C++, essentially
        // all wrong) — so the language decides which catalog's rules
        // may report on it. That gate is in RuleReporter; this only answers which
        // language it is, and which units to skip entirely.
        //
        // A '-x' flag is authoritative when the build states one — that is precisely how
        // a build says "compile this .c as C++" — and otherwise the extension decides,
        // through Clang's own driver table rather than a list of our own.
        enum class SourceLanguage
        {
            C,
            CPlusPlus,
            Unsupported
        };

        SourceLanguage language_from_type(clang::driver::types::ID id)
        {
            if ((id == clang::driver::types::TY_C) || (id == clang::driver::types::TY_PP_C) ||
                (id == clang::driver::types::TY_CHeader) ||
                (id == clang::driver::types::TY_PP_CHeader))
            {
                return SourceLanguage::C;
            }

            if ((id == clang::driver::types::TY_CXX) ||
                (id == clang::driver::types::TY_PP_CXX) ||
                (id == clang::driver::types::TY_CXXHeader) ||
                (id == clang::driver::types::TY_PP_CXXHeader))
            {
                return SourceLanguage::CPlusPlus;
            }

            return SourceLanguage::Unsupported;
        }

        SourceLanguage language_from_x_flag(const std::string& value)
        {
            if (value == "c")
            {
                return SourceLanguage::C;
            }

            if ((value == "c++") || (value == "cxx"))
            {
                return SourceLanguage::CPlusPlus;
            }

            return SourceLanguage::Unsupported;
        }

        /*
         *   The language a path's extension names, through Clang's own driver table
         *   rather than a list of our own.
         *
         *   Lifted out of language_from_commands so that a caller with no compile
         *   command -- a file named on the command line, or a survey of a directory
         *   walk -- asks the same table rather than a second copy of it.
         */
        SourceLanguage language_from_path(const std::string& file)
        {
            std::string extension = std::filesystem::path(file).extension().string();

            if (!extension.empty() && (extension.front() == '.'))
            {
                extension.erase(0U, 1U);
            }

            return language_from_type(clang::driver::types::lookupTypeForExtension(extension));
        }

        /*
         *   The same question asked of compile commands already in hand.
         *
         *   Split out so the per-unit run loop can answer it without going back to
         *   the database: it holds the commands under a lock it has already taken,
         *   and a second query would be a second lock for an answer it is sitting on.
         */
        SourceLanguage
        language_from_commands(const std::string&                                 file,
                               const std::vector<clang::tooling::CompileCommand>& commands)
        {
            std::size_t index = 0U;

            for (const clang::tooling::CompileCommand& command : commands)
            {
                for (index = 0U; index < command.CommandLine.size(); ++index)
                {
                    const std::string& argument = command.CommandLine[index];

                    if (argument == "-x")
                    {
                        if ((index + 1U) < command.CommandLine.size())
                        {
                            return language_from_x_flag(command.CommandLine[index + 1U]);
                        }

                        continue;
                    }

                    if (argument.rfind("-x", 0U) == 0U)
                    {
                        return language_from_x_flag(argument.substr(2U));
                    }
                }
            }

            return language_from_path(file);
        }

        SourceLanguage
        language_of_translation_unit(const std::string&                         file,
                                     const clang::tooling::CompilationDatabase& database)
        {
            return language_from_commands(file, database.getCompileCommands(file));
        }

        /*
         *   Records every file a translation unit reads, for the result cache.
         *
         *   What a unit was analysed *from* is what its cache key has to cover, and
         *   the header list is the half of that which cannot be known before the
         *   first parse. Clang hands it over during the same parse for nothing, so
         *   collecting it costs a run that is not caching only the push_back.
         *
         *   InclusionDirective rather than FileChanged: it fires once per directive
         *   with the file the search resolved to, including when the multiple-include
         *   optimisation then skips the file — which is still a dependency, since
         *   removing it would change the parse.
         *
         *   Recorded by the path the compiler resolved it to, never by the name the
         *   search built: under a relative -I that name is relative to the COMMAND's
         *   directory, and the cache reads the file back from the analyser's, where it
         *   is not -- so it digested to nothing at the first run and to nothing again
         *   at every later one, and a header that had changed was taken as unchanged.
         */
        class DependencyRecorder : public clang::PPCallbacks
        {
        public:
            explicit DependencyRecorder(std::vector<std::string>& out) : out(out)
            {
            }

        public:
            void InclusionDirective(clang::SourceLocation, const clang::Token&, llvm::StringRef,
                                    bool, clang::CharSourceRange,
                                    clang::OptionalFileEntryRef file, llvm::StringRef,
                                    llvm::StringRef, const clang::Module*, bool,
                                    clang::SrcMgr::CharacteristicKind) override
            {
                if (file.has_value())
                {
                    const llvm::StringRef real = file->getFileEntry().tryGetRealPathName();

                    out.emplace_back(real.empty() ? file->getName().str() : real.str());
                }
            }

        private:
            std::vector<std::string>& out;
        };

        /*
         *   std::min, std::max and std::clamp return a reference to one of their
         *   arguments -- the standard says which -- and Clang's lifetime analysis, which
         *   Rule 6.8.1 (R341) reads, learns that from [[lifetimebound]] on the
         *   parameters. MSVC's library and libc++ write the attribute; libstdc++ does
         *   not, so 'const int& r = std::max( 1, 2)' dangled unseen on Linux and was
         *   reported on Windows. The attribute is given to each such parameter the
         *   library left without it, as namespace std is closed, which is before any
         *   code of the project's can call them.
         */
        void mark_returned_arguments(clang::NamespaceDecl* space)
        {
            static const char* const RETURNS_AN_ARGUMENT[] = { "min", "max", "clamp" };

            clang::FunctionDecl* function = nullptr;

            for (clang::Decl* member : space->decls())
            {
                if (auto* inner = llvm::dyn_cast<clang::NamespaceDecl>(member))
                {
                    if (inner->isInline())
                    {
                        mark_returned_arguments(inner); // libc++'s std::__1
                    }
                    continue;
                }

                const auto* pattern = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                if ((pattern == nullptr) || (pattern->getIdentifier() == nullptr))
                {
                    continue;
                }

                const llvm::StringRef name = pattern->getName();
                if (std::none_of(std::begin(RETURNS_AN_ARGUMENT), std::end(RETURNS_AN_ARGUMENT),
                                 [&name](const char* candidate) { return name == candidate; }))
                {
                    continue;
                }

                // The overloads returning a reference; those taking an initializer_list
                // return a copy.
                function = pattern->getTemplatedDecl();
                if (!function->getReturnType()->isReferenceType())
                {
                    continue;
                }

                for (clang::ParmVarDecl* parameter : function->parameters())
                {
                    if (parameter->getType()->isReferenceType() &&
                        !parameter->hasAttr<clang::LifetimeBoundAttr>())
                    {
                        parameter->addAttr(clang::LifetimeBoundAttr::CreateImplicit(
                            function->getASTContext()));
                    }
                }
            }
        }

        class RuleConsumer : public clang::ASTConsumer
        {
        public:
            RuleConsumer(Violations& out, SymbolFacts& facts, UsageFacts& usage, uint32_t tu_id,
                         const Catalog& catalog, const MacroFacts& macros,
                         const DirectiveDiagnostics& diagnostics,
                         clang::Preprocessor& preprocessor, Metrics& metrics)
                : out(out), facts(facts), usage(usage), tu_id(tu_id), catalog(catalog),
                  macros(macros), diagnostics(diagnostics), preprocessor(preprocessor),
                  metrics(metrics)
            {
            }

        public:
            // Namespace std, as each part of it is closed: see mark_returned_arguments.
            bool HandleTopLevelDecl(clang::DeclGroupRef group) override
            {
                for (clang::Decl* declaration : group)
                {
                    auto* space = llvm::dyn_cast<clang::NamespaceDecl>(declaration);
                    if ((space != nullptr) && space->isStdNamespace())
                    {
                        mark_returned_arguments(space);
                    }
                }

                return true;
            }

            void HandleTranslationUnit(clang::ASTContext& context) override
            {
                run_rules(context, out, catalog, macros, preprocessor, diagnostics);

                set_analysis_phase("whole-program fact collection");

                // The whole-program phase sees both languages. Each fact records the
                // language of the unit it came from, and run_system_rules partitions
                // on that before any rule reads one — a C guideline and a C++
                // guideline cannot be answered from the same pool, because they do not
                // agree on what a name denotes. See SymbolFact::is_cpp.
                collect_symbol_facts(context, facts, usage, macros, tu_id, diagnostics);

                set_analysis_phase("metric collection");

                collect_metrics(context, metrics);
            }

        private:
            Violations&       out;
            SymbolFacts&      facts;
            UsageFacts&       usage;
            uint32_t          tu_id;
            const Catalog&    catalog;
            const MacroFacts& macros;

            // Where the parse failed, which the rules that answer from an absence read.
            // Recorded by the diagnostic surface as the unit is parsed, so complete by
            // the time the tree is handed over; owned by the action.
            const DirectiveDiagnostics& diagnostics;

            // Alive for as long as the frontend action is, which outlasts this
            // consumer; Rule 2.1's reachability analysis reads it.
            clang::Preprocessor& preprocessor;

            Metrics& metrics;
        };

        class RuleAction : public clang::ASTFrontendAction
        {
        public:
            RuleAction(Violations& out, SymbolFacts& facts, UsageFacts& usage, uint32_t tu_id,
                       const Catalog& catalog, std::vector<std::string>* headers,
                       Metrics& metrics, SourceLanguage expected, bool* contradiction,
                       HeaderMacroFacts* header_macros, MainMacroCandidates* main_macros,
                       bool* recovered, bool* lifetime_partial, uint32_t* trees_read)
                : out(out), facts(facts), usage(usage), tu_id(tu_id), catalog(catalog),
                  headers(headers), metrics(metrics), expected(expected),
                  contradiction(contradiction), header_macros(header_macros),
                  main_macros(main_macros), recovered(recovered),
                  lifetime_partial(lifetime_partial), trees_read(trees_read)
            {
            }

        public:
            std::unique_ptr<clang::ASTConsumer>
            CreateASTConsumer(clang::CompilerInstance& compiler, llvm::StringRef file) override
            {
                /*
                 *   The one point in the program where both answers to "what
                 *   language is this unit" exist at once, and therefore the only
                 *   place they can be compared.
                 *
                 *   `expected` was decided before the parse, from an -x flag or the
                 *   file extension; LangOpts is what the parse actually did. They
                 *   agree for every ordinary command line, INCLUDING a .c compiled
                 *   as C++ with -x c++, because the classifier honours -x.
                 *
                 *   They disagree only when the command line contradicts itself --
                 *   a standard naming one language on a file named for the other.
                 *   That is not a thing to recover from. The rule reporter gates on
                 *   the parse, correctly, so MISRA C rules then judge C++ source and
                 *   the run returns a compliance verdict about it. Measured: a .cpp
                 *   given -std=c11 drew R017, R042, R082 and R207 with one Mandatory
                 *   among them; and worse in the mirror, a .c given -std=c++17 was
                 *   judged only by MISRA C++ and reported "satisfies the plan" --
                 *   a clean bill of health on a file no MISRA C rule ever read.
                 *
                 *   So the unit is refused rather than judged. Returning null here
                 *   makes the frontend decline the file, which the runner counts as
                 *   a failure, which makes the run exit 3: the tool could not do the
                 *   job, and that is a different outcome from a project that does
                 *   not comply.
                 */
                if (expected != SourceLanguage::Unsupported)
                {
                    const SourceLanguage parsed = compiler.getLangOpts().CPlusPlus
                                                      ? SourceLanguage::CPlusPlus
                                                      : SourceLanguage::C;

                    if (parsed != expected)
                    {
                        const char* const named =
                            (expected == SourceLanguage::CPlusPlus) ? "C++" : "C";
                        const char* const actual =
                            (parsed == SourceLanguage::CPlusPlus) ? "C++" : "C";

                        std::cerr << "error: " << file.str() << " is " << named
                                  << " by its name, but the compile command parses it as "
                                  << actual
                                  << ". A language standard names its own language, so "
                                     "'-std=c11' on a .cpp file -- or '-std=c++17' on a .c "
                                     "file -- makes the parser read one language as the other, "
                                     "and the guidelines that then report are the wrong "
                                     "standard's. This unit is not analysed. Use --std, which "
                                     "is stated per language, or '-x' to say what the file "
                                     "really is.\n";

                        if (contradiction != nullptr)
                        {
                            *contradiction = true;
                        }

                        return nullptr;
                    }
                }

                static_cast<void>(file);

                // Preprocessor-level rules must be installed before the source is
                // preprocessed, which this is the last point before. They fill the
                // same per-unit violation list as the AST rules, just earlier — and
                // the macro facts below, which the AST rules then read.
                macros     = MacroFacts();
                directives = DirectiveDiagnostics();
                install_preprocessor_rules(compiler.getPreprocessor(), out, catalog, macros,
                                           directives, header_macros, main_macros);

                // What this unit reads, for the result cache. Nothing is collected
                // when the run is not caching.
                if (headers != nullptr)
                {
                    compiler.getPreprocessor().addPPCallbacks(
                        std::make_unique<DependencyRecorder>(*headers));
                }

                // The diagnostic surface, for the guidelines whose construct the
                // language itself rejects so that nothing of it reaches the tree, and
                // for the two the preprocessor's own evaluation answers exactly.
                install_diagnostic_rules(compiler, out, catalog, directives);

                return std::make_unique<RuleConsumer>(out, facts, usage, tu_id, catalog, macros,
                                                      directives, compiler.getPreprocessor(),
                                                      metrics);
            }

        private:
            Violations&    out;
            SymbolFacts&   facts;
            UsageFacts&    usage;
            uint32_t       tu_id;
            const Catalog& catalog;

            // Where to record the files this unit reads, or null when the run is not
            // caching. Owned by the worker, which outlives the action.
            std::vector<std::string>* headers;

            Metrics& metrics;

            // What the unit was classified as before it was parsed, or Unsupported
            // when the caller has no opinion -- which is how the corpus drives this
            // action, its fixtures being consistent by construction.
            SourceLanguage expected;

            // Set when the unit was refused for a self-contradictory command line.
            // Owned by the worker: ClangTool::run returns 0 for a file the frontend
            // declined, so without this the run would report the unit as analysed
            // and clean -- which is the one outcome worse than the defect it is
            // refusing.
            bool* contradiction;

            // Rule 2.5's header half, or null on a run that does not ask it
            // (--unused-header-macros). Owned by the worker, as `headers` is.
            HeaderMacroFacts* header_macros;

            // Rule 2.5's main-file half for a file the database compiles more than
            // once, answered for the file once every command has run; null for a file
            // compiled once. Owned by the worker.
            MainMacroCandidates* main_macros;

            // Filled during preprocessing, read once the unit is parsed. The action
            // outlives the consumer it creates, so a member is the right home; one
            // action is created per translation unit, so nothing is shared between
            // the worker threads.
            MacroFacts macros;

            // What the diagnostic surface records for the preprocessor layer to decide
            // at the end of the unit; the same lifetime, and the same reasoning.
            DirectiveDiagnostics directives;

            // Set when the parse reported an error the recovered-tree guard reads
            // (DirectiveDiagnostics::errors), or null when the caller does not ask.
            // Owned by the worker, which says so of the unit in the evidence.
            bool* recovered;

            // Set when the build silenced part of the lifetime warnings Rule 6.8.1 reads
            // (DirectiveDiagnostics::lifetime_partly_silenced), or null. The same owner.
            bool* lifetime_partial;

            // Counts the commands whose tree the rules read, or null. A command the
            // frontend never began -- its source missing, the driver refusing it, a
            // command line contradicting itself -- ends before this action does, so a
            // unit counting fewer than it has commands is one the rules did not read
            // whole (AnalysisResult::not_analysed_c_units). The same owner.
            uint32_t* trees_read;

        protected:
            void EndSourceFileAction() override
            {
                // Reached only once the source was begun and the tree handed to the
                // consumer: ParseAST hands it over whatever errors the parse reported.
                if (trees_read != nullptr)
                {
                    ++*trees_read;
                }

                // Every diagnostic of the parse has been reported by now, the one at the
                // end of the file included.
                if ((recovered != nullptr) && !directives.errors.empty())
                {
                    *recovered = true;
                }

                if ((lifetime_partial != nullptr) && directives.lifetime_partly_silenced)
                {
                    *lifetime_partial = true;
                }

                clang::ASTFrontendAction::EndSourceFileAction();
            }
        };

        /*
         *   What the compiler driver said about a unit's command line, before any of the
         *   unit was read.
         *
         *   **libTooling parses a unit whatever its driver said.** ToolInvocation::run
         *   builds the driver's compilation, takes the cc1 job out of it and runs the
         *   frontend on that job, and nothing on the way asks whether the driver reported
         *   an error -- the clang executable asks Compilation::containsError() before it
         *   runs a job; the tooling layer never does. So a Cortex-M unit parsed for the
         *   host drew "unsupported option '-mcpu=' for target 'x86_64-pc-windows-msvc'",
         *   had the option dropped from its cc1 job, and was analysed as x86 code: its
         *   findings were about a machine nothing in the build targets, and the one unit
         *   whose inline assembly x86 rejects was the only sign of it. The cc1 options are
         *   parsed on the same diagnostics engine (CompilerInvocation::CreateFromArgs), and
         *   their errors are ignored the same way: '-std=c++17' on a .c is reported, and the
         *   unit then parsed at C's default.
         *
         *   Installed as the tool's diagnostic consumer, which ToolInvocation hands the
         *   driver's engine, this sees every one of those diagnostics and keeps the errors;
         *   RuleActionFactory::runInvocation then refuses the unit before its frontend
         *   starts, and the worker names it with what was said. Warnings and notes are
         *   printed as they always were, by a printer of the driver's kind.
         *
         *   **A warning the build made an error is not an error of the command line.** A
         *   firmware build that compiles with -Werror and states '--specs=nano.specs' in
         *   its compile flags has the driver call that option unused -- a warning -- and
         *   -Werror promotes it: refusing every unit of such a build for what gcc accepts
         *   without a word would be refusing the build, not a contradiction in it. So a
         *   diagnostic that is a warning by nature, and an error only by the build's
         *   mapping, is printed as the warning it is, as Clang tells the two apart for its
         *   own "[-Werror,...]" tag.
         *
         *   Only the driver's engine reaches this: runInvocation hands the frontend no
         *   consumer, so the compiler instance prints the parse's diagnostics with the
         *   printer it always made for itself, from the unit's own options.
         */
        class DriverDiagnostics : public clang::DiagnosticConsumer
        {
        public:
            DriverDiagnostics() : printer(llvm::errs(), options)
            {
                // As the driver's own options have it unless told otherwise, so that a
                // warning still names its flag: "[-Wunused-command-line-argument]".
                options.ShowOptionNames = true;
            }

        public:
            void HandleDiagnostic(clang::DiagnosticsEngine::Level level,
                                  const clang::Diagnostic&        info) override
            {
                clang::DiagnosticConsumer::HandleDiagnostic(level, info);

                llvm::SmallString<256> text;
                info.FormatDiagnostic(text);

                // A note belongs to the diagnostic before it, which is where it is kept.
                if (level == clang::DiagnosticsEngine::Note)
                {
                    if (after_kept_error)
                    {
                        errors.back() += "; " + text.str().str();
                        return;
                    }

                    printer.HandleDiagnostic(level, info);
                    return;
                }

                after_kept_error = false;

                if (level >= clang::DiagnosticsEngine::Error)
                {
                    const clang::DiagnosticIDs& ids = *info.getDiags()->getDiagnosticIDs();

                    if ((level == clang::DiagnosticsEngine::Error) &&
                        ids.isWarningOrExtension(info.getID()) &&
                        !ids.isDefaultMappingAsError(info.getID()))
                    {
                        printer.HandleDiagnostic(clang::DiagnosticsEngine::Warning, info);
                        return;
                    }

                    errors.emplace_back(text.str());
                    after_kept_error = true;
                    return;
                }

                printer.HandleDiagnostic(level, info);
            }

            // Whether the driver reported an error of the command line, so that the unit
            // must not be parsed.
            bool refused() const
            {
                return !errors.empty();
            }

        public:
            // Each error as the driver worded it, a note it attached following it.
            std::vector<std::string> errors;

        private:
            clang::DiagnosticOptions     options;
            clang::TextDiagnosticPrinter printer;
            bool                         after_kept_error = false;
        };

        class RuleActionFactory : public clang::tooling::FrontendActionFactory
        {
        public:
            RuleActionFactory(Violations& out, SymbolFacts& facts, UsageFacts& usage,
                              uint32_t tu_id, const Catalog& catalog, Metrics& metrics,
                              std::vector<std::string>* headers  = nullptr,
                              SourceLanguage            expected = SourceLanguage::Unsupported,
                              bool*                     contradiction = nullptr,
                              HeaderMacroFacts*         header_macros = nullptr,
                              MainMacroCandidates*      main_macros   = nullptr,
                              bool* recovered = nullptr, bool* partial = nullptr,
                              uint32_t*                trees_read = nullptr,
                              const DriverDiagnostics* driver     = nullptr)
                : out(out), facts(facts), usage(usage), tu_id(tu_id), catalog(catalog),
                  metrics(metrics), headers(headers), expected(expected),
                  contradiction(contradiction), header_macros(header_macros),
                  main_macros(main_macros), recovered(recovered), lifetime_partial(partial),
                  trees_read(trees_read), driver(driver)
            {
            }

        public:
            std::unique_ptr<clang::FrontendAction> create() override
            {
                return std::make_unique<RuleAction>(out, facts, usage, tu_id, catalog, headers,
                                                    metrics, expected, contradiction,
                                                    header_macros, main_macros, recovered,
                                                    lifetime_partial, trees_read);
            }

            /*
             *   Reached once per command, after the driver has built the cc1 job and before
             *   the frontend reads a line: the one point a driver's error can stop the unit.
             *   Returning false is a failed command to ClangTool, and the worker sees the
             *   unit end with no tree read and the driver's errors in hand. Every later
             *   command of a unit already refused is refused with it, without being read:
             *   such a unit contributes nothing whatever its other commands would have said.
             */
            bool runInvocation(std::shared_ptr<clang::CompilerInvocation>     invocation,
                               clang::FileManager*                            files,
                               std::shared_ptr<clang::PCHContainerOperations> pch,
                               clang::DiagnosticConsumer*                     consumer) override
            {
                if (driver == nullptr)
                {
                    return clang::tooling::FrontendActionFactory::runInvocation(
                        std::move(invocation), files, std::move(pch), consumer);
                }

                if (driver->refused())
                {
                    return false;
                }

                return clang::tooling::FrontendActionFactory::runInvocation(
                    std::move(invocation), files, std::move(pch), nullptr);
            }

        private:
            Violations&               out;
            SymbolFacts&              facts;
            UsageFacts&               usage;
            uint32_t                  tu_id;
            const Catalog&            catalog;
            Metrics&                  metrics;
            std::vector<std::string>* headers;
            SourceLanguage            expected;
            bool*                     contradiction;
            HeaderMacroFacts*         header_macros;
            MainMacroCandidates*      main_macros;
            bool*                     recovered;
            bool*                     lifetime_partial;
            uint32_t*                 trees_read;

            // The driver's diagnostics of the unit's commands, or null when the caller
            // installs none -- the corpus, whose command lines are its own.
            const DriverDiagnostics* driver;
        };

        /*
         *   Pin every parse to the bundled Clang resource directory so its builtin
         *   headers (<stdarg.h>, <stddef.h>, …) are used, rather than whatever the
         *   host's default toolchain provides. Baked in at build time (see the
         *   ENVY_AST_CLANG_RESOURCE_DIR compile definition in
         *   Development/cli/CMakeLists.txt); a no-op if the definition is absent.
         */
        /*
         *   Resolved once, not per translation unit: this asks the filesystem, and
         *   a run analyses hundreds of units. Empty when neither location has it,
         *   in which case nothing is pinned and Clang mis-derives the resource dir
         *   from the executable's path — the failure this pinning exists to
         *   prevent, so the CLI checks for it before analysing rather than letting
         *   it show up as a spurious R021.
         */
        const std::string& resource_directory()
        {
#ifdef ENVY_AST_CLANG_RESOURCE_DIR
            static const std::string resolved =
                shipped_path("resource", ENVY_AST_CLANG_RESOURCE_DIR);
#else
            static const std::string resolved = shipped_path("resource", std::string());
#endif

            return resolved;
        }

        void pin_resource_dir(clang::tooling::ClangTool& tool)
        {
            const std::string& directory = resource_directory();
            if (directory.empty())
            {
                return;
            }

            const clang::tooling::CommandLineArguments extra = { "-resource-dir=" + directory };
            tool.appendArgumentsAdjuster(clang::tooling::getInsertArgumentAdjuster(
                extra, clang::tooling::ArgumentInsertPosition::BEGIN));
        }

        /*
         *   Whether a directory one of a unit's commands names cannot be made the
         *   working directory the unit is parsed in, and which, and why.
         *
         *   **ClangTool does not return this failure: it ends the process.** Told a
         *   directory it cannot enter, ClangTool::run calls llvm::report_fatal_error
         *   ("Cannot chdir into ..."), so a compilation database written on another
         *   machine, or left behind by a build tree that has since been deleted -- one
         *   stale entry among a thousand -- stopped the whole run with exit 0xC0000409,
         *   "LLVM ERROR" and no report for any unit, on every Windows. So it is asked
         *   first, and exactly as ClangTool asks it: setCurrentWorkingDirectory on a
         *   physical file system, which tests that the path is a directory and resolves
         *   it -- the same call, the same conversion of the name, so that a directory
         *   this lets through is one ClangTool enters. A file system of its own per
         *   command, because ClangTool resolves each command's directory against the one
         *   it started in, as this does.
         */
        bool
        find_unenterable_directory(const std::vector<clang::tooling::CompileCommand>& commands,
                                   std::string& directory, std::string& reason)
        {
            std::error_code ec;

            for (const clang::tooling::CompileCommand& command : commands)
            {
                ec = llvm::vfs::createPhysicalFileSystem()->setCurrentWorkingDirectory(
                    command.Directory);

                if (ec)
                {
                    directory = command.Directory;
                    reason    = ec.message();

                    return true;
                }
            }

            return false;
        }

        /*
         *   The target a compiler's name states, as Clang's own driver reads a name:
         *   'arm-none-eabi' from arm-none-eabi-gcc, or from its full Windows path ending
         *   arm-none-eabi-gcc.exe; nothing from gcc, cc, clang or cl. Empty when the name
         *   states none.
         *
         *   The clang executable puts this target on its own command line, and the tooling
         *   layer does not: its Driver is built for the host and given argv[0] only to find
         *   the driver MODE in. So a firmware build's database, whose every command begins
         *   with the cross compiler that builds it, had each unit parsed for the machine
         *   envy-ast happened to run on.
         *
         *   Clang's own helper for this, inferTargetAndDriverMode, adds the target only
         *   when LLVM's target registry knows it. Nothing registers a target in a tool
         *   that never generates code, so the registry here is empty; registered, it would
         *   know seven architectures at most, those the prebuilt LLVM was built with, and
         *   an avr-gcc or msp430-elf-gcc unit would still be read for the host. Parsing
         *   needs no back end: what the frontend knows of a target is Clang's own, so the
         *   question asked here is whether the prefix names an architecture at all.
         *   Measured: arm-none-eabi, avr, msp430-elf, riscv64-unknown-elf and
         *   aarch64-none-elf units each parse for their own machine. A name whose prefix
         *   names none ('my-wrapper-gcc') states no target, as Clang reads it.
         */
        std::string target_stated_by_name(const std::string& compiler)
        {
            const clang::driver::ParsedClangName parsed =
                clang::driver::ToolChain::getTargetAndModeFromProgramName(compiler);

            if (parsed.TargetPrefix.empty() ||
                (llvm::Triple(parsed.TargetPrefix).getArch() == llvm::Triple::UnknownArch))
            {
                return std::string();
            }

            return parsed.TargetPrefix;
        }

        // Whether a command line states its target itself, in either spelling the driver
        // accepts. It then wins over the compiler's name, as it does for the driver.
        bool states_target(const std::vector<std::string>& command_line)
        {
            for (std::size_t index = 1U; index < command_line.size(); ++index)
            {
                const std::string& argument = command_line[index];

                if ((argument.rfind("--target=", 0U) == 0U) || (argument == "-target") ||
                    (argument == "--target"))
                {
                    return true;
                }
            }

            return false;
        }

        /*
         *   A compilation database whose commands carry the target their compiler's name
         *   states, written as '--target=' right after the compiler.
         *
         *   A database rather than an arguments adjuster, because a unit's cache key is
         *   its command as the database returns it, and the key is meant to cover the
         *   command the unit is parsed with: an adjuster runs inside ClangTool::run, after
         *   the key was taken, so the target would decide the result without being in what
         *   the key says it was decided by. Every reader of the database -- the run, its
         *   cache and `describe` -- sees the same command.
         */
        class StatedTargetDatabase : public clang::tooling::CompilationDatabase
        {
        public:
            explicit StatedTargetDatabase(
                std::unique_ptr<clang::tooling::CompilationDatabase> base)
                : base(std::move(base))
            {
            }

        public:
            std::vector<clang::tooling::CompileCommand>
            getCompileCommands(llvm::StringRef file) const override
            {
                return with_stated_target(base->getCompileCommands(file));
            }

            std::vector<std::string> getAllFiles() const override
            {
                return base->getAllFiles();
            }

            std::vector<clang::tooling::CompileCommand> getAllCompileCommands() const override
            {
                return with_stated_target(base->getAllCompileCommands());
            }

        private:
            static std::vector<clang::tooling::CompileCommand>
            with_stated_target(std::vector<clang::tooling::CompileCommand> commands)
            {
                for (clang::tooling::CompileCommand& command : commands)
                {
                    if (command.CommandLine.empty() || states_target(command.CommandLine))
                    {
                        continue;
                    }

                    const std::string target =
                        target_stated_by_name(command.CommandLine.front());

                    if (!target.empty())
                    {
                        command.CommandLine.insert(command.CommandLine.begin() + 1,
                                                   "--target=" + target);
                    }
                }

                return commands;
            }

        private:
            std::unique_ptr<clang::tooling::CompilationDatabase> base;
        };

        /*
         *   A compile_commands.json, read the one way every caller reads it: Clang's own
         *   reader, and the target each compiler's name states. Null, with Clang's reason,
         *   when the reader refuses the file.
         */
        std::unique_ptr<clang::tooling::CompilationDatabase>
        load_compilation_database(const std::string& path, std::string& error_message)
        {
            std::unique_ptr<clang::tooling::CompilationDatabase> database =
                clang::tooling::JSONCompilationDatabase::loadFromFile(
                    path, error_message, clang::tooling::JSONCommandLineSyntax::AutoDetect);

            if (database == nullptr)
            {
                return nullptr;
            }

            return std::make_unique<StatedTargetDatabase>(std::move(database));
        }

        bool is_excluded(const std::string& path, const std::vector<std::string>& globs)
        {
            for (const std::string& glob : globs)
            {
                if (glob_match(glob, path))
                {
                    return true;
                }
            }
            return false;
        }

        // One finding per place, however many translation units reached it.
        //
        // Reporting scope is every file the project owns, so a header included by
        // thirteen units yields thirteen identical findings — the same construct seen
        // thirteen times, not thirteen defects. They are collapsed here rather than in
        // RuleReporter because no single unit can see the others.
        //
        // The key is the canonical path rather than the spelling: two units can name one
        // header differently, and comparing spellings would leave duplicates behind.
        // That is the same lesson Rule 8.5 taught the whole-program engine.
        void drop_duplicate_locations(Violations& violations)
        {
            std::unordered_set<std::string> seen;
            std::string                     key;

            violations.erase(std::remove_if(violations.begin(), violations.end(),
                                            [&](const Violation& violation)
                                            {
                                                key = violation.rule_id;
                                                key += '\0';
                                                key += violation.file_key.empty()
                                                           ? violation.file
                                                           : violation.file_key;
                                                key += '\0';
                                                key += std::to_string(violation.line);
                                                key += '\0';
                                                key += std::to_string(violation.column);
                                                key += '\0';
                                                key += violation.message;
                                                key += '\0';
                                                key += violation.written_at;

                                                return !seen.insert(key).second;
                                            }),
                             violations.end());
        }

        // A worker's share of the collapse drop_duplicate_locations makes over the merged
        // set: a finding that is an EXACT copy of one this worker has already kept --
        // every field the same, its spelling of the file included -- is not kept again.
        //
        // A header is judged by every unit that reads it, so its findings arrive once
        // per unit. That has always been true of the syntax tree's findings, and since
        // 2026-10-16 it is true of the preprocessor layer's as well, which judges a
        // header's every directive and comment: on musl, whose own headers are the
        // project's and are read by 1 315 units, the copies made the merge and the
        // sort after it a quarter of the run.
        //
        // Only an exact copy, so the result cannot depend on which worker saw a unit or
        // in what order. Two copies that differ in any field -- one header spelled two
        // ways by two units -- are both kept and left to the merged set's sort and
        // collapse, which is the one place that may choose between them.
        void keep_unseen_violations(Violations& from, Violations& into,
                                    std::unordered_set<std::string>& kept)
        {
            std::string key;

            for (Violation& violation : from)
            {
                key = violation.rule_id;
                key += '\0';
                key += violation.file;
                key += '\0';
                key += violation.file_key;
                key += '\0';
                key += std::to_string(violation.line);
                key += '\0';
                key += std::to_string(violation.column);
                key += '\0';
                key += violation.message;
                key += '\0';
                key += violation.written_at;

                // And the macro chain, since a copy is exact only with it. A literal written
                // in a header's macro arrives from every unit that expands it, each copy
                // naming its own expansion; keeping whichever this worker met first made
                // the report depend on which units the worker was given. All of them reach
                // the collapse after the sort, which keeps the first in its order.
                for (const RelatedLocation& place : violation.related)
                {
                    key += '\0';
                    key += place.file;
                    key += ':';
                    key += std::to_string(place.line);
                    key += ':';
                    key += std::to_string(place.column);
                }

                if (kept.insert(key).second)
                {
                    into.push_back(std::move(violation));
                }
            }
        }

        // One header definition of Rule 2.5's header half, as one string: every field,
        // so that only an exact copy is ever recognised as one.
        std::string header_macro_key(const HeaderMacroFact& fact)
        {
            std::string key = fact.name;

            key += '\0';
            key += fact.file;
            key += '\0';
            key += fact.file_key;
            key += '\0';
            key += std::to_string(fact.line);
            key += '\0';
            key += std::to_string(fact.column);

            return key;
        }

        // Where a finding or a header definition physically is, as the collapse by
        // location reads it (drop_duplicate_locations).
        std::string place_key(const std::string& file, const std::string& file_key,
                              uint32_t line, uint32_t column)
        {
            std::string key = file_key.empty() ? file : file_key;

            key += '\0';
            key += std::to_string(line);
            key += '\0';
            key += std::to_string(column);

            return key;
        }

        // A worker's share of Rule 2.5's header half (--unused-header-macros): every
        // name its units used, and each header definition once however many of its
        // units read the header. An exact copy only, as keep_unseen_violations keeps
        // findings, so that what reaches the merge cannot depend on scheduling: on musl
        // every unit reads the same few hundred headers, and without this the merge
        // would carry each of their macros 1 315 times.
        void keep_unseen_header_macros(HeaderMacroFacts&                from,
                                       std::vector<HeaderMacroFact>&    into,
                                       std::unordered_set<std::string>& kept,
                                       std::unordered_set<std::string>& uses)
        {
            for (HeaderMacroFact& fact : from.definitions)
            {
                if (kept.insert(header_macro_key(fact)).second)
                {
                    into.push_back(std::move(fact));
                }
            }

            for (std::string& name : from.uses)
            {
                uses.insert(std::move(name));
            }
        }

        /*
         *   Rule 2.5 over the program's project headers: every header definition whose
         *   name no unit used, reported once per place.
         *
         *   Put in one order first and stripped of exact copies -- two workers can each
         *   have kept one -- so that the findings do not depend on which worker saw a
         *   unit. A place the per-unit check has already reported is left to it: a file
         *   can be one unit's main file and another's header, an amalgamation including
         *   a source, and its macro is one finding however many ways it was asked.
         */
        void answer_header_macros(std::vector<HeaderMacroFact>&          definitions,
                                  const std::unordered_set<std::string>& uses,
                                  const Violations& per_unit, const Catalog& catalog,
                                  Violations& out)
        {
            const auto fields = [](const HeaderMacroFact& fact)
            { return std::tie(fact.file, fact.line, fact.column, fact.name, fact.file_key); };

            std::sort(definitions.begin(), definitions.end(),
                      [&fields](const HeaderMacroFact& a, const HeaderMacroFact& b)
                      { return fields(a) < fields(b); });

            definitions.erase(
                std::unique(definitions.begin(), definitions.end(),
                            [&fields](const HeaderMacroFact& a, const HeaderMacroFact& b)
                            { return fields(a) == fields(b); }),
                definitions.end());

            std::unordered_set<std::string> reported;

            for (const Violation& violation : per_unit)
            {
                if (violation.rule_id == "R055")
                {
                    reported.insert(place_key(violation.file, violation.file_key,
                                              violation.line, violation.column));
                }
            }

            definitions.erase(std::remove_if(definitions.begin(), definitions.end(),
                                             [&reported](const HeaderMacroFact& fact)
                                             {
                                                 return reported.count(place_key(
                                                            fact.file, fact.file_key, fact.line,
                                                            fact.column)) != 0U;
                                             }),
                              definitions.end());

            report_unused_header_macros(definitions, uses, catalog, out);
        }

        void drop_unreported_paths(Violations&                     violations,
                                   const std::vector<std::string>& globs)
        {
            if (globs.empty())
            {
                return;
            }

            violations.erase(std::remove_if(violations.begin(), violations.end(),
                                            [&](const Violation& violation)
                                            { return is_excluded(violation.file, globs); }),
                             violations.end());
        }

        /*
         *   Count every finding of a guideline the plan disapplies, per rule, and remove
         *   it.
         *
         *   Both finding producers let such a finding through with the category
         *   "Disapplied" — only a guideline the standard itself withdrew is dropped at
         *   the source — and this is where it stops. **It must stop before anything
         *   judges the run**: summarize_compliance reads every category other than
         *   Mandatory and Advisory as Required, so one that leaked would fail the
         *   build, print on stdout and ship in the SARIF.
         *
         *   @p counts may be null for a caller that wants the findings gone and has no
         *   use for the figures.
         */
        void withhold_plan_disapplied(Violations&                      violations,
                                      std::map<std::string, uint32_t>* counts)
        {
            violations.erase(std::remove_if(violations.begin(), violations.end(),
                                            [counts](const Violation& violation)
                                            {
                                                if (violation.category != "Disapplied")
                                                {
                                                    return false;
                                                }

                                                if (counts != nullptr)
                                                {
                                                    ++(*counts)[violation.rule_id];
                                                }

                                                return true;
                                            }),
                             violations.end());
        }

        /*
         *   Remove every finding of the named rules.
         *
         *   Its one caller is the whole-program withholding below: a run of fewer than
         *   two units cannot answer 2.3, 2.4, 2.8, 8.7 or 8.9, so those are dropped
         *   rather than reported wrongly. It is **not** a rule-selection mechanism and
         *   there is no longer any user-facing input to it — that is the plan's job
         *   alone.
         */
        void drop_rules(Violations& violations, const std::vector<std::string>& disabled)
        {
            if (disabled.empty())
            {
                return;
            }
            violations.erase(std::remove_if(violations.begin(), violations.end(),
                                            [&](const Violation& violation)
                                            {
                                                return std::find(
                                                           disabled.begin(), disabled.end(),
                                                           violation.rule_id) != disabled.end();
                                            }),
                             violations.end());
        }

        /*
         *   The deepest directory holding every one of a set of files.
         *
         *   Each file is taken as Clang's database reader already resolved it --
         *   against its entry's `directory`, with `.` and `..` removed -- and then made
         *   normal lexically, never through the filesystem: the answer is
         *   a statement about how the build SPELLS its sources, which is what a
         *   deviation anchor is later compared with, and asking the disk could answer
         *   with a case or a resolved link that no path in the report carries.
         *
         *   Components are compared exactly, root name included. Two files on two
         *   drives -- or on one drive spelled `C:` and `c:` -- have no common directory,
         *   and the answer is then empty rather than a guess. A filesystem root that
         *   they do share is an answer and is returned as one; whether it is a useful
         *   place to keep a project's records is the caller's question.
         *
         *   **A file the reader left relative, or empty, makes the answer empty.** A
         *   `directory` that is itself relative, and an entry recovered from a
         *   malformed file, both reach here unresolved; making such a path absolute
         *   would resolve it against whatever directory `describe` happens to run in,
         *   which is not a fact about the build and is not the directory the run is
         *   later started in either. No answer is better than one that moves with the
         *   caller's working directory.
         */
        std::string deepest_common_directory(const std::vector<std::string>& files)
        {
            std::vector<std::filesystem::path> common;
            std::vector<std::filesystem::path> parts;
            std::filesystem::path              directory;
            bool                               first  = true;
            std::size_t                        shared = 0U;

            for (const std::string& file : files)
            {
                directory = std::filesystem::path(file);

                if (directory.empty() || !directory.is_absolute())
                {
                    return std::string();
                }

                directory = directory.lexically_normal().parent_path();

                parts.assign(directory.begin(), directory.end());

                // A trailing separator leaves an empty last element behind.
                while (!parts.empty() && parts.back().empty())
                {
                    parts.pop_back();
                }

                if (first)
                {
                    common = parts;
                    first  = false;

                    continue;
                }

                shared = 0U;

                while ((shared < common.size()) && (shared < parts.size()) &&
                       (common[shared] == parts[shared]))
                {
                    ++shared;
                }

                common.resize(shared);
            }

            std::filesystem::path joined;

            for (const std::filesystem::path& part : common)
            {
                joined /= part;
            }

            /* Nothing in common, which is another drive or no files at all -- or a
               root name alone ("C:"), which is not a directory until its root
               directory follows it. */
            if (!joined.has_root_directory())
            {
                return std::string();
            }

            return joined.generic_string();
        }

        /* Why a compilation database is not UTF-8, or nothing. JSON is UTF-8 by
           definition and Clang reads it so; envy-ast turns its `directory` and
           `file` into std::filesystem paths, which under the UTF-8 process code
           page throw on anything else. A file that cannot be opened says nothing
           here: Clang's reader is what reports that. */
        std::string database_encoding_problem(const std::string& path)
        {
            std::ifstream stream(path, std::ios::binary);

            if (!stream)
            {
                return std::string();
            }

            const std::string text((std::istreambuf_iterator<char>(stream)),
                                   std::istreambuf_iterator<char>());

            return utf8_problem(text);
        }

        // True while this thread runs a unit's analysis under run_unit_guarded, so
        // that an allocation failing there costs the unit and not the run.
        thread_local bool guarding_unit = false;
    } // namespace

    GuardedOutcome run_unit_guarded(const std::function<void()>& work, uint32_t& fault)
    {
        bool       out_of_memory = false;
        const bool enclosing     = guarding_unit;

        guarding_unit = true;

        const bool completed = run_guarded(
            [&]
            {
                try
                {
                    work();
                }
                catch (const std::bad_array_new_length&)
                {
                    // A size that overflowed, which is a defect rather than memory
                    // the machine could not give: left for the guard to name.
                    throw;
                }
                catch (const std::bad_alloc&)
                {
                    out_of_memory = true;
                }
            },
            fault);

        guarding_unit = enclosing;

        if (!completed)
        {
            return GuardedOutcome::Faulted;
        }

        return out_of_memory ? GuardedOutcome::OutOfMemory : GuardedOutcome::Completed;
    }

    bool allocation_failure_costs_one_unit()
    {
        return guarding_unit;
    }

    Violations analyze_source_file(const std::string&              path,
                                   const std::vector<std::string>& args, const Catalog& catalog,
                                   const std::string& boolean_type)
    {
        Violations  violations;
        SymbolFacts facts; // collected but unused: system rules need several files
        UsageFacts  usage;
        Metrics     metrics; // measured but discarded: this path returns findings only

        set_boolean_type(boolean_type);

        const clang::tooling::FixedCompilationDatabase database(".", args);
        clang::tooling::ClangTool                      tool(database, { path });
        pin_resource_dir(tool);

        RuleActionFactory factory(violations, facts, usage, 0U, catalog, metrics);
        tool.run(&factory);

        // The collapse every other path makes. Within one unit two layers can report
        // one construct in the same words: a constant written in a macro that a
        // directive and a statement both expand is judged by the preprocessor layer
        // and by the syntax tree, at the one place it was written. The product
        // reports it once, so the corpus must too.
        drop_duplicate_locations(violations);

        // No entry point hands out a finding the plan disapplied; see
        // withhold_plan_disapplied.
        withhold_plan_disapplied(violations, nullptr);
        sort_violations(violations);
        return violations;
    }

    Violations analyze_source_files(const std::vector<std::string>& paths,
                                    const std::vector<std::string>& args,
                                    const Catalog& catalog, bool unused_header_macros)
    {
        Violations                      violations;
        SymbolFacts                     facts;
        UsageFacts                      usage;
        Metrics                         metrics;
        HeaderMacroFacts                unit_header_macros;
        std::vector<HeaderMacroFact>    header_definitions;
        std::unordered_set<std::string> header_uses;
        std::unordered_set<std::string> kept_header_macros;

        const clang::tooling::FixedCompilationDatabase database(".", args);
        for (std::size_t index = 0U; index < paths.size(); ++index)
        {
            clang::tooling::ClangTool tool(database, { paths[index] });
            pin_resource_dir(tool);

            unit_header_macros = HeaderMacroFacts();

            RuleActionFactory factory(violations, facts, usage, static_cast<uint32_t>(index),
                                      catalog, metrics, nullptr, SourceLanguage::Unsupported,
                                      nullptr,
                                      unused_header_macros ? &unit_header_macros : nullptr);
            tool.run(&factory);

            keep_unseen_header_macros(unit_header_macros, header_definitions,
                                      kept_header_macros, header_uses);
        }

        run_system_rules(facts, usage, catalog, violations);

        // Rule 2.5's header half, as the database path asks it -- a group being a
        // program, and a group of one being none.
        if (unused_header_macros && (paths.size() >= 2U))
        {
            Violations header_half;

            answer_header_macros(header_definitions, header_uses, violations, catalog,
                                 header_half);

            violations.insert(violations.end(), std::make_move_iterator(header_half.begin()),
                              std::make_move_iterator(header_half.end()));
        }

        // The same collapse the compilation-database path makes: a header read by
        // several of these files was judged by every one of them. Test groups are the
        // only other place several units share a header, and they must behave the same
        // way or the corpus stops describing the product.
        drop_duplicate_locations(violations);
        withhold_plan_disapplied(violations, nullptr);
        sort_violations(violations);
        return violations;
    }

    std::string clang_resource_directory()
    {
        return resource_directory();
    }

    const std::vector<std::string>& incomplete_program_rules()
    {
        /*
         *   The whole-program rules that answer from the *absence* of a reference, and
         *   so cannot be answered at all by a run holding one translation unit.
         *
         *   Every other System rule compares declarations against each other and simply
         *   finds no pair to compare — 8.5, 8.6, 5.6 through 5.9 are silent on one unit
         *   and correct about it. These five instead read "nothing in this run refers to
         *   it" as "nothing in the program refers to it", which is true only when the run
         *   *is* the program.
         *
         *   Kept here rather than in the rules module because it is a statement about
         *   what a *run* can support, not about what a rule means.
         */
        static const std::vector<std::string> rules = {
            "R053", // 2.3  — a type the project never uses
            "R054", // 2.4  — a tag the project never writes
            "R058", // 2.8  — an object with linkage the project never uses
            "R084", // 8.7  — external linkage, referenced only by the defining file
            "R085"  // 8.9  — an object that could have block scope
        };

        return rules;
    }

    const std::vector<PartlyAnsweredRule>& partly_answered_program_rules()
    {
        // Kept beside the list above, and for the same reason: a statement about what a
        // run can support. Every entry must name a rule of that list.
        static const std::vector<PartlyAnsweredRule> rules = {
            { "R058", "an object declared in a block" } // 2.8 — the syntax tree's half
        };

        return rules;
    }

    const std::vector<PartlyAnsweredRule>& recovered_tree_rules(bool cpp)
    {
        // A statement about what a run holding a unit the compiler could not build whole
        // can support, beside the two above. What each still answers is said the same
        // way for both standards where the twins ask the same question of the tree. An
        // object of external linkage is not among what Rule 2.8 still answers: any unit
        // may name it, the recovered one among them (mark_lost_uses), and Rule 0.2.1
        // never asks about one.
        //
        // Rules 0.2.1 and 0.2.2 are not: in C++ an error before an object or a parameter
        // can cost it a use with no diagnostic of its own -- a member of a class
        // template of a type nothing declares makes every instantiation invalid, and
        // 'Holder< std::int32_t > h{ 0, s_used };' after it is dropped with the use in
        // it -- so in a C++ unit holding an error both stand down everywhere. Measured
        // on C, an error before an object costs it nothing, and Rule 9.6.5 kept every
        // return the cascade was given to drop. Rule 0.1.1 answers from a read a value
        // never gets, and stands down with them. Rule 6.8.1 answers from what a function
        // does NOT do between an end and a use -- a new value, an object created again
        // -- and stands down in a function holding an error, as Rule 9.6.5 does.
        static const char* const function_part =
            "a function with no error, ending before any fatal one";
        static const char* const object_part =
            "a local or internal object after every error, none fatal, in no function "
            "holding one";
        static const char* const                     unit_part = "a unit with no error";
        static const std::vector<PartlyAnsweredRule> c_rules   = {
            { "R018", function_part }, // 17.4
            { "R057", function_part }, // 2.7
            { "R058", object_part }    // 2.8
        };
        static const std::vector<PartlyAnsweredRule> cpp_rules = {
            { "R302", unit_part },     // 0.1.1
            { "R304", unit_part },     // 0.2.1
            { "R305", unit_part },     // 0.2.2
            { "R341", function_part }, // 6.8.1
            { "R390", function_part }  // 9.6.5
        };

        return cpp ? cpp_rules : c_rules;
    }

    const std::vector<PartlyAnsweredRule>& recovered_elsewhere_rules(bool cpp)
    {
        // Every unit of the standard compiled, so every object of internal or no
        // linkage is asked; one of external linkage is not, a unit of the other
        // language that recovered being able to name it.
        static const std::vector<PartlyAnsweredRule> c_rules = {
            { "R058", "a local or internal object" } // 2.8
        };
        static const std::vector<PartlyAnsweredRule> cpp_rules;

        return cpp ? cpp_rules : c_rules;
    }

    const std::vector<PartlyAnsweredRule>& not_analysed_rules(bool cpp, bool own_language)
    {
        // Kept beside the lists above, for the same reason: what a run can support. What a
        // unit not analysed may name is what mark_unseen_uses marks -- anything a header
        // declares, and a C object or function of external linkage -- so what each rule
        // still answers is the rest. Rule 8.7 asks only of an object or a function of
        // external linkage, all of which such a unit may name, and answers nothing: an
        // empty part. A C++ unit names nothing of C but through C language linkage, so
        // where only a C++ unit was not analysed a C typedef or tag, and a C header's
        // object of internal linkage, are asked as on any run.
        static const char* const                     no_header = "what no header declares";
        static const char* const                     internal = "an object of internal linkage";
        static const std::vector<PartlyAnsweredRule> c_rules  = {
            { "R053", no_header },                                               // 2.3
            { "R054", no_header },                                               // 2.4
            { "R058", "a local object, or an internal one no header declares" }, // 2.8
            { "R084", "" },                                                      // 8.7
            { "R085", internal }                                                 // 8.9
        };
        static const std::vector<PartlyAnsweredRule> c_rules_from_cpp = {
            { "R058", "a local or internal object" }, // 2.8
            { "R084", "" },                           // 8.7
            { "R085", internal }                      // 8.9
        };
        static const std::vector<PartlyAnsweredRule> cpp_rules = {
            { "R304", no_header }, // 0.2.1
            { "R306", no_header }, // 0.2.3
            { "R307", no_header }  // 0.2.4
        };
        static const std::vector<PartlyAnsweredRule> none;

        if (cpp)
        {
            return own_language ? cpp_rules : none;
        }

        return own_language ? c_rules : c_rules_from_cpp;
    }

    /*
     *   The body both entry points share: given a compilation database and the files
     *   to read from it, analyse them in parallel and run the whole-program phase.
     *
     *   The database is an interface, so it makes no difference here whether the
     *   compile commands came from a compile_commands.json or were assembled from
     *   flags the user typed. What *does* differ between the two is how trustworthy
     *   the file list is, and that is the caller's business, not this function's.
     */
    static AnalysisResult run_over_database(const clang::tooling::CompilationDatabase& database,
                                            const std::vector<std::string>&            files,
                                            const Catalog&                             catalog,
                                            const std::vector<std::string>& exclude_globs,
                                            const std::vector<std::string>& no_report_globs,
                                            UnitCache& cache, uint32_t jobs,
                                            const LanguageStandards& standards, bool progress,
                                            bool unused_header_macros)
    {
        AnalysisResult result;

        std::vector<std::string> targets;
        targets.reserve(files.size());
        for (const std::string& file : files)
        {
            if (is_excluded(file, exclude_globs))
            {
                continue;
            }

            // C and C++ are both analysed; anything else — assembly, Objective-C, a
            // resource script — is skipped rather than guessed at. Which rule set may
            // report on a unit is decided per unit by its language, in RuleReporter, so
            // a C++ unit never sees a C rule and vice versa.
            const SourceLanguage language = language_of_translation_unit(file, database);
            if (language == SourceLanguage::Unsupported)
            {
                ++result.skipped_units;
                continue;
            }

            if (language == SourceLanguage::CPlusPlus)
            {
                ++result.cpp_units;
            }

            targets.emplace_back(file);
        }
        result.translation_units = static_cast<uint32_t>(targets.size());

        // A database with sources but nothing envy-ast reads is not something to report
        // zero findings for: it is the wrong tool for that project, and saying so is the
        // useful answer.
        if (targets.empty() && (result.skipped_units > 0U))
        {
            result.no_supported_sources = true;
            return result;
        }

        // ClangTool::run sets its file system's working directory to each compile
        // command's directory, and over the default file system that is the PROCESS's
        // working directory: a chdir, restored afterwards. Run in parallel, those
        // changes race. The comment here once said a command's paths are absolute, so
        // parsing was unaffected -- but a database may say 'clang -c okunit.c', in a
        // directory of its own, and then the source, a relative -I and every header
        // under it were looked for wherever another worker had last moved the process:
        // measured, Lua's database and one such entry failed to read 'okunit.c' on two
        // runs of five, a clean run's verdict turning into a parse failure between two
        // invocations over identical input. So each tool is given a physical file
        // system of its own, whose working directory is its own and never the
        // process's, and nothing a worker does moves another's. The process's
        // directory is still restored after the pool, so that the function has no
        // working-directory side effect whatever a tool does.
        std::error_code             cwd_ec;
        const std::filesystem::path saved_cwd = std::filesystem::current_path(cwd_ec);

        // Analyse translation units in parallel: each has an independent Clang AST,
        // and the catalog is shared read-only, so the units do not interfere. The
        // only shared mutable access is the compilation database, touched when a
        // ClangTool is constructed (it copies out the file's compile command); that
        // is serialised, and the expensive parse — tool.run — runs unlocked. Each
        // worker fills its own partial result; the merge + stable sort afterwards
        // make the output independent of scheduling.
        unsigned hardware = (jobs > 0U) ? jobs : std::thread::hardware_concurrency();
        if (hardware == 0U)
        {
            hardware = 1U;
        }
        const size_t worker_count =
            std::min<size_t>(hardware, std::max<size_t>(targets.size(), 1U));

        struct Partial
        {
            Violations                   violations;
            SymbolFacts                  facts;
            UsageFacts                   usage;
            uint32_t                     parse_failures = 0U;
            std::vector<FaultedUnit>     faulted;
            std::vector<UnenterableUnit> unenterable;
            std::vector<RefusedUnit>     refused;
            uint32_t                     cache_hits   = 0U;
            uint32_t                     cache_misses = 0U;

            // Units of each language whose parse recovered from an error, so that the
            // rules answering from what a function lacks were asked only where the
            // compiler built the tree whole (AnalysisResult::recovered_c_units).
            uint32_t recovered_c   = 0U;
            uint32_t recovered_cpp = 0U;

            // Units of each language whose tree the rules never read
            // (AnalysisResult::not_analysed_c_units).
            uint32_t not_analysed_c   = 0U;
            uint32_t not_analysed_cpp = 0U;

            // C++ units whose build silenced part of Rule 6.8.1's lifetime warnings
            // (AnalysisResult::lifetime_partial_cpp_units).
            uint32_t lifetime_partial_cpp = 0U;

            // One entry per unit rather than one accumulated set: the merge has to
            // see the units apart to collapse a header measured by several of them.
            std::vector<Metrics> metrics;

            // Rule 2.5's header half, on a run asking --unused-header-macros: the
            // worker's header definitions, once each, and every name its units used.
            std::vector<HeaderMacroFact>    header_definitions;
            std::unordered_set<std::string> header_uses;
        };
        std::vector<Partial> partials(worker_count);
        std::atomic<size_t>  next_index(0U);

        // Units finished, for --progress. Separate from next_index, which counts
        // units *claimed*: with N workers running, N units are always claimed and
        // unfinished, so reporting the claim would promise work that has not been
        // done. A reader watching a bar wants what is behind them, not what is in
        // flight.
        std::atomic<size_t> finished(0U);
        std::mutex          progress_mutex;
        std::mutex          database_mutex;

        // One key per target, filled as the units are claimed. The sweep afterwards
        // deletes every entry that is not one of these, which is what keeps the cache
        // the size of the program rather than of its history. Sized up front and
        // written by index, so no worker ever touches another's slot.
        /*
         *   **Largest first.** Units are claimed from this vector in order, so whichever
         *   is claimed last is the one every other thread waits for; starting the long
         *   pole early is the whole of the LPT heuristic, and it only has to get the
         *   tail right.
         *
         *   The proxy is the source's size and it is a weak one — correlation with parse
         *   time is 0.28 on Lua, because a unit's cost is mostly the headers it pulls in
         *   (spdlog is seven files totalling 9 KB that take 2.3 s). Measured worth, in an
         *   interleaved A/B rather than back-to-back runs: **4 % on Lua**, nothing on
         *   musl. Less than the simulation over recorded per-unit times promised, because
         *   claiming units dynamically already recovers most of what a static list
         *   schedule would lose.
         *
         *   It is kept because it cannot cost anything: with fewer units than workers
         *   (ImGui 5, spdlog 7) everything starts at once whatever the order, and with far
         *   more (musl 1 315) the tail is one unit in a hundred per thread. What it helps
         *   is the ordinary shape — a few dozen units of uneven size.
         *
         *   Ties break on the path, so the order is a function of the input alone. The
         *   report does not depend on it: probed by reversing the whole list and
         *   re-running the ten reference builds to a byte-identical result.
         */
        std::vector<std::pair<std::uintmax_t, std::string>> by_cost;

        by_cost.reserve(targets.size());

        std::error_code size_ec;

        for (const std::string& target : targets)
        {
            const std::uintmax_t size = std::filesystem::file_size(target, size_ec);

            by_cost.emplace_back(size_ec ? 0U : size, target);
        }

        std::sort(by_cost.begin(), by_cost.end(),
                  [](const std::pair<std::uintmax_t, std::string>& lhs,
                     const std::pair<std::uintmax_t, std::string>& rhs)
                  {
                      if (lhs.first != rhs.first)
                      {
                          return lhs.first > rhs.first;
                      }

                      return lhs.second < rhs.second;
                  });

        for (std::size_t position = 0U; position < targets.size(); ++position)
        {
            targets[position] = std::move(by_cost[position].second);
        }

        std::vector<std::string> keys(targets.size());

        /*
         *   One line per unit finished, on stderr, for --progress, and the *count* is
         *   the figure an interface draws: a viewer must never work out how far a run
         *   has got, because it does not know what a translation unit is until this
         *   tells it.
         *
         *   Called wherever a unit is done with, so that every path through the
         *   worker's loop is counted: a unit answered from the cache is a unit
         *   finished, and reporting only the parsed ones made an incremental run
         *   appear to stall at whatever fraction had changed. The first cut of this
         *   sat inside the cache branch and therefore reported nothing at all on an
         *   ordinary run -- caught by running it -- and the second sat at the end of
         *   the loop body, which the cache branch, a faulted unit and a unit whose
         *   directory cannot be entered all leave early: a warm run printed no line
         *   at all.
         *
         *   Under a lock, because several workers finish at once and a torn line is a
         *   line nobody can parse. One lock per translation unit against a parse
         *   measured in tens of milliseconds, and only when it was asked for.
         */
        const auto report_finished = [&](size_t index)
        {
            if (!progress)
            {
                return;
            }

            const size_t done = finished.fetch_add(1U) + 1U;

            const std::lock_guard<std::mutex> lock(progress_mutex);

            std::cerr << "progress: " << done << '/' << targets.size() << ' ' << targets[index]
                      << '\n';
        };

        const auto worker = [&](size_t worker_id)
        {
            // Every finding this worker has already kept, in full -- see
            // keep_unseen_violations for why only an exact copy is dropped here. And
            // every header definition, the same way (keep_unseen_header_macros).
            std::unordered_set<std::string> kept;
            std::unordered_set<std::string> kept_header_macros;

            // A directory one of the unit's commands names and cannot be entered, and why.
            std::string unenterable_directory;
            std::string unenterable_reason;

            for (;;)
            {
                const size_t index = next_index.fetch_add(1U);
                if (index >= targets.size())
                {
                    break;
                }

                Violations                                  unit_violations;
                SymbolFacts                                 unit_facts;
                UsageFacts                                  unit_usage;
                Metrics                                     unit_metrics;
                HeaderMacroFacts                            unit_header_macros;
                MainMacroCandidates                         unit_main_macros;
                std::vector<std::string>                    unit_headers;
                std::vector<clang::tooling::CompileCommand> commands;
                std::unique_ptr<clang::tooling::ClangTool>  tool;
                {
                    const std::lock_guard<std::mutex> lock(database_mutex);
                    commands = database.getCompileCommands(targets[index]);
                    tool     = std::make_unique<clang::tooling::ClangTool>(
                        database, std::vector<std::string>{ targets[index] },
                        std::make_shared<clang::PCHContainerOperations>(),
                        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>(
                            llvm::vfs::createPhysicalFileSystem().release()));
                }

                const SourceLanguage unit_language =
                    language_from_commands(targets[index], commands);

                // A unit whose tree the rules never read, of its language: none of its
                // references is in the fact set (AnalysisResult::not_analysed_c_units).
                const auto count_not_analysed = [&]()
                {
                    ++((unit_language == SourceLanguage::CPlusPlus)
                           ? partials[worker_id].not_analysed_cpp
                           : partials[worker_id].not_analysed_c);
                };

                // Before the cache is asked, so that a fresh run and a cached one agree:
                // a unit served from the cache while its directory is gone would be
                // analysed by the one and not by the other.
                if (find_unenterable_directory(commands, unenterable_directory,
                                               unenterable_reason))
                {
                    partials[worker_id].unenterable.push_back(UnenterableUnit{
                        targets[index], unenterable_directory, unenterable_reason });
                    ++partials[worker_id].parse_failures;
                    count_not_analysed();
                    report_finished(index);
                    continue;
                }

                pin_resource_dir(*tool);

                // The language standard, per unit rather than per run. This is the
                // one flag a single command line cannot share: -std=c11 reaching a
                // .cpp does not mislabel the unit, it makes Clang parse C++ as C,
                // and the rules that then report are the other standard's. See
                // LanguageStandards in the header for what that was measured to do.
                //
                // A compilation database passes none of these and is untouched: it
                // states a standard per unit already, and overriding that would be
                // the same defect approached from the other side.
                if (!standards.c.empty() || !standards.cxx.empty())
                {
                    const std::string& wanted = (unit_language == SourceLanguage::CPlusPlus)
                                                    ? standards.cxx
                                                    : standards.c;

                    if (!wanted.empty())
                    {
                        const clang::tooling::CommandLineArguments chosen = { "-std=" +
                                                                              wanted };

                        tool->appendArgumentsAdjuster(clang::tooling::getInsertArgumentAdjuster(
                            chosen, clang::tooling::ArgumentInsertPosition::BEGIN));
                    }
                }

                // The compile command verbatim, which is half of what decides the
                // unit's result. A unit the database has no command for is not cached:
                // key_for would then be keying on the source alone, which is exactly
                // the mistake this is here to avoid.
                std::vector<std::string> command;
                if (commands.size() == 1U)
                {
                    command = commands.front().CommandLine;
                    command.emplace_back(commands.front().Directory);
                }

                const std::string key =
                    command.empty() ? std::string() : cache.key_for(targets[index], command);

                CachedUnit cached;
                if (!key.empty())
                {
                    keys[index] = key;

                    if (cache.load(key, cached))
                    {
                        // The unit's identity in the fact set is its position in *this*
                        // run's target list, and the entry was written under whatever
                        // position it had in the run that produced it. Rules 5.8 and 5.9
                        // key internal-linkage symbols by it, so a stale number would
                        // have two files' statics read as one entity's.
                        for (SymbolFact& fact : cached.facts)
                        {
                            fact.tu_id = static_cast<uint32_t>(index);
                        }
                        for (UsageFact& fact : cached.usage)
                        {
                            fact.tu_id = static_cast<uint32_t>(index);
                        }

                        partials[worker_id].parse_failures += cached.parse_failures;
                        if (cached.recovered_tree)
                        {
                            ++((unit_language == SourceLanguage::CPlusPlus)
                                   ? partials[worker_id].recovered_cpp
                                   : partials[worker_id].recovered_c);
                        }

                        if (cached.lifetime_partly_silenced)
                        {
                            ++partials[worker_id].lifetime_partial_cpp;
                        }

                        // Whole ranges rather than element by element: a worker appends
                        // a hundred units' worth here, and growing by doubling moves
                        // everything already in the vector each time.
                        Partial& partial = partials[worker_id];

                        keep_unseen_violations(cached.violations, partial.violations, kept);

                        partial.facts.insert(partial.facts.end(),
                                             std::make_move_iterator(cached.facts.begin()),
                                             std::make_move_iterator(cached.facts.end()));

                        partial.usage.insert(partial.usage.end(),
                                             std::make_move_iterator(cached.usage.begin()),
                                             std::make_move_iterator(cached.usage.end()));

                        partial.metrics.emplace_back(std::move(cached.metrics));

                        keep_unseen_header_macros(cached.header_macros,
                                                  partial.header_definitions,
                                                  kept_header_macros, partial.header_uses);

                        ++partials[worker_id].cache_hits;
                        report_finished(index);
                        continue;
                    }

                    ++partials[worker_id].cache_misses;
                }

                bool     contradiction    = false;
                bool     recovered        = false;
                bool     lifetime_partial = false;
                uint32_t trees_read       = 0U;

                // What the driver says of the unit's commands; a unit it reports an error
                // for is refused before it is read (DriverDiagnostics).
                DriverDiagnostics driver;
                tool->setDiagnosticConsumer(&driver);

                // A file the database compiles more than once answers Rule 2.5 for
                // its main file once, over every command (report_unused_main_macros).
                RuleActionFactory factory(
                    unit_violations, unit_facts, unit_usage, static_cast<uint32_t>(index),
                    catalog, unit_metrics, key.empty() ? nullptr : &unit_headers, unit_language,
                    &contradiction, unused_header_macros ? &unit_header_macros : nullptr,
                    (commands.size() > 1U) ? &unit_main_macros : nullptr, &recovered,
                    &lifetime_partial, &trees_read, &driver);

                /*
                 *   **A fault in one unit must not take the run with it.**
                 *
                 *   A static analyser is pointed at code its author has never
                 *   seen, and a defect in a detector — or in Clang's recovery from
                 *   a unit that does not compile — must cost that unit and nothing
                 *   more. The customer then gets every other finding plus the name
                 *   of the file to report, instead of a process that vanishes and
                 *   leaves them unable to tell whose fault it was.
                 *
                 *   The guard is a safety net, not a cure: a fault caught here is
                 *   still a defect and still has to be found.
                 */
                set_analysis_phase(nullptr);

                uint32_t             fault     = 0U;
                int                  exit_code = 0;
                const GuardedOutcome outcome =
                    run_unit_guarded([&] { exit_code = tool->run(&factory); }, fault);

                if (outcome != GuardedOutcome::Completed)
                {
                    // Whatever the unit produced before faulting is not trustworthy:
                    // it may be half a translation unit's worth of facts, and the
                    // whole-program phase would then reason about a program that does
                    // not exist. Drop it all and record the file. The same for a unit
                    // that ran out of memory, which is not a defect and is told apart.
                    const char* const phase = current_analysis_phase();
                    partials[worker_id].faulted.emplace_back(
                        targets[index], fault, (phase != nullptr) ? phase : "parsing",
                        unit_language == SourceLanguage::CPlusPlus,
                        outcome == GuardedOutcome::OutOfMemory);
                    count_not_analysed();
                    report_finished(index);
                    continue;
                }

                // **A unit whose tree the rules did not read is not one the run analysed**,
                // whatever ClangTool returned: a source missing from disk, a command the
                // driver refused, a command line contradicting itself -- each ends before
                // the frontend action does, and its references are nowhere in the fact
                // set. Every command of the unit is counted, so a unit compiled twice and
                // read once is one of these too.
                const bool analysed = trees_read >= std::max<size_t>(commands.size(), 1U);

                // A unit whose command line the driver reported an error for is named
                // with what the driver said, since that -- an option the target does not
                // have, and the target -- is what the user has to fix. The command it was
                // said of was not read, so the unit is counted below with every other
                // unit not analysed.
                if (driver.refused())
                {
                    partials[worker_id].refused.push_back(
                        RefusedUnit{ targets[index], driver.errors });
                }

                // A refused unit counts as a failure, and that is the point of
                // refusing it. ClangTool::run returns 0 for a file the frontend
                // declined, so without this line the run would exit 0 and report
                // "satisfies the plan" over a unit it never read -- a clean bill of
                // health nobody earned, which is worse than the wrong findings the
                // refusal exists to prevent. A unit not analysed is one whatever the
                // tool returned, so that no such run reads as complete.
                if ((exit_code != 0) || contradiction || !analysed)
                {
                    ++partials[worker_id].parse_failures;
                }

                // **And it contributes nothing**, as a unit that faulted and a unit whose
                // directory cannot be entered never did -- not even what a command of it
                // that was read produced. The rules that conclude from a reference nowhere
                // to be seen stand down for what such a unit may name (mark_lost_uses), and
                // what that is assumes the unit's own facts are not in the set: a source
                // compiled twice, one command read and the other refused, left the read
                // command's facts behind, and its own static object, typedef, tag and
                // main-file macro, used only under the refused configuration, were reported
                // as unused -- false, and counted in the part the evidence said was
                // checked. Never cached: a source the database compiles more than once has
                // no key, and a warm run would serve nothing where a fresh one says why.
                if (!analysed)
                {
                    count_not_analysed();
                    report_finished(index);
                    continue;
                }

                if (recovered)
                {
                    ++((unit_language == SourceLanguage::CPlusPlus)
                           ? partials[worker_id].recovered_cpp
                           : partials[worker_id].recovered_c);
                }

                if (lifetime_partial)
                {
                    ++partials[worker_id].lifetime_partial_cpp;
                }

                // Every command of the file has run, so only now is it known which of
                // its main file's macros none of them used. Empty for a file compiled
                // once, which reported its own as it went.
                report_unused_main_macros(unit_main_macros, unit_violations);

                if (!key.empty())
                {
                    // Written before the results are moved out of the unit's own
                    // vectors, which is the only point at which they are still whole.
                    CachedUnit entry;
                    entry.source         = targets[index];
                    entry.violations     = unit_violations;
                    entry.facts          = unit_facts;
                    entry.usage          = unit_usage;
                    entry.metrics        = unit_metrics;
                    entry.header_macros  = unit_header_macros;
                    entry.parse_failures = ((exit_code != 0) || contradiction) ? 1U : 0U;
                    entry.recovered_tree = recovered;
                    entry.lifetime_partly_silenced = lifetime_partial;

                    // Deduplicated: a header reached through several includes is one
                    // dependency, and a large unit reads the same few hundred over and
                    // over.
                    std::unordered_set<std::string> seen;
                    bool                            readable = true;
                    for (const std::string& header : unit_headers)
                    {
                        if (seen.insert(header).second)
                        {
                            entry.headers.emplace_back(header, digest_of_source_file(header));
                            readable = readable && !entry.headers.back().digest.empty();
                        }
                    }

                    // A header the cache cannot read back has no digest to compare, and
                    // an empty one matches an empty one: the entry would be served
                    // whatever the header came to hold. Not cached, which costs a parse.
                    if (readable)
                    {
                        cache.save(key, entry);
                    }
                }

                Partial& partial = partials[worker_id];

                keep_unseen_violations(unit_violations, partial.violations, kept);

                partial.facts.insert(partial.facts.end(),
                                     std::make_move_iterator(unit_facts.begin()),
                                     std::make_move_iterator(unit_facts.end()));

                partial.usage.insert(partial.usage.end(),
                                     std::make_move_iterator(unit_usage.begin()),
                                     std::make_move_iterator(unit_usage.end()));

                partial.metrics.emplace_back(std::move(unit_metrics));

                keep_unseen_header_macros(unit_header_macros, partial.header_definitions,
                                          kept_header_macros, partial.header_uses);

                report_finished(index);
            }
        };

        std::vector<std::thread> pool;
        pool.reserve(worker_count);
        for (size_t id = 0U; id < worker_count; ++id)
        {
            pool.emplace_back(worker, id);
        }
        for (std::thread& thread : pool)
        {
            thread.join();
        }

        // Every unit has been read, and a command the driver answered on stdout may
        // have set it to binary for the rest of the process: everything the run prints
        // from here on is envy-ast's own, and is text.
        restore_text_stdout();

        if (!cwd_ec)
        {
            std::filesystem::current_path(saved_cwd, cwd_ec);
        }

        // Every entry that is not one of this run's is a file that will never be read
        // again: a unit that has been edited, renamed or dropped from the build.
        cache.sweep(keys);

        SymbolFacts                     all_facts;
        UsageFacts                      all_usage;
        std::vector<Metrics>            all_metrics;
        std::vector<HeaderMacroFact>    all_header_definitions;
        std::unordered_set<std::string> all_header_uses;

        /*
         *   Sized before anything is moved in.
         *
         *   Without this each of the four grows by doubling, and every doubling moves
         *   everything already in it: on musl that is 312 000 SymbolFacts and 544 000
         *   UsageFacts, each holding several std::strings, moved a dozen times over.
         *   Two cheap passes over the partials replace that with one allocation each.
         */
        std::size_t total_violations = 0U;
        std::size_t total_facts      = 0U;
        std::size_t total_usage      = 0U;
        std::size_t total_metrics    = 0U;

        for (const Partial& partial : partials)
        {
            total_violations += partial.violations.size();
            total_facts += partial.facts.size();
            total_usage += partial.usage.size();
            total_metrics += partial.metrics.size();
        }

        result.violations.reserve(result.violations.size() + total_violations);
        all_facts.reserve(total_facts);
        all_usage.reserve(total_usage);
        all_metrics.reserve(total_metrics);

        for (Partial& partial : partials)
        {
            result.parse_failures += partial.parse_failures;
            result.recovered_c_units += partial.recovered_c;
            result.recovered_cpp_units += partial.recovered_cpp;
            result.not_analysed_c_units += partial.not_analysed_c;
            result.not_analysed_cpp_units += partial.not_analysed_cpp;
            result.lifetime_partial_cpp_units += partial.lifetime_partial_cpp;
            result.cache_hits += partial.cache_hits;
            result.cache_misses += partial.cache_misses;
            for (const FaultedUnit& unit : partial.faulted)
            {
                result.faulted_units.emplace_back(unit);
            }

            result.unenterable_units.insert(result.unenterable_units.end(),
                                            partial.unenterable.begin(),
                                            partial.unenterable.end());
            result.refused_units.insert(result.refused_units.end(), partial.refused.begin(),
                                        partial.refused.end());
            result.violations.insert(result.violations.end(),
                                     std::make_move_iterator(partial.violations.begin()),
                                     std::make_move_iterator(partial.violations.end()));

            all_facts.insert(all_facts.end(), std::make_move_iterator(partial.facts.begin()),
                             std::make_move_iterator(partial.facts.end()));

            all_usage.insert(all_usage.end(), std::make_move_iterator(partial.usage.begin()),
                             std::make_move_iterator(partial.usage.end()));

            all_metrics.insert(all_metrics.end(),
                               std::make_move_iterator(partial.metrics.begin()),
                               std::make_move_iterator(partial.metrics.end()));

            all_header_definitions.insert(
                all_header_definitions.end(),
                std::make_move_iterator(partial.header_definitions.begin()),
                std::make_move_iterator(partial.header_definitions.end()));

            all_header_uses.merge(partial.header_uses);
        }

        // By directory and then by file, whichever worker met them first, so that the
        // report says the same thing on every run and names each directory once.
        std::sort(
            result.unenterable_units.begin(), result.unenterable_units.end(),
            [](const UnenterableUnit& lhs, const UnenterableUnit& rhs)
            { return std::tie(lhs.directory, lhs.file) < std::tie(rhs.directory, rhs.file); });

        // By file, for the same reason.
        std::sort(result.refused_units.begin(), result.refused_units.end(),
                  [](const RefusedUnit& lhs, const RefusedUnit& rhs)
                  { return lhs.file < rhs.file; });

        // One written function is one entry however many units saw it, and a
        // file's totals are recomputed from what survives rather than summed —
        // see merge_metrics().
        merge_metrics(all_metrics, result.metrics);

        /*
         *   **The whole-program phase must not depend on the order the facts arrived
         *   in, so they are put in one before it runs.**
         *
         *   Several System rules answer "which of these declarations do I report at"
         *   by taking the first of a group, and a group is only as ordered as the
         *   vector it was built from. That vector is filled by the worker threads in
         *   whatever order they finish, and the individual rules sort their own groups
         *   afterwards — which settles the ordinary case but not a tie, since
         *   std::sort is not stable and two facts at the same location compare equal.
         *
         *   It went unnoticed for as long as the thread interleaving happened to be
         *   steady, and the result cache is what exposed it: a run that reuses a unit
         *   appends its facts at a different moment from one that parses it, and musl's
         *   __malloc_allzerop — defined by a weak_alias in two files — was then
         *   reported at whichever of the two the merge had put first. Same finding,
         *   same count, different line.
         *
         *   Sorting here rather than in each rule fixes the class instead of the
         *   instance, and it costs one sort of a vector the System phase is about to
         *   walk several times anyway.
         *
         *   **And the sort is stable, because the order was still not total.** One macro
         *   that writes a declaration and its definition writes both at the place it is
         *   expanded, with one name, one kind and one unit -- two facts this comparison
         *   called equal, and std::sort is free to swap. The phase kept one fact per
         *   place, so whether it kept the definition depended on the threads: six runs of
         *   one binary over 472 units of the corpus wrote three different reports, a Rule
         *   5.9 finding moving between two files and vanishing. The phase keeps both now,
         *   a definition first; and what is still equal comes from one unit, whose facts
         *   arrive together in the order its collector wrote them, parsed or cached alike
         *   -- which a stable sort keeps, so no tie is left to the scheduler.
         */
        const auto fact_order = [](const SymbolFact& a, const SymbolFact& b)
        {
            if (a.file != b.file)
            {
                return a.file < b.file;
            }
            if (a.line != b.line)
            {
                return a.line < b.line;
            }
            if (a.column != b.column)
            {
                return a.column < b.column;
            }
            if (a.name != b.name)
            {
                return a.name < b.name;
            }
            if (a.kind != b.kind)
            {
                return a.kind < b.kind;
            }
            if (a.tu_id != b.tu_id)
            {
                return a.tu_id < b.tu_id;
            }
            if (a.is_definition != b.is_definition)
            {
                return a.is_definition;
            }

            return !a.is_tentative && b.is_tentative;
        };

        const auto usage_order = [](const UsageFact& a, const UsageFact& b)
        {
            if (a.name != b.name)
            {
                return a.name < b.name;
            }
            if (a.kind != b.kind)
            {
                return a.kind < b.kind;
            }
            if (a.tu_id != b.tu_id)
            {
                return a.tu_id < b.tu_id;
            }

            return a.sole_function < b.sole_function;
        };

        std::stable_sort(all_facts.begin(), all_facts.end(), fact_order);
        std::stable_sort(all_usage.begin(), all_usage.end(), usage_order);

        // What a unit the compiler recovered may have cost the rest of the program -- an
        // object of external linkage it named, a header's object it shared -- which no
        // unit's own facts can say (mark_lost_uses). Read off the units' recovered
        // state, cached or parsed alike, and applied to the merged facts here, never to
        // a cache entry: whether a unit of the RUN recovered is not a property of any
        // one unit.
        //
        mark_lost_uses(all_facts, result.recovered_c_units > 0U,
                       result.recovered_cpp_units > 0U, false, false);

        // And what a unit the run did not analyse may name, which loses more: every
        // reference it holds rather than those an error dropped. Marked apart from the
        // above, which reads nothing it marks, so that on such a run the rules can be
        // asked once without it: what they then report and no longer do is what the
        // unit's absence withheld, and the CLI names those rules on stderr, as it names
        // what a run of one unit withholds. Asked only on such a run, of two units or
        // more -- one unit is withheld whole below.
        const bool unit_not_analysed =
            (result.not_analysed_c_units > 0U) || (result.not_analysed_cpp_units > 0U);
        Violations asked_whole;

        if (unit_not_analysed && (targets.size() >= 2U))
        {
            run_system_rules(all_facts, all_usage, catalog, asked_whole);
        }

        mark_lost_uses(all_facts, false, false, result.not_analysed_c_units > 0U,
                       result.not_analysed_cpp_units > 0U);

        // Whole-program ("System") rules run once, over the merged facts. Their findings
        // are held apart until the withholding below has been applied to them, and then
        // join the same violation set, so they are filtered and sorted like any other.
        Violations whole_program;
        run_system_rules(all_facts, all_usage, catalog, whole_program);

        // A rule is named as withheld only for a finding the report would have carried --
        // one the plan did not disapply, outside what --no-report drops: a vendor tree's
        // findings were owed to nobody (measured on an embedded build, which would otherwise
        // have named Rule 2.3 for findings in its vendor layer alone). Standing down only ever
        // removes a finding, so a rule the second asking reports fewer of is one that withheld
        // some.
        const auto owed = [&no_report_globs](const Violation& violation)
        {
            return (violation.category != "Disapplied") &&
                   (no_report_globs.empty() || !is_excluded(violation.file, no_report_globs));
        };

        if (!asked_whole.empty())
        {
            const auto reported = [&owed](const Violations& set, const std::string& rule_id)
            {
                return std::count_if(
                    set.begin(), set.end(), [&owed, &rule_id](const Violation& violation)
                    { return (violation.rule_id == rule_id) && owed(violation); });
            };

            for (const bool cpp : { false, true })
            {
                for (const PartlyAnsweredRule& part : not_analysed_rules(cpp, true))
                {
                    if (reported(asked_whole, part.rule_id) >
                        reported(whole_program, part.rule_id))
                    {
                        result.not_analysed_withheld_rules.push_back(part.rule_id);
                    }
                }
            }
        }

        // A unit reports the union keyword it writes for a union it does not define
        // itself, and the whole-program phase withdraws the finding where another unit's
        // own code defines it -- from the findings run_system_rules is handed, which here
        // are its own: the units' are asked here.
        withdraw_defined_union_keywords(all_facts, result.violations);

        // **A one-unit run cannot answer a question about the whole program.**
        //
        // Most of the System rules simply stay silent when there is nothing to compare
        // against — 8.5 and 8.6 need a second declaration before they can say anything.
        // The rules below are the exception, and the dangerous kind: they conclude from
        // the *absence* of a reference, so with one unit in the run every symbol the
        // rest of the program uses looks unused, and they report it. That is a false
        // positive, which this project treats as a defect, so they are withheld rather
        // than published with a caveat. The caller says so on stderr.
        //
        // Their findings are dropped whatever their category, a plan-disapplied one
        // included: it is withheld for the run's shape before the plan is asked. But
        // a rule is NAMED as withheld only for a finding the plan did not disapply —
        // the plan had already kept that one out of the report, so naming it would be
        // a warning no earlier run printed and about a finding nobody was owed.
        //
        // Only the whole-program phase's findings are withheld. Rule 2.8 has a half the
        // syntax tree answers as well -- an object declared in a block, which nothing
        // outside its function can name -- and one unit settles that half completely.
        if (targets.size() < 2U)
        {
            const std::vector<std::string> needs_whole_program = incomplete_program_rules();

            for (const std::string& rule_id : needs_whole_program)
            {
                if (std::any_of(whole_program.begin(), whole_program.end(),
                                [&rule_id](const Violation& violation)
                                {
                                    return (violation.rule_id == rule_id) &&
                                           (violation.category != "Disapplied");
                                }))
                {
                    result.withheld_rules.emplace_back(rule_id);
                }
            }

            drop_rules(whole_program, needs_whole_program);
        }

        // Rule 2.5 over the program's project headers, when the run asks for it. It
        // answers from the absence of a use, as the rules above do, so a run of one unit
        // cannot answer it either: the header half is withheld there, and named only
        // where it would have reported a finding the plan did not disapply -- the main
        // file's macros are answered per unit all the same.
        if (unused_header_macros)
        {
            Violations header_half;

            answer_header_macros(all_header_definitions, all_header_uses, result.violations,
                                 catalog, header_half);

            if (targets.size() < 2U)
            {
                result.header_macros_withheld = std::any_of(
                    header_half.begin(), header_half.end(), [](const Violation& violation)
                    { return violation.category != "Disapplied"; });
            }
            // And on a run holding a unit it did not analyse, which may use any macro by
            // its name -- a use is matched by name across the program, a test by #ifdef
            // included -- the header half is not asked either, and the evidence says Rule
            // 2.5 was checked for the main files' macros alone, named on stderr as for
            // one unit.
            else if (unit_not_analysed)
            {
                result.not_analysed_header_macros_withheld =
                    std::any_of(header_half.begin(), header_half.end(), owed);
            }
            else
            {
                whole_program.insert(whole_program.end(),
                                     std::make_move_iterator(header_half.begin()),
                                     std::make_move_iterator(header_half.end()));
            }
        }

        result.violations.insert(result.violations.end(),
                                 std::make_move_iterator(whole_program.begin()),
                                 std::make_move_iterator(whole_program.end()));

        // A header included by many units was judged by every one of them. Collapse
        // those to one finding per place before anything else looks at the set.
        //
        // Ordered first, because the collapse keeps the *first* of each group and two
        // duplicates need not be identical: one unit can spell a header's path
        // differently from another, and the survivor's spelling is what the report
        // shows and what the final sort orders on. Left to arrival order, "first" is
        // whichever worker thread finished earlier — which the result cache changes,
        // and which musl's calloc.c showed by moving between two runs of the same
        // source.
        sort_violations(result.violations);
        drop_duplicate_locations(result.violations);

        // Findings in code the project does not own are dropped *here*, after the
        // whole-program rules have run over the complete fact set. Dropping the unit
        // instead — which is what --exclude does — would leave those rules judging a
        // program with a hole in it, and they would report the application's own types
        // and symbols as unused because the code using them had gone missing.
        drop_unreported_paths(result.violations, no_report_globs);

        // What the plan disapplied is counted and removed here, and nowhere else: this
        // is the one point every finding reaches — from a parsed unit, from the cache,
        // from the whole-program phase, and on a run over sources named directly — and
        // it is after the two steps above, so a count is of findings the report would
        // otherwise have carried.
        withhold_plan_disapplied(result.violations, &result.withheld_by_plan);

        // Vendor code delivered with a project is part of the program and is
        // measured like the rest of it, but it is not the customer's to answer
        // for, so it is left out of what is reported — the same distinction the
        // findings draw.
        filter_metrics(result.metrics, no_report_globs);

        /*
         *   Sorted once, not twice.
         *
         *   The set was ordered before the collapse above, and everything between then
         *   and here removes elements without moving the survivors — a subsequence of a
         *   sorted sequence is sorted. So this second pass had nothing to reorder, and
         *   on musl it was a full sort of 45 739 findings on a five-field comparator for
         *   no effect.
         *
         *   The check is kept rather than the call simply deleted: it is linear, and it
         *   keeps this correct if a step that *does* reorder is ever added above. A
         *   report whose order depends on the pipeline's shape is a defect.
         */
        if (!std::is_sorted(result.violations.begin(), result.violations.end(),
                            violation_precedes))
        {
            sort_violations(result.violations);
        }

        return result;
    }

    AnalysisResult analyze_compilation_database(const std::string& compile_commands_path,
                                                const Catalog&     catalog,
                                                const std::vector<std::string>& exclude_globs,
                                                const std::vector<std::string>& no_report_globs,
                                                const std::string&              boolean_type,
                                                const std::string& cache_dir, uint32_t jobs,
                                                bool progress, bool unused_header_macros)
    {
        // Configuration for the whole run, set before any worker thread exists.
        set_boolean_type(boolean_type);

        const std::string encoding_problem = database_encoding_problem(compile_commands_path);

        if (!encoding_problem.empty())
        {
            AnalysisResult result;
            result.database_error   = true;
            result.database_problem = encoding_problem;
            return result;
        }

        // Each command with the target its compiler's name states (StatedTargetDatabase),
        // so that a cross compiler's unit is parsed for the machine it is built for.
        std::string                                          error_message;
        std::unique_ptr<clang::tooling::CompilationDatabase> database =
            load_compilation_database(compile_commands_path, error_message);

        if (database == nullptr)
        {
            AnalysisResult result;
            result.database_error = true;
            return result;
        }

        /* A DATABASE'S `directory` IS WHAT ITS RELATIVE PATHS MEAN, and it is where
           each unit is parsed: ClangTool makes it the working directory first. A
           stale one -- a database written on another machine, or left behind by a
           build tree that has since been deleted -- used to be warned about here as
           "not on this machine", on the reasoning that an entry whose paths are all
           absolute would still succeed. It did not: ClangTool, told a directory it
           cannot enter, ends the process through llvm::report_fatal_error, so the
           warning was followed by "LLVM ERROR: Cannot chdir into ..." and 0xC0000409,
           no unit analysed and no report written. Each unit's directories are asked
           now where it is about to be parsed, exactly as ClangTool asks them
           (find_unenterable_directory); a unit that cannot be parsed there is counted
           as a parse failure and named, once per directory, when the run ends, and
           every other unit is analysed. The warning went with it: it asked through
           std::filesystem, which on a process that is not UTF-8 reads the database's
           UTF-8 bytes in another code page, and so called a directory missing that
           Clang then entered. */
        UnitCache cache;
        if (!cache_dir.empty())
        {
            cache.open(cache_dir,
                       fingerprint_of_run(catalog, boolean_type, unused_header_macros));
        }

        // No standards: a compilation database states one per unit already.
        return run_over_database(*database, database->getAllFiles(), catalog, exclude_globs,
                                 no_report_globs, cache, jobs, LanguageStandards(), progress,
                                 unused_header_macros);
    }

    UnitSurvey survey_compilation_database(const std::string& compile_commands_path)
    {
        UnitSurvey survey;

        survey.problem = database_encoding_problem(compile_commands_path);

        if (!survey.problem.empty())
        {
            return survey;
        }

        std::string                                          error_message;
        std::unique_ptr<clang::tooling::CompilationDatabase> database =
            load_compilation_database(compile_commands_path, error_message);

        // The same reader `analyse` uses, deliberately: "is this valid JSON" and "does
        // Clang's compilation-database reader accept this" are different questions, and
        // the second is the one that decides whether a run is possible.
        if (database == nullptr)
        {
            survey.problem = error_message.empty()
                                 ? "the compilation database could not be read"
                                 : error_message;
            return survey;
        }

        survey.readable = true;

        const std::vector<std::string> files = database->getAllFiles();

        // Clang's reader has already resolved each `file` against its entry's
        // `directory`, which is how a run names the unit -- so the root is worked out
        // from the same spelling the analysis will report.
        survey.source_root = deepest_common_directory(files);

        for (const std::string& file : files)
        {
            const SourceLanguage language = language_of_translation_unit(file, *database);

            if (language == SourceLanguage::Unsupported)
            {
                ++survey.skipped;
                continue;
            }

            if (language == SourceLanguage::CPlusPlus)
            {
                ++survey.cpp;
            }
            else
            {
                ++survey.c;
            }

            ++survey.total;
        }

        return survey;
    }

    UnitSurvey survey_sources(const std::vector<std::string>& paths)
    {
        UnitSurvey survey;

        survey.readable = true;

        for (const std::string& path : paths)
        {
            const SourceLanguage language = language_from_path(path);

            if (language == SourceLanguage::Unsupported)
            {
                ++survey.skipped;
                continue;
            }

            if (language == SourceLanguage::CPlusPlus)
            {
                ++survey.cpp;
            }
            else
            {
                ++survey.c;
            }

            ++survey.total;
        }

        return survey;
    }

    AnalysisResult analyze_sources(const std::vector<std::string>& paths,
                                   const std::vector<std::string>& args, const Catalog& catalog,
                                   const std::vector<std::string>& exclude_globs,
                                   const std::vector<std::string>& no_report_globs,
                                   const std::string&              boolean_type,
                                   const LanguageStandards& standards, bool progress,
                                   bool unused_header_macros)
    {
        set_boolean_type(boolean_type);

        // One command line for every file, which is the whole difference between this
        // entry point and the database one: a compilation database states the flags per
        // unit, and this cannot. The caller is expected to have said so.
        //
        // The directory is the process's own rather than "." so that a relative -I the
        // user typed resolves against where they typed it, not against wherever a
        // ClangTool last left the working directory.
        std::error_code             cwd_ec;
        const std::filesystem::path here      = std::filesystem::current_path(cwd_ec);
        const std::string           directory = cwd_ec ? std::string(".") : here.string();

        const clang::tooling::FixedCompilationDatabase database(directory, args);

        // The direct-source path does not cache. Its whole reason for existing is
        // looking at code no build has been set up for, and a cache is worth having
        // where the same file list is analysed over and over — which is the database
        // case, and is where CI lives.
        UnitCache cache;

        // No --jobs on the direct-source path: it exists for a quick look at code no
        // build has been set up for, and the machine's own answer is the right one there.
        return run_over_database(database, paths, catalog, exclude_globs, no_report_globs,
                                 cache, 0U, standards, progress, unused_header_macros);
    }
} // namespace envy_ast
