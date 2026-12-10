/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_literals.cpp
* Description: Detectors for MISRA C:2025 chapter 7 (Literals and constants).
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

#include "literal_form.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // Chapter 7 owns the numeric literal nodes.
        //
        // These three rules are about how a constant is *written*, so both the spelling
        // and the finding belong at the place it was written — which is not the same
        // place it is used when the constant lives in a macro. Reporting at the
        // expansion site instead would put the finding on a line that contains no
        // constant at all, and repeat it for every use of the macro: Lua's
        // `yieldable(L)` and SQLite's SHA-1 round macros each carry one constant and are
        // expanded dozens of times. Reporting at the spelling location fixes both the
        // place and, with the duplicate collapsed, the count.
        bool RuleVisitor::VisitIntegerLiteral(clang::IntegerLiteral* literal)
        {
            // Every rule below reads the literal's spelling, so none of them may look
            // at a literal an instantiation manufactured — its location points into the
            // pattern, at text that is not a literal at all. The pattern is traversed
            // separately and is where these questions are answered.
            if (in_template_instantiation())
            {
                return true;
            }

            clang::SourceLocation written;
            if (!literal_written_at(literal->getBeginLoc(), written))
            {
                return true;
            }

            const std::string spelling = literal_spelling(literal->getBeginLoc());

            // Reported through the literal's own location, which the reporter resolves to
            // where it was written exactly as literal_written_at does, and which still
            // knows the macros the literal came through.
            static_cast<void>(written);

            check_octal_constant(spelling, literal->getBeginLoc());
            check_unsigned_suffix(literal, spelling, literal->getBeginLoc());
            check_literal_suffix(spelling, literal->getBeginLoc());
            check_long_long_suffix(literal, spelling, literal->getBeginLoc());

            return true;
        }

        bool RuleVisitor::VisitFloatingLiteral(clang::FloatingLiteral* literal)
        {
            if (in_template_instantiation())
            {
                return true;
            }

            clang::SourceLocation written;
            if (!literal_written_at(literal->getBeginLoc(), written))
            {
                return true;
            }

            static_cast<void>(written);

            check_literal_suffix(literal_spelling(literal->getBeginLoc()),
                                 literal->getBeginLoc());

            return true;
        }

        // Where a literal's form is to be reported: where it was written, which for a
        // literal spelled in a macro's replacement list is the macro definition.
        //
        // A literal made by the token-pasting operator was written nowhere. Its
        // spelling lives in the preprocessor's scratch buffer, which is not a file, so
        // until 2026-10-16 the reporter dropped every finding about one: CATU( 012)
        // with '#define CATU( x) x ## U' formed the octal constant 012U and nothing
        // said so. Such a literal is reported where the macro that formed it was
        // invoked, which is the line that has to change -- unless the macro that did
        // the pasting is a standard header's own, in which case the suffix, and
        // possibly the rest, is the library's doing, not the project's.
        //
        // Returns false when there is nowhere the project could change.
        bool RuleVisitor::literal_written_at(clang::SourceLocation  location,
                                             clang::SourceLocation& written) const
        {
            const clang::SourceManager& sources = context.getSourceManager();

            written = sources.getSpellingLoc(location);

            if (!sources.isWrittenInScratchSpace(written))
            {
                return true;
            }

            if (sources.isInSystemMacro(location))
            {
                return false;
            }

            written = sources.getExpansionLoc(location);

            return written.isValid();
        }

        // One construct written once is one finding, however many times a macro
        // carrying it is expanded. Every expansion resolves to the same spelling
        // location, so that location is what identifies the construct — and reporting
        // there puts the finding on the line that has to be changed, which the
        // expansion site does not even contain.
        //
        // Used by the rules that are about *what was written*: chapter 7's constants,
        // escape sequences, type names, extensions, an operator not to be written at all.
        // Chapter 10's operands were reported here too until their findings moved to the
        // use (report_at_use): an essential type is decided by the expression the macro
        // is expanded into, not by the text of its definition.
        void RuleVisitor::report_once(const std::string&    rule_id,
                                      clang::SourceLocation location, std::string message)
        {
            const clang::SourceLocation written =
                context.getSourceManager().getSpellingLoc(location);

            const std::pair<std::string, uint32_t> key(rule_id, written.getRawEncoding());
            if (!reported_literals.insert(key).second)
            {
                return;
            }

            // The location itself rather than its spelling, so that the reporter can name
            // the macro chain besides the place it reports at.
            reporter.report(rule_id, location, std::move(message),
                            RuleReporter::Placement::Written);
        }

        void RuleVisitor::report_at_use(const std::string&    rule_id,
                                        clang::SourceLocation location, std::string message,
                                        std::initializer_list<const clang::Stmt*>    parts,
                                        std::initializer_list<clang::SourceLocation> tokens)
        {
            // What a library macro forms is the library's (written_by_implementation).
            if (reporter.written_by_implementation(location))
            {
                return;
            }

            // A construct the macro's own tokens form is its definition's, reported once.
            if (location.isMacroID() && ((parts.size() + tokens.size()) != 0U) &&
                formed_in_macro(parts, tokens))
            {
                report_once(rule_id, location, std::move(message));
                return;
            }

            reporter.report(rule_id, location, std::move(message),
                            RuleReporter::Placement::Use);
        }

        /*
         *   A token is written inside the definition of the macro the use names when it
         *   was produced by that macro's body, or by a macro the body itself invokes, or
         *   came from an argument such a body wrote -- `#define GPIOA ( ( GPIO_TypeDef *)
         *   PERIPH( 0x1000U ) )` hands PERIPH an argument GPIOA's definition wrote. A token
         *   of the use's own text is not, nor one from an argument written at the use,
         *   nor one from a macro the use passed as an argument (`FOO( REG_ADDR )`): what
         *   each is varies with the use.
         *
         *   And all of it within ONE use of a macro, the outermost expansion every part
         *   resolves to: two macros used side by side make no construct either of them
         *   wrote. A part with no valid location says nothing and is passed over.
         */
        bool
        RuleVisitor::formed_in_macro(std::initializer_list<const clang::Stmt*>    parts,
                                     std::initializer_list<clang::SourceLocation> tokens) const
        {
            const clang::SourceManager& sources = context.getSourceManager();
            clang::SourceLocation       use;
            bool                        seen = false;

            const auto written_in_definition = [&](clang::SourceLocation location)
            {
                if (location.isInvalid())
                {
                    return true;
                }

                const clang::SourceLocation outermost = sources.getExpansionLoc(location);

                if (!seen)
                {
                    use  = outermost;
                    seen = true;
                }
                else if (outermost != use)
                {
                    return false;
                }

                while (location.isMacroID())
                {
                    // From an argument: where the argument's token was written.
                    if (sources.isMacroArgExpansion(location))
                    {
                        location = sources.getImmediateSpellingLoc(location);
                        continue;
                    }

                    // From a macro's body: written in its definition, which is the use's
                    // own macro when that macro was invoked by the use itself, and
                    // otherwise counts only if the invocation was written in one.
                    const clang::SourceLocation invoked =
                        sources.getImmediateExpansionRange(location).getBegin();

                    if (!invoked.isMacroID())
                    {
                        return invoked == use;
                    }

                    location = invoked;
                }

                return false;
            };

            for (const clang::SourceLocation token : tokens)
            {
                if (!written_in_definition(token))
                {
                    return false;
                }
            }

            std::vector<const clang::Stmt*> pending(parts.begin(), parts.end());

            while (!pending.empty())
            {
                const clang::Stmt* node = pending.back();
                pending.pop_back();

                if (node == nullptr)
                {
                    continue;
                }

                if (!written_in_definition(node->getBeginLoc()) ||
                    !written_in_definition(node->getEndLoc()))
                {
                    return false;
                }

                for (const clang::Stmt* child : node->children())
                {
                    pending.push_back(child);
                }
            }

            return seen;
        }

        void RuleVisitor::report_literal_once(const std::string&    rule_id,
                                              clang::SourceLocation written,
                                              std::string           message)
        {
            report_once(rule_id, written, std::move(message));
        }

        // The token text as the programmer wrote it. An AST literal node keeps a value
        // and a type but not the form, so the base and the suffix have to be read back
        // from the source. The spelling location is used deliberately: a constant that
        // reaches this node through a macro is judged where it was actually written.
        std::string RuleVisitor::literal_spelling(clang::SourceLocation location) const
        {
            const clang::SourceLocation spelling_location =
                context.getSourceManager().getSpellingLoc(location);
            if (spelling_location.isInvalid())
            {
                return std::string();
            }

            llvm::SmallVector<char, 32> buffer;
            bool                        invalid = false;
            const llvm::StringRef       text =
                clang::Lexer::getSpelling(spelling_location, buffer, context.getSourceManager(),
                                          context.getLangOpts(), &invalid);

            return invalid ? std::string() : text.str();
        }

        // R076 · MISRA C:2025 Rule 7.1 — an integer constant must not be written in
        // octal: a leading zero silently changes the value of a literal that reads as
        // decimal. The single digit zero is the exception the rule allows, and a
        // hexadecimal or binary constant only looks similar.
        void RuleVisitor::check_octal_constant(const std::string&    spelling,
                                               clang::SourceLocation location)
        {
            // 0x…, 0b…, and a suffix on plain zero such as 0U, are not octal.
            if (!is_octal_spelling(spelling))
            {
                return;
            }

            report_literal_once(twin("R076", "R321"), location, octal_constant_message());
        }

        // R077 · MISRA C:2025 Rule 7.2 — a constant whose type is unsigned must say so.
        // Clang has already worked out the type the language gives the constant, so the
        // check is simply whether the written form agrees with it.
        void RuleVisitor::check_unsigned_suffix(const clang::IntegerLiteral* literal,
                                                const std::string&           spelling,
                                                clang::SourceLocation        location)
        {
            if (!literal->getType()->isUnsignedIntegerType())
            {
                return;
            }

            if ((spelling.find('u') != std::string::npos) ||
                (spelling.find('U') != std::string::npos))
            {
                return;
            }

            report_literal_once(twin("R077", "R322"), location, unsigned_suffix_message());
        }

        // R078 · MISRA C:2025 Rule 7.3 — a literal suffix must not use the lowercase
        // letter l, which most typefaces render indistinguishably from the digit one.
        // A lowercase l can only be a suffix character: it is not a digit in any base
        // the language offers, nor part of an exponent.
        //
        // **The C++ twin is narrower, and until 2026-10-16 it was not.** MISRA C++ Rule
        // 5.13.5 forbids the lowercase l only as the FIRST character of the suffix --
        // the ambiguity it is about is a letter against the digits -- and its own
        // example gives 2Ull as compliant; a user-defined suffix, which begins with an
        // underscore, is outside it altogether. Both were reported as R323 while the
        // twin tested the whole spelling.
        void RuleVisitor::check_literal_suffix(const std::string&    spelling,
                                               clang::SourceLocation location)
        {
            if (suffix_breaks_lowercase_rule(literal_suffix(spelling), is_cpp))
            {
                report_literal_once(twin("R078", "R323"), location, literal_suffix_message());
            }
        }

        // R324 · MISRA C++:2023 Rule 5.13.6 — a literal whose type is long long must
        // not carry a single L in its suffix. MISRA C has no counterpart, so this is a
        // detector of its own rather than a twin.
        //
        // The type comes from Clang and the count from the spelling, and both halves
        // matter: a single L asks for long, so the literals this rule is really about
        // are the ones whose *value* forces long long anyway — 2147483648L is long long
        // wherever long is 32 bits, and says so nowhere. LL states the width, and with
        // U the signedness as well.
        void RuleVisitor::check_long_long_suffix(const clang::IntegerLiteral* literal,
                                                 const std::string&           spelling,
                                                 clang::SourceLocation        location)
        {
            if (!is_cpp)
            {
                return;
            }

            const clang::QualType type = literal->getType();
            if (!type->isSpecificBuiltinType(clang::BuiltinType::LongLong) &&
                !type->isSpecificBuiltinType(clang::BuiltinType::ULongLong))
            {
                return;
            }

            std::size_t count = 0U;
            for (const char character : spelling)
            {
                if ((character == 'L') || (character == 'l'))
                {
                    ++count;
                }
            }

            if (count == 1U)
            {
                report_literal_once("R324", location, single_l_suffix_message());
            }
        }

        std::string RuleVisitor::single_l_suffix_message()
        {
            return "This long long literal carries a single L; write LL so the width "
                   "and signedness of the constant are stated rather than deduced.";
        }

        // R079 · MISRA C:2025 Rule 7.4 — a string literal may only be given to an object
        // whose type is a pointer to a const-qualified character type. Modifying a
        // string literal is undefined, and it is dropping the qualifier that makes such
        // a write possible; an array initialised from a literal holds a copy of its own
        // and is not affected.
        void RuleVisitor::check_string_literal_target(clang::QualType       target,
                                                      const clang::Expr*    value,
                                                      clang::SourceLocation location)
        {
            if (target.isNull() || (value == nullptr))
            {
                return;
            }

            if (!llvm::isa<clang::StringLiteral>(value->IgnoreParenImpCasts()))
            {
                return;
            }

            if (!target->isPointerType())
            {
                return; // an array of its own, which holds a copy
            }

            const clang::QualType pointee = target->getPointeeType();
            if (pointee.isNull() || pointee.isConstQualified())
            {
                return;
            }

            reporter.report("R079", location, string_literal_message());
        }

        // The same rule, at the other three places a string literal reaches an object
        // that could modify it. Assignment and initialisation were the only two covered
        // until 2026-09-16: a literal passed as an argument, a literal returned and a
        // literal written through are findings too, and the detector answered for none
        // of them.
        //
        // An argument is the ordinary case and the one real code meets: 'f( "text" )'
        // where f takes a plain char*. The parameter list is the target type, which
        // means a variadic call has none for the arguments past the declared ones --
        // those are skipped rather than guessed at, and printf's own format parameter is
        // declared const and so never reported.
        void RuleVisitor::check_string_literal_arguments(const clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();

            if (callee == nullptr)
            {
                return;
            }

            const unsigned int declared = callee->getNumParams();
            const unsigned int supplied = call->getNumArgs();
            const unsigned int checked  = (supplied < declared) ? supplied : declared;

            for (unsigned int at = 0U; at < checked; ++at)
            {
                const clang::ParmVarDecl* parameter = callee->getParamDecl(at);

                if (parameter == nullptr)
                {
                    continue;
                }

                check_string_literal_target(parameter->getType(), call->getArg(at),
                                            call->getArg(at)->getBeginLoc());
            }
        }

        // A write through a string literal itself -- '"0123456789"[ 0 ] = '*';'. It is
        // the undefined behaviour the rule exists to prevent, arrived at without any
        // object in between, so no target type is involved and the shape has to be
        // recognised on its own.
        void RuleVisitor::check_string_literal_write(const clang::Expr*    target,
                                                     clang::SourceLocation location)
        {
            if (target == nullptr)
            {
                return;
            }

            const auto* subscript =
                llvm::dyn_cast<clang::ArraySubscriptExpr>(target->IgnoreParenImpCasts());

            if (subscript == nullptr)
            {
                return;
            }

            if (llvm::isa<clang::StringLiteral>(subscript->getBase()->IgnoreParenImpCasts()))
            {
                reporter.report("R079", location, string_literal_write_message());
            }
        }

        std::string RuleVisitor::string_literal_write_message()
        {
            return "This writes into a string literal. A literal may be held in "
                   "read-only memory and may be shared with every other occurrence of "
                   "the same text, so the result is undefined — copy the text into an "
                   "array of its own and write to that.";
        }

        // The words are shared with the preprocessor layer, which asks the same three
        // questions of a controlling expression's constants (literal_form.hpp).
        std::string RuleVisitor::octal_constant_message()
        {
            return octal_literal_text();
        }

        std::string RuleVisitor::unsigned_suffix_message()
        {
            return unsigned_literal_text();
        }

        std::string RuleVisitor::literal_suffix_message()
        {
            return lowercase_suffix_text();
        }

        std::string RuleVisitor::string_literal_message()
        {
            return "A string literal is given to a pointer that can modify it; writing "
                   "through such a pointer is undefined — point to a const-qualified "
                   "character type, or copy the text into an array of its own.";
        }
    } // namespace detail
} // namespace envy_ast
