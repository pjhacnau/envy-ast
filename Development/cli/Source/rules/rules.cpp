/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules.cpp
* Description: The rule-evaluation entry point, the RuleVisitor constructor, and
*              the helpers shared across more than one MISRA chapter.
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

#include "rules.hpp"

#include <string>

#include "essential_type.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        RuleVisitor::RuleVisitor(clang::ASTContext& context, Violations& out,
                                 const Catalog& catalog, const MacroFacts& macros,
                                 clang::Preprocessor&        preprocessor,
                                 const DirectiveDiagnostics& diagnostics)
            : context(context), is_cpp(context.getLangOpts().CPlusPlus),
              reporter(context.getSourceManager(), out, catalog,
                       context.getLangOpts().CPlusPlus ? RuleLanguage::CPlusPlus
                                                       : RuleLanguage::C,
                       context.getLangOpts()),
              macros(macros), diagnostics(diagnostics), preprocessor(preprocessor)
        {
        }

        // Whether a function -- or the block or lambda a local belongs to -- is one the
        // compiler could not build whole. Rules 17.4, 2.7 and 2.8's block-scope half,
        // and their MISRA C++ twins, answer from what such a function LACKS, and stand
        // down on it.
        bool RuleVisitor::in_recovered_function(const clang::Decl* scope) const
        {
            return built_with_errors(diagnostics, context.getSourceManager(), scope);
        }

        // R001 · MISRA C:2025 Rule 15.6 — a control-flow body must be a braced block.
        bool RuleVisitor::is_compound(const clang::Stmt* statement)
        {
            return statement != nullptr && llvm::isa<clang::CompoundStmt>(statement);
        }

        std::string RuleVisitor::brace_message(const char* keyword)
        {
            const std::string kw = keyword;
            if (kw == "else")
            {
                return "The body of this 'else' clause must be enclosed in braces.";
            }
            if (kw == "if" || kw == "switch")
            {
                return "The body of this '" + kw + "' statement must be enclosed in braces.";
            }
            return "The body of this '" + kw + "' loop must be enclosed in braces.";
        }

        // Nearest CompoundStmt that encloses a statement. Used by R004 (goto scope,
        // chapter 15) and R009 (switch label scope, chapter 16).
        const clang::CompoundStmt* RuleVisitor::enclosing_block(const clang::Stmt* statement)
        {
            if (statement == nullptr)
            {
                return nullptr;
            }
            auto parents = context.getParents(*statement);
            while (!parents.empty())
            {
                const clang::DynTypedNode node = parents[0];
                if (const clang::CompoundStmt* block = node.get<clang::CompoundStmt>())
                {
                    return block;
                }
                parents = context.getParents(node);
            }
            return nullptr;
        }

        // True if `node` is lexically inside `block`.
        bool RuleVisitor::block_contains(const clang::CompoundStmt* block,
                                         const clang::Stmt*         node)
        {
            auto parents = context.getParents(*node);
            while (!parents.empty())
            {
                const clang::DynTypedNode dyn = parents[0];
                if (dyn.get<clang::CompoundStmt>() == block)
                {
                    return true;
                }
                parents = context.getParents(dyn);
            }
            return false;
        }

        // Is the value this expression produces thrown away rather than consumed?
        // True in a value-discarding position: a statement in a block, the body of a
        // case/default/label/if/loop (never its condition), the initialising or
        // updating clause of a for statement, or the left operand of a comma.
        // Positions that consume the value — an assignment's right operand, an
        // initializer, an argument, a return, a condition, an explicit cast — are
        // deliberately excluded, so a used value is never mistaken for a discarded
        // one. Excluding the cast is what leaves '(void) f ()' exempt from R020.
        //
        // Three constructs pass their own value straight through, so what holds them
        // decides: parentheses, the comma operator (which yields its right operand
        // and always discards its left), and the conditional operator (which yields
        // whichever branch it took). An implicit conversion is transparent for the
        // same reason.
        //
        // Shared by R020 (17.7 — a discarded return value) and R119 (13.4 — an
        // assignment whose value is used), which ask this of different nodes.
        //
        // Note that a cast to void counts as discarding, because it is. Rule 17.7's
        // "or cast the call to void" is that rule's own exception and is applied at
        // its call site, not smuggled in here — otherwise Rule 13.4 would report an
        // assignment the author had already voided explicitly.
        bool RuleVisitor::is_value_discarded(const clang::Expr* expr) const
        {
            const auto parents = context.getParents(*expr);
            if (parents.empty())
            {
                return false;
            }
            const clang::DynTypedNode parent = parents[0];

            if (parent.get<clang::CompoundStmt>() != nullptr)
            {
                return true;
            }
            if (const auto* sc = parent.get<clang::SwitchCase>())
            {
                return sc->getSubStmt() == expr;
            }
            if (const auto* labelled = parent.get<clang::LabelStmt>())
            {
                return labelled->getSubStmt() == expr;
            }
            if (const auto* branch = parent.get<clang::IfStmt>())
            {
                return branch->getThen() == expr || branch->getElse() == expr;
            }
            if (const auto* loop = parent.get<clang::ForStmt>())
            {
                return loop->getBody() == expr || loop->getInc() == expr ||
                       loop->getInit() == expr;
            }
            if (const auto* loop = parent.get<clang::WhileStmt>())
            {
                return loop->getBody() == expr;
            }
            if (const auto* loop = parent.get<clang::DoStmt>())
            {
                return loop->getBody() == expr;
            }

            // C++ only, and found by a fixture rather than by reasoning: the body of a
            // range-based for is a statement context exactly as a legacy loop's body
            // is, but it is a node no C rule ever sees, so the list above had no case
            // for it and every expression statement written as an unbraced range-for
            // body looked like an expression whose value was wanted. R377 (8.18.2)
            // reported a plain assignment because of it.
            //
            // The lesson generalises past this one node: every helper that decides
            // something by enumerating statement kinds has to be re-read against the
            // kinds C++ adds. AttributedStmt is here for the same reason — it wraps a
            // statement without changing what it is.
            if (const auto* loop = parent.get<clang::CXXForRangeStmt>())
            {
                return loop->getBody() == expr;
            }
            if (const auto* attributed = parent.get<clang::AttributedStmt>())
            {
                return attributed->getSubStmt() == expr;
            }

            if (const auto* parens = parent.get<clang::ParenExpr>())
            {
                return is_value_discarded(parens);
            }
            if (const auto* full = parent.get<clang::FullExpr>())
            {
                // ExprWithCleanups (and ConstantExpr) wrap an expression without
                // changing its value — Clang inserts one whenever a temporary in the
                // expression needs cleaning up, so a plain statement can sit under one.
                return is_value_discarded(full);
            }
            if (const auto* cast = parent.get<clang::CastExpr>())
            {
                // A cast to void is how C says the value is not wanted, and an
                // implicit conversion just hands it on — either way what holds the
                // cast decides. Any other explicit cast is asked for its value.
                if (cast->getCastKind() == clang::CK_ToVoid ||
                    llvm::isa<clang::ImplicitCastExpr>(cast))
                {
                    return is_value_discarded(cast);
                }

                return false;
            }
            if (const auto* choice = parent.get<clang::ConditionalOperator>())
            {
                return choice->getCond() != expr && is_value_discarded(choice);
            }
            if (const auto* comma = parent.get<clang::BinaryOperator>())
            {
                if (comma->getOpcode() != clang::BO_Comma)
                {
                    return false;
                }

                return comma->getLHS() == expr || is_value_discarded(comma);
            }

            return false;
        }

        // Rule 17.7's own exception: a result cast to void was considered and
        // deliberately not wanted, which is the accepted way of saying so in C.
        bool RuleVisitor::is_cast_to_void(const clang::Expr* expr) const
        {
            const auto parents = context.getParents(*expr);
            if (parents.empty())
            {
                return false;
            }

            const auto* cast = parents[0].get<clang::CastExpr>();

            return cast != nullptr && cast->getCastKind() == clang::CK_ToVoid;
        }

        // Deferred to the essential type model rather than answered here. This used to
        // ask `isBooleanType()` and check for a comparison, a logical operator or a `!`
        // itself -- the same three cases, but a second opinion held in a second place,
        // which is how the bit-field width defect happened in chapter 10. It also meant
        // a project's own Boolean typedef could be known to the model and unknown here,
        // so 14.4 would report `if (flag)` on a type the rest of the tool agreed was a
        // truth value.
        bool RuleVisitor::is_essentially_boolean(const clang::Expr* expr) const
        {
            return essential_category_of(expr, context) == EssentialCategory::Boolean;
        }

        // The one syntactic parent of a node, or null where there is not exactly one.
        // Clang's parent map can return several for a node reachable by more than one
        // route; the rules that walk outwards want the unambiguous case only.
        const clang::Stmt* RuleVisitor::single_parent(const clang::Stmt* node) const
        {
            const auto parents = context.getParents(*node);
            if (parents.size() != 1U)
            {
                return nullptr;
            }

            return parents[0].get<clang::Stmt>();
        }

        // The control-flow graph for one function, and the one place it is configured.
        //
        // One manager for the whole unit rather than one per function: it caches the
        // graph it builds, and a fresh manager throws that away. The build options have
        // to be set before the first graph is built, which is why creating the manager
        // and configuring it are the same act — whichever flow rule runs first would
        // otherwise fix the options for every rule after it, and the analyses do not all
        // want the same thing from a bare graph.
        //
        // The always-add list is what Clang's own -Wuninitialized sets: the dataflow pass
        // asks what has happened to a value at a read, and with the default options a
        // read is not an element of the graph at all, so the pass sees nothing and
        // reports nothing. Clang sets the same list on the context it then gives to the
        // reachability analysis, so one graph serving both is its arrangement too.
        //
        // A C++ unit's graph carries more, for MISRA C++ Rule 6.8.1's use of Clang's
        // lifetime analysis (R341, rules_cpp_lifetime.cpp): the end of each automatic
        // object's lifetime as an element (AddLifetime -- without it that analysis
        // reports nothing at all), and the calls, member accesses, temporaries and
        // constructions through which a pointer or a view takes a loan, as elements of
        // their own -- without them 'sv = s' is no element and a view of a block's
        // string is never followed out of the block. The list is narrower than
        // setAllAlwaysAdd, which moved where Rule 0.0.1 reports four statements of the
        // suite. With it every finding of every other flow rule -- Rules 0.0.1, 0.1.1,
        // 11.6.2 and 30.0.2 -- was measured unchanged, place and message alike, on the
        // ten reference builds, the 375 C++ fixtures of the suite and envy-ast's own 70
        // units. A C unit's graph is exactly what it was.
        clang::AnalysisDeclContext* RuleVisitor::analysis_for(clang::FunctionDecl* function)
        {
            if (!analysis_contexts)
            {
                analysis_contexts =
                    std::make_unique<clang::AnalysisDeclContextManager>(context);

                analysis_contexts->getCFGBuildOptions()
                    .setAlwaysAdd(clang::Stmt::BinaryOperatorClass)
                    .setAlwaysAdd(clang::Stmt::CompoundAssignOperatorClass)
                    .setAlwaysAdd(clang::Stmt::DeclRefExprClass)
                    .setAlwaysAdd(clang::Stmt::ImplicitCastExprClass)
                    .setAlwaysAdd(clang::Stmt::UnaryOperatorClass)
                    .setAlwaysAdd(clang::Stmt::CStyleCastExprClass)
                    .setAlwaysAdd(clang::Stmt::AttributedStmtClass);

                if (is_cpp)
                {
                    analysis_contexts->getCFGBuildOptions().AddLifetime = true;
                    analysis_contexts->getCFGBuildOptions()
                        .setAlwaysAdd(clang::Stmt::CXXOperatorCallExprClass)
                        .setAlwaysAdd(clang::Stmt::CXXMemberCallExprClass)
                        .setAlwaysAdd(clang::Stmt::CallExprClass)
                        .setAlwaysAdd(clang::Stmt::MaterializeTemporaryExprClass)
                        .setAlwaysAdd(clang::Stmt::CXXConstructExprClass)
                        .setAlwaysAdd(clang::Stmt::CXXFunctionalCastExprClass)
                        .setAlwaysAdd(clang::Stmt::CXXBindTemporaryExprClass)
                        .setAlwaysAdd(clang::Stmt::ExprWithCleanupsClass)
                        .setAlwaysAdd(clang::Stmt::MemberExprClass)
                        .setAlwaysAdd(clang::Stmt::ParenExprClass);
                }
            }

            return analysis_contexts->getContext(function);
        }
    } // namespace detail

    namespace
    {
        // Which phase this thread is in. A raw pointer to a literal: nothing is
        // allocated, so reading it from a fault handler is safe.
        thread_local const char* analysis_phase = nullptr;

    } // namespace

    void set_analysis_phase(const char* name)
    {
        analysis_phase = name;
    }

    const char* current_analysis_phase()
    {
        return analysis_phase;
    }

    void run_rules(clang::ASTContext& context, Violations& out, const Catalog& catalog,
                   const MacroFacts& macros, clang::Preprocessor& preprocessor,
                   const DirectiveDiagnostics& diagnostics)
    {
        detail::RuleVisitor visitor(context, out, catalog, macros, preprocessor, diagnostics);

        set_analysis_phase("the AST traversal");
        visitor.TraverseDecl(context.getTranslationUnitDecl());

        set_analysis_phase("the whole-unit checks");

        // Chapter 22's threading lifecycle rules are answered over the whole unit — an
        // object initialised in one function and used in another is the ordinary case,
        // and 22.19's own example spreads one condition variable across two of them.
        visitor.check_thread_object_lifecycle();

        // R302 (MISRA C++:2023 Rule 0.1.1) — a template's findings, once every
        // instantiation this unit made of it has been asked.
        visitor.report_unnecessary_write_patterns();

        // Dir 4.8: R208 — records this unit only ever points to.
        visitor.check_opaque_types();

        // R458 (MISRA C++:2023 Rule 21.6.4) — whether both forms of the global operator
        // delete were defined, which is a question about the unit rather than any node.
        visitor.check_global_delete_pair();
    }

    // The one seam a project's own Boolean typedef changes; everything downstream is
    // the essential type model asking a different question of the same types.
    void set_boolean_type(const std::string& name)
    {
        detail::set_boolean_type_name(name);
    }
} // namespace envy_ast
