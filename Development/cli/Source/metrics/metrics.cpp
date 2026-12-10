/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: metrics.cpp
* Description: Code metrics — size, function count and cyclomatic complexity.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <metrics/metrics.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Lex/Lexer.h>

#include <config/config.hpp>

namespace envy_ast
{
    namespace
    {
        /*
         *   How much one statement adds to a function's cyclomatic complexity.
         *
         *   The convention is stated in metrics.hpp and implemented here in one
         *   place, so the two cannot drift: a decision is a point where control can
         *   take more than one path, and `default` is not one — it is where control
         *   goes when no case matched, not a test of its own.
         */
        uint32_t decisions_in(const clang::Stmt* statement)
        {
            if (statement == nullptr)
            {
                return 0U;
            }

            switch (statement->getStmtClass())
            {
            case clang::Stmt::IfStmtClass:
            case clang::Stmt::ForStmtClass:
            case clang::Stmt::WhileStmtClass:
            case clang::Stmt::DoStmtClass:
            case clang::Stmt::CXXForRangeStmtClass:
            case clang::Stmt::CaseStmtClass:
            case clang::Stmt::CXXCatchStmtClass:
            case clang::Stmt::ConditionalOperatorClass:
            case clang::Stmt::BinaryConditionalOperatorClass:
                return 1U;

            default:
                break;
            }

            // The short-circuiting operators are decisions because they can skip
            // their right operand; the other binary operators are not.
            const clang::BinaryOperator* binary =
                llvm::dyn_cast<clang::BinaryOperator>(statement);

            if ((binary != nullptr) && ((binary->getOpcode() == clang::BO_LAnd) ||
                                        (binary->getOpcode() == clang::BO_LOr)))
            {
                return 1U;
            }

            return 0U;
        }

        /*
         *   Sum the decisions in a body. A lambda's body is counted into the function
         *   that writes it, which metrics.hpp states: it is code the reader of that
         *   function has to follow.
         */
        uint32_t complexity_of(const clang::Stmt* body)
        {
            uint32_t                        total = 1U; // the single entry path
            std::vector<const clang::Stmt*> pending;

            pending.push_back(body);

            const clang::Stmt* current = nullptr;

            while (!pending.empty())
            {
                current = pending.back();
                pending.pop_back();

                if (current == nullptr)
                {
                    continue;
                }

                total += decisions_in(current);

                for (const clang::Stmt* child : current->children())
                {
                    pending.push_back(child);
                }
            }

            return total;
        }

        /*
         *   The canonical path behind a file's spelling — the identity used to
         *   collapse one header measured by several translation units. Violation
         *   carries the same thing for the same reason.
         */
        std::string key_of_file(const clang::SourceManager& source_manager,
                                const clang::FileID&        id)
        {
            const clang::OptionalFileEntryRef entry = source_manager.getFileEntryRefForID(id);

            if (!entry.has_value())
            {
                return std::string();
            }

            const llvm::StringRef real = entry->getFileEntry().tryGetRealPathName();

            return real.empty() ? entry->getName().str() : real.str();
        }

        /*
         *   Measure one file's text: its size, its lines, and how many of those lines
         *   carry a token rather than only whitespace or a comment.
         *
         *   The lexer is raw and its comment retention is off, so comments produce no
         *   tokens at all and a comment-only line is simply a line nothing was lexed
         *   on. Tokens arrive in increasing offset order, which is what lets the line
         *   number be carried forward instead of being asked for per token — the
         *   per-token query is a binary search, and this runs over every file of
         *   every unit.
         */
        void measure_text(const clang::ASTContext& context, const clang::FileID& id,
                          FileMetric& out)
        {
            const clang::SourceManager& source_manager = context.getSourceManager();

            const std::optional<llvm::StringRef> buffer =
                source_manager.getBufferDataOrNone(id);

            if (!buffer.has_value())
            {
                return;
            }

            const llvm::StringRef text = buffer.value();

            out.bytes = static_cast<uint64_t>(text.size());

            // A file with no trailing newline still ends in a line, and an empty file
            // has none at all.
            out.lines = static_cast<uint32_t>(std::count(text.begin(), text.end(), '\n'));

            if (!text.empty() && (text.back() != '\n'))
            {
                ++out.lines;
            }

            clang::Lexer lexer(source_manager.getLocForStartOfFile(id), context.getLangOpts(),
                               text.begin(), text.begin(), text.end());

            lexer.SetCommentRetentionState(false);

            clang::Token token;
            size_t       scanned = 0U; // offset the line counter has reached
            uint32_t     line    = 1U;
            uint32_t     last    = 0U; // last line already counted as code
            uint32_t     code    = 0U;
            size_t       offset  = 0U;

            while (!lexer.LexFromRawLexer(token))
            {
                offset = static_cast<size_t>(source_manager.getFileOffset(token.getLocation()));

                if (offset > text.size())
                {
                    break;
                }

                while (scanned < offset)
                {
                    if (text[scanned] == '\n')
                    {
                        ++line;
                    }

                    ++scanned;
                }

                if (line != last)
                {
                    ++code;
                    last = line;
                }
            }

            out.code_lines = code;
        }

