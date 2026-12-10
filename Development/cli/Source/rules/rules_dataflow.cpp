/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_dataflow.cpp
* Description: The dataflow capability, and the rules that ride on it. R089/R402
*              (C 9.1, C++ 11.6.2 — an object read before anything wrote it).
*
* Comment: The second of the two flow capabilities, and a different question
*          from the first. rules_reachability.cpp asks whether a statement can
*          be reached, which is a property of the graph alone.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <clang/Analysis/Analyses/UninitializedValues.h>
#include <clang/Analysis/CFG.h>

#include "rule_visitor.hpp"

#include <unordered_set>
#include <vector>

namespace envy_ast
{
    namespace detail
    {
        /*
         *   Receives what Clang's uninitialized-values analysis finds and turns the
         *   provable part of it into a finding.
         */
        class UninitialisedReporter : public clang::UninitVariablesHandler
        {
        public:
            RuleReporter* reporter = nullptr;

            // Which guideline this run is answering. Both standards state the same
            // requirement, so the analysis is shared and the caller passes the ID that
            // belongs to the unit in hand — see the note on the C++ rule below.
            const char* rule_id = nullptr;

            // The reads the analysis proved, held back until it has finished so that
            // the cascade a read-modify-write leaves behind can be told apart -- see
            // RuleVisitor::report_uninitialised_reads.
            std::vector<std::pair<const clang::VarDecl*, const clang::Expr*>> reads;

        public:
            void handleUseOfUninitVariable(const clang::VarDecl*   variable,
                                           const clang::UninitUse& use) override
            {
                // Four of the five kinds name a path on which the read definitely sees
                // an unset object: Always on every path, Sometimes whenever a named
                // branch is taken, AfterDecl and AfterCall on the first arrival. Each is
                // a proof, and each is what this rule is about.
                //
                // Maybe is not. It is the kind Clang reports under
                // -Wconditional-uninitialized rather than -Wuninitialized, and it means
                // the analysis could not establish either answer — the reason 9.1 is
                // classified Undecidable in the first place. Reporting it would put the
                // burden of the undecidable half onto the reader as false positives, so
                // the core that is provable is taken and the rest is passed over.
                if (use.getKind() == clang::UninitUse::Maybe)
                {
                    return;
                }

                // A const reference or pointer to the object is not a read of its value;
                // Clang tracks those separately because taking the address of an object
                // in order to fill it in is exactly how an out-parameter works.
                if (use.isConstRefOrPtrUse())
                {
                    return;
                }

                const clang::Expr* user = use.getUser();
                if (user == nullptr)
                {
                    return;
                }

                reads.emplace_back(variable, user);
            }

            void handleSelfInit(const clang::VarDecl* variable) override
            {
                // 'int x = x;' reads the object in its own initialiser, which is the
                // clearest form of the breach and the one Clang reports separately.
                if (variable == nullptr)
                {
                    return;
                }

                reporter->report(rule_id, variable->getLocation(),
                                 RuleVisitor::uninitialised_message());
            }
        };

