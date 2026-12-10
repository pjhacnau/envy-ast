/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_resources.cpp
* Description: Detectors for MISRA C:2025 chapter 22 (Resources) — the handles a
*              program acquires and must manage.
*
* Comment: Every rule in the chapter but 22.13 is classified Undecidable/System
*          — it asks what happens to a resource over the life of the program,
*          which no single translation unit settles.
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

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R186 · MISRA C:2025 Rule 22.13 — an object of one of the C11 threading types
        // must not have automatic or thread storage duration. Such an object has to
        // outlive every thread that might use it, and one on the stack or in
        // thread-local storage does not: the frame it lives in returns, or the thread it
        // belongs to ends, while another thread is still holding a reference. The
        // behaviour is undefined from that point on.
        void RuleVisitor::check_thread_object_storage(const clang::VarDecl* decl)
        {
            if (!is_thread_object_type(decl->getType()))
            {
                return;
            }

            if (decl->getTSCSpec() != clang::TSCS_unspecified)
            {
                reporter.report("R186", decl->getLocation(), thread_object_storage_message());
                return;
            }

            // Automatic storage duration: a block-scope object that is neither static
            // nor extern. A parameter is a separate matter — it is a copy of a handle
            // rather than the object itself, and the rule is about where the object
            // lives.
            if (llvm::isa<clang::ParmVarDecl>(decl))
            {
                return;
            }

            if (decl->hasLocalStorage())
            {
                reporter.report("R186", decl->getLocation(), thread_object_storage_message());
            }
        }

        // True if a declared type is, or is sugared through, one of the four threading
        // typedefs of <threads.h>. The typedef name is matched rather than whatever the
        // platform represents it with, so an ordinary integer or pointer of the same
        // underlying type is never mistaken for one — the same reasoning as the va_list
        // test in chapter 17.
        bool RuleVisitor::is_thread_object_type(clang::QualType type)
        {
            const clang::Type* current = type.getTypePtrOrNull();

            while (current != nullptr)
            {
                const auto* alias = llvm::dyn_cast<clang::TypedefType>(current);
                if (alias == nullptr)
                {
                    break;
                }

                const llvm::StringRef name = alias->getDecl()->getName();
                if ((name == "thrd_t") || (name == "mtx_t") || (name == "cnd_t") ||
                    (name == "tss_t"))
                {
                    return true;
                }

                current = alias->getDecl()->getUnderlyingType().getTypePtrOrNull();
            }

            return false;
        }

        // True if a type is a pointer to a stream control object — a pointer whose
        // pointee is, or is sugared through, the typedef the standard calls FILE. The
        // typedef name is matched rather than the struct behind it, for the same reason
        // as the threading types above: what an implementation represents a stream with
        // is its own affair, and another object of that same struct type is not a stream.
        bool RuleVisitor::is_file_pointer(clang::QualType type)
        {
            if (type.isNull() || !type->isPointerType())
            {
                return false;
            }

            const clang::Type* current = type->getPointeeType().getTypePtrOrNull();

            while (current != nullptr)
            {
                const auto* alias = llvm::dyn_cast<clang::TypedefType>(current);
                if (alias == nullptr)
                {
                    break;
                }

                if (alias->getDecl()->getName() == "FILE")
                {
                    return true;
                }

                current = alias->getDecl()->getUnderlyingType().getTypePtrOrNull();
            }

            return false;
        }

        // R178 · MISRA C:2025 Rule 22.5 — a pointer to a stream control object must not
        // be dereferenced. Such an object belongs to the library: how it is laid out and
        // where it has to live are the implementation's business, so the program may only
        // hand the pointer back to the library's stream functions.
        //
        // Classified Undecidable because the amplification reaches indirect copies too —
        // a byte-wise copy through a pointer that arrived from somewhere this pass cannot
        // follow. What a syntax tree settles is every form the standard's own example
        // gives, and those are the ones reported: '*pf' dereferencing the pointer, and
        // 'pf->member' reaching through it. The example's compliant line, 'pf2 = pf1',
        // copies the *pointer* and is untouched — which is the distinction the rule turns
        // on.
        //
        // The named indirect form is taken as well: handing a stream pointer to one of
        // the byte-wise library functions is the case the amplification calls out by
        // name, and the argument's type says so without any analysis.
        void RuleVisitor::check_file_dereference(const clang::Expr* expr,
                                                 clang::QualType    pointer_type)
        {
            if (!is_file_pointer(pointer_type))
            {
                return;
            }

            report_at_use("R178", expr->getBeginLoc(), file_dereference_message());
        }

        // The byte-wise functions the amplification names. Passing a stream pointer to
        // one of these copies or compares the object behind it, which is the same breach
        // written a different way.
        void RuleVisitor::check_file_byte_copy(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "memcpy") && (name != "memmove") && (name != "memcmp") &&
                (name != "memset"))
            {
                return;
            }

            uint32_t index = 0U;

            for (index = 0U; index < call->getNumArgs(); ++index)
            {
                const clang::Expr* argument = call->getArg(index)->IgnoreParenImpCasts();
                if (is_file_pointer(argument->getType()))
                {
                    report_at_use("R178", argument->getBeginLoc(), file_dereference_message());
                }
            }
        }

        // R175 · MISRA C:2025 Rule 22.2 — memory may only be released if the library
        // allocated it. Freeing storage that was never allocated, or freeing the same
        // block twice, is undefined.
        //
        // Undecidable, because whether a pointer still holds an allocated block depends on
        // paths. What a syntax tree settles is an argument that *demonstrably never came
        // from an allocator*: the address of storage a declaration owns -- an object, a
        // member or an element of one reached by '.' and by subscripts of arrays, a
        // compound literal -- an array of such storage that decayed, or a string literal.
        // The standard's own example, 'free ( &a )', is the first of those.
        //
        // Reached through a pointer, the storage is whatever the pointer addresses, which
        // may well be an allocated block: 'free ( &p[ 0 ] )' and 'free ( &*p )' free the
        // block p holds, and a structure's array member or its first member, reached by
        // '->', is at the address the allocator returned.
        //
        // Two more decidable shapes are reported: a local pointer whose only value, ever,
        // is the address of such storage, released where no condition around the release
        // asks about the pointer; and the second release of one block in one block read in
        // order (check_double_release).
        void RuleVisitor::check_release_of_unallocated(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if (((name != "free") && (name != "realloc")) || (call->getNumArgs() == 0U))
            {
                return;
            }

            const clang::Expr* argument = call->getArg(0U)->IgnoreParenCasts();

            // The address of declared storage: the storage is the declaration's, wherever
            // it lives.
            const auto* address_of = llvm::dyn_cast<clang::UnaryOperator>(argument);
            if ((address_of != nullptr) && (address_of->getOpcode() == clang::UO_AddrOf))
            {
                if (declared_storage_of(address_of->getSubExpr()))
                {
                    report_at_use("R175", argument->getBeginLoc(),
                                  release_unallocated_message());
                }
                return;
            }

            // A string literal has static storage duration.
            if (llvm::isa<clang::StringLiteral>(argument))
            {
                report_at_use("R175", argument->getBeginLoc(), release_unallocated_message());
                return;
            }

            // A declared array decays to a pointer to its own first element. Asked of the
            // type *as written* rather than after the decay, which is exactly what
            // IgnoreParenCasts leaves in place.
            if (argument->getType()->isArrayType())
            {
                if (declared_storage_of(argument))
                {
                    report_at_use("R175", argument->getBeginLoc(),
                                  release_unallocated_message());
                }
                return;
            }

            const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(argument);
            const auto* pointer =
                (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl()) : nullptr;
            if ((pointer != nullptr) && holds_only_declared_storage(pointer) &&
                !guarded_by_test_of(call, pointer))
            {
                reporter.report("R175", argument->getBeginLoc(),
                                alias_release_message(pointer->getName()));
            }
        }

        // Whether an lvalue is storage a declaration owns outright: the object a name
        // declares -- not one a reference stands for -- a member of such storage reached by
        // '.', an element of an array that is such storage, or a compound literal. A '->',
        // a dereference or a subscript of a pointer leaves it: what lies there is
        // whatever the pointer addresses.
        bool RuleVisitor::declared_storage_of(const clang::Expr* lvalue)
        {
            const clang::Expr*               current  = lvalue;
            const clang::Expr*               base     = nullptr;
            const clang::VarDecl*            variable = nullptr;
            const clang::DeclRefExpr*        named    = nullptr;
            const clang::MemberExpr*         member   = nullptr;
            const clang::ArraySubscriptExpr* element  = nullptr;
            uint32_t                         depth    = 0U;

            for (depth = 0U; (current != nullptr) && (depth < ACCESS_CHAIN_LIMIT); ++depth)
            {
                current = current->IgnoreParens();
                named   = llvm::dyn_cast<clang::DeclRefExpr>(current);
                member  = llvm::dyn_cast<clang::MemberExpr>(current);
                element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current);

                if (named != nullptr)
                {
                    variable = llvm::dyn_cast<clang::VarDecl>(named->getDecl());

                    return (variable != nullptr) && !variable->getType()->isReferenceType();
                }

                if (llvm::isa<clang::CompoundLiteralExpr>(current))
                {
                    return true;
                }

                if (member != nullptr)
                {
                    if (member->isArrow())
                    {
                        return false;
                    }

                    current = member->getBase();
                    continue;
                }

                if (element != nullptr)
                {
                    base = element->getBase()->IgnoreParenImpCasts();
                    if (!base->getType()->isArrayType())
                    {
                        return false; // a subscript of a pointer
                    }

                    current = base;
                    continue;
                }

                return false;
            }

            return false;
        }

        // Whether a local pointer only ever holds the address of declared storage: its
        // declaration gives it one, and nothing in its function writes it, increments
        // it, or takes its address.
        bool RuleVisitor::holds_only_declared_storage(const clang::VarDecl* pointer)
        {
            if (!pointer->isLocalVarDecl() || !pointer->getType()->isPointerType() ||
                (pointer->getInit() == nullptr) || !variable_never_written(pointer))
            {
                return false;
            }

            const clang::Expr* value = pointer->getInit()->IgnoreParenCasts();

            if (const auto* address_of = llvm::dyn_cast<clang::UnaryOperator>(value))
            {
                return (address_of->getOpcode() == clang::UO_AddrOf) &&
                       declared_storage_of(address_of->getSubExpr());
            }

            return value->getType()->isArrayType() && declared_storage_of(value);
        }

        // Whether a release sits under a condition that asks about the pointer: 'if ( p !=
        // local) free ( p );' is how code that sometimes swaps in an allocated block
        // writes it, and the other branch is the one that runs. Any test of the pointer in
        // an enclosing if, loop, '?:', '&&' or '||' leaves the release alone.
        bool RuleVisitor::guarded_by_test_of(const clang::Stmt*    node,
                                             const clang::VarDecl* pointer) const
        {
            const clang::Stmt*                current = node;
            const clang::Stmt*                parent  = nullptr;
            const clang::Expr*                tested  = nullptr;
            const clang::ConditionalOperator* choice  = nullptr;
            const clang::BinaryOperator*      op      = nullptr;
            PointerRefCollector               collector;

            collector.target = pointer;

            for (;;)
            {
                parent = enclosing_statement_of(current);
                if (parent == nullptr)
                {
                    return false;
                }

                tested = llvm::isa<clang::SwitchStmt>(parent)
                             ? nullptr
                             : controlling_expression_of(parent);
                choice = llvm::dyn_cast<clang::ConditionalOperator>(parent);
                op     = llvm::dyn_cast<clang::BinaryOperator>(parent);

                if (tested == current)
                {
                    tested = nullptr;
                }
                else if (choice != nullptr)
                {
                    tested = (choice->getCond() != current) ? choice->getCond() : nullptr;
                }
                else if (op != nullptr)
                {
                    tested = (op->isLogicalOp() && (op->getRHS() == current)) ? op->getLHS()
                                                                              : nullptr;
                }

                if (tested != nullptr)
                {
                    collector.uses.clear();
                    collector.TraverseStmt(const_cast<clang::Expr*>(tested));
                    if (!collector.uses.empty())
                    {
                        return true;
                    }
                }

                current = parent;
            }
        }

        // The statement or expression a node is directly part of, looking through the
        // declaration an initialiser belongs to -- which parent_statement_of does not, an
        // initialiser's parent being the VarDecl rather than its DeclStmt.
        const clang::Stmt* RuleVisitor::enclosing_statement_of(const clang::Stmt* node) const
        {
            const clang::DynTypedNodeList parents = context.getParents(*node);
            if (parents.empty())
            {
                return nullptr;
            }

            if (const auto* statement = parents[0].get<clang::Stmt>())
            {
                return statement;
            }

            const auto* declaration = parents[0].get<clang::Decl>();
            if (declaration == nullptr)
            {
                return nullptr;
            }

            const clang::DynTypedNodeList above = context.getParents(*declaration);

            return above.empty() ? nullptr : above[0].get<clang::Stmt>();
        }

        // Whether a variable keeps the value its declaration gave it: every use of it in
        // its function only reads it -- or is the operand of sizeof -- and nothing takes
        // its address, binds a reference to it or captures it by reference. Asked of a
        // local; anything else answers no.
        bool RuleVisitor::variable_never_written(const clang::VarDecl* variable)
        {
            const std::unordered_map<const clang::VarDecl*, bool>::const_iterator found =
                unwritten_variables.find(variable);
            if (found != unwritten_variables.end())
            {
                return found->second;
            }

            bool        unwritten = false;
            const auto* function  = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt* body    = (function != nullptr) ? function->getBody() : nullptr;
            const clang::Stmt* current = nullptr;
            const clang::Stmt* parent  = nullptr;
            const clang::ImplicitCastExpr* read = nullptr;
            PointerRefCollector            collector;

            if (variable->hasLocalStorage() && !llvm::isa<clang::ParmVarDecl>(variable) &&
                !variable->getType().isVolatileQualified() && (body != nullptr))
            {
                collector.target = variable;
                collector.TraverseStmt(const_cast<clang::Stmt*>(body));

                unwritten = !collector.captured_by_reference;
                for (const clang::DeclRefExpr* use : collector.uses)
                {
                    current = use;
                    parent  = parent_statement_of(current);

                    while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
                    {
                        current = parent;
                        parent  = parent_statement_of(current);
                    }

                    read = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
                    if (((read == nullptr) ||
                         (read->getCastKind() != clang::CK_LValueToRValue)) &&
                        !llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(parent))
                    {
                        unwritten = false;
                    }
                }
            }

            unwritten_variables[variable] = unwritten;

            return unwritten;
        }

        // The straight-line second release: 'free ( p );' standing as a statement, and
        // further down the same block another free or realloc of p with nothing between
        // that gives p a new value. The block is the standard's own second example less
        // its alias, which needs the paths -- 'free ( q )' after 'q = p' is not followed.
        //
        // The guards are the ones Rule 22.6's straight-line core turned out to need, and
        // they were put to this one before it was written rather than after: the scan
        // forgets everything at a label, a case or a default and after a jump, so a cleanup
        // block reached by goto is not read as following the release above it; it follows
        // only a local pointer whose address nothing takes, so no write through another
        // name can be missed; and an assignment, an increment or a compound assignment of p
        // anywhere in a statement ends the question for that statement -- except 'p =
        // realloc ( p, n )', whose argument is read before p is written, which is the
        // second release itself.
        void RuleVisitor::check_double_release(const clang::CompoundStmt* block)
        {
            std::unordered_set<const clang::VarDecl*>           released;
            std::vector<const clang::CallExpr*>                 calls;
            std::unordered_set<const clang::VarDecl*>::iterator held;
            const clang::VarDecl*                               freed   = nullptr;
            const clang::VarDecl*                               pointer = nullptr;
            bool                                                written = false;
            PointerRefCollector                                 collector;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement))
                {
                    released.clear();
                }

                if (!released.empty())
                {
                    calls.clear();
                    collect_release_calls(statement, calls);

                    for (const clang::CallExpr* release : calls)
                    {
                        pointer = released_pointer_of(release);
                        if ((pointer == nullptr) || (released.count(pointer) == 0U))
                        {
                            continue;
                        }

                        collector.target = pointer;
                        collector.uses.clear();
                        collector.TraverseStmt(const_cast<clang::Stmt*>(statement));

                        written = false;
                        for (const clang::DeclRefExpr* use : collector.uses)
                        {
                            written = written || !use_only_reads(use);
                        }

                        if (written && !is_reallocation_of(statement, release, pointer))
                        {
                            continue;
                        }

                        reporter.report("R175", release->getBeginLoc(),
                                        double_release_message());
                    }

                    // Whatever this statement writes is no longer the released block.
                    for (held = released.begin(); held != released.end();)
                    {
                        collector.target = *held;
                        collector.uses.clear();
                        collector.TraverseStmt(const_cast<clang::Stmt*>(statement));

                        written = false;
                        for (const clang::DeclRefExpr* use : collector.uses)
                        {
                            written = written || !use_only_reads(use);
                        }

                        held = written ? released.erase(held) : std::next(held);
                    }
                }

                freed = freed_by_statement(statement);
                if (freed != nullptr)
                {
                    released.insert(freed);
                }

                if (is_jump(statement))
                {
                    released.clear();
                }
            }
        }

        /*
         *   Every call to free or realloc inside a statement.
         */
        class ReleaseCallFinder : public clang::RecursiveASTVisitor<ReleaseCallFinder>
        {
        public:
            std::vector<const clang::CallExpr*>* out = nullptr;

        public:
            bool VisitCallExpr(clang::CallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                if ((callee != nullptr) && (callee->getIdentifier() != nullptr) &&
                    ((callee->getName() == "free") || (callee->getName() == "realloc")) &&
                    (call->getNumArgs() != 0U))
                {
                    out->push_back(call);
                }

                return true;
            }
        };

        void RuleVisitor::collect_release_calls(const clang::Stmt*                   statement,
                                                std::vector<const clang::CallExpr*>& calls)
        {
            ReleaseCallFinder finder;

            finder.out = &calls;
            finder.TraverseStmt(const_cast<clang::Stmt*>(statement));
        }

        // The local pointer a release call is given, if it is one this core follows: the
        // library's own free or realloc, given a local pointer whose address nothing in its
        // function takes.
        const clang::VarDecl*
        RuleVisitor::released_pointer_of(const clang::CallExpr* call) const
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || !is_standard_library_function(callee) ||
                (call->getNumArgs() == 0U))
            {
                return nullptr;
            }

            const auto* named =
                llvm::dyn_cast<clang::DeclRefExpr>(call->getArg(0U)->IgnoreParenCasts());
            const auto* pointer =
                (named != nullptr) ? llvm::dyn_cast<clang::VarDecl>(named->getDecl()) : nullptr;
            if ((pointer == nullptr) || !pointer->hasLocalStorage() ||
                !pointer->getType()->isPointerType() || pointer_address_taken(pointer))
            {
                return nullptr;
            }

            return pointer;
        }

        // The pointer a statement certainly releases: a statement that is exactly a call
        // to free on one. realloc is not one -- when it fails, the block it was given is
        // still allocated, and releasing it then is what the program must do.
        const clang::VarDecl*
        RuleVisitor::freed_by_statement(const clang::Stmt* statement) const
        {
            const auto* expression = llvm::dyn_cast<clang::Expr>(statement->IgnoreContainers());
            const auto* call =
                (expression != nullptr)
                    ? llvm::dyn_cast<clang::CallExpr>(expression->IgnoreParenCasts())
                    : nullptr;
            if (call == nullptr)
            {
                return nullptr;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (callee->getName() != "free"))
            {
                return nullptr;
            }

            return released_pointer_of(call);
        }

        // Whether a statement is 'p = realloc ( p, n )' with the release call given: the
        // assignment is p's only write, and its right operand is the call.
        bool RuleVisitor::is_reallocation_of(const clang::Stmt*     statement,
                                             const clang::CallExpr* release,
                                             const clang::VarDecl*  pointer)
        {
            const auto* expression = llvm::dyn_cast<clang::Expr>(statement->IgnoreContainers());
            const auto* op =
                (expression != nullptr)
                    ? llvm::dyn_cast<clang::BinaryOperator>(expression->IgnoreParenCasts())
                    : nullptr;
            if ((op == nullptr) || (op->getOpcode() != clang::BO_Assign) ||
                (op->getRHS()->IgnoreParenCasts() != release))
            {
                return false;
            }

            const auto* target =
                llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParens());

            return (target != nullptr) && (target->getDecl() == pointer);
        }

        // Whether a use of a variable only reads it: the operand of a read, of sizeof, or
        // the argument a release is given.
        bool RuleVisitor::use_only_reads(const clang::DeclRefExpr* use) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            const auto* read = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);

            return ((read != nullptr) && (read->getCastKind() == clang::CK_LValueToRValue)) ||
                   llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(parent);
        }

        // Whether anything in a pointer's function takes its address -- a way to write it
        // that no scan of the pointer's own uses would see.
        bool RuleVisitor::pointer_address_taken(const clang::VarDecl* pointer) const
        {
            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                pointer->getParentFunctionOrMethod());
            const clang::Stmt* body   = (function != nullptr) ? function->getBody() : nullptr;
            const clang::Stmt* parent = nullptr;
            const clang::UnaryOperator* op = nullptr;
            PointerRefCollector         collector;

            if (body == nullptr)
            {
                return true;
            }

            collector.target = pointer;
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            for (const clang::DeclRefExpr* use : collector.uses)
            {
                parent = parent_statement_of(use);

                while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
                {
                    parent = parent_statement_of(parent);
                }

                op = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
                if ((op != nullptr) && (op->getOpcode() == clang::UO_AddrOf))
                {
                    return true;
                }
            }

            return collector.captured_by_reference;
        }

        std::string RuleVisitor::double_release_message()
        {
            return "This releases a block that the same block of code already released, and "
                   "nothing in between gave the pointer a new value. Once freed, the block is "
                   "no longer allocated, and releasing it again is undefined.";
        }

        std::string RuleVisitor::alias_release_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' only ever holds the address of an object, an array or a compound literal "
                   "-- its declaration says so and nothing in this function changes it -- so "
                   "what is released here never came from malloc, calloc or realloc. Freeing "
                   "storage that was not allocated is undefined.";
        }

        // The mode string of a stream opened for reading only. 'r' alone opens for
        // reading; every writing mode says so with 'w', 'a' or '+', and the remaining
        // letters ('b', and C11's 'x') do not change the direction.
        bool RuleVisitor::is_read_only_mode(const clang::Expr* mode)
        {
            const auto* literal =
                llvm::dyn_cast<clang::StringLiteral>(mode->IgnoreParenImpCasts());
            if (literal == nullptr)
            {
                return false; // a mode computed at run time is not decidable here
            }

            const llvm::StringRef text = literal->getString();

            return text.starts_with("r") && (text.find('+') == llvm::StringRef::npos) &&
                   (text.find('w') == llvm::StringRef::npos) &&
                   (text.find('a') == llvm::StringRef::npos);
        }

        // What a mode string permits. The first character decides the direction, and a
        // '+' anywhere adds the other one; 'b' and C11's exclusive 'x' say nothing about
        // it. A mode built at run time answers neither, which leaves the open untracked.
        bool RuleVisitor::mode_access(const clang::Expr* mode, bool& reads, bool& writes)
        {
            reads  = false;
            writes = false;

            const auto* literal =
                llvm::dyn_cast<clang::StringLiteral>(mode->IgnoreParenImpCasts());
            if ((literal == nullptr) || literal->getString().empty())
            {
                return false;
            }

            const llvm::StringRef text = literal->getString();

            reads  = (text[0] == 'r');
            writes = (text[0] == 'w') || (text[0] == 'a');

            if (text.contains('+'))
            {
                reads  = true;
                writes = true;
            }

            return reads || writes;
        }

        // R176 · MISRA C:2025 Rule 22.3 — the same file must not be open for reading and
        // for writing at the same time through different streams. Each stream carries its
        // own buffer, so what one has written may or may not be visible through the other,
        // and the Standard does not say which.
        //
        // Undecidable in general: a file name can be built at run time, and the two opens
        // can sit in different functions or different translation units. What one block
        // settles is the shape the defect takes when it is written down — two opens naming
        // the same file as a literal, with the modes written out too, and no close of the
        // first between them.
        //
        // Opening a file several times for reading alone is permitted, and is not
        // reported. The conflict is a read against a write, in either order, which is why
        // the two directions are tracked separately rather than as "read-only or not":
        // a mode carrying '+' is both at once, and two of those on one file conflict with
        // each other.
        //
        // The scan forgets what it holds at a label, a case or a default, which can be
        // reached from where none of the earlier opens happened, and after a jump. It
        // holds a stream only while the stream is open on every path: a statement that
        // closes or freopens it on any path, gives its variable a value, takes its
        // address or hands it to anything but a library function that only reads or
        // writes through it lets it go (streams_let_go) -- a close in a branch, a close
        // macro, a project function that closes it, all of which the scan once read
        // past (the review of 2026-10-16). And an open inside a branch or a loop of the
        // block is checked against the files open when that statement begins, less what
        // the statement lets go of anywhere and the stream a condition says is null --
        // see check_nested_file_opens.
        void RuleVisitor::check_file_open_conflict(const clang::CompoundStmt* block)
        {
            std::vector<OpenFile>              open;
            std::vector<const clang::VarDecl*> closes;
            std::vector<const clang::VarDecl*> released;
            const clang::CallExpr*             opening = nullptr;
            OpenFile                           entry;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement))
                {
                    open.clear();
                }

                closes.clear();
                closed_streams_of(statement, closes);
                for (const clang::VarDecl* closed : closes)
                {
                    std::erase_if(open, [closed](const OpenFile& held)
                                  { return held.stream == closed; });
                }

                opening = opened_file_of(statement, entry);
                if (opening == nullptr)
                {
                    released.clear();
                    streams_let_go(statement, open, released);
                    std::erase_if(open,
                                  [&released](const OpenFile& held)
                                  {
                                      return (held.stream != nullptr) &&
                                             (std::find(released.begin(), released.end(),
                                                        held.stream) != released.end());
                                  });

                    if (!open.empty())
                    {
                        check_nested_file_opens(statement, open);
                    }

                    if (is_jump(statement))
                    {
                        open.clear();
                    }
                    continue;
                }

                for (const OpenFile& held : open)
                {
                    if ((held.name != entry.name) ||
                        !((held.reads && entry.writes) || (held.writes && entry.reads)))
                    {
                        continue;
                    }

                    reporter.report("R176", opening->getBeginLoc(),
                                    file_open_conflict_message(entry.name));
                    break;
                }

                open.push_back(entry);
            }
        }

        // The open a statement performs, if it is one this rule can judge: a call to fopen
        // with the file name and the mode both written as literals, either standing alone
        // or giving a variable its value. The variable is remembered so that closing it
        // ends the open; an open whose result goes nowhere this can name still counts,
        // since the stream is open either way.
        const clang::CallExpr* RuleVisitor::opened_file_of(const clang::Stmt* statement,
                                                           OpenFile&          entry)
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
            else if (const auto* expression = llvm::dyn_cast<clang::Expr>(statement))
            {
                source = expression->IgnoreParenCasts();

                if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(source))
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
            }

            if (source == nullptr)
            {
                return nullptr;
            }

            const auto* call = llvm::dyn_cast<clang::CallExpr>(source->IgnoreParenCasts());
            if (call == nullptr)
            {
                return nullptr;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (callee->getName() != "fopen") || (call->getNumArgs() < 2U))
            {
                return nullptr;
            }

            const auto* name =
                llvm::dyn_cast<clang::StringLiteral>(call->getArg(0U)->IgnoreParenImpCasts());
            if (name == nullptr)
            {
                return nullptr; // a file name built at run time is not decidable here
            }

            if (!mode_access(call->getArg(1U), entry.reads, entry.writes))
            {
                return nullptr;
            }

            entry.name   = name->getString().str();
            entry.stream = variable;

            return call;
        }

        std::string RuleVisitor::file_open_conflict_message(const std::string& name)
        {
            return "This opens '" + name +
                   "' while the same block already has it open through another stream, one "
                   "for reading and one for writing. Each stream buffers separately, so "
                   "what is written through one may or may not be seen through the other, "
                   "and the Standard does not say which — close the first before opening "
                   "the second.";
        }

        // R176's nested half. An open written inside a branch, a loop or a nested block
        // of the statement in hand runs while every file the enclosing block had open
        // when the statement began is still open, so a read against a write there is the
        // same conflict on every path into the branch -- the shape the comparison with
        // cppcheck found missing.
        //
        // Two things keep an inherited open from counting, and both were found as false
        // positives of the tool that does inherit them. A branch reached only when the
        // stream's pointer is null -- 'if ( f == NULL )', 'if ( !f )', the else of 'if (
        // f != NULL )' -- runs when the first open FAILED, and the open-or-create idiom
        // lives there: nothing is open, so nothing conflicts -- and that holds for a null
        // test that is one conjunct of an '&&' in the arm where it is true, or one
        // disjunct of an '||' in the arm where it is false (null_in_arm). And a stream the
        // statement lets go of anywhere, on any path (streams_let_go), is not inherited at
        // all: the caller has removed it before this is asked, since which of the
        // statement's paths closes it before the second open is a question this core does
        // not answer. A statement holding a label is passed over whole: a goto may enter
        // it from where nothing was open.
        void RuleVisitor::check_nested_file_opens(const clang::Stmt*           statement,
                                                  const std::vector<OpenFile>& open)
        {
            if (contains_label(statement))
            {
                return;
            }

            walk_nested_file_opens(statement, open);
        }

        // The streams among those held open that one statement may let go of: closed or
        // freopened on any path, or reached through its variable in any way other than
        // a test of the pointer, the operand of sizeof, or an argument of a Standard
        // Library function that reads or writes through the stream and keeps nothing
        // (is_observing_library_function) -- an assignment, an address taken, a copy, a
        // function of the project that may close it. Whatever this cannot place, it lets
        // go of: a stream held when it is not open is a finding on correct code.
        void RuleVisitor::streams_let_go(const clang::Stmt*                  statement,
                                         const std::vector<OpenFile>&        open,
                                         std::vector<const clang::VarDecl*>& released) const
        {
            PointerRefCollector collector;

            collect_any_closes(statement, released);

            for (const OpenFile& held : open)
            {
                if ((held.stream == nullptr) || (std::find(released.begin(), released.end(),
                                                           held.stream) != released.end()))
                {
                    continue;
                }

                collector.target = held.stream;
                collector.uses.clear();
                collector.TraverseStmt(const_cast<clang::Stmt*>(statement));

                for (const clang::DeclRefExpr* use : collector.uses)
                {
                    if (!stream_use_observes(use))
                    {
                        released.push_back(held.stream);
                        break;
                    }
                }
            }
        }

        // Whether one mention of a stream variable reads the pointer and lets it go
        // nowhere: tested, compared, the operand of sizeof, or handed to a library function
        // that only reads or writes through it.
        bool RuleVisitor::stream_use_observes(const clang::DeclRefExpr* use) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(parent))
            {
                return true;
            }

            const auto* read = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
            if ((read == nullptr) || (read->getCastKind() != clang::CK_LValueToRValue))
            {
                return false;
            }

            current = read;
            parent  = parent_statement_of(current);

            while ((parent != nullptr) &&
                   (llvm::isa<clang::ParenExpr>(parent) || llvm::isa<clang::CastExpr>(parent)))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (parent == nullptr)
            {
                return false;
            }

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();

                return (call->getCallee() != current) && (callee != nullptr) &&
                       (callee->getIdentifier() != nullptr) &&
                       is_standard_library_function(callee) &&
                       is_observing_library_function(callee->getName());
            }

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
            {
                return op->isComparisonOp() || op->isLogicalOp();
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(parent))
            {
                return unary->getOpcode() == clang::UO_LNot;
            }

            if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(parent))
            {
                return choice->getCond() == current;
            }

            return llvm::isa<clang::IfStmt>(parent) || llvm::isa<clang::WhileStmt>(parent) ||
                   llvm::isa<clang::DoStmt>(parent) || llvm::isa<clang::ForStmt>(parent);
        }

        // Walks the sub-statements of one statement, carrying the opens that hold in each.
        void RuleVisitor::walk_nested_file_opens(const clang::Stmt*           statement,
                                                 const std::vector<OpenFile>& inherited)
        {
            const clang::CallExpr* opening = nullptr;
            OpenFile               entry;

            if ((statement == nullptr) || inherited.empty())
            {
                return;
            }

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement))
            {
                walk_nested_file_opens(branch->getThen(),
                                       without_null_stream(inherited, branch->getCond(), true));
                walk_nested_file_opens(
                    branch->getElse(),
                    without_null_stream(inherited, branch->getCond(), false));

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement))
            {
                walk_nested_file_opens(loop->getBody(),
                                       without_null_stream(inherited, loop->getCond(), true));

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(statement))
            {
                walk_nested_file_opens(loop->getBody(),
                                       without_null_stream(inherited, loop->getCond(), true));

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(statement))
            {
                walk_nested_file_opens(loop->getBody(), inherited);

                return;
            }

            if (const auto* choice = llvm::dyn_cast<clang::SwitchStmt>(statement))
            {
                walk_nested_file_opens(choice->getBody(), inherited);

                return;
            }

            if (const auto* nested = llvm::dyn_cast<clang::CompoundStmt>(statement))
            {
                for (const clang::Stmt* inner : nested->body())
                {
                    walk_nested_file_opens(inner, inherited);
                }
                return;
            }

            if (const auto* labelled = llvm::dyn_cast<clang::SwitchCase>(statement))
            {
                walk_nested_file_opens(labelled->getSubStmt(), inherited);

                return;
            }

            if (const auto* attributed = llvm::dyn_cast<clang::AttributedStmt>(statement))
            {
                walk_nested_file_opens(attributed->getSubStmt(), inherited);

                return;
            }

            opening = opened_file_of(statement, entry);
            if (opening == nullptr)
            {
                return;
            }

            for (const OpenFile& held : inherited)
            {
                if ((held.name != entry.name) ||
                    !((held.reads && entry.writes) || (held.writes && entry.reads)))
                {
                    continue;
                }

                reporter.report("R176", opening->getBeginLoc(),
                                nested_open_conflict_message(entry.name));
                break;
            }
        }

        // The opens that still hold in one arm of a condition: all of them, less those whose
        // pointer the condition says is null in that arm.
        std::vector<OpenFile>
        RuleVisitor::without_null_stream(const std::vector<OpenFile>& open,
                                         const clang::Expr* condition, bool when_true) const
        {
            std::vector<OpenFile> kept;

            for (const OpenFile& held : open)
            {
                if ((held.stream != nullptr) && null_in_arm(condition, held.stream, when_true))
                {
                    continue;
                }

                kept.push_back(held);
            }

            return kept;
        }

        // Whether a variable's pointer is null whenever a condition comes out 'when_true':
        // 'f == NULL', 'NULL == f' and '!f' are null when true, 'f != NULL' and a bare 'f'
        // when false; '!' turns the arm round; a conjunct of '&&' that is null when true
        // makes the whole null when true, and a disjunct of '||' that is null when false
        // makes the whole null when false -- '( f == NULL) && ( errno == ENOENT )' is the
        // open-or-create idiom too. Anything else says nothing, which keeps the open.
        bool RuleVisitor::null_in_arm(const clang::Expr*    condition,
                                      const clang::VarDecl* variable, bool when_true) const
        {
            const clang::Expr*        tested = nullptr;
            const clang::DeclRefExpr* named  = nullptr;

            if (condition == nullptr)
            {
                return false;
            }

            const clang::Expr* inner = condition->IgnoreParenImpCasts();

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(inner))
            {
                if (op->getOpcode() == clang::BO_LAnd)
                {
                    return when_true && (null_in_arm(op->getLHS(), variable, true) ||
                                         null_in_arm(op->getRHS(), variable, true));
                }

                if (op->getOpcode() == clang::BO_LOr)
                {
                    return !when_true && (null_in_arm(op->getLHS(), variable, false) ||
                                          null_in_arm(op->getRHS(), variable, false));
                }

                if ((op->getOpcode() != clang::BO_EQ) && (op->getOpcode() != clang::BO_NE))
                {
                    return false;
                }

                const clang::Expr* left  = op->getLHS()->IgnoreParenImpCasts();
                const clang::Expr* right = op->getRHS()->IgnoreParenImpCasts();

                if (is_null_constant(right))
                {
                    tested = left;
                }
                else if (is_null_constant(left))
                {
                    tested = right;
                }
                else
                {
                    return false;
                }

                named = llvm::dyn_cast<clang::DeclRefExpr>(tested);

                return (named != nullptr) && (named->getDecl() == variable) &&
                       ((op->getOpcode() == clang::BO_EQ) == when_true);
            }

            if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(inner))
            {
                return (op->getOpcode() == clang::UO_LNot) &&
                       null_in_arm(op->getSubExpr(), variable, !when_true);
            }

            named = llvm::dyn_cast<clang::DeclRefExpr>(inner);

            return (named != nullptr) && named->getType()->isPointerType() &&
                   (named->getDecl() == variable) && !when_true;
        }

        // Whether an expression is a null pointer constant -- NULL, 0, '( void *) 0'.
        bool RuleVisitor::is_null_constant(const clang::Expr* expr) const
        {
            return (expr != nullptr) && !expr->isValueDependent() &&
                   (expr->isNullPointerConstant(context,
                                                clang::Expr::NPC_ValueDependentIsNotNull) !=
                    clang::Expr::NPCK_NotNull);
        }

        std::string RuleVisitor::nested_open_conflict_message(const std::string& name)
        {
            return "This opens '" + name +
                   "' while an enclosing block already has it open through another stream, "
                   "one for reading and one for writing, and nothing in between closes it. "
                   "Each stream buffers separately, so what is written through one may or "
                   "may not be seen through the other, and the Standard does not say which.";
        }

        // The library functions that hand out a resource, and the kind each hands out.
        // The kind matters because it decides what would release it.
        //
        // These are the five the rule's amplification names, and no others. tmpfile was on
        // this list until 2026-10-16: it does open a stream, but the rule is stated for
        // malloc, calloc, realloc, aligned_alloc and fopen, so a finding about tmpfile was
        // a finding the guideline does not make.
        RuleVisitor::ResourceKind
        RuleVisitor::acquired_resource_kind(const llvm::StringRef& name)
        {
            if (name == "fopen")
            {
                return ResourceKind::Stream;
            }

            if ((name == "malloc") || (name == "calloc") || (name == "realloc") ||
                (name == "aligned_alloc"))
            {
                return ResourceKind::Memory;
            }

            return ResourceKind::None;
        }

        // Whether a call releases a resource of a given kind. realloc is on the memory
        // list because it takes the block back: whatever happens next, the caller no
        // longer owns what it was given, so the acquisition this pass is following has
        // been answered for.
        bool RuleVisitor::releases_resource(const llvm::StringRef& name, ResourceKind kind)
        {
            if (kind == ResourceKind::Stream)
            {
                return (name == "fclose") || (name == "freopen");
            }

            return (name == "free") || (name == "realloc");
        }

        // The resource a value takes, if it is a call to one of the library's acquiring
        // functions: the call itself, behind parentheses and any conversion, explicit or
        // implicit -- '( char *) malloc ( n )' is the common spelling, and reading it
        // through implicit conversions alone hid every acquisition written that way. A
        // project's own 'malloc' is not one of them. An assignment never counts realloc:
        // 'p = realloc ( p, n )' gives back as much as it takes.
        RuleVisitor::ResourceKind RuleVisitor::library_acquisition(const clang::Expr* value,
                                                                   bool by_assignment) const
        {
            if (value == nullptr)
            {
                return ResourceKind::None;
            }

            const auto* call = llvm::dyn_cast<clang::CallExpr>(value->IgnoreParenCasts());
            if (call == nullptr)
            {
                return ResourceKind::None;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                !is_standard_library_function(callee) ||
                (by_assignment && (callee->getName() == "realloc")))
            {
                return ResourceKind::None;
            }

            return acquired_resource_kind(callee->getName());
        }

        // The resource a declaration takes, if it is one this rule follows: a local
        // pointer given its value by its own declaration, from a call to one of the
        // library's acquiring functions.
        RuleVisitor::ResourceKind
        RuleVisitor::acquired_resource_of(const clang::VarDecl* declaration) const
        {
            if (!declaration->hasLocalStorage() || (declaration->getInit() == nullptr) ||
                !declaration->getType()->isPointerType())
            {
                return ResourceKind::None;
            }

            return library_acquisition(declaration->getInit(), false);
        }

        // The resource an assignment takes: 'v = fopen ( ... );' standing as a statement,
        // with v a local pointer. An assignment whose own value is used -- 'q = p = malloc
        // ( n )', 'keep ( p = malloc ( n) )', 'if ( ( fp = fopen ( ...)) != NULL )' -- is
        // not one: the resource goes somewhere besides the variable, or is taken only on
        // the path the condition chooses.
        RuleVisitor::ResourceKind
        RuleVisitor::acquired_by_assignment(const clang::BinaryOperator* op,
                                            const clang::VarDecl*&       variable) const
        {
            variable = nullptr;

            if ((op->getOpcode() != clang::BO_Assign) || !is_value_discarded(op))
            {
                return ResourceKind::None;
            }

            const auto* target =
                llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParens());
            const auto* local = (target != nullptr)
                                    ? llvm::dyn_cast<clang::VarDecl>(target->getDecl())
                                    : nullptr;
            if ((local == nullptr) || !local->hasLocalStorage() ||
                !local->getType()->isPointerType())
            {
                return ResourceKind::None;
            }

            const ResourceKind kind = library_acquisition(op->getRHS(), true);
            if (kind != ResourceKind::None)
            {
                variable = local;
            }

            return kind;
        }

        // The resource a call takes and drops on the floor: an acquisition whose value is
        // discarded outright, or only compared and then lost -- 'if ( fopen ( name, "r")
        // != NULL )' as a test that a file exists opens a stream nothing can close.
        // realloc is not asked -- the block it is given stays with its owner when the call
        // fails -- and neither is anything besides the four functions that only acquire.
        RuleVisitor::ResourceKind
        RuleVisitor::acquisition_lost(const clang::CallExpr* call) const
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (callee->getName() == "realloc") || !is_standard_library_function(callee))
            {
                return ResourceKind::None;
            }

            const ResourceKind kind = acquired_resource_kind(callee->getName());
            if (kind == ResourceKind::None)
            {
                return ResourceKind::None;
            }

            const clang::Stmt* current = call;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) &&
                   (llvm::isa<clang::ParenExpr>(parent) || llvm::isa<clang::CastExpr>(parent)))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            const auto* outer = llvm::dyn_cast<clang::Expr>(current);
            if ((outer != nullptr) && is_value_discarded(outer))
            {
                return kind;
            }

            return result_only_tested(call) ? kind : ResourceKind::None;
        }

        // Whether the value of an expression goes only into a test: compared, negated, or
        // used whole as a condition, so that nothing keeps it afterwards.
        bool RuleVisitor::result_only_tested(const clang::Expr* expr) const
        {
            const clang::Stmt* current = expr;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) &&
                   (llvm::isa<clang::ParenExpr>(parent) || llvm::isa<clang::CastExpr>(parent)))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (parent == nullptr)
            {
                return false;
            }

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
            {
                return op->isComparisonOp();
            }

            if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
            {
                return op->getOpcode() == clang::UO_LNot;
            }

            return is_condition_of(parent, current);
        }

        // What one reference to a resource-holding variable does with it. Written the
        // strict way round on purpose: every shape that permits the claim to stand is
        // named here, and everything else is an escape.
        RuleVisitor::ResourceUse
        RuleVisitor::classify_resource_use(const clang::DeclRefExpr* reference,
                                           ResourceKind              kind) const
        {
            const clang::Stmt* current = reference;
            const clang::Stmt* parent  = nullptr;
            uint32_t           depth   = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                parent = single_parent(current);
                if (parent == nullptr)
                {
                    return ResourceUse::Escape;
                }

                // Transparent nodes: the use is whatever encloses them.
                if (llvm::isa<clang::ParenExpr>(parent) ||
                    llvm::isa<clang::ImplicitCastExpr>(parent) ||
                    llvm::isa<clang::ExplicitCastExpr>(parent))
                {
                    current = parent;
                    continue;
                }

                if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
                {
                    if (call->getCallee()->IgnoreParenImpCasts() == reference)
                    {
                        return ResourceUse::Escape; // calling through it: not this rule
                    }

                    const clang::FunctionDecl* callee = call->getDirectCallee();
                    if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                        !is_standard_library_function(callee))
                    {
                        // A project's own function may well release it, and commonly
                        // does — a 'cleanup ( fp )' helper is the ordinary arrangement.
                        return ResourceUse::Escape;
                    }

                    if (releases_resource(callee->getName(), kind))
                    {
                        return ResourceUse::Release;
                    }

                    return library_call_keeps_claim(call, current, callee->getName())
                               ? ResourceUse::Safe
                               : ResourceUse::Escape;
                }

                if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
                {
                    // A null check is the one binary use that neither releases the
                    // resource nor lets it out. The target of a plain assignment standing
                    // as a statement is written, not read: the variable is given another
                    // value, which loses this resource rather than handing it anywhere.
                    // Any other assignment lets it out.
                    if (op->isComparisonOp())
                    {
                        return ResourceUse::Safe;
                    }

                    return ((op->getOpcode() == clang::BO_Assign) &&
                            (op->getLHS() == current) && is_value_discarded(op))
                               ? ResourceUse::Write
                               : ResourceUse::Escape;
                }

                // Reaching into the block -- '*p', 'p[ i ]', 'p->m' -- reads or writes it
                // and lets nothing out, unless the address is taken again: '&p[ 0 ]' and
                // '&*p' are the block's own address by another spelling, and handed to
                // free they release it. That shape was a leak reported beside its own
                // release until 2026-10-16.
                if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
                {
                    if (op->getOpcode() == clang::UO_LNot)
                    {
                        return ResourceUse::Safe;
                    }

                    return ((op->getOpcode() == clang::UO_Deref) && !address_taken_of(op))
                               ? ResourceUse::Safe
                               : ResourceUse::Escape;
                }

                // Compared against the reference the walk started from, not against
                // the node it has climbed to: the base of a subscript carries the
                // implicit conversions this loop has already stepped over, so asking
                // about 'current' answers no for every 'p[i]' there is.
                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(parent))
                {
                    return ((element->getBase()->IgnoreParenImpCasts() == reference) &&
                            !address_taken_of(element))
                               ? ResourceUse::Safe
                               : ResourceUse::Escape;
                }

                if (const auto* access = llvm::dyn_cast<clang::MemberExpr>(parent))
                {
                    return (access->isArrow() &&
                            (access->getBase()->IgnoreParenImpCasts() == reference) &&
                            !address_taken_of(access))
                               ? ResourceUse::Safe
                               : ResourceUse::Escape;
                }

                return is_condition_of(parent, current) ? ResourceUse::Safe
                                                        : ResourceUse::Escape;
            }

            return ResourceUse::Escape;
        }

        // Whether an lvalue is the operand of '&', parentheses aside, or -- for an array
        // member -- decays into a pointer, which is the same address by another route.
        bool RuleVisitor::address_taken_of(const clang::Expr* lvalue) const
        {
            const clang::Stmt* current = lvalue;
            const clang::Stmt* parent  = single_parent(current);

            while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
            {
                current = parent;
                parent  = single_parent(current);
            }

            if (const auto* op = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent))
            {
                return op->getOpcode() == clang::UO_AddrOf;
            }

            const auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);

            return (cast != nullptr) && (cast->getCastKind() == clang::CK_ArrayToPointerDecay);
        }

        // Whether handing a resource to a Standard Library function leaves this function's
        // claim on it standing. Until 2026-10-16 every library function did, whatever it
        // did with the pointer -- so 'return memcpy ( d, s, n )', which hands the block to
        // the caller through memcpy's result, and thrd_create's argument, which the new
        // thread owns, were both reported as leaks. The answer is an allow-list now, as
        // everything else in this classifier is: a function known neither to keep the
        // pointer nor to hand it back, or one that hands it back through its result where
        // that result is dropped or only tested. A function declared in a system header
        // that is not on the list -- POSIX, the platform's own -- may keep it, and that is
        // an escape.
        bool RuleVisitor::library_call_keeps_claim(const clang::CallExpr* call,
                                                   const clang::Stmt*     argument,
                                                   llvm::StringRef        name) const
        {
            uint32_t index = 0U;

            for (index = 0U; index < call->getNumArgs(); ++index)
            {
                if (call->getArg(index) == argument)
                {
                    break;
                }
            }

            if ((index == call->getNumArgs()) || !is_observing_library_function(name))
            {
                return false;
            }

            // setvbuf and setbuf keep the buffer they are given for as long as the
            // stream lives.
            if (((name == "setvbuf") || (name == "setbuf")) && (index == 1U))
            {
                return false;
            }

            if (returns_pointer_argument(name, index))
            {
                return is_value_discarded(call) || result_only_tested(call);
            }

            return true;
        }

        // The Standard Library functions that read or write through the pointers they are
        // given and keep none of them. The conversions to a number are absent: their end
        // pointer is set into the argument, which hands it out again.
        bool RuleVisitor::is_observing_library_function(llvm::StringRef name)
        {
            static const char* const OBSERVERS[] = {
                "memchr",    "memcmp",   "memcpy",   "memmove",   "memset",  "strcat",
                "strchr",    "strcmp",   "strcoll",  "strcpy",    "strcspn", "strlen",
                "strncat",   "strncmp",  "strncpy",  "strpbrk",   "strrchr", "strspn",
                "strstr",    "strxfrm",  "fprintf",  "vfprintf",  "printf",  "vprintf",
                "sprintf",   "vsprintf", "snprintf", "vsnprintf", "fscanf",  "vfscanf",
                "scanf",     "vscanf",   "sscanf",   "vsscanf",   "fputs",   "puts",
                "fputc",     "putc",     "fgetc",    "getc",      "fgets",   "fread",
                "fwrite",    "fseek",    "ftell",    "rewind",    "fgetpos", "fsetpos",
                "feof",      "ferror",   "clearerr", "fflush",    "ungetc",  "perror",
                "remove",    "rename",   "fopen",    "setvbuf",   "setbuf",  "fputwc",
                "putwc",     "fgetwc",   "getwc",    "fputws",    "fgetws",  "fwprintf",
                "vfwprintf", "fwscanf",  "vfwscanf", "fwide",     "wcslen",  "wcscpy",
                "wcsncpy",   "wcscat",   "wcsncat",  "wcscmp",    "wcsncmp", "wcschr",
                "wcsrchr",   "wcsstr",   "wmemcpy",  "wmemmove",  "wmemset", "wmemcmp",
                "wmemchr",   "atof",     "atoi",     "atol",      "atoll",   "qsort",
                "bsearch",   "mbstowcs", "wcstombs", "mblen",     "mbtowc",  "wctomb"
            };

            for (const char* const candidate : OBSERVERS)
            {
                if (name == candidate)
                {
                    return true;
                }
            }

            return false;
        }

        // Whether a library function's result is, or points into, the argument at one
        // position -- the destination of a copy, the string a search runs over, the array
        // bsearch looks in.
        bool RuleVisitor::returns_pointer_argument(llvm::StringRef name, uint32_t index)
        {
            static const char* const FIRST_ARGUMENT[] = {
                "memchr",  "memcpy",   "memmove", "memset",  "strcat", "strchr",  "strcpy",
                "strncat", "strncpy",  "strpbrk", "strrchr", "strstr", "fgets",   "fgetws",
                "wcscpy",  "wcsncpy",  "wcscat",  "wcsncat", "wcschr", "wcsrchr", "wcsstr",
                "wmemcpy", "wmemmove", "wmemset", "wmemchr"
            };

            if (name == "bsearch")
            {
                return index == 1U;
            }

            if (index != 0U)
            {
                return false;
            }

            for (const char* const candidate : FIRST_ARGUMENT)
            {
                if (name == candidate)
                {
                    return true;
                }
            }

            return false;
        }

        // Whether a statement is one that tests an expression, and that expression is the
        // one given — 'if ( fp )' and 'while ( fp )' read the pointer without letting it
        // out anywhere.
        bool RuleVisitor::is_condition_of(const clang::Stmt* statement,
                                          const clang::Stmt* tested)
        {
            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement))
            {
                return branch->getCond() == tested;
            }

            if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement))
            {
                return loop->getCond() == tested;
            }

            if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(statement))
            {
                return loop->getCond() == tested;
            }

            if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(statement))
            {
                return loop->getCond() == tested;
            }

            if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(statement))
            {
                return choice->getCond() == tested;
            }

            return false;
        }

        /*
         *   One resource a function body takes from the library: where it was acquired,
         *   what kind it is, whether anything releases it, and whether anything lets it
         *   out of the function. Rule 22.1 needs all four at once. A resource whose value
         *   was dropped outright has no variable at all.
         */
        struct ResourceState
        {
            const clang::VarDecl*     variable = nullptr;
            RuleVisitor::ResourceKind kind     = RuleVisitor::ResourceKind::None;
            clang::SourceLocation     where;
            bool                      released = false;
            bool                      escaped  = false;
        };

        /*
         *   Walks one body, recording each resource it takes -- by a declaration, by an
         *   assignment standing as a statement, or dropped on the floor -- and every
         *   reference to a local variable. The references are classified afterwards, all
         *   of them against every acquisition of their variable, so that a release written
         *   before an acquisition in the text (a loop that closes the previous stream and
         *   opens the next) still counts. A vector rather than a map because the order
         *   findings come out in has to be the same on every run, and there are only ever
         *   a handful per function.
         */
        class ResourceAcquisitionCollector
            : public clang::RecursiveASTVisitor<ResourceAcquisitionCollector>
        {
        public:
            const RuleVisitor*                     visitor = nullptr;
            std::vector<ResourceState>             acquisitions;
            std::vector<ResourceState>             dropped;
            std::vector<const clang::DeclRefExpr*> references;

        public:
            bool VisitVarDecl(clang::VarDecl* declaration)
            {
                const RuleVisitor::ResourceKind kind =
                    visitor->acquired_resource_of(declaration);

                if (kind != RuleVisitor::ResourceKind::None)
                {
                    acquisitions.push_back(
                        { declaration, kind, declaration->getLocation(), false, false });
                }

                return true;
            }

            bool VisitBinaryOperator(clang::BinaryOperator* op)
            {
                const clang::VarDecl*           variable = nullptr;
                const RuleVisitor::ResourceKind kind =
                    visitor->acquired_by_assignment(op, variable);

                if (kind != RuleVisitor::ResourceKind::None)
                {
                    acquisitions.push_back({ variable, kind, op->getBeginLoc(), false, false });
                }

                return true;
            }

            bool VisitCallExpr(clang::CallExpr* call)
            {
                const RuleVisitor::ResourceKind kind = visitor->acquisition_lost(call);

                if (kind != RuleVisitor::ResourceKind::None)
                {
                    dropped.push_back({ nullptr, kind, call->getBeginLoc(), false, false });
                }

                return true;
            }

            bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
            {
                if (llvm::isa<clang::VarDecl>(reference->getDecl()))
                {
                    references.push_back(reference);
                }

                return true;
            }

            // Every reference to an acquired variable, classified against the kind it
            // was acquired as. A variable acquired twice is one claim: a release of
            // either is taken as a release of both, which only ever silences a report.
            void classify()
            {
                RuleVisitor::ResourceUse use = RuleVisitor::ResourceUse::Safe;

                for (const clang::DeclRefExpr* reference : references)
                {
                    for (ResourceState& held : acquisitions)
                    {
                        if (held.variable != reference->getDecl())
                        {
                            continue;
                        }

                        use = visitor->classify_resource_use(reference, held.kind);

                        held.released =
                            held.released || (use == RuleVisitor::ResourceUse::Release);
                        held.escaped =
                            held.escaped || (use == RuleVisitor::ResourceUse::Escape);
                    }
                }
            }
        };

        // R174 · MISRA C:2025 Rule 22.1 — every resource the program takes from the
        // library at run time must be released explicitly. One that is not is lost for the
        // rest of the program's life, and in a system that runs for a long time the supply
        // eventually runs out.
        //
        // Undecidable in general, and for two reasons at once: whether a release happens
        // depends on the path taken, and the resource can be released by a function this
        // pass never sees. What one body settles is the case where **it owns the resource
        // outright and does nothing with it at all**: a local variable given a resource by
        // its own declaration or by an assignment standing as a statement, whose every
        // use in the function is one that provably neither releases it nor hands it
        // anywhere else, and among which there is no release. Such a resource has
        // certainly leaked, on every path, whatever the rest of the program does. So has
        // one whose value is dropped where it is taken -- 'malloc ( 8U );', or an fopen
        // only compared against NULL.
        //
        // The whole weight of that rests on the classification of uses, so it is written
        // the strict way round: a use is an escape unless it is recognised. Passing the
        // pointer to a *project* function is an escape — that function may well close it,
        // and commonly does — and so is passing it to a library function this classifier
        // does not know to leave it alone. Anything the walk does not recognise ends the
        // claim rather than being assumed harmless.
        void RuleVisitor::check_unreleased_resource(clang::FunctionDecl* function)
        {
            const clang::Stmt* body = function->getBody();
            if (body == nullptr)
            {
                return;
            }

            ResourceAcquisitionCollector collector;

            collector.visitor = this;
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));
            collector.classify();

            for (const ResourceState& acquired : collector.acquisitions)
            {
                if (acquired.released || acquired.escaped)
                {
                    continue;
                }

                reporter.report(
                    "R174", acquired.where,
                    unreleased_resource_message(acquired.kind, acquired.variable->getName()));
            }

            for (const ResourceState& lost : collector.dropped)
            {
                reporter.report("R174", lost.where, discarded_resource_message(lost.kind));
            }
        }

        // The straight-line half of R174, and the standard's own third example: a stream
        // opened into a variable, and the variable then given a new value -- another
        // open, or NULL -- further down the same block, with nothing between that releases
        // the first or hands it anywhere. Whatever the rest of the function does, that
        // first resource can no longer be reached. Nothing between may be a label or a
        // jump, nothing may write the variable another way, and the new value must not
        // itself read the variable ('p = realloc ( p, n )' is a release).
        //
        // Reported at the assignment that loses the resource. Where nothing anywhere in
        // the function releases or hands on the variable, the whole-function check above
        // already reports the acquisition, and this stays silent rather than say the same
        // thing twice.
        void RuleVisitor::check_resource_reassignment(const clang::CompoundStmt* block)
        {
            std::vector<std::pair<const clang::VarDecl*, ResourceKind>> held;
            const clang::VarDecl*                                       acquired    = nullptr;
            const clang::VarDecl*                                       variable    = nullptr;
            const clang::Expr*                                          expression  = nullptr;
            const clang::BinaryOperator*                                op          = nullptr;
            const clang::DeclRefExpr*                                   target      = nullptr;
            const clang::DeclStmt*                                      declaration = nullptr;
            ResourceKind        kind    = ResourceKind::None;
            ResourceKind        holding = ResourceKind::None;
            std::size_t         index   = 0U;
            bool                ends    = false;
            PointerRefCollector collector;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement) || contains_label(statement))
                {
                    held.clear();
                }

                expression = llvm::dyn_cast<clang::Expr>(statement);
                op = (expression != nullptr)
                         ? llvm::dyn_cast<clang::BinaryOperator>(expression->IgnoreParenCasts())
                         : nullptr;
                target = ((op != nullptr) && (op->getOpcode() == clang::BO_Assign))
                             ? llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParens())
                             : nullptr;

                for (index = held.size(); index > 0U; --index)
                {
                    variable = held[index - 1U].first;
                    holding  = held[index - 1U].second;
                    ends     = false;

                    collector.target = variable;
                    collector.uses.clear();
                    collector.captured_by_reference = false;

                    if ((target != nullptr) && (target->getDecl() == variable))
                    {
                        collector.TraverseStmt(const_cast<clang::Expr*>(op->getRHS()));

                        if (collector.uses.empty() && resource_claim_ends(variable, holding))
                        {
                            reporter.report(
                                "R174", target->getBeginLoc(),
                                lost_resource_message(holding, variable->getName()));
                        }

                        held.erase(held.begin() + static_cast<std::ptrdiff_t>(index - 1U));
                        continue;
                    }

                    collector.TraverseStmt(const_cast<clang::Stmt*>(statement));

                    for (const clang::DeclRefExpr* use : collector.uses)
                    {
                        if (classify_resource_use(use, holding) != ResourceUse::Safe)
                        {
                            ends = true;
                        }
                    }

                    if (ends)
                    {
                        held.erase(held.begin() + static_cast<std::ptrdiff_t>(index - 1U));
                    }
                }

                acquired    = nullptr;
                kind        = ResourceKind::None;
                declaration = llvm::dyn_cast<clang::DeclStmt>(statement);

                if ((declaration != nullptr) && declaration->isSingleDecl())
                {
                    acquired = llvm::dyn_cast<clang::VarDecl>(declaration->getSingleDecl());
                    kind     = (acquired != nullptr) ? acquired_resource_of(acquired)
                                                     : ResourceKind::None;
                }
                else if (op != nullptr)
                {
                    kind = acquired_by_assignment(op, acquired);
                }

                if (kind != ResourceKind::None)
                {
                    held.emplace_back(acquired, kind);
                }

                if (is_jump(statement))
                {
                    held.clear();
                }
            }
        }

        // Whether anything in a resource variable's function releases it or hands it on.
        // Where nothing does, the whole-function check reports its acquisition already.
        bool RuleVisitor::resource_claim_ends(const clang::VarDecl* variable, ResourceKind kind)
        {
            const std::unordered_map<const clang::VarDecl*, bool>::const_iterator found =
                resource_claims_end.find(variable);
            if (found != resource_claims_end.end())
            {
                return found->second;
            }

            bool        ends     = false;
            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt*  body = (function != nullptr) ? function->getBody() : nullptr;
            PointerRefCollector collector;
            ResourceUse         use = ResourceUse::Safe;

            if (body != nullptr)
            {
                collector.target = variable;
                collector.TraverseStmt(const_cast<clang::Stmt*>(body));

                for (const clang::DeclRefExpr* reference : collector.uses)
                {
                    use = classify_resource_use(reference, kind);
                    ends =
                        ends || (use == ResourceUse::Release) || (use == ResourceUse::Escape);
                }
            }

            resource_claims_end[variable] = ends;

            return ends;
        }

        std::string RuleVisitor::unreleased_resource_message(ResourceKind    kind,
                                                             llvm::StringRef name)
        {
            const std::string release = (kind == ResourceKind::Stream) ? "fclose" : "free";

            return "'" + name.str() +
                   "' is given a resource here that nothing in this function releases, and "
                   "nothing in this function hands it anywhere else either — so it is lost "
                   "when the function returns. Release it with " +
                   release + " once it is no longer needed.";
        }

        std::string RuleVisitor::discarded_resource_message(ResourceKind kind)
        {
            const std::string what = (kind == ResourceKind::Stream) ? "stream" : "block";

            return "The " + what +
                   " this call obtains is not kept anywhere — its value is dropped, or only "
                   "compared — so nothing can ever release it. Hold the result in a variable "
                   "and release it once it is no longer needed.";
        }

        std::string RuleVisitor::lost_resource_message(ResourceKind kind, llvm::StringRef name)
        {
            const std::string release = (kind == ResourceKind::Stream) ? "fclose" : "free";

            return "'" + name.str() +
                   "' is given a new value here while it still holds a resource taken earlier "
                   "in this block, which nothing since has released or handed anywhere else "
                   "— so that resource can no longer be released. Release it with " +
                   release + " first.";
        }

        // R177 · MISRA C:2025 Rule 22.4 — nothing may be written to a stream opened for
        // reading only. The Standard does not say what happens if the attempt is made.
        //
        // Undecidable in general: the stream a pointer designates can be chosen at run
        // time, or opened in another translation unit. What is decidable is the case where
        // the variable handed to the writing function can never hold anything BUT a stream
        // opened for reading: a block-scope variable every value of which, anywhere in its
        // function, is an fopen or freopen with a read-only mode written out, or a null
        // pointer (stream_held_read_only).
        //
        // That reading takes no notice of order, on purpose. Until 2026-10-16 the rule
        // read the declaration's initialiser alone, and so reported a stream closed and
        // reopened for writing, or freopened to "w", on this Mandatory rule -- although
        // its own comment said nothing was claimed about a reopened variable. Following
        // the opens in the order they are written is what the tool the comparison was
        // made with does, and it fails in a loop, where an open written later runs
        // earlier. Asking whether ANY value could be writable fails in neither, and it
        // also catches the assignment form, 'fp = fopen ( name, "r" )', which the
        // initialiser-only reading missed.
        //
        // A stream handed to a function of the project -- to any callee but a Standard
        // Library function whose effect on the stream is known (stream_call_keeps_mode)
        // -- may come back reopened for writing, and this Mandatory rule allows no
        // deviation to answer a false finding with. So the claim ends at such a call,
        // the user's decision of 2026-10-17: a write the call may run before is not
        // reported (handoff_may_precede). That is the one place order is read, and it
        // is read so as only to lose a finding.
        void RuleVisitor::check_write_to_read_only(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "fprintf") && (name != "vfprintf") && (name != "fputs") &&
                (name != "fputc") && (name != "fwrite") && (name != "putc") &&
                (name != "fwprintf") && (name != "vfwprintf") && (name != "fputwc") &&
                (name != "fputws"))
            {
                return;
            }

            uint32_t index = 0U;

            // Which argument carries the stream differs from function to function, so it
            // is found by type rather than by position.
            for (index = 0U; index < call->getNumArgs(); ++index)
            {
                const clang::Expr* argument = call->getArg(index)->IgnoreParenImpCasts();
                if (!is_file_pointer(argument->getType()))
                {
                    continue;
                }

                const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(argument);
                if (reference == nullptr)
                {
                    continue;
                }

                const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
                if ((variable != nullptr) && stream_held_read_only(variable) &&
                    !handoff_may_precede(variable, call))
                {
                    report_at_use("R177", call->getBeginLoc(), write_read_only_message());
                }
            }
        }

        // Whether a variable can only ever designate a stream opened for reading. It must
        // be declared in a block -- a parameter's value is the caller's, and a file-scope
        // one can be given another stream anywhere in the program -- and every value it is
        // given in its function must be a read-only open or a null pointer, with at least
        // one open among them. Taking its address hands out a way to give it any value at
        // all, so that ends the claim, and so does an freopen of the stream it holds to a
        // mode that writes, which changes the stream without changing the variable.
        bool RuleVisitor::stream_held_read_only(const clang::VarDecl* variable)
        {
            const std::unordered_map<const clang::VarDecl*, bool>::const_iterator found =
                read_only_streams.find(variable);
            if (found != read_only_streams.end())
            {
                return found->second;
            }

            bool                                 held     = false;
            uint32_t                             openings = 0U;
            std::vector<const clang::CallExpr*>& handoffs = stream_handoffs[variable];

            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt* body = (function != nullptr) ? function->getBody() : nullptr;

            if (variable->isLocalVarDecl() && (body != nullptr) &&
                (!variable->hasInit() || read_only_opening(variable->getInit(), openings)))
            {
                PointerRefCollector collector;

                collector.target = variable;
                collector.TraverseStmt(const_cast<clang::Stmt*>(body));

                held = true;
                for (const clang::DeclRefExpr* use : collector.uses)
                {
                    if (!stream_use_keeps_mode(use, openings, handoffs))
                    {
                        held = false;
                    }
                }

                held = held && (openings != 0U);
            }

            read_only_streams[variable] = held;

            return held;
        }

        // Whether a Standard Library function handed a stream leaves its mode as it was
        // and is known to: one that only reads or writes through it
        // (is_observing_library_function), or fclose, after which the variable
        // designates no stream until it is given another value -- which the claim judges
        // as it judges every value, and a write before that is Rule 22.6's. freopen is
        // judged by the mode it reopens to, by the caller. Anything else -- a function
        // of the project, a library function outside that list, POSIX's or the
        // platform's -- may reopen the stream for writing.
        bool RuleVisitor::stream_call_keeps_mode(const clang::FunctionDecl* callee) const
        {
            if ((callee->getIdentifier() == nullptr) || !is_standard_library_function(callee))
            {
                return false;
            }

            return is_observing_library_function(callee->getName()) ||
                   (callee->getName() == "fclose");
        }

        // Whether a call the stream variable was handed to, which ends the read-only
        // claim (stream_call_keeps_mode), may run before a write -- so that the write
        // may reach a stream the call reopened. It may when it is not written wholly
        // after the write (inside the write's own arguments, or in the same macro
        // expansion, among the rest), when a loop holds both, or when the function
        // holds a label, from which a goto can run code written earlier -- unless the
        // variable is given a value on every way from the call to the write
        // (given_value_between), after which it designates a stream the call never saw.
        // Each answer of yes loses a finding and none invents one; one in another branch
        // written before is taken to precede, which only under-reports.
        bool RuleVisitor::handoff_may_precede(const clang::VarDecl*  variable,
                                              const clang::CallExpr* write) const
        {
            const auto found = stream_handoffs.find(variable);
            if ((found == stream_handoffs.end()) || found->second.empty())
            {
                return false;
            }

            const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(
                variable->getParentFunctionOrMethod());
            const clang::Stmt* body = (function != nullptr) ? function->getBody() : nullptr;
            if ((body == nullptr) || contains_label(body))
            {
                return true;
            }

            const clang::SourceManager& manager = context.getSourceManager();
            const clang::SourceLocation write_end =
                manager.getExpansionRange(write->getEndLoc()).getEnd();
            clang::SourceLocation handoff_begin;

            for (const clang::CallExpr* handoff : found->second)
            {
                handoff_begin = manager.getExpansionLoc(handoff->getBeginLoc());

                if ((!manager.isBeforeInTranslationUnit(write_end, handoff_begin) ||
                     in_shared_loop(handoff, write)) &&
                    !given_value_between(variable, handoff, write))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether the variable is given a value on every way from @p handoff to @p
        // write, so that the write reaches a stream the call never saw: `helper( in ); (
        // void) fclose( in ); in = fopen( "b.txt", "r" ); fputs( "x", in );`. That is a
        // statement of a block that is the assignment itself, or the variable's own
        // declaration with its value, written before the statement of the same block
        // that holds the write; with neither the call nor a case label anywhere from the
        // statement after it to the one holding the write. The function holds no label,
        // which handoff_may_precede has settled, so the only way into the middle of a
        // block is a case label, and a loop or a jump back runs the block from its
        // start. The blocks around the write are asked from the innermost out; the value
        // given is judged by the claim, as every value is. Until 2026-10-18 such a write
        // was not reported, though it was before the handoff was read.
        bool RuleVisitor::given_value_between(const clang::VarDecl* variable,
                                              const clang::Stmt*    handoff,
                                              const clang::Stmt*    write) const
        {
            clang::DynTypedNodeList parents = context.getParents(*write);
            clang::DynTypedNode     node;
            const clang::Stmt*      child     = write;
            const clang::Stmt*      statement = nullptr;
            bool                    reached   = false;
            bool                    open      = true;

            while (!parents.empty())
            {
                node = parents[0];
                if ((node.get<clang::FunctionDecl>() != nullptr) ||
                    (node.get<clang::LambdaExpr>() != nullptr) ||
                    (node.get<clang::BlockExpr>() != nullptr))
                {
                    return false;
                }

                statement = node.get<clang::Stmt>();
                if (const auto* block = llvm::dyn_cast_or_null<clang::CompoundStmt>(statement))
                {
                    // From the statement holding the write back to the first of the
                    // block: the first that gives the value settles it, while nothing
                    // from there to the write can be reached past it.
                    reached = false;
                    open    = true;
                    for (const clang::Stmt* each : llvm::reverse(block->body()))
                    {
                        if (each == child)
                        {
                            reached = true;
                        }

                        if (!reached || !open)
                        {
                            continue;
                        }

                        if ((each != child) && gives_value(each, variable))
                        {
                            return true;
                        }

                        open = !contains(each, handoff) && !contains_switch_case(each);
                    }

                    if (!open)
                    {
                        return false;
                    }
                }

                if (statement != nullptr)
                {
                    child = statement;
                }
                parents = context.getParents(node);
            }

            return false;
        }

        // Whether a statement of a block is the variable being given a value, and nothing
        // else: the assignment as a statement of its own, cast to void or not, or the
        // variable's declaration with its value.
        bool RuleVisitor::gives_value(const clang::Stmt*    statement,
                                      const clang::VarDecl* variable)
        {
            if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement))
            {
                for (const clang::Decl* each : declaration->decls())
                {
                    if ((each == variable) && variable->hasInit())
                    {
                        return true;
                    }
                }

                return false;
            }

            const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
            const auto* assignment =
                (expression != nullptr)
                    ? llvm::dyn_cast<clang::BinaryOperator>(expression->IgnoreParenCasts())
                    : nullptr;
            if ((assignment == nullptr) || (assignment->getOpcode() != clang::BO_Assign))
            {
                return false;
            }

            const auto* target =
                llvm::dyn_cast<clang::DeclRefExpr>(assignment->getLHS()->IgnoreParenImpCasts());

            return (target != nullptr) && (target->getDecl() == variable);
        }

        // Whether a loop that encloses @p write also holds @p other, which may then run
        // before the write on any pass but the first.
        bool RuleVisitor::in_shared_loop(const clang::Stmt* other,
                                         const clang::Stmt* write) const
        {
            clang::DynTypedNodeList parents = context.getParents(*write);
            clang::DynTypedNode     node;
            const clang::Stmt*      enclosing = nullptr;

            while (!parents.empty())
            {
                node      = parents[0];
                enclosing = node.get<clang::Stmt>();

                if (((enclosing != nullptr) && (llvm::isa<clang::ForStmt>(enclosing) ||
                                                llvm::isa<clang::WhileStmt>(enclosing) ||
                                                llvm::isa<clang::DoStmt>(enclosing))) &&
                    contains(enclosing, other))
                {
                    return true;
                }

                if (node.get<clang::FunctionDecl>() != nullptr)
                {
                    return false;
                }

                parents = context.getParents(node);
            }

            return false;
        }

        // Whether a value given to a stream variable keeps it read-only: a null pointer,
        // or an fopen or freopen whose mode is written out and opens for reading alone.
        // Each such open is counted, since a variable that is only ever null designates no
        // stream to write to.
        bool RuleVisitor::read_only_opening(const clang::Expr* value, uint32_t& openings)
        {
            const clang::Expr* inner = value->IgnoreParenCasts();

            if (const auto* literal = llvm::dyn_cast<clang::IntegerLiteral>(inner))
            {
                return literal->getValue() == 0U;
            }

            const auto* call = llvm::dyn_cast<clang::CallExpr>(inner);
            if (call == nullptr)
            {
                return false;
            }

            const clang::FunctionDecl* opener = call->getDirectCallee();
            if ((opener == nullptr) || (opener->getIdentifier() == nullptr) ||
                ((opener->getName() != "fopen") && (opener->getName() != "freopen")) ||
                (call->getNumArgs() < 2U) || !is_read_only_mode(call->getArg(1U)))
            {
                return false;
            }

            ++openings;

            return true;
        }

        // One use of a stream variable, for stream_held_read_only. An assignment is judged
        // by the value it gives; the stream argument of an freopen by the mode it reopens
        // to. A read leaves the stream as it was where the value goes no further than a
        // call's argument, a comparison or a test, or is thrown away. Anything else -- the
        // address above all, and a copy into another variable, through which an freopen
        // could change the stream this one designates (the review of 2026-10-16) -- ends
        // the claim. A stream handed to a callee whose effect on it is not known
        // (stream_call_keeps_mode) keeps the claim up to that call and is noted in
        // @p handoffs, from where check_write_to_read_only asks which writes it may
        bool
        RuleVisitor::stream_use_keeps_mode(const clang::DeclRefExpr* use, uint32_t& openings,
                                           std::vector<const clang::CallExpr*>& handoffs) const
        {
            const clang::Stmt* current = use;
            const clang::Stmt* parent  = parent_statement_of(current);

            while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (parent == nullptr)
            {
                return false;
            }

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
            {
                return (op->getOpcode() == clang::BO_Assign) && (op->getLHS() == current) &&
                       read_only_opening(op->getRHS(), openings);
            }

            if (llvm::isa<clang::UnaryExprOrTypeTraitExpr>(parent))
            {
                return true;
            }

            const auto* read = llvm::dyn_cast<clang::ImplicitCastExpr>(parent);
            if ((read == nullptr) || (read->getCastKind() != clang::CK_LValueToRValue))
            {
                return false;
            }

            // The value is read. Handed to freopen as the stream, it is the stream
            // reopened -- in a mode that writes, the variable then holds a writable one.
            current = read;
            parent  = parent_statement_of(current);

            while ((parent != nullptr) &&
                   (llvm::isa<clang::ParenExpr>(parent) || llvm::isa<clang::CastExpr>(parent)))
            {
                current = parent;
                parent  = parent_statement_of(current);
            }

            if (parent == nullptr)
            {
                return false;
            }

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();

                if ((call->getCallee() == current) || (callee == nullptr))
                {
                    return false;
                }

                if ((callee->getIdentifier() != nullptr) && (callee->getName() == "freopen") &&
                    (call->getNumArgs() >= 3U) && (call->getArg(2U)->IgnoreParenCasts() == use))
                {
                    return is_read_only_mode(call->getArg(1U));
                }

                // A call sizeof does not evaluate never runs, so it reopens nothing.
                if (!stream_call_keeps_mode(callee) && !in_unevaluated_operand(call))
                {
                    handoffs.push_back(call);
                }

                return true;
            }

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
            {
                return op->isComparisonOp() || op->isLogicalOp() ||
                       ((op->getOpcode() == clang::BO_Comma) && (op->getLHS() == current));
            }

            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(parent))
            {
                return unary->getOpcode() == clang::UO_LNot;
            }

            if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(parent))
            {
                return choice->getCond() == current;
            }

            // A return hands the stream back as it is; a statement of its own throws the
            // value away.
            return llvm::isa<clang::IfStmt>(parent) || llvm::isa<clang::WhileStmt>(parent) ||
                   llvm::isa<clang::DoStmt>(parent) || llvm::isa<clang::ForStmt>(parent) ||
                   llvm::isa<clang::ReturnStmt>(parent) ||
                   llvm::isa<clang::CompoundStmt>(parent);
        }

        // Whether an expression is the EOF macro. The macro expands to an ordinary
        // integer constant, so the tree cannot tell it from any other -1; the spelling
        // location is what still knows, and asking it is the only way to hold the rule
        // to the macro the standard names rather than to a value that happens to match.
        bool RuleVisitor::is_eof_macro(const clang::Expr* expr) const
        {
            const clang::SourceLocation location = expr->getBeginLoc();
            if (!location.isMacroID())
            {
                return false;
            }

            return clang::Lexer::getImmediateMacroName(location, context.getSourceManager(),
                                                       context.getLangOpts()) == "EOF";
        }

        // R180 · MISRA C:2025 Rule 22.7 — the end-of-file value may only be compared
        // against the value a library function returned for it, unconverted. Those
        // functions return int, and EOF is distinguishable from every valid character
        // only in an int; convert the value to anything narrower and a real character
        // can compare equal to it, so the test stops meaning what it says.
        //
        // Undecidable because whether a given int still holds an unmodified return value
        // depends on paths this pass cannot follow. What the *type* settles is complete
        // on its own: an operand whose written type is not int cannot be holding one of
        // those returns unconverted, whatever path it came by. That is the classic
        // defect — 'char ch = getchar(); if (ch == EOF)' — and it is reported without
        // any claim about where the value came from.
        void RuleVisitor::check_eof_comparison(clang::BinaryOperator* op)
        {
            const clang::BinaryOperatorKind kind = op->getOpcode();
            if ((kind != clang::BO_EQ) && (kind != clang::BO_NE))
            {
                return;
            }

            const clang::Expr* left  = op->getLHS();
            const clang::Expr* right = op->getRHS();
            const clang::Expr* other = nullptr;

            if (is_eof_macro(left))
            {
                other = right;
            }
            else if (is_eof_macro(right))
            {
                other = left;
            }
            else
            {
                return;
            }

            // As written, before the promotion the comparison itself applies: that
            // promotion is the language's, not the programmer's, and the rule is about
            // the conversion the value already underwent.
            //
            // An explicit conversion BACK to int is looked through as well, and judged by
            // what it converts. 'EOF != ( int32_t) ch' is the standard's own
            // non-compliant example: the char already lost the distinction, and casting
            // it back to int cannot restore it -- but the cast's type is int, so a test
            // of the written type alone passed it. A cast spelled inside a standard
            // header's own macro is left as it stands: the library may build its result
            // that way, and what it returns is the value the rule permits.
            const clang::Expr* operand = other->IgnoreParenImpCasts();

            while (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(operand))
            {
                if ((cast->getType().getCanonicalType().getUnqualifiedType() !=
                     context.IntTy) ||
                    context.getSourceManager().isInSystemMacro(cast->getBeginLoc()))
                {
                    break;
                }

                operand = cast->getSubExpr()->IgnoreParenImpCasts();
            }

            const clang::QualType type = operand->getType();
            if (type.isNull() || !type->isIntegerType())
            {
                return;
            }

            const clang::QualType canonical = type.getCanonicalType().getUnqualifiedType();
            if ((canonical == context.IntTy) || canonical->isEnumeralType())
            {
                return; // an int is what those functions return; nothing was converted
            }

            report_at_use("R180", op->getOperatorLoc(), eof_comparison_message());
        }

        // R179 · MISRA C:2025 Rule 22.6 — a stream pointer's value must not be used once
        // the stream is closed. The Standard makes the value indeterminate at that point,
        // so even copying it is undefined, never mind writing through it.
        //
        // Undecidable in general — whether a close has happened when control reaches a
        // use depends on the paths. What one block settles is the straight-line case,
        // which is the standard's own example: a close, and then the same variable used
        // again further down the same block. Assigning to the variable reopens the
        // question and clears the mark, so a close followed by a fresh fopen raises
        // nothing, and so does taking its address, which hands out a way to assign it.
        // Nothing is claimed across branches or loops; that is the half this core leaves
        // alone.
        //
        // A close is any call to fclose on the variable that the statement makes on every
        // path: standing alone, and equally in an if's or a loop's condition, an
        // initialiser or the right of an assignment -- 'if ( fclose ( fp) != 0 )' is how
        // a project that checks every return writes it, and the stream is disassociated
        // whatever fclose returns. A use in the branches of that same if is after the
        // close as well. The scan forgets what it holds at a label, a case or a default,
        // and after a jump: those are where a block read in order stops being the order
        // control takes, and each was a false positive on this Mandatory rule.
        void RuleVisitor::check_use_after_close(const clang::CompoundStmt* block)
        {
            std::unordered_set<const clang::VarDecl*> closed;
            std::unordered_set<const clang::VarDecl*> closing;
            std::vector<const clang::VarDecl*>        closes;
            VarUseFinder                              finder;

            finder.address_is_assignment = true;
            finder.skip_unevaluated      = true;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (is_jump_target(statement))
                {
                    closed.clear();
                }

                // A use of an already-closed stream, before this statement is examined
                // for closes of its own — 'fclose ( fp ); fclose ( fp );' is a use.
                if (!closed.empty())
                {
                    finder.targets = &closed;
                    finder.assigned.clear();
                    finder.uses.clear();
                    finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

                    // An assignment gives the variable a new value, so whatever it holds
                    // now is not the closed stream — and that is settled *before* the uses
                    // are reported, not after.
                    //
                    // The walk descends into a nested block, so one statement of this
                    // block can be a whole 'if' or 'while' holding both a reopen and the
                    // uses that follow it. Judged after the fact, every one of those uses
                    // was reported against a close that a reassignment in between had
                    // already made irrelevant: musl closes /etc/group, then reopens the
                    // stream from the name-service cache inside the next if, and all ten
                    // findings of this *Mandatory* rule were of that shape. Which uses in
                    // such a statement precede the assignment is a question about paths,
                    // and this rule's stated core claims nothing across a branch.
                    for (const clang::VarDecl* written : finder.assigned)
                    {
                        closed.erase(written);
                    }

                    for (const clang::Expr* use : finder.uses)
                    {
                        const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(use);
                        const auto* variable =
                            (named != nullptr)
                                ? llvm::dyn_cast<clang::VarDecl>(named->getDecl())
                                : nullptr;

                        if ((variable != nullptr) && (closed.count(variable) == 0U))
                        {
                            continue; // reopened in this same statement
                        }

                        reporter.report("R179", use->getBeginLoc(), use_after_close_message());
                    }
                }

                closes.clear();
                closed_streams_of(statement, closes);

                if (!closes.empty())
                {
                    // A statement that also gives the variable a value -- a reopen in a
                    // branch -- leaves which comes last to the paths, and is passed over.
                    closing.clear();
                    closing.insert(closes.begin(), closes.end());

                    finder.targets = &closing;
                    finder.assigned.clear();
                    finder.uses.clear();
                    finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

                    for (const clang::VarDecl* written : finder.assigned)
                    {
                        closing.erase(written);
                    }

                    report_uses_after_closing_head(statement, closing);
                    closed.insert(closing.begin(), closing.end());
                }

                if (is_jump(statement))
                {
                    closed.clear();
                }
            }
        }

        // The uses inside one statement that come after the close its own head made: the
        // branches of an if, the body of a while or a switch, all of which run after the
        // condition that closed the stream. A do's condition runs after its body, and a
        // for's head is left alone, so neither is asked.
        void RuleVisitor::report_uses_after_closing_head(
            const clang::Stmt*                               statement,
            const std::unordered_set<const clang::VarDecl*>& closing)
        {
            std::vector<const clang::Stmt*> after;
            VarUseFinder                    finder;

            if (closing.empty())
            {
                return;
            }

            const clang::Stmt* inner = statement->IgnoreContainers();

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(inner))
            {
                after.push_back(branch->getThen());
                after.push_back(branch->getElse());
            }
            else if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(inner))
            {
                after.push_back(loop->getBody());
            }
            else if (const auto* choice = llvm::dyn_cast<clang::SwitchStmt>(inner))
            {
                after.push_back(choice->getBody());
            }

            finder.targets               = &closing;
            finder.address_is_assignment = true;
            finder.skip_unevaluated      = true;

            for (const clang::Stmt* part : after)
            {
                if (part == nullptr)
                {
                    continue;
                }

                finder.TraverseStmt(const_cast<clang::Stmt*>(part));
            }

            for (const clang::Expr* use : finder.uses)
            {
                reporter.report("R179", use->getBeginLoc(), use_after_close_message());
            }
        }

        // Whether control can arrive at a statement from somewhere other than the
        // statement before it: a label, a case and a default are all jump targets.
        bool RuleVisitor::is_jump_target(const clang::Stmt* statement)
        {
            return llvm::isa<clang::LabelStmt>(statement) ||
                   llvm::isa<clang::SwitchCase>(statement);
        }

        // Whether a statement hands control away unconditionally: a return, a goto, a
        // break or a continue, or a call to a function that does not return. What follows
        // it in the block is reached, if at all, only through a label.
        bool RuleVisitor::is_jump(const clang::Stmt* statement)
        {
            if (llvm::isa<clang::ReturnStmt>(statement) ||
                llvm::isa<clang::GotoStmt>(statement) ||
                llvm::isa<clang::IndirectGotoStmt>(statement) ||
                llvm::isa<clang::BreakStmt>(statement) ||
                llvm::isa<clang::ContinueStmt>(statement))
            {
                return true;
            }

            const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
            const auto* call =
                (expression != nullptr)
                    ? llvm::dyn_cast<clang::CallExpr>(expression->IgnoreParenCasts())
                    : nullptr;
            const clang::FunctionDecl* callee =
                (call != nullptr) ? call->getDirectCallee() : nullptr;

            return (callee != nullptr) && callee->isNoReturn();
        }

        /*
         *   Whether a statement holds a label anywhere inside it -- a place a goto can
         *   enter it from, past whatever precedes the label.
         */
        class LabelFinder : public clang::RecursiveASTVisitor<LabelFinder>
        {
        public:
            bool found = false;

        public:
            bool VisitLabelStmt(clang::LabelStmt*)
            {
                found = true;

                return false;
            }
        };

        bool RuleVisitor::contains_label(const clang::Stmt* statement)
        {
            LabelFinder finder;

            finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

            return finder.found;
        }

        class CaseFinder : public clang::RecursiveASTVisitor<CaseFinder>
        {
        public:
            bool found = false;

        public:
            bool VisitSwitchCase(clang::SwitchCase*)
            {
                found = true;

                return false;
            }
        };

        // Whether a statement holds a case or a default label, by which a switch may enter
        // it in the middle.
        bool RuleVisitor::contains_switch_case(const clang::Stmt* statement)
        {
            CaseFinder finder;

            finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

            return finder.found;
        }

        // The variables a statement certainly closes. A statement that is exactly a call
        // to fclose is one -- '( void) fclose ( fp );' above all, behind an explicit
        // cast, which is why the rule found nothing on its first run when it reached the
        // call with IgnoreImplicit -- and so is one that makes the call in a part it
        // always evaluates: the condition of an if, a while or a switch, the head of a
        // for, an initialiser, an operand. A close in the right operand of && or ||, or
        // in an arm of ?:, may not happen, and is not one.
        void RuleVisitor::closed_streams_of(const clang::Stmt*                  statement,
                                            std::vector<const clang::VarDecl*>& closed)
        {
            const clang::Stmt*    inner    = statement->IgnoreContainers();
            const clang::VarDecl* variable = nullptr;

            if (const auto* expression = llvm::dyn_cast<clang::Expr>(inner))
            {
                collect_unconditional_closes(expression, closed);

                return;
            }

            if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(inner))
            {
                for (const clang::Decl* declared : declaration->decls())
                {
                    variable = llvm::dyn_cast<clang::VarDecl>(declared);
                    if ((variable != nullptr) && (variable->getInit() != nullptr))
                    {
                        collect_unconditional_closes(variable->getInit(), closed);
                    }
                }
                return;
            }

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(inner))
            {
                collect_unconditional_closes(branch->getCond(), closed);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(inner))
            {
                collect_unconditional_closes(loop->getCond(), closed);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::DoStmt>(inner))
            {
                collect_unconditional_closes(loop->getCond(), closed);

                return;
            }

            if (const auto* choice = llvm::dyn_cast<clang::SwitchStmt>(inner))
            {
                collect_unconditional_closes(choice->getCond(), closed);

                return;
            }

            if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(inner))
            {
                if (loop->getInit() != nullptr)
                {
                    closed_streams_of(loop->getInit(), closed);
                }
                collect_unconditional_closes(loop->getCond(), closed);
            }
        }

        // The closes within one expression that are made whenever the expression is
        // evaluated. The walk descends through every operand except those evaluated only
        // conditionally -- the right of && and ||, the arms of ?: -- and those not
        // evaluated at all, the operand of sizeof or _Alignof.
        void
        RuleVisitor::collect_unconditional_closes(const clang::Expr*                  expr,
                                                  std::vector<const clang::VarDecl*>& closed)
        {
            const clang::FunctionDecl* callee    = nullptr;
            const clang::DeclRefExpr*  reference = nullptr;
            const clang::VarDecl*      variable  = nullptr;

            if (expr == nullptr)
            {
                return;
            }

            if (llvm::isa<clang::UnaryExprOrTypeTraitExpr>(expr) ||
                llvm::isa<clang::GenericSelectionExpr>(expr) ||
                llvm::isa<clang::StmtExpr>(expr))
            {
                return;
            }

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(expr))
            {
                if (op->isLogicalOp())
                {
                    collect_unconditional_closes(op->getLHS(), closed);

                    return;
                }
            }

            if (const auto* choice = llvm::dyn_cast<clang::AbstractConditionalOperator>(expr))
            {
                collect_unconditional_closes(choice->getCond(), closed);

                return;
            }

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expr))
            {
                callee    = call->getDirectCallee();
                reference = (call->getNumArgs() != 0U)
                                ? llvm::dyn_cast<clang::DeclRefExpr>(
                                      call->getArg(0U)->IgnoreParenImpCasts())
                                : nullptr;
                variable  = (reference != nullptr)
                                ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                                : nullptr;

                if ((callee != nullptr) && (callee->getIdentifier() != nullptr) &&
                    (callee->getName() == "fclose") && (variable != nullptr))
                {
                    closed.push_back(variable);
                }
            }

            for (const clang::Stmt* child : expr->children())
            {
                collect_unconditional_closes(llvm::dyn_cast_or_null<clang::Expr>(child),
                                             closed);
            }
        }

        /*
         *   Every variable a statement closes or reopens anywhere inside it, on any path:
         *   fclose on it, or freopen with it as the stream.
         */
        class AnyCloseFinder : public clang::RecursiveASTVisitor<AnyCloseFinder>
        {
        public:
            std::vector<const clang::VarDecl*>* out = nullptr;

        public:
            bool VisitCallExpr(clang::CallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
                {
                    return true;
                }

                const llvm::StringRef name     = callee->getName();
                const uint32_t        position = (name == "freopen") ? 2U : 0U;

                if (((name != "fclose") && (name != "freopen")) ||
                    (call->getNumArgs() <= position))
                {
                    return true;
                }

                const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(
                    call->getArg(position)->IgnoreParenCasts());
                const auto* variable =
                    (reference != nullptr)
                        ? llvm::dyn_cast<clang::VarDecl>(reference->getDecl())
                        : nullptr;
                if (variable != nullptr)
                {
                    out->push_back(variable);
                }

                return true;
            }
        };

        void RuleVisitor::collect_any_closes(const clang::Stmt*                  statement,
                                             std::vector<const clang::VarDecl*>& closed)
        {
            AnyCloseFinder finder;

            finder.out = &closed;
            finder.TraverseStmt(const_cast<clang::Stmt*>(statement));
        }

        // The functions each kind of threading object may be reached through, per the
        // amplification of Rule 22.12. A mutex appears in the condition-variable waits
        // too, because that is how a wait releases and reacquires it.
        bool RuleVisitor::is_permitted_thread_access(const llvm::StringRef& type_name,
                                                     const llvm::StringRef& function)
        {
            if (type_name == "thrd_t")
            {
                return (function == "thrd_create") || (function == "thrd_detach") ||
                       (function == "thrd_join") || (function == "thrd_equal");
            }

            if (type_name == "mtx_t")
            {
                return (function == "mtx_destroy") || (function == "mtx_init") ||
                       (function == "mtx_lock") || (function == "mtx_trylock") ||
                       (function == "mtx_timedlock") || (function == "mtx_unlock") ||
                       (function == "cnd_wait") || (function == "cnd_timedwait");
            }

            if (type_name == "cnd_t")
            {
                return (function == "cnd_broadcast") || (function == "cnd_destroy") ||
                       (function == "cnd_init") || (function == "cnd_signal") ||
                       (function == "cnd_wait") || (function == "cnd_timedwait");
            }

            return (function == "tss_create") || (function == "tss_delete") ||
                   (function == "tss_get") || (function == "tss_set");
        }

        // The threading typedef a type is spelled with, empty if it is not one of them.
        llvm::StringRef RuleVisitor::thread_object_type_name(clang::QualType type)
        {
            const clang::Type* current = type.getTypePtrOrNull();

            while (current != nullptr)
            {
                const auto* alias = llvm::dyn_cast<clang::TypedefType>(current);
                if (alias == nullptr)
                {
                    break;
                }

                const llvm::StringRef name = alias->getDecl()->getName();
                if ((name == "thrd_t") || (name == "mtx_t") || (name == "cnd_t") ||
                    (name == "tss_t"))
                {
                    return name;
                }

                current = alias->getDecl()->getUnderlyingType().getTypePtrOrNull();
            }

            return llvm::StringRef();
        }

        // R185 · MISRA C:2025 Rule 22.12 — a thread object, a synchronisation object or a
        // thread-specific storage key may only be reached through the library functions
        // that own it. What such an object *is* belongs to the implementation: copying
        // one, comparing two, or handing one to anything else treats a handle as data,
        // and the Standard does not say what that means.
        //
        // Undecidable because an object reached through a pointer that arrived from
        // elsewhere cannot be followed. What is decidable is the use written out — a
        // reference to the object itself, in a position the amplification does not
        // permit. The permitted position is narrow and explicit: an argument of one of
        // that type's own functions, passed directly or by address. The operand of sizeof
        // is not evaluated, so naming the object there accesses nothing (found with the
        // review of 2026-10-16).
        void RuleVisitor::check_thread_object_access(clang::DeclRefExpr* reference)
        {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
            if ((variable == nullptr) || in_unevaluated_operand(reference))
            {
                return;
            }

            const llvm::StringRef type_name = thread_object_type_name(variable->getType());
            if (type_name.empty())
            {
                return;
            }

            // Walk out through the transparent nodes to whatever actually uses the
            // object: an implicit conversion, parentheses, and the address-of that most
            // of these functions want are all part of "passing it to the function".
            const clang::Stmt* node   = reference;
            const clang::Stmt* parent = nullptr;
            const clang::Expr* outer  = nullptr;
            uint32_t           depth  = 0U;

            for (depth = 0U; depth < 4U; ++depth)
            {
                parent = single_parent(node);
                if (parent == nullptr)
                {
                    break;
                }

                outer = llvm::dyn_cast<clang::Expr>(parent);
                if (outer == nullptr)
                {
                    break;
                }

                if (llvm::isa<clang::ImplicitCastExpr>(outer) ||
                    llvm::isa<clang::ParenExpr>(outer))
                {
                    node = parent;
                    continue;
                }

                const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(outer);
                if ((unary != nullptr) && (unary->getOpcode() == clang::UO_AddrOf))
                {
                    node = parent;
                    continue;
                }

                break;
            }

            const auto* call = llvm::dyn_cast_or_null<clang::CallExpr>(parent);
            if (call != nullptr)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                if ((callee != nullptr) && (callee->getIdentifier() != nullptr) &&
                    is_permitted_thread_access(type_name, callee->getName()))
                {
                    // The lifecycle rules below need to know which functions ever touched
                    // this object, and this is where both are in hand.
                    note_thread_object_use(variable, callee->getName(),
                                           reference->getBeginLoc());
                    return;
                }
            }

            // Rule 22.16's guard: the object has been reached outside the functions its
            // type owns, so whatever holds it now might unlock it, and nothing about
            // release can be claimed for it any more.
            escaped_thread_objects.insert(variable);

            reporter.report("R185", reference->getBeginLoc(),
                            thread_object_access_message(type_name));
        }

        // Records that a threading object was passed to a named library function, and
        // where it was first seen. The lifecycle rules below ask which functions ever
        // touched an object, which is a property of the whole unit rather than of any
        // one call.
        void RuleVisitor::note_thread_object_use(const clang::VarDecl*  object,
                                                 const llvm::StringRef& function,
                                                 clang::SourceLocation  where)
        {
            thread_object_calls[object].insert(function.str());

            if (thread_object_first.find(object) == thread_object_first.end())
            {
                thread_object_first[object] = where;
            }

            // Rule 22.16 reports at the *lock*, not at the object's first use: the lock
            // is what has to be paired, and it is the line that has to change.
            if (((function == "mtx_lock") || (function == "mtx_trylock") ||
                 (function == "mtx_timedlock")) &&
                (thread_object_locked.find(object) == thread_object_locked.end()))
            {
                thread_object_locked[object] = where;
            }
        }

        // The condition variable and the mutex one wait names together. Rule 22.19 is
        // about that pairing, and a wait is the only place the two meet.
        void RuleVisitor::note_condition_wait(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (call->getNumArgs() < 2U))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "cnd_wait") && (name != "cnd_timedwait"))
            {
                return;
            }

            const clang::VarDecl* condition = thread_object_argument(call->getArg(0U));
            const clang::VarDecl* mutex     = thread_object_argument(call->getArg(1U));
            if ((condition == nullptr) || (mutex == nullptr))
            {
                return;
            }

            const auto seen = condition_mutex.find(condition);
            if (seen == condition_mutex.end())
            {
                condition_mutex[condition] = mutex;
                return;
            }

            if (seen->second != mutex)
            {
                condition_conflicts.emplace_back(condition, call->getBeginLoc());
            }
        }

        // The threading object an argument names, through the address-of these functions
        // take and whatever conversions surround it.
        const clang::VarDecl* RuleVisitor::thread_object_argument(const clang::Expr* argument)
        {
            const clang::Expr* inner = argument->IgnoreParenCasts();
            const auto*        unary = llvm::dyn_cast<clang::UnaryOperator>(inner);

            if ((unary != nullptr) && (unary->getOpcode() == clang::UO_AddrOf))
            {
                inner = unary->getSubExpr()->IgnoreParenCasts();
            }

            const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(inner);
            if (reference == nullptr)
            {
                return nullptr;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
            if ((variable == nullptr) || thread_object_type_name(variable->getType()).empty())
            {
                return nullptr;
            }

            return variable;
        }

        // R187 · MISRA C:2025 Rule 22.14 — a mutex must be initialised by mtx_init and a
        // condition variable by cnd_init before anything accesses it.
        // R193 · MISRA C:2025 Rule 22.20 — a thread-specific storage key must be created
        // by tss_create before anything uses it.
        // R192 · MISRA C:2025 Rule 22.19 — a condition variable may be associated with at
        // most one mutex.
        //
        // All three are Undecidable because the initialisation can live in a translation
        // unit this pass never sees, and because "before" means on every path. What one
        // unit settles is the case where the initialisation is *absent altogether*: an
        // object this unit uses and never initialises anywhere has certainly not been
        // initialised before those uses, unless another unit did it — which is why an
        // object declared extern is left alone. And 22.19 needs no paths at all: two
        // waits naming one condition variable with two different mutexes are in conflict
        // wherever they sit, which is exactly the standard's own example, spread across
        // two thread functions.
        void RuleVisitor::check_thread_object_lifecycle()
        {
            llvm::StringRef type_name;

            for (const auto& entry : thread_object_calls)
            {
                // Only an object this unit *defines* can be judged: one merely declared
                // extern here may well be initialised by the unit that defines it. A
                // file-scope object without an initialiser is a tentative definition and
                // still a definition, which is exactly the shape these objects take —
                // asking getDefinition() for identity instead made the rule silent.
                if (entry.first->getStorageClass() == clang::SC_Extern)
                {
                    continue;
                }

                type_name = thread_object_type_name(entry.first->getType());

                if (((type_name == "mtx_t") && (entry.second.count("mtx_init") == 0U)) ||
                    ((type_name == "cnd_t") && (entry.second.count("cnd_init") == 0U)))
                {
                    reporter.report("R187", thread_object_first[entry.first],
                                    uninitialised_sync_message(type_name));
                }

                if ((type_name == "tss_t") && (entry.second.count("tss_create") == 0U))
                {
                    reporter.report("R193", thread_object_first[entry.first],
                                    uncreated_key_message());
                }

                check_lock_never_released(entry.first, type_name, entry.second);
            }

            for (const auto& conflict : condition_conflicts)
            {
                reporter.report("R192", conflict.second, condition_two_mutexes_message());
            }
        }

        // R189 · MISRA C:2025 Rule 22.16 — every mutex a thread locks must be unlocked
        // explicitly by that same thread. A thread that ends while still holding a lock
        // leaves it held for good: anything waiting on it stops making progress, and
        // destroying the mutex afterwards is undefined.
        //
        // Undecidable, and the obvious core was looked at and rightly refused:
        // "this body never unlocks it" proves nothing, because the rule's own note concedes
        // that pairing a lock with an unlock in the *same function* is good practice rather
        // than an obligation. Reporting that would be a false-positive class.
        //
        // The core that does hold is the one R187 and R193 already use — the case where
        // the release is **absent altogether** — narrowed to the objects for which "this
        // unit" and "the whole program" are the same thing. A mutex with **internal
        // linkage** cannot be named anywhere else, so if this unit locks it and nothing in
        // this unit ever unlocks it, no unlock exists in the program at all, whatever path
        // control took and whichever function did the locking.
        //
        // Two guards keep that true. An object without internal linkage is left alone —
        // another unit may hold the unlock. And an object whose address leaves the
        // threading API is left alone too: a pointer handed elsewhere could be unlocked
        // through, and although Rule 22.12 forbids exactly that, this rule does not lean
        // on another being obeyed.
        void RuleVisitor::check_lock_never_released(const clang::VarDecl*        object,
                                                    const llvm::StringRef&       type_name,
                                                    const std::set<std::string>& calls)
        {
            if (type_name != "mtx_t")
            {
                return; // a mutex, and only a mutex: the rule is about locks
            }

            if (object->getFormalLinkage() != clang::Linkage::Internal)
            {
                return; // another unit may hold the unlock
            }

            if (escaped_thread_objects.count(object) != 0U)
            {
                return; // the address left the threading API; nothing can be claimed
            }

            const bool locked = (calls.count("mtx_lock") != 0U) ||
                                (calls.count("mtx_trylock") != 0U) ||
                                (calls.count("mtx_timedlock") != 0U);

            if (!locked || (calls.count("mtx_unlock") != 0U))
            {
                return;
            }

            reporter.report("R189", thread_object_locked[object],
                            lock_never_released_message());
        }

        std::string RuleVisitor::lock_never_released_message()
        {
            return "This mutex is locked and nothing in the whole translation unit ever "
                   "unlocks it. It has internal linkage, so no other unit can name it "
                   "either — the lock is never released, and every thread that waits on it "
                   "afterwards stops making progress.";
        }

        std::string RuleVisitor::uninitialised_sync_message(const llvm::StringRef& type_name)
        {
            const std::string initialiser = (type_name == "mtx_t") ? "mtx_init" : "cnd_init";

            return "This unit uses a '" + type_name.str() +
                   "' object that nothing in it initialises. Such an object has to be "
                   "created explicitly by " +
                   initialiser +
                   " before anything else touches it; accessing an uninitialised one is "
                   "undefined.";
        }

        std::string RuleVisitor::uncreated_key_message()
        {
            return "This unit uses a thread-specific storage key that nothing in it "
                   "creates. A key has to be created by tss_create before it can be set, "
                   "read or deleted; using an uncreated one is undefined.";
        }

        std::string RuleVisitor::condition_two_mutexes_message()
        {
            return "This waits on a condition variable with a different mutex from the one "
                   "another wait used. When two threads pair one condition variable with "
                   "two mutexes, which mutex is released on signalling is undefined.";
        }

        // R184 · MISRA C:2025 Rule 22.11 — a thread already joined or detached must not
        // be joined or detached again. Either call disposes of the thread, and doing it
        // twice is undefined.
        // R191 · MISRA C:2025 Rule 22.18 — a non-recursive mutex must not be locked by a
        // thread that already holds it.
        //
        // Both are Undecidable in general and both have the same decidable core, which is
        // the shape their own examples take: two disposing calls, or two locks, on one
        // object in one block with nothing between them that undoes the first. A block is
        // scanned in order; a thread is disposed of once and any later disposal of it is
        // reported, and a mutex lock is remembered until an unlock of that mutex clears
        // it. Nothing is claimed across branches or loops, and the scan forgets what it
        // holds at a label, a case or a default and after a jump, as the block scans of
        // the streams do: a cleanup reached by goto, or another case of a switch, is not
        // what follows the statement above it (the review of 2026-10-16).
        //
        // 22.18 asks about *non-recursive* mutexes only, so a mutex this unit initialises
        // with mtx_recursive is exempt — which is exactly what makes the standard's own
        // 'mtx_lock ( &Rb ); mtx_lock ( &Rb );' compliant. A mutex whose type this unit
        // cannot read is left alone rather than assumed.
        void RuleVisitor::check_thread_reuse_and_relock(const clang::CompoundStmt* block)
        {
            std::unordered_set<const clang::VarDecl*> disposed;
            std::unordered_set<const clang::VarDecl*> held;
            const clang::CallExpr*                    call   = nullptr;
            const clang::FunctionDecl*                callee = nullptr;
            const clang::VarDecl*                     object = nullptr;
            bool                                      jumped = false;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (jumped || is_jump_target(statement))
                {
                    disposed.clear();
                    held.clear();
                }

                jumped = is_jump(statement);

                // The call is usually behind a '(void)' cast, so IgnoreParenCasts is what
                // reaches it — the same trap the use-after-close rule hit.
                const auto* expression = llvm::dyn_cast<clang::Expr>(statement);

                call = (expression != nullptr)
                           ? llvm::dyn_cast<clang::CallExpr>(expression->IgnoreParenCasts())
                           : nullptr;
                if (call == nullptr)
                {
                    continue;
                }

                callee = call->getDirectCallee();
                if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                    (call->getNumArgs() == 0U))
                {
                    continue;
                }

                object = thread_object_argument(call->getArg(0U));
                if (object == nullptr)
                {
                    continue;
                }

                const llvm::StringRef name = callee->getName();

                if ((name == "thrd_join") || (name == "thrd_detach"))
                {
                    if (!disposed.insert(object).second)
                    {
                        reporter.report("R184", call->getBeginLoc(), thread_rejoined_message());
                    }
                    continue;
                }

                if (name == "mtx_unlock")
                {
                    held.erase(object);
                    continue;
                }

                if (name != "mtx_lock")
                {
                    continue;
                }

                collect_mutex_types();

                if (recursive_mutexes.count(object) != 0U)
                {
                    continue; // locking a recursive mutex again is what it is for
                }

                if (mutex_types.find(object) == mutex_types.end())
                {
                    continue; // this unit does not initialise it; its kind is unknown
                }

                if (!held.insert(object).second)
                {
                    reporter.report("R191", call->getBeginLoc(), recursive_lock_message());
                }
            }
        }

        std::string RuleVisitor::thread_rejoined_message()
        {
            return "This joins or detaches a thread that was already joined or detached "
                   "earlier in the same block. Either call disposes of the thread, so doing "
                   "it a second time is undefined.";
        }

        std::string RuleVisitor::recursive_lock_message()
        {
            return "This locks a mutex the same block already locked and has not unlocked. "
                   "The mutex was not created recursive, so locking it again from the thread "
                   "that holds it is undefined — and unlocking it twice afterwards would be "
                   "undefined as well.";
        }

        // R190 · MISRA C:2025 Rule 22.17 — a thread must not unlock a mutex it does not
        // hold, nor wait on a condition variable using one. Both are undefined: the first
        // releases a lock the thread never took, and the second relies on the mutex being
        // released and reacquired around the wait, which is only meaningful if the waiting
        // thread held it.
        //
        // Undecidable in general, and the undecidable half is precisely what one body
        // cannot see: a lock taken by a caller and released here is legitimate, and Rule
        // 22.16's own note concedes that pairing a lock with an unlock in one function is
        // good practice rather than an obligation. So "this body never locks it" proves
        // nothing and is never reported — that would be a false-positive class, not a core.
        //
        // What a block settles is what happens *after an unlock it can see*. A
        // non-recursive mutex is held at most once, so once this block has unlocked it the
        // thread holds it no longer, whoever locked it in the first place — and a further
        // unlock, or a wait naming it, is then a breach wherever that lock came from. A
        // mutex whose kind this unit does not initialise is left alone rather than assumed
        // non-recursive: a recursive one can be held several times over, and an unlock says
        // nothing about the count. Nothing is claimed across branches or loops, and what
        // the scan holds is forgotten at a label, a case or a default and after a jump: a
        // cleanup a goto reaches holding the lock is not what follows the unlock above it.
        void RuleVisitor::check_unlock_without_hold(const clang::CompoundStmt* block)
        {
            std::unordered_set<const clang::VarDecl*> released;
            const clang::CallExpr*                    call     = nullptr;
            const clang::FunctionDecl*                callee   = nullptr;
            const clang::VarDecl*                     mutex    = nullptr;
            const clang::Expr*                        argument = nullptr;
            bool                                      waits    = false;
            bool                                      jumped   = false;
            uint32_t                                  position = 0U;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (jumped || is_jump_target(statement))
                {
                    released.clear();
                }

                jumped = is_jump(statement);

                // The call is usually behind a '(void)' cast, so IgnoreParenCasts is what
                // reaches it — the same trap the use-after-close rule hit.
                const auto* expression = llvm::dyn_cast<clang::Expr>(statement);

                call = (expression != nullptr)
                           ? llvm::dyn_cast<clang::CallExpr>(expression->IgnoreParenCasts())
                           : nullptr;
                if (call == nullptr)
                {
                    continue;
                }

                callee = call->getDirectCallee();
                if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
                {
                    continue;
                }

                const llvm::StringRef name = callee->getName();

                // A wait names its mutex second; every other call here names it first.
                waits    = (name == "cnd_wait") || (name == "cnd_timedwait");
                position = waits ? 1U : 0U;

                if (call->getNumArgs() <= position)
                {
                    continue;
                }

                argument = call->getArg(position);
                mutex    = thread_object_argument(argument);
                if ((mutex == nullptr) ||
                    (thread_object_type_name(mutex->getType()) != "mtx_t"))
                {
                    continue;
                }

                // A lock makes the mutex held again. The two that may fail are taken as
                // locks as well: treating them so only ever suppresses a report, which is
                // the safe direction for a rule whose other half is undecidable.
                if ((name == "mtx_lock") || (name == "mtx_trylock") ||
                    (name == "mtx_timedlock"))
                {
                    released.erase(mutex);
                    continue;
                }

                if (!waits && (name != "mtx_unlock"))
                {
                    continue;
                }

                collect_mutex_types();

                if ((recursive_mutexes.count(mutex) != 0U) ||
                    (mutex_types.find(mutex) == mutex_types.end()))
                {
                    continue; // recursive, or of a kind this unit does not state
                }

                if (released.count(mutex) != 0U)
                {
                    reporter.report("R190", call->getBeginLoc(),
                                    unlock_without_hold_message(waits));
                }

                // A wait reacquires the mutex before it returns, so the thread holds it
                // again afterwards; an unlock leaves it released.
                if (waits)
                {
                    released.erase(mutex);
                }
                else
                {
                    released.insert(mutex);
                }
            }
        }

        std::string RuleVisitor::unlock_without_hold_message(bool waits)
        {
            if (waits)
            {
                return "This waits on a condition variable with a mutex the same block has "
                       "already unlocked and not locked again. A wait releases the mutex and "
                       "reacquires it, which is only defined if the calling thread holds it.";
            }

            return "This unlocks a mutex the same block has already unlocked and not locked "
                   "again. The mutex was not created recursive, so the thread cannot still "
                   "hold it, and unlocking one that is not held is undefined.";
        }

        // R188 · MISRA C:2025 Rule 22.15 — a mutex, a condition variable or a
        // thread-specific storage key must not be destroyed while any thread might still
        // reach it. Destroying one hands the underlying resources back to the
        // implementation, and that cannot be undone.
        //
        // Undecidable in general: which threads are still running when the destruction
        // happens is a whole-program question, and the objects are shared by construction.
        // What one block settles is the case that needs no other thread at all — the
        // *destroying* thread reaching the object again itself, further down the same
        // block. It has plainly not terminated, so the precondition the rule states is
        // plainly not met, whatever the rest of the program is doing.
        //
        // A destruction reached any less directly than a call naming the object is left
        // alone, for the same reason the use-after-close rule leaves one alone: this
        // reports a use it can point at a destruction for.
        //
        // Creating the object afresh is what makes the storage live again, and it is the
        // one call that legitimately names a destroyed object — 'mtx_destroy ( &m );
        // mtx_init ( &m, mtx_plain );' is how such an object is reused, so a creation
        // clears the mark instead of being reported as a use of what was destroyed. The
        // marks are forgotten at a label, a case or a default and after a jump, and the
        // operand of sizeof, which is never evaluated, is not a use (the review of
        // 2026-10-16).
        void RuleVisitor::check_use_after_destroy(const clang::CompoundStmt* block)
        {
            std::unordered_set<const clang::VarDecl*> destroyed;
            const clang::VarDecl*                     subject  = nullptr;
            const clang::DeclRefExpr*                 named    = nullptr;
            bool                                      destroys = false;
            bool                                      jumped   = false;
            VarUseFinder                              finder;

            finder.skip_unevaluated = true;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                if (jumped || is_jump_target(statement))
                {
                    destroyed.clear();
                }

                jumped = is_jump(statement);

                destroys = false;
                subject  = sync_lifecycle_object_of(statement, destroys);

                // A creation gives the object a life of its own again, so it is not a use
                // of the destroyed one — and it has to be taken before the scan below.
                if ((subject != nullptr) && !destroys)
                {
                    destroyed.erase(subject);
                }

                // A use of an already-destroyed object, before this statement is examined
                // for destructions of its own — 'mtx_destroy ( &m ); mtx_destroy ( &m );'
                // is a use.
                if (!destroyed.empty())
                {
                    finder.targets = &destroyed;
                    finder.assigned.clear();
                    finder.uses.clear();
                    finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

                    for (const clang::Expr* use : finder.uses)
                    {
                        named = llvm::dyn_cast<clang::DeclRefExpr>(use);
                        if (named == nullptr)
                        {
                            continue;
                        }

                        reporter.report("R188", use->getBeginLoc(),
                                        use_after_destroy_message(thread_object_type_name(
                                            named->getDecl()->getType())));
                    }

                    for (const clang::VarDecl* written : finder.assigned)
                    {
                        destroyed.erase(written);
                    }
                }

                if ((subject != nullptr) && destroys)
                {
                    destroyed.insert(subject);
                }
            }
        }

        // The synchronisation object or storage key a statement creates or destroys, if the
        // statement is exactly a call to one of the six functions that do so, with
        // 'destroys' saying which of the two it was. A thread is not one of these —
        // disposing of a thread is Rule 22.11's subject, not this one.
        const clang::VarDecl*
        RuleVisitor::sync_lifecycle_object_of(const clang::Stmt* statement, bool& destroys)
        {
            const clang::Expr* expression =
                llvm::dyn_cast<clang::Expr>(statement->IgnoreContainers());
            if (expression == nullptr)
            {
                return nullptr;
            }

            const auto* call = llvm::dyn_cast<clang::CallExpr>(expression->IgnoreParenCasts());
            if (call == nullptr)
            {
                return nullptr;
            }

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (call->getNumArgs() == 0U))
            {
                return nullptr;
            }

            const llvm::StringRef name = callee->getName();

            destroys =
                (name == "mtx_destroy") || (name == "cnd_destroy") || (name == "tss_delete");

            if (!destroys && (name != "mtx_init") && (name != "cnd_init") &&
                (name != "tss_create"))
            {
                return nullptr;
            }

            return thread_object_argument(call->getArg(0U));
        }

        std::string RuleVisitor::use_after_destroy_message(const llvm::StringRef& type_name)
        {
            return "This reaches a '" + type_name.str() +
                   "' object that the same block has already destroyed. Destroying one "
                   "releases resources the implementation owns, so nothing may touch it "
                   "again until it has been created afresh — and no thread that still uses "
                   "it may be running when it is destroyed.";
        }

        std::string RuleVisitor::use_after_close_message()
        {
            return "This uses a stream pointer after the stream it designated was closed. "
                   "The Standard makes the pointer's value indeterminate at that point, so "
                   "even copying it is undefined — reopen the stream, or do not touch the "
                   "pointer again.";
        }

        std::string RuleVisitor::thread_object_access_message(const llvm::StringRef& type_name)
        {
            return "This reaches a '" + type_name.str() +
                   "' object other than through the library functions that own it. What "
                   "such an object is belongs to the implementation, so copying one, "
                   "comparing two, or handing one to anything else treats a handle as "
                   "data, and the Standard does not define what that means.";
        }

        // The functions the standard lists as setting errno on failure. The list is open:
        // a function of any other origin that reports its failures through errno counts as
        // well, which is where this rule's Undecidable classification comes from — a
        // project's own functions may join the list and nothing in the source says so. The
        // named ones are what can be recognised.
        bool is_errno_setting_function(const clang::FunctionDecl* callee)
        {
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
            {
                return false;
            }

            const llvm::StringRef name = callee->getName();

            return (name == "ftell") || (name == "fgetpos") || (name == "fsetpos") ||
                   (name == "fgetwc") || (name == "fputwc") || (name == "strtoimax") ||
                   (name == "strtoumax") || (name == "strtol") || (name == "strtoul") ||
                   (name == "strtoll") || (name == "strtoull") || (name == "strtof") ||
                   (name == "strtod") || (name == "strtold") || (name == "wcstoimax") ||
                   (name == "wcstoumax") || (name == "wcstol") || (name == "wcstoul") ||
                   (name == "wcstoll") || (name == "wcstoull") || (name == "wcstof") ||
                   (name == "wcstod") || (name == "wcstold") || (name == "wcrtomb") ||
                   (name == "wcsrtombs") || (name == "mbrtowc");
        }

        // R181 · MISRA C:2025 Rule 22.8 — errno must be cleared before calling a function
        // that reports failure through it.
        // R182 · MISRA C:2025 Rule 22.9 — and tested afterwards.
        // R183 · MISRA C:2025 Rule 22.10 — and only tested when the call before it was
        // one of those functions.
        //
        // All three are Undecidable, and for two reasons the standard names itself: any
        // function may join the errno-setting list without saying so, and "prior"/"after"
        // mean *on every path*, which needs the paths. What one body settles is two kinds
        // of case. The first is where the question does not arise at all -- a body that
        // calls one of these functions with no mention of errno anywhere before the call
        // has certainly not cleared it (22.8); one that never reads errno has certainly
        // not tested it (22.9); and a body that tests errno while calling none of them is
        // testing a value no call it makes is required to have set (22.10).
        //
        // The second is a block read in order, around the one call or the one test: a
        // call into the library between the clearing and the call (22.8), a call of any
        // function between the call and the test (22.9), and a test whose nearest
        // preceding call is a library function known not to set errno, the shape of the
        // standard's own atof example (22.10). Until 2026-10-16 a body that mentioned
        // errno at all raised nothing, so every one of MISRA's examples passed. Each
        // scan stops, saying nothing, at a mention of errno it cannot place, at a label,
        // a case or a default, at a jump, and at a branch or a loop it would have to see
        // inside: the exception of 22.8 -- a call inside 'if ( 0 == errno )' -- lives
        // behind exactly such a test, which is why a walk that reached the start of its
        // block rather than the clearing says nothing either.
        //
        // 22.9 has an exception of its own: errno need not be tested when the function's
        // return value can show the failure. For ftell, fgetpos, fsetpos, fputwc,
        // mbrtowc, wcrtomb and wcsrtombs it can, and their calls are not reported while
        // the value reaches a controlling expression (errno_test_not_required).
        void RuleVisitor::check_errno_discipline(clang::FunctionDecl* function)
        {
            const clang::Stmt* body = function->getBody();
            if (body == nullptr)
            {
                return;
            }

            ErrnoUseCollector               collector;
            std::vector<const clang::Expr*> tests;
            const clang::CallExpr*          site = nullptr;
            llvm::StringRef                 last;

            collector.source_manager = &context.getSourceManager();
            collector.lang_options   = &context.getLangOpts();
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            for (const clang::Expr* read : collector.reads)
            {
                if (is_errno_test(read, body))
                {
                    tests.push_back(read);
                }
            }

            // 22.10: errno tested where nothing that must set it was called.
            if (collector.calls.empty())
            {
                for (const clang::Expr* test : tests)
                {
                    // reporter.report rather than report_once: the latter judges a
                    // construct where it was *written*, which for errno is inside
                    // <errno.h>. The finding belongs where the macro was used.
                    reporter.report("R183", test->getBeginLoc(), errno_untested_call_message());
                }
                return;
            }

            // 22.10's straight-line half: the call just before this test was not one.
            for (const clang::Expr* test : tests)
            {
                if (tested_after_other_call(test, last))
                {
                    reporter.report("R183", test->getBeginLoc(),
                                    errno_after_other_call_message(last));
                }
            }

            for (const clang::Expr* call : collector.calls)
            {
                site = llvm::dyn_cast<clang::CallExpr>(call);

                // 22.8: nothing before the call so much as names errno -- or, where
                // something does, a library call sits between that and this one. errno
                // is zero when the program starts, so in main before any call its value
                // is known to be zero, which the rule's exception excuses.
                if (!errno_mentioned_before(call, collector))
                {
                    if ((site == nullptr) || !errno_zero_from_start(site, function))
                    {
                        reporter.report("R181", call->getBeginLoc(),
                                        errno_not_cleared_message());
                    }
                }
                else if ((site != nullptr) && call_between_clearing_and(site))
                {
                    reporter.report("R181", call->getBeginLoc(), errno_call_between_message());
                }

                // 22.9: never tested at all, or another call made before the test.
                if ((site == nullptr) || errno_test_not_required(site, body))
                {
                    continue;
                }

                if (collector.reads.empty())
                {
                    reporter.report("R182", call->getBeginLoc(), errno_not_tested_message());
                }
                else if (call_before_errno_test(site))
                {
                    reporter.report("R182", call->getBeginLoc(),
                                    errno_call_before_test_message());
                }
            }
        }

        // Whether an expression is the errno macro, written where it is used.
        bool RuleVisitor::is_errno_macro(const clang::Expr* expr) const
        {
            if ((expr == nullptr) || !expr->getBeginLoc().isMacroID())
            {
                return false;
            }

            return clang::Lexer::getImmediateMacroName(expr->getBeginLoc(),
                                                       context.getSourceManager(),
                                                       context.getLangOpts()) == "errno";
        }

        // Whether anything in the body before a call -- in the order the source is written
        // -- reads or writes errno. Two mentions inside one macro expansion with the call
        // are taken to come first, which can only silence a report.
        bool RuleVisitor::errno_mentioned_before(const clang::Expr*       call,
                                                 const ErrnoUseCollector& collector) const
        {
            const clang::SourceManager& sources = context.getSourceManager();
            const clang::SourceLocation at      = sources.getExpansionLoc(call->getBeginLoc());
            clang::SourceLocation       where;

            for (const std::vector<const clang::Expr*>* mentions :
                 { &collector.reads, &collector.written })
            {
                for (const clang::Expr* mention : *mentions)
                {
                    where = sources.getExpansionLoc(mention->getBeginLoc());
                    if ((where == at) || sources.isBeforeInTranslationUnit(where, at))
                    {
                        return true;
                    }
                }
            }

            return false;
        }

        // Whether errno is known to be zero at a call because nothing can have run before it
        // to change it: the call is in main, whose start is the program's -- the C Standard
        // gives errno the value zero there -- and no other call is written before it in the
        // body or among its own arguments. A call later in the source that a loop runs first
        // is not seen; that can only silence a report, and so can a main the program calls
        // again.
        bool RuleVisitor::errno_zero_from_start(const clang::CallExpr*     call,
                                                const clang::FunctionDecl* function) const
        {
            const clang::SourceManager& sources = context.getSourceManager();
            const clang::SourceLocation at      = sources.getExpansionLoc(call->getBeginLoc());
            std::vector<const clang::CallExpr*> calls;
            clang::SourceLocation               where;

            if (!function->isMain())
            {
                return false;
            }

            collect_counted_calls(function->getBody(), calls, false);

            for (const clang::CallExpr* other : calls)
            {
                if (other == call)
                {
                    continue;
                }

                where = sources.getExpansionLoc(other->getBeginLoc());
                if (contains(call, other) || (where == at) ||
                    sources.isBeforeInTranslationUnit(where, at))
                {
                    return false;
                }
            }

            return true;
        }

        // 22.8's straight-line half. Walking back through the block from the call's own
        // statement, a statement that calls a Standard Library function -- permitted, the
        // amplification says, to set errno -- is met before anything that mentions errno.
        // A project's own function is not counted: what it does to errno is not visible.
        bool RuleVisitor::call_between_clearing_and(const clang::CallExpr* call) const
        {
            const clang::CompoundStmt*          block   = nullptr;
            const clang::Stmt*                  top     = nullptr;
            bool                                head    = false;
            const clang::Stmt*                  earlier = nullptr;
            std::vector<const clang::CallExpr*> calls;
            std::size_t                         index = 0U;

            if (!block_statement_of(call, block, top, head) || !head || is_jump_target(top))
            {
                return false;
            }

            index = statement_index(block, top);

            while (index > 0U)
            {
                --index;

                earlier = block->body_begin()[index];
                if (earlier == nullptr)
                {
                    continue;
                }

                if (is_jump_target(earlier) || is_jump(earlier) || mentions_errno(earlier))
                {
                    return false;
                }

                calls.clear();
                if (!collect_head_calls(earlier, calls, true))
                {
                    return false;
                }

                if (!calls.empty())
                {
                    return true;
                }
            }

            return false;
        }

        // 22.9's straight-line half. Walking forward from the call's statement, a
        // statement that calls a function is met before anything that mentions errno.
        // Any function counts here, the project's own included: the test has to come
        // before every further call.
        bool RuleVisitor::call_before_errno_test(const clang::CallExpr* call) const
        {
            const clang::CompoundStmt*          block = nullptr;
            const clang::Stmt*                  top   = nullptr;
            bool                                head  = false;
            const clang::Stmt*                  later = nullptr;
            std::vector<const clang::CallExpr*> calls;
            std::size_t                         index = 0U;

            if (!block_statement_of(call, block, top, head) || !head ||
                !(llvm::isa<clang::Expr>(top) || llvm::isa<clang::DeclStmt>(top)) ||
                mentions_errno(top))
            {
                return false;
            }

            // Any other call in the call's own statement may come before or after it; one
            // in its own arguments certainly comes before.
            collect_counted_calls(top, calls, false);
            for (const clang::CallExpr* other : calls)
            {
                if ((other != call) && !contains(call, other))
                {
                    return false;
                }
            }

            for (index = statement_index(block, top) + 1U; index < block->size(); ++index)
            {
                later = block->body_begin()[index];
                if (later == nullptr)
                {
                    continue;
                }

                if (is_jump_target(later) || is_jump(later) || mentions_errno(later))
                {
                    return false;
                }

                calls.clear();
                if (!collect_head_calls(later, calls, false))
                {
                    return false;
                }

                if (!calls.empty())
                {
                    return true;
                }
            }

            return false;
        }

        // 22.10's straight-line half. Walking back from the test's statement, past
        // statements that call nothing, the first statement that calls anything calls
        // only Standard Library functions known never to report failure through errno.
        // A loop or a branch on the way ends the walk: which call ran last is then a
        // question about paths.
        bool RuleVisitor::tested_after_other_call(const clang::Expr* test,
                                                  llvm::StringRef&   last) const
        {
            const clang::CompoundStmt*          block   = nullptr;
            const clang::Stmt*                  top     = nullptr;
            bool                                head    = false;
            const clang::Stmt*                  earlier = nullptr;
            std::vector<const clang::CallExpr*> calls;
            std::size_t                         index = 0U;

            if (!block_statement_of(test, block, top, head) || !head || is_jump_target(top) ||
                !collect_head_calls(top, calls, false) || !calls.empty())
            {
                return false;
            }

            index = statement_index(block, top);

            while (index > 0U)
            {
                --index;

                earlier = block->body_begin()[index];
                if (earlier == nullptr)
                {
                    continue;
                }

                if (is_jump_target(earlier) || is_jump(earlier) ||
                    !(llvm::isa<clang::Expr>(earlier) || llvm::isa<clang::DeclStmt>(earlier) ||
                      llvm::isa<clang::NullStmt>(earlier)))
                {
                    return false;
                }

                calls.clear();
                collect_counted_calls(earlier, calls, false);
                if (calls.empty())
                {
                    continue;
                }

                for (const clang::CallExpr* call : calls)
                {
                    if (!never_sets_errno(call))
                    {
                        return false;
                    }
                }

                last = calls.front()->getDirectCallee()->getName();

                return true;
            }

            return false;
        }

        // The block a node sits in, and the statement of that block it belongs to: the
        // innermost enclosing compound statement and its child on the way up. 'head' says
        // whether the node is in the part of that statement which runs first and always --
        // the whole of an expression, a declaration or a return, the condition of an if, a
        // while or a switch, the head of a for -- rather than in a body or a branch.
        bool RuleVisitor::block_statement_of(const clang::Stmt*          node,
                                             const clang::CompoundStmt*& block,
                                             const clang::Stmt*& top, bool& head) const
        {
            const clang::Stmt*         current  = node;
            const clang::Stmt*         parent   = nullptr;
            const clang::CompoundStmt* compound = nullptr;
            const clang::ForStmt*      loop     = nullptr;

            head = true;

            for (;;)
            {
                parent = enclosing_statement_of(current);
                if (parent == nullptr)
                {
                    return false;
                }

                compound = llvm::dyn_cast<clang::CompoundStmt>(parent);
                loop     = llvm::dyn_cast<clang::ForStmt>(parent);

                if (compound != nullptr)
                {
                    block = compound;
                    top   = current;

                    return true;
                }

                // A do's condition runs after its body, so it is not a head.
                if (loop != nullptr)
                {
                    head =
                        head && ((loop->getInit() == current) || (loop->getCond() == current));
                }
                else if (llvm::isa<clang::IfStmt>(parent) ||
                         llvm::isa<clang::WhileStmt>(parent) ||
                         llvm::isa<clang::SwitchStmt>(parent))
                {
                    head = head && (controlling_expression_of(parent) == current);
                }
                else if (!llvm::isa<clang::Expr>(parent) &&
                         !llvm::isa<clang::DeclStmt>(parent) &&
                         !llvm::isa<clang::ReturnStmt>(parent) &&
                         !llvm::isa<clang::SwitchCase>(parent) &&
                         !llvm::isa<clang::LabelStmt>(parent) &&
                         !llvm::isa<clang::AttributedStmt>(parent))
                {
                    head = false;
                }

                current = parent;
            }
        }

        // The position of a statement among its block's own statements.
        std::size_t RuleVisitor::statement_index(const clang::CompoundStmt* block,
                                                 const clang::Stmt*         statement)
        {
            std::size_t index = 0U;

            for (const clang::Stmt* child : block->body())
            {
                if (child == statement)
                {
                    return index;
                }

                ++index;
            }

            return index;
        }

        // The calls a statement makes in the part that runs whenever it runs, for a walk
        // that will step past it: all of an expression or a declaration, and the head of
        // an if, a while, a switch or a for. False where the statement is of a kind the
        // walk cannot step past -- a block, a do, anything holding a label.
        bool RuleVisitor::collect_head_calls(const clang::Stmt*                   statement,
                                             std::vector<const clang::CallExpr*>& calls,
                                             bool library_only) const
        {
            if (llvm::isa<clang::Expr>(statement) || llvm::isa<clang::DeclStmt>(statement) ||
                llvm::isa<clang::NullStmt>(statement) ||
                llvm::isa<clang::ReturnStmt>(statement))
            {
                collect_counted_calls(statement, calls, library_only);

                return true;
            }

            if (contains_label(statement))
            {
                return false;
            }

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement))
            {
                collect_counted_calls(branch->getCond(), calls, library_only);

                return true;
            }

            if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement))
            {
                collect_counted_calls(loop->getCond(), calls, library_only);

                return true;
            }

            if (const auto* choice = llvm::dyn_cast<clang::SwitchStmt>(statement))
            {
                collect_counted_calls(choice->getCond(), calls, library_only);

                return true;
            }

            if (const auto* loop = llvm::dyn_cast<clang::ForStmt>(statement))
            {
                collect_counted_calls(loop->getInit(), calls, library_only);
                collect_counted_calls(loop->getCond(), calls, library_only);

                return true;
            }

            return false;
        }

        /*
         *   Every call one statement makes, passing over the operands that are not
         *   evaluated -- sizeof, _Alignof, and _Generic's controlling expression.
         */
        class StatementCallFinder : public clang::RecursiveASTVisitor<StatementCallFinder>
        {
        public:
            std::vector<const clang::CallExpr*> found;

        public:
            bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr*)
            {
                return true;
            }

            bool TraverseGenericSelectionExpr(clang::GenericSelectionExpr* selection)
            {
                return (selection->getResultExpr() == nullptr) ||
                       TraverseStmt(selection->getResultExpr());
            }

            bool VisitCallExpr(clang::CallExpr* call)
            {
                found.push_back(call);

                return true;
            }
        };

        // The calls in a statement that could change errno: every call, less the one the
        // errno macro itself expands to ('( *_errno () )' on this target), the compiler's
        // own builtins that are not library functions, a call to a function that does not
        // return, and the failure call a standard header's assert macro makes, after which
        // nothing on that path runs either. 'library_only' keeps the Standard Library's
        // functions alone.
        void RuleVisitor::collect_counted_calls(const clang::Stmt*                   statement,
                                                std::vector<const clang::CallExpr*>& calls,
                                                bool library_only) const
        {
            StatementCallFinder        finder;
            const clang::FunctionDecl* callee  = nullptr;
            uint32_t                   builtin = 0U;
            llvm::StringRef            macro;

            if (statement == nullptr)
            {
                return;
            }

            finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

            for (const clang::CallExpr* call : finder.found)
            {
                if (call->getBeginLoc().isMacroID())
                {
                    macro = clang::Lexer::getImmediateMacroName(
                        call->getBeginLoc(), context.getSourceManager(), context.getLangOpts());
                    if ((macro == "errno") ||
                        ((macro == "assert") &&
                         context.getSourceManager().isInSystemMacro(call->getBeginLoc())))
                    {
                        continue;
                    }
                }

                callee = call->getDirectCallee();
                if (callee == nullptr)
                {
                    if (!library_only)
                    {
                        calls.push_back(call);
                    }
                    continue;
                }

                builtin = callee->getBuiltinID();
                if (((builtin != 0U) && !context.BuiltinInfo.isPredefinedLibFunction(builtin) &&
                     !context.BuiltinInfo.isLibFunction(builtin)) ||
                    callee->isNoReturn())
                {
                    continue;
                }

                if (library_only && !is_standard_library_function(callee))
                {
                    continue;
                }

                calls.push_back(call);
            }
        }

        // Whether a statement reads or writes errno anywhere inside it.
        bool RuleVisitor::mentions_errno(const clang::Stmt* statement) const
        {
            ErrnoUseCollector collector;

            collector.source_manager = &context.getSourceManager();
            collector.lang_options   = &context.getLangOpts();
            collector.TraverseStmt(const_cast<clang::Stmt*>(statement));

            return collector.writes || !collector.reads.empty();
        }

        // The Standard Library functions known never to report a failure through errno:
        // the conversions MISRA's own example for Rule 22.10 calls not errno-setting, and
        // the string, memory and character functions that cannot fail at all. Nothing
        // else counts -- not the I/O functions, the allocators or <math.h>, which this
        // target documents as setting errno, and not a function declared in a system
        // header that the C Standard does not define.
        bool RuleVisitor::never_sets_errno(const clang::CallExpr* call) const
        {
            static const char* const SILENT[] = {
                "atof",    "atoi",    "atol",    "atoll",   "abs",     "labs",     "llabs",
                "div",     "ldiv",    "lldiv",   "memchr",  "memcmp",  "memcpy",   "memmove",
                "memset",  "strcat",  "strchr",  "strcmp",  "strcpy",  "strcspn",  "strlen",
                "strncat", "strncmp", "strncpy", "strpbrk", "strrchr", "strspn",   "strstr",
                "strtok",  "isalnum", "isalpha", "isblank", "iscntrl", "isdigit",  "isgraph",
                "islower", "isprint", "ispunct", "isspace", "isupper", "isxdigit", "tolower",
                "toupper"
            };

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                !is_standard_library_function(callee))
            {
                return false;
            }

            for (const char* const candidate : SILENT)
            {
                if (callee->getName() == candidate)
                {
                    return true;
                }
            }

            return false;
        }

        // 22.9's exception: the call's return value can show whether it failed, and the
        // program asks it. ftell returns -1L, fgetpos and fsetpos non-zero, fputwc WEOF, and
        // the three multibyte conversions '( size_t) -1'. fgetwc is not among them: its WEOF
        // also means the end of the file.
        //
        // What counts as asking is the reading both reviews of the row support: the value
        // reaches a controlling expression -- of an if, a loop, a switch or '?:' -- directly
        // or through a local it is stored in, through parentheses, conversions, arithmetic,
        // comparisons and the logical operators (value_reaches_control). '!( l + 1 )' and
        // 'switch ( mbrtowc ( ...) )' ask it; a value only stored and used as a size, or
        // returned whole by a wrapper, does not, and is reported as it was before
        // 2026-10-16.
        bool RuleVisitor::errno_test_not_required(const clang::CallExpr* call,
                                                  const clang::Stmt*     body) const
        {
            static const char* const IN_BAND[] = { "ftell",   "fgetpos", "fsetpos",  "fputwc",
                                                   "mbrtowc", "wcrtomb", "wcsrtombs" };

            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr))
            {
                return false;
            }

            for (const char* const candidate : IN_BAND)
            {
                if (callee->getName() == candidate)
                {
                    return value_reaches_control(call, body, 0U);
                }
            }

            return false;
        }

        // The controlling expression of an if, a while, a do, a for or a switch; null for any
        // other statement, and for a for that has none.
        const clang::Expr* RuleVisitor::controlling_expression_of(const clang::Stmt* statement)
        {
            const clang::Expr* condition = nullptr;

            if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement))
            {
                condition = branch->getCond();
            }
            else if (const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement))
            {
                condition = loop->getCond();
            }
            else if (const auto* repeat = llvm::dyn_cast<clang::DoStmt>(statement))
            {
                condition = repeat->getCond();
            }
            else if (const auto* counted = llvm::dyn_cast<clang::ForStmt>(statement))
            {
                condition = counted->getCond();
            }
            else if (const auto* selection = llvm::dyn_cast<clang::SwitchStmt>(statement))
            {
                condition = selection->getCond();
            }

            return condition;
        }

        // Whether a value reaches the controlling expression of an if, a while, a do, a
        // for, a switch or '?:': walking up through parentheses, conversions, arithmetic,
        // comparisons, '!', '&&', '||' and the right of a comma, and from an assignment or
        // an initialiser into every read of the local it stores the value in -- two such
        // steps at most. Anything else -- an argument, a return, an address taken, a
        // subscript, a compound assignment -- ends that path.
        bool RuleVisitor::value_reaches_control(const clang::Expr* value,
                                                const clang::Stmt* body, uint32_t depth) const
        {
            const clang::Stmt*                current   = value;
            const clang::Stmt*                parent    = nullptr;
            const clang::VarDecl*             stored    = nullptr;
            const clang::DeclRefExpr*         target    = nullptr;
            const clang::Expr*                condition = nullptr;
            const clang::BinaryOperator*      op        = nullptr;
            const clang::UnaryOperator*       unary     = nullptr;
            const clang::ConditionalOperator* choice    = nullptr;
            clang::DynTypedNodeList           parents   = context.getParents(*value);

            for (;;)
            {
                parents = context.getParents(*current);
                if (parents.empty())
                {
                    return false;
                }

                stored = parents[0].get<clang::VarDecl>();
                if (stored != nullptr)
                {
                    return (stored->getInit() == current) &&
                           local_reaches_control(stored, body, depth);
                }

                parent = parents[0].get<clang::Stmt>();
                if (parent == nullptr)
                {
                    return false;
                }

                condition = controlling_expression_of(parent);
                op        = llvm::dyn_cast<clang::BinaryOperator>(parent);
                unary     = llvm::dyn_cast<clang::UnaryOperator>(parent);
                choice    = llvm::dyn_cast<clang::ConditionalOperator>(parent);

                if (condition != nullptr)
                {
                    return condition == current;
                }

                if (op != nullptr)
                {
                    if (op->getOpcode() == clang::BO_Assign)
                    {
                        if (op->getRHS() != current)
                        {
                            return false;
                        }

                        target = llvm::dyn_cast<clang::DeclRefExpr>(
                            op->getLHS()->IgnoreParenImpCasts());
                        stored = (target != nullptr)
                                     ? llvm::dyn_cast<clang::VarDecl>(target->getDecl())
                                     : nullptr;

                        if ((stored != nullptr) && local_reaches_control(stored, body, depth))
                        {
                            return true;
                        }
                    }
                    else if (op->isAssignmentOp() || ((op->getOpcode() == clang::BO_Comma) &&
                                                      (op->getLHS() == current)))
                    {
                        return false;
                    }
                }
                else if (unary != nullptr)
                {
                    if ((unary->getOpcode() != clang::UO_LNot) &&
                        (unary->getOpcode() != clang::UO_Minus) &&
                        (unary->getOpcode() != clang::UO_Plus) &&
                        (unary->getOpcode() != clang::UO_Not))
                    {
                        return false;
                    }
                }
                else if (choice != nullptr)
                {
                    if (choice->getCond() == current)
                    {
                        return true;
                    }
                }
                else if (!llvm::isa<clang::ParenExpr>(parent) &&
                         !llvm::isa<clang::CastExpr>(parent))
                {
                    return false;
                }

                current = parent;
            }
        }

        // Whether some read of a local -- the one a value was stored in -- reaches a
        // controlling expression (value_reaches_control), one step further from the call.
        bool RuleVisitor::local_reaches_control(const clang::VarDecl* local,
                                                const clang::Stmt* body, uint32_t depth) const
        {
            PointerRefCollector collector;

            if ((depth >= 2U) || (body == nullptr) || !local->hasLocalStorage() ||
                llvm::isa<clang::ParmVarDecl>(local))
            {
                return false;
            }

            collector.target = local;
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            for (const clang::DeclRefExpr* use : collector.uses)
            {
                if (value_reaches_control(use, body, depth + 1U))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether a read of errno tests it, rather than handling the value some other way.
        // Rule 22.10 constrains testing, and until 2026-10-16 every read counted as a test.
        // Five uses are not one: the operand of sizeof or _Alignof, which is not even
        // evaluated; the operand of '&'; the whole value of a return, handed to the
        // caller; an argument of a Standard Library function -- strerror ( errno ),
        // printf -- which reports the value rather than deciding anything by it; and a
        // copy saved into a local only to be put back, 'saved = errno; ... errno = saved'.
        // Any other copy is still a test: 'e = errno; if ( e != 0 )' is how the value is
        // examined later.
        bool RuleVisitor::is_errno_test(const clang::Expr* read, const clang::Stmt* body) const
        {
            const clang::Stmt* current = errno_expression_of(read);
            const clang::Stmt* parent  = enclosing_statement_of(current);
            const clang::Stmt* above   = current;

            while ((parent != nullptr) && (llvm::isa<clang::ParenExpr>(parent) ||
                                           llvm::isa<clang::ImplicitCastExpr>(parent)))
            {
                current = parent;
                parent  = enclosing_statement_of(current);
            }

            for (above = parent; above != nullptr; above = enclosing_statement_of(above))
            {
                if (llvm::isa<clang::UnaryExprOrTypeTraitExpr>(above))
                {
                    return false;
                }

                if (!llvm::isa<clang::Expr>(above))
                {
                    break;
                }
            }

            if (parent == nullptr)
            {
                return true;
            }

            if (const auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent))
            {
                return op->getOpcode() != clang::UO_AddrOf;
            }

            if (llvm::isa<clang::ReturnStmt>(parent))
            {
                return false;
            }

            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(parent))
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();

                return (call->getCallee() == current) || (callee == nullptr) ||
                       !is_standard_library_function(callee);
            }

            return !saved_to_restore(current, parent, body);
        }

        // The whole expression the errno macro expanded to, from the reference inside it:
        // '( * _errno () )' on this target, '( * __errno_location () )' in musl.
        const clang::Stmt* RuleVisitor::errno_expression_of(const clang::Expr* read) const
        {
            const clang::Stmt*          current = read;
            const clang::Stmt*          parent  = nullptr;
            const clang::Expr*          outer   = nullptr;
            const clang::CallExpr*      call    = nullptr;
            const clang::UnaryOperator* op      = nullptr;

            for (;;)
            {
                parent = parent_statement_of(current);
                outer  = llvm::dyn_cast_or_null<clang::Expr>(parent);
                if ((outer == nullptr) || !is_errno_macro(outer))
                {
                    return current;
                }

                call = llvm::dyn_cast<clang::CallExpr>(outer);
                op   = llvm::dyn_cast<clang::UnaryOperator>(outer);

                if (call != nullptr)
                {
                    if (call->getCallee() != current)
                    {
                        return current;
                    }
                }
                else if (op != nullptr)
                {
                    if (op->getOpcode() != clang::UO_Deref)
                    {
                        return current;
                    }
                }
                else if (!llvm::isa<clang::ParenExpr>(outer) &&
                         !llvm::isa<clang::ImplicitCastExpr>(outer))
                {
                    return current;
                }

                current = parent;
            }
        }

        // Whether errno's value is copied into a local whose every other use puts it back
        // into errno -- the save-and-restore a function makes so that its own calls leave
        // errno as the caller had it.
        bool RuleVisitor::saved_to_restore(const clang::Stmt* value, const clang::Stmt* parent,
                                           const clang::Stmt* body) const
        {
            const clang::VarDecl*        saved  = nullptr;
            const clang::Stmt*           above  = nullptr;
            const clang::BinaryOperator* assign = nullptr;
            PointerRefCollector          collector;

            if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent))
            {
                const auto* target =
                    llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParens());
                // The copy has to stand as a statement: 'if ( ( saved = errno) != 0 )' tests
                // the value it saves, whatever is done with the copy afterwards.
                if ((op->getOpcode() == clang::BO_Assign) && (op->getRHS() == value) &&
                    (target != nullptr) && is_value_discarded(op))
                {
                    saved = llvm::dyn_cast<clang::VarDecl>(target->getDecl());
                }
            }
            else
            {
                const clang::DynTypedNodeList parents = context.getParents(*value);
                saved = parents.empty() ? nullptr : parents[0].get<clang::VarDecl>();
            }

            if ((saved == nullptr) || !saved->hasLocalStorage() || (body == nullptr))
            {
                return false;
            }

            collector.target = saved;
            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            for (const clang::DeclRefExpr* use : collector.uses)
            {
                above = parent_statement_of(use);

                // Through parentheses, conversions and the arms of '?:' -- 'errno = rv ?
                // rv: saved' still puts the saved value back.
                while ((above != nullptr) &&
                       (llvm::isa<clang::ParenExpr>(above) ||
                        llvm::isa<clang::ImplicitCastExpr>(above) ||
                        (llvm::isa<clang::ConditionalOperator>(above) &&
                         !contains(llvm::cast<clang::ConditionalOperator>(above)->getCond(),
                                   use))))
                {
                    above = parent_statement_of(above);
                }

                assign = llvm::dyn_cast_or_null<clang::BinaryOperator>(above);
                if ((assign == nullptr) || (assign->getOpcode() != clang::BO_Assign))
                {
                    return false;
                }

                // The copy itself, or the restore: anything else is a use of the value.
                if (!((assign->getLHS()->IgnoreParens() == use) &&
                      (assign->getRHS() == value)) &&
                    !(is_errno_macro(assign->getLHS()) && contains(assign->getRHS(), use)))
                {
                    return false;
                }
            }

            return true;
        }

        std::string RuleVisitor::errno_not_cleared_message()
        {
            return "This calls a function that reports failure by setting errno, and nothing "
                   "earlier in this function clears errno. errno is left unchanged when the "
                   "call succeeds, so a non-zero value left over from earlier reads as this "
                   "call having failed.";
        }

        std::string RuleVisitor::errno_call_between_message()
        {
            return "This calls a function that reports failure by setting errno, and a call "
                   "into the Standard Library stands between it and the clearing of errno "
                   "before it. Any library function is permitted to set errno, so the value "
                   "this call leaves may not be its own.";
        }

        std::string RuleVisitor::errno_not_tested_message()
        {
            return "This calls a function that reports failure by setting errno, and nothing "
                   "in this function reads errno, so the failure it reports that way cannot "
                   "be noticed. The returned value alone does not distinguish an error from a "
                   "valid result for this function, or is not kept to be examined.";
        }

        std::string RuleVisitor::errno_call_before_test_message()
        {
            return "This calls a function that reports failure by setting errno, and another "
                   "function is called before errno is tested. That call may change errno, so "
                   "the test no longer says whether this one failed — test errno first.";
        }

        std::string RuleVisitor::errno_untested_call_message()
        {
            return "This tests errno, but this function calls nothing that is required to "
                   "set it. Only the errno-setting functions must report failure that way; "
                   "any other call may leave errno holding whatever an earlier one put "
                   "there, so what is being tested here is not this code's error state.";
        }

        std::string RuleVisitor::errno_after_other_call_message(llvm::StringRef name)
        {
            return "This tests errno, but the last function called before it is '" +
                   name.str() +
                   "', which is not required to set errno when it fails. A zero errno "
                   "therefore "
                   "does not mean that call succeeded — use a function that reports failure "
                   "through errno, or check its result another way.";
        }

        std::string RuleVisitor::release_unallocated_message()
        {
            return "This releases storage the library never allocated — the argument is "
                   "the address of a declared object, an array, or a string literal, none "
                   "of which can have come from malloc, calloc or realloc. Freeing "
                   "storage that was not allocated is undefined.";
        }

        std::string RuleVisitor::write_read_only_message()
        {
            return "This writes to a stream that was opened for reading only. The Standard "
                   "does not define what happens when the attempt is made, so the result is "
                   "whatever the implementation does — open the stream for writing, or do "
                   "not write to it.";
        }

        std::string RuleVisitor::eof_comparison_message()
        {
            return "This compares the end-of-file value against an operand whose type is "
                   "not int, so the value has been converted since the library returned it. "
                   "Once converted, a valid character can compare equal to the end-of-file "
                   "value — compare before converting, or use feof and ferror.";
        }

        std::string RuleVisitor::file_dereference_message()
        {
            return "This reaches through a pointer to a stream control object. Treat such a "
                   "pointer as an opaque handle: only the library knows the object's layout "
                   "and where it must live — pass the pointer to the library's stream "
                   "functions instead.";
        }

        // R173 · MISRA C:2025 Rule 21.26 — the timed mutex-lock function may only be
        // applied to a mutex that was created able to time out. Calling it on any other
        // is undefined: a plain mutex has no notion of a deadline, and what the
        // implementation does with one is its own affair.
        //
        // Undecidable because the initialisation can be in a translation unit this pass
        // never sees, or chosen at run time. What is decidable is the case the
        // standard's own example shows: a mutex this unit initialises with a type
        // written out, and then hands to the timed lock. Where the unit initialises a
        // mutex more than once with different types, or does not initialise it at all,
        // nothing is claimed.
        //
        // The type is read by *name* rather than by value. The three constants are an
        // implementation's to number, so looking for a reference to 'mtx_timed' in the
        // argument is the only reading that holds wherever the header came from.
        void RuleVisitor::check_timed_mutex(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (callee->getIdentifier()->getName() != "mtx_timedlock") ||
                (call->getNumArgs() < 1U))
            {
                return;
            }

            const clang::VarDecl* mutex = addressed_object(call->getArg(0U));
            if (mutex == nullptr)
            {
                return;
            }

            collect_mutex_types();

            const std::unordered_map<const clang::VarDecl*, MutexKind>::const_iterator found =
                mutex_types.find(mutex);
            if ((found == mutex_types.end()) || (found->second != MutexKind::NotTimed))
            {
                return;
            }

            reporter.report("R173", call->getBeginLoc(), timed_mutex_message(mutex->getName()));
        }

        // Every mutex this unit initialises, and with what. Built once, on the first
        // timed lock that asks: the answer is a property of the translation unit rather
        // than of any one function, and the initialisation is rarely beside the use.
        void RuleVisitor::collect_mutex_types()
        {
            if (mutex_types_collected)
            {
                return;
            }
            mutex_types_collected = true;

            MutexInitCollector collector;

            collector.out       = &mutex_types;
            collector.recursive = &recursive_mutexes;
            collector.TraverseDecl(context.getTranslationUnitDecl());
        }

        // The object whose address an expression takes, ignoring the conversions around
        // it. Only '&object' counts: a mutex reached through a pointer is one this pass
        // cannot name.
        const clang::VarDecl* RuleVisitor::addressed_object(const clang::Expr* expr)
        {
            const auto* op = llvm::dyn_cast<clang::UnaryOperator>(expr->IgnoreParenImpCasts());
            if ((op == nullptr) || (op->getOpcode() != clang::UO_AddrOf))
            {
                return nullptr;
            }

            const auto* ref =
                llvm::dyn_cast<clang::DeclRefExpr>(op->getSubExpr()->IgnoreParenImpCasts());
            if (ref == nullptr)
            {
                return nullptr;
            }

            return llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
        }

        std::string RuleVisitor::timed_mutex_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is created without the timed mutex type, so applying the timed lock "
                   "to it is undefined — a mutex that cannot time out has nothing to do "
                   "with a deadline. Create it as a timed mutex, or take the plain lock.";
        }

        std::string RuleVisitor::thread_object_storage_message()
        {
            return "This thread or synchronization object has automatic or thread storage "
                   "duration, so it stops existing when its block returns or its thread "
                   "ends — while another thread may still be using it. Give it static "
                   "storage duration, or allocate it where it will outlive every user.";
        }
    } // namespace detail
} // namespace envy_ast
