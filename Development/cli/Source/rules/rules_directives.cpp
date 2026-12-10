/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_directives.cpp
* Description: Detectors for the MISRA C:2025 *directives* that a syntax tree
*              can answer.
*
* Comment: A directive is not classified Decidable or Undecidable, precisely
*          because source alone cannot settle one in general — most of them turn
*          on a judgement about the project rather than on a construct.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      Records the compiler
*                                    declares, and the trap
*                                    Clang writes in
*                                    recovery, passed over
********************************************************************************
*/

#include <string>

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        /*
         *   What one function body holds that Dir 4.3 asks about: the assembly
         *   statements in it, and whether it does anything else at all.
         */
        class AssemblyFinder : public clang::RecursiveASTVisitor<AssemblyFinder>
        {
        public:
            std::vector<const clang::AsmStmt*> assembly;
            bool                               calls = false;

        public:
            // The concrete node classes, not the abstract AsmStmt base: the traversal
            // dispatches on the concrete one, and asking for the base found nothing at all
            // on the first run.
            bool VisitGCCAsmStmt(clang::GCCAsmStmt* statement)
            {
                assembly.push_back(statement);
                return true;
            }

            bool VisitMSAsmStmt(clang::MSAsmStmt* statement)
            {
                assembly.push_back(statement);
                return true;
            }

            bool VisitCallExpr(clang::CallExpr* call)
            {
                static_cast<void>(call);
                calls = true;
                return true;
            }
        };

        // R204 · MISRA C:2025 Dir 4.3 — assembly-language instructions must be confined to
        // a place set aside for them: an assembly function, a C function (an inline one for
        // preference), or a macro. Isolated that way the assembly can be named, documented
        // and given a variant per target, and the code around it stays readable and
        // portable.
        //
        // "A place set aside" is a judgement, and that is why this is a directive rather
        // than a rule. What a syntax tree settles is the negative: constructs that prove a
        // function is *not* a wrapper for the assembly it contains. Two of them, and both
        // are conservative:
        //
        //   - the body **calls something**. A function that both calls into the program and
        //     drops to assembly is doing two jobs, and the assembly is not isolated in it;
        //   - the assembly is **not a direct statement of the body** — it sits inside a
        //     branch, a loop or a nested block, so the function's control flow reaches it
        //     conditionally rather than existing to execute it.
        //
        // Anything else stays silent, and that is deliberate: the shape this rule must not
        // report is the one real firmware is full of — a small named routine whose whole
        // job is the barrier or the interrupt-mask instruction it contains. Assembly
        // written inside a **macro** is one of the permitted places outright.
        void RuleVisitor::check_assembly_isolation(clang::FunctionDecl* function)
        {
            const auto* body = llvm::dyn_cast_or_null<clang::CompoundStmt>(function->getBody());
            if (body == nullptr)
            {
                return;
            }

            AssemblyFinder finder;

            finder.TraverseStmt(const_cast<clang::Stmt*>(function->getBody()));
            if (finder.assembly.empty())
            {
                return;
            }

            std::unordered_set<const clang::Stmt*> top_level;

            for (const clang::Stmt* statement : body->body())
            {
                top_level.insert(statement);
            }

            for (const clang::AsmStmt* statement : finder.assembly)
            {
                // getAsmLoc, not getBeginLoc: **a GCC asm statement's getBeginLoc is
                // invalid on this Clang**, because the asm string became an expression of
                // its own and the statement's range is derived from it. An invalid
                // location is silently dropped by the reporter, so the rule fired nowhere
                // and looked exactly like a broken predicate. getAsmLoc is the token.
                if (statement->getAsmLoc().isMacroID())
                {
                    continue;
                }

                if (!finder.calls && (top_level.count(statement) != 0U))
                {
                    continue; // a body that does nothing but this is the wrapper asked for
                }

                report_once("R204", statement->getAsmLoc(),
                            assembly_isolation_message(finder.calls));
            }
        }

        // Dir 4.3's own node: assembly at file scope belongs to no chapter's traversal,
        // so it gets a Visit method here.
        bool RuleVisitor::VisitFileScopeAsmDecl(clang::FileScopeAsmDecl* decl)
        {
            check_file_scope_assembly(decl);

            // R398 · MISRA C++:2023 Rule 10.4.1 forbids the asm declaration outright,
            // which is a different requirement from Dir 4.3's "encapsulate it" — so it
            // is a separate detector reported from the same node, not a twin.
            check_asm_declaration(decl->getBeginLoc());
            return true;
        }

        // R204 · the same directive, for assembly written outside any function at all.
        // File-scope assembly is in none of the three places the directive names.
        void RuleVisitor::check_file_scope_assembly(const clang::FileScopeAsmDecl* declaration)
        {
            report_once("R204", declaration->getBeginLoc(), file_scope_assembly_message());
        }

        std::string RuleVisitor::assembly_isolation_message(bool calls)
        {
            const std::string reason =
                calls ? "the function around it also calls into the program, so it is doing "
                        "two jobs rather than encapsulating this instruction"
                      : "it sits inside a branch, a loop or a nested block rather than being "
                        "what the function exists to execute";

            return "This assembly is not isolated: " + reason +
                   ". Move it into a function — an inline one for preference — or a macro "
                   "whose whole purpose it is, so it can be named, documented and given a "
                   "separate variant per target.";
        }

        std::string RuleVisitor::file_scope_assembly_message()
        {
            return "This assembly sits outside any function or macro, so there is nothing "
                   "to name it, document it or replace it for another target. Put it in an "
                   "assembly function, a C function, or a macro.";
        }

        // R202 · MISRA C:2025 Dir 1.2 — reliance on compiler-specific language extensions
        // should be kept to a minimum. An extension ties the code to one toolchain, and
        // although a conforming implementation must document what it adds, that
        // documentation rarely covers every interaction with the rest of the language.
        //
        // R310 · MISRA C++:2023 Rule 4.1.1 states the same requirement and is reported
        // through the same six detectors. Its headline is wider — a program shall
        // conform to C++17, which also means being *well-formed* — but that half is
        // what the compiler already reports, and reporting what the build reports is
        // the reasoning under which MISRA C's Dir 2.1 was declined. The clause this
        // project can answer, and the one both standards state alike, is the last
        // sentence of the amplification: the use of language extensions is not
        // permitted.
        //
        // **Knowing which toolchain is in use is not what this needs.** An extension is
        // visible in the tree as itself: a vendor attribute is an Attr with vendor syntax,
        // a statement expression is a node of its own, a compiler builtin is a call to a
        // name the implementation reserved. What the toolchain would decide is which
        // extensions a project is *allowed* to keep — and that is a preset question, not a
        // detection one.
        //
        // Six forms are reported, and they are the ones a syntax tree names exactly:
        // vendor attributes, statement expressions, calls to a __builtin_ function, GNU
        // case ranges, zero-length arrays, and the conditional operator with its middle
        // operand left out (since 2026-10-17). What is deliberately not here: **inline
        // assembly**, which Dir 4.3 already reports when it is not isolated — and when it
        // *is* isolated it is behind the wrapper this directive asks for, so reporting it
        // would contradict the advice; and `typeof`, which is written in a type position
        // that the tree records only after the type has been resolved.
        //
        // Reported at the location the extension was **written**, so an extension kept
        // behind a macro — which is exactly what the directive advises — collapses to one
        // finding at the macro rather than one per use.
        void RuleVisitor::check_language_extensions(const clang::Decl* declaration)
        {
            for (const clang::Attr* attribute : declaration->attrs())
            {
                if (attribute->isImplicit())
                {
                    continue; // the implementation's own doing, not this code's
                }

                // Vendor syntax only. A standard C23 attribute is not an extension, and
                // neither is a keyword the Standard itself defines (_Noreturn, _Alignas).
                const clang::AttributeCommonInfo::Syntax syntax = attribute->getSyntax();
                if ((syntax != clang::AttributeCommonInfo::AS_GNU) &&
                    (syntax != clang::AttributeCommonInfo::AS_Declspec) &&
                    (syntax != clang::AttributeCommonInfo::AS_Microsoft))
                {
                    continue;
                }

                report_once(twin("R202", "R310"), attribute->getLocation(),
                            language_extension_message("an attribute the compiler defines"));
            }
        }

        // A statement expression — '({ ... })' — is a GNU extension outright.
        bool RuleVisitor::VisitStmtExpr(clang::StmtExpr* expression)
        {
            report_once(twin("R202", "R310"), expression->getBeginLoc(),
                        language_extension_message("a statement expression"));
            return true;
        }

        // 'a ?: b' -- a conditional operator with its middle operand left out, which
        // yields the first operand when it compares unequal to zero and evaluates it only
        // once -- is a GNU extension; the Standard's conditional operator has three
        // operands. Clang gives the form a node of its own, so the tree names it exactly
        // as it names the statement expression above. Until 2026-10-17 nothing reported
        // it, and since chapter 10's checks are asked of the three-operand node it was
        // invisible to them as well: 'a ? a: 5' drew a finding where 'a ?: 5' drew none.
        //
        // Reported at the '?', where the operator is written, so the form kept behind
        // one macro is one finding at the macro, and a system header's is passed over.
        bool
        RuleVisitor::VisitBinaryConditionalOperator(clang::BinaryConditionalOperator* choice)
        {
            report_once(twin("R202", "R310"), choice->getQuestionLoc(),
                        language_extension_message(
                            "a conditional operator with its middle operand left out"));
            return true;
        }

        // 'case 1 ... 5:' is a GNU extension; the Standard has one value per label.
        bool RuleVisitor::VisitCaseStmt(clang::CaseStmt* statement)
        {
            if (statement->caseStmtIsGNURange())
            {
                report_once(twin("R202", "R310"), statement->getBeginLoc(),
                            language_extension_message("a case label covering a range"));
            }

            return true;
        }

        // A call to one of the compiler's own builtins, written out. The library's macros
        // expand to these — va_start becomes __builtin_va_start — so only a name written
        // in this code counts, which the spelling location settles.
        void RuleVisitor::check_builtin_call(const clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (callee->getBuiltinID() == 0U))
            {
                return;
            }

            if (!callee->getName().starts_with("__builtin_"))
            {
                return; // a library function the compiler happens to know is not this
            }

            if (is_recovery_trap(call))
            {
                return; // nobody wrote it
            }

            report_once(twin("R202", "R310"), call->getBeginLoc(),
                        language_extension_message("a call to a compiler builtin"));
        }

        // An argument of a class type no ellipsis can pass is an error outside
        // Microsoft's compatibility mode, and Clang recovers by writing
        // '( __builtin_trap(), argument)' in its place, located at the argument. Nobody
        // wrote that call or that comma, and what follows the trap is unreachable only
        // because the compiler made it so; Rule 8.2.11 (R369) is the finding there. The
        // call is told from a written one by its text: the place it is located at does
        // not spell its name.
        bool RuleVisitor::is_recovery_trap(const clang::CallExpr* call) const
        {
            return (call != nullptr) &&
                   (call->getBuiltinCallee() == clang::Builtin::BI__builtin_trap) &&
                   (literal_spelling(call->getBeginLoc()) != "__builtin_trap");
        }

        bool RuleVisitor::holds_recovery_trap(const clang::Stmt* statement) const
        {
            if (statement == nullptr)
            {
                return false;
            }

            if (is_recovery_trap(llvm::dyn_cast<clang::CallExpr>(statement)))
            {
                return true;
            }

            for (const clang::Stmt* child : statement->children())
            {
                if (holds_recovery_trap(child))
                {
                    return true;
                }
            }

            return false;
        }

        // An array of no elements is a GNU extension; the Standard requires a positive
        // size. The flexible array member is a different construct and chapter 18 owns it.
        void RuleVisitor::check_zero_length_array(clang::QualType       type,
                                                  clang::SourceLocation where)
        {
            const auto* array = context.getAsConstantArrayType(type);

            if ((array != nullptr) && array->getSize().isZero())
            {
                report_once(twin("R202", "R310"), where,
                            language_extension_message("an array of no elements"));
            }
        }

        // R208 · MISRA C:2025 Dir 4.8 — where a translation unit only holds pointers to a
        // structure or union and never reaches inside one, the definition of that type
        // should not be visible to it. Declaring the type incomplete turns the pointer into
        // an opaque handle: the unit can pass it around but cannot come to depend on — or
        // accidentally modify — a representation that is not its concern.
        //
        // **This is a question about one translation unit, not about the whole program**,
        // which is what makes it answerable: does *this* unit use the type's completeness?
        // Every way of doing so is a node — reaching a member, asking its size, declaring
        // an object of it, dereferencing a pointer to it, indexing one, or passing one by
        // value. If none of them occurs and the unit still names the type through a
        // pointer, the definition it can see is one it does not need.
        //
        // Three restrictions keep it honest. A type defined in the **main file** is left
        // alone: hiding a definition from the file that writes it is meaningless. A type
        // from a **system header** is left alone: the project does not own that header and
        // cannot restructure it. And the finding is reported at the first place *this file*
        // names the type, not at the definition, because the definition is in a header and
        // the main-file guard would drop it — the line that has to change is the one here.
        void RuleVisitor::note_record_type(clang::QualType type, clang::SourceLocation where)
        {
            clang::QualType current  = type;
            bool            indirect = false;
            uint32_t        depth    = 0U;

            // Peel arrays and pointers down to whatever is really being named. A pointer
            // anywhere on the way means the type was named indirectly.
            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                if (current.isNull())
                {
                    return;
                }

                if (const clang::ArrayType* array = context.getAsArrayType(current))
                {
                    current = array->getElementType();
                    continue;
                }

                if (current->isPointerType())
                {
                    indirect = true;
                    current  = current->getPointeeType();
                    continue;
                }

                break;
            }

            if (current.isNull() || current->isFunctionType())
            {
                return;
            }

            const auto* record = current->getAsRecordDecl();
            if (record == nullptr)
            {
                return;
            }

            note_record_use(record, indirect, where);
        }

        // Records what this unit does with one record type: whether it ever needs the
        // definition, and where it first names a pointer to it.
        void RuleVisitor::note_record_use(const clang::RecordDecl* record, bool indirect,
                                          clang::SourceLocation where)
        {
            const clang::RecordDecl* definition = record->getDefinition();
            if (definition == nullptr)
            {
                return; // already incomplete here, which is what the directive asks for
            }

            RecordUse& use = record_uses[definition];

            if (!indirect)
            {
                use.needs_definition = true;
                return;
            }

            // Only a pointer named in the **main file** is remembered. A use recorded in a
            // header would be reported at a location the main-file guard drops, so the
            // finding would vanish and the rule would look inert — which is exactly what
            // it looked like on the first run.
            const clang::SourceManager& sources = context.getSourceManager();

            if (use.first_pointer.isInvalid() &&
                (sources.getFileID(sources.getExpansionLoc(where)) == sources.getMainFileID()))
            {
                use.first_pointer = where;
            }
        }

        // Reaching a member, or asking for a record's size, needs the definition.
        void RuleVisitor::note_record_completeness(clang::QualType type)
        {
            clang::QualType current = type;

            if (current.isNull())
            {
                return;
            }

            if (current->isPointerType())
            {
                current = current->getPointeeType();
            }

            if (const clang::ArrayType* array = context.getAsArrayType(current))
            {
                current = array->getElementType();
            }

            if (current.isNull())
            {
                return;
            }

            const auto* record = current->getAsRecordDecl();
            if (record == nullptr)
            {
                return;
            }

            const clang::RecordDecl* definition = record->getDefinition();
            if (definition != nullptr)
            {
                record_uses[definition].needs_definition = true;
            }
        }

        // Read once the unit has been walked, beside the other whole-unit checks.
        void RuleVisitor::check_opaque_types()
        {
            const clang::SourceManager& sources = context.getSourceManager();

            for (const auto& entry : record_uses)
            {
                if (entry.second.needs_definition || entry.second.first_pointer.isInvalid())
                {
                    continue;
                }

                const clang::SourceLocation defined = entry.first->getLocation();

                // A record the compiler declares itself is in nobody's header: on x86-64
                // a va_list is an array of __va_list_tag, so every va_list parameter
                // holds a pointer to one.
                if (entry.first->isImplicit() || defined.isInvalid())
                {
                    continue;
                }

                if (sources.isInSystemHeader(defined))
                {
                    continue; // not the project's header to restructure
                }

                if (sources.getFileID(sources.getExpansionLoc(defined)) ==
                    sources.getMainFileID())
                {
                    continue; // hiding a definition from the file that writes it is moot
                }

                if (entry.first->getIdentifier() == nullptr)
                {
                    continue; // an unnamed record cannot be declared incomplete
                }

                reporter.report("R208", entry.second.first_pointer,
                                opaque_type_message(entry.first->getName()));
            }
        }

        std::string RuleVisitor::opaque_type_message(llvm::StringRef name)
        {
            return "This file only ever holds pointers to '" + name.str() +
                   "' and never reaches inside one, so it does not need to see how that "
                   "type is built. Declaring it incomplete here turns the pointer into an "
                   "opaque handle, and the file can then no longer come to depend on a "
                   "representation that is not its concern.";
        }

        // R207 · MISRA C:2025 Dir 4.6 — the basic numerical types should not be used to
        // declare objects; typedefs stating width and signedness are the vehicle the
        // Standard provides. A `long` has no fixed range, so code whose correctness depends
        // on that range changes meaning silently when the target changes, and nothing in
        // the declaration says which range was meant.
        //
        // **The question is what was *written*, never what the type canonically is.**
        // `uint32_t` canonically *is* `unsigned int`, so a detector that canonicalised
        // would report the very fix the directive asks for. Asking the declaration's own
        // sugar answers it: a typedef anywhere on the way means a typedef was written.
        //
        // Four exemptions, each from the guideline rather than from convenience:
        //
        //   - **main**, whose signature the language dictates;
        //   - **plain char**, which is the type for text — signed char and unsigned char
        //     are numerical and are reported;
        //   - **floating types**, which the directive excludes outright, their
        //     characteristics involving more than width;
        //   - a **typedef declaration itself**, which is where a basic type legitimately
        //     appears: that declaration *is* the vehicle being defined -- provided the
        //     name it defines states a width, which check_basic_numeric_typedef asks;
        //   - and in C, a **bit-field**, which the directive's third exception lets be
        //     declared with a basic type directly. Until 2026-10-17 every 'unsigned
        //     int flag: 1;' was a finding here. MISRA C++ Rule 6.9.2 has no such
        //     exception, so the twin is still asked of a C++ bit-field.
        void RuleVisitor::check_basic_numeric_type(const clang::DeclaratorDecl* declaration,
                                                   clang::QualType              type,
                                                   clang::SourceLocation        where)
        {
            if (declaration->isImplicit())
            {
                return;
            }

            const auto* field = llvm::dyn_cast<clang::FieldDecl>(declaration);
            if ((field != nullptr) && field->isBitField() && !analysing_cpp())
            {
                return; // Dir 4.6, Exception 3
            }

            // main's signature is the language's, not the programmer's.
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            if ((function != nullptr) && function->isMain())
            {
                return;
            }

            if (const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(declaration))
            {
                const auto* owner = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                    parameter->getParentFunctionOrMethod());
                if ((owner != nullptr) && owner->isMain())
                {
                    return;
                }
            }

            if (!is_written_as_basic_numeric(type))
            {
                return;
            }

            report_once(twin("R207", "R346"), where, basic_numeric_type_message());
        }

        // Whether a type *as written* reaches a basic numerical type without a typedef on
        // the way. Arrays and pointers are peeled, because what the object is built from is
        // the question; a typedef at any level ends it, since that is the compliant form.
        bool RuleVisitor::is_written_as_basic_numeric(clang::QualType type)
        {
            clang::QualType current = type;
            uint32_t        depth   = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                if (current.isNull())
                {
                    return false;
                }

                // A typedef anywhere on the way is the vehicle the directive asks for,
                // whatever it resolves to. This is the whole reason the written type is
                // asked rather than the canonical one.
                if (llvm::isa<clang::TypedefType>(current.getTypePtr()))
                {
                    return false;
                }

                if (const auto* parenthesised =
                        llvm::dyn_cast<clang::ParenType>(current.getTypePtr()))
                {
                    current = parenthesised->getInnerType();
                    continue;
                }

                if (const auto* array = llvm::dyn_cast<clang::ArrayType>(current.getTypePtr()))
                {
                    current = array->getElementType();
                    continue;
                }

                if (const auto* pointer =
                        llvm::dyn_cast<clang::PointerType>(current.getTypePtr()))
                {
                    current = pointer->getPointeeType();
                    continue;
                }

                break;
            }

            const auto* builtin =
                llvm::dyn_cast_or_null<clang::BuiltinType>(current.getTypePtr());
            if (builtin == nullptr)
            {
                return false;
            }

            switch (builtin->getKind())
            {
            case clang::BuiltinType::SChar:
            case clang::BuiltinType::UChar:
            case clang::BuiltinType::Short:
            case clang::BuiltinType::UShort:
            case clang::BuiltinType::Int:
            case clang::BuiltinType::UInt:
            case clang::BuiltinType::Long:
            case clang::BuiltinType::ULong:
            case clang::BuiltinType::LongLong:
            case clang::BuiltinType::ULongLong:
            case clang::BuiltinType::Int128:
            case clang::BuiltinType::UInt128:
                return true;

            default:
                // Plain char is the type for text, _Bool is not numerical, and the
                // floating types the directive excludes outright.
                return false;
            }
        }

        // R207 · the same directive, at the one place the check above lets a basic type
        // through: a typedef. The first exception is there so that the width-stating
        // names can be built at all, and the directive's own example draws the line by
        // the name -- an int typedef named for its width passes, one named for what it
        // holds ('speed_t') does not, being a name that fixes nothing. Until
        // 2026-10-17 every typedef was let through, so a project could satisfy the
        // directive by renaming 'int' to anything at all.
        //
        // The decidable core is the width: a name with no digit in it cannot state one in
        // figures. That is all that is asked, and it under-reports on purpose: whether a
        // name with digits also states a sign is not asked. A name that states a width
        // only by convention -- 'BYTE', 'WORD', 'DWORD', Lua's 'lu_byte', SQLite's
        // 'etByte', with or without a 'U' or an 'S' in front -- is reported like any
        // other: the convention is not the C Standard's, and such a name states no
        // signedness, or no width, in terms anyone can check. Until 2026-10-17 it was
        // passed over, and the user decided that it is not.
        //
        // Only a typedef written directly in terms of a basic numerical type is asked:
        // one defined through another typedef is the further abstraction the example
        // calls compliant, and a pointer, array or function type built from a basic type
        // is not a specific-length type at all.
        //
        // C only. MISRA C++ Rule 6.9.2 lets any type alias be defined with a standard
        // integer type, so the twin is not asked here.
        void RuleVisitor::check_basic_numeric_typedef(const clang::TypedefNameDecl* alias)
        {
            if (analysing_cpp() || alias->isImplicit() || (alias->getIdentifier() == nullptr) ||
                is_in_system_macro(alias->getLocation()))
            {
                return;
            }

            const clang::TypeSourceInfo* info = alias->getTypeSourceInfo();
            if (info == nullptr)
            {
                return;
            }

            clang::QualType         written       = info->getType();
            const clang::ParenType* parenthesised = nullptr;
            uint32_t                depth         = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                written = written.getLocalUnqualifiedType();
                if (written.isNull())
                {
                    return;
                }

                parenthesised = llvm::dyn_cast<clang::ParenType>(written.getTypePtr());
                if (parenthesised == nullptr)
                {
                    break;
                }

                written = parenthesised->getInnerType();
            }

            if (!llvm::isa<clang::BuiltinType>(written.getTypePtr()) ||
                !is_written_as_basic_numeric(written))
            {
                return; // another typedef, or a type that is not a basic integer one
            }

            const llvm::StringRef name = alias->getName();
            if (llvm::any_of(name, [](char character)
                             { return (character >= '0') && (character <= '9'); }))
            {
                return; // the name states a width, which is what the exception asks
            }

            if (names_stdint_type(name))
            {
                return; // the directive's own vehicle, which a C90 project defines itself
            }

            if (name == boolean_type_name())
            {
                return; // the project's Boolean, which the analyser was told is no number
            }

            report_once("R207", alias->getLocation(), basic_numeric_typedef_message(name));
        }

        // The four integer type names of <stdint.h> that state no width in figures --
        // the pointer-holding and the greatest-width types. The directive names
        // <stdint.h>'s types as the ones to use, and tells a C90 project to define its
        // own equivalents, so defining one of these is defining the vehicle it asks for;
        // the other names of the header carry their width in digits already. Until
        // 2026-10-17 a C90 project's 'typedef long intptr_t;' was reported, and so was
        // musl's alltypes.h.
        bool RuleVisitor::names_stdint_type(llvm::StringRef name)
        {
            return (name == "intptr_t") || (name == "uintptr_t") || (name == "intmax_t") ||
                   (name == "uintmax_t");
        }

        std::string RuleVisitor::basic_numeric_typedef_message(llvm::StringRef name)
        {
            return "The typedef '" + name.str() +
                   "' gives a basic numerical type a new name without stating its width, so "
                   "the implementation's choice is hidden rather than recorded. A basic type "
                   "belongs in a typedef that names a specific length, such as the "
                   "exact-width types of <stdint.h>; an abstract type such as this one can be "
                   "defined in terms of one of those.";
        }

        std::string RuleVisitor::basic_numeric_type_message()
        {
            return "This declares an object with one of the basic numerical types, whose "
                   "width the implementation chooses. Nothing here says what range was "
                   "meant, so code that depends on it changes meaning silently on another "
                   "target — declare it with a typedef that states width and signedness, "
                   "such as the exact-width types of <stdint.h>.";
        }

        std::string RuleVisitor::language_extension_message(const char* what)
        {
            return "This uses " + std::string(what) +
                   " rather than anything the C Standard defines, so the code only builds "
                   "with a toolchain that provides it and the Standard says nothing about "
                   "how it interacts with the rest of the language. Where it cannot be "
                   "avoided, keep it behind one macro or wrapper so the dependency is "
                   "visible in a single place.";
        }
    } // namespace detail
} // namespace envy_ast