        // R089 · MISRA C:2025 Rule 9.1 — reports a read of an automatic object
        // that nothing has written yet. Reading one before anything has written to it yields an
        // indeterminate value, and on an implementation with trap representations the read
        // itself is undefined rather than merely unpredictable.
        //
        // Mandatory, and Undecidable: whether a particular path is ever taken can depend
        // on values from outside the program. What a dataflow pass settles is the part
        // that does not — a read on a path where nothing has written the object yet —
        // and that is what is reported. See the reporter above for which of Clang's
        // answers are proofs and which is a guess.
        //
        // Automatic storage only, which needs no code here: the analysis considers local
        // variables, and an object with static storage duration is zero-initialised by
        // the language, so the question does not arise for one.
        //
        // R402 · MISRA C++:2023 Rule 11.6.2 is the same requirement and shares the
        // analysis. The C++ statement is wider in ONE respect: it drops C's "with
        // automatic storage duration", and that dynamic-storage half needs to know what
        // a new-expression left behind, which no per-function graph can answer.
        //
        // It is NOT wider in the element-and-member respect, and this comment said so
        // until 2026-09-17. **Both** standards' amplifications count each array element
        // and each structure or class member as an object of its own, and both catalog
        // entries — R089's as well as R402's — say so in the description shipped in
        // every SARIF report. Clang's isTrackedVar tracks no array at all and treats a
        // record only as a whole object, so the clause is answered by
        // check_unwritten_aggregate_reads below, as far as one tree decides it: a member
        // or an element that nothing in the function writes (72.2).
        void RuleVisitor::check_uninitialised_reads(clang::FunctionDecl* function)
        {
            // The definition, and only the definition — a prototype reaches the same body
            // through getBody(), so without this the analysis would report once per
            // declaration of the function.
            if (!function->isThisDeclarationADefinition() || (function->getBody() == nullptr))
            {
                return;
            }

            // Not a dependent body. Clang's own -Wuninitialized declines these, and the
            // reason shows plainly in a template that writes a local through a lambda:
            // until the template is instantiated the closure's captures do not exist, so
            // the graph holds the read and none of the writes, and the analysis answers
            // "never set" about an object the compiler is silent on. fmt's format_float
            // carries six such reads, and each was reported as a breach of a *Mandatory*
            // guideline on correct code.
            //
            // Nothing is lost that this rule could have had. The instantiation is a
            // function in its own right, is analysed as one, and answers correctly —
            // and a template nothing instantiates is invisible to every rule here.
            if (llvm::cast<clang::DeclContext>(function)->isDependentContext())
            {
                return;
            }

            clang::AnalysisDeclContext* analysis = analysis_for(function);
            if (analysis == nullptr)
            {
                return;
            }

            const clang::CFG* graph = analysis->getCFG();
            if (graph == nullptr)
            {
                return; // a body the graph builder cannot represent
            }

            UninitialisedReporter               callback;
            clang::UninitVariablesAnalysisStats stats = {};

            callback.reporter = &reporter;
            callback.rule_id  = twin("R089", "R402");
            clang::runUninitializedVariablesAnalysis(*function, *graph, *analysis, callback,
                                                     stats);

            report_uninitialised_reads(callback.reads, callback.rule_id);

            // The half Clang's model does not have. It shares this function's graph and
            // its guards -- a definition, not a dependent body -- because it is the same
            // guideline asking the same question of an object Clang declines to track.
            check_unwritten_aggregate_reads(function, *graph);
        }

        /*
         *   The proved reads, less the cascade a read-modify-write leaves behind.
         *
         *   `s += 1;` reads s before anything set it, and that is the finding. It ALSO
         *   writes s -- with a value made from the indeterminate one, but s has been set
         *   -- and Clang's analysis does not count a compound assignment or an increment
         *   as setting anything, so every later read of s came back as a second proof,
         *   `return s;` included. The rule is about reading an object before it has been
         *   set, and by then it has been: the later report is a consequence of the first,
         *   not a second breach. Clang's own -Wuninitialized reports one read per
         *   variable for the same reason.
         *
         *   The narrower cut is taken. A read is dropped only when it comes after, in the
         *   source, a reported read of the same variable that was a read-modify-write.
         *   That can drop a genuine read on another path that merely appears later in
         *   the file -- a missed report, never a false one -- and the variable is
         *   reported regardless, at the read-modify-write.
         */
        void RuleVisitor::report_uninitialised_reads(
            std::vector<std::pair<const clang::VarDecl*, const clang::Expr*>>& reads,
            const char*                                                        rule_id)
        {
            const clang::SourceManager& sources = context.getSourceManager();

            std::stable_sort(reads.begin(), reads.end(),
                             [&sources](const auto& left, const auto& right)
                             {
                                 return sources.isBeforeInTranslationUnit(
                                     left.second->getBeginLoc(), right.second->getBeginLoc());
                             });

            std::unordered_set<const clang::VarDecl*> settled;

            for (const auto& read : reads)
            {
                if (settled.count(read.first) != 0U)
                {
                    continue;
                }

                reporter.report(rule_id, read.second->getBeginLoc(), uninitialised_message());

                if (is_read_modify_write(read.second))
                {
                    static_cast<void>(settled.insert(read.first));
                }
            }
        }

        // Whether a reference is the operand of a compound assignment or of an increment
        // or decrement -- an operation that reads the object and then sets it.
        bool RuleVisitor::is_read_modify_write(const clang::Expr* reference) const
        {
            const clang::Stmt*      node    = reference;
            const clang::Stmt*      parent  = nullptr;
            clang::DynTypedNodeList parents = context.getParents(*node);

            while (parents.size() == 1U)
            {
                parent = parents[0].get<clang::Stmt>();
                if (parent == nullptr)
                {
                    return false;
                }

                if (llvm::isa<clang::ParenExpr>(parent))
                {
                    node    = parent;
                    parents = context.getParents(*node);
                    continue;
                }

                if (const auto* compound =
                        llvm::dyn_cast<clang::CompoundAssignOperator>(parent))
                {
                    return compound->getLHS() == node;
                }

                if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(parent))
                {
                    return unary->isIncrementDecrementOp();
                }

                return false;
            }