        /*
         *   The traversal. One pass gathers both halves: every file the unit declares
         *   anything in, and a measurement of every function defined in one of them.
         */
        class MetricsCollector : public clang::RecursiveASTVisitor<MetricsCollector>
        {
        public:
            MetricsCollector(clang::ASTContext& context, Metrics& out)
                : context(context), source_manager(context.getSourceManager()), out(out)
            {
            }

        public:
            // Instantiated templates carry the pattern's locations, so measuring them
            // would report one written function once per instantiation. The pattern
            // itself is an ordinary definition and is measured like any other.
            bool shouldVisitTemplateInstantiations() const
            {
                return false;
            }

            bool VisitDecl(clang::Decl* declaration)
            {
                if (declaration == nullptr)
                {
                    return true;
                }

                note_file(declaration->getLocation());

                return true;
            }

            bool VisitFunctionDecl(clang::FunctionDecl* function)
            {
                if ((function == nullptr) || !function->doesThisDeclarationHaveABody())
                {
                    return true;
                }

                // A template's body may not have been parsed at all: on the MSVC target
                // Clang delays it, and the declaration then answers yes above while
                // carrying no body to measure.
                const clang::Stmt* body = function->getBody();

                if (body == nullptr)
                {
                    return true;
                }

                const clang::SourceLocation location =
                    source_manager.getExpansionLoc(function->getLocation());

                if (location.isInvalid() || source_manager.isInSystemHeader(location))
                {
                    return true;
                }

                const clang::PresumedLoc presumed = source_manager.getPresumedLoc(location);

                if (presumed.isInvalid())
                {
                    return true;
                }

                const clang::FileID id = source_manager.getFileID(location);

                FunctionMetric metric;

                metric.file       = presumed.getFilename();
                metric.file_key   = key_of_file(source_manager, id);
                metric.name       = function->getQualifiedNameAsString();
                metric.line       = static_cast<uint32_t>(presumed.getLine());
                metric.parameters = static_cast<uint32_t>(function->getNumParams());
                metric.cyclomatic = complexity_of(body);
                metric.lines      = span_of(function);

                out.functions.push_back(std::move(metric));

                return true;
            }

        public:
            // The files worth measuring, in the order they were first seen.
            const std::vector<clang::FileID>& files() const
            {
                return ordered;
            }

        private:
            // How many lines the definition occupies, signature through closing brace.
            uint32_t span_of(const clang::FunctionDecl* function) const
            {
                const clang::SourceRange range = function->getSourceRange();

                const clang::PresumedLoc first = source_manager.getPresumedLoc(
                    source_manager.getExpansionLoc(range.getBegin()));

                const clang::PresumedLoc last = source_manager.getPresumedLoc(
                    source_manager.getExpansionLoc(range.getEnd()));

                if (first.isInvalid() || last.isInvalid())
                {
                    return 0U;
                }

                if (last.getLine() < first.getLine())
                {
                    return 0U;
                }

                return static_cast<uint32_t>(last.getLine() - first.getLine()) + 1U;
            }

            void note_file(const clang::SourceLocation& raw)
            {
                if (raw.isInvalid())
                {
                    return;
                }

                const clang::SourceLocation location = source_manager.getExpansionLoc(raw);

                if (location.isInvalid() || source_manager.isInSystemHeader(location))
                {
                    return;
                }

                const clang::FileID id = source_manager.getFileID(location);

                if (id.isInvalid() || !seen.insert(id).second)
                {
                    return;
                }

                // A virtual buffer — the predefined macros, the command line — is not a
                // file anyone can measure.
                if (!source_manager.getFileEntryRefForID(id).has_value())
                {
                    return;
                }

                ordered.push_back(id);
            }

