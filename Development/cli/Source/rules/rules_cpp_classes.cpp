/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_classes.cpp
* Description: Detectors for the MISRA C++:2023 guidelines on inheritance,
*              virtual functions and constructor initialization.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <cstdint>

#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <clang/AST/CXXInheritance.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/TypeLoc.h>

#include "const_eval.hpp"
#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R329 · Rule 6.0.4 — the name main belongs to the program entry point in the
        // global namespace and to nothing else. It carries one meaning to every reader
        // and to the runtime, so a different function wearing it will be misread.
        void RuleVisitor::check_main_identifier(const clang::FunctionDecl* function)
        {
            if (!function->getDeclName().isIdentifier() || (function->getName() != "main"))
            {
                return; // a constructor, destructor or operator has no plain identifier
            }

            if (function->isMain())
            {
                return; // the entry point itself
            }

            reporter.report("R329", function->getLocation(),
                            "This uses the name main for a function that is not the "
                            "program entry point. That name means one thing to every "
                            "reader and to the runtime; give this one a name of its own.");
        }

        // R409 · Rule 13.1.2 — an accessible base must not be inherited both virtually
        // and non-virtually in one hierarchy. The mixture leaves the number of base
        // subobjects to be derived from the whole hierarchy — one shared instance along
        // the virtual paths, a separate one along each non-virtual path — and whichever
        // was intended, the declarations do not say.
        void RuleVisitor::check_mixed_virtual_inheritance(const clang::CXXRecordDecl* record)
        {
            std::set<const clang::CXXRecordDecl*> virtual_bases;
            std::set<const clang::CXXRecordDecl*> direct_bases;

            collect_base_kinds(record, virtual_bases, direct_bases);

            for (const clang::CXXRecordDecl* base : virtual_bases)
            {
                if (direct_bases.find(base) == direct_bases.end())
                {
                    continue;
                }

                reporter.report("R409", record->getLocation(),
                                "The base class '" + base->getNameAsString() +
                                    "' is reached both virtually and non-virtually in this "
                                    "hierarchy, so how many subobjects of it exist has to "
                                    "be worked out from the whole hierarchy rather than "
                                    "read off any one declaration.");
            }
        }

        // Walk the hierarchy once, recording which classes are reached through a virtual
        // base specifier and which through a non-virtual one. A class appearing in both
        // sets is what the rule forbids.
        void
        RuleVisitor::collect_base_kinds(const clang::CXXRecordDecl*            record,
                                        std::set<const clang::CXXRecordDecl*>& virtual_bases,
                                        std::set<const clang::CXXRecordDecl*>& direct_bases)
        {
            if ((record == nullptr) || !record->hasDefinition())
            {
                return;
            }

            for (const clang::CXXBaseSpecifier& base : record->bases())
            {
                const clang::CXXRecordDecl* declaration = base.getType()->getAsCXXRecordDecl();
                if (declaration == nullptr)
                {
                    continue;
                }

                if (base.isVirtual())
                {
                    virtual_bases.insert(declaration->getCanonicalDecl());
                }
                else
                {
                    direct_bases.insert(declaration->getCanonicalDecl());
                }

                collect_base_kinds(declaration, virtual_bases, direct_bases);
            }
        }

        // R410 · Rule 13.3.1 — the specifiers must say exactly what the function does. A
        // function that overrides nothing carries no specifier or virtual, according to
        // whether it is meant to be overridden; one that does override carries override
        // or final and does not repeat virtual. Applied consistently, the declaration
        // alone says whether a function overrides — and the compiler then checks that
        // belief, which is what catches an intended override whose signature does not
        // match.
        void RuleVisitor::check_virtual_specifiers(const clang::CXXMethodDecl* method)
        {
            if (method->isImplicit())
            {
                return;
            }

            // A constructor cannot override, and neither can a static member.
            if (llvm::isa<clang::CXXConstructorDecl>(method) || method->isStatic())
            {
                return;
            }

            const bool overrides    = (method->size_overridden_methods() > 0U);
            const bool has_override = method->hasAttr<clang::OverrideAttr>();
            const bool has_final    = method->hasAttr<clang::FinalAttr>();
            const bool has_virtual  = method->isVirtualAsWritten();

            if (overrides)
            {
                if (has_virtual)
                {
                    reporter.report("R410", method->getLocation(),
                                    "This function overrides one in a base and repeats "
                                    "virtual, which is already implied. Write override, or "
                                    "final where no further class may override it.");
                    return;
                }

                if (!has_override && !has_final)
                {
                    reporter.report("R410", method->getLocation(),
                                    "This function overrides one in a base but says so "
                                    "nowhere. Marking it override states the intent and "
                                    "lets the compiler check it — which is what catches an "
                                    "intended override whose signature does not match.");
                }

                return;
            }

            if (has_final)
            {
                reporter.report("R410", method->getLocation(),
                                "This function overrides nothing, so final says only that "
                                "a virtual function nobody inherits may not be overridden. "
                                "Use virtual, or no specifier at all.");
            }
        }

        // R411 · Rule 13.3.2 — an overriding function must not give a parameter a
        // different default argument from the one it overrides. Defaults are taken from
        // the static type of the expression the call is made through, not from the
        // object's dynamic type, so the same call through a base reference and through a
        // derived reference supplies different values while dispatching to the same
        // function.
        void RuleVisitor::check_override_default_arguments(const clang::CXXMethodDecl* method)
        {
            if (method->size_overridden_methods() == 0U)
            {
                return;
            }

            for (const clang::CXXMethodDecl* overridden : method->overridden_methods())
            {
                const unsigned int count =
                    std::min(method->getNumParams(), overridden->getNumParams());
                for (unsigned int index = 0U; index < count; ++index)
                {
                    if (default_arguments_agree(method->getParamDecl(index),
                                                overridden->getParamDecl(index)))
                    {
                        continue;
                    }

                    reporter.report("R411", method->getParamDecl(index)->getLocation(),
                                    "This parameter's default argument differs from the one "
                                    "the overridden function gives. A default is taken from "
                                    "the static type of the expression called through, so "
                                    "the same call through a base and through this class "
                                    "would pass different values to the same function.");
                }
            }
        }

        // Two parameters agree when neither has a default, or when both have one and both
        // are constant expressions of equal value. Requiring constants is what the rule
        // asks for, and what keeps the comparison decidable.
        bool RuleVisitor::default_arguments_agree(const clang::ParmVarDecl* derived,
                                                  const clang::ParmVarDecl* base) const
        {
            const bool derived_has = derived->hasDefaultArg();
            const bool base_has    = base->hasDefaultArg();

            if (!derived_has && !base_has)
            {
                return true;
            }

            if (derived_has != base_has)
            {
                return false;
            }

            const clang::Expr* left  = derived->getDefaultArg();
            const clang::Expr* right = base->getDefaultArg();
            if ((left == nullptr) || (right == nullptr))
            {
                return false;
            }

            const std::optional<llvm::APSInt> left_value  = const_value(left, context);
            const std::optional<llvm::APSInt> right_value = const_value(right, context);
            if (!left_value.has_value() || !right_value.has_value())
            {
                return false; // not both constant: the rule's decidable core does not reach
            }

            return llvm::APSInt::isSameValue(*left_value, *right_value);
        }

        // R418 · Rule 15.1.2 and R420 · Rule 15.1.4 — what a constructor must initialize.
        //
        // A base left out of the member initializer list is default-initialized silently,
        // so which constructor runs and with what arguments has to be found in the base's
        // own definition. A member left out holds an indeterminate value while the body
        // runs, and assigning to it in the body is not the same thing: everything the
        // body does before that assignment sees the indeterminate value.
        //
        // A delegating constructor satisfies both through the constructor it delegates
        // to, and an empty base has nothing to initialize.
        void RuleVisitor::check_constructor_initialization(
            const clang::CXXConstructorDecl* constructor)
        {
            if (constructor->isImplicit() || !constructor->isThisDeclarationADefinition())
            {
                return;
            }

            // *User-provided* for the reading below, which looks for a member
            // initializer list and a body. Clang counts '= default' and '= delete' as
            // definitions, and neither has a list to read. A constructor defaulted where
            // it is declared is judged by the body the compiler writes for it, as though
            // somebody had (check_defaulted_constructor); a deleted one constructs nothing.
            // R418 asks nothing of either, and never did: Rule 15.1.2 is about the constructors
            // a class's author wrote.
            if (!constructor->isUserProvided())
            {
                check_defaulted_constructor(constructor);

                return;
            }

            if (constructor->isDelegatingConstructor())
            {
                return;
            }

            // A body, actually parsed. On the MSVC target Clang defaults to delayed
            // template parsing, so the members of a class template nobody instantiates
            // are kept as token streams: the declaration still answers "yes" to being a
            // definition, and carries neither a body nor a member initializer list.
            // Read as written-out source that is an initializer list initializing
            // nothing, which reported every member of every such template. Where the
            // template is instantiated the instantiation is checked on its own terms,
            // and where it is not, there is nothing here to judge.
            if (constructor->getBody() == nullptr)
            {
                return;
            }

            const clang::CXXRecordDecl* record = constructor->getParent();
            if (record == nullptr)
            {
                return;
            }

            std::set<const clang::CXXRecordDecl*> initialized_bases;
            std::set<const clang::FieldDecl*>     initialized_fields;
            for (const clang::CXXCtorInitializer* initializer : constructor->inits())
            {
                // Only what the programmer wrote. inits() also carries the initializers
                // Clang synthesises — every base gets one whether or not the source
                // names it — so counting those made this rule silent on exactly the
                // case it exists for: a constructor that leaves its base to be
                // default-initialized without saying so.
                if (!initializer->isWritten())
                {
                    continue;
                }

                if (initializer->isBaseInitializer() &&
                    (initializer->getBaseClass() != nullptr))
                {
                    const clang::CXXRecordDecl* base =
                        initializer->getBaseClass()->getAsCXXRecordDecl();
                    if (base != nullptr)
                    {
                        initialized_bases.insert(base->getCanonicalDecl());
                    }
                }
                else if (initializer->isMemberInitializer())
                {
                    initialized_fields.insert(initializer->getMember());
                }
            }

            for (const clang::CXXBaseSpecifier& base : record->bases())
            {
                const clang::CXXRecordDecl* declaration = base.getType()->getAsCXXRecordDecl();
                if ((declaration == nullptr) || is_empty_base(declaration))
                {
                    continue;
                }

                if (initialized_bases.find(declaration->getCanonicalDecl()) !=
                    initialized_bases.end())
                {
                    continue;
                }

                reporter.report("R418", constructor->getLocation(),
                                "This constructor does not initialize its base '" +
                                    declaration->getNameAsString() +
                                    "' explicitly, so which of the base's constructors runs, "
                                    "and with what, has to be found in the base's own "
                                    "definition rather than read here.");
            }

            const clang::CXXRecordDecl* anonymous = nullptr;

            for (const clang::FieldDecl* field : record->fields())
            {
                if (initialized_fields.find(field) != initialized_fields.end())
                {
                    continue;
                }

                if (field->isAnonymousStructOrUnion())
                {
                    // An anonymous structure or union keeps the test it had before
                    // 2026-10-17: initialized when its own default constructor is not
                    // trivial, which a default member initializer of a member makes it.
                    anonymous = field->getType()->getAsCXXRecordDecl();
                    if ((anonymous != nullptr) && anonymous->hasDefinition() &&
                        !anonymous->hasTrivialDefaultConstructor())
                    {
                        continue;
                    }
                }
                else if (!member_left_uninitialized(field, record))
                {
                    continue;
                }

                reporter.report("R420", field->getLocation(),
                                "The member '" + field->getNameAsString() +
                                    "' is not initialized before the body of this "
                                    "constructor runs, so everything the body does before "
                                    "assigning to it reads an indeterminate value. Give it "
                                    "a default member initializer, or name it in the "
                                    "initializer list.");
            }
        }

        // Whether a data member is still uninitialized when a constructor that does not
        // name it reaches its body: it has no default member initializer and default-
        // initializing it runs no constructor.
        //
        // The question is whether default-initializing the member *runs* a constructor,
        // not whether somebody wrote that constructor out. A library type routinely
        // declares 'constexpr T() noexcept = default;' over members that carry default
        // member initializers: the constructor is not user-provided, and it still
        // initializes every one of them. Asking for a user-provided one reported
        // std::shared_ptr, std::string and every such member as left indeterminate. A
        // trivial default constructor is the case that really does leave the member
        // unset, and that is the one this lets through. An array is asked about its
        // element (since 2026-10-17: 'std::string names[ 3 ]' runs a constructor for each
        // element and was reported as left unset).
        //
        // In a class template instantiation the default member initializer is asked of
        // the template the member came from: an instantiation's member carries one only
        // once something has needed it, and until then it reads as having none.
        bool RuleVisitor::member_left_uninitialized(const clang::FieldDecl*     field,
                                                    const clang::CXXRecordDecl* record) const
        {
            if (field->isUnnamedBitField() || field->hasInClassInitializer())
            {
                return false;
            }

            const clang::QualType declared = field->getType();
            if (declared.isNull() || declared->isDependentType() || declared->isReferenceType())
            {
                return false;
            }

            const clang::CXXRecordDecl* pattern =
                (record == nullptr) ? nullptr : record->getTemplateInstantiationPattern();
            const clang::FieldDecl* original = nullptr;
            if ((pattern != nullptr) && field->getDeclName().isIdentifier())
            {
                for (const clang::NamedDecl* found : pattern->lookup(field->getDeclName()))
                {
                    original = llvm::dyn_cast<clang::FieldDecl>(found);
                    if ((original != nullptr) && original->hasInClassInitializer())
                    {
                        return false;
                    }
                }
            }

            return default_initialization_leaves_value(declared, 0U);
        }

        // Whether default-initializing an object of a type leaves some part of it without
        // a value. A scalar does. A class whose default constructor is not trivial runs
        // it, and one whose default constructor is trivial leaves a value only where one
        // of its members or bases does: a class with nothing to initialize -- an empty tag,
        // std::less<>, a null mutex -- holds nothing that could be indeterminate, and until
        // 2026-10-17 a member of one was reported as left unset. An array is its element.
        bool RuleVisitor::default_initialization_leaves_value(const clang::QualType type,
                                                              uint32_t              depth) const
        {
            constexpr uint32_t kDepthLimit = 8U;

            const clang::QualType element =
                type.isNull() ? clang::QualType() : context.getBaseElementType(type);
            if (element.isNull() || element->isDependentType())
            {
                return false;
            }

            const clang::CXXRecordDecl* record = element->getAsCXXRecordDecl();
            if (record == nullptr)
            {
                return !element->isReferenceType();
            }

            if (!record->hasDefinition())
            {
                return true;
            }

            record = record->getDefinition();
            if (!record->hasTrivialDefaultConstructor())
            {
                return false;
            }

            if (depth >= kDepthLimit)
            {
                return true;
            }

            for (const clang::FieldDecl* field : record->fields())
            {
                if (!field->isUnnamedBitField() &&
                    default_initialization_leaves_value(field->getType(), depth + 1U))
                {
                    return true;
                }
            }

            for (const clang::CXXBaseSpecifier& base : record->bases())
            {
                if (default_initialization_leaves_value(base.getType(), depth + 1U))
                {
                    return true;
                }
            }

            return false;
        }

        // Whether a using-declaration of a base's constructors gives this class any.
        // A copy or move constructor is never one -- overload resolution passes over an
        // inherited one -- nor is a deleted one, nor one with the parameter types of a
        // constructor the class declares itself, which hides it: a base's constructor
        // with no parameters is hidden by the class's own default constructor, written or
        // implicit, and inherited only by a class that declares other constructors and
        // no default one. Clang gives that one no shadow; it declares the class an
        // implicit default constructor in its place, which a class with constructors of
        // its own has no other way to get. Until 2026-10-17 any shadow of a constructor
        // counted, so 'using Base::Base;' over a base with only a default and a copy
        // constructor was reported for constructors it does not bring.
        bool RuleVisitor::inherits_a_constructor(const clang::UsingDecl*     inheriting,
                                                 const clang::CXXRecordDecl* record)
        {
            const clang::NamedDecl*            target   = nullptr;
            const clang::FunctionTemplateDecl* pattern  = nullptr;
            const clang::CXXConstructorDecl*   brought  = nullptr;
            bool                               hidden   = false;
            bool                               differ   = false;
            bool                               names    = false;
            uint32_t                           position = 0U;

            for (const clang::UsingShadowDecl* shadow : inheriting->shadows())
            {
                names = names || llvm::isa<clang::ConstructorUsingShadowDecl>(shadow);
            }

            if (!names)
            {
                return false;
            }

            if (record->hasUserDeclaredConstructor())
            {
                for (const clang::CXXConstructorDecl* own : record->ctors())
                {
                    if (own->isImplicit() && own->isDefaultConstructor() && !own->isDeleted())
                    {
                        return true;
                    }
                }
            }

            for (const clang::UsingShadowDecl* shadow : inheriting->shadows())
            {
                if (!llvm::isa<clang::ConstructorUsingShadowDecl>(shadow))
                {
                    continue;
                }

                target  = shadow->getTargetDecl();
                pattern = llvm::dyn_cast_or_null<clang::FunctionTemplateDecl>(target);
                brought =
                    (pattern != nullptr)
                        ? llvm::dyn_cast<clang::CXXConstructorDecl>(pattern->getTemplatedDecl())
                        : llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(target);
                if ((brought == nullptr) || brought->isDeleted() ||
                    brought->isCopyOrMoveConstructor())
                {
                    continue;
                }

                // A template is taken as brought: no constructor of the class has its
                // signature.
                hidden = (pattern == nullptr) && (brought->getNumParams() == 0U) &&
                         !record->hasUserDeclaredConstructor();
                for (const clang::CXXConstructorDecl* own : record->ctors())
                {
                    if (hidden || (pattern != nullptr) || own->isImplicit() ||
                        (own->getNumParams() != brought->getNumParams()))
                    {
                        continue;
                    }

                    differ = false;
                    for (position = 0U; position < own->getNumParams(); ++position)
                    {
                        differ = differ ||
                                 (own->getParamDecl(position)
                                      ->getType()
                                      .getCanonicalType()
                                      .getUnqualifiedType() != brought->getParamDecl(position)
                                                                   ->getType()
                                                                   .getCanonicalType()
                                                                   .getUnqualifiedType());
                    }

                    hidden = !differ;
                }

                if (!hidden)
                {
                    return true;
                }
            }

            return false;
        }

        // R420 · Rule 15.1.4 over a default constructor defaulted where it is declared.
        // The amplification treats such a constructor as if the body it synthesizes had
        // been written, and that body names no member: each member is initialized by its
        // default member initializer or by its own type's constructor, or not at all.
        // Until 2026-10-17 only a constructor somebody wrote was asked, so 'Person() =
        // default;' over an 'int32_t age;' went unreported while the same line written
        // out with an empty initializer list was a finding. The finding is at the
        // constructor, where the standard's own example marks it. A copy or move
        // constructor initializes every member from its source, and a defaulted
        // constructor the language deletes constructs nothing.
        void
        RuleVisitor::check_defaulted_constructor(const clang::CXXConstructorDecl* constructor)
        {
            const clang::CXXRecordDecl* record = constructor->getParent();

            if (!constructor->isDefaulted() || constructor->isDeleted() ||
                !constructor->isDefaultConstructor() || (record == nullptr) ||
                record->isUnion() || record->isDependentContext())
            {
                return;
            }

            for (const clang::FieldDecl* field : record->fields())
            {
                if (field->isAnonymousStructOrUnion() ||
                    !member_left_uninitialized(field, record))
                {
                    continue;
                }

                reporter.report("R420", constructor->getLocation(),
                                "This defaulted constructor leaves the member '" +
                                    field->getNameAsString() +
                                    "' uninitialized: it has no default member initializer "
                                    "and its type runs no constructor, so the object is "
                                    "usable before the member holds a value. Give the "
                                    "member a default member initializer.");
            }
        }

        // R420 · Rule 15.1.4 over the constructors nobody wrote: the implicit default
        // constructor of a class that is not an aggregate -- an aggregate is asked where
        // each object of it is declared, check_aggregate_object -- and the constructors a
        // using-declaration inherits from a base, which initialize the base and leave
        // this class's own members to their default member initializers. The finding is
        // at the class for the first and at the using-declaration for the second, which
        // is where the standard's example marks each.
        void RuleVisitor::check_synthesized_constructors(const clang::CXXRecordDecl* record)
        {
            if (!analysing_cpp() || record->isUnion() || record->isLambda() ||
                record->isImplicit() || record->isDependentContext() ||
                !record->isCompleteDefinition())
            {
                return;
            }

            std::vector<const clang::FieldDecl*> left;

            for (const clang::FieldDecl* field : record->fields())
            {
                if (!field->isAnonymousStructOrUnion() &&
                    member_left_uninitialized(field, record))
                {
                    left.push_back(field);
                }
            }

            if (left.empty())
            {
                return;
            }

            if (!record->isAggregate() && !record->hasUserDeclaredConstructor() &&
                !default_construction_deleted(record, 0U))
            {
                for (const clang::FieldDecl* field : left)
                {
                    reporter.report("R420", record->getLocation(),
                                    "The implicit default constructor of '" +
                                        record->getNameAsString() + "' leaves the member '" +
                                        field->getNameAsString() +
                                        "' uninitialized: nothing names it, it has no "
                                        "default member initializer and its type runs no "
                                        "constructor. Give the member a default member "
                                        "initializer.");
                }
            }

            const clang::UsingDecl* inheriting = nullptr;

            for (const clang::Decl* member : record->decls())
            {
                inheriting = llvm::dyn_cast<clang::UsingDecl>(member);
                if ((inheriting == nullptr) || !inherits_a_constructor(inheriting, record))
                {
                    continue;
                }

                for (const clang::FieldDecl* field : left)
                {
                    reporter.report("R420", inheriting->getLocation(),
                                    "The constructors this using-declaration inherits "
                                    "initialize the base and leave the member '" +
                                        field->getNameAsString() +
                                        "' uninitialized: it has no default member "
                                        "initializer and its type runs no constructor. Give "
                                        "the member a default member initializer.");
                }
            }
        }

        // Whether the language deletes the default constructor of a class nobody gave
        // one: the one Clang declared says so where it was needed, and otherwise the
        // causes are read off the class -- a reference member or a const one of a type
        // with no default constructor of its own, with no default member initializer; a
        // member or a base whose own default constructor is missing or deleted.
        bool RuleVisitor::default_construction_deleted(const clang::CXXRecordDecl* record,
                                                       uint32_t                    depth)
        {
            constexpr uint32_t kDepthLimit = 8U;

            if ((record == nullptr) || !record->hasDefinition())
            {
                return true;
            }

            record = record->getDefinition();
            for (const clang::CXXConstructorDecl* constructor : record->ctors())
            {
                if (constructor->isDefaultConstructor())
                {
                    return constructor->isDeleted();
                }
            }

            if (!record->hasDefaultConstructor())
            {
                return true;
            }

            if (depth >= kDepthLimit)
            {
                return false;
            }

            clang::QualType             element;
            const clang::CXXRecordDecl* member_type = nullptr;

            for (const clang::FieldDecl* field : record->fields())
            {
                if (field->hasInClassInitializer())
                {
                    continue;
                }

                if (field->getType()->isReferenceType())
                {
                    return true;
                }

                element     = record->getASTContext().getBaseElementType(field->getType());
                member_type = element.isNull() ? nullptr : element->getAsCXXRecordDecl();
                if (field->getType().isConstQualified() || element.isConstQualified())
                {
                    if ((member_type == nullptr) || !member_type->hasDefinition() ||
                        !member_type->getDefinition()->hasUserProvidedDefaultConstructor())
                    {
                        return true;
                    }
                }

                if ((member_type != nullptr) && !field->isAnonymousStructOrUnion() &&
                    default_construction_deleted(member_type, depth + 1U))
                {
                    return true;
                }
            }

            for (const clang::CXXBaseSpecifier& base : record->bases())
            {
                if (default_construction_deleted(base.getType()->getAsCXXRecordDecl(),
                                                 depth + 1U))
                {
                    return true;
                }
            }

            return false;
        }

        // The members an object of the type 'created' is left without, when it is an
        // aggregate class -- or an array of one -- created with no initializer at all.
        std::vector<std::string>
        RuleVisitor::aggregate_members_left(const clang::QualType created) const
        {
            std::vector<std::string> names;

            if (created.isNull() || created->isDependentType())
            {
                return names;
            }

            const clang::QualType       element = context.getBaseElementType(created);
            const clang::CXXRecordDecl* record =
                element.isNull() ? nullptr : element->getAsCXXRecordDecl();

            if ((record == nullptr) || !record->hasDefinition() || record->isUnion() ||
                !record->getDefinition()->isAggregate())
            {
                return names;
            }

            record = record->getDefinition();
            for (const clang::FieldDecl* field : record->fields())
            {
                if (!field->isAnonymousStructOrUnion() &&
                    member_left_uninitialized(field, record))
                {
                    names.push_back(field->getNameAsString());
                }
            }

            return names;
        }

        std::string RuleVisitor::member_list(const std::vector<std::string>& names)
        {
            std::string listed;

            for (std::size_t index = 0U; index < names.size(); ++index)
            {
                if (index > 0U)
                {
                    listed += (index + 1U == names.size()) ? " and " : ", ";
                }

                listed += "'" + names[index] + "'";
            }

            return listed;
        }

        // R420 · Rule 15.1.4 over an aggregate. An aggregate has no constructor of its
        // own to judge, so the amplification makes it accessible as soon as an object of
        // it is created, and a member initialized only when it has a default member
        // initializer, its type has a constructor, or the declaration has an initializer.
        // 'Person p;' over an 'int32_t age;' leaves 'age' indeterminate where 'Person p{};'
        // does not, and nothing on the first line says so.
        //
        // An object with static or thread storage duration is zero-initialized before
        // anything can reach it, and is not asked. Nor is a declaration inside a template
        // instantiation, whose type the code as written does not state.
        void RuleVisitor::check_aggregate_object(const clang::VarDecl* variable)
        {
            if (!analysing_cpp() || variable->isImplicit() || !variable->hasLocalStorage() ||
                llvm::isa<clang::ParmVarDecl>(variable) || variable->isExceptionVariable() ||
                llvm::isa<clang::DecompositionDecl>(variable) || in_template_instantiation() ||
                (variable->isThisDeclarationADefinition() != clang::VarDecl::Definition))
            {
                return;
            }

            const clang::Expr* init = variable->getInit();

            if (init != nullptr)
            {
                const auto* construct =
                    llvm::dyn_cast<clang::CXXConstructExpr>(init->IgnoreImplicit());

                // 'T v;' is default-initialization, which Clang writes as a call of the
                // default constructor; every other form is an initializer.
                if ((construct == nullptr) || (construct->getNumArgs() != 0U) ||
                    construct->requiresZeroInitialization() ||
                    llvm::isa<clang::CXXTemporaryObjectExpr>(construct) ||
                    (variable->getInitStyle() != clang::VarDecl::CallInit))
                {
                    return;
                }
            }

            const std::vector<std::string> left = aggregate_members_left(variable->getType());
            if (left.empty())
            {
                return;
            }

            reporter.report(
                "R420", variable->getLocation(),
                "'" + variable->getNameAsString() +
                    "' is an aggregate created with no initializer, so its " +
                    ((left.size() == 1U) ? "member " : "members ") + member_list(left) +
                    " -- with no default member initializer and no constructor "
                    "of " +
                    ((left.size() == 1U) ? "its own -- holds" : "their own -- hold") +
                    " no value yet. Initialize the object, '{}' will do, or give "
                    "the members default member initializers.");
        }

        // The same over an aggregate created by a new-expression without an initializer.
        void RuleVisitor::check_aggregate_allocation(const clang::CXXNewExpr* expr)
        {
            // No parentheses and no braces: default-initialization, which for a class
            // type Clang still records as a call of the default constructor.
            if (!analysing_cpp() ||
                (expr->getInitializationStyle() != clang::CXXNewInitializationStyle::None) ||
                in_template_instantiation())
            {
                return;
            }

            const std::vector<std::string> left =
                aggregate_members_left(expr->getAllocatedType());
            if (left.empty())
            {
                return;
            }

            reporter.report(
                "R420", expr->getBeginLoc(),
                "This creates an aggregate with no initializer, so its " +
                    std::string((left.size() == 1U) ? "member " : "members ") +
                    member_list(left) +
                    " -- with no default member initializer and no constructor "
                    "of " +
                    ((left.size() == 1U) ? "its own -- holds" : "their own -- hold") +
                    " no value yet. Write an initializer, '{}' will do, or give "
                    "the members default member initializers.");
        }

        // A base with nothing to initialize: no data members, no virtual functions, no
        // virtual bases, and only empty bases of its own.
        bool RuleVisitor::is_empty_base(const clang::CXXRecordDecl* record)
        {
            if (!record->hasDefinition())
            {
                return false;
            }

            if (!record->field_empty() || record->isPolymorphic() ||
                (record->getNumVBases() > 0U))
            {
                return false;
            }

            for (const clang::CXXBaseSpecifier& base : record->bases())
            {
                const clang::CXXRecordDecl* declaration = base.getType()->getAsCXXRecordDecl();
                if ((declaration == nullptr) || !is_empty_base(declaration))
                {
                    return false;
                }
            }

            return true;
        }

        // R421 · Rule 15.1.5 — a class may define an initializer-list constructor only if
        // it is the only constructor, the copy and move constructors aside. Brace
        // initialization gives such a constructor absolute priority, so where an ordinary
        // constructor could also apply, brace and parenthesis initialization of the same
        // arguments call different constructors and build different objects.
        void RuleVisitor::check_initializer_list_constructor(const clang::CXXRecordDecl* record)
        {
            const clang::CXXConstructorDecl* list_constructor = nullptr;
            bool                             others           = false;

            for (const clang::CXXConstructorDecl* constructor : record->ctors())
            {
                if (constructor->isImplicit() || constructor->isCopyOrMoveConstructor())
                {
                    continue;
                }

                if (is_initializer_list_constructor(constructor))
                {
                    list_constructor = constructor;
                }
                else
                {
                    others = true;
                }
            }

            if ((list_constructor != nullptr) && others)
            {
                reporter.report("R421", list_constructor->getLocation(),
                                "This class has an initializer-list constructor and other "
                                "constructors as well. Brace initialization prefers the "
                                "initializer-list one absolutely, so the same arguments in "
                                "braces and in parentheses build different objects.");
            }
        }

        // A constructor whose first parameter is a std::initializer_list, or a reference
        // to one, with any remaining parameters defaulted.
        bool RuleVisitor::is_initializer_list_constructor(
            const clang::CXXConstructorDecl* constructor)
        {
            if (constructor->getNumParams() == 0U)
            {
                return false;
            }

            clang::QualType first =
                constructor->getParamDecl(0U)->getType().getNonReferenceType();
            const auto* specialization =
                llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
                    first->getAsCXXRecordDecl());
            if ((specialization == nullptr) ||
                (specialization->getName() != "initializer_list"))
            {
                return false;
            }

            for (unsigned int index = 1U; index < constructor->getNumParams(); ++index)
            {
                if (!constructor->getParamDecl(index)->hasDefaultArg())
                {
                    return false;
                }
            }

            return true;
        }

        // R335 · MISRA C++:2023 Rule 6.4.2 — a derived class must not conceal a function
        // it inherits. Member name lookup stops at the first class that has the name:
        // if the derived class declares *anything* called f, no base is searched at all,
        // however much better a base overload would have matched. The call that results
        // is a legal call to the wrong function.
        //
        // The second half of the rationale is the one that bites in practice: calling a
        // function directly and calling it through a base-class pointer should reach the
        // same function, and where a non-virtual base function is concealed they do not.
        //
        // Four exceptions, all from the amplification, and each of them is a case where
        // the concealment is either invisible or deliberate:
        //
        //   - a privately inherited base is not reachable from outside the derived class,
        //     so no user of the derived type can meet the problem;
        //   - an override of a virtual base function is the mechanism working as
        //     intended, not a name collision;
        //   - a using-declaration puts the base overload into the derived class, which
        //     is precisely the fix the rule is asking for; and
        //   - a copy or move assignment operator is excepted outright, because every
        //     class has one and it would otherwise conceal the base's in every hierarchy
        //     ever written.
        //
        // Constructors and destructors are outside the rule and need no code for it:
        // neither has a name to collide with.
        void RuleVisitor::check_concealed_base_functions(const clang::CXXRecordDecl* record)
        {
            if (!record->isThisDeclarationADefinition() || (record->getNumBases() == 0U))
            {
                return;
            }

            // What this class declares, and what it declares it *as* — a variable
            // conceals a base function just as another function does.
            std::map<std::string, const clang::NamedDecl*> declared;
            std::set<const clang::CXXMethodDecl*>          overridden;
            std::set<std::string>                          introduced;

            collect_concealing_names(record, declared, overridden, introduced);

            const clang::CXXMethodDecl*                              concealed = nullptr;
            std::map<std::string, const clang::NamedDecl*>::iterator match;

            // One finding per concealed *name*, not per concealed overload. The
            // amplification is stated on the name — a base function is concealed when
            // the derived class declares anything of that name — and an overload set is
            // concealed as a set: one using-declaration brings all of it back.
            // Reporting per overload also said the same sentence twice at the same
            // place, which tells a reader nothing the first one did not.
            std::set<std::string> reported;

            for (const clang::CXXBaseSpecifier& base : record->bases())
            {
                if (base.getAccessSpecifier() == clang::AS_private)
                {
                    continue; // not reachable from outside, so nobody can be surprised
                }

                const clang::CXXRecordDecl* parent = base.getType()->getAsCXXRecordDecl();
                if ((parent == nullptr) || !parent->hasDefinition())
                {
                    continue;
                }

                for (const clang::CXXMethodDecl* method : parent->getDefinition()->methods())
                {
                    concealed = method;

                    if (!is_concealable_member(concealed))
                    {
                        continue;
                    }

                    match = declared.find(concealed->getNameAsString());
                    if (match == declared.end())
                    {
                        continue;
                    }

                    if (introduced.count(concealed->getNameAsString()) != 0U)
                    {
                        continue; // a using-declaration brought the base overloads in
                    }

                    if (concealed->isVirtual() && (overridden.count(concealed) != 0U))
                    {
                        continue; // an override, which is the mechanism rather than a clash
                    }

                    if (!reported
                             .insert(parent->getNameAsString() +
                                     "::" + concealed->getNameAsString())
                             .second)
                    {
                        continue; // this name of this base is already reported
                    }

                    reporter.report(
                        "R335", match->second->getLocation(),
                        "This conceals '" + parent->getNameAsString() +
                            "::" + concealed->getNameAsString() +
                            "'. Member lookup stops at the first class holding the name, so "
                            "no base overload is even considered — a call that a base "
                            "function would have matched better reaches this one instead. "
                            "Write 'using " +
                            parent->getNameAsString() + "::" + concealed->getNameAsString() +
                            ";' to bring the base overloads in beside it.");
                }
            }
        }

        // What a class declares that could conceal something, which of its methods
        // override a base function, and which base names a using-declaration has
        // introduced. One walk, because all three come from the same member list.
        void RuleVisitor::collect_concealing_names(
            const clang::CXXRecordDecl*                     record,
            std::map<std::string, const clang::NamedDecl*>& declared,
            std::set<const clang::CXXMethodDecl*>&          overridden,
            std::set<std::string>&                          introduced)
        {
            const auto* method = static_cast<const clang::CXXMethodDecl*>(nullptr);
            const auto* shadow = static_cast<const clang::UsingDecl*>(nullptr);

            for (const clang::Decl* member : record->decls())
            {
                if (member->isImplicit())
                {
                    continue; // a compiler-written member conceals nothing on purpose
                }

                if ((shadow = llvm::dyn_cast<clang::UsingDecl>(member)) != nullptr)
                {
                    if (shadow->getDeclName().isIdentifier())
                    {
                        introduced.insert(shadow->getName().str());
                    }
                    continue;
                }

                if ((method = llvm::dyn_cast<clang::CXXMethodDecl>(member)) != nullptr)
                {
                    for (const clang::CXXMethodDecl* base : method->overridden_methods())
                    {
                        overridden.insert(base);
                    }

                    if (is_concealable_member(method))
                    {
                        declared.emplace(method->getNameAsString(), method);
                    }
                    continue;
                }

                if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member))
                {
                    if (field->getDeclName().isIdentifier())
                    {
                        declared.emplace(field->getNameAsString(), field);
                    }
                    continue;
                }

                if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(member))
                {
                    if (variable->getDeclName().isIdentifier())
                    {
                        declared.emplace(variable->getNameAsString(), variable);
                    }
                }
            }
        }

        // Whether a member is one this rule can speak about: an ordinary named function
        // that is neither a constructor nor a destructor — neither has a name — and is
        // not one of the two assignment operators the amplification excepts.
        bool RuleVisitor::is_concealable_member(const clang::CXXMethodDecl* method)
        {
            if (llvm::isa<clang::CXXConstructorDecl>(method) ||
                llvm::isa<clang::CXXDestructorDecl>(method))
            {
                return false;
            }

            if (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator())
            {
                return false;
            }

            // getName() requires a plain identifier, which an operator does not have.
            return method->getDeclName().isIdentifier();
        }

        // R413 · MISRA C++:2023 Rule 13.3.4 — a pointer to member function that might
        // point at a virtual function may only be compared with nullptr. The result of
        // comparing one with anything else is unspecified: a pointer to a virtual member
        // is not an address but an index into the vtable plus an adjustment, and nothing
        // in the language says two such values compare equal only when they name the
        // same function.
        //
        // "Might point at" is the whole difficulty, and the amplification gives three
        // ways it can be true. Two of them are checkable from one syntax tree:
        //
        //   1. a compile-time constant naming a virtual member — '&A::f3' where f3 is
        //      virtual; and
        //   3. anything that is *not* a compile-time constant, whose type matches that
        //      of some virtual member of the same class. A parameter of type
        //      'void (A::*)()' could hold '&A::f3', so it is potentially virtual — and
        //      the standard's own contrast makes the point: change the virtual member's
        //      signature so nothing of that type is virtual, and the same comparison
        //      becomes compliant.
        //
        // The second — a pointer to member of a class still incomplete at the end of the
        // translation unit — is not covered: nothing can be said about the members of a
        // class whose definition never arrives, and the answer needs the end of the unit
        // rather than this node.
        void RuleVisitor::check_member_pointer_comparison(const clang::BinaryOperator* op)
        {
            if (!analysing_cpp() ||
                ((op->getOpcode() != clang::BO_EQ) && (op->getOpcode() != clang::BO_NE)))
            {
                return;
            }

            const clang::Expr* left  = op->getLHS()->IgnoreParenImpCasts();
            const clang::Expr* right = op->getRHS()->IgnoreParenImpCasts();

            // A comparison against the null pointer constant is what the rule permits,
            // and is the only way to ask the question that has a defined answer.
            if (left->isNullPointerConstant(context, clang::Expr::NPC_ValueDependentIsNull) ||
                right->isNullPointerConstant(context, clang::Expr::NPC_ValueDependentIsNull))
            {
                return;
            }

            if (is_potentially_virtual_member_pointer(left) ||
                is_potentially_virtual_member_pointer(right))
            {
                reporter.report("R413", op->getOperatorLoc(),
                                "This compares a pointer to member function that may point "
                                "at a virtual function with something other than nullptr, "
                                "and the result of that is unspecified — a pointer to a "
                                "virtual member holds a vtable index rather than an "
                                "address. Comparing with nullptr is the one question that "
                                "has an answer.");
            }
        }

        // Whether an expression could be a pointer to a virtual member function.
        bool RuleVisitor::is_potentially_virtual_member_pointer(const clang::Expr* expr) const
        {
            const auto* member_pointer = expr->getType()->getAs<clang::MemberPointerType>();
            if ((member_pointer == nullptr) || !member_pointer->isMemberFunctionPointer())
            {
                return false;
            }

            // Case 1 — written out as the address of a named member, so which function
            // it is can simply be read off.
            //
            // This answers for such an expression outright rather than falling through
            // to the type test below: '&A::f2' *is* a compile-time constant, and case 3
            // is stated only for what is not one. Falling through would report a
            // constant known to name a non-virtual function merely because some other
            // member of the class shares its signature.
            if (const auto* address = llvm::dyn_cast<clang::UnaryOperator>(expr))
            {
                if (address->getOpcode() == clang::UO_AddrOf)
                {
                    const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(
                        address->getSubExpr()->IgnoreParenImpCasts());
                    if (named != nullptr)
                    {
                        const auto* method =
                            llvm::dyn_cast<clang::CXXMethodDecl>(named->getDecl());

                        return (method != nullptr) && method->isVirtual();
                    }
                }
            }

            // Case 3 — not a constant, so what it holds is unknown and the type is all
            // there is to go on. It is potentially virtual when the class has a virtual
            // member it could be pointing at, which means one of matching type.
            const clang::CXXRecordDecl* owner = member_pointer->getMostRecentCXXRecordDecl();
            if ((owner == nullptr) || !owner->hasDefinition())
            {
                return false;
            }

            const clang::QualType pointee = member_pointer->getPointeeType();

            for (const clang::CXXMethodDecl* method : owner->getDefinition()->methods())
            {
                // A constructor or destructor can never be what such a pointer holds —
                // neither has a name and '&B::~B' is ill-formed — so neither makes a
                // pointer potentially virtual. A virtual destructor is the common case
                // and it cost a false positive on the standard's own compliant example:
                // its type is 'void ()', which matches every 'void (B::*)()' in sight.
                if (llvm::isa<clang::CXXConstructorDecl>(method) ||
                    llvm::isa<clang::CXXDestructorDecl>(method))
                {
                    continue;
                }

                if (method->isVirtual() &&
                    context.hasSameUnqualifiedType(method->getType(), pointee))
                {
                    return true;
                }
            }

            return false;
        }

        // R416 · MISRA C++:2023 Rule 15.0.2 — a user-provided copy or move member
        // should have the signature the language expects of it. The standard writes the
        // four out:
        //
        //     X( X const & );                       // copy constructor
        //     X( X &&) noexcept;                   // move constructor
        //     X & operator=( X const &) &;         // copy assignment
        //     X & operator=( X &&) & noexcept;     // move assignment
        //
        // Each departure costs something concrete rather than being a matter of taste.
        // A copy constructor taking a non-const reference cannot copy a temporary or a
        // const object, so the class silently stops being copyable in half the places a
        // reader expects. A move that is not noexcept is not used by the standard
        // containers when they reallocate — they fall back to copying, because only a
        // non-throwing move lets them keep the strong exception guarantee — so the
        // moves the author wrote are quietly not performed. An assignment that returns
        // something other than a reference to the object breaks chaining, and one that
        // is not lvalue-ref-qualified permits assigning to a temporary.
        //
        // Only *user-provided* members are in scope, which is Clang's own word for it:
        // a member that is defaulted or deleted was written by the language and gets
        // these properties right by construction.
        void RuleVisitor::check_special_member_signature(const clang::CXXMethodDecl* method)
        {
            if (!analysing_cpp() || !method->isUserProvided())
            {
                return;
            }

            const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(method);

            if ((constructor != nullptr) && constructor->isCopyConstructor())
            {
                if (!copied_operand_is_const(method))
                {
                    reporter.report("R416", method->getLocation(),
                                    "A copy constructor should take its operand as "
                                    "'const &'. Taking a non-const reference means this "
                                    "class cannot be copied from a temporary or from a "
                                    "const object — it stops being copyable in half the "
                                    "places a reader will expect it to be.");
                }

                return;
            }

            if ((constructor != nullptr) && constructor->isMoveConstructor())
            {
                if (!is_declared_nothrow(method))
                {
                    reporter.report("R416", method->getLocation(), throwing_move_message());
                }

                return;
            }

            if (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator())
            {
                check_assignment_signature(method);
            }
        }

        void RuleVisitor::check_assignment_signature(const clang::CXXMethodDecl* method)
        {
            const clang::CXXRecordDecl* owner = method->getParent();

            if (!returns_reference_to(method, owner))
            {
                reporter.report("R416", method->getLocation(),
                                "An assignment operator should return a reference to the "
                                "object assigned to. Returning anything else breaks the "
                                "chaining the language's own operators provide, and "
                                "returning by value copies where nothing needed copying.");
            }

            if (method->getRefQualifier() != clang::RQ_LValue)
            {
                reporter.report("R416", method->getLocation(),
                                "An assignment operator should be lvalue-ref-qualified "
                                "with '&'. Without it the operator can be called on a "
                                "temporary — 'X{} = y' compiles and assigns to an object "
                                "that is about to be destroyed.");
            }

            if (method->isCopyAssignmentOperator() && !copied_operand_is_const(method))
            {
                reporter.report("R416", method->getLocation(),
                                "A copy assignment operator should take its operand as "
                                "'const &', so that a temporary or a const object can be "
                                "assigned from.");
            }

            if (method->isMoveAssignmentOperator() && !is_declared_nothrow(method))
            {
                reporter.report("R416", method->getLocation(), throwing_move_message());
            }
        }

        // Whether the single operand is taken by reference to const.
        bool RuleVisitor::copied_operand_is_const(const clang::CXXMethodDecl* method)
        {
            if (method->getNumParams() == 0U)
            {
                return true; // nothing to say about it
            }

            const clang::QualType parameter = method->getParamDecl(0U)->getType();

            return !parameter->isLValueReferenceType() ||
                   parameter->getPointeeType().isConstQualified();
        }

        // Whether the return type is a reference to the class itself.
        bool RuleVisitor::returns_reference_to(const clang::CXXMethodDecl* method,
                                               const clang::CXXRecordDecl* owner)
        {
            const clang::QualType returned = method->getReturnType();
            if (!returned->isLValueReferenceType())
            {
                return false;
            }

            const clang::CXXRecordDecl* target =
                returned->getPointeeType()->getAsCXXRecordDecl();

            return (target != nullptr) && (owner != nullptr) &&
                   (target->getCanonicalDecl() == owner->getCanonicalDecl());
        }

        // Whether a function promises not to throw.
        //
        // Guarded, because FunctionProtoType::isNothrow() requires an exception
        // specification Clang has already worked out — and a defaulted member's is not,
        // which dereferences null in a release build and takes the whole analyser down.
        // Only user-provided members reach here, but the guard is cheap and the failure
        // is total.
        bool RuleVisitor::is_declared_nothrow(const clang::CXXMethodDecl* method)
        {
            const auto* prototype = method->getType()->getAs<clang::FunctionProtoType>();
            if (prototype == nullptr)
            {
                return true;
            }

            const clang::ExceptionSpecificationType kind = prototype->getExceptionSpecType();
            if ((kind == clang::EST_Unevaluated) || (kind == clang::EST_Uninstantiated))
            {
                return true; // nothing settled yet, so nothing can be claimed
            }

            return prototype->isNothrow();
        }

        std::string RuleVisitor::throwing_move_message()
        {
            return "A move operation should be declared noexcept. The standard containers "
                   "only move their elements when the move cannot throw — otherwise they "
                   "copy, to keep the guarantee they offer on reallocation — so without "
                   "it the moves written here are quietly not the ones performed.";
        }

        /*
         *   Finds a return statement that hands back the object the member belongs to,
         *   or part of it: 'this', '*this', or a subobject reached from either.
         *
         *   The walk knows which of two things the expression in hand has to be for the
         *   return to count: an object — an lvalue that is '*this' or a subobject of it —
         *   or an address — a pointer whose value is 'this' or the address of such a
         *   subobject. A reference return asks for an object and a pointer return for an
         *   address, and each step says which its operand has to be: '*' and '->' and a
         *   subscript want an address below them, '&' and '.' an object. Three things
         *   end the walk as not the object, because what they lead to was never part of
         *   it: a value read out of an object, which is what a pointer member's value,
         *   its pointee and the elements it points at all come from; a member that is a
         *   reference, whose referent is another object; and a static member. An array
         *   member is part of the object and so is every element of it, which is why
         *   the decay of an array is followed where a read is not. In a template's
         *   pattern a member whose type may yet be a reference is left to the
         *   instantiations, and so is an operand whose type depends on a parameter.
         */
        class ThisReturnFinder : public clang::RecursiveASTVisitor<ThisReturnFinder>
        {
        public:
            bool found         = false;
            bool wants_address = false; // the member returns a pointer, not a reference

        public:
            // A lambda's return statements, and those of a local class's members, return
            // from another function: they are not the member's return expressions.
            bool TraverseLambdaExpr(clang::LambdaExpr*)
            {
                return true;
            }

            bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
            {
                return true;
            }

            bool VisitReturnStmt(clang::ReturnStmt* statement)
            {
                found = found || designates_own_object(statement->getRetValue(), wants_address);

                return true;
            }

        private:
            // Parentheses, and the conversions that leave the same object or the same
            // address in hand. A read and an array's decay are kept, being steps.
            static const clang::Expr* strip(const clang::Expr* value)
            {
                const clang::Expr* previous = nullptr;

                while (value != previous)
                {
                    previous = value;
                    value    = value->IgnoreParens();

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(value))
                    {
                        if ((cast->getCastKind() != clang::CK_LValueToRValue) &&
                            (cast->getCastKind() != clang::CK_ArrayToPointerDecay))
                        {
                            value = cast->getSubExpr();
                        }
                    }
                    else if (const auto* full = llvm::dyn_cast<clang::FullExpr>(value))
                    {
                        value = full->getSubExpr();
                    }
                    else if (const auto* temporary =
                                 llvm::dyn_cast<clang::MaterializeTemporaryExpr>(value))
                    {
                        value = temporary->getSubExpr();
                    }
                    else if (const auto* substituted =
                                 llvm::dyn_cast<clang::SubstNonTypeTemplateParmExpr>(value))
                    {
                        value = substituted->getReplacement();
                    }
                }

                return value;
            }

            // Whether a member's type, in a template's pattern, may yet turn out to be a
            // reference: a template parameter, or a name or a decltype that depends on
            // one. Whether such a member is a subobject is the instantiations' to say,
            // each of which is asked at the same place.
            static bool may_become_reference(clang::QualType type)
            {
                const clang::Type* canonical = type.getCanonicalType().getTypePtr();

                return canonical->isDependentType() && !canonical->isPointerType() &&
                       !canonical->isArrayType() && !canonical->isMemberPointerType() &&
                       !canonical->isRecordType() &&
                       !llvm::isa<clang::TemplateSpecializationType>(canonical);
            }

            // Whether the expression designates '*this' or a subobject of it, or — where
            // an address is wanted — points at one.
            static bool designates_own_object(const clang::Expr* value, bool address)
            {
                for (;;)
                {
                    if (value == nullptr)
                    {
                        return false;
                    }

                    value = strip(value);

                    // A glvalue where an address is wanted. An array decays to its first
                    // element, part of the object where the array is; anything else is a
                    // pointer about to be read — in a template's pattern, where the
                    // operand's type depends on a parameter, with no conversion to say so.
                    if (address && value->isGLValue())
                    {
                        if (!value->getType()->isArrayType())
                        {
                            return false;
                        }

                        address = false;
                        continue;
                    }

                    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(value))
                    {
                        if (cast->getCastKind() == clang::CK_LValueToRValue)
                        {
                            return false; // a value read out of an object
                        }

                        value   = cast->getSubExpr(); // an array's decay
                        address = false;
                        continue;
                    }

                    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(value))
                    {
                        if (unary->getOpcode() == clang::UO_Deref)
                        {
                            value   = unary->getSubExpr();
                            address = true;
                            continue;
                        }

                        if (unary->getOpcode() == clang::UO_AddrOf)
                        {
                            value   = unary->getSubExpr();
                            address = false;
                            continue;
                        }

                        return false;
                    }

                    // A subobject counts as the object, which is what makes this rule
                    // about more than 'return *this' — but only a non-static data member
                    // that is not a reference is one.
                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value))
                    {
                        const auto* field =
                            llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
                        if ((field == nullptr) || field->getType()->isReferenceType() ||
                            may_become_reference(field->getType()))
                        {
                            return false;
                        }

                        value   = member->getBase();
                        address = member->isArrow();
                        continue;
                    }

                    if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(value))
                    {
                        value   = element->getBase();
                        address = true;
                        continue;
                    }

                    return llvm::isa<clang::CXXThisExpr>(value);
                }
            }
        };

        // R344 · MISRA C++:2023 Rule 6.8.4 — a member function that hands back a
        // reference or pointer to its own object should be ref-qualified so that it
        // cannot be called on a temporary.
        //
        // The danger is immediate dangling rather than anything subtle: call such a
        // member on a temporary and the reference it returns outlives the object by the
        // end of the full expression. Ref-qualification is the language's own control
        // over that — a member qualified with '&' will not bind to a temporary at all.
        //
        // Two forms are appropriate, and the standard gives both:
        //
        //   1. non-const-lvalue-ref-qualified — '&' — which simply cannot be called on a
        //      temporary; or
        //   2. const-lvalue-ref-qualified — 'const &' — *together with* an
        //      rvalue-ref-qualified overload taking the same parameters, which is what
        //      the temporary then binds to instead.
        //
        // Note the second: 'const &' alone is not enough, because a temporary binds
        // happily to a const lvalue reference. It is the presence of the '&&' overload
        // that takes the call away from it.
        //
        // The rule is limited to a *direct* reference to the object, which is what keeps
        // it decidable; an indirect one after the lifetime has ended is Rule 6.8.1's.
        //
        // A defaulted assignment operator is not asked: nobody wrote a definition for
        // it, and the standard leaves its implicit 'return *this' to Rule 8.18.2. Sema
        // writes a body for one that is used, so the question is put to the definition
        // — which an out-of-line '= default' makes the only defaulted declaration.
        void RuleVisitor::check_this_returning_ref_qualifier(const clang::CXXMethodDecl* method)
        {
            const clang::FunctionDecl* definition = nullptr;

            if (!analysing_cpp() || (method->getBody(definition) == nullptr) ||
                method->isStatic() || definition->isDefaulted())
            {
                return;
            }

            const clang::QualType returned = method->getReturnType();
            if (!returned->isReferenceType() && !returned->isPointerType())
            {
                return;
            }

            ThisReturnFinder finder;
            finder.wants_address = returned->isPointerType();
            finder.TraverseStmt(method->getBody());

            if (!finder.found)
            {
                return;
            }

            if (method->getRefQualifier() == clang::RQ_LValue)
            {
                if (!method->isConst() || has_rvalue_overload(method))
                {
                    return;
                }
            }

            reporter.report(
                "R344", method->getLocation(),
                "This member hands back a reference to its own object but is not "
                "ref-qualified to stop it being called on a temporary — the reference "
                "would then outlive the object by the end of the full expression. "
                "Qualify it with '&', or with 'const &' alongside an '&&' overload for "
                "the temporary to bind to instead.");
        }

        // Whether the class declares the same function, with the same parameters, as an
        // rvalue-ref-qualified overload — which is what a temporary would bind to.
        bool RuleVisitor::has_rvalue_overload(const clang::CXXMethodDecl* method) const
        {
            const clang::CXXRecordDecl* owner = method->getParent();
            if (owner == nullptr)
            {
                return false;
            }

            const auto* candidate = static_cast<const clang::CXXMethodDecl*>(nullptr);

            for (const clang::CXXMethodDecl* other : owner->methods())
            {
                candidate = other;

                if ((candidate == method) ||
                    (candidate->getRefQualifier() != clang::RQ_RValue) ||
                    (candidate->getDeclName() != method->getDeclName()) ||
                    (candidate->getNumParams() != method->getNumParams()))
                {
                    continue;
                }

                if (same_parameter_types(candidate, method))
                {
                    return true;
                }
            }

            return false;
        }

        bool RuleVisitor::same_parameter_types(const clang::CXXMethodDecl* left,
                                               const clang::CXXMethodDecl* right) const
        {
            uint32_t index = 0U;

            for (index = 0U; index < left->getNumParams(); ++index)
            {
                if (!context.hasSameUnqualifiedType(left->getParamDecl(index)->getType(),
                                                    right->getParamDecl(index)->getType()))
                {
                    return false;
                }
            }

            return true;
        }

        // R311 · MISRA C++:2023 Rule 4.1.2 — a feature the C++ Standard has deprecated
        // should not be used.
        //
        // The rule's own reason is about direction of travel rather than about present
        // danger: a feature is deprecated when it has been superseded by something safer
        // or is held to behave undesirably, and what is deprecated in one revision is
        // liable to be **withdrawn** in the next. Code that uses one compiles today and
        // may not compile at all against the next toolchain.
        //
        // The rule points at Annex D of the C++ Standard, minus [depr.c.headers] — the C
        // library headers are explicitly *not* prohibited, since they provide what the
        // C++ ones do. Annex D is a long list and most of it is library surface rather
        // than syntax. What is implemented is the part a syntax tree names exactly:
        //
        //   - a **dynamic exception specification** — 'throw()' and 'throw( X )'
        //     [depr.except.spec], deprecated in C++11 and *removed* in C++20, so this is
        //     the clause most likely to stop a build outright; and
        //   - the **<codecvt>** header [depr.locale.stdcvt], which the standard names in
        //     its own example, reported on the preprocessor layer with the other headers.
        //
        // Not implemented, rather than approximated: the rest
        // of Annex D, which is a list of library entities that would have to be
        // enumerated by name and kept current with each revision, and the implicitly
        // declared copy operations of a class with a user-declared destructor
        // [depr.impldec] — that one is decidable but needs the whole class, and its
        // finding lands at the *use* rather than at the declaration.
        void RuleVisitor::check_deprecated_features(const clang::FunctionDecl* function)
        {
            if (!analysing_cpp())
            {
                return;
            }

            const auto* prototype = function->getType()->getAs<clang::FunctionProtoType>();
            if (prototype == nullptr)
            {
                return;
            }

            // Guarded, because an exception specification Clang has not worked out yet
            // dereferences null on being asked — the trap already recorded for R416.
            const clang::ExceptionSpecificationType kind = prototype->getExceptionSpecType();
            if ((kind != clang::EST_DynamicNone) && (kind != clang::EST_Dynamic))
            {
                return;
            }

            reporter.report(
                "R311", function->getLocation(),
                "This is a dynamic exception specification, which C++11 deprecated and "
                "C++17 removed the last of — 'throw()' means noexcept and 'throw( X )' is "
                "gone entirely. Write noexcept, which says the same thing and will still "
                "be there for the next toolchain.");
        }

        namespace
        {
            // R336's questions about one declaration lookup found, asked of the
            // instantiated tree of a class whose template has a dependent base.

            // The scope lookup treats a declaration as declared in: the scope holding an
            // unscoped enumeration, for one of its enumerators.
            const clang::DeclContext* lookup_scope_of(const clang::NamedDecl* found)
            {
                const clang::DeclContext* scope = found->getDeclContext();

                while ((scope != nullptr) && llvm::isa<clang::EnumDecl>(scope))
                {
                    scope = scope->getParent();
                }

                return (scope == nullptr) ? nullptr : scope->getRedeclContext();
            }

            // Whether lookup stopped at block scope: a local, a block-scope extern
            // declaration -- whose semantic context is the namespace although it was
            // found in the block -- or a using-declaration written in a function.
            bool found_at_block_scope(const clang::NamedDecl* found)
            {
                if (found->isLocalExternDecl())
                {
                    return true;
                }

                const clang::DeclContext* lexical = found->getLexicalDeclContext();

                return (lexical != nullptr) && lexical->isFunctionOrMethod();
            }

            // The class or class template a declaration denotes, looking through a
            // using-declaration and a typedef of a class: what two spellings must share to
            // name one entity.
            const clang::Decl* denoted_entity(const clang::NamedDecl* declaration)
            {
                const clang::NamedDecl* named = declaration;

                if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(named))
                {
                    named = shadow->getTargetDecl();
                }

                if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(named))
                {
                    const clang::QualType underlying = alias->getUnderlyingType();
                    if (!underlying.isNull())
                    {
                        const clang::CXXRecordDecl* target = underlying->getAsCXXRecordDecl();
                        if (target != nullptr)
                        {
                            named = target;
                        }
                    }
                }

                if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(named))
                {
                    if (const clang::ClassTemplateDecl* described =
                            record->getDescribedClassTemplate())
                    {
                        return described->getCanonicalDecl();
                    }

                    if (const auto* specialization =
                            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record))
                    {
                        return specialization->getSpecializedTemplate()->getCanonicalDecl();
                    }

                    return record->getCanonicalDecl();
                }

                return named->getCanonicalDecl();
            }

            // What one function's template holds at each name it calls, by the name's
            // location: an unresolved lookup, kept until the template is instantiated,
            // or a callee resolved where the template was defined.
            struct PatternCalls
            {
                std::unordered_map<clang::SourceLocation::UIntTy,
                                   const clang::UnresolvedLookupExpr*>
                                                                  unresolved;
                std::unordered_set<clang::SourceLocation::UIntTy> resolved;
            };

            class PatternCallCollector : public clang::RecursiveASTVisitor<PatternCallCollector>
            {
            public:
                explicit PatternCallCollector(PatternCalls& calls) : calls(calls)
                {
                }

                bool VisitCallExpr(clang::CallExpr* call)
                {
                    const clang::Expr* callee = call->getCallee();
                    if (callee == nullptr)
                    {
                        return true;
                    }

                    callee = callee->IgnoreParenImpCasts();

                    if (const auto* lookup =
                            llvm::dyn_cast<clang::UnresolvedLookupExpr>(callee))
                    {
                        if (!lookup->getQualifierLoc())
                        {
                            calls.unresolved[lookup->getNameLoc().getRawEncoding()] = lookup;
                        }
                    }
                    else if (const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(callee))
                    {
                        calls.resolved.insert(named->getLocation().getRawEncoding());
                    }

                    return true;
                }

            private:
                PatternCalls& calls;
            };

            // The declarations the using-declarations of one body bring in.
            class UsingCollector : public clang::RecursiveASTVisitor<UsingCollector>
            {
            public:
                explicit UsingCollector(std::set<const clang::Decl*>& targets)
                    : targets(targets)
                {
                }

                bool VisitUsingDecl(clang::UsingDecl* declaration)
                {
                    for (const clang::UsingShadowDecl* shadow : declaration->shadows())
                    {
                        targets.insert(shadow->getTargetDecl()->getCanonicalDecl());
                    }

                    return true;
                }

            private:
                std::set<const clang::Decl*>& targets;
            };

            // Walks the instantiated members of one class whose template has a dependent
            // base, and collects every unqualified name that lookup bound outside the class
            // while a base of the instantiated class declares a member of that name: the
            // name a class with an ordinary base would have found in the base.
            //
            // The binding made where the template was defined survives into the
            // instantiation -- a non-dependent name is the very node the template holds --
            // and the dependent base is a concrete class there, so one walk sees both
            // halves of the question. A name the instantiated base declares and lookup
            // bound outside the class can only have come past a base that was not
            // searched -- an ordinary base's member is found and bound where the template
            // is defined -- with one exception, which is passed over: the class's own name,
            // which its own scope holds as the injected-class-name before any base, from
            // its members and its local classes alike.
            class DependentBaseNameWalker
                : public clang::RecursiveASTVisitor<DependentBaseNameWalker>
            {
            public:
                struct Finding
                {
                    clang::SourceLocation location;
                    std::string           message;
                };

                DependentBaseNameWalker(clang::ASTContext&          context,
                                        const clang::CXXRecordDecl* root)
                    : context(context), sources(context.getSourceManager()), root(root)
                {
                }

                bool shouldVisitTemplateInstantiations() const
                {
                    return true;
                }

                // The base-clause is looked up outside the class, so nothing in it is the
                // rule's -- and the bases of a member class with it, a rare loss.
                bool TraverseCXXBaseSpecifier(const clang::CXXBaseSpecifier&)
                {
                    return true;
                }

                bool TraverseFunctionDecl(clang::FunctionDecl* function)
                {
                    enter(function);
                    const bool proceed = clang::RecursiveASTVisitor<
                        DependentBaseNameWalker>::TraverseFunctionDecl(function);
                    functions.pop_back();

                    return proceed;
                }

                bool TraverseCXXMethodDecl(clang::CXXMethodDecl* method)
                {
                    enter(method);
                    const bool proceed = clang::RecursiveASTVisitor<
                        DependentBaseNameWalker>::TraverseCXXMethodDecl(method);
                    functions.pop_back();

                    return proceed;
                }

                bool TraverseCXXConstructorDecl(clang::CXXConstructorDecl* constructor)
                {
                    enter(constructor);
                    const bool proceed = clang::RecursiveASTVisitor<
                        DependentBaseNameWalker>::TraverseCXXConstructorDecl(constructor);
                    functions.pop_back();

                    return proceed;
                }

                bool TraverseCXXDestructorDecl(clang::CXXDestructorDecl* destructor)
                {
                    enter(destructor);
                    const bool proceed = clang::RecursiveASTVisitor<
                        DependentBaseNameWalker>::TraverseCXXDestructorDecl(destructor);
                    functions.pop_back();

                    return proceed;
                }

                bool TraverseCXXConversionDecl(clang::CXXConversionDecl* conversion)
                {
                    enter(conversion);
                    const bool proceed = clang::RecursiveASTVisitor<
                        DependentBaseNameWalker>::TraverseCXXConversionDecl(conversion);
                    functions.pop_back();

                    return proceed;
                }

                // A generic lambda's body as traversed is still its template, where a call
                // whose argument has the lambda's own type is unresolved. The
                // specializations the instantiated code calls hold the call as it was
                // resolved, so they are walked too, each as a function of its own.
                bool TraverseLambdaExpr(clang::LambdaExpr* lambda)
                {
                    const bool proceed =
                        clang::RecursiveASTVisitor<DependentBaseNameWalker>::TraverseLambdaExpr(
                            lambda);

                    const clang::CXXMethodDecl* call_operator = lambda->getCallOperator();
                    const clang::FunctionTemplateDecl* generic =
                        (call_operator != nullptr)
                            ? call_operator->getDescribedFunctionTemplate()
                            : nullptr;
                    if (generic == nullptr)
                    {
                        return proceed;
                    }

                    for (clang::FunctionDecl* specialization : generic->specializations())
                    {
                        if (specialization->getBody() == nullptr)
                        {
                            continue;
                        }

                        functions.push_back(specialization);
                        TraverseStmt(specialization->getBody());
                        functions.pop_back();
                    }

                    return proceed;
                }

                // An out-of-line definition of a static data member: the part before its
                // name -- the template header, the type, the 'D<T>::' -- is looked up
                // outside the class, and only the initializer inside it.
                bool VisitVarDecl(clang::VarDecl* variable)
                {
                    const clang::VarDecl* pattern = variable->getTemplateInstantiationPattern();
                    if ((pattern != nullptr) && pattern->isOutOfLine())
                    {
                        excluded.emplace_back(pattern->getOuterLocStart(),
                                              pattern->getLocation());
                    }

                    return true;
                }

                bool VisitCallExpr(clang::CallExpr* call)
                {
                    const clang::Expr* callee = call->getCallee();
                    if (callee == nullptr)
                    {
                        return true;
                    }

                    const auto* named =
                        llvm::dyn_cast<clang::DeclRefExpr>(callee->IgnoreParenImpCasts());
                    if (named != nullptr)
                    {
                        callees.emplace(named, call->usesADL());
                    }

                    return true;
                }

                bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
                {
                    if (reference->hasQualifier() ||
                        !reference->getNameInfo().getName().isIdentifier())
                    {
                        return true;
                    }

                    const clang::NamedDecl* found = reference->getFoundDecl();
                    if (llvm::isa<clang::ParmVarDecl>(found) ||
                        llvm::isa<clang::NonTypeTemplateParmDecl>(found))
                    {
                        return true;
                    }

                    const auto called = callees.find(reference);
                    if (called != callees.end())
                    {
                        if (!call_bound_outside(reference, called->second))
                        {
                            return true;
                        }
                    }
                    else if (!outside(found))
                    {
                        return true;
                    }

                    check(reference->getLocation(), reference->getNameInfo().getName(), false,
                          found);

                    return true;
                }

                bool VisitTypedefTypeLoc(clang::TypedefTypeLoc location)
                {
                    if (location.getQualifierLoc())
                    {
                        return true;
                    }

                    const clang::NamedDecl* found = location.getDecl();
                    if (outside(found) && !names_root(found))
                    {
                        check(location.getNameLoc(), found->getDeclName(), true, found);
                    }

                    return true;
                }

                bool VisitUsingTypeLoc(clang::UsingTypeLoc location)
                {
                    if (location.getQualifierLoc())
                    {
                        return true;
                    }

                    const clang::NamedDecl* found = location.getDecl();
                    if (outside(found) && !names_root(found))
                    {
                        check(location.getNameLoc(), found->getDeclName(), true, found);
                    }

                    return true;
                }

                bool VisitTagTypeLoc(clang::TagTypeLoc location)
                {
                    if (location.getQualifierLoc() || location.isDefinition() ||
                        llvm::isa<clang::InjectedClassNameType>(location.getTypePtr()))
                    {
                        return true;
                    }

                    const clang::NamedDecl* found = location.getDecl();
                    if (!found->getDeclName().isIdentifier() || !outside(found) ||
                        names_root(found))
                    {
                        return true;
                    }

                    // An elaborated-type-specifier keeps no trace of the using-declaration
                    // that made its name visible, so after 'using lib::Widget;' in a block
                    // 'struct Widget *' reads as bound at namespace scope -- where lookup in
                    // fact stopped in the block.
                    if ((location.getTypePtr()->getKeyword() !=
                         clang::ElaboratedTypeKeyword::None) &&
                        introduced_in_a_block(found))
                    {
                        return true;
                    }

                    check(location.getNameLoc(), found->getDeclName(), true, found);

                    return true;
                }

                bool VisitTemplateSpecializationTypeLoc(
                    clang::TemplateSpecializationTypeLoc location)
                {
                    if (location.getQualifierLoc())
                    {
                        return true;
                    }

                    const clang::TemplateName  name = location.getTypePtr()->getTemplateName();
                    const clang::TemplateDecl* written = name.getAsTemplateDecl();
                    const clang::NamedDecl*    found   = name.getAsUsingShadowDecl();
                    if (found == nullptr)
                    {
                        found = written;
                    }

                    if ((found == nullptr) || llvm::isa<clang::TemplateTemplateParmDecl>(found))
                    {
                        return true;
                    }

                    // 'D<U>' written inside D names D's own template, which lookup found as
                    // the injected-class-name before any base.
                    if (names_enclosing_template(written) || !outside(found))
                    {
                        return true;
                    }

                    check(location.getTemplateNameLoc(), found->getDeclName(), true, found);

                    return true;
                }

                // A template parameter whose scope encloses the class -- the class
                // template's own, an enclosing class template's, a function template's
                // around a local class -- is hidden by an ordinary base's member of its
                // name, because the class scope and its bases are searched first. A
                // member template's own parameters are found before the class scope, so
                // no base hides them and they are passed over.
                bool
                VisitSubstTemplateTypeParmTypeLoc(clang::SubstTemplateTypeParmTypeLoc location)
                {
                    const clang::TemplateTypeParmDecl* parameter =
                        location.getTypePtr()->getReplacedParameter();
                    if ((parameter != nullptr) && parameter->getDeclName().isIdentifier() &&
                        encloses_root(location.getTypePtr()->getAssociatedDecl()))
                    {
                        check(location.getNameLoc(), parameter->getDeclName(), false,
                              parameter);
                    }

                    return true;
                }

                bool
                VisitSubstNonTypeTemplateParmExpr(clang::SubstNonTypeTemplateParmExpr* expr)
                {
                    const clang::NonTypeTemplateParmDecl* parameter = expr->getParameter();
                    if ((parameter != nullptr) && parameter->getDeclName().isIdentifier() &&
                        encloses_root(expr->getAssociatedDecl()))
                    {
                        check(expr->getExprLoc(), parameter->getDeclName(), false, parameter);
                    }

                    return true;
                }

                std::vector<Finding> findings;

            private:
                void enter(clang::FunctionDecl* function)
                {
                    functions.push_back(function);

                    // An out-of-line member's definition: what precedes its name is
                    // looked up outside the class.
                    const clang::FunctionDecl* pattern =
                        function->getTemplateInstantiationPattern();
                    if ((pattern != nullptr) && pattern->isOutOfLine())
                    {
                        excluded.emplace_back(pattern->getOuterLocStart(),
                                              pattern->getLocation());
                    }
                }

                // Lookup bound the name outside the class: at namespace scope, or in a
                // class enclosing it that is not one of its bases -- both searched only
                // after the class and its bases.
                bool outside(const clang::NamedDecl* found) const
                {
                    if (found_at_block_scope(found))
                    {
                        return false;
                    }

                    const clang::DeclContext* scope = lookup_scope_of(found);
                    if (scope == nullptr)
                    {
                        return false;
                    }

                    if (scope->isFileContext())
                    {
                        return true;
                    }

                    const auto* owner = llvm::dyn_cast<clang::CXXRecordDecl>(scope);
                    if (owner == nullptr)
                    {
                        return false;
                    }

                    for (const clang::DeclContext* enclosing = root->getParent();
                         enclosing != nullptr; enclosing     = enclosing->getParent())
                    {
                        if ((enclosing == owner) && !root->isDerivedFrom(owner))
                        {
                            return true;
                        }
                    }

                    return false;
                }

                // A name that denotes the class itself: found in the class's own scope as
                // its injected-class-name, before any base -- from inside its members and
                // its local classes alike.
                bool names_root(const clang::NamedDecl* found) const
                {
                    return denoted_entity(found) == denoted_entity(root);
                }

                bool names_enclosing_template(const clang::TemplateDecl* written) const
                {
                    if (written == nullptr)
                    {
                        return false;
                    }

                    const clang::Decl* wanted = written->getCanonicalDecl();

                    for (const clang::DeclContext* scope = root; scope != nullptr;
                         scope                           = scope->getParent())
                    {
                        const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(scope);
                        if ((record != nullptr) && (denoted_entity(record) == wanted))
                        {
                            return true;
                        }
                    }

                    return false;
                }

                // Whether the declaration a template parameter belongs to is the class or
                // one of the declarations enclosing it.
                bool encloses_root(const clang::Decl* associated) const
                {
                    if (associated == nullptr)
                    {
                        return false;
                    }

                    const clang::Decl* wanted = associated->getCanonicalDecl();

                    for (const clang::DeclContext* scope = root; scope != nullptr;
                         scope                           = scope->getParent())
                    {
                        if (clang::Decl::castFromDeclContext(scope)->getCanonicalDecl() ==
                            wanted)
                        {
                            return true;
                        }
                    }

                    return false;
                }

                // Whether a using-declaration in one of the functions being walked brings
                // in this declaration at block scope.
                bool introduced_in_a_block(const clang::NamedDecl* found)
                {
                    const clang::Decl* wanted = found->getCanonicalDecl();

                    for (const clang::FunctionDecl* function : functions)
                    {
                        if (block_introductions(function).count(wanted) != 0U)
                        {
                            return true;
                        }
                    }

                    return false;
                }

                const std::set<const clang::Decl*>&
                block_introductions(const clang::FunctionDecl* function)
                {
                    const auto known = introductions.find(function);
                    if (known != introductions.end())
                    {
                        return known->second;
                    }

                    std::set<const clang::Decl*>& introduced = introductions[function];

                    UsingCollector collector(introduced);
                    collector.TraverseStmt(function->getBody());

                    return introduced;
                }

                // A call in an instantiation, decided from its template. A callee resolved
                // there was bound where the template was defined, and is read like any
                // other name. An unresolved one was resolved here by ordinary lookup at
                // the definition and argument-dependent lookup now: what the definition
                // found says whether lookup stopped at block scope -- 'using std::swap;
                // swap( a, b );' -- or went on past the class. Without a template to ask,
                // a call argument-dependent lookup resolved is passed over rather than
                // guessed at.
                //
                // And the callee the instantiation holds must itself be outside the class.
                // Where the definition found nothing at all, the Microsoft extension
                // searches the dependent base once it is instantiated and binds the call
                // there -- 'instance()' in a singleton over SingletonBase<T> -- which is
                // what an ordinary base would have done, and passed over as every other
                // name that extension binds is.
                bool call_bound_outside(const clang::DeclRefExpr* reference, bool by_argument)
                {
                    const clang::SourceLocation::UIntTy at =
                        reference->getLocation().getRawEncoding();
                    const PatternCalls*                calls  = nullptr;
                    const clang::UnresolvedLookupExpr* lookup = nullptr;

                    for (auto function = functions.rbegin(); function != functions.rend();
                         ++function)
                    {
                        calls = pattern_calls(*function);
                        if (calls == nullptr)
                        {
                            continue;
                        }

                        if (calls->resolved.count(at) != 0U)
                        {
                            return outside(reference->getFoundDecl());
                        }

                        lookup = (calls->unresolved.count(at) != 0U) ? calls->unresolved.at(at)
                                                                     : nullptr;
                        if (lookup == nullptr)
                        {
                            continue;
                        }

                        for (const clang::NamedDecl* declaration : lookup->decls())
                        {
                            if (!outside(declaration))
                            {
                                return false;
                            }
                        }

                        return outside(reference->getFoundDecl());
                    }

                    return !by_argument && outside(reference->getFoundDecl());
                }

                const PatternCalls* pattern_calls(const clang::FunctionDecl* function)
                {
                    const clang::FunctionDecl* pattern =
                        function->getTemplateInstantiationPattern();
                    if ((pattern == nullptr) || (pattern->getBody() == nullptr))
                    {
                        return nullptr;
                    }

                    const auto known = patterns.find(pattern);
                    if (known != patterns.end())
                    {
                        return &known->second;
                    }

                    PatternCalls&        calls = patterns[pattern];
                    PatternCallCollector collector(calls);
                    collector.TraverseStmt(pattern->getBody());

                    return &calls;
                }

                bool in_excluded_range(clang::SourceLocation location) const
                {
                    for (const auto& range : excluded)
                    {
                        if (!sources.isBeforeInTranslationUnit(location, range.first) &&
                            sources.isBeforeInTranslationUnit(location, range.second))
                        {
                            return true;
                        }
                    }

                    return false;
                }

                // Whether a base of the class declares a member of this name that lookup
                // in the class would have found. A friend's declaration is not a member;
                // where a type is wanted only a type counts; and the base's own
                // injected-class-name, naming the same class or template the name already
                // denotes, gives the name no other meaning.
                bool declares_member(const clang::CXXRecordDecl* base,
                                     clang::DeclarationName name, bool type_only,
                                     const clang::NamedDecl* bound) const
                {
                    if ((base == nullptr) || !base->hasDefinition())
                    {
                        return false;
                    }

                    const clang::CXXRecordDecl* definition = base->getDefinition();

                    if (holds_member(definition, name, type_only, bound))
                    {
                        return true;
                    }

                    clang::CXXBasePaths paths(false, false, false);

                    return definition->lookupInBases(
                        [&](const clang::CXXBaseSpecifier* specifier, clang::CXXBasePath&)
                        {
                            const clang::CXXRecordDecl* further =
                                specifier->getType()->getAsCXXRecordDecl();

                            return (further != nullptr) && further->hasDefinition() &&
                                   holds_member(further->getDefinition(), name, type_only,
                                                bound);
                        },
                        paths);
                }

                bool holds_member(const clang::CXXRecordDecl* record,
                                  clang::DeclarationName name, bool type_only,
                                  const clang::NamedDecl* bound) const
                {
                    const uint32_t wanted = clang::Decl::IDNS_Ordinary | clang::Decl::IDNS_Tag |
                                            clang::Decl::IDNS_Member | clang::Decl::IDNS_Type;
                    const clang::CXXRecordDecl* injected = nullptr;

                    for (const clang::NamedDecl* member : record->lookup(name))
                    {
                        injected = llvm::dyn_cast<clang::CXXRecordDecl>(member);
                        if ((injected != nullptr) && injected->isInjectedClassName() &&
                            (denoted_entity(llvm::cast<clang::CXXRecordDecl>(
                                 injected->getParent())) == denoted_entity(bound)))
                        {
                            continue;
                        }

                        if ((member->getIdentifierNamespace() & wanted) == 0U)
                        {
                            continue;
                        }

                        if (type_only && !llvm::isa<clang::TypeDecl>(member) &&
                            !llvm::isa<clang::ClassTemplateDecl>(member) &&
                            !llvm::isa<clang::TypeAliasTemplateDecl>(member))
                        {
                            continue;
                        }

                        return true;
                    }

                    return false;
                }

                // The base the template names, as written there. A pack expansion among
                // the bases breaks the correspondence between the instantiation's bases
                // and the template's, and then no one base is named.
                std::string written_base(uint32_t index) const
                {
                    const clang::CXXRecordDecl* pattern =
                        root->getTemplateInstantiationPattern();
                    if ((pattern == nullptr) || (pattern->getNumBases() != root->getNumBases()))
                    {
                        return std::string();
                    }

                    for (const clang::CXXBaseSpecifier& base : pattern->bases())
                    {
                        if (base.isPackExpansion())
                        {
                            return std::string();
                        }
                    }

                    const clang::CXXBaseSpecifier& base = *(pattern->bases_begin() + index);
                    const clang::TypeSourceInfo*   type = base.getTypeSourceInfo();
                    if (type == nullptr)
                    {
                        return std::string();
                    }

                    const clang::CharSourceRange range = clang::CharSourceRange::getTokenRange(
                        type->getTypeLoc().getSourceRange());

                    return clang::Lexer::getSourceText(range, sources, context.getLangOpts())
                        .str();
                }

                void check(clang::SourceLocation location, clang::DeclarationName name,
                           bool type_only, const clang::NamedDecl* bound)
                {
                    if (location.isInvalid() || sources.isInSystemMacro(location) ||
                        in_excluded_range(location))
                    {
                        return;
                    }

                    // An instantiation manufactures nodes carrying the template's
                    // locations -- a substituted type at the letter of its parameter -- so
                    // a candidate counts only where the token written there is the name.
                    const clang::SourceLocation spelling = sources.getSpellingLoc(location);
                    const llvm::StringRef       written  = clang::Lexer::getSourceText(
                        clang::CharSourceRange::getTokenRange(spelling), sources,
                        context.getLangOpts());
                    const std::string identifier = name.getAsString();

                    if (written != identifier)
                    {
                        return;
                    }

                    const bool  parameter = llvm::isa<clang::TemplateTypeParmDecl>(bound) ||
                                            llvm::isa<clang::NonTypeTemplateParmDecl>(bound);
                    uint32_t    index     = 0U;
                    std::string text;
                    std::string which;

                    for (const clang::CXXBaseSpecifier& base : root->bases())
                    {
                        if (declares_member(base.getType()->getAsCXXRecordDecl(), name,
                                            type_only, bound))
                        {
                            text  = written_base(index);
                            which = text.empty()
                                        ? std::string("a base that depends on a template "
                                                      "parameter")
                                        : "the base '" + text +
                                              "', which depends on a template parameter";

                            findings.push_back(Finding{
                                location,
                                parameter
                                    ? "'" + identifier +
                                          "' names the template parameter here because " +
                                          which +
                                          ", is not searched where the template is defined. "
                                          "Once instantiated, that base declares a member "
                                          "named '" +
                                          identifier +
                                          "', and in a class whose base is not dependent the "
                                          "member would hide the parameter. Rename the "
                                          "parameter, or name the member through the base "
                                          "where it is meant."
                                    : "'" + identifier +
                                          "' is found outside the class here because " + which +
                                          ", is not searched where the template is defined. "
                                          "Once instantiated, that base declares a member "
                                          "named '" +
                                          identifier +
                                          "', which a class whose base is not dependent would "
                                          "have found first. Qualify the name to say which is "
                                          "meant -- the enclosing scope's, or the base's "
                                          "through this-> or the base's name." });
                        }

                        ++index;
                    }
                }

                clang::ASTContext&          context;
                clang::SourceManager&       sources;
                const clang::CXXRecordDecl* root;

                std::vector<clang::FunctionDecl*>                                    functions;
                std::vector<std::pair<clang::SourceLocation, clang::SourceLocation>> excluded;
                std::unordered_map<const clang::DeclRefExpr*, bool>                  callees;
                std::map<const clang::FunctionDecl*, PatternCalls>                   patterns;
                std::map<const clang::FunctionDecl*, std::set<const clang::Decl*>>
                    introductions;
            };

            // Whether the template a class was instantiated from has a base that depends on
            // one of its parameters.
            bool has_dependent_base(const clang::CXXRecordDecl* pattern)
            {
                for (const clang::CXXBaseSpecifier& base : pattern->bases())
                {
                    if (base.getType()->isDependentType())
                    {
                        return true;
                    }
                }

                return false;
            }
        } // namespace

        // R336 · MISRA C++:2023 Rule 6.4.3 — a name a dependent base declares must not be
        // resolved by unqualified lookup. Where a class template's base depends on a
        // template parameter, the base is not searched where the template is defined, so
        // an unqualified name the class does not declare itself binds to whatever the
        // enclosing scopes hold -- even when the base, once instantiated, has a member of
        // that name. A class with an ordinary base would have found the member. Two classes
        // written alike then mean different things, and nothing on the line says which.
        //
        // The standard judges per specialization, and the instantiation holds both halves:
        // the binding the definition made, which a non-dependent name keeps, and the base
        // as a concrete class. So the question is asked of every instantiated class whose
        // template has a dependent base, over the code the compiler instantiated for it. A
        // member nobody uses is not instantiated, and on a target that delays parsing
        // templates its definition is not even read, so what is checked is the code a
        // specialization actually contains. One message per place and base, naming the
        // base as the template writes it, so the specializations that reach one written
        // name are one finding.
        void RuleVisitor::check_dependent_base_lookup(const clang::CXXRecordDecl* record)
        {
            if (!analysing_cpp() || record->isDependentContext())
            {
                return;
            }

            const clang::CXXRecordDecl* pattern = record->getTemplateInstantiationPattern();
            if ((pattern == nullptr) ||
                context.getSourceManager().isInSystemHeader(pattern->getLocation()) ||
                !has_dependent_base(pattern))
            {
                return;
            }

            DependentBaseNameWalker walker(context, record);

            for (clang::Decl* member : record->decls())
            {
                walker.TraverseDecl(member);
            }

            for (const DependentBaseNameWalker::Finding& finding : walker.findings)
            {
                reporter.report("R336", finding.location, finding.message);
            }
        }

        // The initializer of a static data member defined outside its class template is in
        // the class's scope, and its instantiation is a declaration of its own that no walk
        // over the class's members reaches.
        void
        RuleVisitor::check_dependent_base_static_initializer(const clang::VarDecl* variable)
        {
            if (!analysing_cpp() || !variable->isStaticDataMember() ||
                (variable->getInit() == nullptr) ||
                (variable->getLexicalDeclContext() == variable->getDeclContext()) ||
                (variable->getTemplateInstantiationPattern() == nullptr))
            {
                return;
            }

            const auto* record =
                llvm::dyn_cast<clang::CXXRecordDecl>(variable->getDeclContext());
            if ((record == nullptr) || record->isDependentContext())
            {
                return;
            }

            const clang::CXXRecordDecl* pattern = record->getTemplateInstantiationPattern();
            if ((pattern == nullptr) ||
                context.getSourceManager().isInSystemHeader(pattern->getLocation()) ||
                !has_dependent_base(pattern))
            {
                return;
            }

            DependentBaseNameWalker walker(context, record);
            walker.TraverseDecl(const_cast<clang::VarDecl*>(variable));

            for (const DependentBaseNameWalker::Finding& finding : walker.findings)
            {
                reporter.report("R336", finding.location, finding.message);
            }
        }
    } // namespace detail
} // namespace envy_ast