            return false;
        }

        /*
         *   MISRA's element-and-member clause, as far as one syntax tree decides it.
         *
         *   BOTH standards' amplifications are normative and say the same thing: an
         *   array element and a structure or class member each count as an object of
         *   their own for this rule. Clang's analysis answers neither -- isTrackedVar
         *   tracks no array at all and treats a record only as a whole object -- so
         *   `p.a = 1; return p.b;` and `int32_t a[4]; return a[0];` were both silent,
         *   on a MANDATORY guideline whose catalog description asserts the clause in
         *   the SARIF descriptor of every report.
         *
         *   Only the decidable core of it is taken: an aggregate whose address never
         *   leaves and which nothing in the function treats as a whole, read through a
         *   member or an element that NOTHING in the function ever writes. There is no
         *   path on which that member was set because there is no write to it anywhere,
         *   so no value analysis and no flow analysis is involved.
         *
         *   Until 2026-10-16 any write at all disqualified the aggregate, so
         *   `p.a = 1; return p.b;` -- the clause's plainest case -- was silent. A write
         *   now counts only as what it is: the left operand of `=` reached through
         *   members, which sets that member and everything inside it. Three things keep
         *   the cut where it is provable, and each answers a shape that would otherwise
         *   be a false report on a rule nobody may deviate from:
         *
         *     - an ELEMENT step ends the path: `a[ i ] = x` sets "the array", whichever
         *       element it was, because which one is a value question;
         *     - a UNION member ends it too: the members share one object, so writing
         *       one and reading another is Rule 19.3's business, not this rule's -- the
         *       standard says as much beside 19.3, and the naive per-member reading put
         *       twenty-six false Mandatory findings on union punning in embedded code and musl;
         *     - an _Atomic member is outside the rule altogether (its amplification
         *       sends it to 9.7), and is passed over whether or not it was written.
         *
         *   Everything else that touches the object -- `memset( &s, ... )`, `init( &s )`,
         *   `s = t`, `s.n += 1`, `s.n++` -- still disqualifies it, exactly as before.
         *
         *   THE CONSTRUCTION IS AN INVERSION, and that is what makes it safe on a rule
         *   no customer may deviate from. Escapes are not enumerated: a blacklist is
         *   defeated silently by a node kind nobody considered or a later `-std=`. What
         *   is enumerated is the four link kinds a legitimate read is built from, and
         *   EVERYTHING else disqualifies the variable. Unknown therefore defaults to
         *   silence, which is the only direction this rule may fail in.
         */
        namespace
        {
            // How far a read may be from its variable. A member of a member of an
            // element is three, and past that the answer is "something else is going
            // on", which disqualifies rather than reports.
            constexpr uint32_t kChainLimit = 8U;

            // What one occurrence of the variable turned out to be.
            enum class Occurrence
            {
                Ignored,     // not a use at all -- a sizeof operand
                Read,        // an lvalue-to-rvalue conversion through members/elements
                Write,       // the left operand of `=`, reached through members/elements
                Disqualifies // anything else whatever
            };

            // The members an occurrence reached, outermost first, up to the first step
            // that ends a path: an element, or a member of a union.
            struct MemberPath
            {
                std::vector<const clang::FieldDecl*> fields;
                bool                                 ended  = false;
                bool                                 atomic = false;
            };

            // Whether one path lies inside the other -- a write to `p.hi` sets `p.hi.y`,
            // and a write to `p.hi.y` is part of what a read of `p.hi` reads.
            bool overlaps(const MemberPath& left, const MemberPath& right)
            {
                const std::size_t common = (left.fields.size() < right.fields.size())
                                               ? left.fields.size()
                                               : right.fields.size();
                std::size_t       index  = 0U;

                for (index = 0U; index < common; ++index)
                {
                    if (left.fields[index] != right.fields[index])
                    {
                        return false;
                    }
                }

                return true;
            }

