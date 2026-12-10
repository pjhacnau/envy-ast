/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_functions.cpp
* Description: Detectors for MISRA C:2025 chapter 17 (Functions).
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
        // --- R006 · Rule 15.5 (single exit), R016 · Rule 17.2 (recursion), R023 · Rule
        //     17.10 (_Noreturn void), and R018/R022/R024 via the control-flow graph.
        bool RuleVisitor::VisitFunctionDecl(clang::FunctionDecl* function)
        {
            // R352 (C++ 7.0.6) — a constructor's member initializers initialize its
            // members (rules_cpp_assignment.cpp).
            if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function))
            {
                check_member_initializer_conversions(constructor);
            }

            // MISRA C++ R417 (15.1.1) — an object's dynamic type used inside its own
            // constructor or destructor; and R433 (18.5.1) — a throw that leaves a
            // noexcept function (rules_cpp_lifetime.cpp).
            check_dynamic_type_in_lifetime(function);
            check_escaping_exception(function);

            // R023 · MISRA C:2025 Rule 17.10 — a _Noreturn function must return void.
            // C11 only, as the rule says of itself (see check_function_flow).
            if (context.getLangOpts().C11 && function->hasAttr<clang::C11NoReturnAttr>() &&
                !function->getReturnType()->isVoidType())
            {
                reporter.report("R023", function->getLocation(), noreturn_void_message());
            }

            // Chapter 8: R031 (8.14 restrict return), R032 (8.10 inline-static),
            // R034 (8.2 prototype form) and R036 (8.8 internal-linkage static) — all
            // on every declaration and definition, before the definition-only work.
            check_function_restrict(function);
            check_inline_static(function);

            // MISRA C++:2023 R423/R424 (overloaded logical and address-of operators)
            // and R426 (an explicitly specialized function template) — constructs C
            // does not have, so they are checked here rather than twinned.
            check_cpp_function_declaration(function);

            // R419 · Rule 15.1.3 — a converting constructor or conversion operator that
            // is not explicit.
            check_implicit_conversion_member(function);

            // R431 (18.3.3), R432 (18.4.1) and R458 (21.6.4) — a function-try-block's
            // handler, the functions that must be noexcept, and the global delete pair.
            check_function_try_block(function);
            check_exception_unfriendly(function);
            note_global_delete(function);

            // R329 (6.0.4) — the name main used for something else; R328 (6.0.3) and
            // R338 (6.5.2) — where a name is declared and how it is given internal
            // linkage; R393 (10.1.2) — where volatile means something.
            // R311 (C++ 4.1.2) — a dynamic exception specification. Asked here rather
            // than below, because it is a property of the *declaration* and the checks
            // further down run only for a definition — most such specifications are on
            // prototypes, which would have made the rule almost silent.
            check_deprecated_features(function);

            check_main_identifier(function);
            check_global_namespace_declaration(function);
            check_internal_linkage_form(function);
            check_volatile_use(function);

            // R410 (13.3.1), R411 (13.3.2), R418 (15.1.2) and R420 (15.1.4) — the
            // virtual specifiers, default arguments across an override, and what a
            // constructor initializes.
            if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function))
            {
                check_virtual_specifiers(method);
                check_override_default_arguments(method);

                // R416 (15.0.2) — the signature a user-provided copy or move member
                // should have.
                check_special_member_signature(method);

                // R344 (6.8.4) — a member returning a reference to its own object.
                check_this_returning_ref_qualifier(method);
            }

            if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(function))
            {
                check_constructor_initialization(constructor);
            }

            // Chapter 8: R082 (8.1) — a definition or declaration with no return type
            // written.
            check_implicit_type(function);

            // Directives: R202 (Dir 1.2) and R208 (Dir 4.8) — the return type is a
            // declared type like any other, and parameters arrive via VisitVarDecl.
            check_language_extensions(function);
            note_record_type(function->getReturnType(), function->getLocation());
            check_basic_numeric_type(function, function->getReturnType(),
                                     function->getLocation());
            check_prototype_form(function);

            // Chapter 1: R047 (1.1) — the guaranteed number of parameters.
            check_declared_limits(function);

            // Chapter 1: R050 (1.5) — the storage-class placement clause.
            check_storage_class_position(function, function->getStorageClass(),
                                         clang::TSCS_unspecified);

            // Chapter 18: the return type is a declared type like any other.
            check_pointer_nesting(function->getReturnType(), function->getLocation());
            check_pointer_to_vla(function->getReturnType(), function->getLocation());
            check_internal_static(function->getFormalLinkage(), function->getStorageClass(),
                                  function->getLocation());

            // R042 (8.4) — a declaration must precede an external definition. main is
            // the rule's own exception.
            if (!function->isMain())
            {
                check_definition_declared(
                    function->getFormalLinkage(), function->isThisDeclarationADefinition(),
                    has_visible_declaration(function), function->getLocation());
            }

            // R088 (8.19) — a non-defining declaration belongs in a header, not here.
            check_external_declaration(function->getFormalLinkage(),
                                       function->isThisDeclarationADefinition(),
                                       function->getLocation());

            // R041 (8.5) — the half of "declared once, in one file" one unit answers.
            check_repeated_declaration(function);

            if (!function->isThisDeclarationADefinition())
            {
                return true;
            }

            // A function-try-block's body is the try statement itself, which holds the
            // handlers; every check below asks what a body does, of whatever statement it
            // is, and a constructor's initializers are read where they always were. Until
            // 2026-10-18 only a compound statement got past here, so such a definition was
            // asked nothing -- a handler running off the end of a non-void function, a read
            // before any write and main's typed handler were each reported by no rule, and
            // check_main_catch_all's branch for this shape was never reached. A coroutine's
            // body is a CoroutineBodyStmt, which a traversal enters at the statements
            // written and Clang's graph builds from them with the co_return's call on the
            // promise; it stopped here too until 2026-10-18, and the one check that reads how a
            // function leaves declines it below.
            const clang::Stmt* whole = function->getBody();
            const auto*        body  = llvm::dyn_cast_or_null<clang::CompoundStmt>(whole);
            if ((body == nullptr) && !llvm::isa_and_nonnull<clang::CXXTryStmt>(whole) &&
                !llvm::isa_and_nonnull<clang::CoroutineBodyStmt>(whole))
            {
                return true;
            }

            // R006 reads the last statement of a compound body, and asks only of C, which
            // has no function-try-block.
            if (body != nullptr)
            {
                ReturnCounter returns;
                returns.TraverseStmt(function->getBody());

                // The last statement counts as a return even when it carries a label
                // (e.g. 'done: return x;'), so unwrap any labels first.
                const clang::Stmt* last = body->body_empty() ? nullptr : body->body_back();
                while (const auto* label = llvm::dyn_cast_or_null<clang::LabelStmt>(last))
                {
                    last = label->getSubStmt();
                }
                const bool last_is_return =
                    (last != nullptr) && llvm::isa<clang::ReturnStmt>(last);

                if (returns.count > 1U || (returns.count == 1U && !last_is_return))
                {
                    reporter.report("R006", function->getLocation(), single_exit_message());
                }
            }

            check_function_body(function, whole);
            return true;
        }

        // Everything asked of a definition's body once it is one the checks can read: a
        // compound statement, a function-try-block or a coroutine. VisitFunctionDecl
        // asks it of every definition the traversal reaches, and TraverseLambdaExpr of
        // a lambda's call operator, which the traversal never reaches because the
        // closure's members are implicit code -- until 2026-10-19 a lambda's body was
        // asked only Rules 28.6.3 and 30.0.2 of all this.
        void RuleVisitor::check_function_body(clang::FunctionDecl* function,
                                              const clang::Stmt*   whole)
        {
            // R016 · MISRA C:2025 Rule 17.2 — a function must not call itself.
            // MISRA C++:2023 Rule 8.2.10 (R368) says the same, with one exception this
            // detector does not implement: a constexpr function called only within a
            // core constant expression may recurse, because it is evaluated during
            // translation and consumes no stack at run time. Deciding "only within a
            // core constant expression" needs every call site, so a constexpr function
            // is exempted outright instead — the rule is narrowed rather than made to
            // guess.
            //
            // This is the direct half. A call that returns through other functions is a
            // question about the whole program, and the whole-program phase answers it
            // from the same visitor's edges (report_indirect_recursion); a function
            // that calls itself here is not reported there again.
            const bool exempt_constexpr = is_cpp && function->isConstexpr();

            DirectCallFinder self;
            self.target = function;
            self.TraverseStmt(function->getBody());
            if (self.calls_target && !exempt_constexpr)
            {
                reporter.report(twin("R016", "R368"), function->getLocation(),
                                recursion_message());
            }

            // Chapter 2: R056 (2.6) and R057 (2.7) — a label nothing jumps to, and a
            // parameter the body never reads. Both are questions about a definition.
            check_unused_labels(function);
            check_unused_parameters(function);

            // Chapter 8: R086 (8.13) — a pointer that nothing writes through should
            // say so. Every use of a parameter or a local is inside this body, which is
            // what makes the question decidable at all.
            check_const_pointers(function);

            // R392 (C++ 10.1.1) — the same question the rule above asks, stated
            // differently by C++: references as well as pointers, and no exemption for
            // a function whose address might be taken.
            check_cpp_const_parameters(function);

            // Chapter 2: R051 (2.1) — code no path through this function reaches.
            check_unreachable_code(function);

            // Chapter 9: R089 (9.1) — an automatic object read before anything sets it.
            // Shares the reachability rule's control-flow graph, so it goes beside it.
            check_uninitialised_reads(function);

            // R478 (C++ 30.0.2) — a read and a write on one file stream with no positioning
            // call between them, on every path (rules_cpp_streams.cpp). The same graph.
            check_file_stream_direction(function);

            // R302 (C++ 0.1.1) — a value written to a local object that nothing goes on to
            // use, on every path (rules_cpp_writes.cpp). The same graph again.
            check_unnecessary_writes(function);

            // R341 (C++ 6.8.1) — an object reached outside its lifetime: after the block
            // ended it, a union member not yet begun, a reference or a pointer left on a
            // temporary, and a pointer kept past its object's scope, the last through
            // Clang's lifetime analysis over the same graph (rules_cpp_lifetime.cpp).
            check_object_lifetime(function, whole);

            // R429 (C++ 18.3.1) — main should have a handler that catches everything.
            check_main_catch_all(function);

            // R475 (C++ 28.6.3) — a reference parameter this function empties and does
            // not refill, and an object used on a path where it may have been moved from.
            check_moved_reference_parameters(function);

            // Not the body Sema writes for a defaulted special member: it moves each member
            // out of the unnamed parameter in turn, which nobody wrote.
            if (!function->isDefaulted())
            {
                check_moved_from_paths(whole);
            }

            // Chapter 9: R095 (9.7) — an automatic atomic object accessed before
            // anything initialises it.
            check_atomic_initialisation(function);

            // Chapter 22: R181/R182/R183 (22.8-22.10) — what this body does with errno,
            // which all three rules ask about together.
            check_errno_discipline(function);

            // Chapter 22: R174 (22.1) — a resource this body takes and neither releases
            // nor hands anywhere else.
            check_unreleased_resource(function);

            // Dir 4.3: R204 — assembly that the function around it does not exist to
            // encapsulate.
            check_assembly_isolation(function);

            // R018 · Rule 17.4 and R024 · Rule 17.11 — both from a control-flow graph.
            check_function_flow(function);
        }

        // R017 · MISRA C:2025 Rule 17.3 — a function must be declared before it is called.
        // Without a declaration the language invents one returning int and taking
        // unchecked arguments, so nothing compares the call against the real interface:
        // the wrong number of arguments, the wrong types and the wrong return type all
        // pass silently, and every one of them is undefined behaviour.
        //
        // **This rule was filed as undetectable for the whole of the project's life, and
        // the premise was wrong.** Calling an undeclared function is a hard error in C99
        // and later, and the register recorded that and stopped. But Clang *recovers*: it
        // builds the declaration the language would have invented, marks it implicit, and
        // carries on producing a tree — and envy-ast already analyses a unit whose parse
        // reported errors. So the construct is in the tree after all, reachable from the
        // reference that caused it.
        //
        // The declaration is not a child of the translation unit and no declaration
        // visitor ever reaches it; the *use* is what leads to it, which is why this rides
        // VisitDeclRefExpr. Reported at the use, which is the line that has to change.
        void RuleVisitor::check_implicit_function(const clang::DeclRefExpr* ref)
        {
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(ref->getDecl());
            if ((function == nullptr) || !function->isImplicit() ||
                (function->getIdentifier() == nullptr))
            {
                return;
            }

            // A compiler builtin is declared implicitly too, and writing one is not this
            // rule's subject: the implementation provides it, and relying on it is
            // Dir 1.2's question rather than 17.3's. The '__' prefix is how a builtin is
            // spelled — 'va_start' arrives here as __builtin_va_start, an atomic fence as
            // __c11_atomic_thread_fence — and it is the only thing that separates the two,
            // because a *library* name used without its header is declared implicitly as a
            // builtin as well and is a genuine breach.
            if (function->getName().starts_with("__"))
            {
                return;
            }

            reporter.report("R017", ref->getBeginLoc(),
                            implicit_function_message(function->getName()));
        }

        std::string RuleVisitor::implicit_function_message(llvm::StringRef name)
        {
            return "Nothing declares '" + name.str() +
                   "' before this call, so the language invents a declaration returning "
                   "int and checking no arguments. The call is then compared against "
                   "nothing: a wrong argument count, a wrong argument type or a wrong "
                   "return type all pass silently, and each is undefined.";
        }

        // R015 · Rule 17.1 (stdarg builtins), R019 · Rule 17.5 (array-argument sizing)
        // and R020 · Rule 17.7 (unused non-void return).
        bool RuleVisitor::VisitCallExpr(clang::CallExpr* call)
        {
            // R352 (C++ 7.0.6) — each argument passed by value is an assignment to its
            // parameter (rules_cpp_assignment.cpp). First, because several checks below
            // return early.
            check_argument_conversions(call);

            // R472 · MISRA C++:2023 Rule 28.3.1 — a callable handed to the standard
            // library as a predicate (rules_cpp_predicates.cpp). First, because most of
            // the calls it asks about return void: sort, the list operations, the waits.
            check_library_predicate(call);

            // R473 · MISRA C++:2023 Rule 28.6.1 — the argument to std::move; R476
            // (28.6.4) — an algorithm result dropped.
            check_move_argument(call);
            check_discarded_algorithm_result(call);

            // R474 · MISRA C++:2023 Rule 28.6.2 — a forwarding reference and std::forward
            // used together. Asked before the dependent-type test below, because the
            // template's own calls are what it is about.
            check_forwarding_reference_use(call);

            // R369 · MISRA C++:2023 Rule 8.2.11 — what may be passed through an ellipsis.
            check_ellipsis_arguments(call);

            // Chapter 1: R047 (1.1) — the guaranteed number of call arguments.
            check_call_limits(call);

            // Chapter 19: R132 (19.1), and MISRA C++ Rule 8.18.1 (R376) which states the
            // same thing — a slice of an array copied over an overlapping slice of the
            // same array (rules_overlap.cpp).
            check_overlapping_copy(call);

            // Dir 1.2: R202 — a compiler builtin written out.
            check_builtin_call(call);

            // Chapter 7: R079 (7.4) — a string literal passed to a parameter that
            // could modify it.
            check_string_literal_arguments(call);

            // Chapter 10: R098 (10.3) and R101 (10.6) — passing an argument is one of the
            // assigning operations both rules cover, and MISRA illustrates each of them
            // with a call rather than with an assignment.
            check_argument_essential_type(call);

            // R015 · MISRA C:2025 Rule 17.1 — va_start / va_end / va_copy expand to
            // these compiler builtins; flag the use at the macro's call site.
            const unsigned builtin = call->getBuiltinCallee();
            if (builtin == clang::Builtin::BI__builtin_va_start ||
                builtin == clang::Builtin::BI__builtin_c23_va_start ||
                builtin == clang::Builtin::BI__builtin_va_end ||
                builtin == clang::Builtin::BI__builtin_va_copy)
            {
                reporter.report(twin("R015", "R460"), call->getBeginLoc(), stdarg_message());
                return true;
            }

            // R019 · MISRA C:2025 Rule 17.5 — checked before the void test below,
            // since a function taking an array parameter usually returns void.
            check_array_arguments(call);

            // Chapter 21: R162 (21.15) and R163 (21.16) — the argument shapes of the
            // byte copy, move and compare functions — R160 (21.13), on what a character
            // classification function is handed, and R161 (21.14), on comparing a
            // string with a byte comparison.
            check_byte_function_arguments(call);

            // R165 (21.18) and R164 (21.17) - a length or a literal that does not fit
            // the object the call is given, and an array read to a terminator it does
            // not have. A call sizeof does not evaluate reads and writes nothing (the
            // review of 2026-10-16).
            if (!in_unevaluated_operand(call))
            {
                check_bounded_string_length(call);
                check_unbounded_string_copy(call);
                check_unterminated_string_read(call);
            }

            check_ctype_argument(call);
            check_compare_string_arguments(call);

            // R166/R469 (C 21.19, C++ 25.5.2) — a pointer the library hands back must be
            // held as const, and nothing may write into what it addresses.
            check_library_pointer_const(call);
            check_library_string_destination(call);

            // Chapter 22: R173 (21.26) — the timed lock and the mutex it is given, and
            // R178 (22.5) — a stream pointer handed to a byte-wise library function,
            // which is the indirect form the rule's amplification names.
            check_timed_mutex(call);
            check_file_byte_copy(call);

            // Chapter 22: R175 (22.2) — releasing storage the library never allocated —
            // and R177 (22.4) — writing to a stream that was opened for reading only.
            check_release_of_unallocated(call);
            check_write_to_read_only(call);

            // R192 (22.19) — the condition variable and mutex a wait names together.
            note_condition_wait(call);

            // Whether the call returns void cannot be answered from an uninstantiated
            // template pattern: with a dependent argument the call's own type is
            // dependent — or, inside a template, null — so isVoidType() says "no" about
            // a function that plainly returns void. That reported every such call; the
            // non-template equivalent was correctly silent, which is what made it
            // findable.
            //
            // Leaving the pattern alone costs nothing, because instantiations are
            // traversed too (shouldVisitTemplateInstantiations) and there the type is
            // resolved — the finding arrives from the instantiation, at the same
            // written location. A template nothing instantiates stays invisible, which
            // is the documented limit of variant B.
            const clang::QualType result = call->getType();
            if (result.isNull() || result->isDependentType() || result->isVoidType())
            {
                return true;
            }
            if (is_value_discarded(call) && !is_cast_to_void(call))
            {
                // MISRA C++:2023 Rule 0.1.2 applies only where the function is called
                // with function-call syntax, and excludes overloaded operators outright
                // so that they may behave as the built-in ones do — 'a + b' as a
                // statement is odd but it is not this rule's business. A
                // CXXOperatorCallExpr is a CallExpr, so without this test the C twin
                // would report every discarded operator result.
                const bool operator_call =
                    analysing_cpp() && llvm::isa<clang::CXXOperatorCallExpr>(call);
                if (!operator_call)
                {
                    reporter.report(twin("R020", "R303"), call->getBeginLoc(),
                                    unused_return_message());
                }
            }
            return true;
        }

        // R021 · MISRA C:2025 Rule 17.8 — a function parameter should not be
        // modified, whether by assignment or by increment/decrement.
        bool RuleVisitor::VisitBinaryOperator(clang::BinaryOperator* op)
        {
            if (op->isAssignmentOp() && refers_to_parameter(op->getLHS()))
            {
                reporter.report("R021", op->getLHS()->getBeginLoc(), param_message());
            }

            // Chapter 12: R044 (12.2) — shift-amount range (compound <<= / >>= are
            // BinaryOperator subclasses, so this method sees them too) — and R045
            // (12.3) — the comma operator.
            check_shift_range(op);
            check_comma_operator(op);
            check_operator_precedence(op);

            // R356 (C++ 8.0.1) — the same question with the C++ ranking table, which is
            // a different scale from Rule 12.1's.
            check_cpp_parenthesisation(op);
            check_constant_wraparound(op);

            // Chapter 13: R119 (13.4) — the value an assignment produces must not be
            // used. Compound assignment is a BinaryOperator too, so it is seen here.
            // R120 (13.5) — the right operand of && or || is evaluated conditionally,
            // so nothing persistent belongs in it.
            check_assignment_result_used(op);
            check_logical_rhs_side_effects(op);

            // Chapter 22: R180 (22.7) — the end-of-file value compared against something
            // that has been converted since the library returned it.
            check_eof_comparison(op);

            // Chapter 18: R123 (18.2) and R124 (18.3) - two pointers into different
            // objects, subtracted or ordered.
            check_pointer_pair_origin(op);

            // R117 (13.2) — the second of the three nodes that can start the check.
            if (op->isAssignmentOp())
            {
                check_evaluation_order(op);
            }

            // Chapter 18: R125 (18.4) — +, -, += and -= must not be applied to a
            // pointer — and R127 (18.6), an address stored where it outlives the object.
            check_pointer_arithmetic(op);

            // Chapter 18: R122 (18.1), and MISRA C++ Rule 8.7.1 (R372) — the same bound
            // check the subscript path makes, where the arithmetic is written out.
            check_pointer_arithmetic_bound(op);
            check_escaping_address(op);

            // R350 (C++ 7.0.4) — the operands of the bitwise and shift operators, and
            // of their compound assignment forms, must be unsigned, with a shift count
            // the left operand's written width actually has (rules_cpp_types.cpp).
            check_bitwise_operand_types(op);

            // R351 (C++ 7.0.5) — integral promotion and the usual arithmetic conversions
            // must not change an operand's signedness or type category; and R352 (C++
            // 7.0.6) — what the built-in '=' may convert (rules_cpp_assignment.cpp).
            check_arithmetic_conversions(op);
            check_assignment_conversion(op);

            // R396 (C++ 10.2.3) — the numeric value of an unscoped enumeration with no
            // fixed underlying type, used where the operator computes with it.
            check_enum_value_use(op);

            // R301 (C++ 0.0.2) — the left operand of && and || decides whether the
            // right one is evaluated at all, so C++ counts it a controlling expression.
            if (op->isLogicalOp())
            {
                // Only where the operator as a whole is *not* constant. Otherwise the
                // enclosing controlling expression is invariant too and has already been
                // reported at the statement — 'if ( false && g() )' is one defect, and
                // saying so twice in two places tells the reader nothing the first one
                // did not. This under-reports the shape where an inner operand is
                // constant and its own operator is constant with it, which is the safe
                // direction. The same holds where the whole is settled by comparisons of
                // one object between them: '( x < 0) && ( x > 9) && ( x != 4 )' is one
                // invariant condition, reported where it controls something.
                bool        whole = false;
                std::string object;
                if (!const_bool(op, whole, context) &&
                    !comparisons_fix_value(op, whole, object))
                {
                    check_cpp_invariant_operands(op->getLHS(), op->getOperatorLoc());
                }
            }

            // R413 (C++ 13.3.4) — a comparison whose answer the language does not fix.
            check_member_pointer_comparison(op);

            // R343 (C++ 6.8.3) asks the finer form of the same question, and is not a
            // twin: its destination may itself be automatic, provided it was declared
            // in an enclosing scope.
            check_cpp_escaping_address(op);

            // Chapter 19: R132 (19.1) — an assignment between two members of one union.
            check_overlapping_assignment(op);

            // Chapter 10: R096 (10.1) — an operand's essential type must suit the
            // operator — and R099 (10.4) — both operands must share a category.
            check_operand_essential_type(op);
            check_same_essential_category(op);
            check_character_arithmetic(op);
            check_composite_operand(op);

            // The compound forms too: MISRA reads 'x op= y' as 'x = x op y', and R096,
            // R097 and R099 all list the *Assign opcodes already — only this one did not,
            // which left one chapter disagreeing with itself. The VALUE passed for a
            // compound assignment is the node, because what is stored is the notional 'x
            // op y' rather than the right operand.
            if (op->isAssignmentOp())
            {
                check_assignment_essential_type(op->getLHS()->getType(), op->getLHS(),
                                                op->isCompoundAssignmentOp()
                                                    ? static_cast<const clang::Expr*>(op)
                                                    : op->getRHS(),
                                                op->getOperatorLoc());
            }

            // Chapter 7: R079 (7.4) — a string literal assigned to a pointer that
            // could modify it.
            if (op->getOpcode() == clang::BO_Assign)
            {
                check_string_literal_target(op->getLHS()->getType(), op->getRHS(),
                                            op->getOperatorLoc());
                check_string_literal_write(op->getLHS(), op->getOperatorLoc());

                // Chapter 21: R166 (21.19) — a character pointer of the library's locale
                // structure copied where it can be written through.
                check_locale_field_store(op->getLHS()->getType(), op->getRHS(),
                                         op->getOperatorLoc());
            }

            // R166 (21.19) — any assignment into characters the library owns.
            if (op->isAssignmentOp())
            {
                check_library_string_write(op->getLHS(), op->getOperatorLoc());
            }

            return true;
        }

        bool RuleVisitor::VisitUnaryOperator(clang::UnaryOperator* op)
        {
            // MISRA C++:2023 R370 (unary minus on an unsigned operand) and R371 (the
            // unary plus operator). C reaches the first through the essential type
            // model instead, so these are separate detectors rather than twins.
            check_cpp_unary_arithmetic(op);

            // R350 (C++ 7.0.4) — the operand of the bit complement must be unsigned.
            check_complement_operand_type(op);

            // R351 (C++ 7.0.5) — unary plus, minus and complement promote their operand.
            check_promoted_operand(op);

            // Dir 4.8: R208 — dereferencing a pointer to a record needs its definition.
            if (op->getOpcode() == clang::UO_Deref)
            {
                note_record_completeness(op->getSubExpr()->getType());
            }

            if (op->isIncrementDecrementOp() && refers_to_parameter(op->getSubExpr()))
            {
                reporter.report("R021", op->getSubExpr()->getBeginLoc(), param_message());
            }

            // Chapter 10: R096 (10.1) — the unary rows of the same table.
            check_operand_essential_type(op);

            // Chapter 13: R118 (13.3) — an increment or decrement must be the only
            // side effect of the expression it appears in — and R117 (13.2), for which
            // a modification is one of the three things that can start the check.
            check_increment_side_effects(op);

            // Chapter 22: R178 (22.5) — '*pf' on a stream pointer, the standard's first
            // non-compliant form.
            if (op->getOpcode() == clang::UO_Deref)
            {
                check_file_dereference(op, op->getSubExpr()->IgnoreParenImpCasts()->getType());
            }

            if (op->isIncrementDecrementOp())
            {
                check_evaluation_order(op);

                // Chapter 21: R166 (21.19) — an increment of a character the library owns.
                check_library_string_write(op->getSubExpr(), op->getOperatorLoc());
            }

            return true;
        }

        // R025 · MISRA C:2025 Rule 17.12 — a function identifier may appear only as
        // the target of a call or as the operand of '&'. Any other use makes the
        // designator decay to a function pointer (a value use) and is flagged.
        bool RuleVisitor::VisitDeclRefExpr(clang::DeclRefExpr* ref)
        {
            // Chapter 21 rides on the same node: any *use* of a forbidden Standard
            // Library identifier, whether called or merely referenced, and R172
            // (21.25) — a memory ordering weaker than sequential consistency.
            check_banned_library_function(ref);
            check_memory_order(ref);

            // R469 (C++ 25.5.2) — the address of one of the four functions whose result
            // must be held as a pointer to const. C++-only; MISRA C Rule 21.19 states
            // the const half alone.
            check_locale_function_address(ref);

            // Chapter 22: R185 (22.12) — a threading object reached other than through
            // the library functions that own it.
            check_thread_object_access(ref);

            // R017 (17.3) — a function the language invented because nothing declared it.
            check_implicit_function(ref);

            if (!llvm::isa<clang::FunctionDecl>(ref->getDecl()))
            {
                return true;
            }

            const auto parents = context.getParents(*ref);
            if (parents.empty())
            {
                return true;
            }
            const clang::DynTypedNode parent = parents[0];

            // '&f' — taking the address explicitly is permitted.
            if (const auto* unary = parent.get<clang::UnaryOperator>())
            {
                if (unary->getOpcode() == clang::UO_AddrOf)
                {
                    return true;
                }
            }

            // A value use inserts an implicit function-to-pointer decay. When that
            // decay is the callee of a call, this is an ordinary 'f(...)' and is
            // allowed; used anywhere else, the bare name is a value and is flagged.
            const auto* cast = parent.get<clang::ImplicitCastExpr>();
            if (cast != nullptr && cast->getCastKind() == clang::CK_FunctionToPointerDecay)
            {
                const auto grandparents = context.getParents(*cast);
                if (!grandparents.empty())
                {
                    const auto* call = grandparents[0].get<clang::CallExpr>();
                    if (call != nullptr && call->getCallee() == cast)
                    {
                        return true;
                    }
                }
                reporter.report("R025", ref->getBeginLoc(), bare_function_message());
            }
            return true;
        }

        // R015 · MISRA C:2025 Rule 17.1 — a declaration whose type is the <stdarg.h>
        // 'va_list' (covering locals, globals and parameters via VarDecl).
        bool RuleVisitor::VisitVarDecl(clang::VarDecl* decl)
        {
            // R343 (C++ 6.8.3) and R127 (18.6) compare the scope an object was declared
            // in against the scope of whatever an address of it is stored into, so the
            // depth is taken here — while the scope stack still describes this
            // declaration's scope.
            note_declaration_depth(decl);

            // Chapter 8: R082 (8.1) — a declaration that states no type.
            check_implicit_type(decl);

            // Directives: R202 (Dir 1.2) attributes and zero-length arrays, R208 (Dir 4.8)
            // whether this unit names a record by value or only through a pointer.
            check_language_extensions(decl);
            check_zero_length_array(decl->getType(), decl->getLocation());
            note_record_type(decl->getType(), decl->getLocation());
            check_basic_numeric_type(decl, decl->getType(), decl->getLocation());

            // Chapter 1: R047 (1.1) — the guaranteed size of one object.
            check_object_limits(decl);

            // Chapter 2: R058 (2.8) — a block-scope object nothing in its function
            // refers to.
            check_unused_local_object(decl);

            // MISRA C++:2023 R339/R340 (static storage duration) and R399 (a variable
            // of array type) — constructs C permits, so they are checked here rather
            // than twinned.
            check_cpp_static_storage(decl);

            // R401 (C++ 11.6.1) — a variable defined without a value.
            check_explicit_initializer(decl);

            // R420 (C++ 15.1.4) — an aggregate created with members nothing initializes.
            check_aggregate_object(decl);

            // R352 (C++ 7.0.6) — initializing a variable is an assignment, and so is a
            // parameter's default argument (rules_cpp_assignment.cpp).
            check_variable_conversion(decl);
            check_array_variable(decl);
            check_global_namespace_declaration(decl);
            check_internal_linkage_form(decl);
            check_volatile_use(decl);

            // R336 (C++ 6.4.3) — the initializer of a static data member defined outside its
            // class template, which is in the class's scope.
            check_dependent_base_static_initializer(decl);

            // R015 / R460 -- an object declared through a project's own alias of
            // va_list. Where the declaration writes va_list itself, check_va_list_type
            // reports it where it is written, as it does every other written use, and
            // this stands down so that one declaration is one finding. The type as
            // written rather than the declared one, because on a target whose va_list
            // is an array a parameter's declared type has decayed to a pointer and no
            // longer names it.
            const clang::TypeSourceInfo* written = decl->getTypeSourceInfo();
            if (!writes_va_list(written) &&
                is_va_list_type((written != nullptr) ? written->getType() : decl->getType()))
            {
                reporter.report(twin("R015", "R460"), decl->getLocation(), stdarg_message());
            }

            // Chapter 8: R031 (8.14 restrict), R035 (8.11 array size), R036 (8.8
            // internal-linkage static) and R037/R038 (8.16/8.17 alignment) on
            // variable declarations.
            check_declaration_restrict(decl);
            check_array_size(decl);

            // R034 (8.2) — a function type anywhere in this object's or parameter's
            // declarator: a pointer to a function, an array of them, a callback.
            check_declarator_function_types(decl);
            check_internal_static(decl->getFormalLinkage(), decl->getStorageClass(),
                                  decl->getLocation());
            check_alignment(decl);

            // Chapter 1: R050 (1.5) — a storage-class specifier written other than
            // first is among the features the Standard has announced as obsolescent.
            check_storage_class_position(decl, decl->getStorageClass(), decl->getTSCSpec());

            // Chapter 22: R186 (22.13) — a thread or synchronization object must not
            // have automatic or thread storage duration.
            check_thread_object_storage(decl);

            // Chapter 21: R166 (21.19) — a character pointer of the library's locale
            // structure given to a pointer that can write through it.
            check_locale_field_store(decl->getType(), decl->getInit(), decl->getLocation());

            // R042 (8.4) — a declaration must precede an external definition. Only a
            // file-scope object has the linkage the rule is about; a non-defining
            // declaration IS what the rule asks for, so it is not itself reported.
            //
            // A TENTATIVE definition is one or the other depending on what follows it,
            // and that is the whole of this test's difficulty. 'int32_t v;' alone
            // becomes the definition, initialised to zero, and wants a declaration
            // before it; the same line followed by 'int32_t v = 3;' is acting as that
            // declaration and is compliant. Clang answers it directly:
            // getActingDefinition names the tentative declaration that becomes the
            // definition, and returns null when a proper definition exists elsewhere.
            // Treating every tentative definition as a definition reported MISRA's own
            // compliant example.
            const bool is_tentative =
                decl->isThisDeclarationADefinition() == clang::VarDecl::TentativeDefinition;
            const bool acts_as_declaration =
                is_tentative && (decl->getActingDefinition() != decl);

            if (decl->isFileVarDecl() && !acts_as_declaration &&
                decl->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly)
            {
                check_definition_declared(decl->getFormalLinkage(), true,
                                          has_visible_declaration(decl), decl->getLocation());
            }

            // R088 (8.19) — the other side of the same coin: where that declaration
            // belongs. Block-scope 'extern' counts too, and the rule names it as the
            // worse case.
            if (decl->isThisDeclarationADefinition() == clang::VarDecl::DeclarationOnly)
            {
                check_external_declaration(decl->getFormalLinkage(), false,
                                           decl->getLocation());

                // R041 (8.5) — and the half of Rule 8.5 that one unit answers.
                check_repeated_declaration(decl);
            }

            // Chapter 18: R129 (18.8 variable-length array) on the type as *declared* —
            // a parameter written as an array has already decayed to a pointer by the
            // time getType() sees it, and the array is what that rule is about. R131
            // (18.10 pointer to one) wants the decayed type instead: 'a[ m ][ n ]' is a
            // pointer to 'a[ n ]' once adjusted, which is what the caller passes and what
            // the amplification counts as a pointer to an array.
            const auto*           parameter = llvm::dyn_cast<clang::ParmVarDecl>(decl);
            const clang::QualType declared =
                (parameter != nullptr) ? parameter->getOriginalType() : decl->getType();

            check_variable_length_array(declared, decl->getLocation());
            check_pointer_to_vla(decl->getType(), decl->getLocation());

            // R126 (18.5) wants the OTHER one, and the difference is the whole rule.
            // The nesting walk resets its run of pointers at every array declarator, so
            // reading 'int8_t ** ap[ ]' as written counts two pointers and stays silent
            // — while the parameter the compiler actually declares is 'int8_t ***',
            // which is three and is what the caller passes. That is the whole contrast:
            // the same declarator is non-compliant as a parameter and compliant as an
            // object, because only the parameter is adjusted. The object keeps the
            // declared type here, so the compliant half is untouched.
            check_pointer_nesting(decl->getType(), decl->getLocation());

            // Chapter 7: R079 (7.4) — a string literal initialising this object.
            check_string_literal_target(decl->getType(), decl->getInit(), decl->getLocation());

            // Chapter 9: the shape of the initializer (R090, R091, R093, R094).
            check_initializer(decl);

            // Chapter 10: R098 (10.3) and R101 (10.6) — the initialiser is an
            // assignment like any other.
            // No destination expression: an object's initializer reaches its type
            // directly, and a declared object is never a bit-field.
            check_assignment_essential_type(decl->getType(), nullptr, decl->getInit(),
                                            decl->getLocation());

            return true;
        }

        // R015 · MISRA C:2025 Rule 17.1 — va_arg is its own AST node.
        bool RuleVisitor::VisitVAArgExpr(clang::VAArgExpr* expr)
        {
            reporter.report(twin("R015", "R460"), expr->getBeginLoc(), stdarg_message());

            // Chapter 8: R031 (8.14) and R034 (8.2) on the type va_arg is asked for.
            check_written_type(expr->getWrittenTypeInfo(), expr->getBeginLoc());

            return true;
        }

        // R018 · MISRA C:2025 Rule 17.4 and R024 · MISRA C:2025 Rule 17.11 both
        // answer one control-flow question: how can control leave the body? Clang's
        // CFG models it. The exit block is reached by every path that returns to
        // the caller — an explicit 'return' or running off the end. A block that
        // ends in a noreturn call (abort, exit, __builtin_unreachable) also links
        // to the exit as a graph convenience, flagged by hasNoReturnElement(); it
        // does not return to the caller, so those edges are ignored.
        //
        // main is exempt from less than it used to be (2026-10-16). Rule 17.4's
        // exception is for C99 and later only, because that is where reaching the end
        // of main returns zero; under C90 the value handed to the host is undefined like
        // any other function's, so main running off its end is reported there. The
        // exception never covered the other clause -- a 'return;' with no expression in
        // main is non-compliant under every edition -- so that is reported always. A
        // C++ main is outside Rule 9.6.5 altogether, and 17.9 and 17.11 are not asked
        // of main at all.
        void RuleVisitor::check_function_flow(clang::FunctionDecl* function)
        {
            const bool is_main = function->isMain();
            if (is_main && analysing_cpp())
            {
                return;
            }
            clang::Stmt* body = function->getBody();
            if (body == nullptr)
            {
                return;
            }

            // A coroutine does not leave the way these rules read: a return statement is
            // ill-formed in one, it leaves through co_return or by running off the end, which
            // is defined where the promise has return_void, and the value its caller receives
            // is the one the promise made before the body ran. MISRA C++:2023 is written for
            // C++17, and read through this graph every block ending in a co_return ends in no
            // ReturnStmt, so every coroutine of a non-void type would be reported as running
            // off its end.
            if (llvm::isa<clang::CoroutineBodyStmt>(body))
            {
                return;
            }

            const std::unique_ptr<clang::CFG> cfg =
                clang::CFG::buildCFG(function, body, &context, clang::CFG::BuildOptions());
            if (cfg == nullptr)
            {
                return;
            }

            const std::vector<bool> reachable = reachable_blocks(*cfg);
            const clang::CFGBlock&  exit      = cfg->getExit();

            bool can_return            = false; // some path returns to the caller
            bool falls_off             = false; // some path reaches the end with no return
            bool returns_without_value = false; // some path leaves through 'return;'
            for (clang::CFGBlock::const_pred_iterator it = exit.pred_begin();
                 it != exit.pred_end(); ++it)
            {
                const clang::CFGBlock* pred = it->getReachableBlock();
                if (pred == nullptr || !reachable[pred->getBlockID()])
                {
                    continue;
                }
                if (pred->hasNoReturnElement())
                {
                    continue;
                }

                // A block that ends in a throw does not return to the caller either,
                // and Clang's graph gives it an edge to the exit all the same. MISRA
                // C++:2023 Rule 9.6.4 says so in as many words — leaving a function as
                // the result of an exception is not a return — and Rule 9.6.5 needs it
                // just as much: throwing is how an ordinary C++ function reports
                // failure, so without this a non-void function that only throws looked
                // like one that falls off its end. C has no such node, so this costs a
                // C unit nothing.
                if (ends_in_throw(*pred))
                {
                    continue;
                }

                // Nor does an exception no handler catches. A try statement whose
                // handlers do not catch everything ends in a dispatch block with an edge
                // to the exit -- or to the dispatch of the try around it -- for the
                // exception that propagates, and the block holds no statement, so it read
                // as running off the end: a non-void function whose try block throws was
                // reported by Rule 9.6.5 whenever its handlers named a type, and a
                // [[noreturn]] one by Rule 9.6.4. The dispatch is reached only by a
                // throw's edge, and what leaves through it is the exception.
                if (llvm::isa_and_nonnull<clang::CXXTryStmt>(pred->getTerminatorStmt()))
                {
                    continue;
                }

                can_return = true;

                const clang::ReturnStmt* returning = block_return(*pred);

                if (returning == nullptr)
                {
                    falls_off = true;
                }
                else if (returning->getRetValue() == nullptr)
                {
                    // A path that leaves through 'return;'. The function still ends at a
                    // return, so this is not the fall-off-the-end clause and must not
                    // borrow its wording — but the caller is handed no value either way.
                    returns_without_value = true;
                }
            }

            // R022 · Rule 17.9 and R024 · Rule 17.11 are complements over the same
            // fact: R022 catches a function declared _Noreturn that can still
            // return; R024 catches one that never returns but is not declared so.
            // The two remaining combinations are the compliant ones.
            //
            // Both apply to C11 and nothing earlier, as Rule 17.10 beside them does:
            // the specifier they are about is C11's, and a C90 or C99 program is not
            // asked to write it. Until 2026-10-17 they were asked of every C unit, and
            // R024 had told eight functions on the C99 reference builds -- three
            // embedded images and musl -- to use a keyword their language does not have.
            // MISRA C++ Rule 9.6.4, R022's twin, has no such limit.
            const bool noreturn_rules_apply = analysing_cpp() || context.getLangOpts().C11;
            if (can_return && function->isNoReturn() && !is_main && noreturn_rules_apply)
            {
                reporter.report(twin("R022", "R389"), function->getLocation(),
                                noreturn_returns_message());
            }
            // R024 is restricted to void functions: a non-void function that never
            // returns cannot be declared _Noreturn (that would trip R023), so the
            // suggestion would be contradictory. Its real defect is the return type.
            if (!can_return && !function->isNoReturn() &&
                function->getReturnType()->isVoidType() && !is_main && noreturn_rules_apply)
            {
                reporter.report("R024", function->getLocation(), noreturn_suggest_message());
            }

            // R018 — a non-void function can reach its end without a value.
            //
            // main reaching its end returns zero from C99 on, and that is the whole of
            // the rule's exception: the fall-off clause stands down for it there, and
            // under C90 it does not.
            if (is_main && context.getLangOpts().C99)
            {
                falls_off = false;
            }

            // A dependent return type is not evidence of one. 'auto f(F* p) ->
            // decltype(g(p))' is void once substituted whenever g is, and reading the
            // pattern's type answers "not void" to every such function — fmt's
            // flockfile and funlockfile were reported that way. The instantiation is
            // where the question has an answer, and it is asked there.
            //
            // Nor is a function the compiler could not build whole: Clang drops a
            // statement it cannot build, so 'return ( uint32_t *) x;' with x a float
            // leaves a body that runs off its end, and the rule would be reporting the
            // compiler's omission. The unit is a parse failure already.
            const clang::QualType returned = function->getReturnType();
            if ((falls_off || returns_without_value) && !returned->isVoidType() &&
                !returned->isDependentType() && !returned->isUndeducedType() &&
                !in_recovered_function(function))
            {
                // Two clauses, two messages. A Mandatory finding that describes the code
                // wrongly is worse than no finding at all: MISRA permits no deviation
                // against this guideline, so the sentence has to survive being read next
                // to the line it names.
                reporter.report(twin("R018", "R390"), function->getLocation(),
                                falls_off ? fallthrough_message() : valueless_return_message());
            }
        }

        // CFG blocks reachable from the entry (forward), indexed by block ID.
        std::vector<bool> RuleVisitor::reachable_blocks(const clang::CFG& cfg)
        {
            std::vector<bool>                   seen(cfg.getNumBlockIDs(), false);
            std::vector<const clang::CFGBlock*> stack;
            const clang::CFGBlock&              entry = cfg.getEntry();
            seen[entry.getBlockID()]                  = true;
            stack.push_back(&entry);

            const clang::CFGBlock* block = nullptr;
            const clang::CFGBlock* next  = nullptr;
            while (!stack.empty())
            {
                block = stack.back();
                stack.pop_back();
                for (clang::CFGBlock::const_succ_iterator it = block->succ_begin();
                     it != block->succ_end(); ++it)
                {
                    next = it->getReachableBlock();
                    if (next != nullptr && !seen[next->getBlockID()])
                    {
                        seen[next->getBlockID()] = true;
                        stack.push_back(next);
                    }
                }
            }
            return seen;
        }

        // True if the block's last statement is a return; an empty block reaches
        // the end by falling through and so is not a return.
        // Whether control leaves this block by throwing. A throw ends its block — no
        // statement in it can run afterwards — so the last statement element is the
        // whole of the question.
        bool RuleVisitor::ends_in_throw(const clang::CFGBlock& block)
        {
            for (clang::CFGBlock::const_reverse_iterator it = block.rbegin();
                 it != block.rend(); ++it)
            {
                if (const std::optional<clang::CFGStmt> stmt = (*it).getAs<clang::CFGStmt>())
                {
                    return llvm::isa<clang::CXXThrowExpr>(stmt->getStmt());
                }
            }

            return false;
        }

        // The last statement of a block, if it is a return, and null otherwise.
        //
        // Rule 17.4 has two clauses and this is where they part company. One is about
        // control running off the end of a function: a block ending in no return at all.
        // The other is about a return that carries no expression, which the C Standard
        // makes a constraint violation and which MISRA gives as its second non-compliant
        // example — and which this helper answered "yes, a return" to until
        // 2026-09-16, so a Mandatory guideline was silent on it. The construct does reach
        // the tree: Clang diagnoses it and recovers, leaving a ReturnStmt with no child,
        // and analysing a unit whose parse reported errors is what this project already
        // does for Rule 17.3.
        const clang::ReturnStmt* RuleVisitor::block_return(const clang::CFGBlock& block)
        {
            for (clang::CFGBlock::const_reverse_iterator it = block.rbegin();
                 it != block.rend(); ++it)
            {
                if (const std::optional<clang::CFGStmt> stmt = (*it).getAs<clang::CFGStmt>())
                {
                    return llvm::dyn_cast<clang::ReturnStmt>(stmt->getStmt());
                }
            }

            return nullptr;
        }

        // R019 · MISRA C:2025 Rule 17.5 — an argument passed for a parameter of
        // array type must supply at least as many elements as that type declares.
        // A parameter written 'int a[10]' decays to 'int *', but the bound survives
        // on the DecayedType and is recovered by ParmVarDecl::getOriginalType().
        // The argument's own bound is knowable only when it is itself an array, so
        // a bare pointer argument carries no size and is left alone.
        void RuleVisitor::check_array_arguments(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if (callee == nullptr)
            {
                return;
            }

            const unsigned count = std::min(call->getNumArgs(), callee->getNumParams());
            for (unsigned i = 0U; i < count; ++i)
            {
                const clang::ConstantArrayType* declared =
                    context.getAsConstantArrayType(callee->getParamDecl(i)->getOriginalType());
                if (declared == nullptr)
                {
                    continue;
                }

                const clang::Expr* argument = call->getArg(i)->IgnoreParenImpCasts();
                const clang::ConstantArrayType* supplied =
                    context.getAsConstantArrayType(argument->getType());
                if (supplied == nullptr)
                {
                    continue;
                }

                const uint64_t required = declared->getSize().getZExtValue();
                const uint64_t provided = supplied->getSize().getZExtValue();
                if (provided < required)
                {
                    reporter.report("R019", argument->getBeginLoc(),
                                    array_argument_message(provided, required));
                }
            }
        }

        // True if an expression, after stripping parens/implicit casts, refers to
        // a function parameter.
        bool RuleVisitor::refers_to_parameter(const clang::Expr* expr)
        {
            const clang::Expr* stripped = expr->IgnoreParenImpCasts();
            if (const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(stripped))
            {
                return llvm::isa<clang::ParmVarDecl>(ref->getDecl());
            }
            return false;
        }

        // True if a declared type is, or is sugared through, the <stdarg.h>
        // 'va_list' typedef. The typedef name is matched rather than its platform
        // representation, so an ordinary pointer is never mistaken for a va_list on
        // targets where va_list is itself a pointer type.
        bool RuleVisitor::is_va_list_type(clang::QualType type) const
        {
            // Walk the sugar one step at a time rather than following typedefs only.
            //
            // In C the type is written 'va_list' and is a TypedefType at the first
            // step, so looking for one directly was enough. C++ spells it
            // 'std::va_list', and because the standard header brings the name in with
            // a using-declaration, Clang wraps the typedef in another layer of sugar —
            // a layer C never produces. The old loop stopped at that wrapper and
            // answered no, so a va_list *declaration* went unreported on C++ while
            // every va_start and va_arg around it was caught. Desugaring step by step
            // is indifferent to which wrappers a language happens to add.
            clang::QualType current = type;
            while (!current.isNull())
            {
                if (const auto* typedef_type =
                        llvm::dyn_cast<clang::TypedefType>(current.getTypePtr()))
                {
                    if (typedef_type->getDecl()->getName() == "va_list")
                    {
                        return true;
                    }
                }

                const clang::QualType next = current.getSingleStepDesugaredType(context);
                if (next == current)
                {
                    break;
                }
                current = next;
            }

            return false;
        }

        namespace
        {
            // The va_list declaration a written type names at this one step, or null. A
            // typedef name, or -- in C++, where the standard header brings the name into
            // namespace std with a using-declaration -- the declaration a using-declared
            // name stands for. Only the unqualified step answers, so that 'const
            // va_list' is one use and not two.
            const clang::NamedDecl* va_list_named_by(const clang::TypeLoc& location)
            {
                const clang::NamedDecl* named = nullptr;

                if (const auto typedef_location = location.getAs<clang::TypedefTypeLoc>())
                {
                    named = typedef_location.getDecl();
                }
                else if (const auto using_location = location.getAs<clang::UsingTypeLoc>())
                {
                    const clang::UsingShadowDecl* shadow =
                        using_location.getTypePtr()->getDecl();
                    named = (shadow != nullptr)
                                ? llvm::dyn_cast_or_null<clang::TypedefNameDecl>(
                                      shadow->getTargetDecl())
                                : nullptr;
                }

                if ((named == nullptr) || !named->getDeclName().isIdentifier() ||
                    (named->getName() != "va_list"))
                {
                    return nullptr;
                }

                return named;
            }

            // Whether a written type names va_list anywhere in it -- the type itself, what
            // a pointer or an array is of, a parameter of a function type.
            class VaListWriter : public clang::RecursiveASTVisitor<VaListWriter>
            {
            public:
                bool found = false;

                bool VisitTypeLoc(clang::TypeLoc location)
                {
                    found = found || (va_list_named_by(location) != nullptr);

                    return !found;
                }
            };
        } // namespace

        bool RuleVisitor::writes_va_list(const clang::TypeSourceInfo* written)
        {
            if (written == nullptr)
            {
                return false;
            }

            VaListWriter writer;
            writer.TraverseTypeLoc(written->getTypeLoc());

            return writer.found;
        }

        // R015 · MISRA C:2025 Rule 17.1, and R460 · MISRA C++:2023 Rule 21.10.1 -- the
        // variable argument list type is one of the header's features, and none of them
        // may be used. Until 2026-10-17 the type was looked for in an object's or a
        // parameter's declaration and nowhere else, so a member of a structure, a
        // pointer to one, an array of them, a typedef, a cast and sizeof all went
        // unreported -- in both languages, the C++ detector being the same one. Every
        // place a type can be written is a TypeLoc, so that is where it is looked for.
        //
        // A use spelled inside a system header's macro is the library's own.
        void RuleVisitor::check_va_list_type(const clang::TypeLoc& location)
        {
            if ((va_list_named_by(location) == nullptr) ||
                context.getSourceManager().isInSystemMacro(location.getBeginLoc()))
            {
                return;
            }

            reporter.report(twin("R015", "R460"), location.getBeginLoc(), stdarg_message());
        }

        std::string RuleVisitor::single_exit_message()
        {
            return "This function has more than one exit point, or returns before "
                   "its end; a function should return from a single place, its last "
                   "statement.";
        }

        std::string RuleVisitor::array_argument_message(uint64_t provided, uint64_t required)
        {
            return "This argument provides " + std::to_string(provided) +
                   " element(s), but the parameter is declared to take " +
                   std::to_string(required) + "; pass an array at least that large.";
        }

        std::string RuleVisitor::unused_return_message()
        {
            return "The value returned by this non-void function call is discarded; "
                   "use it, or cast the call to void to show the result is "
                   "intentionally ignored.";
        }

        // The two standards spell the specifier differently — C writes _Noreturn, C++
        // writes the [[noreturn]] attribute — so the message names the one the reader
        // has in front of them. The requirement, and the detector, are the same.
        std::string RuleVisitor::noreturn_returns_message() const
        {
            return std::string("This function is specified ") +
                   (analysing_cpp() ? "[[noreturn]]" : "_Noreturn") +
                   " but can still return to its caller; every path must end the "
                   "program, throw, or loop forever.";
        }

        std::string RuleVisitor::valueless_return_message()
        {
            return "This non-void function returns without a value on at least one "
                   "path. The caller is handed whatever happens to be in the return "
                   "register rather than something this function computed — every "
                   "return in a function with a return type must carry an expression.";
        }

        std::string RuleVisitor::fallthrough_message()
        {
            return "This non-void function can reach the end of its body without "
                   "returning a value; every path out of it must end in a return "
                   "with a value.";
        }

        std::string RuleVisitor::noreturn_suggest_message()
        {
            return "This function never returns to its caller; declare it _Noreturn "
                   "so callers and the compiler can rely on that.";
        }

        std::string RuleVisitor::recursion_message()
        {
            return "This function calls itself; recursion is not permitted — "
                   "restructure it as an iteration.";
        }

        std::string RuleVisitor::param_message()
        {
            return "This modifies a function parameter; treat parameters as "
                   "read-only and use a local variable for a value you need to "
                   "change.";
        }

        std::string RuleVisitor::noreturn_void_message()
        {
            return "A function specified as _Noreturn must have a void return type, "
                   "since it never produces a value to return.";
        }

        std::string RuleVisitor::bare_function_message()
        {
            return "This uses a function name as a value; call the function with a "
                   "'()' argument list, or take its address explicitly with '&'.";
        }

        std::string RuleVisitor::stdarg_message()
        {
            return "This uses a <stdarg.h> variable-argument facility (va_list, "
                   "va_start, va_arg, va_end or va_copy); these facilities must not "
                   "be used.";
        }
    } // namespace detail
} // namespace envy_ast
