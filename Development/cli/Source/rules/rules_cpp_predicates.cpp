/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_predicates.cpp
* Description: Detector for MISRA C++:2023 Rule 28.3.1 (R472) -- what a callable
*              the standard library is handed as a predicate may do -- and the
*              table of what the library itself specifies a call modifies, which
*              Rule 8.14.1 (R375) shares with it.
*
* Comment: Rule 28.3.1 is classified Undecidable, and the undecidable half is
*          the one every rule about persistent side effects has: what a call
*          does.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      Execution policies
*                                    std::execution names
*                                    with a
*                                    using-declaration
*                                    recognised
********************************************************************************
*/

#include <iterator>

#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/StmtCXX.h>

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // Whose member a function handing the library a predicate is.
            enum class PredicateOwner : uint8_t
            {
                Algorithm,        // a function of namespace std
                List,             // a member of std::list or std::forward_list
                ConditionVariable // a member of std::condition_variable or _any
            };

            // One function of the library that takes a predicate: its name, whose it
            // is, which argument the predicate is -- counted back from the last, so
            // that an overload taking an execution policy first is the same row -- how
            // many arguments the library calls the predicate with, and how many
            // arguments, an execution policy aside, the fewest-argument form that takes
            // the predicate has. A call with fewer is a form with no predicate at all,
            // whose last argument may still be an unshared template type parameter
            // taken by value: merge's and unique_copy's output iterator, the start of
            // equal's, mismatch's and is_permutation's second range.
            struct LibraryPredicate
            {
                const char*    name;
                PredicateOwner owner;
                uint32_t       from_end;
                uint32_t       arity;
                uint32_t       present_at;
            };

            // The C++17 library clause's functions whose template parameter it names
            // Predicate, BinaryPredicate or Compare. replace_if and replace_copy_if are
            // the two where the predicate is not the last argument. The last column is
            // read off the clause's synopses, never off an implementation's overloads.
            constexpr LibraryPredicate LIBRARY_PREDICATES[] = {
                { "all_of", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "any_of", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "none_of", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "find_if", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "find_if_not", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "count_if", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "copy_if", PredicateOwner::Algorithm, 0U, 1U, 4U },
                { "remove_if", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "remove_copy_if", PredicateOwner::Algorithm, 0U, 1U, 4U },
                { "replace_if", PredicateOwner::Algorithm, 1U, 1U, 4U },
                { "replace_copy_if", PredicateOwner::Algorithm, 1U, 1U, 5U },
                { "is_partitioned", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "partition", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "stable_partition", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "partition_copy", PredicateOwner::Algorithm, 0U, 1U, 5U },
                { "partition_point", PredicateOwner::Algorithm, 0U, 1U, 3U },
                { "find_end", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "find_first_of", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "adjacent_find", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "mismatch", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "equal", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "is_permutation", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "search", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "search_n", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "unique", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "unique_copy", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "sort", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "stable_sort", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "partial_sort", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "partial_sort_copy", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "is_sorted", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "is_sorted_until", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "nth_element", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "lower_bound", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "upper_bound", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "equal_range", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "binary_search", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "merge", PredicateOwner::Algorithm, 0U, 2U, 6U },
                { "inplace_merge", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "includes", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "set_union", PredicateOwner::Algorithm, 0U, 2U, 6U },
                { "set_intersection", PredicateOwner::Algorithm, 0U, 2U, 6U },
                { "set_difference", PredicateOwner::Algorithm, 0U, 2U, 6U },
                { "set_symmetric_difference", PredicateOwner::Algorithm, 0U, 2U, 6U },
                { "push_heap", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "pop_heap", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "make_heap", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "sort_heap", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "is_heap", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "is_heap_until", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "min", PredicateOwner::Algorithm, 0U, 2U, 2U },
                { "max", PredicateOwner::Algorithm, 0U, 2U, 2U },
                { "minmax", PredicateOwner::Algorithm, 0U, 2U, 2U },
                { "min_element", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "max_element", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "minmax_element", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "clamp", PredicateOwner::Algorithm, 0U, 2U, 4U },
                { "lexicographical_compare", PredicateOwner::Algorithm, 0U, 2U, 5U },
                { "next_permutation", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "prev_permutation", PredicateOwner::Algorithm, 0U, 2U, 3U },
                { "remove_if", PredicateOwner::List, 0U, 1U, 1U },
                { "unique", PredicateOwner::List, 0U, 2U, 1U },
                { "merge", PredicateOwner::List, 0U, 2U, 2U },
                { "sort", PredicateOwner::List, 0U, 2U, 1U },
                { "wait", PredicateOwner::ConditionVariable, 0U, 0U, 2U },
                { "wait_for", PredicateOwner::ConditionVariable, 0U, 0U, 3U },
                { "wait_until", PredicateOwner::ConditionVariable, 0U, 0U, 3U },
            };

            // A class template of the library that takes a comparison or a predicate as
            // a template argument: which argument it is, and how many arguments the
            // library calls it with. The searchers' hash is not a predicate, and the
            // negators are C++17's deprecated ones, which std::not1 and std::not2 return.
            struct LibraryComparison
            {
                const char* name;
                uint32_t    argument;
                uint32_t    arity;
            };

            constexpr LibraryComparison LIBRARY_COMPARISONS[] = {
                { "set", 1U, 2U },
                { "multiset", 1U, 2U },
                { "map", 2U, 2U },
                { "multimap", 2U, 2U },
                { "priority_queue", 2U, 2U },
                { "default_searcher", 1U, 2U },
                { "boyer_moore_searcher", 2U, 2U },
                { "boyer_moore_horspool_searcher", 2U, 2U },
                { "unary_negate", 0U, 1U },
                { "binary_negate", 0U, 2U },
            };

            // The library's containers, whose modifiers the library clause says change
            // them (the reading R472-D2).
            constexpr llvm::StringLiteral LIBRARY_CONTAINERS[] = {
                "array",
                "basic_string",
                "deque",
                "forward_list",
                "list",
                "map",
                "multimap",
                "multiset",
                "priority_queue",
                "queue",
                "set",
                "stack",
                "unordered_map",
                "unordered_multimap",
                "unordered_multiset",
                "unordered_set",
                "vector",
            };

            // Their modifiers, as the clause's sections on modifiers and on the list
            // operations name them.
            constexpr llvm::StringLiteral CONTAINER_MODIFIERS[] = {
                "append",        "assign",        "clear",
                "emplace",       "emplace_after", "emplace_back",
                "emplace_front", "emplace_hint",  "erase",
                "erase_after",   "extract",       "fill",
                "insert",        "insert_after",  "insert_or_assign",
                "merge",         "pop",           "pop_back",
                "pop_front",     "push",          "push_back",
                "push_front",    "remove",        "remove_if",
                "replace",       "resize",        "reverse",
                "sort",          "splice",        "splice_after",
                "swap",          "try_emplace",   "unique",
            };

            // <cstdio>'s output functions: what they modify is a file.
            constexpr llvm::StringLiteral FILE_OUTPUT_FUNCTIONS[] = {
                "fprintf", "fputc",   "fputs", "fwrite",   "perror",  "printf",
                "putc",    "putchar", "puts",  "vfprintf", "vprintf",
            };

            template <std::size_t N>
            bool listed(const llvm::StringLiteral (&names)[N], llvm::StringRef name)
            {
                return std::find(std::begin(names), std::end(names), name) != std::end(names);
            }

            // Whether a declaration is inside namespace std at any depth -- a member of a
            // class of std as well, which Decl::isInStdNamespace does not say.
            bool declared_in_std(const clang::Decl* declaration)
            {
                const clang::DeclContext* context = declaration->getDeclContext();

                while (context != nullptr)
                {
                    if (context->isStdNamespace())
                    {
                        return true;
                    }

                    context = context->getParent();
                }

                return false;
            }

            // Whether namespace std::execution names a class: declares it, or brings it in
            // with a using-declaration, as libstdc++ does with the policies it declares in
            // __pstl::execution.
            bool named_in_std_execution(const clang::CXXRecordDecl* record)
            {
                clang::ASTContext&          ast       = record->getASTContext();
                const clang::DeclContext*   unit      = ast.getTranslationUnitDecl();
                const clang::NamespaceDecl* space     = nullptr;
                const clang::NamespaceDecl* execution = nullptr;
                const clang::NamedDecl*     target    = nullptr;

                for (const clang::NamedDecl* found : unit->lookup(&ast.Idents.get("std")))
                {
                    space = llvm::dyn_cast<clang::NamespaceDecl>(found);
                    if (space == nullptr)
                    {
                        continue;
                    }

                    for (const clang::NamedDecl* inner :
                         space->lookup(&ast.Idents.get("execution")))
                    {
                        execution = llvm::dyn_cast<clang::NamespaceDecl>(inner);
                        if (execution == nullptr)
                        {
                            continue;
                        }

                        for (const clang::NamedDecl* named :
                             execution->lookup(record->getDeclName()))
                        {
                            target = named;
                            if (const auto* shadow =
                                    llvm::dyn_cast<clang::UsingShadowDecl>(named))
                            {
                                target = shadow->getTargetDecl();
                            }

                            if (target->getCanonicalDecl() == record->getCanonicalDecl())
                            {
                                return true;
                            }
                        }
                    }
                }

                return false;
            }

            // Whether an argument is one of the execution policies the library clause
            // declares in namespace std::execution, which a parallel overload of an
            // algorithm takes before every other argument. A library may declare them
            // elsewhere and name them there (named_in_std_execution).
            bool is_execution_policy(const clang::Expr*          argument,
                                     const clang::SourceManager& sources)
            {
                const clang::CXXRecordDecl* record  = nullptr;
                const clang::DeclContext*   context = nullptr;
                clang::QualType             type    = argument->getType();

                if (type.isNull() || type->isDependentType())
                {
                    return false;
                }

                record = type.getNonReferenceType()->getAsCXXRecordDecl();
                if ((record == nullptr) || !sources.isInSystemHeader(record->getLocation()))
                {
                    return false;
                }

                context = record->getDeclContext();
                while ((context != nullptr) &&
                       (context->isTransparentContext() || context->isInlineNamespace()))
                {
                    context = context->getParent();
                }

                const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(context);
                if ((space == nullptr) || (space->getIdentifier() == nullptr) ||
                    (space->getName() != "execution"))
                {
                    return false;
                }

                return declared_in_std(space) || named_in_std_execution(record);
            }

            // The class of the library a type is, through typedefs, references and
            // qualifiers, where it is one declared in namespace std in a system header.
            const clang::CXXRecordDecl* library_class_of(clang::QualType             type,
                                                         const clang::SourceManager& sources)
            {
                const clang::CXXRecordDecl* record = nullptr;

                if (type.isNull() || type->isDependentType())
                {
                    return nullptr;
                }

                record = type.getNonReferenceType()->getAsCXXRecordDecl();
                if ((record == nullptr) || (record->getIdentifier() == nullptr) ||
                    !record->isInStdNamespace() ||
                    !sources.isInSystemHeader(record->getLocation()))
                {
                    return nullptr;
                }

                return record;
            }

            // Whether a class of the library is a stream: one that derives from
            // std::ios_base, which every stream of the clause does.
            bool is_library_stream(const clang::CXXRecordDecl* record, uint32_t depth)
            {
                const clang::CXXRecordDecl* base_record = nullptr;

                if ((record == nullptr) || (depth > 8U) || !record->hasDefinition())
                {
                    return false;
                }

                record = record->getDefinition();
                if ((record->getIdentifier() != nullptr) && record->isInStdNamespace() &&
                    (record->getName() == "ios_base"))
                {
                    return true;
                }

                for (const clang::CXXBaseSpecifier& base : record->bases())
                {
                    base_record = base.getType()->getAsCXXRecordDecl();
                    if (is_library_stream(base_record, depth + 1U))
                    {
                        return true;
                    }
                }

                return false;
            }

            // The object a member call is made on, as the program names it: before the
            // conversion to the base that declares the member, so that its class is the
            // object's own.
            const clang::Expr* member_call_object(const clang::CallExpr* call)
            {
                const clang::Expr* object = nullptr;

                if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
                {
                    object = member->getImplicitObjectArgument();
                }

                const auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);
                if ((op != nullptr) &&
                    llvm::isa_and_nonnull<clang::CXXMethodDecl>(op->getDirectCallee()) &&
                    (op->getNumArgs() > 0U))
                {
                    object = op->getArg(0U);
                }

                return (object != nullptr) ? object->IgnoreParenBaseCasts() : nullptr;
            }

            // The type of the object a member call is made on: a pointer's pointee for
            // '->'.
            clang::QualType object_type_of(const clang::Expr* object)
            {
                clang::QualType type = object->getType();

                if (!type.isNull() && type->isPointerType())
                {
                    type = type->getPointeeType();
                }

                return type;
            }
        } // namespace

        LibraryEffect library_effect_of(const clang::CallExpr*      call,
                                        const clang::SourceManager& sources,
                                        const clang::Expr*&         object)
        {
            const clang::FunctionDecl*  callee   = call->getDirectCallee();
            const clang::Expr*          receiver = nullptr;
            const clang::CXXRecordDecl* record   = nullptr;
            const clang::CXXMethodDecl* method   = nullptr;
            const auto*                 op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);

            object = nullptr;
            if ((callee == nullptr) ||
                !sources.isInSystemHeader(callee->getCanonicalDecl()->getLocation()))
            {
                return LibraryEffect::None;
            }

            // <cstdio>'s output functions, named in the global namespace or in std.
            if (callee->getDeclName().isIdentifier() &&
                listed(FILE_OUTPUT_FUNCTIONS, callee->getName()) &&
                !llvm::isa<clang::CXXMethodDecl>(callee))
            {
                return LibraryEffect::File;
            }

            // An insertion into or an extraction from a stream of the library, whether
            // the operator is the stream's member or a function of namespace std.
            if ((op != nullptr) &&
                ((op->getOperator() == clang::OO_LessLess) ||
                 (op->getOperator() == clang::OO_GreaterGreater)) &&
                (op->getNumArgs() == 2U) && declared_in_std(callee))
            {
                record = library_class_of(op->getArg(0U)->getType(), sources);
                if (is_library_stream(record, 0U))
                {
                    object = op->getArg(0U);
                    return LibraryEffect::Object;
                }

                return LibraryEffect::None;
            }

            // A container's modifier, or the subscript of a map, which inserts the key
            // it is not given -- by the class of the object, not of the member.
            method   = llvm::dyn_cast<clang::CXXMethodDecl>(callee);
            receiver = member_call_object(call);
            if ((method == nullptr) || method->isStatic() || method->isConst() ||
                (receiver == nullptr))
            {
                return LibraryEffect::None;
            }

            record = library_class_of(object_type_of(receiver), sources);
            if ((record == nullptr) || !listed(LIBRARY_CONTAINERS, record->getName()))
            {
                return LibraryEffect::None;
            }

            if ((op != nullptr) && (op->getOperator() == clang::OO_Subscript))
            {
                if ((record->getName() == "map") || (record->getName() == "unordered_map"))
                {
                    object = receiver;
                    return LibraryEffect::Object;
                }

                return LibraryEffect::None;
            }

            if (method->getDeclName().isIdentifier() &&
                listed(CONTAINER_MODIFIERS, method->getName()))
            {
                object = receiver;
                return LibraryEffect::Object;
            }

            return LibraryEffect::None;
        }

        const clang::Expr* library_element_container(const clang::Expr*          expr,
                                                     const clang::SourceManager& sources)
        {
            const auto*                 call     = llvm::dyn_cast<clang::CallExpr>(expr);
            const clang::FunctionDecl*  callee   = nullptr;
            const clang::Expr*          receiver = nullptr;
            const clang::CXXRecordDecl* record   = nullptr;
            const auto* op      = llvm::dyn_cast_or_null<clang::CXXOperatorCallExpr>(call);
            bool        element = false;

            if (call == nullptr)
            {
                return nullptr;
            }

            callee   = call->getDirectCallee();
            receiver = member_call_object(call);
            if ((callee == nullptr) || !llvm::isa<clang::CXXMethodDecl>(callee) ||
                (receiver == nullptr))
            {
                return nullptr;
            }

            record = library_class_of(object_type_of(receiver), sources);
            if ((record == nullptr) || !listed(LIBRARY_CONTAINERS, record->getName()))
            {
                return nullptr;
            }

            if (op != nullptr)
            {
                element = op->getOperator() == clang::OO_Subscript;
            }
            else if (callee->getDeclName().isIdentifier())
            {
                element = (callee->getName() == "at") || (callee->getName() == "front") ||
                          (callee->getName() == "back");
            }

            return element ? receiver : nullptr;
        }

        /*
         *   Whether one body of a predicate leaves a persistent side effect behind
         *   (Appendix C's term): it writes an object that outlives the call, accesses a
         *   volatile object, or raises an exception that leaves it. An object outlives
         *   the call where the tree says so -- static or thread storage, a capture, a
         *   member of the object the call is made on, the referent of an lvalue
         *   reference parameter that is not const, the pointee of a pointer whose value
         *   comes from outside the call -- and is the call's own where it is a local or
         *   a parameter taken by value; everything else, the referent of an rvalue
         *   reference parameter among it, is unknown, and an unknown target is never
         *   reported.
         *
         *   What does not run when the body runs is not read: a nested lambda's body
         *   (its init-captures are), a local class, an operand nothing evaluates, and a
         *   branch an if constexpr discards.
         */
        class RuleVisitor::PredicateBodyScan
            : public clang::RecursiveASTVisitor<RuleVisitor::PredicateBodyScan>
        {
        public:
            enum class Storage : uint8_t
            {
                Local,
                Outlives,
                Unknown
            };

            bool found = false;

        public:
            PredicateBodyScan(RuleVisitor& visitor, const clang::FunctionDecl* function,
                              const clang::CXXRecordDecl* closure)
                : visitor(visitor), function(function), closure(closure),
                  non_throwing(RuleVisitor::is_non_throwing(function))
            {
            }

            bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
            {
                const clang::VarDecl* captured = nullptr;

                for (const clang::LambdaCapture& capture : lambda->captures())
                {
                    captured = capture.capturesVariable()
                                   ? llvm::dyn_cast<clang::VarDecl>(capture.getCapturedVar())
                                   : nullptr;
                    if ((captured != nullptr) && captured->isInitCapture() &&
                        (captured->getInit() != nullptr))
                    {
                        static_cast<void>(
                            TraverseStmt(const_cast<clang::Expr*>(captured->getInit())));
                    }
                }

                return true;
            }

            bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
            {
                return true;
            }

            bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr)
            {
                if (!expr->isArgumentType() &&
                    expr->getArgumentExpr()->getType()->isVariableArrayType())
                {
                    return clang::RecursiveASTVisitor<
                        PredicateBodyScan>::TraverseUnaryExprOrTypeTraitExpr(expr);
                }

                return true;
            }

            bool TraverseCXXNoexceptExpr(clang::CXXNoexceptExpr*)
            {
                return true;
            }

            bool TraverseDecltypeTypeLoc(clang::DecltypeTypeLoc, bool)
            {
                return true;
            }

            bool TraverseRequiresExpr(clang::RequiresExpr*)
            {
                return true;
            }

            bool TraverseCXXTypeidExpr(clang::CXXTypeidExpr* expr)
            {
                if (!expr->isTypeOperand() && !expr->isPotentiallyEvaluated())
                {
                    return true;
                }

                return clang::RecursiveASTVisitor<PredicateBodyScan>::TraverseCXXTypeidExpr(
                    expr);
            }

            bool TraverseIfStmt(clang::IfStmt* statement)
            {
                std::optional<clang::Stmt*> kept;

                if (statement->isConstexpr())
                {
                    kept = statement->getNondiscardedCase(visitor.context);
                }

                if (!kept.has_value())
                {
                    return clang::RecursiveASTVisitor<PredicateBodyScan>::TraverseIfStmt(
                        statement);
                }

                static_cast<void>(TraverseStmt(statement->getInit()));
                static_cast<void>(TraverseStmt(statement->getCond()));
                if (*kept != nullptr)
                {
                    static_cast<void>(TraverseStmt(*kept));
                }

                return true;
            }

            // A throw inside the try block is caught here or not, which this does not
            // decide; one in a handler is not caught by the try the handler belongs to.
            bool TraverseCXXTryStmt(clang::CXXTryStmt* statement)
            {
                uint32_t index = 0U;

                ++try_depth;
                static_cast<void>(TraverseStmt(statement->getTryBlock()));
                --try_depth;

                for (index = 0U; index < statement->getNumHandlers(); ++index)
                {
                    static_cast<void>(TraverseStmt(statement->getHandler(index)));
                }

                return true;
            }

            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                if (op->isAssignmentOp())
                {
                    written(op->getLHS());
                }

                return true;
            }

            bool VisitUnaryOperator(clang::UnaryOperator* op)
            {
                if (op->isIncrementDecrementOp())
                {
                    written(op->getSubExpr());
                }

                return true;
            }

            // An overloaded assignment, increment or decrement writes its left operand
            // where it is a member that is not const, or a function taking that operand
            // by a reference that is not const.
            bool VisitCXXOperatorCallExpr(clang::CXXOperatorCallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                const auto*     method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
                clang::QualType first;

                if (!writes_left_operand(call->getOperator()) || (call->getNumArgs() == 0U) ||
                    (callee == nullptr))
                {
                    return true;
                }

                if (method != nullptr)
                {
                    if (method->isConst() || method->isStatic())
                    {
                        return true;
                    }
                }
                else
                {
                    if (callee->getNumParams() == 0U)
                    {
                        return true;
                    }

                    first = callee->getParamDecl(0U)->getType();
                    if (!first->isLValueReferenceType() ||
                        first.getNonReferenceType().isConstQualified())
                    {
                        return true;
                    }
                }

                written(call->getArg(0U));

                return true;
            }

            // What the library specifies a call of its own modifies (R472-D2).
            bool VisitCallExpr(clang::CallExpr* call)
            {
                const clang::Expr*  object = nullptr;
                const LibraryEffect effect =
                    library_effect_of(call, visitor.context.getSourceManager(), object);

                if (effect == LibraryEffect::File)
                {
                    found = true;
                }
                else if ((effect == LibraryEffect::Object) && (object != nullptr) &&
                         (object_storage(object) == Storage::Outlives))
                {
                    found = true;
                }

                return true;
            }

            bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast)
            {
                if ((cast->getCastKind() == clang::CK_LValueToRValue) &&
                    cast->getSubExpr()->getType().isVolatileQualified())
                {
                    found = true;
                }

                return true;
            }

            bool VisitCXXThrowExpr(clang::CXXThrowExpr*)
            {
                if ((try_depth == 0U) && !non_throwing)
                {
                    found = true;
                }

                return true;
            }

        private:
            RuleVisitor&                visitor;
            const clang::FunctionDecl*  function = nullptr;
            const clang::CXXRecordDecl* closure  = nullptr;
            const bool                  non_throwing;
            uint32_t                    try_depth = 0U;

            static bool writes_left_operand(clang::OverloadedOperatorKind kind)
            {
                switch (kind)
                {
                case clang::OO_Equal:
                case clang::OO_PlusEqual:
                case clang::OO_MinusEqual:
                case clang::OO_StarEqual:
                case clang::OO_SlashEqual:
                case clang::OO_PercentEqual:
                case clang::OO_CaretEqual:
                case clang::OO_AmpEqual:
                case clang::OO_PipeEqual:
                case clang::OO_LessLessEqual:
                case clang::OO_GreaterGreaterEqual:
                case clang::OO_PlusPlus:
                case clang::OO_MinusMinus:
                    return true;
                default:
                    return false;
                }
            }

            void written(const clang::Expr* target)
            {
                if (target->getType().isVolatileQualified() ||
                    (lvalue_storage(target, 0U) == Storage::Outlives))
                {
                    found = true;
                }
            }

            // The object a library call is made on: through '->' a pointer's pointee.
            Storage object_storage(const clang::Expr* object) const
            {
                if (object->getType()->isPointerType())
                {
                    return pointer_storage(object, 0U);
                }

                return lvalue_storage(object, 0U);
            }

            Storage lvalue_storage(const clang::Expr* expr, uint32_t depth) const
            {
                const clang::Expr* container = nullptr;

                if ((expr == nullptr) || (depth > ORIGIN_TRACE_LIMIT))
                {
                    return Storage::Unknown;
                }

                expr = expr->IgnoreParens();
                while (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr))
                {
                    if ((cast->getCastKind() != clang::CK_NoOp) &&
                        (cast->getCastKind() != clang::CK_DerivedToBase) &&
                        (cast->getCastKind() != clang::CK_UncheckedDerivedToBase))
                    {
                        return Storage::Unknown;
                    }

                    expr = cast->getSubExpr()->IgnoreParens();
                }

                if (const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(expr))
                {
                    if (const auto* binding =
                            llvm::dyn_cast<clang::BindingDecl>(named->getDecl()))
                    {
                        return lvalue_storage(binding->getBinding(), depth + 1U);
                    }

                    const auto* variable = llvm::dyn_cast<clang::VarDecl>(named->getDecl());

                    return (variable != nullptr) ? variable_storage(variable, depth)
                                                 : Storage::Unknown;
                }

                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expr))
                {
                    return member_storage(member, depth);
                }

                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expr))
                {
                    return (unary->getOpcode() == clang::UO_Deref)
                               ? pointer_storage(unary->getSubExpr(), depth + 1U)
                               : Storage::Unknown;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(expr))
                {
                    if (element->getBase()->IgnoreParenImpCasts()->getType()->isArrayType())
                    {
                        return lvalue_storage(element->getBase()->IgnoreParenImpCasts(),
                                              depth + 1U);
                    }

                    return pointer_storage(element->getBase(), depth + 1U);
                }

                if (const auto* comma = llvm::dyn_cast<clang::BinaryOperator>(expr))
                {
                    return (comma->getOpcode() == clang::BO_Comma)
                               ? lvalue_storage(comma->getRHS(), depth + 1U)
                               : Storage::Unknown;
                }

                if (llvm::isa<clang::MaterializeTemporaryExpr>(expr) ||
                    llvm::isa<clang::CompoundLiteralExpr>(expr))
                {
                    return Storage::Local;
                }

                // An element of a library container belongs to the container (R472-D2).
                container = library_element_container(expr, visitor.context.getSourceManager());
                if (container != nullptr)
                {
                    return object_storage(container);
                }

                return Storage::Unknown;
            }

            Storage member_storage(const clang::MemberExpr* member, uint32_t depth) const
            {
                const clang::ValueDecl* declared = member->getMemberDecl();
                const auto*             field    = llvm::dyn_cast<clang::FieldDecl>(declared);
                Storage                 holder   = Storage::Unknown;

                if (const auto* member_variable = llvm::dyn_cast<clang::VarDecl>(declared))
                {
                    return member_variable->hasGlobalStorage() ? Storage::Outlives
                                                               : Storage::Unknown;
                }

                if (field == nullptr)
                {
                    return Storage::Unknown;
                }

                holder = member->isArrow() ? pointer_storage(member->getBase(), depth + 1U)
                                           : lvalue_storage(member->getBase(), depth + 1U);

                // A reference member's referent was bound when the holder was made: only
                // a holder that outlives the call says where it is.
                if (field->getType()->isReferenceType())
                {
                    return (holder == Storage::Outlives) ? Storage::Outlives : Storage::Unknown;
                }

                return holder;
            }

            // Where a pointer value points.
            Storage pointer_storage(const clang::Expr* expr, uint32_t depth) const
            {
                const clang::Expr* operand = nullptr;

                if ((expr == nullptr) || (depth > ORIGIN_TRACE_LIMIT))
                {
                    return Storage::Unknown;
                }

                expr = expr->IgnoreParens();
                if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expr))
                {
                    switch (cast->getCastKind())
                    {
                    case clang::CK_NoOp:
                    case clang::CK_BitCast:
                    case clang::CK_DerivedToBase:
                    case clang::CK_UncheckedDerivedToBase:
                    case clang::CK_BaseToDerived:
                        return pointer_storage(cast->getSubExpr(), depth + 1U);
                    case clang::CK_ArrayToPointerDecay:
                        return lvalue_storage(cast->getSubExpr(), depth + 1U);
                    case clang::CK_LValueToRValue:
                        return held_pointer_storage(cast->getSubExpr(), depth + 1U);
                    default:
                        return Storage::Unknown;
                    }
                }

                if (llvm::isa<clang::CXXThisExpr>(expr))
                {
                    return Storage::Outlives;
                }

                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expr))
                {
                    if (unary->getOpcode() == clang::UO_AddrOf)
                    {
                        return lvalue_storage(unary->getSubExpr(), depth + 1U);
                    }

                    return unary->isIncrementDecrementOp()
                               ? held_pointer_storage(unary->getSubExpr(), depth + 1U)
                               : Storage::Unknown;
                }

                if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expr))
                {
                    if ((binary->getOpcode() == clang::BO_Add) ||
                        (binary->getOpcode() == clang::BO_Sub))
                    {
                        operand = binary->getLHS()->getType()->isPointerType()
                                      ? binary->getLHS()
                                      : binary->getRHS();
                        return pointer_storage(operand, depth + 1U);
                    }

                    if (binary->getOpcode() == clang::BO_Comma)
                    {
                        return pointer_storage(binary->getRHS(), depth + 1U);
                    }
                }

                return Storage::Unknown;
            }

            // Where a pointer read out of an object points: that depends on where the
            // object was given its value.
            Storage held_pointer_storage(const clang::Expr* expr, uint32_t depth) const
            {
                const clang::VarDecl* variable = nullptr;

                if ((expr == nullptr) || (depth > ORIGIN_TRACE_LIMIT))
                {
                    return Storage::Unknown;
                }

                expr = expr->IgnoreParens();
                if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expr))
                {
                    return (lvalue_storage(member, depth + 1U) == Storage::Outlives)
                               ? Storage::Outlives
                               : Storage::Unknown;
                }

                const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(expr);
                variable = (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl())
                                              : nullptr;
                if (variable == nullptr)
                {
                    return Storage::Unknown;
                }

                // Set before the call, or retargeted -- and a retargeting is itself a
                // write that outlives the call.
                if (variable->hasGlobalStorage() || captured(variable))
                {
                    return Storage::Outlives;
                }

                // The pointer an lvalue reference parameter names is the caller's. One
                // an rvalue reference names may be a temporary, as one taken by value is
                // the call's own: either points where the caller's value pointed while
                // the body leaves it there.
                if (llvm::isa<clang::ParmVarDecl>(variable))
                {
                    if (variable->getType()->isLValueReferenceType())
                    {
                        return Storage::Outlives; // the caller's pointer
                    }

                    return visitor.never_retargeted(variable) ? Storage::Outlives
                                                              : Storage::Unknown;
                }

                if (!local(variable) || !variable->hasInit())
                {
                    return Storage::Unknown;
                }

                if (variable->getType()->isReferenceType())
                {
                    return held_pointer_storage(variable->getInit(), depth + 1U);
                }

                return visitor.never_retargeted(variable)
                           ? pointer_storage(variable->getInit(), depth + 1U)
                           : Storage::Unknown;
            }

            Storage variable_storage(const clang::VarDecl* variable, uint32_t depth) const
            {
                clang::QualType type = variable->getType();

                if (variable->hasGlobalStorage() || captured(variable) ||
                    variable->isInitCapture())
                {
                    return Storage::Outlives;
                }

                if (llvm::isa<clang::ParmVarDecl>(variable))
                {
                    if (!local(variable))
                    {
                        return Storage::Unknown;
                    }

                    // An lvalue reference that is not const is the caller's object. An
                    // rvalue reference may be bound to a temporary the library made for
                    // this one call -- *it of an iterator that returns by value -- or to an
                    // object a move iterator hands on, which the tree does not tell apart:
                    // unknown, which can cost a finding and never make one.
                    if (type->isLValueReferenceType())
                    {
                        return type.getNonReferenceType().isConstQualified()
                                   ? Storage::Unknown
                                   : Storage::Outlives;
                    }

                    if (type->isRValueReferenceType())
                    {
                        return Storage::Unknown;
                    }

                    return Storage::Local;
                }

                if (type->isReferenceType())
                {
                    return variable->hasInit() ? lvalue_storage(variable->getInit(), depth + 1U)
                                               : Storage::Unknown;
                }

                return local(variable) ? Storage::Local : Storage::Unknown;
            }

            bool local(const clang::VarDecl* variable) const
            {
                const clang::DeclContext* context = variable->getDeclContext();

                return (context != nullptr) && (function != nullptr) &&
                       (context->getRedeclContext() ==
                        llvm::cast<clang::DeclContext>(function)->getRedeclContext());
            }

            bool captured(const clang::VarDecl* variable) const
            {
                if (closure == nullptr)
                {
                    return false;
                }

                for (const clang::LambdaCapture& capture : closure->captures())
                {
                    if (capture.capturesVariable() && (capture.getCapturedVar() == variable))
                    {
                        return true;
                    }
                }

                return false;
            }
        };

        /*
         *   The bodies of a generic lambda's call operator, as the compiler instantiated
         *   it for each call. The traversal never reaches them -- they are the closure
         *   class's members, which are implicit code -- so a call written in such a body
         *   is seen nowhere but here, and here it is asked only whether it hands the
         *   library a predicate.
         */
        class RuleVisitor::GenericLambdaPredicates
            : public clang::RecursiveASTVisitor<RuleVisitor::GenericLambdaPredicates>
        {
        public:
            explicit GenericLambdaPredicates(RuleVisitor& visitor) : visitor(visitor)
            {
            }

            bool VisitCallExpr(clang::CallExpr* call)
            {
                visitor.check_library_predicate(call);

                return true;
            }

            bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
            {
                visitor.check_generic_lambda_predicates(lambda);

                return clang::RecursiveASTVisitor<GenericLambdaPredicates>::TraverseLambdaExpr(
                    lambda);
            }

        private:
            RuleVisitor& visitor;
        };

        // R472 · MISRA C++:2023 Rule 28.3.1 — a predicate shall not have a persistent side
        // effect, and a function object used as one shall have a const call operator.
        //
        // A call written in the project (not in a system header, nor in a system header's
        // macro, through which the library passes the user's predicate on to itself) to
        // one of the table's functions, with at least as many arguments as the row's
        // fewest-argument form that takes the predicate -- an execution policy aside --
        // and where the argument the table names is declared by the function template as a
        // template type parameter taken by value that no other parameter uses. The count
        // is what tells merge's comparison from the output iterator of the form without
        // one; the parameter is what tells sort's comparison from lower_bound's value and
        // the four-iterator equal's last iterator. A template's pattern is never asked:
        // its instantiations are, and whether a pattern has a body depends on the target.
        void RuleVisitor::check_library_predicate(const clang::CallExpr* call)
        {
            const clang::SourceManager&        sources = context.getSourceManager();
            const clang::FunctionDecl*         callee  = nullptr;
            const clang::FunctionTemplateDecl* primary = nullptr;
            const clang::FunctionDecl*         pattern = nullptr;
            const clang::CXXRecordDecl*        parent  = nullptr;
            PredicateOwner                     owner   = PredicateOwner::Algorithm;
            clang::QualType                    declared;
            clang::QualType                    other;
            uint32_t                           index    = 0U;
            uint32_t                           another  = 0U;
            uint32_t                           supplied = 0U;
            bool                               shared   = false;

            if (!is_cpp)
            {
                return;
            }

            callee = call->getDirectCallee();
            if ((callee == nullptr) || !callee->getDeclName().isIdentifier())
            {
                return;
            }

            primary = callee->getPrimaryTemplate();
            if ((primary == nullptr) ||
                !sources.isInSystemHeader(callee->getCanonicalDecl()->getLocation()) ||
                sources.isInSystemHeader(sources.getExpansionLoc(call->getBeginLoc())) ||
                sources.isInSystemMacro(call->getBeginLoc()))
            {
                return;
            }

            if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(callee))
            {
                parent = method->getParent();
                if ((parent->getIdentifier() == nullptr) || !parent->isInStdNamespace())
                {
                    return;
                }

                if ((parent->getName() == "list") || (parent->getName() == "forward_list"))
                {
                    owner = PredicateOwner::List;
                }
                else if ((parent->getName() == "condition_variable") ||
                         (parent->getName() == "condition_variable_any"))
                {
                    owner = PredicateOwner::ConditionVariable;
                }
                else
                {
                    return;
                }
            }
            else if (!callee->getDeclContext()->getRedeclContext()->isStdNamespace())
            {
                return;
            }

            // The arguments that are not an execution policy: a form with fewer than
            // the row's present_at takes no predicate.
            supplied = call->getNumArgs();
            if ((supplied > 0U) && is_execution_policy(call->getArg(0U), sources))
            {
                --supplied;
            }

            pattern = primary->getTemplatedDecl();
            for (const LibraryPredicate& entry : LIBRARY_PREDICATES)
            {
                if ((entry.owner != owner) || (callee->getName() != entry.name) ||
                    (call->getNumArgs() <= entry.from_end) || (supplied < entry.present_at))
                {
                    continue;
                }

                index = call->getNumArgs() - 1U - entry.from_end;
                if (index >= pattern->getNumParams())
                {
                    continue;
                }

                declared = pattern->getParamDecl(index)->getType();
                if (!llvm::isa<clang::TemplateTypeParmType>(
                        declared.getCanonicalType().getUnqualifiedType()))
                {
                    continue; // a value, a reference or an iterator range, not a predicate
                }

                shared = false;
                for (another = 0U; another < pattern->getNumParams(); ++another)
                {
                    other = pattern->getParamDecl(another)->getType();
                    if ((another != index) &&
                        (other.getNonReferenceType().getCanonicalType().getUnqualifiedType() ==
                         declared.getCanonicalType().getUnqualifiedType()))
                    {
                        shared = true;
                    }
                }

                if (shared || llvm::isa<clang::CXXDefaultArgExpr>(call->getArg(index)))
                {
                    continue;
                }

                if (in_dependent_code(call))
                {
                    return;
                }

                judge_predicate_argument(call->getArg(index), entry.arity);
                return;
            }
        }

        // The second form the amplification covers: a comparison handed to a container,
        // a searcher or a negator as a template argument. Only the const clause needs no
        // body; the side-effect clause reads the call operator the library instantiated,
        // and on this toolchain the library rejects a used ordered container whose
        // comparison is not const, so for set, multiset, map and multimap it is reached
        // only where the container is declared and nothing more.
        void RuleVisitor::check_container_comparison(const clang::CXXRecordDecl* decl)
        {
            const auto* specialization =
                llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(decl);
            const clang::CXXRecordDecl* record = nullptr;
            const LibraryComparison*    entry  = nullptr;
            clang::QualType             type;

            if (!is_cpp || (specialization == nullptr) ||
                (specialization->getIdentifier() == nullptr) ||
                !specialization->isInStdNamespace())
            {
                return;
            }

            for (const LibraryComparison& candidate : LIBRARY_COMPARISONS)
            {
                if (specialization->getName() == candidate.name)
                {
                    entry = &candidate;
                }
            }

            if (entry == nullptr)
            {
                return;
            }

            const clang::TemplateArgumentList& arguments = specialization->getTemplateArgs();
            if ((entry->argument >= arguments.size()) ||
                (arguments[entry->argument].getKind() != clang::TemplateArgument::Type))
            {
                return;
            }

            type = arguments[entry->argument].getAsType();
            if (type.isNull() || type->isDependentType())
            {
                return;
            }

            record = type->getAsCXXRecordDecl();
            if ((record == nullptr) || !record->hasDefinition())
            {
                return;
            }

            record = record->getDefinition();
            if (context.getSourceManager().isInSystemHeader(record->getLocation()))
            {
                return;
            }

            judge_predicate_class(record, entry->arity);
        }

        // R472's half that no traversal reaches: a call written in a generic lambda's body,
        // which the compiler instantiates once per call of the lambda.
        void RuleVisitor::check_generic_lambda_predicates(const clang::LambdaExpr* lambda)
        {
            const clang::FunctionTemplateDecl* pattern = nullptr;

            if (!is_cpp || (lambda == nullptr) || !lambda->isGenericLambda())
            {
                return;
            }

            pattern = lambda->getDependentCallOperator();
            if (pattern == nullptr)
            {
                return;
            }

            GenericLambdaPredicates walker(*this);

            for (clang::FunctionDecl* specialization : pattern->specializations())
            {
                if (specialization->getBody() != nullptr)
                {
                    static_cast<void>(walker.TraverseStmt(specialization->getBody()));
                }
            }
        }

        // Whether a node is in a template's pattern -- code whose types are not yet
        // known, which the instantiations answer for.
        bool RuleVisitor::in_dependent_code(const clang::Stmt* node) const
        {
            clang::DynTypedNodeList   parents = context.getParents(*node);
            const clang::DeclContext* owner   = nullptr;

            while (!parents.empty())
            {
                if (const auto* lambda = parents[0].get<clang::LambdaExpr>())
                {
                    return (lambda->getCallOperator() != nullptr) &&
                           lambda->getCallOperator()->isDependentContext();
                }

                if (const auto* declaration = parents[0].get<clang::Decl>())
                {
                    owner = llvm::dyn_cast<clang::DeclContext>(declaration);
                    if (owner == nullptr)
                    {
                        owner = declaration->getDeclContext();
                    }

                    return (owner != nullptr) && owner->isDependentContext();
                }

                parents = context.getParents(parents[0]);
            }

            return false;
        }

        // Which callable an argument is: a lambda, a function named directly, by address
        // or as a template specialization, an object of a class of the project, or the
        // class std::ref and std::cref wrap. Anything else -- a pointer held in a
        // variable, std::function, std::bind, std::not_fn, a class of a system header --
        // is a value the tree does not settle, or the library's own call wrapper, and is
        // passed over.
        void RuleVisitor::judge_predicate_argument(const clang::Expr* argument, uint32_t arity)
        {
            const clang::Expr*          callable = argument;
            const clang::CXXRecordDecl* record   = nullptr;
            const clang::CXXRecordDecl* wrapped  = nullptr;
            clang::QualType             inner;
            bool                        stripping = true;

            while (stripping)
            {
                callable = callable->IgnoreParens();
                if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(callable))
                {
                    callable = cleanups->getSubExpr();
                }
                else if (const auto* temporary =
                             llvm::dyn_cast<clang::MaterializeTemporaryExpr>(callable))
                {
                    callable = temporary->getSubExpr();
                }
                else if (const auto* bound =
                             llvm::dyn_cast<clang::CXXBindTemporaryExpr>(callable))
                {
                    callable = bound->getSubExpr();
                }
                else if (const auto* construct =
                             llvm::dyn_cast<clang::CXXConstructExpr>(callable))
                {
                    if ((construct->getNumArgs() != 1U) ||
                        !construct->getConstructor()->isCopyOrMoveConstructor())
                    {
                        stripping = false;
                    }
                    else
                    {
                        callable = construct->getArg(0U);
                    }
                }
                else if (const auto* implicit =
                             llvm::dyn_cast<clang::ImplicitCastExpr>(callable))
                {
                    callable = implicit->getSubExpr();
                }
                else if (llvm::isa<clang::ExplicitCastExpr>(callable) &&
                         (callable->getType()->isFunctionPointerType() ||
                          callable->getType()->isFunctionReferenceType()))
                {
                    callable = llvm::cast<clang::ExplicitCastExpr>(callable)->getSubExpr();
                }
                else if (const auto* address = llvm::dyn_cast<clang::UnaryOperator>(callable))
                {
                    if ((address->getOpcode() != clang::UO_AddrOf) ||
                        !address->getSubExpr()->getType()->isFunctionType())
                    {
                        stripping = false;
                    }
                    else
                    {
                        callable = address->getSubExpr();
                    }
                }
                else
                {
                    stripping = false;
                }
            }

            if (const auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(callable))
            {
                judge_predicate_class(lambda->getLambdaClass(), arity);
                return;
            }

            if (const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(callable))
            {
                if (const auto* function =
                        llvm::dyn_cast<clang::FunctionDecl>(named->getDecl()))
                {
                    judge_predicate_function(function);
                    return;
                }
            }

            if (callable->getType().isNull() || callable->getType()->isDependentType())
            {
                return;
            }

            record = callable->getType()->getAsCXXRecordDecl();
            if ((record == nullptr) || !record->hasDefinition())
            {
                return;
            }

            record = record->getDefinition();
            if (!context.getSourceManager().isInSystemHeader(record->getLocation()))
            {
                judge_predicate_class(record, arity);
                return;
            }

            // std::reference_wrapper: the library calls the referenced object, so the
            // const clause is not the question -- what the call does to it is.
            const auto* wrapper =
                llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
            if ((wrapper == nullptr) || (wrapper->getIdentifier() == nullptr) ||
                !wrapper->isInStdNamespace() || (wrapper->getName() != "reference_wrapper") ||
                (wrapper->getTemplateArgs().size() != 1U) ||
                (wrapper->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type))
            {
                return;
            }

            inner   = wrapper->getTemplateArgs()[0].getAsType();
            wrapped = inner->getAsCXXRecordDecl();
            if ((wrapped == nullptr) || !wrapped->hasDefinition() ||
                context.getSourceManager().isInSystemHeader(
                    wrapped->getDefinition()->getLocation()))
            {
                return;
            }

            judge_wrapped_predicate(wrapped->getDefinition(), arity, inner.isConstQualified());
        }

        // The call operators a class offers for a call with @p arity arguments: its own,
        // or, where it declares none, those of the first level of bases that declares
        // any, through a using-declaration as well. A static or explicit-object call
        // operator is among them and stops the clauses below from asking anything.
        void RuleVisitor::viable_call_operators(const clang::CXXRecordDecl*           record,
                                                uint32_t                              arity,
                                                std::vector<const clang::NamedDecl*>& out) const
        {
            const clang::DeclarationName call =
                context.DeclarationNames.getCXXOperatorName(clang::OO_Call);
            std::vector<const clang::CXXRecordDecl*> level = { record };
            std::vector<const clang::CXXRecordDecl*> next;
            const clang::NamedDecl*                  target   = nullptr;
            const clang::FunctionDecl*               function = nullptr;
            const clang::CXXRecordDecl*              base     = nullptr;
            uint32_t                                 depth    = 0U;
            uint32_t                                 minimum  = 0U;
            uint32_t                                 maximum  = 0U;
            bool                                     open     = false;

            for (depth = 0U; (depth < 6U) && out.empty() && !level.empty(); ++depth)
            {
                next.clear();
                for (const clang::CXXRecordDecl* current : level)
                {
                    for (const clang::NamedDecl* found : current->lookup(call))
                    {
                        target = found;
                        if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(found))
                        {
                            target = shadow->getTargetDecl();
                        }

                        function = llvm::isa<clang::FunctionTemplateDecl>(target)
                                       ? llvm::cast<clang::FunctionTemplateDecl>(target)
                                             ->getTemplatedDecl()
                                       : llvm::dyn_cast<clang::FunctionDecl>(target);
                        if (function == nullptr)
                        {
                            continue;
                        }

                        // An explicit object parameter is not one of the call's arguments.
                        minimum = function->getMinRequiredExplicitArguments();
                        maximum = function->getNumNonObjectParams();
                        open    = function->isVariadic();
                        for (const clang::ParmVarDecl* parameter : function->parameters())
                        {
                            if (parameter->isParameterPack())
                            {
                                open = true;
                            }
                        }

                        if ((minimum <= arity) && (open || (maximum >= arity)))
                        {
                            out.push_back(target);
                        }
                    }

                    for (const clang::CXXBaseSpecifier& specifier : current->bases())
                    {
                        base = specifier.getType()->getAsCXXRecordDecl();
                        if ((base != nullptr) && base->hasDefinition())
                        {
                            next.push_back(base->getDefinition());
                        }
                    }
                }

                level.swap(next);
            }
        }

        // A class -- a lambda's closure among them -- handed over as a predicate. The
        // const clause first: every call operator that could serve is a member that is
        // neither static, nor explicit-object, nor const. Then, where exactly one could
        // serve and it is const, what its body does; for a member template, what every
        // instantiation of it the unit holds does. A class with both a const and a
        // non-const candidate is passed over: which one the library calls is overload
        // resolution against the library's own call, which this does not perform.
        void RuleVisitor::judge_predicate_class(const clang::CXXRecordDecl* record,
                                                uint32_t                    arity)
        {
            std::vector<const clang::NamedDecl*>    candidates;
            std::vector<const clang::FunctionDecl*> bodies;
            const clang::FunctionDecl*              function = nullptr;
            const clang::CXXMethodDecl*             method   = nullptr;
            bool                                    settled  = true;

            if ((record == nullptr) ||
                !judged_predicates.insert(std::make_tuple(record, arity, 0U)).second)
            {
                return;
            }

            viable_call_operators(record, arity, candidates);
            if (candidates.empty())
            {
                return;
            }

            for (const clang::NamedDecl* candidate : candidates)
            {
                function =
                    llvm::isa<clang::FunctionTemplateDecl>(candidate)
                        ? llvm::cast<clang::FunctionTemplateDecl>(candidate)->getTemplatedDecl()
                        : llvm::cast<clang::FunctionDecl>(candidate);
                method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
                if ((method == nullptr) || method->isStatic() ||
                    method->isExplicitObjectMemberFunction() || method->isConst())
                {
                    settled = false;
                }
            }

            if (settled)
            {
                reporter.report("R472", record->getLocation(),
                                predicate_not_const_message(record->isLambda()));
                return;
            }

            if (candidates.size() != 1U)
            {
                return;
            }

            function = llvm::isa<clang::FunctionTemplateDecl>(candidates.front())
                           ? llvm::cast<clang::FunctionTemplateDecl>(candidates.front())
                                 ->getTemplatedDecl()
                           : llvm::cast<clang::FunctionDecl>(candidates.front());
            method   = llvm::dyn_cast<clang::CXXMethodDecl>(function);
            if ((method == nullptr) || method->isStatic() ||
                method->isExplicitObjectMemberFunction())
            {
                return;
            }

            if (const auto* member_template =
                    llvm::dyn_cast<clang::FunctionTemplateDecl>(candidates.front()))
            {
                for (const clang::FunctionDecl* specialization :
                     member_template->specializations())
                {
                    if (specialization->getBody() != nullptr)
                    {
                        bodies.push_back(specialization);
                    }
                }
            }
            else if ((function->getDefinition() != nullptr) &&
                     (function->getDefinition()->getBody() != nullptr))
            {
                bodies.push_back(function->getDefinition());
            }

            if (predicate_leaves_effect(bodies, record->isLambda() ? record : nullptr))
            {
                reporter.report("R472", record->getLocation(), predicate_effect_message());
            }
        }

        // std::ref and std::cref: the library calls the wrapped object as an lvalue -- a
        // const one for cref -- so exactly one call operator must be the one called, and
        // what its body does to the object is the question. The const clause is not
        // applied: the wrapper's own call operator is const whatever the class's is.
        void RuleVisitor::judge_wrapped_predicate(const clang::CXXRecordDecl* record,
                                                  uint32_t arity, bool const_object)
        {
            std::vector<const clang::NamedDecl*>    candidates;
            std::vector<const clang::NamedDecl*>    called;
            std::vector<const clang::FunctionDecl*> bodies;
            const clang::FunctionDecl*              function = nullptr;
            const clang::CXXMethodDecl*             method   = nullptr;

            if (!judged_predicates
                     .insert(std::make_tuple(record, arity, const_object ? 2U : 1U))
                     .second)
            {
                return;
            }

            viable_call_operators(record, arity, candidates);
            for (const clang::NamedDecl* candidate : candidates)
            {
                function =
                    llvm::isa<clang::FunctionTemplateDecl>(candidate)
                        ? llvm::cast<clang::FunctionTemplateDecl>(candidate)->getTemplatedDecl()
                        : llvm::cast<clang::FunctionDecl>(candidate);
                method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
                if ((method != nullptr) && !method->isStatic() &&
                    !method->isExplicitObjectMemberFunction() &&
                    (!const_object || method->isConst()))
                {
                    called.push_back(candidate);
                }
            }

            if ((called.size() != 1U) || llvm::isa<clang::FunctionTemplateDecl>(called.front()))
            {
                return;
            }

            function = llvm::cast<clang::FunctionDecl>(called.front());
            if ((function->getDefinition() == nullptr) ||
                (function->getDefinition()->getBody() == nullptr))
            {
                return;
            }

            bodies.push_back(function->getDefinition());
            if (predicate_leaves_effect(bodies, record->isLambda() ? record : nullptr))
            {
                reporter.report("R472", record->getLocation(), predicate_effect_message());
            }
        }

        // A function handed over by name: its definition, where this unit holds it. One
        // defined in another unit is the guideline's whole-program half, which is not
        // checked (the reading R472-D3).
        void RuleVisitor::judge_predicate_function(const clang::FunctionDecl* function)
        {
            const clang::FunctionDecl*              definition = function->getDefinition();
            std::vector<const clang::FunctionDecl*> bodies;

            if ((definition == nullptr) || (definition->getBody() == nullptr) ||
                context.getSourceManager().isInSystemHeader(definition->getLocation()) ||
                !judged_predicates.insert(std::make_tuple(definition, 0U, 0U)).second)
            {
                return;
            }

            bodies.push_back(definition);
            if (predicate_leaves_effect(bodies, nullptr))
            {
                reporter.report("R472", definition->getLocation(), predicate_effect_message());
            }
        }

        // Whether every body leaves a persistent side effect: for a member template, an
        // effect in only some of its instantiations is not settled by which the library
        // calls, so it takes all of them. No body at all settles nothing.
        bool RuleVisitor::predicate_leaves_effect(
            const std::vector<const clang::FunctionDecl*>& bodies,
            const clang::CXXRecordDecl*                    closure)
        {
            if (bodies.empty())
            {
                return false;
            }

            for (const clang::FunctionDecl* body : bodies)
            {
                if (!body_leaves_effect(body, closure))
                {
                    return false;
                }
            }

            return true;
        }

        bool RuleVisitor::body_leaves_effect(const clang::FunctionDecl*  body,
                                             const clang::CXXRecordDecl* closure)
        {
            PredicateBodyScan scan(*this, body, closure);

            static_cast<void>(scan.TraverseStmt(body->getBody()));

            return scan.found;
        }

        // Whether a function is one an exception cannot leave: declared noexcept, or
        // noexcept( true ). A specification Clang has not yet worked out -- a defaulted
        // member's, an uninstantiated one -- is treated as non-throwing, so that the
        // answer can only cost a finding (the reading R472-D1, as the fidelity review
        // amended it: a throw out of such a function calls std::terminate, which Rule
        // 18.5.1 already reports).
        bool RuleVisitor::is_non_throwing(const clang::FunctionDecl* function)
        {
            const clang::FunctionProtoType* prototype = nullptr;

            if (function == nullptr)
            {
                return true;
            }

            prototype = function->getType()->getAs<clang::FunctionProtoType>();
            if (prototype == nullptr)
            {
                return false;
            }

            switch (prototype->getExceptionSpecType())
            {
            case clang::EST_Unevaluated:
            case clang::EST_Uninstantiated:
            case clang::EST_Unparsed:
            case clang::EST_DependentNoexcept:
                return true;
            default:
                return prototype->isNothrow();
            }
        }

        // Whether an exception raised at @p node leaves the function the node is written
        // in: no try block of that function holds the node in its try block -- a handler
        // is not the try block it belongs to -- and the function is not non-throwing.
        bool RuleVisitor::throw_leaves_function(const clang::Stmt* node) const
        {
            clang::DynTypedNodeList parents = context.getParents(*node);
            clang::DynTypedNode     child   = clang::DynTypedNode::create(*node);

            while (!parents.empty())
            {
                if (const auto* attempt = parents[0].get<clang::CXXTryStmt>())
                {
                    if (child.get<clang::Stmt>() == attempt->getTryBlock())
                    {
                        return false;
                    }
                }

                if (const auto* lambda = parents[0].get<clang::LambdaExpr>())
                {
                    return !is_non_throwing(lambda->getCallOperator());
                }

                if (const auto* function = parents[0].get<clang::FunctionDecl>())
                {
                    return !is_non_throwing(function);
                }

                child   = parents[0];
                parents = context.getParents(parents[0]);
            }

            return true;
        }

        std::string RuleVisitor::predicate_not_const_message(bool lambda)
        {
            if (lambda)
            {
                return "This lambda is handed to the standard library as a predicate and is "
                       "declared mutable, so its call operator is not const. The library may "
                       "copy a predicate and calls it as often, and in whatever order, it "
                       "chooses, so what the lambda changes between calls has no settled "
                       "meaning: remove mutable and keep any state outside the predicate.";
            }

            return "This class is handed to the standard library as a predicate, and none of "
                   "the call operators that could serve that use is declared const. The "
                   "library may copy a predicate and calls it as often, and in whatever "
                   "order, it chooses, so a function object used as one needs an operator() "
                   "declared const: declare it so and keep any state outside it.";
        }

        std::string RuleVisitor::predicate_effect_message()
        {
            return "This is handed to the standard library as a predicate, and a call to it "
                   "leaves something behind: it modifies a file, a stream or an object that "
                   "outlives the call, accesses a volatile object, or lets an exception out. "
                   "The library may copy a predicate and calls it as often, and in whatever "
                   "order, it chooses, so a predicate should only compute its answer.";
        }
    } // namespace detail
} // namespace envy_ast