            /*
             *   The variables a controlling expression in one function body reads: the
             *   condition of an if, a loop or a switch, the first operand of '?:', and an
             *   operand of '&&' or '||'. Lambda bodies included, as for the collector
             *   below.
             */
            class ControlledVariables : public clang::RecursiveASTVisitor<ControlledVariables>
            {
            public:
                std::unordered_set<const clang::VarDecl*> tested;

            public:
                bool VisitIfStmt(clang::IfStmt* statement)
                {
                    note(statement->getCond());
                    return true;
                }

                bool VisitWhileStmt(clang::WhileStmt* loop)
                {
                    note(loop->getCond());
                    return true;
                }

                bool VisitDoStmt(clang::DoStmt* loop)
                {
                    note(loop->getCond());
                    return true;
                }

                bool VisitForStmt(clang::ForStmt* loop)
                {
                    note(loop->getCond());
                    return true;
                }

                bool VisitSwitchStmt(clang::SwitchStmt* statement)
                {
                    note(statement->getCond());
                    return true;
                }

                bool VisitAbstractConditionalOperator(clang::AbstractConditionalOperator* op)
                {
                    note(op->getCond());
                    return true;
                }

                bool VisitBinaryOperator(clang::BinaryOperator* op)
                {
                    if (op->isLogicalOp())
                    {
                        note(op->getLHS());
                        note(op->getRHS());
                    }
                    return true;
                }

            private:
                // Every variable a part of a condition names.
                class Names : public clang::RecursiveASTVisitor<Names>
                {
                public:
                    std::unordered_set<const clang::VarDecl*>* into = nullptr;

                    bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                    {
                        if (const auto* variable =
                                llvm::dyn_cast<clang::VarDecl>(reference->getDecl()))
                        {
                            into->insert(variable);
                        }
                        return true;
                    }
                };

                void note(clang::Expr* part)
                {
                    Names names;

                    names.into = &tested;
                    static_cast<void>(names.TraverseStmt(part));
                }
            };

            /*
             *   Every declaration and every mention inside one function body.
             *
             *   Lambda bodies included, and that is load-bearing rather than thorough:
             *   an implicit [&] capture writes the variable with no DeclRefExpr in the
             *   capture list at all, so a traversal that stopped at the closure would
             *   miss the write and report correct code.
             */
            class AggregateCollector : public clang::RecursiveASTVisitor<AggregateCollector>
            {
            public:
                std::vector<const clang::VarDecl*>     declared;
                std::vector<const clang::DeclRefExpr*> references;

            public:
                bool VisitVarDecl(clang::VarDecl* variable)
                {
                    declared.push_back(variable);
                    return true;
                }

                bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                {
                    references.push_back(reference);
                    return true;
                }
            };

            // The statements control can actually arrive at. Without this a read in a
            // block nothing reaches is reported, which is a finding about code that
            // never executes -- and Rule 2.1 is the guideline that has something to say
            // about it.
            void collect_reachable(const clang::CFG&                       graph,
                                   std::unordered_set<const clang::Stmt*>& out)
            {
                std::vector<const clang::CFGBlock*>        pending;
                std::unordered_set<const clang::CFGBlock*> seen;
                const clang::CFGBlock*                     block  = nullptr;
                const clang::CFGBlock*                     target = nullptr;

                pending.push_back(&graph.getEntry());
                static_cast<void>(seen.insert(&graph.getEntry()));

                while (!pending.empty())
                {
                    block = pending.back();
                    pending.pop_back();

                    for (const clang::CFGElement& element : *block)
                    {
                        const std::optional<clang::CFGStmt> statement =
                            element.getAs<clang::CFGStmt>();

                        if (statement.has_value())
                        {
                            static_cast<void>(out.insert(statement->getStmt()));
                        }
                    }

                    for (const clang::CFGBlock::AdjacentBlock& next : block->succs())
                    {
                        target = next.getReachableBlock();

                        if ((target != nullptr) && seen.insert(target).second)
                        {
                            pending.push_back(target);
                        }
                    }
                }
            }