        private:
            clang::ASTContext&          context;
            const clang::SourceManager& source_manager;
            Metrics&                    out;

            std::set<clang::FileID>    seen;
            std::vector<clang::FileID> ordered;
        };
    } // namespace

    void collect_metrics(clang::ASTContext& context, Metrics& out)
    {
        MetricsCollector collector(context, out);

        collector.TraverseDecl(context.getTranslationUnitDecl());

        const clang::SourceManager& source_manager = context.getSourceManager();

        FileMetric metric;

        for (const clang::FileID& id : collector.files())
        {
            metric = FileMetric();

            const clang::OptionalFileEntryRef entry = source_manager.getFileEntryRefForID(id);

            if (!entry.has_value())
            {
                continue;
            }

            metric.file     = entry->getName().str();
            metric.file_key = key_of_file(source_manager, id);

            measure_text(context, id, metric);

            out.files.push_back(std::move(metric));
        }
    }

    void merge_metrics(const std::vector<Metrics>& parts, Metrics& out)
    {
        out.files.clear();
        out.functions.clear();

        // A function is one written definition, wherever it was seen from. Two units
        // that include the same header each measure it, so identity is the physical
        // location plus the name — not the spelling of the path, which two units need
        // not agree on.
        std::map<std::string, FunctionMetric> functions;
        std::map<std::string, FileMetric>     files;

        std::string key;

        for (const Metrics& part : parts)
        {
            for (const FunctionMetric& function : part.functions)
            {
                key = function.file_key;
                key += '\0';
                key += std::to_string(function.line);
                key += '\0';
                key += function.name;

                functions.emplace(key, function);
            }

            for (const FileMetric& file : part.files)
            {
                files.emplace(file.file_key, file);
            }
        }

        // The file totals are recomputed from the functions that survived, never
        // summed across units: summing would multiply a header's functions by the
        // number of units that read it, which is exactly the duplication the merge
        // exists to undo.
        for (std::pair<const std::string, FileMetric>& file : files)
        {
            file.second.functions        = 0U;
            file.second.cyclomatic_total = 0U;
            file.second.cyclomatic_max   = 0U;
        }

        std::map<std::string, FileMetric>::iterator found;

        for (const std::pair<const std::string, FunctionMetric>& function : functions)
        {
            out.functions.push_back(function.second);

            found = files.find(function.second.file_key);

            if (found == files.end())
            {
                continue;
            }

            ++found->second.functions;

            found->second.cyclomatic_total += function.second.cyclomatic;

            found->second.cyclomatic_max =
                std::max(found->second.cyclomatic_max, function.second.cyclomatic);
        }

        for (const std::pair<const std::string, FileMetric>& file : files)
        {
            out.files.push_back(file.second);
        }

        // Deterministic order, for the same reason the violations have one: an
        // exported artefact must not depend on which thread finished first.
        std::sort(out.files.begin(), out.files.end(),
                  [](const FileMetric& left, const FileMetric& right)
                  { return left.file < right.file; });

        std::sort(out.functions.begin(), out.functions.end(),
                  [](const FunctionMetric& left, const FunctionMetric& right)
                  {
                      if (left.file != right.file)
                      {
                          return left.file < right.file;
                      }

                      if (left.line != right.line)
                      {
                          return left.line < right.line;
                      }

                      return left.name < right.name;
                  });
    }

    void filter_metrics(Metrics& metrics, const std::vector<std::string>& path_globs)
    {
        if (path_globs.empty())
        {
            return;
        }

        const auto excluded = [&path_globs](const std::string& path)
        {
            for (const std::string& glob : path_globs)
            {
                if (glob_match(glob, path))
                {
                    return true;
                }
            }

            return false;
        };

        metrics.files.erase(std::remove_if(metrics.files.begin(), metrics.files.end(),
                                           [&excluded](const FileMetric& file)
                                           { return excluded(file.file); }),
                            metrics.files.end());

        metrics.functions.erase(std::remove_if(metrics.functions.begin(),
                                               metrics.functions.end(),
                                               [&excluded](const FunctionMetric& function)
                                               { return excluded(function.file); }),
                                metrics.functions.end());
    }
} // namespace envy_ast
