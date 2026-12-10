/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_init.cpp
* Description: Detectors for MISRA C:2025 chapter 9 (Initialization).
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
        // The list as the programmer wrote it. Clang hands out the semantic form,
        // which has sub-objects filled in and flattened lists nested for it.
        const clang::InitListExpr* RuleVisitor::written_form(const clang::InitListExpr* list)
        {
            if (list == nullptr)
            {
                return nullptr;
            }

            const clang::InitListExpr* syntactic = list->getSyntacticForm();

            return (syntactic != nullptr) ? syntactic : list;
        }

        // The `{ 0 }` fill, which every one of these rules allows: it says "all of
        // this object, whatever its shape, starts at zero" and needs no further braces
        // or elements.
        bool RuleVisitor::is_zero_fill(const clang::InitListExpr* list) const
        {
            const clang::InitListExpr* written = written_form(list);
            if ((written == nullptr) || (written->getNumInits() != 1U))
            {
                return false;
            }

            const clang::Expr* only = written->getInit(0U)->IgnoreParenImpCasts();
            if (llvm::isa<clang::DesignatedInitExpr>(only))
            {
                return false;
            }

            clang::Expr::EvalResult value;

            return const_int(only, value, context) && (value.Val.getInt() == 0);
        }

        // Whether a braced list was written by a system header's macro --
        // `PTHREAD_MUTEX_INITIALIZER` and its like. Its shape is the library's, not the
        // project's, though the reporter would see it at the declaration that expands
        // it: R091 counting every array sub-object made a partly filled one reachable
        // there, and the other shape rules were already reached.
        bool RuleVisitor::list_spelled_by_system_macro(const clang::InitListExpr* list) const
        {
            const clang::InitListExpr* written = written_form(list);
            if (written == nullptr)
            {
                return false;
            }

            const clang::SourceLocation brace = written->getLBraceLoc();

            return brace.isMacroID() && context.getSourceManager().isInSystemMacro(brace);
        }

        // Entry point: the rules of this chapter all concern one declaration's
        // initializer, so they are applied once, at its root.
        //
        // Rule 9.5 asks about the declarator -- whether the array states its size --
        // which the project wrote even where a library macro wrote the list, so it is
        // asked first; the rules about the list's shape are not asked of a list a
        // system header spells.
        void RuleVisitor::check_initializer(const clang::VarDecl* decl)
        {
            const auto* list = llvm::dyn_cast_or_null<clang::InitListExpr>(decl->getInit());
            if (list == nullptr)
            {
                return;
            }

            check_designated_array_size(decl, list);

            if (list_spelled_by_system_macro(list))
            {
                return;
            }

            InitialiserForms forms;

            forms.build(list);

            // Rule 9.3 applies its own '{ 0 }', which is narrower than the fill the
            // other rules allow, so it is asked before the fill ends the question.
            check_partial_array(list, forms, false);

            if (is_zero_fill(list))
            {
                return; // the permitted fill: nothing further to say about its shape
            }

            check_initializer_braces(written_form(list), forms);
            check_chained_designators(written_form(list), forms);
            check_duplicate_initializers(written_form(list), forms, false);
        }

        // A compound literal is an initializer too, and chapter 9 owns its node; chapter
        // 8 contributes the check of the type it names.
        //
        // Its list is asked what a declaration's is about its shape: Rule 9.2's braces,
        // Rule 9.3's partly filled array -- with the same '{ 0 }' of its own, asked before
        // the fill ends the question -- and Rule 9.4's value given twice. Rule 9.4 was
        // asked of it from 2026-10-16, the first review of that row having found `( struct
        // m ){ .a = 1, .a = 2 }` inside the gap it confirmed; Rules 9.2 and 9.3 followed
        // on 2026-10-17, the user's decision, a compound literal being the same
        // initializer. Rule 9.5 asks about a declarator and Rule 9.6 is not asked here.
        bool RuleVisitor::VisitCompoundLiteralExpr(clang::CompoundLiteralExpr* expr)
        {
            // Chapter 8: R031 (8.14) and R034 (8.2) on the type the literal names.
            check_written_type(expr->getTypeSourceInfo(), expr->getBeginLoc());

            const auto* list =
                llvm::dyn_cast_or_null<clang::InitListExpr>(expr->getInitializer());
            if ((list == nullptr) || list_spelled_by_system_macro(list))
            {
                return true;
            }

            InitialiserForms forms;

            forms.build(list);

            check_partial_array(list, forms, false);

            if (is_zero_fill(list))
            {
                return true;
            }

            check_initializer_braces(written_form(list), forms);
            check_duplicate_initializers(written_form(list), forms, false);

            return true;
        }

        // Both forms, related. The semantic form is walked for what it holds and where;
        // the written one for which lists were braced and which values were designated.
        void InitialiserForms::build(const clang::InitListExpr* semantic)
        {
            collect_semantic(semantic, nullptr);
            collect_written((semantic->getSyntacticForm() != nullptr)
                                ? semantic->getSyntacticForm()
                                : semantic);

            // The root is braced by definition, whatever links Clang made for it.
            static_cast<void>(braced.insert(semantic));
        }

        void InitialiserForms::collect_semantic(const clang::Expr*         expr,
                                                const clang::InitListExpr* holder)
        {
            if (expr == nullptr)
            {
                return;
            }

            const clang::Expr* value = expr->IgnoreParenImpCasts();

            // Nothing written stands behind these: a member left to the language, or the
            // part of a copied structure no designator touched.
            if (llvm::isa<clang::ImplicitValueInitExpr>(value) ||
                llvm::isa<clang::NoInitExpr>(value))
            {
                return;
            }

            static_cast<void>(present.insert(value));
            if (holder != nullptr)
            {
                parent[value] = holder;
            }

            if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(value))
            {
                for (const clang::Expr* element : list->inits())
                {
                    collect_semantic(element, list);
                }
                return;
            }

            if (const auto* update = llvm::dyn_cast<clang::DesignatedInitUpdateExpr>(value))
            {
                partly_overridden.push_back(update->getBase());
                collect_semantic(update->getBase(), holder);
                collect_semantic(update->getUpdater(), holder);
            }
        }

        void InitialiserForms::collect_written(const clang::InitListExpr* written)
        {
            if (written == nullptr)
            {
                return;
            }

            const clang::InitListExpr* semantic = written->getSemanticForm();
            static_cast<void>(braced.insert((semantic != nullptr) ? semantic : written));

            const clang::Expr* value = nullptr;

            for (const clang::Expr* element : written->inits())
            {
                value = element;

                if (const auto* designated =
                        llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(element))
                {
                    value = designated->getInit();
                    if ((value != nullptr) &&
                        !llvm::isa<clang::InitListExpr>(value->IgnoreParenImpCasts()))
                    {
                        static_cast<void>(
                            this->designated.insert(value->IgnoreParenImpCasts()));
                    }
                }

                if (value == nullptr)
                {
                    continue;
                }

                if (const auto* nested =
                        llvm::dyn_cast<clang::InitListExpr>(value->IgnoreParenImpCasts()))
                {
                    collect_written(nested);
                }
            }
        }

        // Whether everything a semantic sub-list holds was written behind a designator.
        bool InitialiserForms::designated_only(const clang::Expr* expr) const
        {
            const clang::Expr* value = expr->IgnoreParenImpCasts();

            if (llvm::isa<clang::ImplicitValueInitExpr>(value) ||
                llvm::isa<clang::NoInitExpr>(value))
            {
                return true;
            }

            if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(value))
            {
                for (const clang::Expr* element : list->inits())
                {
                    if ((element != nullptr) && !designated_only(element))
                    {
                        return false;
                    }
                }
                return true;
            }

            return designated.count(value) != 0U;
        }

        // Whether any value a written list holds, at any depth, survived into the
        // semantic form. A braced list none of whose values did was overridden whole.
        bool InitialiserForms::any_leaf_present(const clang::InitListExpr* written) const
        {
            const clang::Expr*               value      = nullptr;
            const clang::Expr*               inner      = nullptr;
            const clang::DesignatedInitExpr* designated = nullptr;
            const clang::InitListExpr*       nested     = nullptr;

            for (const clang::Expr* element : written->inits())
            {
                value      = element;
                designated = llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(element);
                if (designated != nullptr)
                {
                    value = designated->getInit();
                }

                if (value == nullptr)
                {
                    continue;
                }

                inner  = value->IgnoreParenImpCasts();
                nested = llvm::dyn_cast<clang::InitListExpr>(inner);
                if (nested != nullptr)
                {
                    if (any_leaf_present(nested))
                    {
                        return true;
                    }
                    continue;
                }

                if (present.count(inner) != 0U)
                {
                    return true;
                }
            }

            return false;
        }

        // R092 · MISRA C:2025 Rule 9.4 — no element of an object may be given a value
        // more than once in the same initializer. Designated initializers let elements be
        // listed in any order, which makes it easy to designate one member twice, or to
        // let a positional value land on one that was already designated; only the last
        // assignment survives, so a value the code plainly states is silently discarded.
        //
        // Clang has already resolved every override: the semantic form keeps the winner
        // and drops what it beat. So a value the list WROTE that the semantic form does
        // not HOLD was initialised and then overridden, and that is the finding, reported
        // at the value that was lost. Until 2026-10-16 this tracked positions itself, one
        // level deep, and gave up at the first chained designator -- which left
        // `[ 0 ].x = 1, [ 0 ].x = 2` unchecked -- and it did not know that a left-out
        // brace moves the position into a sub-object, so `{ 0, 1, 2, .z = 3 }` was a
        // duplicate it does not contain.
        //
        // Two shapes are left alone because the rule does not settle them, and the user
        // decides: one member of a union given and then ANOTHER -- the union holds one
        // member, so the first was not initialised twice, it was replaced -- and a
        // string literal partly overwritten by a designated character. A list with no
        // designator in it or above it cannot override anything, so a value missing
        // there is the excess the compiler already warns about, not this.
        void RuleVisitor::check_duplicate_initializers(const clang::InitListExpr* written,
                                                       const InitialiserForms&    forms,
                                                       bool designators_above)
        {
            if (written == nullptr)
            {
                return;
            }

            const bool         designators = designators_above || has_any_designator(written);
            const clang::Expr* element     = nullptr;
            const clang::Expr* value       = nullptr;
            const clang::Expr* inner       = nullptr;
            const clang::DesignatedInitExpr* designated = nullptr;
            const clang::InitListExpr*       nested     = nullptr;
            uint32_t                         index      = 0U;

            for (index = 0U; index < written->getNumInits(); ++index)
            {
                element    = written->getInit(index);
                value      = element;
                designated = llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(element);
                if (designated != nullptr)
                {
                    value = designated->getInit();
                }

                if (value == nullptr)
                {
                    continue;
                }

                inner  = value->IgnoreParenImpCasts();
                nested = llvm::dyn_cast<clang::InitListExpr>(inner);

                if (nested != nullptr)
                {
                    if (designators && (nested->getNumInits() != 0U) &&
                        !forms.any_leaf_present(nested) &&
                        !overrides_union_member(written, index))
                    {
                        reporter.report("R092", element->getBeginLoc(),
                                        duplicate_initializer_message());
                        continue;
                    }

                    check_duplicate_initializers(nested, forms, designators);
                    continue;
                }

                if (!designators || (forms.present.count(inner) != 0U) ||
                    llvm::isa<clang::StringLiteral>(inner) ||
                    overrides_union_member(written, index))
                {
                    continue;
                }

                reporter.report("R092", element->getBeginLoc(),
                                duplicate_initializer_message());
            }

            // Only once, from the root: a structure copied whole and then partly
            // re-initialised through a designator had some of its members given twice.
            if (!designators_above)
            {
                for (const clang::Expr* base : forms.partly_overridden)
                {
                    // `.c = "ab", .c[ 3 ] = 'x'` is the string case above, which Clang
                    // also builds this way.
                    if (!llvm::isa<clang::StringLiteral>(base->IgnoreParenImpCasts()))
                    {
                        reporter.report("R092", base->getBeginLoc(),
                                        duplicate_initializer_message());
                    }
                }
            }
        }

        // Whether a value of @p written that did not survive was displaced by a value
        // for ANOTHER member of a union rather than given twice: true when the value's
        // path names a union member -- positionally in a union's own list, or through a
        // designator -- and no later element of the same list designates exactly the
        // same path. `.u.a = 1, .u.a = 2` is still a duplicate; `.u.a = 1, .u.b = 2` is
        // the case left to the user.
        bool RuleVisitor::overrides_union_member(const clang::InitListExpr* written,
                                                 uint32_t                   index) const
        {
            const clang::InitListExpr* typed = written->getSemanticForm();
            const clang::QualType      type =
                (typed != nullptr) ? typed->getType() : written->getType();
            const clang::RecordDecl* record = type.isNull() ? nullptr : type->getAsRecordDecl();
            const clang::Expr*       element = written->getInit(index);
            const auto* designated = llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(element);

            if (designated == nullptr)
            {
                return (record != nullptr) && record->isUnion();
            }

            bool                    through_union = false;
            const clang::FieldDecl* field         = nullptr;

            for (const clang::DesignatedInitExpr::Designator& step : designated->designators())
            {
                field = step.isFieldDesignator() ? step.getFieldDecl() : nullptr;
                if ((field != nullptr) && field->getParent()->isUnion())
                {
                    through_union = true;
                }
            }

            if (!through_union)
            {
                return false;
            }

            const clang::DesignatedInitExpr*             later  = nullptr;
            const clang::DesignatedInitExpr::Designator* mine   = nullptr;
            const clang::DesignatedInitExpr::Designator* theirs = nullptr;
            uint32_t                                     next   = 0U;
            uint32_t                                     step   = 0U;
            bool                                         same   = true;

            for (next = index + 1U; next < written->getNumInits(); ++next)
            {
                later =
                    llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(written->getInit(next));
                if ((later == nullptr) || (later->size() != designated->size()))
                {
                    continue;
                }

                same = true;
                for (step = 0U; (step < designated->size()) && same; ++step)
                {
                    mine   = designated->getDesignator(step);
                    theirs = later->getDesignator(step);

                    if (mine->isFieldDesignator() != theirs->isFieldDesignator())
                    {
                        same = false;
                    }
                    else if (mine->isFieldDesignator())
                    {
                        same = (mine->getFieldDecl() == theirs->getFieldDecl());
                    }
                    else
                    {
                        same = false; // an index: not compared, so not proved the same
                    }
                }

                if (same)
                {
                    return false; // the same member given twice: a duplicate after all
                }
            }

            return true;
        }

        std::string RuleVisitor::duplicate_initializer_message()
        {
            return "This element of the object is initialized more than once in the same "
                   "initializer; only the last value survives, so the earlier one is "
                   "silently discarded.";
        }

        // R090 · MISRA C:2025 Rule 9.2 — the initializer of an aggregate or union must be
        // enclosed in braces, and so must the initializer of each sub-object. A flattened
        // list is matched to members positionally by rules few readers apply correctly, so
        // a value can land in a different member than it appears to.
        //
        // Which sub-object a value lands in is read off the semantic form: a value given
        // by position whose semantic list is one a LEFT-OUT brace implied initialises an
        // aggregate sub-object without braces. Working the target out from the value's
        // ordinal in the written list -- what this did until 2026-10-16 -- forgot that a
        // designator moves the position, so `{ .s = { 1, 2 }, 3 }` gave the 3 to s when
        // it goes to the scalar after it, and the false finding was on correct code.
        //
        // A designated value is asked the same question of the sub-object its designator
        // names: `.s = 5` gives a structure a scalar without braces, while `[ 1 ][ 1 ] =
        // 1` designates a scalar inside a sub-object, which exception 3 permits.
        //
        // One written list is one finding, reported at the first value that is missing
        // its braces; a list written `{ 0 }` is the amplification's fill and initialises
        // its sub-objects without them.
        void RuleVisitor::check_initializer_braces(const clang::InitListExpr* written,
                                                   const InitialiserForms&    forms)
        {
            if ((written == nullptr) || is_zero_fill(written))
            {
                return;
            }

            const clang::InitListExpr* typed = written->getSemanticForm();
            const clang::QualType      outer =
                (typed != nullptr) ? typed->getType() : written->getType();
            const clang::Expr*               element    = nullptr;
            const clang::Expr*               value      = nullptr;
            const clang::Expr*               inner      = nullptr;
            const clang::DesignatedInitExpr* designated = nullptr;
            const clang::InitListExpr*       nested     = nullptr;
            clang::QualType                  target;
            bool                             reported = false;
            uint32_t                         index    = 0U;

            for (index = 0U; index < written->getNumInits(); ++index)
            {
                element = written->getInit(index);
                if (element == nullptr)
                {
                    continue;
                }

                designated = llvm::dyn_cast<clang::DesignatedInitExpr>(element);
                value      = (designated != nullptr) ? designated->getInit() : element;
                if (value == nullptr)
                {
                    continue;
                }

                inner  = value->IgnoreParenImpCasts();
                nested = llvm::dyn_cast<clang::InitListExpr>(inner);

                if (nested != nullptr)
                {
                    check_initializer_braces(nested, forms);
                    continue;
                }

                if (reported)
                {
                    continue;
                }

                if (designated != nullptr)
                {
                    target = designated_type(designated, outer);
                    if (target.isNull() || !target->isAggregateType() ||
                        llvm::isa<clang::StringLiteral>(inner) ||
                        context.hasSameUnqualifiedType(inner->getType(), target))
                    {
                        continue;
                    }
                }
                else if (!in_elided_list(inner, forms))
                {
                    continue;
                }

                reporter.report("R090", element->getBeginLoc(), initializer_braces_message());
                reported = true;
            }
        }

        // Whether a value given by position was placed in a semantic list a left-out brace
        // implied -- the shape Rule 9.2 forbids.
        bool RuleVisitor::in_elided_list(const clang::Expr*      value,
                                         const InitialiserForms& forms)
        {
            const auto found = forms.parent.find(value);

            return (found != forms.parent.end()) && (forms.braced.count(found->second) == 0U);
        }

        // The type of the sub-object a designator names, worked down from the type of the
        // list it is written in. Null where a step cannot be followed.
        clang::QualType
        RuleVisitor::designated_type(const clang::DesignatedInitExpr* designated,
                                     clang::QualType                  outer) const
        {
            clang::QualType         current = outer;
            const clang::FieldDecl* field   = nullptr;
            const clang::ArrayType* array   = nullptr;

            for (const clang::DesignatedInitExpr::Designator& step : designated->designators())
            {
                if (current.isNull())
                {
                    return clang::QualType();
                }

                if (step.isFieldDesignator())
                {
                    field = step.getFieldDecl();
                    if (field == nullptr)
                    {
                        return clang::QualType();
                    }
                    current = field->getType();
                    continue;
                }

                array = context.getAsArrayType(current);
                if (array == nullptr)
                {
                    return clang::QualType();
                }
                current = array->getElementType();
            }

            return current;
        }

        // R091 · MISRA C:2025 Rule 9.3 — if any element of an array is given an explicit
        // initializer then every element must be. A partial list leaves the rest zeroed
        // by a language rule the source never states, so a deliberate zero cannot be told
        // from an element that was overlooked.
        //
        // The amplification says "array object or subobject", and that is what is walked:
        // every array the semantic form holds, a row of a matrix and an array member of a
        // structure as well as the object itself. Until 2026-10-16 only the outermost list
        // was counted, and it was counted by how many values were written rather than by
        // which elements they reached. Each exception is applied to the sub-object it
        // concerns, from what was written for that sub-object:
        //
        //   1. '{ 0 }' -- the digit, as the exception writes it. `{ 0U }`, `{ FALSE }`
        //      and `{ '\0' }` are other values that happen to be zero, and so are
        //      non-compliant; this rule accepted any of them.
        //   2. a list made only of designators: a sparse table stated element by element.
        //      A sub-object no braces were written for is asked of the values that reached
        //      it, so `{ { 0 }, [ 1 ][ 1 ] = 1 }` -- the standard's z1 -- stays compliant.
        //   3. a string literal, for an array of characters. Only for one: `const char
        //      *names[ 3 ] = { "x" };` initialises one pointer of three.
        void RuleVisitor::check_partial_array(const clang::InitListExpr* semantic,
                                              const InitialiserForms& forms, bool exempt)
        {
            if (semantic == nullptr)
            {
                return;
            }

            const clang::InitListExpr* written = semantic->getSyntacticForm();
            if (written == nullptr)
            {
                // The root's own form, or a list a left-out brace implied.
                written = (semantic->isSemanticForm() && forms.braced.count(semantic) != 0U)
                              ? written_form(semantic)
                              : nullptr;
            }

            const bool filled =
                exempt || ((written != nullptr) && (zero_digit_element(written) != nullptr));

            const auto* array = llvm::dyn_cast_or_null<clang::ConstantArrayType>(
                context.getAsArrayType(semantic->getType()));

            if (!filled && (array != nullptr))
            {
                const uint64_t     declared        = array->getSize().getZExtValue();
                const uint64_t     held            = semantic->getNumInits();
                uint64_t           explicit_count  = 0U;
                uint64_t           index           = 0U;
                const clang::Expr* first           = nullptr;
                const clang::Expr* string          = nullptr;
                const clang::Expr* element         = nullptr;
                bool               designated_only = true;

                for (index = 0U; (index < held) && (index < declared); ++index)
                {
                    element = semantic->getInit(static_cast<uint32_t>(index));
                    if ((element == nullptr) ||
                        llvm::isa<clang::ImplicitValueInitExpr>(element->IgnoreParenImpCasts()))
                    {
                        continue;
                    }

                    ++explicit_count;
                    if (first == nullptr)
                    {
                        first = element;
                    }
                    if (llvm::isa<clang::StringLiteral>(element->IgnoreParenImpCasts()))
                    {
                        string = element;
                    }
                    designated_only = designated_only && forms.designated_only(element);
                }

                const bool partial = (explicit_count != 0U) && (explicit_count < declared);
                const bool sparse =
                    (written != nullptr) ? all_designated(written) : designated_only;
                const bool characters = (explicit_count == 1U) && (string != nullptr) &&
                                        array->getElementType()->isAnyCharacterType();

                if (partial && !sparse && !characters)
                {
                    const clang::SourceLocation where =
                        (written != nullptr) ? written->getBeginLoc() : first->getBeginLoc();
                    reporter.report("R091", where, partial_array_message());
                }
            }

            const clang::Expr*                     inner  = nullptr;
            const clang::InitListExpr*             nested = nullptr;
            const clang::DesignatedInitUpdateExpr* update = nullptr;

            for (const clang::Expr* each : semantic->inits())
            {
                if (each == nullptr)
                {
                    continue;
                }

                inner  = each->IgnoreParenImpCasts();
                nested = llvm::dyn_cast<clang::InitListExpr>(inner);
                update = llvm::dyn_cast<clang::DesignatedInitUpdateExpr>(inner);
                if (nested != nullptr)
                {
                    check_partial_array(nested, forms, filled);
                }
                else if (update != nullptr)
                {
                    check_partial_array(update->getUpdater(), forms, filled);
                }
            }
        }

        // R093 · MISRA C:2025 Rule 9.5 — an array initialized with designators must state
        // its size. Otherwise the size is whatever the highest designated index happens
        // to be, which is hard to judge in a long or sparse list and changes as soon as
        // an element is added. The array is recognised as unsized from the type *as
        // written*: by the time it has an initializer the language has given it a size.
        void RuleVisitor::check_designated_array_size(const clang::VarDecl*      decl,
                                                      const clang::InitListExpr* list)
        {
            const clang::InitListExpr* written = written_form(list);
            if ((written == nullptr) || !has_any_designator(written))
            {
                return;
            }

            const clang::TypeSourceInfo* info = decl->getTypeSourceInfo();
            if (info == nullptr)
            {
                return;
            }

            if (info->getType()->isIncompleteArrayType())
            {
                reporter.report("R093", decl->getLocation(), designated_array_size_message());
            }
        }

        // R094 · MISRA C:2025 Rule 9.6 — if an initializer uses a chained designator, one
        // naming an element inside a sub-object, then every initializer in that list must
        // name its element too. Mixing the two leaves it genuinely ambiguous whether the
        // next value continues inside the sub-object or resumes at the outer level.
        //
        // The exception is a BRACED sub-object initializer given by position: it may omit
        // designators if it holds no chained designator itself and no chained designator
        // of the list reaches inside the sub-object it initialises. MISRA's own z1 --
        // `{ { 0 }, [ 1 ][ 1 ] = 1 }` -- is that shape, braced z1[ 0 ] beside a chain into
        // z1[ 1 ], and was reported until 2026-10-16. Which sub-object a braced value
        // initialises is read off the semantic form, as Rule 9.2's check does.
        void RuleVisitor::check_chained_designators(const clang::InitListExpr* written,
                                                    const InitialiserForms&    forms)
        {
            if (written == nullptr)
            {
                return;
            }

            std::vector<const clang::DesignatedInitExpr*> chains;
            const clang::Expr*                            element = nullptr;
            const clang::Expr*                            value   = nullptr;
            const clang::DesignatedInitExpr*              named   = nullptr;
            const clang::InitListExpr*                    braced  = nullptr;
            bool                                          mixed   = false;
            uint32_t                                      index   = 0U;

            for (index = 0U; index < written->getNumInits(); ++index)
            {
                named =
                    llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(written->getInit(index));
                if ((named != nullptr) && (named->size() > 1U))
                {
                    chains.push_back(named);
                }
            }

            for (index = 0U; (index < written->getNumInits()) && !chains.empty() && !mixed;
                 ++index)
            {
                element = written->getInit(index);
                if ((element == nullptr) || llvm::isa<clang::DesignatedInitExpr>(element))
                {
                    continue;
                }

                braced = llvm::dyn_cast<clang::InitListExpr>(element->IgnoreParenImpCasts());
                mixed =
                    (braced == nullptr) || !braced_value_exempt(braced, written, chains, forms);
            }

            if (mixed)
            {
                reporter.report("R094", written->getBeginLoc(), chained_designator_message());
            }

            // Sub-lists are lists in their own right, braced by position or designated.
            for (index = 0U; index < written->getNumInits(); ++index)
            {
                element = written->getInit(index);
                value   = element;
                named   = llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(element);
                if (named != nullptr)
                {
                    value = named->getInit();
                }

                if (value == nullptr)
                {
                    continue;
                }

                braced = llvm::dyn_cast<clang::InitListExpr>(value->IgnoreParenImpCasts());
                if (braced != nullptr)
                {
                    check_chained_designators(braced, forms);
                }
            }
        }

        // Rule 9.6's exception for one braced value given by position in @p written: it
        // holds no chained designator, and none of @p chains starts at the sub-object it
        // initialises. Anything that cannot be worked out is not exempted.
        bool RuleVisitor::braced_value_exempt(
            const clang::InitListExpr* braced, const clang::InitListExpr* written,
            const std::vector<const clang::DesignatedInitExpr*>& chains,
            const InitialiserForms&                              forms) const
        {
            if (has_chained_designator(braced))
            {
                return false;
            }

            const clang::InitListExpr* semantic = braced->getSemanticForm();
            if (semantic == nullptr)
            {
                semantic = braced;
            }

            const auto holder = forms.parent.find(semantic);
            if ((holder == forms.parent.end()) ||
                (written->getSemanticForm() != holder->second))
            {
                return false; // landed somewhere a left-out brace decides
            }

            const clang::InitListExpr* outer = holder->second;
            uint32_t                   slot  = 0U;
            bool                       found = false;

            while ((slot < outer->getNumInits()) && !found)
            {
                found = (outer->getInit(slot) != nullptr) &&
                        (outer->getInit(slot)->IgnoreParenImpCasts() == semantic);
                if (!found)
                {
                    ++slot;
                }
            }
            if (!found)
            {
                return false;
            }

            clang::Expr::EvalResult                      start;
            const clang::DesignatedInitExpr::Designator* first = nullptr;

            for (const clang::DesignatedInitExpr* chain : chains)
            {
                first = chain->getDesignator(0U);
                if (first == nullptr)
                {
                    return false;
                }

                if (first->isFieldDesignator())
                {
                    if ((first->getFieldDecl() == nullptr) ||
                        (first->getFieldDecl()->getFieldIndex() == slot))
                    {
                        return false;
                    }
                    continue;
                }

                if (!first->isArrayDesignator() ||
                    !const_int(chain->getArrayIndex(*first), start, context) ||
                    (start.Val.getInt().getExtValue() == static_cast<int64_t>(slot)))
                {
                    return false;
                }
            }

            return true;
        }

        // Whether a written list holds a chained designator, at any depth.
        bool RuleVisitor::has_chained_designator(const clang::InitListExpr* written)
        {
            const clang::Expr*               value  = nullptr;
            const clang::DesignatedInitExpr* named  = nullptr;
            const clang::InitListExpr*       nested = nullptr;

            for (const clang::Expr* element : written->inits())
            {
                value = element;
                named = llvm::dyn_cast_or_null<clang::DesignatedInitExpr>(element);
                if (named != nullptr)
                {
                    if (named->size() > 1U)
                    {
                        return true;
                    }
                    value = named->getInit();
                }

                if (value == nullptr)
                {
                    continue;
                }

                nested = llvm::dyn_cast<clang::InitListExpr>(value->IgnoreParenImpCasts());
                if ((nested != nullptr) && has_chained_designator(nested))
                {
                    return true;
                }
            }

            return false;
        }

        bool RuleVisitor::all_designated(const clang::InitListExpr* written)
        {
            uint32_t index = 0U;
            for (index = 0U; index < written->getNumInits(); ++index)
            {
                if (!llvm::isa<clang::DesignatedInitExpr>(written->getInit(index)))
                {
                    return false;
                }
            }

            return written->getNumInits() > 0U;
        }

        bool RuleVisitor::has_any_designator(const clang::InitListExpr* written)
        {
            uint32_t index = 0U;
            for (index = 0U; index < written->getNumInits(); ++index)
            {
                if (llvm::isa<clang::DesignatedInitExpr>(written->getInit(index)))
                {
                    return true;
                }
            }

            return false;
        }

        std::string RuleVisitor::initializer_braces_message()
        {
            return "This sub-object's initializer is not enclosed in braces; the values "
                   "are matched to members positionally by rules that are easy to "
                   "misread, so one can land in a different member than it appears to.";
        }

        std::string RuleVisitor::partial_array_message()
        {
            return "Some elements of this array are given values and the rest are left "
                   "to be zeroed by a language rule the source does not state; a "
                   "deliberate zero then cannot be told from an element that was "
                   "overlooked.";
        }

        std::string RuleVisitor::designated_array_size_message()
        {
            return "This array is initialized with designators but its size is left to "
                   "the highest index used; state the size explicitly, so adding or "
                   "removing an element cannot silently change the array's length.";
        }

        std::string RuleVisitor::chained_designator_message()
        {
            return "This initializer mixes a designator naming an element inside a "
                   "sub-object with values given by position; it is then ambiguous "
                   "whether the next value continues inside the sub-object or resumes "
                   "at the outer level.";
        }

        // R095 · MISRA C:2025 Rule 9.7 — an atomic object must be completely initialised
        // before anything accesses it. An atomic object is not simply an object of its
        // underlying type: the implementation may keep a lock or other state alongside
        // the value, and accessing one before that state exists is undefined.
        //
        // The amplification splits by storage duration, and the split is what makes a
        // core decidable. An object of *static* storage duration is exempt outright —
        // the language zero-initialises it and the standard says that is sufficient. One
        // of automatic storage duration must be initialised either in its declaration
        // with '=' or by atomic_init before any other access, and both of those are
        // written inside the function that declares it.
        //
        // Undecidable because "before" means on every path. What is decidable is the
        // case where the initialisation is *absent altogether*: an automatic atomic
        // declared without an initialiser, accessed by this function, and never handed
        // to atomic_init anywhere in it. That has certainly not been initialised before
        // the access, whatever route control took. A body that does call atomic_init on
        // the object raises nothing, even where the call sits on one path only.
        void RuleVisitor::check_atomic_initialisation(clang::FunctionDecl* function)
        {
            const clang::Stmt* body = function->getBody();
            if (body == nullptr)
            {
                return;
            }

            AtomicUseCollector collector;

            collector.TraverseStmt(const_cast<clang::Stmt*>(body));

            if (collector.candidates.empty())
            {
                return;
            }

            std::unordered_set<const clang::VarDecl*> reported;

            for (const auto& access : collector.accesses)
            {
                if ((collector.candidates.count(access.first) == 0U) ||
                    (collector.initialised.count(access.first) != 0U))
                {
                    continue;
                }

                // The first access is the one worth pointing at; a second says nothing
                // the first has not.
                if (reported.insert(access.first).second)
                {
                    reporter.report("R095", access.second->getBeginLoc(),
                                    uninitialised_atomic_message());
                }
            }
        }

        std::string RuleVisitor::uninitialised_atomic_message()
        {
            return "This accesses an atomic object with automatic storage duration that "
                   "nothing initialises. Such an object is not simply one of its underlying "
                   "type — the implementation may keep state alongside the value — so it "
                   "has to be initialised in its declaration or by atomic_init before "
                   "anything else touches it.";
        }
    } // namespace detail
} // namespace envy_ast