            /*
             *   Whether the declaration leaves the object indeterminate.
             *
             *   `VarDecl::hasInit()` IS USELESS IN C++ and that is the trap here: every
             *   class-type local carries a CXXConstructExpr, so a genuinely
             *   indeterminate `Plain p;` and a fully constructed `Ctor p;` answer the
             *   same. The question is therefore what that construction DOES.
             *
             *   Two spellings zero the object and must never be reported, and neither is
             *   visible from the argument count: `T v = T();` and `T v{}` are
             *   value-initialisation, which Clang marks on the node itself. The generic
             *   idiom for zeroing a template parameter is exactly that, so getting it
             *   wrong would report the correct form of the very thing this rule asks for.
             */
            bool leaves_indeterminate(const clang::VarDecl*    variable,
                                      const clang::RecordDecl* record)
            {
                const clang::Expr* init = variable->getInit();

                if (init == nullptr)
                {
                    return true; // C, and an array of scalars in either language
                }

                const auto* construct =
                    llvm::dyn_cast<clang::CXXConstructExpr>(init->IgnoreImplicit());

                if ((construct == nullptr) || (construct->getNumArgs() != 0U))
                {
                    return false; // a real initialiser
                }

                // Value-initialisation, in both of its spellings.
                //
                // The style test names the two it must refuse and NOT the one it must
                // keep: default-initialisation of a class type is CallInit, not CInit,
                // because Clang writes a constructor call for it -- so `!= CInit` was
                // every C++ candidate there is, and the detector was silent on the whole
                // language while looking correct in C. Only a fixture in each language
                // shows that.
                if (construct->requiresZeroInitialization() ||
                    llvm::isa<clang::CXXTemporaryObjectExpr>(construct) ||
                    (variable->getInitStyle() == clang::VarDecl::ListInit) ||
                    (variable->getInitStyle() == clang::VarDecl::ParenListInit))
                {
                    return false;
                }

                // Default-initialisation leaves the members indeterminate only where the
                // default constructor is trivial. Measured rather than assumed: isPOD
                // and isTrivial both answer NO for shapes that are genuinely
                // indeterminate -- a record with a private member, or one with only a
                // destructor -- so neither of them is the predicate. A default member
                // initializer makes the constructor non-trivial, which is the right
                // answer for the wrong-looking reason: such a record is partly set.
                const auto* cxx = llvm::dyn_cast_or_null<clang::CXXRecordDecl>(record);

                return (cxx != nullptr) && cxx->hasTrivialDefaultConstructor();
            }

            // Whether this local is an aggregate the language leaves indeterminate.
            bool aggregate_candidate(const clang::VarDecl* variable, clang::ASTContext& context)
            {
                // Static, extern and thread-local storage is zero-initialised by the
                // language, and a parameter is initialised by the caller. `register`
                // passes and is right to: its address cannot be taken at all.
                if (!variable->hasLocalStorage() || llvm::isa<clang::ParmVarDecl>(variable) ||
                    variable->isImplicit())
                {
                    return false;
                }

                const clang::QualType declared = variable->getType();

                if (declared.isNull() || declared->isDependentType() ||
                    declared->isVariableArrayType())
                {
                    return false;
                }

                const clang::QualType element = context.getBaseElementType(declared);

                if (element.isNull() || element->isDependentType())
                {
                    return false;
                }

                if (!element->isRecordType() && !declared->isConstantArrayType())
                {
                    return false;
                }

                // A volatile object may be written by something outside the program's
                // control; a const one with no initialiser is ill-formed in C++ and
                // pathological in C. Neither is worth a word of risk on this rule.
                if (declared.isConstQualified() || declared.isVolatileQualified() ||
                    element.isConstQualified() || element.isVolatileQualified())
                {
                    return false;
                }

                const clang::RecordDecl* record = element->getAsRecordDecl();

                if (record != nullptr)
                {
                    // The trailing `char x[1]` of the flexible-array idiom is
                    // over-indexed on purpose -- Lua and SQLite both do it -- so a record
                    // carrying one says nothing determinate about its own extent.
                    if (!record->isCompleteDefinition() || record->hasFlexibleArrayMember())
                    {
                        return false;
                    }
                }

                return leaves_indeterminate(variable, record);
            }

