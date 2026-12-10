/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_standardc.cpp
* Description: Detectors for MISRA C:2025 chapter 1 (A standard C environment) —
*              the translation limits half of Rule 1.1.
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
        // A conforming implementation must be able to translate a program containing at
        // least one instance of each of these; past that it need not, so a program that
        // goes past one is relying on the toolchain in hand.
        //
        // What is deliberately *not* here: the significant-character limits, which are
        // chapter 5's four distinctness rules and would be reported twice; and the limits
        // on declarator and parenthesis nesting, which a syntax tree records only after
        // the parser has already folded them away.
        namespace limits
        {
            inline constexpr uint32_t FUNCTION_PARAMETERS = 127U;
            inline constexpr uint32_t CALL_ARGUMENTS      = 127U;
            inline constexpr uint32_t CASE_LABELS         = 1023U;
            inline constexpr uint32_t RECORD_MEMBERS      = 1023U;
            inline constexpr uint32_t ENUMERATION_MEMBERS = 1023U;
            inline constexpr uint32_t BLOCK_DECLARATIONS  = 511U;
            inline constexpr uint32_t BLOCK_NESTING       = 127U;
            inline constexpr uint32_t RECORD_NESTING      = 63U;
            inline constexpr uint32_t STRING_CHARACTERS   = 4095U;
            inline constexpr uint64_t OBJECT_BYTES        = 65535U;
        } // namespace limits

        // R047 · MISRA C:2025 Rule 1.1, the translation-limits half — the number of
        // parameters a definition declares, and the number of arguments a call passes.
        void RuleVisitor::check_declared_limits(const clang::FunctionDecl* function)
        {
            if (!function->isThisDeclarationADefinition())
            {
                return;
            }

            if (function->getNumParams() > limits::FUNCTION_PARAMETERS)
            {
                report_once("R047", function->getLocation(),
                            translation_limit_message("parameters in one function definition",
                                                      function->getNumParams(),
                                                      limits::FUNCTION_PARAMETERS));
            }
        }

        void RuleVisitor::check_call_limits(const clang::CallExpr* call)
        {
            if (call->getNumArgs() > limits::CALL_ARGUMENTS)
            {
                report_once("R047", call->getBeginLoc(),
                            translation_limit_message("arguments in one function call",
                                                      call->getNumArgs(),
                                                      limits::CALL_ARGUMENTS));
            }
        }

        // Case labels are counted for *this* switch only: the limit says so outright, and
        // a nested switch has a budget of its own.
        void RuleVisitor::check_switch_limits(const clang::SwitchStmt* statement)
        {
            const clang::SwitchCase* label = statement->getSwitchCaseList();
            uint32_t                 count = 0U;

            while (label != nullptr)
            {
                if (llvm::isa<clang::CaseStmt>(label))
                {
                    ++count;
                }

                label = label->getNextSwitchCase();
            }

            if (count > limits::CASE_LABELS)
            {
                report_once("R047", statement->getSwitchLoc(),
                            translation_limit_message("case labels in one switch statement",
                                                      count, limits::CASE_LABELS));
            }
        }

        // Members of one structure or union, and how deeply definitions of them nest.
        void RuleVisitor::check_record_limits(const clang::RecordDecl* record)
        {
            if (!record->isThisDeclarationADefinition())
            {
                return;
            }

            uint32_t           count   = 0U;
            uint32_t           nesting = 0U;
            const clang::Decl* outer   = nullptr;

            for (const clang::FieldDecl* field : record->fields())
            {
                (void)field;
                ++count;
            }

            if (count > limits::RECORD_MEMBERS)
            {
                report_once("R047", record->getLocation(),
                            translation_limit_message("members in one structure or union",
                                                      count, limits::RECORD_MEMBERS));
            }

            outer = llvm::dyn_cast_or_null<clang::Decl>(record->getDeclContext());
            while ((outer != nullptr) && llvm::isa<clang::RecordDecl>(outer))
            {
                ++nesting;
                outer = llvm::dyn_cast_or_null<clang::Decl>(outer->getDeclContext());
            }

            if (nesting > limits::RECORD_NESTING)
            {
                report_once(
                    "R047", record->getLocation(),
                    translation_limit_message("levels of nested structure or union definition",
                                              nesting, limits::RECORD_NESTING));
            }
        }

        void RuleVisitor::check_enum_limits(const clang::EnumDecl* declaration)
        {
            if (!declaration->isThisDeclarationADefinition())
            {
                return;
            }

            uint32_t count = 0U;

            for (const clang::EnumConstantDecl* constant : declaration->enumerators())
            {
                (void)constant;
                ++count;
            }

            if (count > limits::ENUMERATION_MEMBERS)
            {
                report_once("R047", declaration->getLocation(),
                            translation_limit_message("constants in one enumeration", count,
                                                      limits::ENUMERATION_MEMBERS));
            }
        }

        // Identifiers declared in one block, and how deeply blocks nest. The nesting is
        // counted by walking outwards rather than by carrying a counter through the
        // traversal, so nothing has to be kept in step across the visitors.
        void RuleVisitor::check_block_limits(const clang::CompoundStmt* block)
        {
            uint32_t           declared = 0U;
            uint32_t           nesting  = 0U;
            const clang::Stmt* outer    = nullptr;

            for (const clang::Stmt* statement : block->body())
            {
                const auto* declaration = llvm::dyn_cast_or_null<clang::DeclStmt>(statement);
                if (declaration == nullptr)
                {
                    continue;
                }

                for (const clang::Decl* named : declaration->decls())
                {
                    if (llvm::isa<clang::NamedDecl>(named))
                    {
                        ++declared;
                    }
                }
            }

            if (declared > limits::BLOCK_DECLARATIONS)
            {
                report_once("R047", block->getBeginLoc(),
                            translation_limit_message(
                                "identifiers with block scope declared in one block", declared,
                                limits::BLOCK_DECLARATIONS));
            }

            outer = single_parent(block);
            while (outer != nullptr)
            {
                if (llvm::isa<clang::CompoundStmt>(outer))
                {
                    ++nesting;
                }

                outer = single_parent(outer);
            }

            // Only the *first* block that crosses the limit is reported, not every block
            // inside it: one construct is one finding, at the place it has to change.
            if (nesting == (limits::BLOCK_NESTING + 1U))
            {
                report_once("R047", block->getBeginLoc(),
                            translation_limit_message("levels of nested block", nesting,
                                                      limits::BLOCK_NESTING));
            }
        }

        // The limit is on the characters of a string literal *after* concatenation, which
        // is what one StringLiteral node already represents.
        void RuleVisitor::check_string_limits(const clang::StringLiteral* literal)
        {
            if (literal->getLength() > limits::STRING_CHARACTERS)
            {
                report_once(
                    "R047", literal->getBeginLoc(),
                    translation_limit_message("characters in one string literal",
                                              static_cast<uint32_t>(literal->getLength()),
                                              limits::STRING_CHARACTERS));
            }
        }

        // The size limit applies in a hosted environment, which is where the guarantee is
        // made; a freestanding target has its own bounds and the rule points at the
        // implementation's documentation instead.
        void RuleVisitor::check_object_limits(const clang::VarDecl* declaration)
        {
            if (!context.getLangOpts().Freestanding)
            {
                const clang::QualType type = declaration->getType();

                // Through const_eval rather than asking the context directly: the guard
                // list here was one case short — an undeduced auto — and cost a crash
                // on any unit that reached an uninstantiated template. Keeping every
                // size query behind one function is the whole reason const_eval.hpp
                // exists.
                if (!type->isVariableArrayType())
                {
                    const uint64_t bytes =
                        static_cast<uint64_t>(type_size_bytes(type, context));

                    if (bytes > limits::OBJECT_BYTES)
                    {
                        report_once("R047", declaration->getLocation(),
                                    object_size_limit_message(bytes));
                    }
                }
            }
        }

        std::string RuleVisitor::translation_limit_message(const char* what, uint32_t found,
                                                           uint32_t guaranteed)
        {
            return "This uses " + std::to_string(found) + " " + std::string(what) +
                   ", and a conforming implementation only guarantees " +
                   std::to_string(guaranteed) +
                   ". Past that a compiler is entitled to reject the program, or to "
                   "translate it in a way the Standard does not describe, so the code "
                   "depends on the toolchain it was written against.";
        }

        std::string RuleVisitor::object_size_limit_message(uint64_t bytes)
        {
            return "This object is " + std::to_string(bytes) +
                   " bytes, and a conforming hosted implementation only guarantees 65535. "
                   "A larger one need not be accepted, so the declaration depends on the "
                   "toolchain it was written against.";
        }
    } // namespace detail
} // namespace envy_ast
