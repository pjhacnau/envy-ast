/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_system.cpp
* Description: Whole-program ("System") rule engine — collect declarations of
*              file-scope objects per translation unit, merge them across the
*              program, and evaluate rules that compare declarations of the same
*              entity across files.
*
* Comment: This is the cross-translation-unit counterpart to the single-TU
*          RuleVisitor.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 10.12.2026    Iaroslav Zaikin      A bit-field width is
*                                    read only once it is
*                                    constant
********************************************************************************
*/

#include <cstdint>

#include <algorithm>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/StmtCXX.h>
#include <clang/AST/Type.h>
#include <clang/AST/TypeLoc.h>
#include <clang/Basic/FileEntry.h>
#include <clang/Basic/LangStandard.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TargetInfo.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Support/xxhash.h>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

#include "const_eval.hpp"
#include "direct_calls.hpp"
#include "rules.hpp"
#include "significant_name.hpp"
#include "system_rules.hpp"

namespace envy_ast
{
    namespace
    {
        // Fills a fact's alignment descriptor from the first _Alignas specifier on
        // the declaration (a second specifier is R038's concern, not this one). The
        // expression form records the evaluated value; the type form records the
        // type spelling — the two forms never compare equal.
        void describe_alignment(const clang::VarDecl* decl, clang::ASTContext& context,
                                SymbolFact& fact)
        {
            clang::Expr::EvalResult eval;
            for (const clang::AlignedAttr* attr : decl->specific_attrs<clang::AlignedAttr>())
            {
                if (!attr->isAlignas() || attr->isInherited())
                {
                    // Clang copies an alignment forward onto a redeclaration; only the
                    // specifier written on *this* declaration counts for 8.15.
                    continue;
                }
                fact.has_alignment = true;

                if (attr->isAlignmentExpr())
                {
                    const clang::Expr* expr = attr->getAlignmentExpr();
                    if (const_int(expr, eval, context))
                    {
                        fact.alignment_is_type = false;
                        fact.alignment_value   = eval.Val.getInt().getExtValue();
                    }
                }
                else
                {
                    fact.alignment_is_type = true;
                    fact.alignment_type    = attr->getAlignmentType()->getType().getAsString();
                }
                break;
            }
        }

        // A type as the declaration *spells* it, sugar and qualifiers intact.
        //
        // Sugar matters here and canonical types would defeat the rule: 'width_t' and
        // 'height_t' may both be int16_t and still break Rule 8.3, which the standard's
        // own example spells out. Clang gives Exception 1 for free in the other
        // direction — 'int', 'signed' and 'signed int' are one BuiltinType, so all three
        // print identically and no normalisation is needed.
        std::string spelling_of(clang::QualType type)
        {
            // An array's *bound* is neither a name nor a qualifier, and this rule asks
            // about those two. C deliberately allows a file-scope array to be declared
            // with an unknown bound and completed by its definition, so a header cannot
            // state the size without duplicating what the initializer already says —
            // Lua's `extern const char lua_ident[];` and SQLite's `sqlite3_version` are
            // both written exactly that way, and comparing the bound reported both.
            // The element type, where the qualifiers live, is compared as usual.
            const clang::ArrayType* array = type->getAsArrayTypeUnsafe();
            if (array != nullptr)
            {
                return spelling_of(array->getElementType()) + "[]";
            }

            return type.getAsString();
        }

        // Whether something outside the translation set addresses this declaration.
        //
        // 'used' and 'retain' say so outright: they exist to stop the compiler
        // discarding a definition nothing references. A 'section' attribute says it
        // another way — an object pinned to a named section is there so that a linker
        // script, a boot ROM or the hardware can find it, and the C program's own
        // references are beside the point.
        bool is_externally_anchored(const clang::Decl* decl)
        {
            return decl->hasAttr<clang::UsedAttr>() || decl->hasAttr<clang::RetainAttr>() ||
                   decl->hasAttr<clang::SectionAttr>() || decl->hasAttr<clang::WeakAttr>() ||
                   decl->hasAttr<clang::WeakRefAttr>();
        }

        // A declaration's type *as written in this declaration*.
        //
        // Not the same as getType(). Clang merges redeclarations, so a definition that
        // follows a prototype in the same translation unit can report the prototype's
        // spelling rather than its own — which silently hid the very mismatch this rule
        // is for. Across translation units there is nothing to merge, so the defect was
        // caught in a firmware build (where the two files are separate) and missed in a fixture
        // (where a header is included by the source). The TypeSourceInfo is what the
        // programmer actually typed.
        clang::QualType written_type(const clang::DeclaratorDecl* decl)
        {
            const clang::TypeSourceInfo* info = decl->getTypeSourceInfo();

            return (info != nullptr) ? info->getType() : decl->getType();
        }

        // Rule 8.3's view of a function: what it returns, what its parameters are called,
        // and how their types are written. Storage class is deliberately absent — the
        // amplification puts it outside the rule.
        void describe_interface(const clang::FunctionDecl* decl, bool is_cpp, SymbolFact& fact)
        {
            const clang::FunctionType* signature =
                written_type(decl)->getAs<clang::FunctionType>();
            const clang::QualType returned =
                (signature != nullptr) ? signature->getReturnType() : decl->getReturnType();

            fact.type_spelling = spelling_of(returned);
            fact.is_prototype  = decl->hasPrototype();

            fact.parameter_names.reserve(decl->getNumParams());
            fact.parameter_types.reserve(decl->getNumParams());

            for (const clang::ParmVarDecl* parameter : decl->parameters())
            {
                // An unnamed parameter records an empty name rather than being skipped:
                // Exception 2 excuses it from the *naming* requirement while its type
                // still has to agree, and dropping it would misalign the positions.
                fact.parameter_names.push_back(parameter->getNameAsString());

                // In C++ the top-level qualifier goes, because it is not part of the
                // function type and MISRA C++ Rule 6.9.1 compares the alias rather than
                // the qualification. In C it stays, because Rule 8.3 compares the
                // declaration as written and C has no such adjustment to appeal to.
                fact.parameter_types.push_back(spelling_of(
                    is_cpp ? parameter->getType().getUnqualifiedType() : parameter->getType()));
            }

            if (is_cpp)
            {
                fact.canonical_type = spelling_of(returned.getCanonicalType());
                fact.is_noreturn    = decl->isNoReturn();

                // isNothrow() insists the exception specification has been worked out,
                // which a defaulted special member's has not — and it dereferences null
                // rather than saying so. Ask what kind of specification it is first.
                const auto* prototype = decl->getType()->getAs<clang::FunctionProtoType>();
                if (prototype != nullptr)
                {
                    const clang::ExceptionSpecificationType kind =
                        prototype->getExceptionSpecType();

                    fact.is_noexcept = (kind != clang::EST_Unevaluated) &&
                                       (kind != clang::EST_Uninstantiated) &&
                                       prototype->isNothrow();
                }
            }
        }

        // How a C++ entity is told apart from the others that share its name.
        //
        // C needs nothing of the sort: a name at file scope is one entity. C++ overloads,
        // so the parameter list is part of the identity, and a member function may
        // additionally be qualified — 'at(size_t)' and 'at(size_t) const' are two
        // functions, and the const one is the whole reason a container has both. The
        // ref-qualifier does the same job for '&&' overloads.
        //
        // Canonical types, not the spelling: this asks *which entity*, and a declaration
        // that writes 'size_type' where another writes 'std::size_t' declares the same
        // one. Rule 6.9.1 asks the opposite question and reads parameter_types, which
        // keeps the sugar, so both questions stay answerable from the same fact.
        std::string signature_of(const clang::FunctionDecl* decl)
        {
            std::string text;

            // The *adjusted* parameter types, which is what the function type carries: a
            // top-level qualifier is not part of it, so 'h(Index)' and 'h(Index const)'
            // are one function and the standard's own Rule 6.9.1 example says so. Reading
            // the ParmVarDecls instead keeps the qualifier and splits the entity in two,
            // after which no rule that compares declarations ever sees the pair.
            // The *canonical* function type, not the written one. Clang keeps a
            // parameter's top-level qualifier on the written FunctionProtoType and drops
            // it only when the function type is canonicalised — so asking the written
            // type gives 'const int' for 'Index const', which splits one function into
            // two entities and silences every rule that compares its declarations.
            const auto* prototype =
                decl->getType().getCanonicalType()->getAs<clang::FunctionProtoType>();

            if (prototype != nullptr)
            {
                for (const clang::QualType parameter : prototype->getParamTypes())
                {
                    if (!text.empty())
                    {
                        text += ',';
                    }
                    text += parameter.getCanonicalType().getAsString();
                }

                // A variadic function is a different entity from the one without the
                // ellipsis.
                if (prototype->isVariadic())
                {
                    text += ",...";
                }
            }
            else
            {
                for (const clang::ParmVarDecl* parameter : decl->parameters())
                {
                    if (!text.empty())
                    {
                        text += ',';
                    }
                    text += parameter->getType().getCanonicalType().getAsString();
                }
            }

            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);
            if (method != nullptr)
            {
                if (method->getMethodQualifiers().hasConst())
                {
                    text += " const";
                }
                if (method->getMethodQualifiers().hasVolatile())
                {
                    text += " volatile";
                }
                if (method->getRefQualifier() == clang::RQ_LValue)
                {
                    text += " &";
                }
                else if (method->getRefQualifier() == clang::RQ_RValue)
                {
                    text += " &&";
                }
            }

            return text;
        }

        // Whether a declaration was generated from a template rather than written out.
        //
        // An explicit instantiation — 'template class Box<int32_t>;' — is a request that
        // the compiler produce the members, not a second definition of the class. Read as
        // one it looks like a definition in a second file whose contents differ from the
        // pattern's, which is exactly what Rule 6.2.1 exists to report; spdlog writes
        // fourteen of them and every one was reported twice. The same holds for an
        // implicit instantiation. The source that implements such an entity is the
        // template, and that is where the rules should be looking.
        //
        // A *partial* specialization is written out and is not an instantiation, however
        // Clang classifies it.
        bool is_generated_from_template(const clang::Decl* decl)
        {
            clang::TemplateSpecializationKind kind = clang::TSK_Undeclared;

            const auto* record   = llvm::dyn_cast<clang::CXXRecordDecl>(decl);
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl);
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(decl);

            if (record != nullptr)
            {
                if (llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(record))
                {
                    return false;
                }

                kind = record->getTemplateSpecializationKind();
            }
            else if (function != nullptr)
            {
                kind = function->getTemplateSpecializationKind();
            }
            else if (variable != nullptr)
            {
                kind = variable->getTemplateSpecializationKind();
            }