            /*
             *   What one mention of the variable is, walking up from it.
             *
             *   The four accepted links, and why each is exactly as narrow as it is:
             *
             *     ParenExpr                    -- `(p).a`, nothing more.
             *     ArrayToPointerDecay          -- ONLY as the base of a subscript. The
             *                                     guard is not optional: a plain `a[0]`
             *                                     contains a decay, so "a decay is an
             *                                     escape" would disqualify every array
             *                                     read and leave the detector inert.
             *                                     Anywhere else a decay is the array
             *                                     becoming a pointer somebody may write
             *                                     through.
             *     ArraySubscriptExpr as base   -- one element step. Asked of getBase()
             *                                     rather than of the first child,
             *                                     because C permits `i[a]`.
             *     MemberExpr as base           -- one member step, and ONLY where the
             *                                     member named is a non-static data
             *                                     member. MemberExpr is one node
             *                                     standing for five constructs and just
             *                                     that one reads the base: `pol.attempts`
             *                                     naming a static data member, or an
             *                                     enumerator, or a member function,
             *                                     evaluates the object as a
             *                                     discarded-value expression and reads
             *                                     nothing of it at all.
             *     LValueToRValue               -- the read. Stop.
             */
            Occurrence classify(const clang::DeclRefExpr* reference, clang::ASTContext& context,
                                bool& stepped, MemberPath& path)
            {
                const clang::Stmt*      node  = reference;
                const clang::ValueDecl* named = nullptr;
                const clang::FieldDecl* field = nullptr;
                uint32_t                depth = 0U;

                // A mention inside sizeof or alignof evaluates nothing, so it is neither
                // a read nor an escape.
                if (reference->isNonOdrUse() == clang::NOUR_Unevaluated)
                {
                    return Occurrence::Ignored;
                }

                // Reached through a closure. An implicit capture writes the object with
                // nothing written in the capture list, so this is the only signal there
                // is that something outside this chain may have set it.
                if (reference->refersToEnclosingVariableOrCapture())
                {
                    return Occurrence::Disqualifies;
                }

                while (depth < kChainLimit)
                {
                    ++depth;

                    const clang::DynTypedNodeList parents = context.getParents(*node);

                    if (parents.size() != 1U)
                    {
                        return Occurrence::Disqualifies;
                    }

                    const clang::Stmt* parent = parents[0].get<clang::Stmt>();

                    if (parent == nullptr)
                    {
                        return Occurrence::Disqualifies;
                    }

                    if (llvm::isa<clang::ParenExpr>(parent))
                    {
                        node = parent;
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent))
                    {
                        if (cast->getCastKind() == clang::CK_LValueToRValue)
                        {
                            path.atomic =
                                path.atomic || cast->getSubExpr()->getType()->isAtomicType();
                            return Occurrence::Read;
                        }

                        if (cast->getCastKind() != clang::CK_ArrayToPointerDecay)
                        {
                            return Occurrence::Disqualifies;
                        }

                        const clang::DynTypedNodeList above = context.getParents(*cast);

                        if (above.size() != 1U)
                        {
                            return Occurrence::Disqualifies;
                        }

                        const auto* subscript = above[0].get<clang::ArraySubscriptExpr>();

                        if ((subscript == nullptr) || (subscript->getBase() != cast))
                        {
                            return Occurrence::Disqualifies;
                        }

                        node = cast;
                        continue;
                    }

                    if (const auto* subscript =
                            llvm::dyn_cast<clang::ArraySubscriptExpr>(parent))
                    {
                        if (subscript->getBase() != node)
                        {
                            return Occurrence::Disqualifies;
                        }

                        stepped    = true;
                        path.ended = true; // which element is a value question
                        node       = parent;
                        continue;
                    }

                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent))
                    {
                        if (member->getBase() != node)
                        {
                            return Occurrence::Disqualifies;
                        }

                        named = member->getMemberDecl();

                        if (!llvm::isa<clang::FieldDecl>(named) &&
                            !llvm::isa<clang::IndirectFieldDecl>(named))
                        {
                            return Occurrence::Disqualifies;
                        }

                        field = llvm::dyn_cast<clang::FieldDecl>(named);

                        if ((field == nullptr) || field->getParent()->isUnion())
                        {
                            path.ended = true; // the members of a union are one object
                        }
                        else if (!path.ended)
                        {
                            path.fields.push_back(field);
                        }

                        path.atomic = path.atomic || member->getType()->isAtomicType();

                        stepped = true;
                        node    = parent;
                        continue;
                    }

                    // The one write that is understood: `=`, with this chain as its whole
                    // left operand. A whole object assigned is not a member step, and
                    // stays an escape.
                    if (const auto* assignment = llvm::dyn_cast<clang::BinaryOperator>(parent))
                    {
                        if ((assignment->getOpcode() == clang::BO_Assign) &&
                            (assignment->getLHS() == node) && stepped)
                        {
                            return Occurrence::Write;
                        }
                    }

