/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_overlap.cpp
* Description: Detectors for MISRA C:2025 chapter 19 (Overlapping storage) — the
*              rules about objects that share the same memory.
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
#include "system_rules.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R132 · MISRA C:2025 Rule 19.1 — an object must not be assigned or copied to an
        // object that overlaps it. Where two objects share storage, an assignment
        // between them is undefined: the language gives no order in which the bytes move,
        // so part of the source may already have been overwritten when it is read.
        //
        // Undecidable in general — whether two objects overlap depends on addresses the
        // tree does not hold — but one shape settles itself and it is the standard's own
        // example: two *different members of the same union object*, which overlap by
        // the definition of a union. The two sides are matched by the object each member
        // is taken from, so 'u.j = u.i' and 'p->j = p->i' are both seen.
        //
        // Exception 1 is about two objects that overlap EXACTLY and have compatible
        // types. The same member on both sides is that case and is never reported. Two
        // different members can be that case too -- 'u.a = u.b' with both an int32_t --
        // and in C they are not reported either; nor are two elements of array members
        // that occupy different bytes, 'u.a[ 1 ] = u.b[ 0 ]' over two int16_t[ 4 ], which
        // do not overlap at all. Until 2026-10-16 both were reported. **C++ keeps them**:
        // Rule 8.18.1's amplification names any copy from one member of a union to a
        // different one, with no exception, so R376 reports what it always has.
        // Exception 2 needs no code, since memmove is a call rather than an assignment.
        // Builds the finding for an overlapping memcpy.
        std::string RuleVisitor::overlapping_copy_message(int64_t bytes, int64_t apart)
        {
            return "this copies " + std::to_string(bytes) +
                   " bytes between two ranges of one object that are only " +
                   std::to_string(apart) +
                   " bytes apart, so they overlap. memcpy fixes no order on the bytes it "
                   "moves, which means an element can be overwritten before it has been "
                   "read and the result is undefined. memmove is defined for exactly this "
                   "case and is the replacement.";
        }

        // The same, where the two ranges are one range.
        std::string RuleVisitor::identical_copy_message(int64_t bytes)
        {
            return "this copies " + std::to_string(bytes) +
                   " bytes from a range of an object onto that same range. memcpy is "
                   "undefined whenever its two ranges overlap, and two equal ranges overlap "
                   "completely; the exception for an exact overlap is an assignment's, not "
                   "memcpy's. memmove is defined here, or the copy can simply go.";
        }

        void RuleVisitor::check_overlapping_assignment(clang::BinaryOperator* op)
        {
            if (op->getOpcode() != clang::BO_Assign)
            {
                return;
            }

            const clang::MemberExpr* target = union_member_of(op->getLHS());
            const clang::MemberExpr* source = union_member_of(op->getRHS());

            if ((target == nullptr) || (source == nullptr))
            {
                return;
            }

            if (target->getMemberDecl() == source->getMemberDecl())
            {
                return; // exactly the same object: the exception's own case
            }

            if (target->getMemberDecl()->getDeclContext() !=
                source->getMemberDecl()->getDeclContext())
            {
                return; // members of two different unions overlap only by accident
            }

            if (!same_object(target->getBase(), source->getBase()))
            {
                return; // two different union objects of the same type
            }

            // C's exception 1, and the bytes the two sides really occupy -- see the note
            // above. Where an element index is not a constant, or a member is a
            // bit-field, the ranges cannot be told and the assignment is reported as it
            // always was.
            int64_t target_offset = 0;
            int64_t target_size   = 0;
            int64_t source_offset = 0;
            int64_t source_size   = 0;

            if (!analysing_cpp() &&
                union_access_range(op->getLHS(), target_offset, target_size) &&
                union_access_range(op->getRHS(), source_offset, source_size))
            {
                if (((target_offset + target_size) <= source_offset) ||
                    ((source_offset + source_size) <= target_offset))
                {
                    return; // disjoint bytes: nothing overlaps
                }

                const clang::QualType written =
                    op->getLHS()->IgnoreParenCasts()->getType().getUnqualifiedType();
                const clang::QualType read =
                    op->getRHS()->IgnoreParenCasts()->getType().getUnqualifiedType();

                if ((target_offset == source_offset) && (target_size == source_size) &&
                    context.typesAreCompatible(written, read))
                {
                    return; // exception 1: an exact overlap of compatible types
                }
            }

            // MISRA C++ Rule 8.18.1 names this as the first of its two shapes, and is
            // Mandatory in both standards.
            reporter.report(twin("R132", "R376"), op->getOperatorLoc(),
                            overlapping_assignment_message(target->getMemberDecl()->getName(),
                                                           source->getMemberDecl()->getName()));
        }

        // The object a pointer argument addresses, and how far into it, in bytes.
        //
        // Only the forms a copy is actually written in: the array's own name, '&a[ K ]',
        // and 'a + K' — with K a constant, because an offset nobody can compute settles
        // nothing. A container's operator[] counts too, since the standard's own example
        // is written with std::array.
        //
        // 'known' says whether the offset could be computed at all. Two arguments naming
        // one object with an unknown offset are not evidence of overlap and not evidence
        // against it, so nothing is claimed about them.
        RuleVisitor::SliceOrigin RuleVisitor::slice_origin_of(const clang::Expr* argument)
        {
            SliceOrigin origin;

            const clang::Expr* written =
                (argument != nullptr) ? argument->IgnoreParenCasts() : nullptr;
            if (written == nullptr)
            {
                return origin;
            }

            // 'a + K' on an array or pointer.
            const auto* sum = llvm::dyn_cast<clang::BinaryOperator>(written);
            if ((sum != nullptr) && (sum->getOpcode() == clang::BO_Add))
            {
                const std::optional<llvm::APSInt> index = const_value(sum->getRHS(), context);

                // The left operand's own type has to be asked for with a null check, not
                // only its pointee. Inside an uninstantiated template Clang leaves some
                // expressions with no type at all and QualType's operator-> dereferences
                // null — a known trap, met here on glaze's
                // templates the first time reporting scope let a detector reach them.
                const clang::QualType addressed = sum->getLHS()->getType();
                if (addressed.isNull())
                {
                    return origin;
                }

                const clang::QualType element = addressed->getPointeeType();

                if (index.has_value() && !element.isNull() && !element->isIncompleteType())
                {
                    origin.object = sum->getLHS()->IgnoreParenCasts();
                    origin.offset = index->getExtValue() * type_size_bytes(element, context);
                    origin.known  = true;
                }

                return origin;
            }

            // '&a[ K ]', in either spelling.
            const auto* address = llvm::dyn_cast<clang::UnaryOperator>(written);
            if ((address != nullptr) && (address->getOpcode() == clang::UO_AddrOf))
            {
                const clang::Expr* target = address->getSubExpr()->IgnoreParenCasts();
                const clang::Expr* base   = nullptr;
                const clang::Expr* index  = nullptr;

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(target))
                {
                    base  = element->getBase();
                    index = element->getIdx();
                }
                else if (const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(target))
                {
                    if ((call->getOperator() == clang::OO_Subscript) &&
                        (call->getNumArgs() == 2U))
                    {
                        base  = call->getArg(0U);
                        index = call->getArg(1U);
                    }
                }

                if ((base == nullptr) || (index == nullptr))
                {
                    return origin;
                }

                const std::optional<llvm::APSInt> value   = const_value(index, context);
                const clang::QualType             element = target->getType();

                if (value.has_value() && !element.isNull() && !element->isIncompleteType())
                {
                    origin.object = base->IgnoreParenCasts();
                    origin.offset = value->getExtValue() * type_size_bytes(element, context);
                    origin.known  = true;
                }

                return origin;
            }

            // The object's own name, which decays to its first element.
            origin.object = written;
            origin.offset = 0;
            origin.known  = true;

            return origin;
        }

        // R132 · MISRA C:2025 Rule 19.1 and R376 · MISRA C++:2023 Rule 8.18.1, second
        // shape — a slice of an array copied over an overlapping slice of the same array.
        //
        // Both standards say this, and say it the same way. C states the rule generally
        // and excepts memmove by name; C++ amplifies it into exactly two shapes, of which
        // this is the second and the union assignment above is the first. So one detector
        // reports whichever ID the unit's language calls for.
        //
        // memcpy is undefined on overlapping ranges because nothing fixes the order the
        // bytes move in, so an element can be overwritten before it has been read.
        // memmove is defined precisely there and is the compliant answer — which is why
        // it is not merely unreported but is the thing to suggest.
        //
        // Undecidable in general: two pointers overlap or not depending on values nobody
        // can see. What is decided here is the case where both arguments name one object
        // at constant offsets and the length is constant — which is the shape the
        // standard's own example takes, and the shape a person writes when moving
        // elements along by one.
        void RuleVisitor::check_overlapping_copy(clang::CallExpr* call)
        {
            const clang::FunctionDecl* callee = call->getDirectCallee();
            if ((callee == nullptr) || (callee->getIdentifier() == nullptr) ||
                (call->getNumArgs() != 3U))
            {
                return;
            }

            const llvm::StringRef name = callee->getName();
            if ((name != "memcpy") && (name != "wmemcpy"))
            {
                return;
            }

            if (!is_standard_library_function(callee))
            {
                return; // a project's own function of that name is not this one
            }

            const SliceOrigin target = slice_origin_of(call->getArg(0U));
            const SliceOrigin source = slice_origin_of(call->getArg(1U));

            if (!target.known || !source.known || !same_object(target.object, source.object))
            {
                return;
            }

            const std::optional<llvm::APSInt> length = const_value(call->getArg(2U), context);
            if (!length.has_value() || (length->getExtValue() <= 0))
            {
                return;
            }

            const int64_t bytes = length->getExtValue();
            const int64_t first = std::min(target.offset, source.offset);
            const int64_t later = std::max(target.offset, source.offset);

            if (later >= (first + bytes))
            {
                return; // the two ranges are disjoint, whichever way round they are
            }

            // Two equal ranges overlap completely. Exception 1 permits an exact overlap
            // for an ASSIGNMENT only, and exception 2 names memmove as the one copying
            // function allowed it -- until 2026-10-16 this returned here, citing
            // exception 1, and 'memcpy( a, a, sizeof a )' went unreported in both
            // languages.
            if (target.offset == source.offset)
            {
                reporter.report(twin("R132", "R376"), call->getExprLoc(),
                                identical_copy_message(bytes));
                return;
            }

            reporter.report(twin("R132", "R376"), call->getExprLoc(),
                            overlapping_copy_message(bytes, later - first));
        }

        // The union member an expression reads or writes, or nullptr where it touches
        // no union at all.
        //
        // A conversion does not make the overlap go away — the standard's own example
        // assigns a 16-bit member to a 32-bit one — so explicit casts are stepped over
        // as well as implicit ones, and an element of an array member is the member.
        //
        // An element of a POINTER member is not: 'u.p[ 1 ] = u.q[ 0 ]' writes through
        // the two pointers into whatever they address, and copies nothing between the
        // union's members. Until 2026-10-16 the walk stepped through either kind of
        // subscript and reported it, in both languages.
        const clang::MemberExpr* RuleVisitor::union_member_of(const clang::Expr* expr)
        {
            const clang::Expr* written = expr;

            for (;;)
            {
                written = written->IgnoreParenCasts();

                const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(written);
                if (element == nullptr)
                {
                    break;
                }

                written = element->getBase();
                if (!written->IgnoreParenCasts()->getType()->isArrayType())
                {
                    return nullptr;
                }
            }

            const auto* member = llvm::dyn_cast<clang::MemberExpr>(written);
            if (member == nullptr)
            {
                return nullptr;
            }

            const auto* record = llvm::dyn_cast_or_null<clang::RecordDecl>(
                member->getMemberDecl()->getDeclContext());

            return ((record != nullptr) && record->isUnion()) ? member : nullptr;
        }

        // Whether two expressions denote the same object, judged by how they are
        // written. Clang's own folding-set profile answers that: two expressions with
        // the same profile are structurally identical, so 'u' matches 'u' and 'p->x'
        // matches 'p->x', while anything spelled differently is left alone.
        //
        // Spelled the same is not evaluated the same where evaluating has an effect:
        // two calls to 'get_buf()' may return two buffers, and two reads of a volatile
        // may differ. Such an expression is never the same object as another -- which
        // cost a false positive on 'memcpy( get_buf() + 1, get_buf(), 8U )'.
        bool RuleVisitor::same_object(const clang::Expr* first, const clang::Expr* second) const
        {
            if ((first == nullptr) || (second == nullptr))
            {
                return false;
            }

            const clang::Expr* left_written  = first->IgnoreParenImpCasts();
            const clang::Expr* right_written = second->IgnoreParenImpCasts();

            if (left_written->HasSideEffects(context) || right_written->HasSideEffects(context))
            {
                return false;
            }

            llvm::FoldingSetNodeID left;
            llvm::FoldingSetNodeID right;

            left_written->Profile(left, context, true);
            right_written->Profile(right, context, true);

            return left == right;
        }

        // The bytes one side of a union assignment occupies, counted from the start of
        // the union: where its member starts -- every member of a union starts at its
        // beginning -- plus the offset of each element it selects from an array member,
        // and as many bytes as its type has. False where that cannot be told: an index
        // that is not a constant, a bit-field, or a type with no size.
        bool RuleVisitor::union_access_range(const clang::Expr* expr, int64_t& offset,
                                             int64_t& size) const
        {
            const clang::Expr*               written = expr->IgnoreParenCasts();
            const clang::Expr*               current = written;
            const clang::ArraySubscriptExpr* element = nullptr;
            std::optional<llvm::APSInt>      index;
            int64_t                          step  = 0;
            uint32_t                         depth = 0U;

            offset = 0;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current);
                if (element == nullptr)
                {
                    break;
                }

                index = const_value(element->getIdx(), context);
                step  = type_size_bytes(element->getType(), context);
                if (!index.has_value() || (step <= 0))
                {
                    return false;
                }

                offset += index->getExtValue() * step;
                current = element->getBase()->IgnoreParenCasts();
            }

            const auto* member = llvm::dyn_cast<clang::MemberExpr>(current);
            const auto* field  = (member != nullptr)
                                     ? llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl())
                                     : nullptr;
            if ((field == nullptr) || field->isBitField())
            {
                return false;
            }

            size = type_size_bytes(written->getType(), context);

            return size > 0;
        }

        std::string RuleVisitor::overlapping_assignment_message(llvm::StringRef target,
                                                                llvm::StringRef source)
        {
            return "'" + target.str() + "' and '" + source.str() +
                   "' are members of the same union, so they share storage and this "
                   "assignment copies an object onto itself. The order the bytes move in "
                   "is not defined; read the member into a separate object first.";
        }

        // R133 · MISRA C:2025 Rule 19.2 — unions should not be used. Writing one member
        // and reading another produces a value that is unspecified or
        // implementation-defined depending on the members' relative widths, and nothing
        // in the language records which member currently holds a valid value: the
        // discipline that makes a union safe has to be maintained entirely by hand.
        //
        // The definition is reported rather than every object of the type, so one union
        // is one finding — at the place it would have to be changed.
        //
        // **A union the project does not define is the exception, and the keyword is
        // then what is reported** (check_union_keyword). The rule is about the keyword,
        // and 'union vendor_val v;' writes it as plainly as a definition does -- but
        // where the definition is a system header's, or nowhere in the program, there is
        // no definition of the project's to report, and until 2026-10-16 such a use went
        // unreported wherever it was written. A free-standing forward declaration,
        // 'union handle;', is one such use; a union the program defines keeps its one
        // finding at the definition, however often and in however many units its name is
        // written. A unit sees only its own definitions, so it reports the keyword for a
        // union it does not define, and the whole-program phase withdraws those for a
        // union another unit defines (withdraw_defined_union_keywords).
        void RuleVisitor::check_union_declared(const clang::RecordDecl* decl)
        {
            if (!decl->isUnion())
            {
                return;
            }

            if (decl->isThisDeclarationADefinition())
            {
                reporter.report(twin("R133", "R407"), decl->getLocation(), union_message());
                return;
            }

            if (decl->isFreeStanding() && !union_defined_here(decl) && !decl->isImplicit() &&
                decl->getLocation().isValid())
            {
                report_written_type(twin("R133", "R407"), decl->getBeginLoc(),
                                    union_keyword_message(union_name_of(decl)));
            }
        }

        // The union keyword written to name a union -- in a declaration, a cast, sizeof,
        // a parameter -- where the union is not one this unit's own code defines, nor, by
        // the time the whole program has been read, any other unit's. One that is
        // defined was reported at its definition, and a second finding at every place
        // its name is written would bury that one: musl writes 'union ldshape' 48 times,
        // and Lua's 'cast_u' macro would turn one definition into 250 findings. A typedef
        // name written without the keyword is not the keyword, and C++'s plain 'U v;' is
        // not either.
        //
        // Reported where the keyword is spelled, so a project macro that writes it is
        // one finding at the macro, and a system macro's is none.
        void RuleVisitor::check_union_keyword(const clang::TypeLoc& location)
        {
            const clang::TagTypeLoc tag = location.getAs<clang::TagTypeLoc>();
            if (tag.isNull() || tag.isDefinition())
            {
                return;
            }

            const auto* type = llvm::dyn_cast<clang::TagType>(tag.getTypePtr());
            if ((type == nullptr) ||
                (type->getKeyword() != clang::ElaboratedTypeKeyword::Union))
            {
                return;
            }

            const clang::SourceLocation keyword = tag.getElaboratedKeywordLoc();
            const auto* decl = llvm::dyn_cast_or_null<clang::RecordDecl>(tag.getDecl());

            if (keyword.isInvalid() || (decl == nullptr) || union_defined_here(decl))
            {
                return;
            }

            report_written_type(twin("R133", "R407"), keyword,
                                union_keyword_message(union_name_of(decl)));
        }

        // The name a union keyword finding gives the union, spelled as the whole-program
        // phase records the union's definition: qualified in C++, where two namespaces
        // may each hold one, and as written in C, where nothing qualifies a name.
        std::string RuleVisitor::union_name_of(const clang::RecordDecl* decl) const
        {
            return analysing_cpp() ? decl->getQualifiedNameAsString() : decl->getNameAsString();
        }

        // Whether this unit's own code -- anything but a system header -- defines the
        // union, wherever in the unit the definition is. Another unit of the program
        // may define it instead; the whole-program phase withdraws what one unit cannot
        // see (withdraw_defined_union_keywords).
        bool RuleVisitor::union_defined_here(const clang::RecordDecl* decl) const
        {
            const clang::RecordDecl* definition = decl->getDefinition();
            if (definition == nullptr)
            {
                return false;
            }

            const clang::SourceManager& sources = context.getSourceManager();

            return !sources.isInSystemHeader(
                sources.getExpansionLoc(definition->getLocation()));
        }

        std::string RuleVisitor::union_message()
        {
            return "This declares a union. Which member currently holds a valid value is "
                   "not recorded anywhere, and reading a member other than the one last "
                   "written gives a value that is unspecified or implementation-defined — "
                   "a structure with an explicit tag says the same thing safely.";
        }

        std::string RuleVisitor::union_keyword_message(const std::string& name)
        {
            return envy_ast::union_keyword_message(name);
        }

        bool UnionAccessFinder::VisitMemberExpr(clang::MemberExpr* member)
        {
            const clang::VarDecl* object = union_object_of(member);

            if (object != nullptr)
            {
                reads.emplace_back(object, member);
            }

            return true;
        }

        // Taking an address hands the object to anything that receives the pointer, so
        // nothing can be claimed about it afterwards — and an address into one of its
        // members serves just as well, which is why the whole chain is followed. An
        // increment or a decrement both reads and writes, and the write is what matters.
        bool UnionAccessFinder::VisitUnaryOperator(clang::UnaryOperator* op)
        {
            const clang::FieldDecl* member = nullptr;
            const clang::VarDecl*   object = nullptr;

            if (op->getOpcode() == clang::UO_AddrOf)
            {
                object = union_target_of(op->getSubExpr(), member);
                if (object == nullptr)
                {
                    object = named_union_object(op->getSubExpr());
                }

                if (object != nullptr)
                {
                    escaped.insert(object);
                }

                return true;
            }

            if (op->isIncrementDecrementOp())
            {
                object = union_target_of(op->getSubExpr(), member);
                if (object != nullptr)
                {
                    written.insert(object);
                }
            }

            return true;
        }

        // A plain assignment's left operand is written rather than read, so the chain of
        // accesses naming it is not descended into — only whatever a subscript on that
        // chain computes, which really is read. Every other assigning operator reads its
        // left operand as well and is left to the ordinary traversal.
        //
        // **This is where the first run was wrong**, and it was wrong on every
        // register-programming line of a firmware tree: 'reg.bits.FIELD = ENABLED;' writes
        // *through* 'bits' and does not read it, but the inner access was being visited
        // and counted as a read of the member the previous line had not written.
        bool UnionAccessFinder::TraverseBinaryOperator(clang::BinaryOperator* op)
        {
            const clang::FieldDecl* member = nullptr;
            const clang::VarDecl*   object = nullptr;

            if (op->isAssignmentOp())
            {
                object = union_target_of(op->getLHS(), member);
                if (object == nullptr)
                {
                    object = named_union_object(op->getLHS());
                }

                if (object != nullptr)
                {
                    written.insert(object);
                }
            }

            if ((object == nullptr) || (op->getOpcode() != clang::BO_Assign))
            {
                return clang::RecursiveASTVisitor<UnionAccessFinder>::TraverseBinaryOperator(
                    op);
            }

            traverse_subscript_indices(op->getLHS());

            return TraverseStmt(op->getRHS());
        }

        // The indices of any subscripts on an lvalue's access chain. Those are ordinary
        // expressions and are read, even though the chain that encloses them is written.
        void UnionAccessFinder::traverse_subscript_indices(clang::Expr* lvalue)
        {
            clang::Expr* current = lvalue;
            uint32_t     depth   = 0U;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                current = current->IgnoreParenCasts();

                if (auto* access = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    current = access->getBase();
                    continue;
                }

                if (auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                {
                    TraverseStmt(element->getIdx());
                    current = element->getBase();
                    continue;
                }

                break;
            }
        }

        // The union object a member access is taken from, or nullptr where the expression
        // does not name one this block owns outright.
        //
        // Two restrictions carry the soundness of the whole rule. Only a member written
        // as 'u.m' on a *named* object is followed, never one reached through a pointer —
        // a pointer may address an object written anywhere. And only an object with
        // automatic storage duration counts: a static or file-scope union can be written
        // by any function in the program, so what this block last saw proves nothing
        // about what it holds now.
        const clang::VarDecl* union_object_of(const clang::Expr* expr)
        {
            const auto* member = llvm::dyn_cast<clang::MemberExpr>(expr->IgnoreParenCasts());
            if ((member == nullptr) || member->isArrow())
            {
                return nullptr;
            }

            const auto* record = llvm::dyn_cast_or_null<clang::RecordDecl>(
                member->getMemberDecl()->getDeclContext());
            if ((record == nullptr) || !record->isUnion())
            {
                return nullptr;
            }

            return named_union_object(member->getBase());
        }

        // The union object an lvalue writes into, and which of its members, by following
        // the chain of member accesses and subscripts down to the object itself. Writing
        // 'reg.bits.FIELD' writes *through* 'bits', so 'bits' becomes the member holding a
        // value — and reading the union afterwards through anything else is what the rule
        // prohibits. Whether every sub-object of 'bits' was set is Rule 9.1's question,
        // not this one's.
        //
        // The chain is followed through '.' and through the elements of an ARRAY member
        // only. 'u.p[ 1 ] = x' and 'u.p->m = x' write through the pointer u.p into
        // whatever it addresses and set no member of the union -- the same distinction
        // Rule 19.1's walk draws. Until 2026-10-16 both made 'p' the member last written,
        // so a read of another member after them was reported.
        const clang::VarDecl* union_target_of(const clang::Expr*       lvalue,
                                              const clang::FieldDecl*& member)
        {
            const clang::Expr*    current = lvalue;
            const clang::VarDecl* object  = nullptr;
            const clang::Expr*    base    = nullptr;
            uint32_t              depth   = 0U;

            member = nullptr;

            for (depth = 0U; depth < ACCESS_CHAIN_LIMIT; ++depth)
            {
                current = current->IgnoreParenCasts();
                object  = union_object_of(current);

                if (object != nullptr)
                {
                    const auto* access = llvm::cast<clang::MemberExpr>(current);
                    member = llvm::dyn_cast<clang::FieldDecl>(access->getMemberDecl());

                    return (member != nullptr) ? object : nullptr;
                }

                if (const auto* access = llvm::dyn_cast<clang::MemberExpr>(current))
                {
                    if (access->isArrow())
                    {
                        return nullptr;
                    }
                    current = access->getBase();
                    continue;
                }

                if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(current))
                {
                    base = element->getBase();
                    if (!base->IgnoreParenCasts()->getType()->isArrayType())
                    {
                        return nullptr;
                    }
                    current = base;
                    continue;
                }

                break;
            }

            return nullptr;
        }

        // The same, for an expression that names the union object itself rather than one
        // of its members.
        const clang::VarDecl* named_union_object(const clang::Expr* expr)
        {
            const auto* reference =
                llvm::dyn_cast<clang::DeclRefExpr>(expr->IgnoreParenCasts());
            if (reference == nullptr)
            {
                return nullptr;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
            if ((variable == nullptr) || !variable->hasLocalStorage() ||
                !variable->getType()->isUnionType())
            {
                return nullptr;
            }

            return variable;
        }

        // R134 · MISRA C:2025 Rule 19.3 — a union member must not be read unless that same
        // member was the one most recently written. Reading a different member
        // reinterprets the bytes that are there: the value is implementation-defined at
        // best, and need not be a valid representation of the type being read at all.
        //
        // Undecidable in general, because which member last held a value depends on the
        // path control took and on every function that can reach the object. What one
        // block settles is the case where it owns the object and can see the whole of its
        // recent history: a union with automatic storage duration, written through one
        // member by a statement of this block, and then read through another. That is the
        // classic type-punning defect and it needs no analysis at all.
        //
        // Everything the block cannot pin down removes the object from consideration
        // rather than being guessed at — an address taken (after which any function may
        // write it), a write in any form other than a plain assignment this block makes
        // itself, and an assignment to the union as a whole.
        //
        // Reading through a character array member is exempt: that is byte-wise access to
        // the representation, which the guideline permits.
        void RuleVisitor::check_union_member_read(const clang::CompoundStmt* block)
        {
            std::unordered_map<const clang::VarDecl*, const clang::FieldDecl*> written;
            std::unordered_set<const clang::VarDecl*>                          escaped;
            UnionAccessFinder                                                  finder;
            const clang::FieldDecl*                                            member = nullptr;
            const clang::VarDecl*                                              target = nullptr;

            for (const clang::Stmt* statement : block->body())
            {
                if (statement == nullptr)
                {
                    continue;
                }

                finder.reads.clear();
                finder.written.clear();
                finder.escaped.clear();
                finder.TraverseStmt(const_cast<clang::Stmt*>(statement));

                // A statement that also writes the object says nothing about which came
                // first, so it raises nothing — the same reading order Rule 21.20 uses.
                for (const auto& read : finder.reads)
                {
                    const auto seen = written.find(read.first);

                    if ((seen == written.end()) || (escaped.count(read.first) != 0U) ||
                        (finder.written.count(read.first) != 0U) ||
                        (seen->second == read.second->getMemberDecl()))
                    {
                        continue;
                    }

                    if (is_byte_access_member(read.second->getMemberDecl()))
                    {
                        continue;
                    }

                    reporter.report(
                        "R134", read.second->getMemberLoc(),
                        union_member_read_message(read.second->getMemberDecl()->getName(),
                                                  seen->second->getName()));
                }

                for (const clang::VarDecl* gone : finder.escaped)
                {
                    escaped.insert(gone);
                    written.erase(gone);
                }

                // What this statement establishes: a plain 'u.m = ...' that the block
                // makes unconditionally, or a declaration with an initialiser. Any other
                // way the object was written leaves its state unknown.
                member = nullptr;
                target = assigned_union_member_of(statement, member);

                if (target == nullptr)
                {
                    target = initialised_union_member_of(statement, member);
                }

                if ((target != nullptr) && (escaped.count(target) == 0U))
                {
                    written[target] = member;
                    continue;
                }

                for (const clang::VarDecl* touched : finder.written)
                {
                    written.erase(touched);
                }
            }
        }

        // The member a statement writes, where the statement is exactly a plain assignment
        // to one member of a named union object. Anything else — a compound assignment, an
        // increment, a write inside a sub-statement — is not something the block can order
        // against what follows.
        const clang::VarDecl*
        RuleVisitor::assigned_union_member_of(const clang::Stmt*       statement,
                                              const clang::FieldDecl*& member)
        {
            const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
            if (expression == nullptr)
            {
                return nullptr;
            }

            const auto* op =
                llvm::dyn_cast<clang::BinaryOperator>(expression->IgnoreParenCasts());
            if ((op == nullptr) || (op->getOpcode() != clang::BO_Assign))
            {
                return nullptr;
            }

            return union_target_of(op->getLHS(), member);
        }

        // The member a declaration's initialiser sets. Clang records it directly:
        // whichever member an initializer list initialises — named by a designator or
        // simply the first — is what getInitializedFieldInUnion answers with.
        const clang::VarDecl*
        RuleVisitor::initialised_union_member_of(const clang::Stmt*       statement,
                                                 const clang::FieldDecl*& member)
        {
            const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement);
            if ((declaration == nullptr) || !declaration->isSingleDecl())
            {
                return nullptr;
            }

            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration->getSingleDecl());
            if ((variable == nullptr) || !variable->hasLocalStorage() ||
                !variable->getType()->isUnionType() || (variable->getInit() == nullptr))
            {
                return nullptr;
            }

            const auto* list =
                llvm::dyn_cast<clang::InitListExpr>(variable->getInit()->IgnoreParenImpCasts());
            if (list == nullptr)
            {
                return nullptr; // initialised from another union: the member is not stated
            }

            member = list->getInitializedFieldInUnion();

            return (member != nullptr) ? variable : nullptr;
        }

        // Whether a member is an array of character type, which the guideline exempts:
        // reading one is byte-wise access to the representation rather than a claim about
        // what value the union holds.
        bool RuleVisitor::is_byte_access_member(const clang::ValueDecl* member)
        {
            const auto* array = member->getType()->getAsArrayTypeUnsafe();

            return (array != nullptr) && array->getElementType()->isCharType();
        }

        std::string RuleVisitor::union_member_read_message(llvm::StringRef read,
                                                           llvm::StringRef held)
        {
            return "This reads union member '" + read.str() + "', but '" + held.str() +
                   "' is the member the same block last wrote. Reading a different member "
                   "reinterprets the bytes that are there, which gives a value that is "
                   "implementation-defined at best and need not be a valid representation "
                   "of the type at all.";
        }
    } // namespace detail

    std::string union_keyword_message(const std::string& name)
    {
        return "This writes the union keyword for '" + name +
               "', a union the program's own sources never define: its definition is a "
               "system header's, or there is none. Using the union carries the same hazard "
               "as defining one: which member holds a valid value is recorded nowhere, and "
               "reading another member than the one last written gives an unspecified or "
               "implementation-defined value.";
    }
} // namespace envy_ast