            return (kind == clang::TSK_ImplicitInstantiation) ||
                   (kind == clang::TSK_ExplicitInstantiationDeclaration) ||
                   (kind == clang::TSK_ExplicitInstantiationDefinition);
        }

        // What tells one template, or one specialization of it, from another of the same
        // name. See SymbolFact::template_key for why each half is needed.
        std::string template_key_of(const clang::Decl* decl)
        {
            std::string              text;
            llvm::raw_string_ostream stream(text);
            clang::PrintingPolicy    policy(decl->getASTContext().getLangOpts());

            const auto* specialization =
                llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(decl);
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl);

            if (specialization != nullptr)
            {
                clang::printTemplateArgumentList(
                    stream, specialization->getTemplateArgs().asArray(), policy);
            }
            else if (function != nullptr)
            {
                const clang::TemplateArgumentList* arguments =
                    function->getTemplateSpecializationArgs();
                if (arguments != nullptr)
                {
                    clang::printTemplateArgumentList(stream, arguments->asArray(), policy);
                }
            }

            const clang::TemplateParameterList* parameters = decl->getDescribedTemplateParams();
            if (parameters != nullptr)
            {
                const clang::NonTypeTemplateParmDecl* value = nullptr;

                stream << '[';
                for (const clang::NamedDecl* parameter : *parameters)
                {
                    value = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(parameter);
                    if (value != nullptr)
                    {
                        // The type is the discriminator the enable_if idiom relies on.
                        stream << value->getType().getCanonicalType().getAsString();
                    }
                    else if (llvm::isa<clang::TemplateTemplateParmDecl>(parameter))
                    {
                        stream << "template";
                    }
                    else
                    {
                        stream << "type";
                    }

                    stream << ',';
                }
                stream << ']';

                // A template's signature includes its return type; a function's does not.
                if (function != nullptr)
                {
                    stream << "->"
                           << function->getReturnType().getCanonicalType().getAsString();
                }
            }

            return stream.str();
        }

        // The entity key of the function this one overrides, or an empty string.
        //
        // Rule 13.3.3 reaches overrides as well as redeclarations, and an override is not
        // a redeclaration: it lives in a derived class, so its qualified name differs and
        // no amount of grouping by name brings the pair together. Clang knows the answer
        // while the hierarchy is in front of it, and nowhere else does, so the link is
        // recorded here as a key the whole-program phase can look up.
        //
        // The first overridden method is enough. Multiple inheritance can give several,
        // but the rule is about a parameter name being changed on the way down, and one
        // base to compare against shows that; taking them all would report the same
        // renaming once per base.
        std::string overridden_key_of(const clang::FunctionDecl* decl, uint32_t tu_id)
        {
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);
            if ((method == nullptr) || (method->size_overridden_methods() == 0U))
            {
                return std::string();
            }

            const clang::CXXMethodDecl* base = *method->begin_overridden_methods();

            return entity_key(SymbolKind::Function,
                              base->getFormalLinkage() == clang::Linkage::External, tu_id,
                              base->getQualifiedNameAsString(), signature_of(base),
                              template_key_of(base));
        }

        // How a C++ type is spelled in a fingerprint: canonically, as C++ spells it, and
        // with nothing in it that says where or how the type was first declared.
        //
        // No place: an unnamed class or union -- the anonymous union that shares storage
        // between two members -- prints by default as '(anonymous union at
        // <file>:<line>:<col>)', and the file is spelled as the include found it, so two
        // definitions written alike read as different wherever they were written in two
        // files, or included through two spellings. Its members are appended instead.
        //
        // No class-key: a canonical class type prints the keyword of the class's FIRST
        // declaration, so a unit that declares 'class Node;' before a header defining
        // 'struct Node' spelled every member pointing at it 'class Node *' and every
        // other unit 'struct Node *' -- one type, which the keyword of an elaborated
        // specifier does not change, read as two. A policy built for C prints the
        // keyword; one built for C++ does not, and the flag is set as well so that it is
        // not left to the constructor.
        clang::PrintingPolicy fingerprint_policy()
        {
            clang::LangOptions language;

            language.CPlusPlus = true;

            clang::PrintingPolicy policy{ language };

            policy.AnonymousTagLocations = false;
            policy.SuppressTagKeyword    = true;

            return policy;
        }

        // An enumeration's enumerators and their values, appended to a fingerprint.
        void append_enumerators(const clang::EnumDecl* enumeration, std::string& text)
        {
            for (const clang::EnumConstantDecl* value : enumeration->enumerators())
            {
                text += '|' + value->getNameAsString() + '=' +
                        llvm::toString(value->getInitVal(), 10, true);
            }
        }

        // A record's members, appended to a type's fingerprint: each member's name and
        // canonical type, a bit-field's width, and -- for a member of an unnamed class,
        // union or enumeration, which has no name to compare -- that type's own members
        // or enumerators, to a bounded depth. An unnamed enumeration has no place in its
        // spelling either, and its enumerators are what tells two of them apart.
        void append_fields(const clang::RecordDecl* record, const clang::PrintingPolicy& policy,
                           uint32_t depth, std::string& text)
        {
            const clang::Type*       element     = nullptr;
            const clang::RecordDecl* inner       = nullptr;
            const clang::EnumDecl*   enumeration = nullptr;

            for (const clang::FieldDecl* field : record->fields())
            {
                text += '|' + field->getNameAsString() + ' ' +
                        field->getType().getCanonicalType().getAsString(policy);

                // A width written in terms of a template parameter has no value until
                // the template is instantiated, and getBitWidthValue requires one: the
                // width's spelling stands in for it.
                if (field->isBitField())
                {
                    text += ':';
                    if (field->hasConstantIntegerBitWidth())
                    {
                        text += std::to_string(field->getBitWidthValue());
                    }
                    else
                    {
                        llvm::raw_string_ostream stream(text);
                        field->getBitWidth()->printPretty(stream, nullptr, policy);
                    }
                }

                element     = field->getType()->getBaseElementTypeUnsafe();
                inner       = element->getAsRecordDecl();
                enumeration = llvm::dyn_cast_or_null<clang::EnumDecl>(element->getAsTagDecl());
                if ((inner != nullptr) && (inner->getIdentifier() == nullptr) &&
                    (inner->getTypedefNameForAnonDecl() == nullptr) && (depth < 8U))
                {
                    text += '{';
                    append_fields(inner, policy, depth + 1U, text);
                    text += '}';
                }
                else if ((enumeration != nullptr) &&
                         (enumeration->getIdentifier() == nullptr) &&
                         (enumeration->getTypedefNameForAnonDecl() == nullptr))
                {
                    text += '{';
                    append_enumerators(enumeration, text);
                    text += '}';
                }
            }
        }

        // What a type definition consists of, in one string.
        //
        // MISRA C++ Rule 6.2.1's headline example is a struct defined in two files with
        // its members in a different order. Both definitions have the same name, the
        // same kind and the same member names; only the order differs, and the program
        // that results reads one function's 'x' out of another's 'y'. No name, linkage
        // or location fact can see that, so the contents are flattened here and compared
        // later.
        //
        // Canonical member types, because this asks whether the two definitions *are*
        // the same, not whether they are written the same way — that is Rule 6.9.1's
        // question and it reads a different field. Bases are included because a base
        // changes the layout as surely as a member does. No location: until 2026-10-18
        // an unnamed member's type carried the place it was written, and two identical
        // definitions in two files holding an anonymous union were a Rule 6.2.1
        // finding.
        std::string fingerprint_of(const clang::TagDecl* decl)
        {
            const clang::PrintingPolicy policy = fingerprint_policy();
            std::string                 text   = decl->getKindName().str();

            const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(decl);
            if (record != nullptr)
            {
                for (const clang::CXXBaseSpecifier& base : record->bases())
                {
                    text += "|:" + base.getType().getCanonicalType().getAsString(policy);
                }
            }

            const auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(decl);
            if (enumeration != nullptr)
            {
                append_enumerators(enumeration, text);

                return text;
            }

            const auto* fields = llvm::dyn_cast<clang::RecordDecl>(decl);
            if (fields != nullptr)
            {
                append_fields(fields, policy, 0U, text);
            }

            return text;
        }

        // Whether a function body holds something Clang's ODR hash would read as a
        // difference between two copies written alike: a literal the preprocessor made --
        // '__FILE__', '__LINE__', '__COUNTER__', a stringized or pasted token, an assert's
        // file name -- which is spelled in its scratch space and says where the copy was
        // compiled; a source-location builtin; or a lambda, whose closure type is a new
        // type in each.
        //
        // Since 2026-10-18 two more, because the units of a program are compared now as
        // well as two files (SymbolFact::unit_file), and two units reach one header
        // after different text of their own: a string literal any of whose pieces the
        // preprocessor made -- "at " __FILE__ begins with one it did not -- and a name it
        // made by pasting, a variable 'CONCAT( guard_, __COUNTER__ )' declares or a
        // reference to one, which counts the uses before it in its own unit.
        class UnstableBody : public clang::RecursiveASTVisitor<UnstableBody>
        {
        public:
            const clang::SourceManager* sources  = nullptr;
            bool                        unstable = false;

        public:
            bool VisitExpr(clang::Expr* expr)
            {
                const bool literal = llvm::isa<clang::StringLiteral>(expr) ||
                                     llvm::isa<clang::IntegerLiteral>(expr) ||
                                     llvm::isa<clang::CharacterLiteral>(expr) ||
                                     llvm::isa<clang::FloatingLiteral>(expr);

                if ((literal && made(expr->getBeginLoc())) ||
                    llvm::isa<clang::SourceLocExpr>(expr) || llvm::isa<clang::LambdaExpr>(expr))
                {
                    unstable = true;
                }

                const auto* text = llvm::dyn_cast<clang::StringLiteral>(expr);
                if (text != nullptr)
                {
                    for (uint32_t piece = 0U; piece < text->getNumConcatenated(); ++piece)
                    {
                        unstable = unstable || made(text->getStrTokenLoc(piece));
                    }
                }

                const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(expr);
                if (reference != nullptr)
                {
                    unstable = unstable || made(reference->getLocation());
                }

                const auto* member = llvm::dyn_cast<clang::MemberExpr>(expr);
                if (member != nullptr)
                {
                    unstable = unstable || made(member->getMemberLoc());
                }

                return !unstable;
            }

            bool VisitNamedDecl(clang::NamedDecl* decl)
            {
                unstable = unstable || made(decl->getLocation());

                return !unstable;
            }

        private:
            // A token the preprocessor wrote rather than the source.
            bool made(clang::SourceLocation at) const
            {
                return at.isValid() &&
                       sources->isWrittenInScratchSpace(sources->getSpellingLoc(at));
            }
        };

        // R330 (MISRA C++ Rule 6.2.1) -- what an inline function's definition is, for
        // comparing two of them written in two files, or compiled at one place in a
        // header by two units (SymbolFact::unit_file): Clang's own one-definition hash,
        // the one it uses to check two modules agree. A body that differs, a signature
        // that differs in what it means -- a call that resolves to another overload in
        // one unit -- and the two are told apart. Until 2026-10-17 an inline function had
        // no fingerprint at all, so two copies with different bodies were reported only
        // as written twice (R332), never as different.
        //
        // Empty -- not compared -- wherever the hash says more than the source does. A
        // template, a member of one and an instantiation: on the MSVC target a template's
        // body is parsed only when something needs it, and the hash differs between a
        // copy one unit instantiated and one it did not, as it does between two units that
        // instantiated different members. A defaulted or deleted function, whose body is
        // the compiler's. And a body UnstableBody refuses.
        //
        // is_written_inline_definition is the first half: the definition is one the
        // source wrote, outside any template, with a body the parse kept.
        bool is_written_inline_definition(const clang::FunctionDecl* decl)
        {
            if (!decl->isInlined() || !decl->isThisDeclarationADefinition() ||
                (decl->getBody() == nullptr) || decl->isInvalidDecl() || decl->isDefaulted() ||
                decl->isDeleted() || decl->isLateTemplateParsed() || decl->isTemplated() ||
                (decl->getTemplatedKind() != clang::FunctionDecl::TK_NonTemplate) ||
                decl->isDependentContext())
            {
                return false;
            }

            for (const clang::DeclContext* outer = decl->getDeclContext(); outer != nullptr;
                 outer                           = outer->getParent())
            {
                if (llvm::isa<clang::ClassTemplateSpecializationDecl>(outer) ||
                    outer->isDependentContext())
                {
                    return false;
                }
            }

            return true;
        }

        std::string odr_fingerprint_of(clang::FunctionDecl*        decl,
                                       const clang::SourceManager& sources)
        {
            if (!is_written_inline_definition(decl))
            {
                return std::string();
            }

            UnstableBody body;

            body.sources = &sources;
            static_cast<void>(body.TraverseStmt(decl->getBody()));
            if (body.unstable)
            {
                return std::string();
            }

            return "odr:" + std::to_string(decl->getODRHash());
        }

        // R330 (MISRA C++ Rule 6.2.1), the units' half -- an inline function's definition
        // as what it MEANS: its function type, its constructor's initializers and every
        // statement and expression of its body in order, each expression with its
        // canonical type, each name with the entity it resolved to, each literal with
        // its value.
        //
        // Clang's hash (odr_fingerprint_of) tells two units' copies apart, and between
        // units it says more than the source in one respect: it records how a name was
        // FOUND as well as what it names. A using-declaration is a type of its own to it,
        // so a header's 'size_t' read in a unit that wrote 'using std::size_t;' before the
        // include -- or that included <cstddef>, which on this target declares 'using
        // std::max_align_t;' at global scope -- hashes differently from the same 'size_t'
        // read through the typedef in another. Both name one entity and the definitions
        // are the same; here no sugar survives. Two copies are compared as different only
        // where this differs as well (report_units_disagree), so it can only ever take a
        // difference away.
        //
        // A parameter is named by its position and a local by its own name, never through
        // a qualified name that would print the enclosing function's written signature.
        // A body UnstableBody refuses has no hash, and never reaches this.
        class ResolvedText
        {
        public:
            const clang::ASTContext*     context = nullptr;
            const clang::PrintingPolicy* policy  = nullptr;
            std::string*                 text    = nullptr;

        public:
            // A statement and everything beneath it, in pre-order, each node's children
            // inside its parentheses. Iterative, because a deep expression would
            // otherwise cost a stack frame per level.
            void statement(const clang::Stmt* root)
            {
                std::vector<std::pair<const clang::Stmt*, bool>> pending;
                std::pair<const clang::Stmt*, bool>              top{ nullptr, false };
                std::vector<const clang::Stmt*>                  children;

                pending.emplace_back(root, false);
                while (!pending.empty())
                {
                    top = pending.back();
                    pending.pop_back();

                    if (top.second)
                    {
                        *text += ')';
                    }
                    else if (top.first == nullptr)
                    {
                        *text += '~';
                    }
                    else
                    {
                        *text += '(';
                        node(top.first);
                        pending.emplace_back(top.first, true);

                        children.assign(top.first->child_begin(), top.first->child_end());
                        for (auto child = children.rbegin(); child != children.rend(); ++child)
                        {
                            pending.emplace_back(*child, false);
                        }
                    }
                }
            }

            // A type, canonically.
            void type(clang::QualType given)
            {
                *text += given.isNull() ? std::string("<null>")
                                        : given.getCanonicalType().getAsString(*policy);
            }

            // The entity a name denotes.
            void name(const clang::NamedDecl* decl)
            {
                const auto* parameter = llvm::dyn_cast_or_null<clang::ParmVarDecl>(decl);

                if (decl == nullptr)
                {
                    *text += "<none>";
                }
                else if (parameter != nullptr)
                {
                    *text += "parameter " + std::to_string(parameter->getFunctionScopeIndex());
                }
                else if (decl->getDeclContext()->isFunctionOrMethod())
                {
                    *text += std::to_string(static_cast<uint32_t>(decl->getKind())) + ' ' +
                             decl->getNameAsString();
                }
                else
                {
                    llvm::raw_string_ostream stream(*text);

                    stream << static_cast<uint32_t>(decl->getKind()) << ' ';
                    decl->getNameForDiagnostic(stream, *policy, true);
                    stream.flush();
                }
            }

        private:
            // What one node is, beyond its children.
            void node(const clang::Stmt* statement)
            {
                const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
                const auto* reference  = llvm::dyn_cast<clang::DeclRefExpr>(statement);
                const auto* member     = llvm::dyn_cast<clang::MemberExpr>(statement);
                const auto* integer    = llvm::dyn_cast<clang::IntegerLiteral>(statement);
                const auto* character  = llvm::dyn_cast<clang::CharacterLiteral>(statement);
                const auto* floating   = llvm::dyn_cast<clang::FloatingLiteral>(statement);
                const auto* literal    = llvm::dyn_cast<clang::StringLiteral>(statement);
                const auto* boolean    = llvm::dyn_cast<clang::CXXBoolLiteralExpr>(statement);
                const auto* binary     = llvm::dyn_cast<clang::BinaryOperator>(statement);
                const auto* unary      = llvm::dyn_cast<clang::UnaryOperator>(statement);
                const auto* cast       = llvm::dyn_cast<clang::CastExpr>(statement);
                const auto* trait = llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(statement);
                const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(statement);
                const auto* creation  = llvm::dyn_cast<clang::CXXNewExpr>(statement);
                const auto* deletion  = llvm::dyn_cast<clang::CXXDeleteExpr>(statement);
                const auto* identity  = llvm::dyn_cast<clang::CXXTypeidExpr>(statement);
                const auto* argument  = llvm::dyn_cast<clang::CXXDefaultArgExpr>(statement);
                const auto* initial   = llvm::dyn_cast<clang::CXXDefaultInitExpr>(statement);
                const auto* declared  = llvm::dyn_cast<clang::DeclStmt>(statement);
                const auto* label     = llvm::dyn_cast<clang::LabelStmt>(statement);
                const auto* jump      = llvm::dyn_cast<clang::GotoStmt>(statement);
                const auto* handler   = llvm::dyn_cast<clang::CXXCatchStmt>(statement);

                // The class as a number. Stmt::getStmtClassName() reads a table it fills
                // on first use, marking it filled before it is, and the units are parsed
                // on several threads: a second one read a null name and faulted.
                *text += std::to_string(static_cast<uint32_t>(statement->getStmtClass()));

                if (expression != nullptr)
                {
                    *text += ' ';
                    type(expression->getType());
                    *text +=
                        '#' + std::to_string(static_cast<uint32_t>(expression->getValueKind()));
                }

                *text += ' ';
                if (reference != nullptr)
                {
                    name(reference->getDecl());
                }
                else if (member != nullptr)
                {
                    *text += member->isArrow() ? "->" : ".";
                    name(member->getMemberDecl());
                }
                else if (integer != nullptr)
                {
                    *text += llvm::toString(integer->getValue(), 10, false);
                }
                else if (character != nullptr)
                {
                    *text += std::to_string(character->getValue());
                }
                else if (floating != nullptr)
                {
                    *text += llvm::toString(floating->getValue().bitcastToAPInt(), 16, false);
                }
                else if (literal != nullptr)
                {
                    *text += std::to_string(literal->getByteLength()) + ':' +
                             literal->getBytes().str();
                }
                else if (boolean != nullptr)
                {
                    *text += boolean->getValue() ? "true" : "false";
                }
                else if (binary != nullptr)
                {
                    *text += binary->getOpcodeStr().str();
                }
                else if (unary != nullptr)
                {
                    *text += clang::UnaryOperator::getOpcodeStr(unary->getOpcode()).str();
                }
                else if (cast != nullptr)
                {
                    *text += cast->getCastKindName();
                }
                else if (trait != nullptr)
                {
                    *text += std::to_string(static_cast<uint32_t>(trait->getKind()));
                    if (trait->isArgumentType())
                    {
                        *text += ' ';
                        type(trait->getArgumentType());
                    }
                }
                else if (construct != nullptr)
                {
                    name(construct->getConstructor());
                    *text += ' ';
                    type(construct->getConstructor()->getType());
                }
                else if (creation != nullptr)
                {
                    name(creation->getOperatorNew());
                    *text += ' ';
                    type(creation->getAllocatedType());
                }
                else if (deletion != nullptr)
                {
                    name(deletion->getOperatorDelete());
                }
                else if ((identity != nullptr) && identity->isTypeOperand())
                {
                    type(identity->getTypeOperand(*context));
                }
                else if (argument != nullptr)
                {
                    name(argument->getParam());
                }
                else if (initial != nullptr)
                {
                    name(initial->getField());
                }
                else if (declared != nullptr)
                {
                    for (const clang::Decl* decl : declared->decls())
                    {
                        declaration(decl);
                    }
                }
                else if (label != nullptr)
                {
                    *text += label->getName();
                }
                else if ((jump != nullptr) && (jump->getLabel() != nullptr))
                {
                    *text += jump->getLabel()->getNameAsString();
                }
                else if (handler != nullptr)
                {
                    type(handler->getCaughtType());
                }
            }

            // One declaration a statement makes: its kind, name and type, how a variable
            // is stored, what an alias names and what a local class holds. A variable's
            // initializer is one of the statement's children.
            void declaration(const clang::Decl* decl)
            {
                const auto* named    = llvm::dyn_cast<clang::NamedDecl>(decl);
                const auto* value    = llvm::dyn_cast<clang::ValueDecl>(decl);
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(decl);
                const auto* alias    = llvm::dyn_cast<clang::TypedefNameDecl>(decl);
                const auto* tag      = llvm::dyn_cast<clang::TagDecl>(decl);

                *text += '[';
                *text += std::to_string(static_cast<uint32_t>(decl->getKind()));
                if (named != nullptr)
                {
                    *text += ' ' + named->getNameAsString();
                }
                if (value != nullptr)
                {
                    *text += ' ';
                    type(value->getType());
                }
                if (variable != nullptr)
                {
                    *text +=
                        ' ' +
                        std::to_string(static_cast<uint32_t>(variable->getStorageClass())) +
                        (variable->isConstexpr() ? " constexpr" : "");
                }
                if (alias != nullptr)
                {
                    *text += ' ';
                    type(alias->getUnderlyingType());
                }
                if ((tag != nullptr) && tag->isCompleteDefinition())
                {
                    *text += ' ' + fingerprint_of(tag);
                }
                *text += ']';
            }
        };

        // An inline function's definition as ResolvedText reads it, hashed: its function
        // type, a constructor's initializers -- the base or member each names and its
        // initializer -- and its body.
        std::string resolved_fingerprint_of(const clang::FunctionDecl* decl,
                                            const clang::ASTContext&   context)
        {
            const clang::PrintingPolicy policy = fingerprint_policy();
            const auto*  constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(decl);
            std::string  text;
            ResolvedText resolved;

            resolved.context = &context;
            resolved.policy  = &policy;
            resolved.text    = &text;

            resolved.type(decl->getType());

            if (constructor != nullptr)
            {
                for (const clang::CXXCtorInitializer* initializer : constructor->inits())
                {
                    text += "{";
                    if (initializer->isBaseInitializer())
                    {
                        resolved.type(clang::QualType(initializer->getBaseClass(), 0U));
                    }
                    else if (initializer->isAnyMemberInitializer())
                    {
                        resolved.name(initializer->getAnyMember());
                    }
                    else
                    {
                        text += "delegating";
                    }
                    resolved.statement(initializer->getInit());
                    text += '}';
                }
            }

            resolved.statement(decl->getBody());

            return "resolved:" + std::to_string(llvm::xxh3_64bits(text));
        }

        // Whether Rule 0.2.4 can see this function at all: one the rest of the program
        // has no way to call. The standard names four shapes, and each denies a caller
        // outside this unit or outside this class.
        bool is_unreachable_function(const clang::FunctionDecl* decl)
        {
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);

            // A virtual function is reachable through a base-class reference, and the
            // call site says nothing about which override it lands on. The standard
            // makes that point about the *private member* shape, and it holds for the
            // other three: an override of Clang's PPCallbacks::InclusionDirective lives
            // in an unnamed namespace and is called several thousand times a run, by
            // code that names only the base. All twelve of envy-ast's own overrides were
            // reported before this test existed.
            if ((method != nullptr) && method->isVirtual())
            {
                return false;
            }

            if (decl->getFormalLinkage() == clang::Linkage::Internal)
            {
                return true; // 'static' at namespace scope, or inside an unnamed namespace
            }

            // A private member is reachable only from the class and its friends.
            return (method != nullptr) && (method->getAccess() == clang::AS_private);
        }

        // The three things Rule 0.2.4 puts outside itself. A special member may not even
        // be written down — Clang generates the implicit ones — and a deleted function
        // exists precisely so that using it fails, which is a use of a different kind.
        bool is_exempt_from_unused(const clang::FunctionDecl* decl)
        {
            if (decl->isDeleted() || decl->isImplicit() || decl->hasAttr<clang::UnusedAttr>())
            {
                return true;
            }

            if (llvm::isa<clang::CXXConstructorDecl>(decl) ||
                llvm::isa<clang::CXXDestructorDecl>(decl))
            {
                return true;
            }

            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);

            return (method != nullptr) &&
                   (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator());
        }

        // Whether Rule 0.2.1 declines to speak about a variable at all.
        //
        // The guideline says a variable of class type with a user-provided constructor
        // or destructor counts as used, and gives the reason: a scoped lock is declared
        // for what its constructor and destructor do, and naming it again would be
        // pointless. Without this every std::lock_guard in a program is reported as an
        // object nothing reads or writes — which is true, and is the whole point of it.
        bool is_retained_object(const clang::VarDecl* decl)
        {
            if (decl->hasAttr<clang::UnusedAttr>())
            {
                return true;
            }

            const clang::CXXRecordDecl* type = decl->getType()->getAsCXXRecordDecl();
            if ((type == nullptr) || !type->hasDefinition())
            {
                return false;
            }

            const clang::CXXDestructorDecl* destructor = type->getDestructor();
            if ((destructor != nullptr) && destructor->isUserProvided())
            {
                return true;
            }

            for (const clang::CXXConstructorDecl* constructor : type->ctors())
            {
                if (constructor->isUserProvided())
                {
                    return true;
                }
            }

            return false;
        }

        // One physical file, named the same way however the source reached it.
        //
        // A presumed location carries the path as *spelled*: a header found through
        // -Iinc/GPIO as <gpio.h> and through -Iinc as <GPIO/gpio.h> yields two strings
        // for one file, and on Windows the two can even differ in separator. Every
        // whole-program question about files -- Rule 8.5's "declared in more than one
        // file", and the deduplication that keeps one fact per physical declaration --
        // has to compare identity rather than spelling, or a single header counts twice.
        //
        // The file entry's real path is that identity. Where there is none (a virtual
        // buffer, or a path that cannot be resolved) the spelling is the best available
        // answer and is used unchanged.
        std::string canonical_path(clang::SourceManager& manager, clang::SourceLocation loc,
                                   const std::string& spelled)
        {
            const clang::OptionalFileEntryRef entry =
                manager.getFileEntryRefForID(manager.getFileID(loc));
            if (!entry.has_value())
            {
                return spelled;
            }

            const llvm::StringRef real = entry->getFileEntry().tryGetRealPathName();

            return real.empty() ? entry->getName().str() : real.str();
        }

        /*
         *   Records what this unit *references*, which is the question the declaration
         *   facts cannot answer. One record per referenced name rather than per
         *   reference: SQLite names some symbols thousands of times, and 8.7 only ever
         *   asks which units mention a name and 8.9 which function does.
         *
         *   The enclosing function is tracked as the traversal goes, because 8.9 needs
         *   it and there is no other way to know: a DeclRefExpr says what it refers to,
         *   never from where.
         */
        class UsageCollector : public clang::RecursiveASTVisitor<UsageCollector>
        {
        public:
            clang::ASTContext* context = nullptr;
            uint32_t           tu_id   = 0U;
            bool               is_cpp  = false;

            std::unordered_map<std::string, UsageFact> seen;

            // In C++, a use can exist only inside an instantiation, and the commonest
            // shape of it is the one this very file is written in: CRTP. Every
            // SymbolCollector::Visit* below is called from
            // RecursiveASTVisitor<SymbolCollector>, from a template body that does not
            // exist until it is instantiated — so without this the collector's own
            // methods read as never called, and Rule 0.2.4 reported nine of them.
            //
            // C returns false and is unchanged: it has no templates to instantiate.
            bool shouldVisitTemplateInstantiations() const
            {
                return is_cpp;
            }

            bool TraverseFunctionDecl(clang::FunctionDecl* function)
            {
                const std::string outer = current_function;
                current_function        = function->getNameAsString();

                const bool proceed =
                    clang::RecursiveASTVisitor<UsageCollector>::TraverseFunctionDecl(function);

                current_function = outer;
                return proceed;
            }

            // A tag that is declared more than once is doing real work, whether or not
            // any *type* ever writes it. The opaque-handle idiom is the case:
            //
            //     typedef struct sqlite3_mutex sqlite3_mutex;   /* forward   */
            //     struct sqlite3_mutex { ... };                 /* elsewhere */
            //
            // The tag is what ties the two together — remove it and neither compiles —
            // so reporting it as unused would be advice that cannot be taken. That is a
            // different shape from the one Rule 2.4 is aimed at, where the tag appears
            // once, in the very typedef that introduces it, and the compliant form
            // simply leaves it out.
            bool VisitTagDecl(clang::TagDecl* decl)
            {
                if (decl->getPreviousDecl() != nullptr)
                {
                    note(decl->getNameAsString(), SymbolKind::Tag);
                }

                return true;
            }

            // A type is never named by a DeclRefExpr — it is written into a declarator,
            // and Clang records that as a TypeLoc. Rules 2.3 and 2.4 ask whether anything
            // ever writes the name, so this is the only surface that can answer them.
            bool VisitTypedefTypeLoc(clang::TypedefTypeLoc loc)
            {
                const clang::TypedefNameDecl* decl = loc.getDecl();
                if (decl != nullptr)
                {
                    note(decl->getNameAsString(), SymbolKind::Typedef);
                }

                return true;
            }

            bool VisitTagTypeLoc(clang::TagTypeLoc loc)
            {
                const clang::TagDecl* decl = loc.getDecl();
                if (decl == nullptr)
                {
                    return true;
                }

                // The tag written in its *own* declaration is not a use of it. The
                // standard is explicit: in
                //
                //     typedef struct record_t { ... } record1_t;
                //
                // record_t is non-compliant precisely because the only place it appears
                // is the typedef that introduces it, and the compliant form omits it.
                // Counting this TypeLoc would make every such tag look used and leave
                // the rule with nothing to say.
                if (decl->getLocation() == loc.getNameLoc())
                {
                    return true;
                }

                note(decl->getNameAsString(), SymbolKind::Tag);
                return true;
            }

            // A member is not named by a DeclRefExpr. 'bar.m5()' is a MemberExpr, and
            // MISRA C++ Rule 0.2.4 counts that as a use — the standard's own example
            // makes a private member called only by a friend compliant. C is left out
            // deliberately: a C MemberExpr names a struct field, which is not in the
            // fact set at all, and recording the field's name would tell Rules 8.7, 8.9
            // and 2.8 that a file-scope object of the same name is used.
            bool VisitMemberExpr(clang::MemberExpr* reference)
            {
                const clang::ValueDecl* decl = reference->getMemberDecl();
                if (!is_cpp || (decl == nullptr))
                {
                    return true;
                }

                if (llvm::isa<clang::CXXMethodDecl>(decl))
                {
                    note(decl->getNameAsString(), SymbolKind::Function);
                }
                else if (llvm::isa<clang::VarDecl>(decl))
                {
                    note(decl->getNameAsString(), SymbolKind::Object); // static data member
                }

                return true;
            }

            bool VisitDeclRefExpr(clang::DeclRefExpr* reference)
            {
                const clang::ValueDecl* decl = reference->getDecl();
                if (decl == nullptr)
                {
                    return true;
                }

                if (llvm::isa<clang::ParmVarDecl>(decl))
                {
                    return true; // a parameter is not a file-scope entity
                }

                if (llvm::isa<clang::VarDecl>(decl))
                {
                    note(decl->getNameAsString(), SymbolKind::Object);
                    note_c_linkage(decl, SymbolKind::Object);
                }
                else if (llvm::isa<clang::FunctionDecl>(decl))
                {
                    note(decl->getNameAsString(), SymbolKind::Function);
                    note_c_linkage(decl, SymbolKind::Function);
                }
                else if (is_cpp)
                {
                    // MISRA C++ Rule 0.2.3 counts an enumeration as used when *any* of
                    // its enumerators is, so a reference to one is a use of the type.
                    //
                    // C deliberately does not, and the difference is not an oversight in
                    // either standard: C's Rule 2.4 asks whether the *tag* is ever
                    // written, and in `enum e { A }; int x = A;` it is not — the
                    // compliant form there is an anonymous enumeration, which is advice
                    // that can actually be taken. Recording this for C would make every
                    // enum with a used constant look like a used tag and leave R054 with
                    // nothing to say.
                    if (const auto* enumerator = llvm::dyn_cast<clang::EnumConstantDecl>(decl))
                    {
                        const auto* enumeration =
                            llvm::dyn_cast<clang::EnumDecl>(enumerator->getDeclContext());
                        if (enumeration != nullptr)
                        {
                            note(enumeration->getNameAsString(), SymbolKind::Tag);
                        }
                    }
                }

                return true;
            }

        private:
            // A C++ unit naming an object or function of C language linkage that the
            // project declares -- 'extern "C" std::int32_t g_x;', or a C header's
            // declarations inside 'extern "C" { }' -- names the very entity a C unit
            // defines: one symbol, which the linker resolves across the two languages.
            // MISRA C's Rules 2.8, 8.7 and 8.9 ask whether, and from where, the program
            // uses it, and the C++ unit is part of that program; with the uses
            // partitioned by language and nothing crossing, 'g_x' used only from C++ was
            // reported as unused, and a function a C++ unit calls as one to make static,
            // which would break the link. So the use is recorded a second time, for the C
            // engine (UsageFact::c_linkage). A declaration in a system header is the
            // library's, which no C fact holds.
            void note_c_linkage(const clang::ValueDecl* decl, SymbolKind kind)
            {
                const auto* object   = llvm::dyn_cast<clang::VarDecl>(decl);
                const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl);
                const bool  linked_c = ((object != nullptr) && object->isExternC()) ||
                                       ((function != nullptr) && function->isExternC());

                if (!is_cpp || !linked_c ||
                    context->getSourceManager().isInSystemHeader(decl->getLocation()))
                {
                    return;
                }

                note(decl->getNameAsString(), kind, true);
            }

            void note(const std::string& name, SymbolKind kind, bool c_linkage = false)
            {
                if (name.empty())
                {
                    return;
                }

                const std::string key      = (c_linkage ? std::string("C:") : std::string()) +
                                             std::to_string(static_cast<uint32_t>(kind)) + ':' +
                                             name;
                const auto        existing = seen.find(key);

                if (existing == seen.end())
                {
                    UsageFact fact;
                    fact.name          = name;
                    fact.kind          = kind;
                    fact.tu_id         = tu_id;
                    fact.is_cpp        = is_cpp;
                    fact.c_linkage     = c_linkage;
                    fact.sole_function = current_function;
                    // A reference outside any function cannot be moved into one, which
                    // is exactly what 8.9 would otherwise suggest.
                    fact.many_functions = current_function.empty();
                    seen.emplace(key, std::move(fact));
                    return;
                }

                if (current_function.empty() ||
                    (existing->second.sole_function != current_function))
                {
                    existing->second.many_functions = true;
                }
            }

        private:
            std::string current_function;
        };

        // Records one fact per file-scope object or function declaration (external or
        // internal linkage), and per typedef and complete tag declaration. A block-scope
        // object is recorded with no linkage, and in a C unit so are a parameter -- of a
        // definition, a prototype or a function type -- a member, an enumeration constant
        // and a label (SymbolFact::reuse_only) -- all of them for Rules 5.8 and 5.9 alone.
        // Declarations in system headers are skipped.
        class SymbolCollector : public clang::RecursiveASTVisitor<SymbolCollector>
        {
        public:
            clang::ASTContext*          context     = nullptr;
            SymbolFacts*                out         = nullptr;
            const DirectiveDiagnostics* diagnostics = nullptr;
            uint32_t                    tu_id       = 0U;
            bool                        is_cpp      = false;

            // This unit, as a copy of a header's definition records it, or empty where
            // its copies are not to be compared (SymbolFact::unit_file).
            std::string unit_file;
            std::string unit_dialect;

            bool VisitVarDecl(clang::VarDecl* decl)
            {
                if (llvm::isa<clang::ParmVarDecl>(decl))
                {
                    // Every parameter: of a function definition, of a prototype, and of
                    // a function type. One of a prototype or a function type names
                    // nothing a body can refer to, but both rules forbid reusing the
                    // name for anything at all, and renaming it costs nothing -- the
                    // user's decision of 2026-10-17. Batch B6 compared them and its
                    // review took them back until it was taken.
                    note_reuse_only(decl);

                    return true;
                }

                // A block-scope object has no linkage, so locate() turns it away. Rules
                // 5.8 and 5.9 want it anyway: both compare a name that defines something
                // with linkage against every other identifier in the program, "even if it
                // denotes an object with no linkage". Nothing else here does.
                //
                // In C nothing else reads them, so one whose name a system header's macro
                // spells -- the library's, like the parameters note_reuse_only turns away
                // -- is not recorded. A C++ unit's are read by Rules 0.2.1 and 0.2.3 too,
                // and are kept.
                if (decl->getFormalLinkage() == clang::Linkage::None)
                {
                    SymbolFact local;
                    if (!decl->isImplicit() && !decl->getDeclContext()->isFileContext() &&
                        (is_cpp ||
                         !context->getSourceManager().isInSystemMacro(decl->getLocation())) &&
                        record(decl, local))
                    {
                        local.no_linkage = true;

                        // No linkage at all, and not a parameter — the definition of a
                        // limited-visibility variable.
                        local.limited_visibility = true;
                        local.retained_object    = is_cpp && is_retained_object(decl);
                        local.in_recovered_tree =
                            in_recovered_function(decl) || error_may_follow_here(decl);
                        out->push_back(std::move(local));
                    }

                    return true;
                }

                SymbolFact fact;
                if (!locate(decl, decl->getFormalLinkage(), fact))
                {
                    return true;
                }
                if (is_cpp && is_generated_from_template(decl))
                {
                    return true;
                }

                fact.is_function         = false;
                fact.limited_visibility  = !fact.external;
                fact.externally_anchored = is_externally_anchored(decl);
                fact.retained_object     = is_cpp && is_retained_object(decl);
                fact.template_key        = is_cpp ? template_key_of(decl) : std::string();
                // A constexpr object at namespace scope, and a static constexpr data
                // member, may be defined in a header included everywhere.
                fact.is_inline   = decl->isInline() || decl->isConstexpr();
                fact.is_template = decl->isTemplated();
                fact.has_implementation =
                    decl->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly;
                fact.at_namespace_scope = decl->getDeclContext()->isFileContext();
                fact.type_spelling      = spelling_of(written_type(decl));
                fact.canonical_type =
                    is_cpp ? spelling_of(written_type(decl).getCanonicalType()) : std::string();
                fact.is_definition =
                    decl->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly;
                fact.is_tentative =
                    decl->isThisDeclarationADefinition() == clang::VarDecl::TentativeDefinition;
                fact.in_recovered_tree = error_may_follow_here(decl);
                describe_alignment(decl, *context, fact);

                out->push_back(std::move(fact));
                return true;
            }

            bool VisitFunctionDecl(clang::FunctionDecl* decl)
            {
                if (is_cpp && is_generated_from_template(decl))
                {
                    return true;
                }

                SymbolFact fact;
                if (!locate(decl, decl->getFormalLinkage(), fact))
                {
                    return true;
                }
                fact.is_function         = true;
                fact.kind                = SymbolKind::Function;
                fact.externally_anchored = is_externally_anchored(decl);
                describe_interface(decl, is_cpp, fact);

                if (is_cpp)
                {
                    fact.signature = signature_of(decl);
                    fact.is_inline = decl->isInlined();
                    fact.is_template =
                        decl->isTemplated() ||
                        (decl->getTemplatedKind() != clang::FunctionDecl::TK_NonTemplate);
                    fact.unreachable_function = is_unreachable_function(decl);
                    fact.exempt_from_unused   = is_exempt_from_unused(decl);
                    fact.has_implementation   = decl->isThisDeclarationADefinition();
                    fact.at_namespace_scope   = decl->getDeclContext()->isFileContext();
                    fact.overridden_key       = overridden_key_of(decl, tu_id);
                    fact.template_key         = template_key_of(decl);
                    fact.definition_fingerprint =
                        odr_fingerprint_of(decl, context->getSourceManager());
                    note_unit(decl, fact);
                }
                // A C99 inline definition is not an external definition, so it does not
                // count toward 8.6's "exactly one definition".
                fact.is_definition =
                    decl->isThisDeclarationADefinition() && !decl->isInlineSpecified();

                // Rule 17.2 / C++ Rule 8.2.10 -- what the body calls. A template whose
                // body the MSVC target delayed parsing of has none to read.
                if (decl->doesThisDeclarationHaveABody() && (decl->getBody() != nullptr))
                {
                    describe_calls(decl, fact);
                }

                out->push_back(std::move(fact));
                return true;
            }

            // Typedefs and tags carry no linkage, so they are recorded through a path
            // that does not ask for one. Chapter 5's uniqueness rules need their names
            // alongside the objects' and functions'.
            bool VisitTypedefNameDecl(clang::TypedefNameDecl* decl)
            {
                SymbolFact fact;
                if (!record(decl, fact))
                {
                    return true;
                }
                fact.kind               = SymbolKind::Typedef;
                fact.limited_visibility = has_limited_visibility(decl);
                fact.is_template        = decl->isTemplated();

                // A C++ type is an entity that can be defined in more than one file, so
                // its key has to say whether the two files are talking about the same
                // one. C never asks: chapter 5's uniqueness rules compare names, not
                // entities, and the C engine keys every tag per unit — so the linkage is
                // recorded here only for C++, leaving the C group keys untouched.
                if (is_cpp)
                {
                    fact.external = decl->getFormalLinkage() == clang::Linkage::External;
                }

                // 'typedef struct Foo { … } Foo;' is the pair both 5.6 and 5.7 exempt:
                // the typedef names the very tag it is declared with.
                const clang::TagDecl* tag = decl->getUnderlyingType()->getAsTagDecl();
                fact.self_associated = (tag != nullptr) && (tag->getIdentifier() != nullptr) &&
                                       (tag->getName() == decl->getName());

                out->push_back(std::move(fact));
                return true;
            }

            bool VisitTagDecl(clang::TagDecl* decl)
            {
                // Only a *complete* declaration counts. A forward declaration and the
                // definition it precedes are one tag, and 5.7 says so explicitly.
                if ((decl->getIdentifier() == nullptr) || !decl->isCompleteDefinition())
                {
                    return true;
                }

                if (is_cpp && is_generated_from_template(decl))
                {
                    return true;
                }

                SymbolFact fact;
                if (!record(decl, fact))
                {
                    return true;
                }
                fact.kind               = SymbolKind::Tag;
                fact.limited_visibility = has_limited_visibility(decl);
                fact.is_template        = decl->isTemplated();
                fact.is_union           = decl->isUnion();

                if (is_cpp)
                {
                    fact.has_implementation     = true; // only complete definitions are here
                    fact.definition_fingerprint = fingerprint_of(decl);
                    fact.template_key           = template_key_of(decl);
                    fact.external = decl->getFormalLinkage() == clang::Linkage::External;

                    // A class or enumeration declared at block scope has NO linkage, so
                    // it is a distinct type from every other one however many share its
                    // name: two functions may each declare a 'Guard' and there is no
                    // relationship between them at all. entity_key needs to be told,
                    // because a local tag's qualified name is its bare name -- Clang does
                    // not name the enclosing function -- so without this the two group
                    // together and the one-implementation-site rules read them as one
                    // entity written out twice. That was two Required findings on
                    // ordinary C++, R330 alleging undefined behaviour that cannot arise.
                    //
                    // getFormalLinkage, and NOT getLinkageInternal or
                    // isExternallyVisible: a class local to an *inline* function answers
                    // VisibleNone internally and isExternallyVisible() == true, and that
                    // is precisely the shape this exists to fix -- a local class in an
                    // inline function in a header, which is what fmt's FMT_STRING_IMPL
                    // writes and what reported twice on spdlog. Only getFormalLinkage
                    // folds VisibleNone to None. Written either other way this looks
                    // right on a plain fixture and leaves the real defect in place.
                    //
                    // The is_cpp guard is load-bearing. A C block-scope tag measures
                    // Linkage::None as well, and the C engine reads no_linkage to drop
                    // facts from `linked` -- which feeds Rules 5.6 and 5.7, the two that
                    // exist to compare tag and typedef names across the program. Marking
                    // a C tag here would delete them from their own rules.
                    fact.no_linkage = decl->getFormalLinkage() == clang::Linkage::None;
                    note_unit(decl, fact);
                }

                out->push_back(std::move(fact));
                return true;
            }

            // Rules 5.8 and 5.9 -- the identifiers of a C unit that name no object and
            // have no linkage. See SymbolFact::reuse_only.
            bool VisitFieldDecl(clang::FieldDecl* decl)
            {
                note_reuse_only(decl);
                return true;
            }

            bool VisitEnumConstantDecl(clang::EnumConstantDecl* decl)
            {
                note_reuse_only(decl);
                return true;
            }

            // A label reaches no Visit of its own: the traversal meets it as the
            // statement it labels.
            bool VisitLabelStmt(clang::LabelStmt* statement)
            {
                note_reuse_only(statement->getDecl());
                return true;
            }

        private:
            // R330 (MISRA C++ Rule 6.2.1) -- which unit compiled this copy of a header's
            // definition, where the copy is one to compare with the other units' copies at
            // its place: a definition in a header with a fingerprint, in a unit whose
            // parse reported no error (SymbolFact::unit_file). A definition anchored
            // outside the program is not compared, as the definition-site rules do not
            // compare it.
            //
            // Only an entity of external linkage is one entity in every unit. One of
            // internal linkage -- a static function, a class in an unnamed namespace -- is
            // another entity in each, and so is a function whose parameter type is declared
            // in an unnamed namespace: Clang gives it unique external linkage, which
            // getFormalLinkage folds into external, but each unit's function takes its own
            // unit's type, two functions each defined once. The one entity with no linkage
            // that is one in every unit is a class local to an inline function of external
            // linkage, which belongs to that function's one definition (shared_scope_of).
            void note_unit(const clang::NamedDecl* decl, SymbolFact& fact) const
            {
                const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl);
                const auto* tag      = llvm::dyn_cast<clang::TagDecl>(decl);

                if (unit_file.empty() || !fact.in_header ||
                    fact.definition_fingerprint.empty() || fact.externally_anchored ||
                    decl->isInvalidDecl())
                {
                    return;
                }

                if (decl->getLinkageInternal() != clang::Linkage::External)
                {
                    fact.unit_scope = ((tag != nullptr) && fact.no_linkage)
                                          ? shared_scope_of(tag)
                                          : std::string();
                    if (fact.unit_scope.empty())
                    {
                        return;
                    }
                }

                fact.unit_file    = unit_file;
                fact.unit_dialect = unit_dialect;

                if (function != nullptr)
                {
                    fact.resolved_fingerprint = resolved_fingerprint_of(function, *context);
                }
            }

            // The entity key of the inline function a class with no linkage is local to,
            // where that function is one entity in every unit: written in the source, not
            // a template or in one, of external linkage, and not a lambda's call
            // operator, whose closure type is a new type in each unit. Empty otherwise.
            static std::string shared_scope_of(const clang::TagDecl* tag)
            {
                const auto* function =
                    llvm::dyn_cast<clang::FunctionDecl>(tag->getDeclContext());
                const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(function);

                if ((function == nullptr) || !is_written_inline_definition(function) ||
                    (function->getLinkageInternal() != clang::Linkage::External) ||
                    ((method != nullptr) && method->getParent()->isLambda()))
                {
                    return std::string();
                }

                return entity_key(SymbolKind::Function, true, 0U,
                                  function->getQualifiedNameAsString(), signature_of(function),
                                  template_key_of(function));
            }

            // One identifier Rules 5.8 and 5.9 compare a linked name against and nothing
            // else reads.
            void note_reuse_only(const clang::NamedDecl* decl)
            {
                if (is_cpp || (decl == nullptr) || decl->isImplicit() ||
                    (decl->getIdentifier() == nullptr))
                {
                    return;
                }

                // A name a system header's macro spells is the library's, wherever the
                // macro is expanded: `LIBCB_DECLARE( cb_t )` writes a function type whose
                // parameters the header names, in the project's file. record() asks where
                // the declaration landed, which is the expansion; this asks where the
                // name was written.
                if (context->getSourceManager().isInSystemMacro(decl->getLocation()))
                {
                    return;
                }

                SymbolFact fact;
                if (!record(decl, fact))
                {
                    return;
                }

                fact.no_linkage = true;
                fact.reuse_only = true;
                out->push_back(std::move(fact));
            }

            // Whether a block-scope variable belongs to a function the compiler could not
            // build whole, so that a reference to it may have been dropped with the
            // statement that held it (SymbolFact::in_recovered_tree).
            bool in_recovered_function(const clang::VarDecl* decl) const
            {
                const clang::DeclContext* owner = decl->getParentFunctionOrMethod();
                if ((diagnostics == nullptr) || (owner == nullptr))
                {
                    return false;
                }

                return built_with_errors(*diagnostics, context->getSourceManager(),
                                         clang::Decl::castFromDeclContext(owner));
            }

            // Whether an error of the parse may follow an object's definition: the
            // statement the compiler dropped for it, or anything after a fatal one, may
            // have held the object's only use (SymbolFact::in_recovered_tree). In a C++
            // unit any error of it, wherever it lies: an error before the object can
            // cost it a use as well, with no diagnostic of its own -- 'unknown_t
            // member;' in a class template makes every instantiation invalid, and a
            // declaration of one initialized with the object is dropped with the use in
            // it.
            bool error_may_follow_here(const clang::VarDecl* decl) const
            {
                if (diagnostics == nullptr)
                {
                    return false;
                }

                if (is_cpp)
                {
                    return !diagnostics->errors.empty();
                }

                return error_may_follow(*diagnostics, context->getSourceManager(),
                                        decl->getLocation());
            }

            // Whether a *type* has limited visibility in the sense of C++ Rule 0.2.3:
            // declared in block scope, or in an unnamed namespace. Either way nothing
            // outside this translation unit can name it.
            static bool has_limited_visibility(const clang::NamedDecl* decl)
            {
                const clang::DeclContext* owner = decl->getDeclContext();

                while (owner != nullptr)
                {
                    if (owner->isFunctionOrMethod())
                    {
                        return true; // block scope
                    }

                    const auto* space = llvm::dyn_cast<clang::NamespaceDecl>(owner);
                    if ((space != nullptr) && space->isAnonymousNamespace())
                    {
                        return true;
                    }

                    owner = owner->getParent();
                }

                return false;
            }

            // The calls a definition's body makes, as the edges of the program's call
            // graph, and whether one of them is to itself. See SymbolFact::callees.
            void describe_calls(const clang::FunctionDecl* decl, SymbolFact& fact)
            {
                detail::DirectCallFinder finder;
                finder.target = decl;
                finder.TraverseStmt(decl->getBody());

                fact.has_body     = true;
                fact.is_constexpr = is_cpp && decl->isConstexpr();
                fact.calls_itself = finder.calls_target && !fact.is_constexpr;

                std::unordered_set<const clang::FunctionDecl*> seen;
                std::string                                    key;

                for (const clang::FunctionDecl* callee : finder.callees)
                {
                    if (!seen.insert(callee->getCanonicalDecl()).second)
                    {
                        continue;
                    }

                    key = callee_key(callee);
                    if (!key.empty())
                    {
                        fact.callees.push_back(key);
                    }
                }

                std::sort(fact.callees.begin(), fact.callees.end());
                fact.callees.erase(std::unique(fact.callees.begin(), fact.callees.end()),
                                   fact.callees.end());
            }

            // The entity key a called function's own definition fact would carry, or an
            // empty string where no such fact can exist -- a function with no linkage, a
            // name that is not an identifier, or (in C++) one generated from a template
            // or declared in a system header. The parts are the ones VisitFunctionDecl
            // and record() fill, so the two keys are the same string by construction.
            std::string callee_key(const clang::FunctionDecl* callee) const
            {
                const clang::Linkage linkage = callee->getFormalLinkage();

                if (((linkage != clang::Linkage::External) &&
                     (linkage != clang::Linkage::Internal)) ||
                    !callee->getDeclName().isIdentifier() || callee->getName().empty())
                {
                    return std::string();
                }

                if (!is_cpp)
                {
                    return entity_key(SymbolKind::Function, linkage == clang::Linkage::External,
                                      tu_id, callee->getNameAsString(), std::string(),
                                      std::string());
                }

                if (is_generated_from_template(callee) ||
                    context->getSourceManager().isInSystemHeader(
                        context->getSourceManager().getExpansionLoc(callee->getLocation())))
                {
                    return std::string();
                }

                return entity_key(SymbolKind::Function, linkage == clang::Linkage::External,
                                  tu_id, callee->getQualifiedNameAsString(),
                                  signature_of(callee), template_key_of(callee));
            }

            // Fills the common fields (name, linkage, tu, location); returns false to
            // skip a decl with no linkage, an unusable location, or a system header.
            bool locate(const clang::NamedDecl* decl, clang::Linkage linkage, SymbolFact& fact)
            {
                if (linkage != clang::Linkage::External && linkage != clang::Linkage::Internal)
                {
                    return false; // no linkage (a block-scope local) — out of scope
                }

                if (!record(decl, fact))
                {
                    return false;
                }

                fact.external = (linkage == clang::Linkage::External);
                return true;
            }

            // The part of the above that has nothing to do with linkage: a usable
            // location outside the system headers, and a name. Typedefs and tags have no
            // linkage at all, so they come through here directly.
            bool record(const clang::NamedDecl* decl, SymbolFact& fact)
            {
                clang::SourceManager&       manager = context->getSourceManager();
                const clang::SourceLocation loc = manager.getExpansionLoc(decl->getLocation());
                if (loc.isInvalid() || manager.isInSystemHeader(loc))
                {
                    return false; // a library declaration is not the project's to fix
                }
                const clang::PresumedLoc presumed = manager.getPresumedLoc(loc);
                if (presumed.isInvalid() || decl->getName().empty())
                {
                    return false;
                }

                fact.name   = decl->getNameAsString();
                fact.tu_id  = tu_id;
                fact.is_cpp = is_cpp;

                // Only a C++ unit pays for this. In C the qualified name is the name,
                // and building one for every declaration in a 300 kLOC unit would be
                // work with no reader.
                if (is_cpp)
                {
                    fact.qualified_name = decl->getQualifiedNameAsString();
                }
                fact.in_header = manager.getFileID(loc) != manager.getMainFileID();
                fact.file      = presumed.getFilename();
                fact.line      = static_cast<uint32_t>(presumed.getLine());
                fact.column    = static_cast<uint32_t>(presumed.getColumn());
                fact.file_key  = canonical_path(manager, loc, fact.file);

                // A RELATIVE spelling is replaced by the file it names, as RuleReporter
                // replaces one for every other layer: the whole-program phase reports at
                // this, and 'inc/local.h' -- a header found through a relative -I,
                // relative to the directory of a command the report does not name -- was
                // what its finding said, which no reader can open and no anchored
                // deviation can match. Only where the two name the same file, a #line
                // directive saying otherwise.
                if (llvm::sys::path::is_relative(fact.file) &&
                    llvm::sys::path::is_absolute(fact.file_key) &&
                    (llvm::sys::path::filename(fact.file) ==
                     llvm::sys::path::filename(fact.file_key)))
                {
                    fact.file = fact.file_key;
                }

                return true;
            }
        };

        // Two alignment descriptors are equal when both are absent, or both name the
        // same type, or both evaluate to the same integer. (This value comparison is
        // a deliberate, slightly lenient stand-in for MISRA's "lexically identical".)
        bool same_alignment(const SymbolFact& a, const SymbolFact& b)
        {
            if (a.has_alignment != b.has_alignment)
            {
                return false;
            }
            if (!a.has_alignment)
            {
                return true;
            }
            if (a.alignment_is_type != b.alignment_is_type)
            {
                return false;
            }
            if (a.alignment_is_type)
            {
                return a.alignment_type == b.alignment_type;
            }
            return a.alignment_value == b.alignment_value;
        }

        std::string align_consistency_message()
        {
            return "This object is declared with inconsistent alignment across its "
                   "declarations: some specify an explicit alignment and others do not, "
                   "or they specify different alignments. Give every declaration of the "
                   "object the same explicit alignment, or none at all.";
        }

        std::string definition_count_message(bool is_function)
        {
            return std::string("This ") + (is_function ? "function" : "object") +
                   " has external linkage and is defined in more than one file; an "
                   "identifier with external linkage must have exactly one definition "
                   "across the whole program.";
        }

        std::string declaration_count_message(bool is_function)
        {
            return std::string("This ") + (is_function ? "function" : "object") +
                   " with external linkage is declared in more than one file; declare it "
                   "in a single header and include that wherever it is needed, so the "
                   "declarations cannot drift apart.";
        }

        std::string external_distinctness_message(const std::string& name,
                                                  const std::string& other)
        {
            return "The external identifier '" + name + "' is not distinct from '" + other +
                   "': the two agree for the first 31 characters, which is as many as an "
                   "implementation is obliged to treat as significant, so a toolchain may "
                   "resolve both to one symbol and which definition a reference reaches "
                   "is undefined.";
        }

        std::string interface_type_message(const std::string& name, const std::string& first,
                                           const std::string& later, bool is_function)
        {
            return std::string(is_function ? "This declaration of '"
                                           : "This declaration of '") +
                   name + "' writes its " + (is_function ? "return type" : "type") + " as '" +
                   later + "', where an earlier one writes '" + first +
                   "'. Declarations of one entity that disagree on how a type is spelled "
                   "leave a reader to work out whether the difference was meant.";
        }

        std::string parameter_type_message(const std::string& name, std::size_t slot,
                                           const std::string& first, const std::string& later)
        {
            return "Parameter " + std::to_string(slot + 1U) + " of '" + name +
                   "' is written as '" + later + "' here and as '" + first +
                   "' in an earlier declaration; a qualifier or type name present in one "
                   "place and not the other reads as deliberate when it is not.";
        }

        std::string parameter_name_message(const std::string& name, std::size_t slot,
                                           const std::string& first, const std::string& later)
        {
            return "Parameter " + std::to_string(slot + 1U) + " of '" + name + "' is called '" +
                   later + "' here and '" + first +
                   "' in an earlier declaration. Where the names differ the two cannot be "
                   "checked against each other, and a reader matching them up by name "
                   "matches the wrong ones.";
        }

        std::string unused_type_message(const std::string& name, bool is_typedef)
        {
            if (is_typedef)
            {
                return "Nothing in the project writes the type name '" + name +
                       "', so the typedef could be deleted. A reviewer cannot tell "
                       "whether it is left over or whether something was meant to use it.";
            }

            return "Nothing in the project writes '" + name +
                   "' as a tag — the type is only ever reached by another name, or not "
                   "at all — so the tag could be left off the declaration entirely.";
        }

        std::string unused_object_message(const std::string& name)
        {
            return "Nothing in the project refers to the object '" + name +
                   "', so its definition and every declaration of it could be deleted and "
                   "the program would still build. A reviewer cannot tell whether it is "
                   "left over or whether something was meant to use it.";
        }

        std::string single_unit_message(const std::string& name, bool is_function)
        {
            return std::string(is_function ? "The function '" : "The object '") + name +
                   "' has external linkage but is referenced only by the file that defines "
                   "it. Declaring it static keeps the name out of every other file, so it "
                   "cannot be reached — or collided with — by accident.";
        }

        std::string single_function_message(const std::string& name,
                                            const std::string& function)
        {
            return "The object '" + name + "' is referenced only inside '" + function +
                   "'. Declaring it there instead of at file scope states that, and stops "
                   "anything else in the file reaching it.";
        }

        // Two shapes share this rule and the wording has to serve both. Either the name
        // is *used* here for something that has no linkage of its own — the standard's
        // `int16_t count;` inside a function, against an external `count` elsewhere — or
        // it names a second linked entity, which is the commoner case in embedded code:
        // several modules each with their own `static bool_t s_is_initialized`. Saying
        // "is used here" of the second reads as though this line were a mere reference,
        // and a reviewer looking at a definition concludes the tool has misread it.
        std::string defining_name_message(const std::string& name, bool required,
                                          bool also_linked)
        {
            const std::string linkage = required ? "external linkage" : "internal linkage";

            if (also_linked)
            {
                return "'" + name + "' names an object or function with " + linkage +
                       " here, and a different one elsewhere in the program. One name "
                       "standing for two entities is ambiguous wherever the two meet — in "
                       "cross-file review, in a linker map, in a debugger — so a name that "
                       "defines something with linkage should be unique across the whole "
                       "program.";
            }

            return "'" + name +
                   "' is used here as well as defining an object or function "
                   "with " +
                   linkage +
                   " elsewhere in the program. A name that defines something with linkage "
                   "should not be reused for anything else, in any name space or file — "
                   "even for an object with no linkage, since a reader meeting the name "
                   "has no way to tell which one is meant.";
        }

        std::string typedef_unique_message(const std::string& name)
        {
            return "The typedef name '" + name +
                   "' is used elsewhere in the program as well — as another typedef, or "
                   "as a tag, object or function. A typedef name has to be unique across "
                   "every name space and translation unit, so that what it denotes can be "
                   "found without knowing which file is being read.";
        }

        std::string tag_unique_message(const std::string& name)
        {
            return "The tag name '" + name +
                   "' is used elsewhere in the program as well. A tag has to be unique "
                   "across every name space and translation unit; reusing one is a "
                   "constraint violation in C99 and later, and undefined in C90.";
        }

        std::string tentative_definition_message(const std::string& name)
        {
            return "The header defines '" + name +
                   "' rather than declaring it: a file-scope object written with neither "
                   "an initializer nor 'extern' is a definition, so every source file "
                   "including this header creates its own copy. Declare it 'extern' here "
                   "and define it in one source file.";
        }

        // R039 · 8.15 — reports at the group's definition (or, failing that, its first
        // declaration in source order).
        void report_alignment(const std::vector<const SymbolFact*>& group,
                              const Catalog& catalog, Violations& out)
        {
            const SymbolFact* chosen = group.front();
            for (const SymbolFact* fact : group)
            {
                if (fact->is_definition)
                {
                    chosen = fact;
                    break;
                }
            }
            emit_system("R039", *chosen, align_consistency_message(), catalog, out);
        }

        // R040 · 8.6 — an external identifier must be defined in exactly one file.
        // Counting the *distinct translation units* that define it collapses a
        // tentative definition plus a real definition in the same file into one, while
        // the same object defined in two files counts as two. Reported at the first
        // defining site (the group is already sorted by location).
        void report_definitions(const std::vector<const SymbolFact*>& group,
                                const Catalog& catalog, Violations& out)
        {
            std::unordered_set<uint32_t> defining_units;
            const SymbolFact*            first_definition = nullptr;
            for (const SymbolFact* fact : group)
            {
                if (fact->is_definition)
                {
                    defining_units.insert(fact->tu_id);
                    if (first_definition == nullptr)
                    {
                        first_definition = fact;
                    }
                }
            }

            if (defining_units.size() > 1U && first_definition != nullptr)
            {
                emit_system("R040", *first_definition,
                            definition_count_message(first_definition->is_function), catalog,
                            out);
            }
        }

        // R041 · 8.5 — an external identifier's non-defining declarations must all
        // live in one file. Counting the distinct files that hold a declaration keeps
        // a single header (included by many units) as one file, while the same extern
        // written directly in two source files counts as two.
        //
        // A declaration in the file that also *defines* the identifier is excluded: it
        // is local to that file (a forward prototype before the definition, or an
        // amalgamation that inlines the header next to the definition) and cannot
        // drift from a definition it sits beside — 8.5 is about declarations scattered
        // across files apart from the definition. Reported at the first counted
        // declaration (the group is already sorted by location).
        void report_declarations(const std::vector<const SymbolFact*>& group,
                                 const Catalog& catalog, Violations& out)
        {
            std::unordered_set<std::string> defining_files;
            for (const SymbolFact* fact : group)
            {
                if (fact->is_definition)
                {
                    defining_files.insert(fact->file_key);
                }
            }

            std::unordered_set<std::string> declaring_files;
            const SymbolFact*               first_declaration = nullptr;
            for (const SymbolFact* fact : group)
            {
                if (!fact->is_definition && defining_files.count(fact->file_key) == 0U)
                {
                    declaring_files.insert(fact->file_key);
                    if (first_declaration == nullptr)
                    {
                        first_declaration = fact;
                    }
                }
            }

            if (declaring_files.size() > 1U && first_declaration != nullptr)
            {
                emit_system("R041", *first_declaration,
                            declaration_count_message(first_declaration->is_function), catalog,
                            out);
            }
        }

        // R068 · 5.6 — a typedef name must be a unique identifier, and R069 · 5.7 — a tag
        // name must be a unique identifier. Both are "unique across all name spaces and
        // translation units": reusing a typedef name as another typedef, or as the name
        // of a function, object or enumeration constant, is what the rules forbid, and
        // the same for a tag.
        //
        // Each rule grants exactly one exception, and it is the same pair seen from
        // either side: 'typedef struct Foo { … } Foo;' declares a tag and a typedef of
        // one name, deliberately, and neither rule objects. So a name is allowed one
        // companion when the group is precisely that associated pair.
        //
        // Multiple declarations coming from one header included by several units are not
        // a clash; the caller has already collapsed those, since they share a physical
        // source location.

        // R063 · MISRA C:2025 Rule 5.1 — external identifiers must be distinct.
        //
        // Two names that agree over the characters an implementation is obliged to
        // honour may reach the linker as one symbol, and which definition a reference
        // resolves to is then undefined — with nothing in the source to show that two
        // different names were ever written. Unlike the rest of chapter 5 this is a
        // whole-program question: the two declarations need not share a file, and the
        // standard's own example puts them in separate translation units.
        //
        // Only identifiers with external linkage take part. Typedefs and tags have no
        // linkage at all, and an internal-linkage name is Rule 5.9's business.
        void report_external_distinctness(const std::vector<const SymbolFact*>& facts,
                                          const Catalog& catalog, Violations& out)
        {
            // Group by the prefix an implementation must tell apart, then look for a
            // group holding more than one spelling. Declarations of the *same* name are
            // the same entity, however many there are.
            std::unordered_map<std::string, std::vector<const SymbolFact*>> by_prefix;
            for (const SymbolFact* fact : facts)
            {
                if (fact->external)
                {
                    by_prefix[detail::significant_prefix(
                                  fact->name, detail::external_significant_characters())]
                        .push_back(fact);
                }
            }

            std::vector<const SymbolFact*> distinct;
            std::size_t                    index = 0U;

            for (const auto& entry : by_prefix)
            {
                // One fact per spelling, at that spelling's earliest declaration, so the
                // finding lands somewhere the reader can act on and does not repeat once
                // per declaration of the same name.
                distinct.clear();
                for (const SymbolFact* fact : entry.second)
                {
                    for (index = 0U; index < distinct.size(); ++index)
                    {
                        if (distinct[index]->name == fact->name)
                        {
                            break;
                        }
                    }

                    if (index == distinct.size())
                    {
                        distinct.push_back(fact);
                    }
                    else if (is_earlier(*fact, *distinct[index]))
                    {
                        distinct[index] = fact;
                    }
                }

                if (distinct.size() < 2U)
                {
                    continue;
                }

                std::sort(distinct.begin(), distinct.end(),
                          [](const SymbolFact* a, const SymbolFact* b)
                          { return is_earlier(*a, *b); });

                // The first spelling is not at fault by itself — it is the later ones
                // that fail to be distinct from something already in the program.
                for (index = 1U; index < distinct.size(); ++index)
                {
                    emit_system(
                        "R063", *distinct[index],
                        external_distinctness_message(distinct[index]->name, distinct[0]->name),
                        catalog, out);
                }
            }
        }

        // R083 · MISRA C:2025 Rule 8.3 — every declaration of an object or function must
        // use the same names and type qualifiers.
        //
        // The point is not type *compatibility* — the language already enforces that —
        // but that the declarations read alike. A prototype naming a parameter lets the
        // definition be checked against it, and a qualifier written in one place and not
        // another is the sort of difference a reader assumes is deliberate.
        //
        // Both exceptions are honoured. Exception 1 costs nothing: 'int', 'signed' and
        // 'signed int' are one type to Clang and print the same way, so compatible
        // spellings of a basic type never differ here. Exception 2 is the unnamed
        // parameter, whose *name* is not compared — Rule 8.2 covers its absence — while
        // its type still is.
        //
        // Storage class is not compared, per the amplification: 'extern' on one
        // declaration and nothing on the next is not this rule's business.
        void report_interface_consistency(const std::vector<const SymbolFact*>& group,
                                          const Catalog& catalog, Violations& out)
        {
            // Which declaration is "the earlier one" has to mean translation order, not
            // path order. The group arrives sorted by file name for the other rules, and
            // that puts 'alpha.c' before 'api.h' — so a definition would be treated as
            // the reference and the header it must match reported as the deviation.
            //
            // A header declaration is included *before* the source that defines the
            // entity, and it is the shared interface the definition is written against.
            // So headers come first here, and the standard's own example agrees: it
            // marks the definition non-compliant, not the prototype above it.
            std::vector<const SymbolFact*> ordered(group);
            std::sort(ordered.begin(), ordered.end(),
                      [](const SymbolFact* a, const SymbolFact* b)
                      {
                          if (a->in_header != b->in_header)
                          {
                              return a->in_header;
                          }

                          return is_earlier(*a, *b);
                      });

            const SymbolFact* first = ordered.front();
            std::size_t       index = 0U;
            std::size_t       slot  = 0U;

            for (index = 1U; index < ordered.size(); ++index)
            {
                const SymbolFact* later = ordered[index];

                if (later->type_spelling != first->type_spelling)
                {
                    emit_system("R083", *later,
                                interface_type_message(later->name, first->type_spelling,
                                                       later->type_spelling,
                                                       later->is_function),
                                catalog, out);
                    continue; // one finding per declaration
                }

                if (!later->is_function || !first->is_function)
                {
                    continue;
                }

                if (!later->is_prototype || !first->is_prototype ||
                    (later->parameter_types.size() != first->parameter_types.size()))
                {
                    // An old-style declaration states no parameters at all, so there is
                    // nothing to compare against. Rule 8.2 is what objects to it.
                    continue;
                }

                for (slot = 0U; slot < later->parameter_types.size(); ++slot)
                {
                    if (later->parameter_types[slot] != first->parameter_types[slot])
                    {
                        emit_system("R083", *later,
                                    parameter_type_message(later->name, slot,
                                                           first->parameter_types[slot],
                                                           later->parameter_types[slot]),
                                    catalog, out);
                        break;
                    }

                    // Exception 2: an unnamed parameter is Rule 8.2's concern, so a name
                    // is compared only where both declarations give one.
                    if (!later->parameter_names[slot].empty() &&
                        !first->parameter_names[slot].empty() &&
                        (later->parameter_names[slot] != first->parameter_names[slot]))
                    {
                        emit_system("R083", *later,
                                    parameter_name_message(later->name, slot,
                                                           first->parameter_names[slot],
                                                           later->parameter_names[slot]),
                                    catalog, out);
                        break;
                    }
                }
            }
        }

        // R070 · MISRA C:2025 Rule 5.8 — an identifier that defines an object or
        // function with external linkage must be unique across the whole program.
        // R071 · MISRA C:2025 Rule 5.9 — the same for internal linkage, advisory.
        //
        // These read the other way round from 5.6 and 5.7. Those ask whether a *typedef
        // or tag* name repeats; these start from a name that **defines** something with
        // linkage and forbid every other use of it — in any name space, any translation
        // unit, "even if it denotes an object with no linkage". So the finding lands on
        // the reuse, not on the definition, and a block-scope local is a reuse: the
        // standard's own example marks `int16_t count;` inside a function non-compliant
        // because another file defines an external `count`.
        //
        // 5.8 wins where both could apply: an external definition makes every other use
        // a Required finding, so there is nothing left for the Advisory rule to say.
        void report_defining_name_uniqueness(const std::vector<const SymbolFact*>& facts,
                                             const Catalog& catalog, Violations& out)
        {
            std::unordered_map<std::string, std::vector<const SymbolFact*>> by_name;
            for (const SymbolFact* fact : facts)
            {
                by_name[fact->name].push_back(fact);
            }

            const SymbolFact* external_definition = nullptr;
            const SymbolFact* internal_definition = nullptr;
            bool              inline_in_header    = false;
            bool              linked_entity       = false;

            for (auto& entry : by_name)
            {
                std::vector<const SymbolFact*>& group = entry.second;
                if (group.size() < 2U)
                {
                    continue; // a name used once cannot be reused
                }

                // Which declaration becomes the reference decides where the finding
                // lands, so it cannot depend on the order the facts arrived in — and
                // that order comes from the worker threads. Where two files each define
                // a static of the same name (one firmware build defines one in main.c and
                // another in maintenance.c) either could be picked, and a tool whose output
                // moves between runs is not one CI can use. Source order settles it.
                std::sort(group.begin(), group.end(),
                          [](const SymbolFact* a, const SymbolFact* b)
                          { return is_earlier(*a, *b); });

                external_definition = nullptr;
                internal_definition = nullptr;
                inline_in_header    = true;

                for (const SymbolFact* fact : group)
                {
                    if (fact->no_linkage || !fact->is_definition)
                    {
                        continue;
                    }

                    if (fact->external && (external_definition == nullptr))
                    {
                        external_definition = fact;
                    }
                    else if (!fact->external && (internal_definition == nullptr))
                    {
                        internal_definition = fact;
                    }

                    // 5.9's exception: an inline function with internal linkage may be
                    // defined in several units so long as every definition is the same
                    // header, included by each. A definition in a source file is not.
                    inline_in_header = inline_in_header && fact->in_header;
                }

                const SymbolFact* definition = (external_definition != nullptr)
                                                   ? external_definition
                                                   : internal_definition;
                if (definition == nullptr)
                {
                    continue; // the name defines nothing with linkage
                }

                const bool required = (external_definition != nullptr);
                if (!required && inline_in_header)
                {
                    continue; // 5.9 Exception 1
                }

                for (const SymbolFact* fact : group)
                {
                    if (fact == definition)
                    {
                        continue; // the definition is the reference, not the reuse
                    }

                    // Another declaration of the *same* entity is not another use of the
                    // name. Two facts are one entity when both are objects or functions
                    // that link the same way and, for internal linkage, sit in the same
                    // unit. A typedef or a tag is never that entity, though in C it
                    // carries no linkage flag: until 2026-10-17 'struct count' beside a
                    // 'static int32_t count' of its own unit passed as the static itself,
                    // and a typedef elsewhere was told it named an object with linkage.
                    linked_entity = !fact->no_linkage && ((fact->kind == SymbolKind::Object) ||
                                                          (fact->kind == SymbolKind::Function));
                    if (linked_entity && (fact->external == definition->external) &&
                        (fact->external || (fact->tu_id == definition->tu_id)))
                    {
                        continue;
                    }

                    emit_system(required ? "R070" : "R071", *fact,
                                defining_name_message(fact->name, required, linked_entity),
                                catalog, out);
                }
            }
        }

        /*
         *   Every reference to one name, merged across the program. Built once and
         *   consulted by all three usage rules.
         */
        struct Referenced
        {
            std::unordered_set<uint32_t> units;         // which units mention it
            std::string                  sole_function; // if exactly one does
            bool                         many_functions = false;

            // Every record for this name came from a macro replacement list: the name
            // is written in the program, but nothing in the syntax tree refers to it.
            // Enough to answer "is it used at all"; not enough to say where.
            bool only_macro = true;
        };

        std::unordered_map<std::string, Referenced> merge_usage(const UsageFacts& usage)
        {
            std::unordered_map<std::string, Referenced> merged;
            std::string                                 key;

            for (const UsageFact& fact : usage)
            {
                key = std::to_string(static_cast<uint32_t>(fact.kind)) + ':' + fact.name;
                Referenced& entry = merged[key];

                entry.only_macro = entry.only_macro && fact.from_macro;

                if (fact.from_macro)
                {
                    continue; // a mention says nothing about which unit or function uses it
                }

                entry.units.insert(fact.tu_id);

                if (fact.many_functions || (!entry.sole_function.empty() &&
                                            (entry.sole_function != fact.sole_function)))
                {
                    entry.many_functions = true;
                }
                else
                {
                    entry.sole_function = fact.sole_function;
                }
            }

            return merged;
        }

        // R084 · MISRA C:2025 Rule 8.7 — an object or function referenced by only one
        // translation unit should have internal linkage rather than external.
        // R085 · MISRA C:2025 Rule 8.9 — an object referenced from within a single
        // function should be declared inside that function.
        // R058 · MISRA C:2025 Rule 2.8 — a project should contain no unused object
        // definitions.
        //
        // All three read the same merged reference set, and all three are Advisory.
        //
        // **A symbol nothing references is not reported by 8.7 or 8.9.** Both rules ask
        // where a name is used — "referenced in only one translation unit", "appears
        // within a single function" — and zero is neither one unit nor one function.
        // That reading is deliberate and it is what keeps the entry point out of the
        // results: nothing in the program calls main, so suggesting it be made static
        // would be wrong. It equally spares a library's public interface, an interrupt
        // handler reached only through a vector table the analysed set does not contain,
        // and anything else the environment rather than the program calls. It
        // under-reports, which is the right direction; 2.8 is what speaks for objects
        // that really are unused.
        void report_usage(const std::vector<const SymbolFact*>& facts, const UsageFacts& usage,
                          const Catalog& catalog, Violations& out)
        {
            const std::unordered_map<std::string, Referenced> merged = merge_usage(usage);
            std::string                                       key;

            // An object declared in a header is an interface, whatever its uses look
            // like today. Rule 8.9's advice — move it inside the one function that
            // mentions it — would delete that interface, so it is not offered for these.
            // 8.7 still applies and says the useful thing instead: give it internal
            // linkage. Under-reports; never gives advice that would break a build.
            std::unordered_set<std::string> declared_in_header;
            for (const SymbolFact* fact : facts)
            {
                if (fact->in_header && !fact->is_function)
                {
                    declared_in_header.insert(fact->name);
                }
            }

            for (const SymbolFact* fact : facts)
            {
                // R053 · 2.3 and R054 · 2.4 — a typedef or tag nothing ever writes.
                // These are not "definitions" in the sense the object rules use: a
                // typedef name has no separate definition to point at, so the
                // declaration is the thing, and the question is only whether any type
                // anywhere in the program names it.
                //
                // And not for one a unit the run did not analyse may name -- any a header
                // declares (SymbolFact::use_unseen).
                if ((fact->kind == SymbolKind::Typedef) || (fact->kind == SymbolKind::Tag))
                {
                    key = std::to_string(static_cast<uint32_t>(fact->kind)) + ':' + fact->name;
                    if ((merged.find(key) == merged.end()) && !fact->use_unseen)
                    {
                        emit_system(
                            fact->kind == SymbolKind::Typedef ? "R053" : "R054", *fact,
                            unused_type_message(fact->name, fact->kind == SymbolKind::Typedef),
                            catalog, out);
                    }

                    continue;
                }

                if (!fact->is_definition || fact->no_linkage || fact->externally_anchored)
                {
                    continue; // the rules are about definitions the program itself uses
                }

                key = std::to_string(static_cast<uint32_t>(fact->kind)) + ':' + fact->name;
                const auto found = merged.find(key);

                if (found == merged.end())
                {
                    // Nothing anywhere refers to it. For an object that is Rule 2.8; for
                    // a function it is out of scope here (2.8 names objects only). Not
                    // for one a statement the compiler dropped may have used -- an error
                    // of its unit's parse may follow it, or it has external linkage on a
                    // run where a unit recovered (SymbolFact:: in_recovered_tree) -- nor
                    // for one a unit the run did not analyse may name
                    // (SymbolFact::use_unseen).
                    if (!fact->is_function && !fact->in_recovered_tree && !fact->use_unseen)
                    {
                        emit_system("R058", *fact, unused_object_message(fact->name), catalog,
                                    out);
                    }

                    continue;
                }

                const Referenced& references = found->second;

                // One unit, one function: a unit the run did not analyse may be a second
                // (SymbolFact::use_unseen), and then neither is so.
                if (fact->use_unseen)
                {
                    continue;
                }

                if (!references.only_macro && fact->external &&
                    (references.units.size() == 1U) &&
                    (references.units.count(fact->tu_id) != 0U))
                {
                    emit_system("R084", *fact,
                                single_unit_message(fact->name, fact->is_function), catalog,
                                out);
                }

                // 8.9 is about objects only, and only where every mention sits inside
                // one function of one unit — a file-scope initializer elsewhere in the
                // program would make moving it impossible.
                if (!references.only_macro && !fact->is_function &&
                    !references.many_functions && (references.units.size() == 1U) &&
                    !references.sole_function.empty() &&
                    (declared_in_header.count(fact->name) == 0U))
                {
                    emit_system("R085", *fact,
                                single_function_message(fact->name, references.sole_function),
                                catalog, out);
                }
            }
        }

        void report_name_uniqueness(const std::vector<const SymbolFact*>& facts,
                                    const Catalog& catalog, Violations& out)
        {
            std::unordered_map<std::string, std::vector<const SymbolFact*>> by_name;
            for (const SymbolFact* fact : facts)
            {
                by_name[fact->name].push_back(fact);
            }

            for (const auto& entry : by_name)
            {
                const std::vector<const SymbolFact*>& group = entry.second;
                if (group.size() < 2U)
                {
                    continue; // a name used once cannot clash with anything
                }

                uint32_t typedefs  = 0U;
                uint32_t tags      = 0U;
                bool     paired_up = false;
                for (const SymbolFact* fact : group)
                {
                    if (fact->kind == SymbolKind::Typedef)
                    {
                        ++typedefs;
                        paired_up = paired_up || fact->self_associated;
                    }
                    else if (fact->kind == SymbolKind::Tag)
                    {
                        ++tags;
                    }
                }

                const bool        associated = paired_up && (typedefs == 1U) && (tags == 1U);
                const std::size_t allowed    = associated ? 2U : 1U;
                if (group.size() <= allowed)
                {
                    continue;
                }

                for (const SymbolFact* fact : group)
                {
                    if (fact->kind == SymbolKind::Typedef)
                    {
                        emit_system("R068", *fact, typedef_unique_message(fact->name), catalog,
                                    out);
                    }
                    else if (fact->kind == SymbolKind::Tag)
                    {
                        emit_system("R069", *fact, tag_unique_message(fact->name), catalog,
                                    out);
                    }
                }
            }
        }

        // R087 · 8.18 — a header must contain no tentative definition. A file-scope
        // object written without an initializer and without extern is a definition, so
        // every source file that includes the header creates its own instance of it: the
        // program either fails to link or, under a toolchain that merges them, silently
        // shares state that was never meant to be shared. The header should declare the
        // object extern and one source file should define it.
        //
        // This is a per-declaration question rather than a whole-program one, but it is
        // evaluated here for a practical reason: the finding is *in a header*, which the
        // single-translation-unit main-file guard drops, and a header included by N units
        // would otherwise be reported N times. The System facts already carry header
        // locations and are deduplicated by physical location, which is exactly what the
        // rule needs.
        void report_tentative_definitions(const std::vector<const SymbolFact*>& facts,
                                          const Catalog& catalog, Violations& out)
        {
            for (const SymbolFact* fact : facts)
            {
                if (fact->is_tentative && fact->in_header)
                {
                    emit_system("R087", *fact, tentative_definition_message(fact->name),
                                catalog, out);
                }
            }
        }
    } // namespace

    void emit_system(const char* rule_id, const SymbolFact& at, std::string message,
                     const Catalog& catalog, Violations& out)
    {
        const RuleInfo* rule = catalog.find(rule_id);

        // The System engine's language gate, and it is a correctness guarantee
        // rather than tidiness — the same one RuleReporter applies on the AST
        // layer, for the same reason. This phase bypasses that reporter entirely
        // (it has no SourceManager to give it), so the check has to live here.
        //
        // An uncatalogued ID is let through, exactly as the AST gate does: a
        // missing catalog entry should surface as a missing entry, not as a
        // silently missing detector.
        if (rule != nullptr)
        {
            const bool cpp_rule = language_of(*rule) == RuleLanguage::CPlusPlus;
            if (cpp_rule != at.is_cpp)
            {
                return;
            }

            // And the disapplied gate, for the same reason RuleReporter has one: a
            // guideline the standard has withdrawn is disregarded altogether. This
            // phase bypasses that reporter, so it needs its own copy of every gate.
            // A guideline the PLAN disapplies is emitted with that category, to be
            // counted and withheld by the analyser.
            if (withdrawn_by_standard(*rule))
            {
                return;
            }
        }

        Violation violation;
        violation.rule_id      = rule_id;
        violation.standard_ref = (rule != nullptr) ? rule->standard_ref : std::string();
        violation.category     = (rule != nullptr) ? rule->category : std::string();
        violation.severity     = Catalog::severity_for(violation.category);
        violation.file         = at.file;
        violation.file_key     = at.file_key;
        violation.line         = at.line;
        violation.column       = at.column;
        violation.message      = std::move(message);
        out.push_back(std::move(violation));
    }

    // Where a declaration physically is. See system_rules.hpp for why its two
    // callers are one fact rather than two conveniences.
    std::string location_key(const SymbolFact& fact)
    {
        return fact.file_key + ':' + std::to_string(fact.line) + ':' +
               std::to_string(fact.column);
    }

    bool is_earlier(const SymbolFact& a, const SymbolFact& b)
    {
        if (a.file != b.file)
        {
            return a.file < b.file;
        }

        if (a.line != b.line)
        {
            return a.line < b.line;
        }

        return a.column < b.column;
    }

    void collect_symbol_facts(clang::ASTContext& context, SymbolFacts& out, UsageFacts& usage,
                              const MacroFacts& macros, uint32_t tu_id,
                              const DirectiveDiagnostics& diagnostics)
    {
        const bool is_cpp = context.getLangOpts().CPlusPlus;

        SymbolCollector collector;
        collector.context     = &context;
        collector.out         = &out;
        collector.diagnostics = &diagnostics;
        collector.tu_id       = tu_id;
        collector.is_cpp      = is_cpp;

        // A C++ unit whose parse reported no error says which unit it is, and to which
        // standard and for which target it was compiled, so that the copies of a header's
        // definitions it compiled can be compared with the other units' of the same
        // dialect (SymbolFact::unit_file). One whose parse failed leaves both empty: a
        // tree the compiler recovered may differ from another unit's for the error
        // alone, and Dir 2.1, which reporting a compile error would be, is declined.
        if (is_cpp && diagnostics.errors.empty())
        {
            clang::SourceManager&       manager = context.getSourceManager();
            const clang::SourceLocation start =
                manager.getLocForStartOfFile(manager.getMainFileID());
            const clang::PresumedLoc        presumed = manager.getPresumedLoc(start);
            const clang::LangStandard::Kind standard = context.getLangOpts().LangStd;

            collector.unit_file = canonical_path(
                manager, start, presumed.isValid() ? presumed.getFilename() : std::string());
            collector.unit_dialect =
                ((standard == clang::LangStandard::lang_unspecified)
                     ? std::string("unspecified")
                     : std::string(
                           clang::LangStandard::getLangStandardForKind(standard).getName())) +
                ' ' + context.getTargetInfo().getTriple().str();
        }

        collector.TraverseDecl(context.getTranslationUnitDecl());

        UsageCollector references;
        references.context = &context;
        references.tu_id   = tu_id;
        references.is_cpp  = is_cpp;
        references.TraverseDecl(context.getTranslationUnitDecl());

        usage.reserve(usage.size() + references.seen.size() +
                      (macros.mentioned_names.size() * 4U));
        for (auto& entry : references.seen)
        {
            usage.push_back(std::move(entry.second));
        }

        // A name written into a macro's replacement list is written in the program. It
        // is recorded against every name space, because the tokens alone do not say
        // which one the name belongs to — and marked as coming from a macro, so the
        // rules that ask *where* a name is used ignore it.
        const SymbolKind kinds[] = { SymbolKind::Object, SymbolKind::Function,
                                     SymbolKind::Typedef, SymbolKind::Tag };
        UsageFact        mention;

        for (const std::string& name : macros.mentioned_names)
        {
            for (const SymbolKind kind : kinds)
            {
                mention                = UsageFact();
                mention.name           = name;
                mention.kind           = kind;
                mention.tu_id          = tu_id;
                mention.is_cpp         = is_cpp;
                mention.many_functions = true;
                mention.from_macro     = true;
                usage.push_back(mention);
            }
        }
    }

    // R016 · MISRA C:2025 Rule 17.2 and R368 · MISRA C++:2023 Rule 8.2.10 -- recursion
    // through other functions.
    //
    // Until 2026-10-17 only the direct half was detected, while the catalog description
    // that ships in every SARIF descriptor promised the cycle as well: two functions
    // calling each other, in one unit or across two, were reported by nothing. The
    // graph is the program's: a node per function some unit defines, an edge per call a
    // body makes by name (SymbolFact::callees), and its strongly connected components
    // are found with Tarjan's algorithm -- written without recursion, because a
    // recursive descent parser's call chain is exactly the input that would exhaust the
    // stack of a recursive walk.
    //
    // A cycle of direct calls only grows as units are added, so a run over part of a
    // program can miss one and can never make one up. That is why this rule is not
    // among the ones a single-unit run withholds.
    //
    // Every member of a cycle is reported, at its definition -- the place the direct
    // half reports and the place a deviation anchors -- rather than at whichever call
    // happened to close the cycle first, which would depend on the order the graph was
    // walked in; the message names the shortest cycle back to the function. A member
    // that also calls itself directly has been reported for that already. A constexpr
    // function is outside the C++ rule here, as in the direct half, so it is not a node.
    void report_indirect_recursion(const std::vector<const SymbolFact*>& facts,
                                   const char* rule_id, const Catalog& catalog, Violations& out)
    {
        // One node per entity, keyed as the callees were; several definitions of one
        // entity (a C99 inline definition beside the external one) pool their edges and
        // are reported at the earliest.
        std::map<std::string, std::vector<const SymbolFact*>> definitions;

        for (const SymbolFact* fact : facts)
        {
            if (fact->is_function && fact->has_body && !fact->is_constexpr)
            {
                definitions[entity_key(*fact)].push_back(fact);
            }
        }

        if (definitions.size() < 2U)
        {
            return;
        }

        std::vector<std::string>                  keys;
        std::unordered_map<std::string, uint32_t> index_of;

        keys.reserve(definitions.size());
        for (const auto& entry : definitions)
        {
            index_of.emplace(entry.first, static_cast<uint32_t>(keys.size()));
            keys.push_back(entry.first);
        }

        const uint32_t                     count = static_cast<uint32_t>(keys.size());
        std::vector<std::vector<uint32_t>> edges(count);
        std::vector<bool>                  direct(count, false);
        std::vector<const SymbolFact*>     report_at(count, nullptr);
        uint32_t                           node  = 0U;
        auto                               found = index_of.end();

        for (node = 0U; node < count; ++node)
        {
            for (const SymbolFact* fact : definitions[keys[node]])
            {
                direct[node] = direct[node] || fact->calls_itself;
                if ((report_at[node] == nullptr) || is_earlier(*fact, *report_at[node]))
                {
                    report_at[node] = fact;
                }

                for (const std::string& callee : fact->callees)
                {
                    found = index_of.find(callee);
                    if (found != index_of.end())
                    {
                        edges[node].push_back(found->second);
                    }
                }
            }

            std::sort(edges[node].begin(), edges[node].end());
            edges[node].erase(std::unique(edges[node].begin(), edges[node].end()),
                              edges[node].end());
        }

        // Tarjan's strongly connected components, iteratively: each frame is a node
        // and the next of its edges to follow. 'component' is the number of the
        // component a node ends in, kNone while it has none yet.
        constexpr uint32_t                            kNone = UINT32_MAX;
        std::vector<uint32_t>                         order(count, kNone);
        std::vector<uint32_t>                         low(count, 0U);
        std::vector<uint32_t>                         component(count, kNone);
        std::vector<bool>                             on_stack(count, false);
        std::vector<uint32_t>                         stack;
        std::vector<std::pair<uint32_t, std::size_t>> frames;
        uint32_t                                      next_order     = 0U;
        uint32_t                                      next_component = 0U;
        uint32_t                                      root           = 0U;
        uint32_t                                      at             = 0U;
        uint32_t                                      to             = 0U;
        uint32_t                                      member         = 0U;

        for (root = 0U; root < count; ++root)
        {
            if (order[root] != kNone)
            {
                continue;
            }

            order[root] = next_order;
            low[root]   = next_order;
            ++next_order;
            stack.push_back(root);
            on_stack[root] = true;
            frames.emplace_back(root, 0U);

            while (!frames.empty())
            {
                at = frames.back().first;

                if (frames.back().second < edges[at].size())
                {
                    to = edges[at][frames.back().second];
                    ++frames.back().second;

                    if (order[to] == kNone)
                    {
                        order[to] = next_order;
                        low[to]   = next_order;
                        ++next_order;
                        stack.push_back(to);
                        on_stack[to] = true;
                        frames.emplace_back(to, 0U);
                    }
                    else if (on_stack[to])
                    {
                        low[at] = std::min(low[at], order[to]);
                    }

                    continue;
                }

                if (low[at] == order[at])
                {
                    do
                    {
                        member = stack.back();
                        stack.pop_back();
                        on_stack[member]  = false;
                        component[member] = next_component;
                    } while (member != at);

                    ++next_component;
                }

                frames.pop_back();
                if (!frames.empty())
                {
                    low[frames.back().first] = std::min(low[frames.back().first], low[at]);
                }
            }
        }

        std::vector<uint32_t> size_of(next_component, 0U);
        for (node = 0U; node < count; ++node)
        {
            ++size_of[component[node]];
        }

        // The shortest cycle back to each member, by a breadth-first walk that stays in
        // its component; the edges are sorted, so the cycle named is deterministic.
        std::vector<uint32_t> parent(count, kNone);
        std::vector<uint32_t> visited;
        std::vector<uint32_t> queue;
        std::vector<uint32_t> path;
        std::string           message;
        std::size_t           head    = 0U;
        uint32_t              closing = kNone;
        uint32_t              step    = 0U;

        const auto name_of = [&report_at](uint32_t which) -> std::string
        {
            const SymbolFact* fact = report_at[which];
            return fact->qualified_name.empty() ? fact->name : fact->qualified_name;
        };

        for (node = 0U; node < count; ++node)
        {
            if ((size_of[component[node]] < 2U) || direct[node])
            {
                continue;
            }

            for (const uint32_t seen : visited)
            {
                parent[seen] = kNone;
            }
            visited.clear();
            queue.clear();
            queue.push_back(node);
            head    = 0U;
            closing = kNone;

            while ((head < queue.size()) && (closing == kNone))
            {
                at = queue[head];
                ++head;

                for (const uint32_t next : edges[at])
                {
                    if (component[next] != component[node])
                    {
                        continue;
                    }

                    if ((next == node) && (at != node))
                    {
                        closing = at;
                        break;
                    }

                    if (next == node)
                    {
                        continue; // a direct self-call is not the cycle this names
                    }

                    if (parent[next] == kNone)
                    {
                        parent[next] = at;
                        visited.push_back(next);
                        queue.push_back(next);
                    }
                }
            }

            if (closing == kNone)
            {
                continue; // a component of two or more always leads back; kept as a guard
            }

            path.clear();
            for (step = closing; step != node; step = parent[step])
            {
                path.push_back(step);
            }
            std::reverse(path.begin(), path.end());

            message = "'" + name_of(node) +
                      "' calls itself through other functions: " + name_of(node);
            for (const uint32_t through : path)
            {
                message += " -> " + name_of(through);
            }
            message += " -> " + name_of(node) +
                       ". A cycle of calls can go round as many times as the data asks, so "
                       "the stack it needs has no bound the code states; break the cycle, "
                       "for example by turning it into a loop.";

            emit_system(rule_id, *report_at[node], message, catalog, out);
        }
    }

    // Evaluates the whole-program rules over the merged facts. Objects/functions of
    // the same name and external linkage are one entity across the program (keyed by
    // name); an internal-linkage entity is per translation unit (keyed by unit + name).
    //   R039 · 8.15 — every declaration of an object states the same alignment (or none).
    //   R040 · 8.6  — an external identifier is defined in exactly one file.
    //   R041 · 8.5  — an external identifier is declared in exactly one file.
    //   R063 · 5.1  — two external identifiers differ within the significant characters.

    // R133 · Rule 19.2 and R407 · C++ Rule 12.3.1 report the union keyword where it is
    // written for a union the program's own code does not define; one it does define is
    // reported once, at its definition. Each unit decides that from what it can see,
    // which is not enough: a project header may declare 'union handle;' that one source
    // file defines and others only use, and each of those others reported every keyword
    // it wrote, saying the union was not defined. The finding names the union, so its
    // text is the key -- one string per defined union and language -- and the units'
    // findings are withdrawn here, where every unit's definitions are known. A union
    // defined only in a system header has no fact, and stays reported.
    void withdraw_defined_union_keywords(const std::vector<const SymbolFact*>& facts,
                                         Violations&                           out)
    {
        std::unordered_set<std::string> c_defined;
        std::unordered_set<std::string> cpp_defined;

        for (const SymbolFact* fact : facts)
        {
            if ((fact->kind != SymbolKind::Tag) || !fact->is_union)
            {
                continue;
            }

            if (fact->is_cpp)
            {
                cpp_defined.insert(union_keyword_message(fact->qualified_name));
            }
            else
            {
                c_defined.insert(union_keyword_message(fact->name));
            }
        }

        if (c_defined.empty() && cpp_defined.empty())
        {
            return;
        }

        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&c_defined, &cpp_defined](const Violation& violation)
                                 {
                                     if (violation.rule_id == "R133")
                                     {
                                         return c_defined.count(violation.message) != 0U;
                                     }
                                     if (violation.rule_id == "R407")
                                     {
                                         return cpp_defined.count(violation.message) != 0U;
                                     }
                                     return false;
                                 }),
                  out.end());
    }

    void withdraw_defined_union_keywords(const SymbolFacts& facts, Violations& out)
    {
        std::vector<const SymbolFact*> all;

        all.reserve(facts.size());

        for (const SymbolFact& fact : facts)
        {
            all.push_back(&fact);
        }

        withdraw_defined_union_keywords(all, out);
    }

    namespace
    {
        /*
         *   What a unit the run did not analyse may refer to (SymbolFact::use_unseen),
         *   the user's answer 6 of 2026-10-22: such a unit is treated as a recovered one
         *   is, and it loses more -- every reference it holds, where a recovered unit
         *   loses those an error dropped. Measured, a run whose third unit was refused
         *   for its directory, missing from disk or faulted reported what only that unit
         *   used under Rules 2.3, 2.4, 2.8, 8.7 and 8.9, MISRA C++ Rules 0.2.1, 0.2.3
         *   and 0.2.4, and Rule 2.5 under --unused-header-macros -- fifteen findings on
         *   two probes, every one false, none of them reported once the unit was read.
         *   The last is not this function's: such a run does not ask Rule 2.5's header
         *   half. What follows assumes the unit's own facts are not in the set, and they
         *   are not: a unit any command of which was not read contributes nothing.
         *
         *   What it may refer to is what another unit can name, and nothing else:
         *
         *   - **anything a header declares**, of its own language -- a typedef, a
         *     tag, an object, a function, at any scope, and in C++ every declaration of
         *     an entity one of whose declarations is in a header, so that a private
         *     member a header's class declares is marked where a source file defines
         *     it, which a member the unit not analysed defines may call;
         *   - **a C object or function of external linkage**, wherever it is declared:
         *     a C unit names one by declaring it itself, and a C++ unit through C
         *     language linkage (UsageFact::c_linkage).
         *
         *   Not a type, a tag or an object of internal linkage a source file declares,
         *   which no other unit can name -- a reference to one is its own unit's, read
         *   -- and nothing of C++ through a C unit, no MISRA C++ rule that concludes
         *   from a reference nowhere to be seen asking about an entity of external
         *   linkage. A run every unit of which was analysed marks nothing.
         */
        void mark_unseen_uses(SymbolFacts& facts, bool c_not_analysed, bool cpp_not_analysed)
        {
            if (!c_not_analysed && !cpp_not_analysed)
            {
                return;
            }

            std::unordered_set<std::string> header_entities;
            bool                            linked = false;

            if (cpp_not_analysed)
            {
                for (const SymbolFact& fact : facts)
                {
                    if (fact.is_cpp && fact.in_header && !fact.reuse_only)
                    {
                        header_entities.insert(entity_key(fact));
                    }
                }
            }

            for (SymbolFact& fact : facts)
            {
                if (fact.reuse_only)
                {
                    continue; // read by Rules 5.8 and 5.9 alone, which ask no reference
                }

                if (!fact.is_cpp)
                {
                    linked = fact.external && !fact.no_linkage &&
                             ((fact.kind == SymbolKind::Object) ||
                              (fact.kind == SymbolKind::Function));

                    if (linked || (c_not_analysed && fact.in_header))
                    {
                        fact.use_unseen = true;
                    }

                    continue;
                }

                if (cpp_not_analysed &&
                    (fact.in_header || (header_entities.count(entity_key(fact)) != 0U)))
                {
                    fact.use_unseen = true;
                }
            }
        }
    } // namespace

    void mark_lost_uses(SymbolFacts& facts, bool c_recovered, bool cpp_recovered,
                        bool c_not_analysed, bool cpp_not_analysed)
    {
        mark_unseen_uses(facts, c_not_analysed, cpp_not_analysed);

        if (!c_recovered && !cpp_recovered)
        {
            return; // every unit parsed: nothing was dropped, and nothing is marked
        }

        // An object, as Rules 2.8 and 0.2.1 read one: a parameter's fact, recorded for
        // Rules 5.8 and 5.9 alone, is not.
        const auto is_object = [](const SymbolFact& fact)
        { return !fact.is_function && (fact.kind == SymbolKind::Object) && !fact.reuse_only; };

        // Each told apart by its language as well: a header's object read by a C unit
        // and by a C++ one is two questions, of two standards, and a C unit's error
        // costs the C++ unit's copy nothing.
        const auto language_of = [](const SymbolFact& fact)
        { return fact.is_cpp ? std::string("c++:") : std::string("c:"); };

        // Where a declaration is: one place is one object to the whole-program phase,
        // whichever unit's copy of a header it keeps.
        const auto place_of = [&language_of](const SymbolFact& fact)
        { return language_of(fact) + location_key(fact); };

        // Which object of internal linkage outside a function a declaration declares:
        // its unit and its name. Two declarations of one -- a tentative definition before
        // the error and the definition after it -- are one object, and a use the first
        // may have lost is lost to the second.
        const auto entity_of = [&language_of](const SymbolFact& fact)
        {
            return language_of(fact) + std::to_string(fact.tu_id) + ':' +
                   (fact.qualified_name.empty() ? fact.name : fact.qualified_name);
        };

        const auto is_internal = [](const SymbolFact& fact)
        { return !fact.external && !fact.no_linkage; };

        std::unordered_set<std::string> places;
        std::unordered_set<std::string> entities;
        bool                            changed = true;

        for (SymbolFact& fact : facts)
        {
            // Named, it may be, in any unit of the run -- one of which recovered. A
            // unit of the other language among them: a C++ unit names a C object
            // through C language linkage, and that use is the C program's
            // (UsageFact::c_linkage). Rule 0.2.1 never asks about an object of external
            // linkage, so for a C++ one the mark changes nothing.
            if (is_object(fact) && fact.external)
            {
                fact.in_recovered_tree = true;
            }
        }

        // Until nothing more is marked: a header's object marked through one unit's copy
        // marks the other units' copies, and each of those every other declaration of
        // its own unit's object. Every pass can only mark more, so it ends.
        while (changed)
        {
            changed = false;

            for (const SymbolFact& fact : facts)
            {
                if (is_object(fact) && fact.in_recovered_tree)
                {
                    places.insert(place_of(fact));

                    if (is_internal(fact))
                    {
                        entities.insert(entity_of(fact));
                    }
                }
            }

            for (SymbolFact& fact : facts)
            {
                if (!is_object(fact) || fact.in_recovered_tree)
                {
                    continue;
                }

                if ((places.count(place_of(fact)) != 0U) ||
                    (is_internal(fact) && (entities.count(entity_of(fact)) != 0U)))
                {
                    fact.in_recovered_tree = true;
                    changed                = true;
                }
            }
        }
    }

    void run_system_rules(const SymbolFacts& facts, const UsageFacts& usage,
                          const Catalog& catalog, Violations& out)
    {
        // The same project-header declaration is collected once per including unit;
        // keep one fact per physical source location and declaration.
        std::vector<const SymbolFact*>  unique;
        std::vector<const SymbolFact*>  copies;
        std::unordered_set<std::string> seen;
        std::string                     key;
        const UsageFacts*               usage_for_rules = &usage;
        for (const SymbolFact& fact : facts)
        {
            // Every unit's copy of a header's definition, before the copies of one place
            // are folded into one: Rule 6.2.1 asks whether the units compiled them alike,
            // which the one copy kept cannot say (SymbolFact::unit_file). Only that rule
            // reads them, so what every other rule reads is unchanged.
            if (fact.is_cpp && !fact.unit_file.empty())
            {
                copies.push_back(&fact);
            }

            // location_key rather than the three fields written out here, because
            // entity_key appends the same string to a no-linkage entity's key and is
            // a total uniquifier only while the two agree exactly (system_rules.hpp).
            //
            // And the declaration's name, name space and whether it defines, because a
            // macro writes everything at the one place it is expanded: 'extern int32_t
            // name; int32_t name = 0;' is a declaration and a definition there, and
            // 'int32_t a = 0; int32_t b = 0;' two definitions. Kept as one, the fact
            // kept was whichever the merge put first -- the declaration as often as not,
            // which Rules 2.8 and 5.9 pass over, so a finding came and went between two
            // runs of one binary over one program, and the second object was never asked
            // at all. The copies of one declaration that several units read stay one:
            // they agree in all of it. entity_key tells the facts kept apart by it, the
            // name and the kind being part of that key and a fact with no linkage never
            // a definition. A reuse-only fact -- a C fact, and entity_key the C++
            // engine's -- adds its name alone, as it always has.
            key = location_key(fact) + ':' + fact.name;
            if (!fact.reuse_only)
            {
                key += ':' + std::to_string(static_cast<uint32_t>(fact.kind)) +
                       (fact.is_definition ? (fact.is_tentative ? ":t" : ":d") : ":-");
            }

            if (seen.insert(key).second)
            {
                unique.push_back(&fact);
            }
        }

        // Not a rule but a correction to one, which must see every unit's facts.
        withdraw_defined_union_keywords(unique, out);

        // **Partition by language before any rule sees a fact.**
        //
        // Two entirely separate questions share this engine now, and mixing their
        // inputs would be worse than mixing their outputs. Rule 8.6 asks whether an
        // identifier has exactly one external definition across the program; if a C++
        // unit's declarations were in the same pool, an overload set would look like a
        // name defined several times, and a C++ inline function defined in a header
        // would look like a redefinition. Neither is a question MISRA C asks of C++
        // code, and neither answer would mean anything.
        //
        // So the C rules below run over the C facts alone, and the C++ rules over the
        // C++ facts alone. emit_system() checks the same thing again on the way out, which
        // costs nothing and means a rule added later cannot get this wrong quietly.
        std::vector<const SymbolFact*> c_facts;
        std::vector<const SymbolFact*> cpp_facts;

        c_facts.reserve(unique.size());
        for (const SymbolFact* fact : unique)
        {
            if (fact->is_cpp)
            {
                cpp_facts.push_back(fact);
            }
            else
            {
                c_facts.push_back(fact);
            }
        }

        UsageFacts c_usage;
        UsageFacts cpp_usage;

        // A C++ unit's use of an object or function of C language linkage is the C
        // program's use as well, and only the C rules read it (UsageFact::c_linkage).
        c_usage.reserve(usage.size());
        for (const UsageFact& fact : usage)
        {
            if (fact.is_cpp && !fact.c_linkage)
            {
                cpp_usage.push_back(fact);
            }
            else
            {
                c_usage.push_back(fact);
            }
        }

        run_cpp_system_rules(cpp_facts, copies, cpp_usage, catalog, out);

        // R016 · 17.2, the half that reaches through other functions. A function always
        // has linkage, so the no-linkage filter below would not change what it reads.
        report_indirect_recursion(c_facts, "R016", catalog, out);

        unique          = std::move(c_facts);
        usage_for_rules = &c_usage;

        // R070 · 5.8 and R071 · 5.9 are the only rules that want block-scope objects,
        // because they are the only ones that ask about identifiers with *no* linkage.
        // Everything else is about entities that link, so they are filtered out once
        // here rather than guarded against in each rule.
        //
        // This is the C engine's answer to no linkage. The C++ engine gives a different
        // one and must: Rules 0.2.1 and 0.2.3 are *about* entities nothing outside the
        // unit can name, so they cannot be filtered away. It keeps them and makes each
        // one alone in its group instead -- entity_key in rules_cpp_system.cpp.
        report_defining_name_uniqueness(unique, catalog, out);

        std::vector<const SymbolFact*> linked;
        linked.reserve(unique.size());
        for (const SymbolFact* fact : unique)
        {
            if (!fact->no_linkage)
            {
                linked.push_back(fact);
            }
        }

        // R087 · 8.18 is a per-declaration question, so it is answered over the
        // deduplicated facts directly rather than over the grouped ones.
        report_tentative_definitions(linked, catalog, out);

        // R068 · 5.6 and R069 · 5.7 compare a name against every other name in the
        // program, across name spaces, so they work over all the facts at once.
        report_name_uniqueness(linked, catalog, out);

        // R063 · 5.1 asks a different question of the same facts: not whether a name
        // repeats, but whether two *different* external names are far enough apart.
        report_external_distinctness(linked, catalog, out);

        // R084 · 8.7, R085 · 8.9 and R058 · 2.8 are the rules that ask what the program
        // *uses*, which the declaration facts cannot answer on their own.
        report_usage(linked, *usage_for_rules, catalog, out);

        // Group the declarations of one object or function -- and nothing else. A C
        // typedef or tag carries no linkage flag, and keyed by its unit and name it
        // joined the group of a static object of the same name: until 2026-10-17
        // 'struct s_tally' beside 'static int32_t s_tally' was a Rule 8.3 finding, the
        // two declarations of one object said to spell its type two ways.
        std::unordered_map<std::string, std::vector<const SymbolFact*>> groups;
        std::string                                                     group_key;
        for (const SymbolFact* fact : linked)
        {
            if ((fact->kind != SymbolKind::Object) && (fact->kind != SymbolKind::Function))
            {
                continue;
            }

            if (fact->external)
            {
                group_key = "E:" + fact->name;
            }
            else
            {
                group_key = "I:" + std::to_string(fact->tu_id) + ':' + fact->name;
            }
            groups[group_key].push_back(fact);
        }

        for (auto& entry : groups)
        {
            std::vector<const SymbolFact*>& group = entry.second;
            if (group.size() < 2U)
            {
                continue; // a single declaration cannot be inconsistent with itself
            }

            // Deterministic report location, independent of collection order.
            std::sort(group.begin(), group.end(), [](const SymbolFact* a, const SymbolFact* b)
                      { return is_earlier(*a, *b); });

            // R040 · 8.6 (one definition) and R041 · 8.5 (declared in one file) both
            // apply to external identifiers.
            if (group.front()->external)
            {
                report_definitions(group, catalog, out);
                report_declarations(group, catalog, out);
            }

            // R083 · 8.3 applies to any entity declared more than once, whatever its
            // linkage — a static function's prototype and definition must agree too.
            report_interface_consistency(group, catalog, out);

            bool any_explicit = false;
            bool all_explicit = true;
            for (const SymbolFact* fact : group)
            {
                any_explicit = any_explicit || fact->has_alignment;
                all_explicit = all_explicit && fact->has_alignment;
            }

            if (!any_explicit)
            {
                continue; // no explicit alignment anywhere — compliant
            }

            bool inconsistent = !all_explicit; // some explicit, some not
            if (all_explicit)
            {
                for (const SymbolFact* fact : group)
                {
                    if (!same_alignment(*group.front(), *fact))
                    {
                        inconsistent = true;
                        break;
                    }
                }
            }

            if (inconsistent)
            {
                report_alignment(group, catalog, out);
            }
        }
    }
} // namespace envy_ast