                    return Occurrence::Disqualifies;
                }

                return Occurrence::Disqualifies;
            }
        } // namespace

        void RuleVisitor::check_unwritten_aggregate_reads(clang::FunctionDecl* function,
                                                          const clang::CFG&    graph)
        {
            AggregateCollector collector;

            static_cast<void>(collector.TraverseStmt(function->getBody()));

            if (collector.declared.empty() || collector.references.empty())
            {
                return;
            }

            std::unordered_set<const clang::Stmt*> reachable;
            ControlledVariables                    controlled;

            collect_reachable(graph, reachable);
            static_cast<void>(controlled.TraverseStmt(function->getBody()));

            bool                    refused = false;
            bool                    stepped = false;
            MemberPath              path;
            Occurrence              occurrence = Occurrence::Ignored;
            std::vector<MemberPath> writes;
            std::vector<std::pair<const clang::DeclRefExpr*, MemberPath>> reads;
            const clang::DeclRefExpr*                                     unset   = nullptr;
            bool                                                          written = false;

            for (const clang::VarDecl* variable : collector.declared)
            {
                if (!aggregate_candidate(variable, context))
                {
                    continue;
                }

                refused = false;
                writes.clear();
                reads.clear();

                for (const clang::DeclRefExpr* reference : collector.references)
                {
                    if (reference->getDecl() != variable)
                    {
                        continue;
                    }

                    stepped    = false;
                    path       = MemberPath();
                    occurrence = classify(reference, context, stepped, path);

                    if (occurrence == Occurrence::Disqualifies)
                    {
                        refused = true;
                        break;
                    }

                    if (occurrence == Occurrence::Write)
                    {
                        writes.push_back(path);
                        continue;
                    }

                    // A read of the whole object is Clang's own analysis to report, and
                    // it already does -- `struct pair q = p;` is a finding today. The
                    // step count is what keeps the two disjoint by construction rather
                    // than by hope, so that this adds the gap and not a duplicate. An
                    // _Atomic member is Rule 9.7's, and is not read here at all.
                    if ((occurrence == Occurrence::Read) && stepped && !path.atomic &&
                        (reachable.count(reference) != 0U))
                    {
                        reads.emplace_back(reference, path);
                    }
                }

                // A member never written, beside members that are, may be read only where
                // a member that is written says it is safe to: 't.has = false; if (
                // t.has) { use( t.v ); }' never reads t.v, and a tag, a flag or an
                // accessor macro testing one is the ordinary way to write that. Where any
                // condition in the function reads the aggregate, whether such a read runs
                // is a question about values, and nothing is said -- a Mandatory finding
                // has no deviation to fall back on. An aggregate nothing writes at all is
                // asked as before: its condition is the first unset read.
                if (refused || (!writes.empty() && (controlled.tested.count(variable) != 0U)))
                {
                    continue;
                }

                unset = nullptr;
                for (const auto& read : reads)
                {
                    written =
                        std::any_of(writes.begin(), writes.end(), [&read](const MemberPath& w)
                                    { return overlaps(w, read.second); });

                    if (!written)
                    {
                        unset = read.first;
                        break;
                    }
                }

                if (unset != nullptr)
                {
                    reporter.report(twin("R089", "R402"), unset->getBeginLoc(),
                                    writes.empty() ? unwritten_aggregate_message()
                                                   : unwritten_member_message());
                }
            }
        }

        std::string RuleVisitor::unwritten_aggregate_message()
        {
            return "This reads a member or an element of a local aggregate that nothing in "
                   "this function ever writes to and whose address never leaves it, so the "
                   "value is indeterminate on every path that gets here. Each member and "
                   "each element counts as an object of its own for this rule, so setting a "
                   "different one elsewhere would not answer for this read either.";
        }

        std::string RuleVisitor::unwritten_member_message()
        {
            return "This reads a member or an element of a local aggregate that nothing in "
                   "this function ever writes to: other members are set, this one never "
                   "is, and the aggregate's address never leaves the function, so the "
                   "value is indeterminate on every path that gets here. Each member and "
                   "each element counts as an object of its own for this rule.";
        }

        std::string RuleVisitor::uninitialised_message()
        {
            return "This reads an object with automatic storage duration on a path where "
                   "nothing has set it yet, so the value is indeterminate — and where the "
                   "type has a trap representation, reading it is undefined rather than "
                   "merely unpredictable.";
        }
    } // namespace detail
} // namespace envy_ast
