/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_stdlib.cpp
* Description: Detectors for MISRA C:2025 chapter 21 (Standard libraries) — the
*              AST half: a *use* of a forbidden Standard Library identifier.
*              Also the MISRA C++:2023 rules that twin them, and R469 (25.5.2).
*
* Comment: A large part of chapter 21 has one shape: "these library identifiers
*          shall not be used, and no macro with one of these names shall be
*          expanded".
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      The argument of a
*                                    library function's
*                                    macro checked as its
*                                    call's (R098, R160)
********************************************************************************
*/

#include "library_names.hpp"
#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R150 / R151 / R152 / R154 / R155 / R156 / R157 / R159 / R168 / R171 — a use
        // of a Standard Library function that chapter 21 forbids. Called from the
        // chapter-17 VisitDeclRefExpr, so a call and an address taken for a callback
        // are both seen; that matches the rules, which forbid *using the identifier*.
        void RuleVisitor::check_banned_library_function(const clang::DeclRefExpr* ref)
        {
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(ref->getDecl());
            if (function == nullptr)
            {
                return; // an object that happens to share the name is not a use of it
            }

            const clang::IdentifierInfo* identifier = function->getIdentifier();
            if (identifier == nullptr)
            {
                return;
            }

            const BannedLibraryFunction* banned =
                lookup_banned_function(identifier->getName().str());
            if (banned == nullptr)
            {
                return;
            }

            if (!is_standard_library_function(function))
            {
                return; // a project's own function that reuses the name
            }

            if (context.getSourceManager().isInSystemMacro(ref->getBeginLoc()))
            {
                // The identifier was written inside a macro belonging to a standard
                // header, not in this code — on some implementations the assert macro
                // expands to a call to abort. A macro *the project* defines is a
                // different matter: aliasing a forbidden function is still using it,
                // and such a use is reported at the line that expands the macro.
                return;
            }

            // One name in the table means two different functions in C++, and only one
            // of them is banned: <cstdio>'s remove( const char*) deletes a file, while
            // <algorithm>'s std::remove( first, last, value) moves elements about.
            // Both are in namespace std and both pass every other test here, so the
            // signature is what tells them apart — the I/O one takes a single
            // pointer-to-character argument. Found by a fixture: the algorithm was
            // being reported as a forbidden I/O function.
            if ((identifier->getName() == "remove") && !is_io_remove(function))
            {
                return;
            }

            const char* rule_id = library_rule_for(*banned, analysing_cpp());
            if (rule_id == nullptr)
            {
                return; // this language's rule set does not forbid the name
            }

            // MISRA C++:2023 Rule 21.10.3 allows one use of signal: disabling a signal
            // by passing the ignore disposition. C Rule 21.5 has no such exception, so
            // the test is asked only on a C++ unit.
            if (analysing_cpp() && is_ignored_signal_call(ref))
            {
                return;
            }

            reporter.report(rule_id, ref->getBeginLoc(),
                            banned_library_message(banned->name, banned->advice));
        }

        // MISRA C++:2023 Rule 21.10.3 forbids the facilities of <csignal>, with one
        // exception: signal( x, SIG_IGN) may be used to disable a signal, since that
        // installs no handler and so cannot run code at an arbitrary point.
        //
        // SIG_IGN is a macro — typically a cast of a small integer to a handler pointer
        // — so the argument's type says nothing useful and the *spelling* is what
        // identifies it. Clang keeps that: the argument's location is a macro expansion
        // whose immediate macro name is SIG_IGN.
        bool RuleVisitor::is_ignored_signal_call(const clang::DeclRefExpr* reference) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*reference);
            const clang::CallExpr*        call    = nullptr;

            for (const clang::DynTypedNode& parent : parents)
            {
                if (const auto* cast = parent.get<clang::ImplicitCastExpr>())
                {
                    for (const clang::DynTypedNode& above : context.getParents(*cast))
                    {
                        call = above.get<clang::CallExpr>();
                        if (call != nullptr)
                        {
                            break;
                        }
                    }
                }

                if (call == nullptr)
                {
                    call = parent.get<clang::CallExpr>();
                }

                if (call != nullptr)
                {
                    break;
                }
            }

            if ((call == nullptr) || (call->getNumArgs() != 2U))
            {
                return false;
            }

            const clang::SourceLocation argument = call->getArg(1U)->getBeginLoc();
            if (!argument.isMacroID())
            {
                return false;
            }

            return clang::Lexer::getImmediateMacroName(argument, context.getSourceManager(),
                                                       context.getLangOpts()) == "SIG_IGN";
        }

        // Whether this 'remove' is the one from <cstdio> — a single parameter of
        // pointer-to-character type — rather than the algorithm of the same name.
        bool RuleVisitor::is_io_remove(const clang::FunctionDecl* function)
        {
            if (function->getNumParams() != 1U)
            {
                return false;
            }

            const clang::QualType parameter = function->getParamDecl(0U)->getType();
            if (!parameter->isPointerType())
            {
                return false;
            }

            return parameter->getPointeeType()->isCharType();
        }

        // Whether a declaration is really the Standard Library's function and not a
        // project function of the same name. Two signals, either of which settles it:
        // the declaration comes from a system header, or the compiler recognises it as
        // the library function it knows by that name (which it does not do for a
        // declaration whose signature or linkage differs).
        bool
        RuleVisitor::is_standard_library_function(const clang::FunctionDecl* function) const
        {
            if (function->getBuiltinID() != 0U)
            {
                return true;
            }

            const clang::FunctionDecl* canonical = function->getCanonicalDecl();

            return context.getSourceManager().isInSystemHeader(canonical->getLocation());
        }

        // R159 · MISRA C:2025 Rule 21.12 -- the half the identifier table cannot carry. The
        // amplification forbids every feature <fenv.h> provides, and its types are features
        // as much as its functions are: 'fenv_t env;' uses the header whatever is then done
        // with env. The type is recognised by the header that declares it
        // (in_standard_fenv_header) rather than by its name, and its macros -- FE_DIVBYZERO
        // and the rest -- are the preprocessor layer's (rules_preprocessor.cpp).
        //
        // A type spelled inside a standard header's own macro is not this code's, and one
        // a project macro spells is reported once, where it is spelled.
        void RuleVisitor::check_fenv_type(const clang::TypeLoc& location)
        {
            const clang::NamedDecl* declared = nullptr;

            if (analysing_cpp())
            {
                return;
            }

            if (const auto typedef_location = location.getAs<clang::TypedefTypeLoc>())
            {
                declared = typedef_location.getDecl();
            }
            else if (const auto tag_location = location.getAs<clang::TagTypeLoc>())
            {
                declared = tag_location.getDecl();
            }

            if ((declared == nullptr) ||
                !in_standard_fenv_header(context.getSourceManager(), declared->getLocation()) ||
                context.getSourceManager().isInSystemMacro(location.getBeginLoc()))
            {
                return;
            }

            report_once("R159", location.getBeginLoc(),
                        fenv_feature_message(declared->getName()));
        }

        std::string RuleVisitor::fenv_feature_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is one of the floating-point environment's features, and none of them "
                   "may be used: the status flags are unspecified in several cases and the "
                   "environment means something only in a mode most compilers do not enable.";
        }

        std::string RuleVisitor::banned_library_message(std::string_view name,
                                                        const char*      advice)
        {
            return "The Standard Library function '" + std::string(name) +
                   "' must not be used — " + std::string(advice) + ".";
        }

        // R160 · MISRA C:2025 Rule 21.13 — every value handed to a character
        // classification or conversion function must fit an unsigned char, or be EOF.
        // The functions take an int, and anything outside those two ranges is
        // undefined: an implementation is entitled to index a table with the value, and
        // a negative one that is not EOF reads outside it.
        //
        // Undecidable in general, because the value can come from anywhere. What is
        // decidable is the argument's *type*: a plain char is signed on many targets,
        // so a byte with the high bit set arrives as a negative number that is not EOF.
        // That is the defect in practice, and it is why careful code writes
        // 'isspace((unsigned char) c)' — the cast is what the rule is asking for.
        //
        // The target decides whether plain char is signed, and this asks it rather than
        // assuming: on the ARM builds char is unsigned, and reporting there would be
        // reporting correct code.
        //
        // A value the program states outright is decidable as it stands, and is judged
        // by its value alone: the standard's own non-compliant example is 'isalpha ( 256
        // )', which no test of a type could reach, and a constant in range -- a const
        // char holding 'a', '( signed char) 65' -- is compliant whatever its type says.
        // The end-of-file value is read off the EOF macro this unit defines, never
        // assumed; with no definition it is taken as -1, the value every implementation
        // in use gives it.
        void RuleVisitor::check_ctype_argument(clang::CallExpr* call)
        {
            if (call->getNumArgs() == 1U)
            {
                check_ctype_value(call->getDirectCallee(), call->getArg(0U),
                                  call->getBeginLoc());
            }
        }

        // The argument of one call of a character function, reported at 'where'.
        void RuleVisitor::check_ctype_value(const clang::FunctionDecl* callee,
                                            const clang::Expr*         argument,
                                            clang::SourceLocation      where)
        {
            static const char* const CTYPE_FUNCTIONS[] = {
                "isalnum", "isalpha", "isblank", "iscntrl", "isdigit",  "isgraph", "islower",
                "isprint", "ispunct", "isspace", "isupper", "isxdigit", "tolower", "toupper"
            };

            if ((callee == nullptr) || (argument == nullptr) ||
                !is_standard_library_function(callee))
            {
                return;
            }

            const clang::IdentifierInfo* identifier = callee->getIdentifier();
            if (identifier == nullptr)
            {
                return;
            }

            const llvm::StringRef name  = identifier->getName();
            bool                  ctype = false;
            for (const char* const candidate : CTYPE_FUNCTIONS)
            {
                if (name == candidate)
                {
                    ctype = true;
                    break;
                }
            }

            if (!ctype)
            {
                return;
            }

            clang::Expr::EvalResult evaluated;
            if (const_int(argument, evaluated, context))
            {
                const llvm::APSInt value = evaluated.Val.getInt();
                if (!ctype_value_permitted(value))
                {
                    reporter.report("R160", where,
                                    ctype_value_message(name, value.getSExtValue()));
                }
                return;
            }

            // The type as written, before the promotion to int the call applies. An
            // explicit cast stops the walk, which is exactly the compliant form.
            const clang::QualType written = argument->IgnoreParenImpCasts()->getType();
            const auto*           builtin = written->getAs<clang::BuiltinType>();
            if (builtin == nullptr)
            {
                return;
            }

            const bool plain_char_is_signed = context.getLangOpts().CharIsSigned;
            const bool signed_char =
                (builtin->getKind() == clang::BuiltinType::SChar) ||
                ((builtin->getKind() == clang::BuiltinType::Char_S) && plain_char_is_signed);

            if (signed_char)
            {
                reporter.report("R160", where, ctype_argument_message(name));
            }
        }

        // A library call a system header's macro writes as something else: glibc's
        // <ctype.h> in C, whose isalpha( c) is a lookup in a table. The call's checks of
        // its argument are made here, which the function's call would have had --
        // Rule 10.3's (R098) of its conversion to the parameter and Rule 21.13's (R160)
        // of its value -- and none of the expansion, which is the library's. The node
        // is the outermost one the expansion writes: an implicit conversion around it
        // spans the same text and is passed over.
        bool RuleVisitor::VisitExpr(clang::Expr* expr)
        {
            check_library_macro_call(expr);
            return true;
        }

        void RuleVisitor::check_library_macro_call(const clang::Expr* expr)
        {
            if ((expr == nullptr) || !expr->getBeginLoc().isMacroID() ||
                llvm::isa<clang::ImplicitCastExpr>(expr) || llvm::isa<clang::FullExpr>(expr))
            {
                return;
            }

            const LibraryMacroCall call = library_call_expanded_at(expr, context);
            if (call.function == nullptr)
            {
                return;
            }

            const clang::Expr* argument = library_macro_argument(expr, call, context);
            if (argument == nullptr)
            {
                return;
            }

            if (call.function->hasPrototype())
            {
                check_assignment_essential_type(call.function->getParamDecl(0U)->getType(),
                                                nullptr, argument, argument->getBeginLoc());
            }

            check_ctype_value(call.function, argument, call.name);
        }

        // Whether a value may be handed to a character function: representable as an
        // unsigned char of this target, or equal to EOF. Where this unit defines EOF in a
        // form that cannot be read, a negative value is not claimed either way.
        bool RuleVisitor::ctype_value_permitted(const llvm::APSInt& value) const
        {
            const int64_t number = value.getSExtValue();
            const int64_t unsigned_max =
                (static_cast<int64_t>(1) << context.getCharWidth()) - 1;

            if ((number >= 0) && (number <= unsigned_max))
            {
                return true;
            }

            const std::optional<int64_t> eof = eof_value();

            return eof.has_value() ? (number == *eof) : (number < 0);
        }

        // The value of the EOF macro as this unit defines it: '-1' or '( -1 )' and the
        // like, read off its tokens. No value where the definition says something else;
        // -1 where there is no definition at all.
        std::optional<int64_t> RuleVisitor::eof_value() const
        {
            const clang::IdentifierInfo* name = preprocessor.getIdentifierInfo("EOF");
            const clang::MacroInfo*      info =
                (name != nullptr) ? preprocessor.getMacroInfo(name) : nullptr;
            bool        negative = false;
            bool        digits   = false;
            uint64_t    number   = 0U;
            std::string spelled;

            if (info == nullptr)
            {
                return -1;
            }

            for (const clang::Token& token : info->tokens())
            {
                if (token.isOneOf(clang::tok::l_paren, clang::tok::r_paren))
                {
                    continue;
                }

                if (token.is(clang::tok::minus) && !negative && !digits)
                {
                    negative = true;
                    continue;
                }

                if (!token.is(clang::tok::numeric_constant) || digits)
                {
                    return std::nullopt;
                }

                spelled = preprocessor.getSpelling(token);
                while (!spelled.empty() &&
                       ((spelled.back() == 'u') || (spelled.back() == 'U') ||
                        (spelled.back() == 'l') || (spelled.back() == 'L')))
                {
                    spelled.pop_back();
                }

                if (llvm::StringRef(spelled).getAsInteger(0U, number))
                {
                    return std::nullopt;
                }

                digits = true;
            }

            if (!digits)
            {
                return std::nullopt;
            }

            return negative ? -static_cast<int64_t>(number) : static_cast<int64_t>(number);
        }

        std::string RuleVisitor::ctype_value_message(llvm::StringRef name, int64_t value)
        {
            return "'" + name.str() + "' is handed the value " + std::to_string(value) +
                   ", which is neither representable as an unsigned char nor the value of "
                   "EOF. These functions are defined for those two cases only, and an "
                   "implementation may index a table with the value.";
        }

        // R161 · MISRA C:2025 Rule 21.14 — reports memcmp comparing
        // null-terminated strings. It compares a fixed number of bytes, so
        // two strings that hold the same characters up to their terminator still differ
        // if what follows the terminator differs — and what follows is usually whatever
        // the memory happened to contain.
        //
        // The amplification names two kinds of null-terminated string, and both are
        // decidable where they are written out: a string literal, and an array of
        // essentially character type initialised from one. The element type is the
        // amplification's word, and until 2026-10-16 it was not asked: an array of
        // uint8_t, unsigned char or signed char initialised from a literal was reported,
        // though it is essentially unsigned or signed, and the standard's own compliant
        // example compares exactly such an array.
        //
        // An array filled at run time is a string where the block, read in order, has
        // just copied one into it -- the standard's own non-compliant example, a strcpy
        // and then the memcmp (check_string_then_compare). Anywhere else, whether such an
        // array holds a null character is not decidable, and it is passed over.
        void RuleVisitor::check_compare_string_arguments(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || !is_standard_library_function(callee) ||
                (call->getNumArgs() < 2U))
            {
                return;
            }

            const clang::IdentifierInfo* identifier = callee->getIdentifier();
            if ((identifier == nullptr) || (identifier->getName() != "memcmp"))
            {
                return;
            }

            if (is_null_terminated_string(call->getArg(0U)) ||
                is_null_terminated_string(call->getArg(1U)))
            {
                reporter.report("R161", call->getBeginLoc(), compare_string_message());
            }
        }

        // Whether an argument provably addresses a null-terminated string: a string
        // literal, or an object of character array type that a string literal
        // initialises. Anything else is not something this can settle.
        bool RuleVisitor::is_null_terminated_string(const clang::Expr* argument)
        {
            const clang::Expr* written = argument->IgnoreParenImpCasts();

            if (llvm::isa<clang::StringLiteral>(written))
            {
                return true;
            }

            const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(written);
            if (ref == nullptr)
            {
                return false;
            }

            const auto* object = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
            if ((object == nullptr) || !object->getType()->isArrayType())
            {
                return false;
            }

            const clang::Expr* initializer = object->getInit();

            return (initializer != nullptr) &&
                   llvm::isa<clang::StringLiteral>(initializer->IgnoreParenImpCasts()) &&
                   is_character_array(object->getType());
        }

        // Whether a type is an array whose element is essentially character -- plain char,
        // however qualified.
        bool RuleVisitor::is_character_array(clang::QualType type)
        {
            const clang::ArrayType* array = type->getAsArrayTypeUnsafe();

            return (array != nullptr) && (essential_category_of_type(array->getElementType()) ==
                                          EssentialCategory::Character);
        }

        // R161's straight-line half: an array of essentially character type into which
        // this block has just copied a string -- strcpy, strcat or sprintf, standing as a
        // statement -- and which a later memcmp of the same block is given. That is the
        // standard's own non-compliant example. strncpy is not counted, since it need not
        // write a null character, and nothing in a branch is.
        //
        // The mark is lost wherever the array could have been changed behind the scan's
        // back: a statement naming it other than as memcmp's argument or sizeof's operand,
        // any other call at all (an alias is enough), a label, a case or a default, and a
        // jump.
        void RuleVisitor::check_string_then_compare(const clang::CompoundStmt* block)
        {
            std::unordered_set<const clang::VarDecl*>           strings;
            std::unordered_set<const clang::VarDecl*>::iterator held;
            std::vector<const clang::CallExpr*>                 calls;
            const clang::VarDecl*                               copied  = nullptr;
            const clang::FunctionDecl*                          callee  = nullptr;
            bool                                                changes = false;
            PointerRefCollector                                 collector;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement) || contains_label(statement))
                {
                    strings.clear();
                }

                calls.clear();
                if (!strings.empty() && collect_head_calls(statement, calls, false))
                {
                    for (const clang::CallExpr* call : calls)
                    {
                        if (compares_marked_string(call, strings))
                        {
                            reporter.report("R161", call->getBeginLoc(),
                                            compare_string_message());
                        }
                    }
                }

                copied = string_copied_by(statement);

                // Every other call may write through an alias, and is not followed.
                calls.clear();
                collect_counted_calls(statement, calls, false);
                changes = false;
                for (const clang::CallExpr* call : calls)
                {
                    callee = call->getDirectCallee();
                    if ((copied == nullptr) &&
                        ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                         (callee->getName() != "memcmp")))
                    {
                        changes = true;
                    }
                }

                if (changes)
                {
                    strings.clear();
                }

                for (held = strings.begin(); held != strings.end();)
                {
                    collector.target = *held;
                    collector.uses.clear();
                    collector.TraverseStmt(const_cast<clang::Stmt*>(statement));

                    changes = false;
                    for (const clang::DeclRefExpr* use : collector.uses)
                    {
                        changes = changes || !names_compared_array(use);
                    }

                    held =
                        (changes && (*held != copied)) ? strings.erase(held) : std::next(held);
                }

                if (copied != nullptr)
                {
                    strings.insert(copied);
                }

                if (is_jump(statement))
                {
                    strings.clear();
                }
            }
        }

        // The array a statement copies a string into: exactly a call to strcpy, strcat or
        // sprintf -- the library's own -- whose destination is a declared array of
        // essentially character type.
        const clang::VarDecl* RuleVisitor::string_copied_by(const clang::Stmt* statement) const
        {
            const auto* expression = llvm::dyn_cast<clang::Expr>(statement->IgnoreContainers());
            const auto* call =
                (expression != nullptr)
                    ? llvm::dyn_cast<clang::CallExpr>(expression->IgnoreParenCasts())
                    : nullptr;
            if ((call == nullptr) || (call->getNumArgs() < 2U))
            {
                return nullptr;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                !is_standard_library_function(callee) ||
                ((callee->getName() != "strcpy") && (callee->getName() != "strcat") &&
                 (callee->getName() != "sprintf")))
            {
                return nullptr;
            }

            const auto* named =
                llvm::dyn_cast<clang::DeclRefExpr>(call->getArg(0U)->IgnoreParenImpCasts());
            const auto* array =
                (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl()) : nullptr;

            return ((array != nullptr) && is_character_array(array->getType())) ? array
                                                                                : nullptr;
        }

        // Whether a call is the library's memcmp, given one of the arrays marked as
        // holding a string.
        bool RuleVisitor::compares_marked_string(
            const clang::CallExpr*                           call,
            const std::unordered_set<const clang::VarDecl*>& strings) const
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            const clang::DeclRefExpr*  named  = nullptr;
            uint32_t                   index  = 0U;

            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (callee->getName() != "memcmp") || !is_standard_library_function(callee) ||
                (call->getNumArgs() < 2U))
            {
                return false;
            }

            for (index = 0U; index < 2U; ++index)
            {
                named = llvm::dyn_cast<clang::DeclRefExpr>(
                    call->getArg(index)->IgnoreParenImpCasts());
                if ((named != nullptr) &&
                    (strings.count(llvm::dyn_cast<clang::VarDecl>(named->getDecl())) != 0U))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether a reference to a marked array leaves it as it was: an argument of memcmp,
        // or the operand of sizeof. The copy that marks an array is kept apart by the
        // caller.
        bool RuleVisitor::names_compared_array(const clang::DeclRefExpr* use) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) && (llvm::isa<clang::ParenExpr>(parent) ||
                                           llvm::isa<clang::ImplicitCastExpr>(parent)))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(parent))
            {
                return true;
            }

            const auto* call = llvm::dyn_cast_or_null<clang::CallExpr>(parent);
            if ((call == nullptr) || (call->getDirectCallee() == nullptr) ||
                (call->getDirectCallee()->getIdentifier() == nullptr))
            {
                return false;
            }

            return call->getDirectCallee()->getName() == "memcmp";
        }

        // R166 · MISRA C:2025 Rule 21.19 — the locale, environment and error-message
        // functions hand back a pointer into the library's own storage. Modifying what
        // it addresses is undefined: the object belongs to the implementation, and a
        // program that writes to it corrupts state it does not own.
        //
        // The rule asks that these pointers be *treated* as though they had a
        // const-qualified type, which is a question about how the result is used rather
        // than about any value — and that is decidable where the result is written down.
        // What is reported is a result that is stored into a pointer whose pointee is
        // not const-qualified, or cast to one: both hand the program a pointer it is
        // entitled to write through, which is the defect at the point it is introduced.
        //
        // Not covered: a result passed straight to a function taking a non-const pointer.
        // That would need the same walk Rule 8.13 does, and the shape does not occur —
        // these results go into a variable first.
        void RuleVisitor::check_library_pointer_const(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if (!is_const_result_library_function(callee))
            {
                return;
            }

            if (const_pointee(library_result_target(call)))
            {
                return;
            }

            reporter.report(twin("R166", "R469"), call->getBeginLoc(),
                            library_pointer_const_message(callee->getName()));
        }

        // The four functions both standards name here. A project's own function of one
        // of these names is not one of them, which is what is_standard_library_function
        // settles — the same guard every other chapter-21 rule uses.
        bool
        RuleVisitor::is_const_result_library_function(const clang::FunctionDecl* callee) const
        {
            static const char* const CONST_RESULT_FUNCTIONS[] = { "localeconv", "getenv",
                                                                  "setlocale", "strerror" };

            if ((callee == nullptr) || !is_standard_library_function(callee) ||
                (callee->getIdentifier() == nullptr))
            {
                return false;
            }

            const llvm::StringRef name = callee->getName();
            for (const char* const candidate : CONST_RESULT_FUNCTIONS)
            {
                if (name == candidate)
                {
                    return true;
                }
            }

            return false;
        }

        // R469 · MISRA C++:2023 Rule 25.5.2 — the half the C rule does not state.
        //
        // The two standards give the same headline about the same four functions, which
        // is why the detector above is shared. They part company on one amplification:
        // the C++ rule adds that the *addresses of these functions* shall not be taken,
        // and says why in as many words — it is what makes the rule decidable. A pointer
        // to one of them can be called from anywhere, and no tool can then say what the
        // result was assigned to.
        //
        // So this is C++-only, deliberately: adding it to the C rule would report a
        // construct MISRA C:2025 Rule 21.19 does not forbid.
        //
        // Any reference that is not the callee of a call takes the address, whether or
        // not '&' is written: 'auto p = getenv;' decays exactly as '&getenv' does. The
        // callee of a call is found by looking at what encloses the reference, since a
        // call spells its callee as an ordinary reference with a decay cast on top.
        void RuleVisitor::check_locale_function_address(const clang::DeclRefExpr* ref)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(ref->getDecl());
            if (!is_const_result_library_function(function))
            {
                return;
            }

            if (is_call_callee(ref))
            {
                return; // calling the function is what the function is for
            }

            reporter.report("R469", ref->getBeginLoc(),
                            locale_function_address_message(function->getName()));
        }

        // Whether an expression is the thing being called, rather than an argument or a
        // value in its own right. Walks out through the parentheses and the
        // function-to-pointer decay a callee always carries.
        bool RuleVisitor::is_call_callee(const clang::Expr* expr) const
        {
            const clang::Stmt* current = expr;
            const clang::Stmt* parent  = nullptr;

            for (;;)
            {
                parent = parent_statement_of(current);
                if (parent == nullptr)
                {
                    return false;
                }

                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                {
                    return call->getCallee() == current;
                }

                if (llvm::isa<clang::ParenExpr>(parent) ||
                    llvm::isa<clang::ImplicitCastExpr>(parent))
                {
                    current = parent;
                    continue;
                }

                return false;
            }
        }

        std::string RuleVisitor::locale_function_address_message(llvm::StringRef name)
        {
            return "This takes the address of '" + name.str() +
                   "' rather than calling it. Through a pointer the call can happen "
                   "anywhere, so nothing can check that what it returns is held as a "
                   "pointer to const — which is the whole of what this rule asks. Call "
                   "the function directly.";
        }

        // The type the result of a call is being stored into, or a null type where it is
        // used in some other way. An enclosing cast counts as the destination: casting
        // away the qualifier is the same act as never having it.
        clang::QualType RuleVisitor::library_result_target(const clang::CallExpr* call) const
        {
            const clang::Stmt* current = call;
            const clang::Stmt* parent  = nullptr;

            for (;;)
            {
                parent = parent_statement_of(current);
                if (parent == nullptr)
                {
                    break;
                }

                if (llvm::isa<clang::ParenExpr>(parent) ||
                    llvm::isa<clang::ImplicitCastExpr>(parent))
                {
                    current = parent;
                    continue;
                }

                if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(parent))
                {
                    return cast->getType();
                }

                if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
                {
                    if (op->isAssignmentOp() && !contains(op->getLHS(), current))
                    {
                        return op->getLHS()->getType();
                    }
                }

                break;
            }

            // An initializer, whose parent is the object being declared.
            const clang::DynTypedNodeList parents = context.getParents(*current);
            if (!parents.empty())
            {
                const auto* declaration = parents[0].get<clang::VarDecl>();
                if (declaration != nullptr)
                {
                    return declaration->getType();
                }
            }

            return clang::QualType();
        }

        std::string RuleVisitor::library_pointer_const_message(llvm::StringRef name)
        {
            return "The pointer that '" + name.str() +
                   "' returns addresses storage belonging to the library, and modifying "
                   "it is undefined. Hold it in a pointer to a const-qualified type so "
                   "that nothing can write through it, and copy the data if it must be "
                   "changed.";
        }

        // R166 / R469's second half: a write through one of those pointers, wherever it is
        // written. The amplification extends the rule to the character pointers the locale
        // structure holds, and the standard's third example writes through one of them
        // from a pointer that IS const -- 'conv->grouping[ 2 ] = 'x'' -- which no check of
        // the stored result could see, and none did until 2026-10-16. A write is an
        // assignment, a compound assignment, an increment or a decrement whose target is
        // reached through such a pointer by '*' or '[]', and the destination of a library
        // function that writes into it.
        //
        // Where the structure came from is asked, not assumed: a member of the
        // library's 'struct lconv', reached from a call to localeconv or from a local
        // pointer every value of which is such a call (holds_library_locale). A program's
        // own lconv object, or a pointer that is sometimes pointed at one, is not
        // reported -- that is the false positive the comparison measured in the tool that
        // does not ask.
        void RuleVisitor::check_library_string_write(const clang::Expr*    target,
                                                     clang::SourceLocation where)
        {
            const clang::Expr* lvalue  = target->IgnoreParens();
            const clang::Expr* pointer = nullptr;

            if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(lvalue))
            {
                pointer = element->getBase();
            }
            else if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(lvalue))
            {
                if (op->getOpcode() == clang::UO_Deref)
                {
                    pointer = op->getSubExpr()->IgnoreParenImpCasts();

                    const auto* offset = llvm::dyn_cast<clang::BinaryOperator>(pointer);
                    if ((offset != nullptr) && offset->isAdditiveOp())
                    {
                        pointer = offset->getLHS()->getType()->isPointerType()
                                      ? offset->getLHS()
                                      : offset->getRHS();
                    }
                }
            }

            if ((pointer == nullptr) || !addresses_library_string(pointer))
            {
                return;
            }

            reporter.report(twin("R166", "R469"), where, library_string_write_message());
        }

        // A library function told to write into one of those strings: the destination of
        // a copy, a concatenation, a fill or a formatted print.
        void RuleVisitor::check_library_string_destination(clang::CallExpr* call)
        {
            static const char* const WRITERS[] = { "strcpy",   "strncpy",   "strcat",
                                                   "strncat",  "memcpy",    "memmove",
                                                   "memset",   "sprintf",   "snprintf",
                                                   "vsprintf", "vsnprintf", "strxfrm" };

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                !is_standard_library_function(callee) || (call->getNumArgs() == 0U))
            {
                return;
            }

            for (const char* const candidate : WRITERS)
            {
                if ((callee->getName() == candidate) &&
                    addresses_library_string(call->getArg(0U)))
                {
                    reporter.report(twin("R166", "R469"), call->getBeginLoc(),
                                    library_string_write_message());

                    return;
                }
            }
        }

        // A character pointer the locale structure holds, copied into a pointer that can
        // write through it -- 'char *g = conv->grouping' -- which is the same breach R166
        // reports for 'char *s = setlocale ( ... )', one member further in.
        void RuleVisitor::check_locale_field_store(clang::QualType       target,
                                                   const clang::Expr*    value,
                                                   clang::SourceLocation where)
        {
            if ((value == nullptr) || target.isNull() || !target->isPointerType() ||
                target->getPointeeType().isConstQualified())
            {
                return;
            }

            const auto* member =
                llvm::dyn_cast<clang::MemberExpr>(value->IgnoreParenImpCasts());
            if ((member == nullptr) || !is_locale_string_member(member))
            {
                return;
            }

            reporter.report(twin("R166", "R469"), where, library_string_write_message());
        }

        // Whether a pointer expression reaches characters the library owns: the result of
        // getenv, setlocale or strerror, or a character pointer of the library's locale
        // structure.
        bool RuleVisitor::addresses_library_string(const clang::Expr* pointer)
        {
            const clang::Expr* inner = pointer->IgnoreParenImpCasts();

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(inner))
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();

                return is_const_result_library_function(callee) &&
                       (callee->getName() != "localeconv");
            }

            const auto* member = llvm::dyn_cast<clang::MemberExpr>(inner);

            return (member != nullptr) && is_locale_string_member(member);
        }

        // Whether a member access names one of the character pointers in the library's
        // 'struct lconv', reached from the structure localeconv returned.
        bool RuleVisitor::is_locale_string_member(const clang::MemberExpr* member)
        {
            const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
            if ((field == nullptr) || !field->getType()->isPointerType() ||
                !field->getType()->getPointeeType()->isCharType())
            {
                return false;
            }

            const clang::RecordDecl* record = field->getParent();
            if ((record == nullptr) || (record->getName() != "lconv") ||
                !context.getSourceManager().isInSystemHeader(record->getLocation()))
            {
                return false;
            }

            const clang::Expr* base = member->getBase()->IgnoreParenImpCasts();

            if (!member->isArrow())
            {
                const auto* deref = llvm::dyn_cast<clang::UnaryOperator>(base);
                if ((deref == nullptr) || (deref->getOpcode() != clang::UO_Deref))
                {
                    return false;
                }

                base = deref->getSubExpr()->IgnoreParenImpCasts();
            }

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(base))
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();

                return is_const_result_library_function(callee) &&
                       (callee->getName() == "localeconv");
            }

            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(base);
            const auto* variable =
                (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl()) : nullptr;

            return (variable != nullptr) && holds_library_locale(variable);
        }

        // Whether a local pointer only ever holds the structure localeconv returned:
        // every value its function gives it is a call to localeconv or a null pointer,
        // with at least one call among them, and nothing takes its address.
        bool RuleVisitor::holds_library_locale(const clang::VarDecl* variable)
        {
            const std::unordered_map<const clang::VarDecl*, bool>::const_iterator found =
                locale_structure_pointers.find(variable);
            if (found != locale_structure_pointers.end())
            {
                return found->second;
            }

            bool                           holds    = false;
            uint32_t                       calls    = 0U;
            const clang::Stmt*             current  = nullptr;
            const clang::Stmt*             parent   = nullptr;
            const clang::BinaryOperator*   assigned = nullptr;
            const clang::ImplicitCastExpr* read     = nullptr;
            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt*  body = (function != nullptr) ? function->getBody() : nullptr;
            PointerRefCollector collector;

            if (variable->isLocalVarDecl() && variable->getType()->isPointerType() &&
                (body != nullptr) &&
                ((variable->getInit() == nullptr) ||
                 is_locale_value(variable->getInit(), calls)))
            {
                collector.target = variable;
                collector.TraverseStmt(const_cast<clang::Stmt*>(body));

                holds = !collector.captured_by_reference;
                for (const clang::DeclRefExpr* use : collector.uses)
                {
                    current = use;
                    parent  = parent_statement_of(current);

                    while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = parent;
                        parent  = parent_statement_of(current);
                    }

                    assigned = llvm::dyn_cast_or_null<clang::BinaryOperator>(parent);
                    if ((assigned != nullptr) && assigned->isAssignmentOp() &&
                        (assigned->getLHS() == current))
                    {
                        holds = holds && (assigned->getOpcode() == clang::BO_Assign) &&
                                is_locale_value(assigned->getRHS(), calls);
                        continue;
                    }

                    read  = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
                    holds = holds && (read != nullptr) &&
                            (read->getCastKind() == clang::CK_LValueToRValue);
                }

                holds = holds && (calls != 0U);
            }

            locale_structure_pointers[variable] = holds;

            return holds;
        }

        // Whether a value given to a locale pointer keeps it the library's: a call to
        // localeconv, counted, or a null pointer.
        bool RuleVisitor::is_locale_value(const clang::Expr* value, uint32_t& calls) const
        {
            const clang::Expr* inner = value->IgnoreParenCasts();

            if (is_null_constant(value))
            {
                return true;
            }

            const auto*                call = llvm::dyn_cast<clang::CallExpr>(inner);
            const clang::FunctionDecl* callee =
                (call != nullptr) ? call->getDirectCallee() : nullptr;
            if (!is_const_result_library_function(callee) ||
                (callee->getName() != "localeconv"))
            {
                return false;
            }

            ++calls;

            return true;
        }

        std::string RuleVisitor::library_string_write_message()
        {
            return "This modifies characters the library owns — a string getenv, setlocale or "
                   "strerror returned, or one the locale structure points at. Those pointers "
                   "have to be treated as pointing to const: modifying what they address is "
                   "undefined. Copy the string and change the copy.";
        }

        // The group of library functions a name belongs to, for Rule 21.20, or zero where
        // it belongs to none. A group is a set of functions that may be served from one
        // buffer, so calling any of them invalidates what any of them returned earlier —
        // the standard pairs asctime with ctime, and gmtime with localtime, and leaves the
        // other four to themselves.
        //
        // The fourth clause of the amplification does not fit a group, and that is why it
        // is answered by invalidates() below rather than here: setlocale invalidates a
        // pointer localeconv returned, but nothing says localeconv invalidates one from
        // setlocale. The relation is one-way, and both standards state it in the same
        // words.
        uint32_t RuleVisitor::shared_buffer_group_of(const llvm::StringRef& name)
        {
            if ((name == "asctime") || (name == "ctime"))
            {
                return 1U;
            }

            if ((name == "gmtime") || (name == "localtime"))
            {
                return 2U;
            }

            if (name == "localeconv")
            {
                return LOCALECONV_GROUP;
            }

            if (name == "getenv")
            {
                return 4U;
            }

            if (name == "setlocale")
            {
                return SETLOCALE_GROUP;
            }

            return (name == "strerror") ? 6U : 0U;
        }

        // Whether a call into one group makes a result from another group stale.
        //
        // Calling into a group always invalidates what that group returned. The one
        // relation that crosses groups is the standard's own: "a call to setlocale
        // following a call to localeconv shall be treated as if they are calls to the
        // same function" — setlocale may change the locale data localeconv handed back a
        // pointer into. It is stated one way round and implemented one way round.
        bool RuleVisitor::invalidates(uint32_t called, uint32_t held)
        {
            return (called == held) ||
                   ((called == SETLOCALE_GROUP) && (held == LOCALECONV_GROUP));
        }

        // The group of a call, if it is a call to one of Rule 21.20's functions. A
        // project's own function of the same name is not one of them.
        uint32_t RuleVisitor::shared_buffer_call_group(const clang::CallExpr* call) const
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || !is_standard_library_function(callee) ||
                (callee->getIdentifier() == nullptr))
            {
                return 0U;
            }

            return shared_buffer_group_of(callee->getName());
        }

        // R167 · MISRA C:2025 Rule 21.20 — these functions hand back a pointer into
        // storage the implementation owns and reuses. An implementation is entitled to
        // serve every call from one static buffer, so a later call silently rewrites what
        // an earlier one returned, and the earlier pointer then addresses somebody else's
        // answer.
        //
        // Undecidable in general, because which calls have run by the time a pointer is
        // read depends on the paths taken. What one block settles is the straight-line
        // case, which is the shape the defect actually takes: a result stored in a
        // variable, a later call to a function sharing its buffer, and then a use of that
        // variable — all three written one after another. Assigning to the variable gives
        // it a fresh result and clears the mark, so re-fetching before each use raises
        // nothing.
        //
        // Nothing is claimed across branches or loops, and a result never stored in a
        // variable is outside this core: two calls inside one expression are unsequenced
        // and belong to Rule 13.2 rather than here.
        void RuleVisitor::check_shared_buffer_use(const clang::CompoundStmt* block)
        {
            std::unordered_map<const clang::VarDecl*, uint32_t> holds;
            std::unordered_set<const clang::VarDecl*>           holders;
            std::unordered_set<const clang::VarDecl*>           stale;
            std::vector<uint32_t>                               groups;
            const clang::DeclRefExpr*                           named    = nullptr;
            const clang::VarDecl*                               used     = nullptr;
            const clang::VarDecl*                               receiver = nullptr;
            uint32_t                                            group    = 0U;
            VarUseFinder                                        finder;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                finder.assigned.clear();
                finder.uses.clear();

                if (!holders.empty())
                {
                    finder.targets = &holders;
                    finder.TraverseStmt(const_cast<clang::Stmt*>(statement));
                }

                // A use of an already-overwritten result, judged before this statement's
                // own calls are taken into account. A statement that also assigns the
                // variable says nothing about which came first, so it is passed over.
                for (const clang::Expr* use : finder.uses)
                {
                    named = llvm::dyn_cast<clang::DeclRefExpr>(use);
                    used = (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl())
                                              : nullptr;

                    if ((used == nullptr) || (stale.count(used) == 0U) ||
                        (std::find(finder.assigned.begin(), finder.assigned.end(), used) !=
                         finder.assigned.end()))
                    {
                        continue;
                    }

                    // MISRA C++:2023 Rule 25.5.3 states this in the same words, down to
                    // the three groupings and the one-way setlocale relation, and is
                    // Mandatory in both standards.
                    reporter.report(twin("R167", "R470"), use->getBeginLoc(),
                                    shared_buffer_message());
                }

                // Whatever this statement writes into a variable, the variable no longer
                // holds the earlier result — so it is neither stale nor a holder until
                // something gives it a fresh one below.
                for (const clang::VarDecl* written : finder.assigned)
                {
                    stale.erase(written);
                    holders.erase(written);
                    holds.erase(written);
                }

                // Every call this statement makes to one of the functions overwrites what
                // its group returned before, whichever variable is holding it.
                groups.clear();
                collect_shared_buffer_groups(statement, groups);

                for (const uint32_t called : groups)
                {
                    for (const auto& entry : holds)
                    {
                        if (invalidates(called, entry.second))
                        {
                            stale.insert(entry.first);
                        }
                    }
                }

                // And a variable this statement gives a fresh result to holds that result,
                // whatever it held before — which is why the order here matters.
                group    = 0U;
                receiver = shared_buffer_receiver_of(statement, group);
                if (receiver != nullptr)
                {
                    holds[receiver] = group;
                    holders.insert(receiver);
                    stale.erase(receiver);
                }
            }
        }

        // Every Rule 21.20 group a statement calls into, counting only calls the block
        // certainly makes: the statement's own expression, and never a sub-statement of it.
        //
        // That restriction is what the first run got wrong. A call inside an 'if' may or
        // may not happen, so a block scan cannot order it against the uses that follow —
        // and Lua's 'if ( path == NULL) { path = getenv ( envname ); }' is exactly that
        // shape and is correct code, since the branch that calls again is the branch that
        // stores the new result. Uses are still looked for inside sub-statements: a use
        // that may happen after an invalidation that certainly happened is still a use of
        // an overwritten result.
        void RuleVisitor::collect_shared_buffer_groups(const clang::Stmt*     statement,
                                                       std::vector<uint32_t>& groups) const
        {
            if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement))
            {
                for (const clang::Decl* declared : declaration->decls())
                {
                    const auto* variable = llvm::dyn_cast<clang::VarDecl>(declared);
                    if ((variable != nullptr) && (variable->getInit() != nullptr))
                    {
                        collect_groups_in_expression(variable->getInit(), groups);
                    }
                }

                return;
            }

            if (const auto* expression = llvm::dyn_cast<clang::Expr>(statement))
            {
                collect_groups_in_expression(expression, groups);
            }
        }

        // The same, within one expression: sub-expressions are all evaluated, so the walk
        // descends through them and stops at anything that is not one.
        void RuleVisitor::collect_groups_in_expression(const clang::Expr*     expression,
                                                       std::vector<uint32_t>& groups) const
        {
            const auto* call  = llvm::dyn_cast<clang::CallExpr>(expression);
            uint32_t    group = 0U;

            if (call != nullptr)
            {
                group = shared_buffer_call_group(call);
                if (group != 0U)
                {
                    groups.push_back(group);
                }
            }

            for (const clang::Stmt* child : expression->children())
            {
                const auto* inner = llvm::dyn_cast_or_null<clang::Expr>(child);
                if (inner != nullptr)
                {
                    collect_groups_in_expression(inner, groups);
                }
            }
        }

        // The variable a statement stores one of these results into, by declaration or by
        // plain assignment, with its group. Anything less direct is left alone: this rule
        // reports a use it can point at both a source and an overwriting call for.
        const clang::VarDecl*
        RuleVisitor::shared_buffer_receiver_of(const clang::Stmt* statement,
                                               uint32_t&          group) const
        {
            const clang::Expr*    source   = nullptr;
            const clang::VarDecl* variable = nullptr;

            if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement))
            {
                if (!declaration->isSingleDecl())
                {
                    return nullptr;
                }

                variable = llvm::dyn_cast<clang::VarDecl>(declaration->getSingleDecl());
                source   = (variable != nullptr) ? variable->getInit() : nullptr;
            }
            else if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(statement))
            {
                if (op->getOpcode() != clang::BO_Assign)
                {
                    return nullptr;
                }

                const auto* target =
                    llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParenImpCasts());

                variable = (target != nullptr)
                               ? llvm::dyn_cast<clang::VarDecl>(target->getDecl())
                               : nullptr;
                source   = op->getRHS();
            }

            if ((variable == nullptr) || (source == nullptr))
            {
                return nullptr;
            }

            const auto* call = llvm::dyn_cast<clang::CallExpr>(source->IgnoreParenCasts());
            if (call == nullptr)
            {
                return nullptr;
            }

            group = shared_buffer_call_group(call);

            return (group != 0U) ? variable : nullptr;
        }

        std::string RuleVisitor::shared_buffer_message()
        {
            return "This uses a pointer one of the Standard Library's functions returned, "
                   "after a later call that is entitled to reuse the same storage. An "
                   "implementation may serve every such call from one static buffer, so the "
                   "value read here may belong to the later call; copy what is needed before "
                   "calling again.";
        }

        // R162 · MISRA C:2025 Rule 21.15 and R163 · MISRA C:2025 Rule 21.16 — the
        // argument shapes of the byte copy, move and compare functions. Both rules ask
        // about the types the two pointers *address*, so they share one entry point.
        //
        // The parameters of these functions are void pointers, so by the time an
        // argument reaches the callee its own type has been converted away. What the
        // rules are about is the type as written, which is what remains after the
        // implicit conversion is stripped — and an array argument is taken as a pointer
        // to its element type, since that is what it decays to.
        void RuleVisitor::check_byte_function_arguments(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if (callee == nullptr || !is_standard_library_function(callee))
            {
                return; // a project function that reuses the name is not this one
            }

            const clang::IdentifierInfo* identifier = callee->getIdentifier();
            if (identifier == nullptr)
            {
                return;
            }

            const llvm::StringRef name       = identifier->getName();
            const bool            is_compare = (name == "memcmp");
            if (!is_compare && (name != "memcpy") && (name != "memmove"))
            {
                return;
            }

            if (call->getNumArgs() < 2U)
            {
                return;
            }

            const clang::QualType first  = argument_pointee(call->getArg(0));
            const clang::QualType second = argument_pointee(call->getArg(1));
            if (first.isNull() || second.isNull() || first->isVoidType() ||
                second->isVoidType())
            {
                // A generic pointer carries no type to judge — the programmer has
                // already erased it, so there is nothing here the rules can see.
                return;
            }

            if (first.getCanonicalType().getUnqualifiedType() !=
                second.getCanonicalType().getUnqualifiedType())
            {
                reporter.report("R162", call->getBeginLoc(), byte_argument_type_message());
            }

            // Rule 21.16 restricts what may be compared at all, and applies to memcmp
            // alone. One finding per call, however many of its arguments are unsuitable.
            if (is_compare && (!is_comparable_pointee(first) || !is_comparable_pointee(second)))
            {
                reporter.report("R163", call->getBeginLoc(), compare_argument_message());
            }
        }

        // The type an argument addresses, as written: the pointee of a pointer, or the
        // element type of an array (which is what the array decays to at the call).
        clang::QualType RuleVisitor::argument_pointee(const clang::Expr* argument)
        {
            const clang::Expr*    written = argument->IgnoreParenImpCasts();
            const clang::QualType type    = written->getType();

            const clang::Type* node = type.getTypePtrOrNull();
            if (node == nullptr)
            {
                return clang::QualType();
            }

            if (node->isPointerType())
            {
                return node->getPointeeType();
            }
            if (node->isArrayType())
            {
                return node->getAsArrayTypeUnsafe()->getElementType();
            }

            return clang::QualType();
        }

        // R163 · MISRA C:2025 Rule 21.16 — whether a type may meaningfully be compared
        // byte by byte. A pointer, or an essentially signed, unsigned, Boolean or
        // enumeration type, may be. A structure or union may not, because the padding
        // between its members holds unspecified values, so two objects whose members
        // are all equal can still compare as different. A floating type may not, since
        // one value can have several representations. An essentially character type is
        // excluded as well: character arrays usually hold strings, and comparing them
        // by a byte count rather than by their terminators reads past the string.
        //
        // An array is judged by its elements, through every dimension and every typedef
        // naming one: a pointer to 'int32_t[2][3]', or to a 'mac_t' declared as
        // 'uint8_t[6]', addresses exactly the bytes '&a[0][0]' does, which the rule
        // permits, and an array has no padding of its own between its elements. So an
        // array of integers, Booleans, enumerations or pointers may be compared, and one
        // of structures, unions, floating or character types may not, as its elements
        // may not. Until 2026-10-17 a pointer to an array was a finding whatever it
        // held; the user decided for its elements.
        bool RuleVisitor::is_comparable_pointee(clang::QualType pointee)
        {
            const clang::Type* element = pointee->getBaseElementTypeUnsafe();
            if (element == nullptr)
            {
                return false;
            }

            const clang::QualType compared(element, 0U);
            if (compared->isPointerType())
            {
                return true;
            }

            const EssentialCategory category = essential_category_of_type(compared);

            return (category == EssentialCategory::Signed) ||
                   (category == EssentialCategory::Unsigned) ||
                   (category == EssentialCategory::Boolean) ||
                   (category == EssentialCategory::Enum);
        }

        std::string RuleVisitor::ctype_argument_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is handed a signed character, and on this target a byte with its "
                   "high bit set arrives as a negative number that is not EOF — which the "
                   "function is not defined for. Convert to unsigned char at the call.";
        }

        std::string RuleVisitor::compare_string_message()
        {
            return "This compares a null-terminated string with a byte comparison, which "
                   "reads a fixed count rather than stopping at the terminator — so two "
                   "strings holding the same characters still differ if what follows "
                   "differs. Compare strings with a string comparison.";
        }

        std::string RuleVisitor::byte_argument_type_message()
        {
            return "The two pointer arguments of this byte copy, move or compare address "
                   "different types, so the operation runs over objects with different "
                   "representations — usually a sign that the wrong object, or the wrong "
                   "size, is in play.";
        }

        std::string RuleVisitor::compare_argument_message()
        {
            return "This compares objects byte by byte that cannot be compared that way: "
                   "a structure or union carries padding whose value is unspecified, a "
                   "floating type can hold one value in several representations, and a "
                   "character array is compared by a byte count rather than by its "
                   "terminator.";
        }

        // R172 · MISRA C:2025 Rule 21.25 — a memory-synchronisation operation must use
        // sequentially consistent ordering. That is the only ordering the Standard
        // defines completely, and the default for atomic objects; the weaker orderings
        // take their meaning from the hardware memory model, so neither reasoning nor
        // testing carries across from one target to another.
        //
        // The check is on the enumerator itself rather than on the calls that take one,
        // because the ordering can only ever reach an operation through this constant —
        // and the library's own wrappers are macros that expand to the _explicit form
        // with memory_order_seq_cst supplied, which the system-macro guard leaves alone.
        void RuleVisitor::check_memory_order(const clang::DeclRefExpr* ref)
        {
            const auto* constant = llvm::dyn_cast<clang::EnumConstantDecl>(ref->getDecl());
            if (constant == nullptr)
            {
                return;
            }

            const llvm::StringRef name = constant->getName();
            if (!name.starts_with("memory_order_") || (name == "memory_order_seq_cst"))
            {
                return;
            }

            if (context.getSourceManager().isInSystemMacro(ref->getBeginLoc()))
            {
                return; // supplied by a standard header's own macro, not written here
            }

            reporter.report("R172", ref->getBeginLoc(), memory_order_message());
        }

        std::string RuleVisitor::memory_order_message()
        {
            return "This memory-synchronisation operation asks for an ordering weaker "
                   "than sequential consistency; only 'memory_order_seq_cst' is fully "
                   "defined by the Standard, the rest taking their meaning from the "
                   "target's memory model.";
        }

        // The size in bytes of the object a pointer argument demonstrably addresses, or
        // zero where it cannot be told. Built on the origin tracer chapter 18 uses, so
        // the two rules agree about what "the object" means.
        uint64_t RuleVisitor::addressed_object_size(const clang::Expr* argument)
        {
            const clang::ValueDecl* origin = pointer_origin_of(argument);
            if (origin == nullptr)
            {
                return 0U;
            }

            const clang::QualType type = origin->getType();
            if (type.isNull() || type->isIncompleteType() ||
                (context.getAsConstantArrayType(type) == nullptr))
            {
                return 0U; // only an array whose declaration states its size is any use
            }

            return static_cast<uint64_t>(context.getTypeSizeInChars(type).getQuantity());
        }

        // R165 - MISRA C:2025 Rule 21.18 - the size argument handed to one of the
        // length-bounded <string.h> functions must be positive and no greater than the
        // smallest object passed to it through a pointer. Anything else reads or writes
        // past the end of an object, which is undefined.
        //
        // Undecidable because a length computed at run time can be anything and a pointer
        // may address an object this pass cannot see. What is decidable is the case where
        // *both* are written down: a length the source states, and an argument that traces
        // to an array whose declaration states its size. That combination needs no
        // analysis -- the bound and the length are both in the source.
        //
        // A stated length is a constant, or a local the function never writes after its
        // initialiser gives it one (variable_never_written): that is the value it holds at
        // every call. Zero is not positive and is reported in its own words. And an
        // argument that is an element's address or an offset from a declared array -- '&a[
        // 2 ]', 'a + 2', the offset stated the way a length is -- leaves only what lies
        // beyond it, since 2026-10-16; one whose offset is not stated is still bounded by
        // the whole array (bytes_left_from).
        void RuleVisitor::check_bounded_string_length(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (call->getNumArgs() < 2U))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "memchr") && (name != "memcmp") && (name != "memcpy") &&
                (name != "memmove") && (name != "memset") && (name != "strncat") &&
                (name != "strncmp") && (name != "strncpy") && (name != "strxfrm"))
            {
                return;
            }

            // Every one of them carries the size last.
            const clang::Expr*      length = call->getArg(call->getNumArgs() - 1U);
            clang::Expr::EvalResult evaluated;

            if (!stated_length(length, evaluated))
            {
                return; // not a value the source states: the undecidable half
            }

            const llvm::APSInt value = evaluated.Val.getInt();
            if (value.isSigned() && value.isNegative())
            {
                reporter.report("R165", call->getBeginLoc(), bounded_length_message());

                return;
            }

            if (value == 0)
            {
                reporter.report("R165", call->getBeginLoc(), zero_length_message());
                return;
            }

            const uint64_t bytes = value.getZExtValue();
            uint64_t       size  = 0U;
            uint32_t       index = 0U;

            for (index = 0U; index + 1U < call->getNumArgs(); ++index)
            {
                if (!call->getArg(index)->getType()->isPointerType())
                {
                    continue;
                }

                if (bytes_left_from(call->getArg(index), size) && (bytes > size))
                {
                    reporter.report("R165", call->getBeginLoc(), bounded_length_message());
                    return;
                }
            }
        }

        // The value of a length the source states: a constant, or a local variable given
        // a constant by its declaration and never written afterwards.
        bool RuleVisitor::stated_length(const clang::Expr* length, clang::Expr::EvalResult& out)
        {
            if (const_int(length, out, context))
            {
                return true;
            }

            const auto* named =
                llvm::dyn_cast<clang::DeclRefExpr>(length->IgnoreParenImpCasts());
            const auto* variable =
                (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl()) : nullptr;

            return (variable != nullptr) && (variable->getInit() != nullptr) &&
                   variable->getType()->isIntegerType() && variable_never_written(variable) &&
                   const_int(variable->getInit(), out, context);
        }

        // The bytes a pointer argument addresses from where it points to the end of its
        // object, into 'left'; false where that cannot be told. An element's address or an
        // offset the source states -- a constant, or a local never written after its
        // declaration (stated_length) -- from a declared array leaves the array's size less
        // the elements before it, which is nothing at all from the end of the array on.
        // Anything else is the object the origin tracer finds, whole: an offset that is not
        // stated, or a base that is a pointer rather than the array, still points into that
        // object, so the whole of it bounds what is left and a longer length overflows
        // whatever the offset is.
        bool RuleVisitor::bytes_left_from(const clang::Expr* argument, uint64_t& left)
        {
            const clang::Expr*      written = argument->IgnoreParenImpCasts();
            const clang::Expr*      array   = nullptr;
            const clang::Expr*      offset  = nullptr;
            clang::Expr::EvalResult evaluated;

            if (const auto* address = llvm::dyn_cast<clang::UnaryOperator>(written))
            {
                const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(
                    address->getSubExpr()->IgnoreParens());
                if ((address->getOpcode() == clang::UO_AddrOf) && (element != nullptr))
                {
                    array  = element->getBase()->IgnoreParenImpCasts();
                    offset = element->getIdx();
                }
            }
            else if (const auto* sum = llvm::dyn_cast<clang::BinaryOperator>(written))
            {
                if (sum->getOpcode() == clang::BO_Add)
                {
                    const bool left_is_array =
                        sum->getLHS()->IgnoreParenImpCasts()->getType()->isArrayType();

                    array =
                        (left_is_array ? sum->getLHS() : sum->getRHS())->IgnoreParenImpCasts();
                    offset = left_is_array ? sum->getRHS() : sum->getLHS();
                }
            }

            const auto* named = llvm::dyn_cast_or_null<clang::DeclRefExpr>(array);
            const clang::ConstantArrayType* type =
                (named != nullptr) ? context.getAsConstantArrayType(named->getType()) : nullptr;

            if ((type == nullptr) || !llvm::isa<clang::VarDecl>(named->getDecl()) ||
                !stated_length(offset, evaluated) || evaluated.Val.getInt().isNegative())
            {
                left = addressed_object_size(argument);

                return left != 0U;
            }

            const uint64_t whole = static_cast<uint64_t>(
                context.getTypeSizeInChars(named->getType()).getQuantity());
            const uint64_t before =
                evaluated.Val.getInt().getZExtValue() *
                static_cast<uint64_t>(
                    context.getTypeSizeInChars(type->getElementType()).getQuantity());

            left = (before < whole) ? (whole - before) : 0U;

            return true;
        }

        // R164 - MISRA C:2025 Rule 21.17 - the unbounded <string.h> functions must not
        // read or write past the objects their pointers address. These take no length at
        // all, so the length is whatever the data says: a string runs to its terminator.
        //
        // Undecidable in general, since what a pointer addresses and how long a string is
        // are both run-time facts. What is decidable is the case where both are written
        // down -- a string *literal* copied or appended into an array whose declaration
        // states its size. The literal's length is known exactly, and so is the room.
        void RuleVisitor::check_unbounded_string_copy(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (call->getNumArgs() < 2U))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "strcpy") && (name != "strcat"))
            {
                return;
            }

            const auto* literal =
                llvm::dyn_cast<clang::StringLiteral>(call->getArg(1U)->IgnoreParenImpCasts());
            if (literal == nullptr)
            {
                return;
            }

            const uint64_t size = addressed_object_size(call->getArg(0U));
            if (size == 0U)
            {
                return;
            }

            // strcpy writes the characters and the terminator; strcat needs that much
            // room *after* whatever is already there, so its requirement is at least
            // this and reporting on this alone stays conservative.
            const uint64_t needed = static_cast<uint64_t>(literal->getByteLength()) + 1U;

            if (needed > size)
            {
                reporter.report("R164", call->getBeginLoc(), unbounded_string_message());
            }
        }

        // R164's second shape, and the standard's own second example: an array the
        // function reads to its terminator, which has none. A local array of char whose
        // initialiser fills every element with a character that is not null -- "Token" in
        // five, or a brace list of five non-zero characters -- holds no terminator, and
        // strlen, strrchr, the source of strcpy and either argument of strcat all read on
        // past its end looking for one.
        //
        // That holds only while nothing can have given the array a terminator since, so
        // the claim is made the strict way round (unterminated_array): every mention of
        // the array anywhere in its function must be a read of an element, the operand of
        // sizeof, or one of those four reading arguments. A write, a copy of its address,
        // '&t[ i ]', a static array -- written by a previous call -- or any other function
        // ends it. strchr, strcmp and the rest are not asked: they may stop inside the
        // array, and which they do depends on the characters.
        void RuleVisitor::check_unterminated_string_read(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            const clang::DeclRefExpr*  named  = nullptr;
            const clang::VarDecl*      array  = nullptr;
            uint32_t                   index  = 0U;

            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                !is_standard_library_function(callee))
            {
                return;
            }

            for (index = 0U; index < call->getNumArgs(); ++index)
            {
                if (!reads_to_terminator(callee->getName(), index))
                {
                    continue;
                }

                named = llvm::dyn_cast<clang::DeclRefExpr>(
                    call->getArg(index)->IgnoreParenImpCasts());
                array = (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl())
                                           : nullptr;
                if ((array != nullptr) && unterminated_array(array))
                {
                    reporter.report("R164", call->getBeginLoc(),
                                    unterminated_string_message(array->getName()));

                    return;
                }
            }
        }

        // Whether one argument of a string function is read up to its terminator,
        // whatever the characters are: strlen's and strrchr's string, strcpy's source,
        // and both of strcat's.
        bool RuleVisitor::reads_to_terminator(llvm::StringRef name, uint32_t index)
        {
            return (((name == "strlen") || (name == "strrchr")) && (index == 0U)) ||
                   ((name == "strcpy") && (index == 1U)) ||
                   ((name == "strcat") && (index <= 1U));
        }

        // Whether a local array of char holds no terminator and nothing in its function
        // could give it one -- see check_unterminated_string_read.
        bool RuleVisitor::unterminated_array(const clang::VarDecl* array)
        {
            const std::unordered_map<const clang::VarDecl*, bool>::const_iterator found =
                unterminated_arrays.find(array);
            if (found != unterminated_arrays.end())
            {
                return found->second;
            }

            bool                            unterminated = false;
            const clang::ConstantArrayType* type =
                context.getAsConstantArrayType(array->getType());
            const auto* function =
                llvm::dyn_cast_or_null<clang::FunctionDecl>(array->getParentFunctionOrMethod());
            const clang::Stmt*  body = (function != nullptr) ? function->getBody() : nullptr;
            PointerRefCollector collector;

            if ((type != nullptr) && array->hasLocalStorage() &&
                !llvm::isa<clang::ParmVarDecl>(array) && (body != nullptr) &&
                (context.getCanonicalType(type->getElementType()).getUnqualifiedType() ==
                 context.CharTy) &&
                fills_without_terminator(array->getInit(), type->getSize().getZExtValue()))
            {
                collector.target = array;
                collector.TraverseStmt(const_cast<clang::Stmt*>(body));

                unterminated = !collector.captured_by_reference;
                for (const clang::DeclRefExpr* use : collector.uses)
                {
                    unterminated = unterminated && keeps_unterminated(use);
                }
            }

            unterminated_arrays[array] = unterminated;

            return unterminated;
        }

        // Whether an initialiser fills an array of a given length with characters none of
        // which is null: a string literal exactly that long with no null inside it, or a
        // brace list of exactly that many constants none of which is zero.
        bool RuleVisitor::fills_without_terminator(const clang::Expr* initializer,
                                                   uint64_t           length) const
        {
            clang::Expr::EvalResult evaluated;

            if ((initializer == nullptr) || (length == 0U))
            {
                return false;
            }

            if (const auto* literal =
                    llvm::dyn_cast<clang::StringLiteral>(initializer->IgnoreParenImpCasts()))
            {
                return (literal->getCharByteWidth() == 1U) &&
                       (literal->getLength() == length) &&
                       (literal->getString().find('\0') == llvm::StringRef::npos);
            }

            const auto* list =
                llvm::dyn_cast<clang::InitListExpr>(initializer->IgnoreParenImpCasts());
            if ((list == nullptr) || list->hasArrayFiller() || (list->getNumInits() != length))
            {
                return false;
            }

            for (const clang::Expr* element : list->inits())
            {
                if (!const_int(element, evaluated, context) || (evaluated.Val.getInt() == 0))
                {
                    return false;
                }
            }

            return true;
        }

        // Whether one mention of an unterminated array leaves it so: an element read, the
        // operand of sizeof, or an argument a string function reads to its terminator.
        bool RuleVisitor::keeps_unterminated(const clang::DeclRefExpr* use) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = parent_statement_of(current);

            // The array decays wherever its value is used -- as a subscript's base and as
            // an argument alike -- so the decay is climbed past first.
            while ((parent != nullptr) && (llvm::isa<clang::ParenExpr>(parent) ||
                                           llvm::isa<clang::ImplicitCastExpr>(parent)))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(parent))
            {
                return true;
            }

            if (const auto* element = llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(parent))
            {
                const clang::Stmt* above = parent_statement_of(element);
                const auto* read = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(above);

                return (element->getBase() == current) && (read != nullptr) &&
                       (read->getCastKind() == clang::CK_LValueToRValue);
            }

            const auto*                call = llvm::dyn_cast_or_null<clang::CallExpr>(parent);
            const clang::FunctionDecl* callee =
                (call != nullptr) ? call->getDirectCallee() : nullptr;
            uint32_t index = 0U;

            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                !is_standard_library_function(callee))
            {
                return false;
            }

            for (index = 0U; index < call->getNumArgs(); ++index)
            {
                if (call->getArg(index) == current)
                {
                    return reads_to_terminator(callee->getName(), index);
                }
            }

            return false;
        }

        std::string RuleVisitor::unterminated_string_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is read here up to its terminator, but its initialiser fills every "
                   "element "
                   "with a character that is not null and nothing since has written one — so "
                   "the read runs past the end of the array.";
        }

        std::string RuleVisitor::zero_length_message()
        {
            return "The length handed to this function is zero. The length these functions "
                   "are given must be positive: a zero length is usually a size computed from "
                   "the wrong object, or a subtraction that came out empty.";
        }

        std::string RuleVisitor::bounded_length_message()
        {
            return "The length handed to this function is a constant that does not fit the "
                   "object one of its pointer arguments addresses, so the call reads or "
                   "writes past the end of that object. Both the length and the object's "
                   "size are written down here.";
        }

        std::string RuleVisitor::unbounded_string_message()
        {
            return "This copies a string literal that does not fit the array it is being "
                   "written into, counting the terminator. The function takes no length, so "
                   "nothing stops it writing past the end of the array.";
        }
    } // namespace detail
} // namespace envy_ast
