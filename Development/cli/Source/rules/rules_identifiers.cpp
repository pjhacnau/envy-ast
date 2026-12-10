/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_identifiers.cpp
* Description: Detectors for MISRA C:2025 chapter 5 (Identifiers) — the names a
*              program is allowed to declare.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <cctype>

#include "rule_visitor.hpp"
#include "significant_name.hpp"
#include "standard_library_names.hpp"

namespace envy_ast
{
    namespace detail
    {
        // R072 · MISRA C:2025 Rule 5.10 — a reserved identifier must not be declared.
        // The implementation is entitled to rely on these names meaning what the
        // Standard says they mean, and to treat them specially; reusing one makes the
        // program's behaviour undefined, with nothing in the source to show it.
        //
        // R065 · MISRA C:2025 Rule 5.3 — an identifier declared in an inner scope must
        // not hide one already visible from an outer scope.
        bool RuleVisitor::VisitNamedDecl(clang::NamedDecl* decl)
        {
            // Chapter 8: R082 (8.1) — a typedef whose type was left out. A typedef is not
            // a DeclaratorDecl, so this traversal is the only one that reaches it.
            if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(decl))
            {
                check_implicit_type(alias);

                // Chapter 18: R129 (18.8) — a typedef can declare a variable-length array
                // TYPE, and the rule bans the type rather than any particular object of
                // it: "there is no use of variable-length arrays that is compliant with
                // this rule". The typedef is the finding, not the object declared from
                // it, and this traversal is the only one that
                // reaches a typedef at all.
                check_variable_length_array(alias->getUnderlyingType(), alias->getLocation());

                // Chapter 8: R031 (8.14) and R034 (8.2) — a typedef writes a type, and
                // MISRA's own 8.2 example is a typedef of a function type with an unnamed
                // parameter.
                check_declared_type_restrict(alias, alias->getUnderlyingType());
                check_typedef_function_types(alias);

                // Directives: R207 (Dir 4.6) — a typedef of a basic numerical type whose
                // name states no width.
                check_basic_numeric_typedef(alias);
            }

            check_reserved_identifier(decl);

            // R334 (C++ 6.4.1) — a variable that hides one further out. Data members,
            // parameters and the enumerators of an unscoped enumeration all count as
            // variable declarations, which the amplification says outright.
            if (llvm::isa<clang::VarDecl>(decl) || llvm::isa<clang::FieldDecl>(decl) ||
                llvm::isa<clang::EnumConstantDecl>(decl))
            {
                const auto* enumerator = llvm::dyn_cast<clang::EnumConstantDecl>(decl);
                const auto* owner =
                    (enumerator == nullptr)
                        ? nullptr
                        : llvm::dyn_cast<clang::EnumDecl>(enumerator->getDeclContext());

                if ((owner == nullptr) || !owner->isScoped())
                {
                    note_shadowing_declaration(decl);
                }
            }

            // A variable a using-declaration brings in from a namespace is treated as
            // declared where the using-declaration is written, which the amplification
            // says outright. The shadow declarations it creates are implicit, so the
            // using-declaration itself is what is recorded, under the name it brings in.
            // Only a namespace's: 'using Base::count;' in a derived class names a member
            // the class already has and declares nothing, and was reported as a second
            // hiding declaration of it until 2026-10-17.
            if (const auto* introduced = llvm::dyn_cast<clang::UsingDecl>(decl))
            {
                bool                           names_variable = false;
                const clang::NamedDecl*        target         = nullptr;
                const clang::EnumConstantDecl* constant       = nullptr;
                const clang::EnumDecl*         enumeration    = nullptr;
                const clang::DeclContext*      home           = nullptr;

                for (const clang::UsingShadowDecl* shadow : introduced->shadows())
                {
                    target   = shadow->getTargetDecl();
                    constant = llvm::dyn_cast_or_null<clang::EnumConstantDecl>(target);
                    enumeration =
                        (constant == nullptr)
                            ? nullptr
                            : llvm::dyn_cast<clang::EnumDecl>(constant->getDeclContext());
                    home = (enumeration != nullptr) ? enumeration->getDeclContext()
                           : (target != nullptr)    ? target->getDeclContext()
                                                    : nullptr;
                    if ((home == nullptr) || !home->getRedeclContext()->isFileContext())
                    {
                        continue;
                    }

                    names_variable = names_variable ||
                                     llvm::isa_and_nonnull<clang::VarDecl>(target) ||
                                     ((enumeration != nullptr) && !enumeration->isScoped());
                }

                if (names_variable)
                {
                    note_shadowing_declaration(introduced);
                }
            }

            // R318 (C++ 5.10.1) — the wider form the C++ rule asks for. Not a twin:
            // where the two overlap the C++ statement is materially stricter.
            check_cpp_identifier_form(decl);
            check_shadowed_identifier(decl);
            if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(decl))
            {
                check_shadowed_tag(tag);
            }
            check_distinct_identifier(decl);
            check_macro_name_reuse(decl);

            return true;
        }

        // C has no scope objects in its syntax tree — a block is just a compound
        // statement — so the scopes a declaration is nested in have to be tracked as the
        // traversal goes. These three overrides are the only places a new scope opens in
        // C: a function's parameters, a braced block, and the declaration a for statement
        // may carry in its first clause.
        // Every per-function piece of state the traversal keeps, opened and closed in
        // one place.
        //
        // **This must be reached for member functions too, and that is not automatic.**
        // RecursiveASTVisitor dispatches on the dynamic type of a declaration, so a
        // CXXMethodDecl goes to TraverseCXXMethodDecl and *not* to TraverseFunctionDecl
        // — a constructor, destructor and conversion function likewise. Overriding only
        // the latter therefore skipped every member function silently, and the cost was
        // real: R342's reference half was **dead inside a class**, so 'int32_t & f() {
        // int32_t x; return x; }' was reported as a free function and not as a member.
        // Found by probing R334, not by any test.
        //
        // So the five entry points below all funnel through here.
        void RuleVisitor::enter_function_scope(clang::FunctionDecl* function)
        {
            // R065 (5.3) — a parameter of a definition hiding a file-scope name. Asked
            // before the function's own scope opens, which is what it is compared
            // against.
            check_shadowed_parameters(function);

            scopes.emplace_back();
            for (const clang::ParmVarDecl* parameter : function->parameters())
            {
                if (!parameter->getName().empty())
                {
                    scopes.back().ordinary.insert(parameter->getName().str());
                    check_scope_distinct(scopes.back(), NameSpaceKind::Ordinary, parameter);
                }
            }

            // R342 (C++ 6.8.2) reads this: whether a return hands back a reference or a
            // value is a property of the function, not of the expression. And whether a
            // throw leaves the function: a try around a local class's member is the
            // enclosing function's, and catches nothing the member throws.
            return_types.push_back(function->getReturnType());
            enclosing_try_depths.push_back(try_block_depth);
            try_block_depth = 0U;

            instantiated_functions.push_back(function->getTemplateSpecializationKind() !=
                                             clang::TSK_Undeclared);
            if (instantiated_functions.back())
            {
                ++instantiation_depth;
            }

            generated_functions.push_back(
                clang::isTemplateInstantiation(function->getTemplateSpecializationKind()));
            if (generated_functions.back())
            {
                ++generated_depth;
            }

            // R334 (C++ 6.4.1): one scope for the parameters and the body together,
            // which is the amplification's clause 3. The body's own compound statement
            // therefore does not open another — see TraverseCompoundStmt.
            enclosing_bodies.push_back(shadow_function_body);
            shadow_function_body = function->getBody();
            semantic_scope_counts.push_back(open_semantic_scopes(function));
            open_shadow_scope();
            for (const clang::ParmVarDecl* parameter : function->parameters())
            {
                note_shadowing_declaration(parameter);
            }
        }

        void RuleVisitor::leave_function_scope()
        {
            close_shadow_scope();
            for (uint32_t opened = semantic_scope_counts.back(); opened > 0U; --opened)
            {
                close_shadow_scope();
            }
            semantic_scope_counts.pop_back();
            shadow_function_body = enclosing_bodies.back();
            enclosing_bodies.pop_back();

            if (instantiated_functions.back())
            {
                --instantiation_depth;
            }
            instantiated_functions.pop_back();

            if (generated_functions.back())
            {
                --generated_depth;
            }
            generated_functions.pop_back();

            try_block_depth = enclosing_try_depths.back();
            enclosing_try_depths.pop_back();
            return_types.pop_back();
            scopes.pop_back();
        }

        bool RuleVisitor::TraverseFunctionDecl(clang::FunctionDecl* function)
        {
            enter_function_scope(function);
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseFunctionDecl(function);
            leave_function_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseCXXMethodDecl(clang::CXXMethodDecl* method)
        {
            enter_function_scope(method);
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCXXMethodDecl(method);
            leave_function_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseCXXConstructorDecl(clang::CXXConstructorDecl* constructor)
        {
            enter_function_scope(constructor);
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCXXConstructorDecl(
                    constructor);
            leave_function_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseCXXDestructorDecl(clang::CXXDestructorDecl* destructor)
        {
            enter_function_scope(destructor);
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCXXDestructorDecl(destructor);
            leave_function_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseCXXConversionDecl(clang::CXXConversionDecl* conversion)
        {
            enter_function_scope(conversion);
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCXXConversionDecl(conversion);
            leave_function_scope();

            return proceed;
        }

        // A class template instantiation, for the same reason as the function one
        // above: its members carry the pattern's source locations.
        bool RuleVisitor::TraverseCXXRecordDecl(clang::CXXRecordDecl* record)
        {
            const bool instantiated =
                record->getTemplateSpecializationKind() != clang::TSK_Undeclared;
            if (instantiated)
            {
                ++instantiation_depth;
            }

            const bool generated =
                clang::isTemplateInstantiation(record->getTemplateSpecializationKind());
            if (generated)
            {
                ++generated_depth;
            }

            // R334: a class is an inner scope, its bases are outer to it, and a member
            // function's body is inner to the class again — which falls out of pushing
            // the class scope around the whole traversal of it.
            open_shadow_scope();
            note_class_scope(record);

            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCXXRecordDecl(record);

            close_shadow_scope();

            if (generated)
            {
                --generated_depth;
            }

            if (instantiated)
            {
                --instantiation_depth;
            }

            return proceed;
        }

        // A static data member's definition instantiated from a class template, and a
        // variable template's instantiation, are code the compiler generated: see
        // in_generated_code. Neither passes through any traversal above.
        bool RuleVisitor::TraverseVarDecl(clang::VarDecl* variable)
        {
            const bool generated =
                clang::isTemplateInstantiation(variable->getTemplateSpecializationKind());
            if (generated)
            {
                ++generated_depth;
            }

            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseVarDecl(variable);

            if (generated)
            {
                --generated_depth;
            }

            return proceed;
        }

        bool RuleVisitor::TraverseVarTemplateSpecializationDecl(
            clang::VarTemplateSpecializationDecl* specialization)
        {
            const bool generated =
                clang::isTemplateInstantiation(specialization->getSpecializationKind());
            if (generated)
            {
                ++generated_depth;
            }

            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseVarTemplateSpecializationDecl(
                    specialization);

            if (generated)
            {
                --generated_depth;
            }

            return proceed;
        }

        bool RuleVisitor::TraverseCompoundStmt(clang::CompoundStmt* block)
        {
            scopes.emplace_back();

            // R334: the compound statement that *is* a function body shares the scope
            // already opened for the parameters, so it must not open a second one.
            const bool own_scope = (block != shadow_function_body);
            if (own_scope)
            {
                open_shadow_scope();
            }

            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseCompoundStmt(block);

            if (own_scope)
            {
                close_shadow_scope();
            }

            scopes.pop_back();

            return proceed;
        }

        // R334: the global scope is the outermost (clause 1). Its variables and the
        // enumerators of its unscoped enumerations are recorded in the order they are
        // declared, so a name declared after a function is not one the function's body
        // can find.
        bool RuleVisitor::TraverseTranslationUnitDecl(clang::TranslationUnitDecl* unit)
        {
            open_shadow_scope();
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseTranslationUnitDecl(unit);
            close_shadow_scope();

            return proceed;
        }

        // R334: a namespace introduces an inner scope (clause 2). A namespace opened again
        // is the same scope, so it starts from the variables it declared before; and the
        // members of an unnamed or an inline namespace are found from the scope around
        // it, so they join that scope when it closes.
        bool RuleVisitor::TraverseNamespaceDecl(clang::NamespaceDecl* space)
        {
            const clang::NamespaceDecl* original = space->getCanonicalDecl();

            open_shadow_scope();

            const auto earlier = namespace_variables.find(original);
            if (earlier != namespace_variables.end())
            {
                shadow_scopes.back() = earlier->second;
            }

            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseNamespaceDecl(space);

            const std::set<std::string> held = shadow_scopes.back();

            namespace_variables[original] = held;
            close_shadow_scope();

            if ((space->isAnonymousNamespace() || space->isInline()) && !shadow_scopes.empty())
            {
                shadow_scopes.back().insert(held.begin(), held.end());
            }

            return proceed;
        }

        // R334: a class template specialization is a class like any other, and the
        // traversal reaches it through a node of its own rather than through
        // TraverseCXXRecordDecl -- so until 2026-10-17 it opened no scope, and the data
        // members of every instantiation were recorded in the scope around the template,
        // where a parameter or a local of the same name further down read as hiding them
        // (spdlog's 'id' beside fmt's named_arg_info<Char>::id). One the project wrote --
        // an explicit or a partial specialization -- is a class scope with its members;
        // an instantiation's members were written once, in the template, and are asked
        // about there.
        bool RuleVisitor::TraverseClassTemplateSpecializationDecl(
            clang::ClassTemplateSpecializationDecl* specialization)
        {
            return traverse_specialization_scope(specialization, false);
        }

        bool RuleVisitor::TraverseClassTemplatePartialSpecializationDecl(
            clang::ClassTemplatePartialSpecializationDecl* specialization)
        {
            return traverse_specialization_scope(specialization, true);
        }

        bool RuleVisitor::traverse_specialization_scope(
            clang::ClassTemplateSpecializationDecl* record, bool partial)
        {
            const bool written = partial || (record->getSpecializationKind() ==
                                             clang::TSK_ExplicitSpecialization);

            open_shadow_scope();
            if (written)
            {
                note_class_scope(record);
            }
            else
            {
                ++shadow_generated;
            }

            const bool proceed =
                partial
                    ? clang::RecursiveASTVisitor<RuleVisitor>::
                          TraverseClassTemplatePartialSpecializationDecl(
                              llvm::cast<clang::ClassTemplatePartialSpecializationDecl>(record))
                    : clang::RecursiveASTVisitor<
                          RuleVisitor>::TraverseClassTemplateSpecializationDecl(record);

            if (!written)
            {
                --shadow_generated;
            }
            close_shadow_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseForStmt(clang::ForStmt* loop)
        {
            scopes.emplace_back();
            open_shadow_scope();
            const bool proceed = clang::RecursiveASTVisitor<RuleVisitor>::TraverseForStmt(loop);
            close_shadow_scope();
            scopes.pop_back();

            return proceed;
        }

        // R334, clause 6: a selection or iteration statement is a scope holding its
        // condition, its init-statement and what it controls. The two loops that are not
        // a for-statement, and the two selection statements, are the rest of that clause.
        bool RuleVisitor::TraverseWhileStmt(clang::WhileStmt* loop)
        {
            open_shadow_scope();
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseWhileStmt(loop);
            close_shadow_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseIfStmt(clang::IfStmt* statement)
        {
            open_shadow_scope();
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseIfStmt(statement);
            close_shadow_scope();

            return proceed;
        }

        bool RuleVisitor::TraverseSwitchStmt(clang::SwitchStmt* statement)
        {
            open_shadow_scope();
            const bool proceed =
                clang::RecursiveASTVisitor<RuleVisitor>::TraverseSwitchStmt(statement);
            close_shadow_scope();

            return proceed;
        }

        // R065 · MISRA C:2025 Rule 5.3 — the inner declaration hides the outer one, so a
        // reference that appears to name the outer identifier silently names the inner,
        // and a reader has to know the whole scope structure to tell which. Removing the
        // reuse removes the question.
        //
        // Only ordinary identifiers are compared. C keeps tags in a name space of their
        // own, so a 'struct count' does not hide an object called 'count' and reporting
        // it would be wrong; labels and members likewise have their own name spaces.
        void RuleVisitor::check_shadowed_identifier(const clang::NamedDecl* decl)
        {
            if (scopes.empty() || decl->isImplicit())
            {
                return; // not inside a function, or a declaration the compiler made
            }

            if (decl->getDeclContext()->isTranslationUnit())
            {
                // A file-scope declaration is not in an inner scope, whatever the
                // traversal happens to be inside — the function currently being walked
                // is itself one of these, and must not be found to hide its own name.
                return;
            }

            if (!is_ordinary_identifier(decl) || llvm::isa<clang::ParmVarDecl>(decl))
            {
                return; // parameters are recorded when the function's scope opens
            }

            const clang::IdentifierInfo* identifier = decl->getIdentifier();
            if (identifier == nullptr)
            {
                return;
            }

            // A name a system header's macro spells is the library's, though the macro
            // is expanded in the project's code; it is still recorded below, so a
            // declaration the project writes inside it is compared against it.
            const bool library_name =
                context.getSourceManager().isInSystemMacro(decl->getLocation());

            const std::string name(identifier->getName());

            // Every scope but the innermost is an outer one. A clash inside the current
            // scope is a redeclaration, which the language rejects on its own. A
            // file-scope name counts only once it has been declared: one that first
            // appears further down the file is not visible here, so nothing is hidden --
            // which until 2026-10-17 this did not ask, and reported a local declared
            // above the file-scope object of its name.
            collect_file_scope_names();
            bool hidden = declared_at_file_scope_before(file_names, name, decl->getLocation());
            for (std::size_t depth = 0U; (depth + 1U) < scopes.size() && !hidden; ++depth)
            {
                hidden = scopes[depth].ordinary.count(name) != 0U;
            }

            scopes.back().ordinary.insert(name);

            if (hidden && !library_name)
            {
                reporter.report("R065", decl->getLocation(), shadowed_identifier_message(name));
            }
        }

        // The identifiers that share C's ordinary name space: objects, functions,
        // typedef names and enumeration constants.
        bool RuleVisitor::is_ordinary_identifier(const clang::NamedDecl* decl)
        {
            return llvm::isa<clang::VarDecl>(decl) || llvm::isa<clang::FunctionDecl>(decl) ||
                   llvm::isa<clang::TypedefNameDecl>(decl) ||
                   llvm::isa<clang::EnumConstantDecl>(decl);
        }

        // R064 · MISRA C:2025 Rule 5.2 — reports two identifiers of one scope and
        // one name space that are not distinct.
        //
        // Where 5.3 is about one name hiding another, this is about two names a
        // conforming implementation need not tell apart at all: if they agree over the
        // characters it must honour, the program has two declarations of what may be one
        // identifier, and the behaviour is undefined.
        //
        // The rule stands aside in two cases, and says so: where *both* identifiers have
        // external linkage it defers to Rule 5.1, and where either is a macro name to
        // Rules 5.4 and 5.5. Macros never reach a syntax tree, so only the first needs
        // testing here.
        void RuleVisitor::check_distinct_identifier(const clang::NamedDecl* decl)
        {
            NameSpaceKind name_space = NameSpaceKind::Ordinary;
            if (decl->isImplicit() || (decl->getIdentifier() == nullptr) ||
                !classify_name_space(decl, name_space))
            {
                return;
            }

            if (name_space == NameSpaceKind::Member)
            {
                return; // members are compared per record, from VisitRecordDecl
            }

            if (llvm::isa<clang::ParmVarDecl>(decl))
            {
                // A parameter belongs to the scope its function opens, and is recorded
                // there — before the body's declarations arrive, which is the order the
                // language gives them.
                return;
            }

            if (at_file_scope(decl))
            {
                check_scope_distinct(file_scope, name_space, decl);
                return;
            }

            if (scopes.empty())
            {
                return; // a declaration in neither a tracked block nor at file scope
            }

            // A label has function scope wherever it is written, and C has no nested
            // functions, so the outermost tracked scope is always the function's.
            check_scope_distinct((name_space == NameSpaceKind::Label) ? scopes.front()
                                                                      : scopes.back(),
                                 name_space, decl);
        }

        // R064 for the member name space. Every structure and union has one of its own,
        // so its members are compared against each other and against nothing else.
        void RuleVisitor::check_distinct_members(const clang::RecordDecl* decl)
        {
            Scope members;

            for (const clang::FieldDecl* field : decl->fields())
            {
                if (!field->isImplicit() && (field->getIdentifier() != nullptr))
                {
                    check_scope_distinct(members, NameSpaceKind::Member, field);
                }
            }
        }

        // Records a declaration in a scope and reports it when some earlier declaration
        // in that same scope and name space is already indistinguishable from it.
        //
        // A repeat of the *same* spelling is passed over: that is a redeclaration of one
        // identifier, which the language allows in its own right and which this rule is
        // not about.
        void RuleVisitor::check_scope_distinct(Scope& scope, NameSpaceKind name_space,
                                               const clang::NamedDecl* decl)
        {
            const llvm::StringRef name = decl->getIdentifier()->getName();
            const std::string key = std::to_string(static_cast<uint32_t>(name_space)) + ':' +
                                    identifier_prefix(name);

            const auto existing = scope.distinct.find(key);
            if (existing == scope.distinct.end())
            {
                scope.distinct.emplace(key, name.str());
                return;
            }

            if (existing->second == name)
            {
                return; // the same identifier declared again
            }

            if ((name_space == NameSpaceKind::Ordinary) && has_external_linkage(decl))
            {
                // Both external is Rule 5.1's case. Only one side's linkage is known
                // here, so the earlier declaration is looked up rather than assumed —
                // a file-scope object and an extern function can share a scope.
                const clang::NamedDecl* other = nullptr;
                for (const clang::Decl* candidate : context.getTranslationUnitDecl()->decls())
                {
                    const auto* named = llvm::dyn_cast<clang::NamedDecl>(candidate);
                    if ((named != nullptr) && (named->getIdentifier() != nullptr) &&
                        (named->getName() == existing->second))
                    {
                        other = named;
                        break;
                    }
                }

                if ((other != nullptr) && has_external_linkage(other))
                {
                    return;
                }
            }

            reporter.report("R064", decl->getLocation(),
                            distinct_identifier_message(name, existing->second, name_space));
        }

        // Which of C's name spaces a declaration occupies, or false for a declaration
        // that occupies none of them (a parameter of a function *type*, say).
        bool RuleVisitor::classify_name_space(const clang::NamedDecl* decl,
                                              NameSpaceKind&          name_space)
        {
            if (is_ordinary_identifier(decl))
            {
                name_space = NameSpaceKind::Ordinary;
                return true;
            }

            if (llvm::isa<clang::TagDecl>(decl))
            {
                name_space = NameSpaceKind::Tag;
                return true;
            }

            if (llvm::isa<clang::LabelDecl>(decl))
            {
                name_space = NameSpaceKind::Label;
                return true;
            }

            if (llvm::isa<clang::FieldDecl>(decl))
            {
                name_space = NameSpaceKind::Member;
                return true;
            }

            return false;
        }

        // Whether a declaration sits at file scope. An enumeration constant is the case
        // worth spelling out: its declaration *context* is the enumeration, but the name
        // it introduces belongs to the scope the enumeration itself was declared in. And
        // in C a structure or union is no scope at all, so an enumeration declared in a
        // member's type at file scope gives its constants file scope too -- which this
        // read as "not file scope" until 2026-10-17, while Rule 5.3 already counted them
        // among the file-scope names. A member itself is in its record's name space, and
        // never at file scope.
        bool RuleVisitor::at_file_scope(const clang::NamedDecl* decl)
        {
            if (llvm::isa<clang::FieldDecl>(decl) || llvm::isa<clang::IndirectFieldDecl>(decl))
            {
                return false;
            }

            const bool c_language           = !decl->getASTContext().getLangOpts().CPlusPlus;
            const clang::DeclContext* scope = decl->getDeclContext();
            while ((scope != nullptr) && (llvm::isa<clang::EnumDecl>(scope) ||
                                          (c_language && llvm::isa<clang::RecordDecl>(scope))))
            {
                scope = scope->getParent();
            }

            return (scope != nullptr) && scope->isTranslationUnit();
        }

        bool RuleVisitor::has_external_linkage(const clang::NamedDecl* decl)
        {
            const auto* value = llvm::dyn_cast<clang::ValueDecl>(decl);

            return (value != nullptr) && (decl->getFormalLinkage() == clang::Linkage::External);
        }

        // An identifier that is not an external one takes the wider limit — and where
        // both sides are external this rule does not apply at all, so the wider limit is
        // the only one it ever needs. See significant_name.hpp.
        std::string RuleVisitor::identifier_prefix(llvm::StringRef name) const
        {
            return significant_prefix(
                name, internal_significant_characters(context.getLangOpts().C99));
        }

        std::string RuleVisitor::distinct_identifier_message(llvm::StringRef    name,
                                                             const std::string& other,
                                                             NameSpaceKind      name_space)
        {
            const char* where = "in this scope";
            switch (name_space)
            {
            case NameSpaceKind::Tag:
                where = "as a tag in this scope";
                break;
            case NameSpaceKind::Label:
                where = "as a label in this function";
                break;
            case NameSpaceKind::Member:
                where = "as a member of this structure or union";
                break;
            default:
                break;
            }

            return "'" + name.str() + "' is not distinct from '" + other + "', declared " +
                   where +
                   ": the two agree over every character an implementation is obliged to "
                   "treat as significant, so one of them may not name what it appears to.";
        }

        // R067 · MISRA C:2025 Rule 5.5 — an identifier must be distinct from every macro
        // name.
        //
        // A macro name and an identifier are resolved in different phases of translation
        // and by different machinery, so nothing forces them apart; a reader meeting the
        // name has to know which one is meant, and that depends on where in the file the
        // name appears and whether the definition still stands.
        //
        // Which is why the comparison is against every macro the unit *ever* defined,
        // rather than the ones in force at the declaration: the rule says so, and a name
        // released by #undef is exactly the one a reader is most likely to misread.
        void RuleVisitor::check_macro_name_reuse(const clang::NamedDecl* decl)
        {
            if (macros.defined_names.empty() || decl->isImplicit() ||
                (decl->getIdentifier() == nullptr))
            {
                return;
            }

            const llvm::StringRef name  = decl->getIdentifier()->getName();
            const auto            macro = macros.defined_names.find(identifier_prefix(name));
            if (macro == macros.defined_names.end())
            {
                return;
            }

            reporter.report("R067", decl->getLocation(),
                            macro_name_reuse_message(name, macro->second));
        }

        std::string RuleVisitor::macro_name_reuse_message(llvm::StringRef    name,
                                                          const std::string& macro)
        {
            if (macro == name)
            {
                return "The identifier '" + name.str() +
                       "' is also the name of a macro this unit defines; the two are "
                       "resolved in different phases of translation, so which one an "
                       "occurrence of the name refers to depends on where it is written.";
            }

            return "The identifier '" + name.str() + "' is not distinct from the macro name '" +
                   macro +
                   "': the two agree over every character an implementation is obliged "
                   "to treat as significant, so a reader cannot tell them apart even "
                   "though the compiler can.";
        }

        // The names this unit declares at file scope, in the ordinary and the tag name
        // spaces, each with where it is first declared; built once. Everything a
        // block-scope declaration could hide from outside its function is here, so the
        // walk over the scope stack only has to cover the function itself.
        //
        // An enumeration constant is a file-scope name although the enumeration is its
        // declaration context, and so is a tag declared inside a structure: C gives
        // both the scope of the declaration they are written in. Both were missing
        // until 2026-10-17, so a local named like a file-scope constant hid it
        // unreported.
        void RuleVisitor::collect_file_scope_names()
        {
            if (file_names_collected)
            {
                return;
            }

            file_names_collected = true;

            const clang::NamedDecl* named = nullptr;

            for (const clang::Decl* decl : context.getTranslationUnitDecl()->decls())
            {
                named = llvm::dyn_cast<clang::NamedDecl>(decl);
                if ((named != nullptr) && !named->isImplicit())
                {
                    note_file_scope_name(named);
                }
            }
        }

        // One file-scope declaration, and what it declares along with it in C: the
        // constants of an enumeration, and the tags written inside a structure.
        void RuleVisitor::note_file_scope_name(const clang::NamedDecl* decl)
        {
            const clang::IdentifierInfo* identifier = decl->getIdentifier();

            if (identifier != nullptr)
            {
                if (is_ordinary_identifier(decl))
                {
                    file_names.emplace(identifier->getName().str(), decl->getLocation());
                }
                else if (llvm::isa<clang::TagDecl>(decl))
                {
                    file_tags.emplace(identifier->getName().str(), decl->getLocation());
                }
            }

            if (const auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(decl))
            {
                for (const clang::EnumConstantDecl* constant : enumeration->enumerators())
                {
                    note_file_scope_name(constant);
                }

                return;
            }

            const auto* record = llvm::dyn_cast<clang::RecordDecl>(decl);
            if ((record == nullptr) || analysing_cpp())
            {
                return; // a C++ class is a scope of its own
            }

            const clang::TagDecl* nested = nullptr;

            for (const clang::Decl* member : record->decls())
            {
                nested = llvm::dyn_cast<clang::TagDecl>(member);
                if ((nested != nullptr) && !nested->isImplicit())
                {
                    note_file_scope_name(nested);
                }
            }
        }

        // Whether a name is declared at file scope earlier in the unit than a place.
        bool RuleVisitor::declared_at_file_scope_before(const FileScopeNames& names,
                                                        const std::string&    name,
                                                        clang::SourceLocation where)
        {
            const auto found = names.find(name);
            if (found == names.end())
            {
                return false;
            }

            const clang::SourceManager& sources = context.getSourceManager();

            return sources.isBeforeInTranslationUnit(sources.getExpansionLoc(found->second),
                                                     sources.getExpansionLoc(where));
        }

        // R065 · the same rule for a parameter, which C gives the scope of the function's
        // body: a parameter named like a file-scope object hides that object from the
        // whole body, which is the second case in the standard's own example. The
        // parameters were recorded for the body's declarations to be compared against,
        // and never compared themselves, until 2026-10-17. Only a function DEFINITION is
        // asked: a prototype's parameter has a scope that ends with its declarator, and
        // nothing can refer into it.
        void RuleVisitor::check_shadowed_parameters(const clang::FunctionDecl* function)
        {
            if (analysing_cpp() || !function->doesThisDeclarationHaveABody())
            {
                return; // C++ asks this as Rule 6.4.1 (R334)
            }

            collect_file_scope_names();

            std::string name;

            for (const clang::ParmVarDecl* parameter : function->parameters())
            {
                // A parameter whose name a system header's macro spells is the library's
                // -- `VENDOR_HANDLER( handle )` writing `int32_t count` -- however the
                // project's statics are named.
                if ((parameter->getIdentifier() == nullptr) || parameter->isImplicit() ||
                    context.getSourceManager().isInSystemMacro(parameter->getLocation()))
                {
                    continue;
                }

                name = parameter->getName().str();

                if (declared_at_file_scope_before(file_names, name, parameter->getLocation()))
                {
                    reporter.report("R065", parameter->getLocation(),
                                    shadowed_identifier_message(name));
                }
            }
        }

        // R065 · the tag name space. A structure, union or enumeration declared in a block
        // under a tag already visible from an outer scope is a new type hiding the outer
        // one, and MISRA counts it against this rule as well as against Rule 5.7 in the
        // latter's own example. A tag only *used* in the block names the outer type and
        // declares nothing, and a declaration Clang links to the outer one is the same
        // type again; neither is reported. An object or a typedef never hides a tag, nor
        // a tag one of them: C keeps the two name spaces apart.
        void RuleVisitor::check_shadowed_tag(const clang::TagDecl* decl)
        {
            if (analysing_cpp() || scopes.empty() || decl->isImplicit() ||
                (decl->getIdentifier() == nullptr) || (decl->getPreviousDecl() != nullptr))
            {
                return;
            }

            const clang::DeclContext* owner = decl->getDeclContext();
            while ((owner != nullptr) && owner->isRecord())
            {
                owner = owner->getParent(); // C gives a nested tag its structure's scope
            }

            if ((owner == nullptr) || !owner->isFunctionOrMethod())
            {
                return; // at file scope, which nothing encloses
            }

            const std::string name(decl->getName());

            collect_file_scope_names();
            bool hidden = declared_at_file_scope_before(file_tags, name, decl->getLocation());
            for (std::size_t depth = 0U; (depth + 1U) < scopes.size() && !hidden; ++depth)
            {
                hidden = scopes[depth].tags.count(name) != 0U;
            }

            scopes.back().tags.insert(name);

            if (hidden && !context.getSourceManager().isInSystemMacro(decl->getLocation()))
            {
                reporter.report("R065", decl->getLocation(), shadowed_tag_message(name));
            }
        }

        std::string RuleVisitor::shadowed_identifier_message(const std::string& name)
        {
            return "'" + name +
                   "' is already visible from an outer scope, and this declaration hides "
                   "it: a reference that looks like it names the outer one silently names "
                   "this instead. Give the inner declaration a name of its own.";
        }

        std::string RuleVisitor::shadowed_tag_message(const std::string& name)
        {
            return "The tag '" + name +
                   "' is already visible from an outer scope, and this declares a new type "
                   "under it: inside this block the tag names the new type, outside it the "
                   "old one. Give the inner type a tag of its own.";
        }

        //
        // A declaration a system header's macro spells is the implementation using a
        // name reserved to it, which is what the reservation is for: the Windows SDK's
        // FD_SET declares 'u_int __i;' inside every function that names it, and was
        // reported there until 2026-10-17. A macro argument the project passes is
        // spelled in the project's file and is still asked.
        void RuleVisitor::check_reserved_identifier(const clang::NamedDecl* decl)
        {
            if (decl->isImplicit())
            {
                return; // a declaration the compiler synthesised, not one written here
            }

            if (is_in_system_macro(decl->getLocation()))
            {
                return;
            }

            const clang::IdentifierInfo* identifier = decl->getIdentifier();
            if (identifier == nullptr)
            {
                return; // an unnamed structure, union or enumeration
            }

            // Where the name is declared. An enumeration constant takes the scope of the
            // declaration its enumeration is written in, though the enumeration is its
            // declaration context -- which this read as "not file scope" until
            // 2026-10-17, so 'enum { _e, fclose };' at file scope was never asked. A
            // parameter never has file scope, even the one of a function type, whose
            // context Clang makes the translation unit.
            const bool file_scope =
                !llvm::isa<clang::ParmVarDecl>(decl) &&
                (decl->getDeclContext()->isFileContext() ||
                 (llvm::isa<clang::EnumConstantDecl>(decl) && at_file_scope(decl)));

            const llvm::StringRef name = identifier->getName();
            if (is_reserved_identifier(name, file_scope, llvm::isa<clang::TagDecl>(decl)))
            {
                reporter.report("R072", decl->getLocation(), reserved_identifier_message(name));

                return;
            }

            // The guideline's underscore case has no scope: it applies to every
            // identifier that begins with an underscore, where the C Standard reserves
            // one followed by a lower-case letter or a digit at file scope only. So '_x'
            // as a local, a parameter -- of a definition, a prototype or a function type
            // -- a member, a tag, an enumeration constant or a label is reported wherever
            // it is declared, in words that do not claim the C Standard reserves it.
            // Until 2026-10-17 this read the C Standard's scope, and the user decided for
            // the guideline's reading.
            if (name.starts_with("_"))
            {
                reporter.report("R072", decl->getLocation(),
                                underscore_identifier_message(name));
            }
        }

        // A label is an identifier too, declared by its appearance, and the declaration
        // traversal never reaches its declaration -- so Rule 5.10's underscore case is
        // asked of it here.
        bool RuleVisitor::VisitLabelStmt(clang::LabelStmt* label)
        {
            check_reserved_identifier(label->getDecl());

            return true;
        }

        // Whether a name is one the C Standard reserves.
        //
        // The underscore rules are exact and cover the bulk of it: a name beginning with
        // two underscores, or with an underscore followed by an upper-case letter, is
        // reserved for any use; one beginning with a single underscore is reserved for
        // file scope, which is why the caller has to say where the declaration sits. The
        // guideline goes further and takes every name beginning with an underscore, at
        // any scope; the caller asks that half itself, in words of its own.
        //
        // The other half of the rule is the identifiers the library clause declares at
        // file scope, and since 2026-10-17 that is the complete list, edition by edition
        // (standard_library_names.hpp). Until then it was chapter 21's table of the
        // functions some rule bans, which knew neither 'abs' nor 'memset' and knew
        // 'memcpy_s', which is the bounds-checking annex's and not the library clause's,
        // and 'aligned_alloc' in a C99 unit, where it is the program's own. A tag is
        // reserved only as a tag, and an ordinary identifier only as one; a macro name
        // is not an identifier with file scope and is not asked here.
        bool RuleVisitor::is_reserved_identifier(llvm::StringRef name, bool at_file_scope,
                                                 bool is_tag) const
        {
            if (name.size() >= 2U)
            {
                if (name.starts_with("__"))
                {
                    return true;
                }

                if ((name[0] == '_') &&
                    (std::isupper(static_cast<unsigned char>(name[1])) != 0))
                {
                    return true;
                }
            }

            if (!at_file_scope)
            {
                // The remaining two clauses are both about file scope: a single leading
                // underscore is reserved there, and so are the identifiers Section 7
                // defines. A block-scope object named 'free' shadows the library
                // function but does not reuse a reserved name — the standard's wording
                // is specific about this, and treating it otherwise would report an
                // ordinary local variable.
                return false;
            }

            if (name.starts_with("_"))
            {
                return true;
            }

            const clang::LangOptions& language = context.getLangOpts();
            const LibraryEdition      edition  = language.C11   ? LibraryEdition::C11
                                                 : language.C99 ? LibraryEdition::C99
                                                                : LibraryEdition::C90;

            return is_standard_library_identifier(std::string_view(name.data(), name.size()),
                                                  edition, is_tag);
        }

        std::string RuleVisitor::underscore_identifier_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' begins with an underscore. The C Standard reserves such a name only "
                   "at file scope, but the guideline keeps every name that begins with one "
                   "for the implementation, wherever it is declared, so that none of the "
                   "program's names can be taken for one of the implementation's.";
        }

        std::string RuleVisitor::reserved_identifier_message(llvm::StringRef name)
        {
            return "'" + name.str() +
                   "' is a name the C Standard reserves, so an implementation may already "
                   "give it a meaning of its own; declaring it makes the program's "
                   "behaviour undefined with nothing in the source to show it.";
        }

        // R318 · MISRA C++:2023 Rule 5.10.1 — a user-defined identifier must have an
        // appropriate form.
        //
        // **Not a twin of MISRA C Rule 5.10, though both are about reserved names.** The
        // C rule reserves a leading underscore *at file scope* and names the library
        // defines; the C++ rule is materially stricter and adds clauses C has no
        // equivalent for. Where they overlap the C++ statement is the wider one, so
        // reporting through twin() would have quietly relaxed it.
        //
        // What is checked here, and each is exactly decidable:
        //
        //   - **a double underscore anywhere in the name**, not merely at the start,
        //     which is where this parts company with C most visibly: 'my__value' is
        //     reserved to the implementation in C++ and unremarkable to the C rule;
        //   - **a leading underscore**, in any scope rather than only at file scope;
        //   - the **named identifiers** the rule lists, which are the ones a program can
        //     legally declare and should not, because the language or the library
        //     already gives them a meaning — 'final' and 'override' are contextual
        //     keywords, 'defined' belongs to the preprocessor, and the rest are library
        //     type names; and
        //   - **declaring into namespace std, posix, or stdN**, which is undefined
        //     behaviour rather than merely unwise.
        //
        // Three clauses are **not** implemented, rather than approximated. Clauses 1 to 3
        // constrain identifiers written with universal-character-names against the Unicode
        // XID_Start and XID_Continue classes and require Normalization Form C; answering those
        // needs the UAX #44 tables, which is a data dependency this project does not have and
        // which only bites on non-ASCII identifiers. The macro character-set clause belongs to
        // the preprocessor layer, where the macro name exists.
        //
        // Template specializations are outside the rule by its own note: they introduce
        // no new identifier, they reuse one.
        void RuleVisitor::check_cpp_identifier_form(const clang::NamedDecl* declaration)
        {
            if (!analysing_cpp() || declaration->isImplicit())
            {
                return;
            }

            const clang::IdentifierInfo* identifier = declaration->getIdentifier();
            if (identifier == nullptr)
            {
                return; // an unnamed entity, or one whose name is not an identifier
            }

            if (is_template_specialization(declaration))
            {
                return;
            }

            const llvm::StringRef name = identifier->getName();

            if (name.contains("__"))
            {
                reporter.report("R318", declaration->getLocation(),
                                "'" + name.str() +
                                    "' contains a double underscore, which the language "
                                    "reserves to the implementation wherever it appears — "
                                    "not only at the start of a name. A name that "
                                    "collides with one the implementation already uses "
                                    "gives undefined behaviour, usually as a link-time "
                                    "surprise rather than a diagnostic.");
                return;
            }

            if (name.starts_with("_"))
            {
                reporter.report("R318", declaration->getLocation(),
                                "'" + name.str() +
                                    "' begins with an underscore. C++ reserves such names "
                                    "to the implementation in every scope, not only at "
                                    "file scope, and only a user-defined literal suffix "
                                    "may be spelled that way.");
                return;
            }

            if (is_listed_reserved_name(name))
            {
                reporter.report("R318", declaration->getLocation(),
                                "'" + name.str() +
                                    "' is a name the language or the library has already "
                                    "given a meaning, and this declaration takes it for "
                                    "something else. Whatever the surrounding code meant "
                                    "by the name, a reader has to work out which of the "
                                    "two is in scope at each use.");
                return;
            }

            check_reserved_namespace(declaration, name);
        }

        // Declaring into namespace std, posix, or stdN is undefined behaviour — the
        // implementation owns those names and is entitled to assume nothing else adds
        // to them.
        void RuleVisitor::check_reserved_namespace(const clang::NamedDecl* declaration,
                                                   llvm::StringRef         name)
        {
            const auto* space = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
                declaration->getDeclContext()->getRedeclContext());
            if ((space == nullptr) || (space->getIdentifier() == nullptr))
            {
                return;
            }

            const llvm::StringRef owner    = space->getName();
            bool                  reserved = (owner == "std") || (owner == "posix");

            // stdN, for any number N — the names a future revision may claim.
            if (!reserved && owner.starts_with("std") && (owner.size() > 3U))
            {
                reserved = llvm::all_of(
                    owner.drop_front(3U), [](char character)
                    { return std::isdigit(static_cast<unsigned char>(character)) != 0; });
            }

            if (reserved)
            {
                reporter.report("R318", declaration->getLocation(),
                                "'" + name.str() + "' is declared in namespace '" +
                                    owner.str() +
                                    "', which belongs to the implementation. Adding to it "
                                    "is undefined behaviour: the library is entitled to "
                                    "assume nothing else does.");
            }
        }

        // The identifiers the rule names one by one. Each is legal to declare and should
        // not be: two are contextual keywords, one belongs to the preprocessor, and the
        // rest are library type names.
        bool RuleVisitor::is_listed_reserved_name(llvm::StringRef name)
        {
            static const char* const RESERVED[] = {
                "defined",   "final",        "override", "clock_t", "div_t",
                "FILE",      "fpos_t",       "lconv",    "ldiv_t",  "mbstate_t",
                "ptrdiff_t", "sig_atomic_t", "size_t",   "time_t",  "tm",
                "va_list",   "wctrans_t",    "wctype_t", "wint_t"
            };

            for (const char* const candidate : RESERVED)
            {
                if (name == candidate)
                {
                    return true;
                }
            }

            return false;
        }

        // Whether a declaration is a specialization of a template, which the rule's own
        // note puts outside it: a specialization reuses an identifier rather than
        // introducing one.
        bool RuleVisitor::is_template_specialization(const clang::NamedDecl* declaration)
        {
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration))
            {
                return function->getTemplateSpecializationKind() != clang::TSK_Undeclared;
            }

            if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
            {
                return record->getTemplateSpecializationKind() != clang::TSK_Undeclared;
            }

            return false;
        }

        // R334 · MISRA C++:2023 Rule 6.4.1 — a variable declared in an inner scope must
        // not hide one declared in an outer scope. Where it does, a reference that looks
        // as though it names the outer variable silently names the inner one, and a
        // reader has to hold the whole scope structure in their head to tell which.
        //
        // **A dedicated scope stack, not the one chapter 5 keeps.** MISRA C Rule 5.3
        // asks the same question about *identifiers* under C's four name spaces; this
        // rule asks it about *variables* under C++'s scopes, and the two lists of what
        // introduces a scope do not match. Sharing the stack would have made each rule's
        // answer depend on the other's notion of scope, so this keeps its own — which
        // also means a C unit is untouched by any of it.
        //
        // The amplification's six scope rules are what this stack implements:
        //
        //   1/2. the global scope is outermost, and a block, namespace or class each
        //        introduce an inner one;
        //   3.   a function's parameters share the scope of its body — so the body's own
        //        compound statement does *not* open a further scope, which is the one
        //        piece that needs the traversal to know where it is;
        //   4.   a derived class is an inner scope with respect to its bases;
        //   5.   a member function's definition is inner to the class; and
        //   6.   a selection or iteration statement is a scope holding its condition,
        //        init-statement and controlled statements.
        //
        // Data members, function parameters and the enumerators of an unscoped
        // enumeration all count as variable declarations here, which the amplification
        // says outright.
        void RuleVisitor::open_shadow_scope()
        {
            shadow_scopes.emplace_back();
        }

        void RuleVisitor::close_shadow_scope()
        {
            if (!shadow_scopes.empty())
            {
                shadow_scopes.pop_back();
            }
        }

        // Records a name in the innermost scope, having first reported it if an
        // enclosing scope already holds it.
        //
        // The one exception the rule states is here: a constructor parameter may take a
        // member's name, provided it is used only to initialize that member. That idiom
        // is everywhere and poses no risk, because the two names never both matter at
        // once. **What is not checked is the proviso** — whether the parameter is really
        // used only for the initialization — so the exemption is applied to every
        // constructor parameter, a deliberate narrowing; checking
        // it needs the body, and the shape it would catch is vanishingly rare.
        //
        // Four kinds of declaration are in no scope this rule names, and were leaking into
        // the one around them until 2026-10-17: a parameter of a function type written in
        // a declarator -- a typedef, an alias, a pointer to function, a member that is one
        // -- or of a declaration that defines nothing, whose prototype scope ends with its
        // declarator (clause 3 gives a scope only to a definition's parameters); a member
        // of a class template instantiation, written once in the template and asked about
        // there; a declaration written outside the context it belongs to, as the
        // definition of a static data member is; and a block-scope extern declaration,
        // which names the variable outside rather than hiding it. Inside a template
        // instantiation nothing is asked either: the pattern is, and an instantiation's
        // dependent base would otherwise lend it members that name lookup in the template
        // never finds.
        void RuleVisitor::note_shadowing_declaration(const clang::NamedDecl* declaration)
        {
            if (!analysing_cpp() || shadow_scopes.empty() || declaration->isImplicit() ||
                !declaration->getDeclName().isIdentifier() || (shadow_generated > 0U) ||
                in_template_instantiation())
            {
                return;
            }

            const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(declaration);
            const auto* variable  = llvm::dyn_cast<clang::VarDecl>(declaration);

            if (((parameter != nullptr) && !is_parameter_of_definition(parameter)) ||
                ((variable != nullptr) && variable->isLocalExternDecl()) ||
                (declaration->getDeclContext() != declaration->getLexicalDeclContext()))
            {
                return;
            }

            const std::string name = declaration->getName().str();
            if (name.empty())
            {
                return;
            }

            if (!is_constructor_parameter(declaration))
            {
                for (std::size_t depth = shadow_scopes.size() - 1U; depth > 0U; --depth)
                {
                    if (shadow_scopes[depth - 1U].count(name) != 0U)
                    {
                        reporter.report(
                            "R334", declaration->getLocation(),
                            "'" + name +
                                "' hides a variable of the same name declared further out. "
                                "A reference that reads as though it names the outer one "
                                "silently names this one instead, so telling them apart "
                                "means holding the whole scope structure in mind.");
                        break;
                    }
                }
            }

            shadow_scopes.back().insert(name);
        }

        // The rule's own exception: a constructor parameter may share a member's name.
        bool RuleVisitor::is_constructor_parameter(const clang::NamedDecl* declaration)
        {
            const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(declaration);
            if (parameter == nullptr)
            {
                return false;
            }

            return llvm::isa_and_nonnull<clang::CXXConstructorDecl>(
                llvm::dyn_cast_or_null<clang::FunctionDecl>(
                    parameter->getParentFunctionOrMethod()));
        }

        // Whether a parameter is one of the parameters of a function definition, which is
        // the only parameter clause 3 gives a scope. A parameter of a function type
        // written inside a declarator has the enclosing context as its own, or the
        // function it is written in, without being one of that function's parameters.
        bool RuleVisitor::is_parameter_of_definition(const clang::ParmVarDecl* parameter)
        {
            const auto* function =
                llvm::dyn_cast<clang::FunctionDecl>(parameter->getDeclContext());
            if ((function == nullptr) || !function->isThisDeclarationADefinition())
            {
                return false;
            }

            const uint32_t index = parameter->getFunctionScopeIndex();

            return (index < function->getNumParams()) &&
                   (function->getParamDecl(index) == parameter);
        }

        // R334, clause 5: a member function defined outside its class is inner to the
        // class all the same, and a function defined outside its namespace is inner to
        // the namespace -- name lookup in its body finds both. The traversal reaches such
        // a definition where it is written, so the contexts it belongs to and is not
        // written inside are opened here, outermost first: a namespace with the variables
        // it has declared so far, a class with its data members and its bases'. Returns
        // how many were opened, for leave_function_scope to close.
        uint32_t RuleVisitor::open_semantic_scopes(const clang::FunctionDecl* function)
        {
            if (!analysing_cpp() ||
                (function->getDeclContext() == function->getLexicalDeclContext()))
            {
                return 0U;
            }

            std::vector<const clang::DeclContext*> lexical;
            std::vector<const clang::DeclContext*> semantic;
            const clang::NamespaceDecl*            space  = nullptr;
            const clang::CXXRecordDecl*            record = nullptr;
            uint32_t                               opened = 0U;
            std::map<const clang::NamespaceDecl*, std::set<std::string>>::const_iterator
                earlier;

            for (const clang::DeclContext* scope = function->getLexicalDeclContext();
                 scope != nullptr; scope         = scope->getParent())
            {
                lexical.push_back(scope->getPrimaryContext());
            }

            for (const clang::DeclContext* scope = function->getDeclContext();
                 (scope != nullptr) && !scope->isTranslationUnit(); scope = scope->getParent())
            {
                semantic.push_back(scope);
            }

            for (auto outer = semantic.rbegin(); outer != semantic.rend(); ++outer)
            {
                if (std::find(lexical.begin(), lexical.end(), (*outer)->getPrimaryContext()) !=
                    lexical.end())
                {
                    continue;
                }

                space  = llvm::dyn_cast<clang::NamespaceDecl>(*outer);
                record = llvm::dyn_cast<clang::CXXRecordDecl>(*outer);
                if (space != nullptr)
                {
                    open_shadow_scope();
                    ++opened;

                    earlier = namespace_variables.find(space->getCanonicalDecl());
                    if (earlier != namespace_variables.end())
                    {
                        shadow_scopes.back() = earlier->second;
                    }
                }
                else if (record != nullptr)
                {
                    open_shadow_scope();
                    ++opened;
                    note_class_scope(record);
                }
            }

            return opened;
        }

        // A class opens a scope holding its data members, and — clause 4 — its bases are
        // outer to it, so the members of a base are recorded first.
        void RuleVisitor::note_class_scope(const clang::CXXRecordDecl* record)
        {
            if (!analysing_cpp() || (record == nullptr) || !record->hasDefinition())
            {
                return;
            }

            for (const clang::CXXBaseSpecifier& base : record->getDefinition()->bases())
            {
                note_class_scope(base.getType()->getAsCXXRecordDecl());
            }

            for (const clang::FieldDecl* field : record->getDefinition()->fields())
            {
                if (field->getDeclName().isIdentifier() && !field->getName().empty())
                {
                    shadow_scopes.back().insert(field->getName().str());
                }
            }
        }
    } // namespace detail
} // namespace envy_ast
