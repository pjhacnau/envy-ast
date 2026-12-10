/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules_cpp_streams.cpp
* Description: Detector for MISRA C++:2023 Rule 30.0.2 (R478) -- an input and an
*              output operation on one file stream with no positioning call
*              between them.
*
* Comment: The guideline is classified Undecidable, and the undecidable half is
*          every way another function can reach the same stream: a reference, a
*          pointer, a member, a global.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <clang/AST/ExprCXX.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Analysis/CFG.h>

#include "rule_visitor.hpp"

namespace envy_ast
{
    namespace detail
    {
        namespace
        {
            // What one call does to the file stream it is made on.
            enum class StreamOperation : uint8_t
            {
                Escape,      // not one of the library's stream operations: let it go
                Input,       // reads
                Output,      // writes
                Positioning, // positions, opens or closes: the direction is settled
                Neutral      // asks or sets something other than the file's content
            };

            // The direction of the last operation since the last positioning call.
            enum class StreamDirection : uint8_t
            {
                Clear,
                Read,
                Write
            };

            // Whether a declaration is inside namespace std at any depth -- a member of
            // one of its classes as well.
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

            // The library's own: in namespace std, and declared in a system header. A
            // project's operator added to namespace std is the project's code.
            bool is_library_declaration(const clang::Decl*          declaration,
                                        const clang::SourceManager& sources)
            {
                return declared_in_std(declaration) &&
                       sources.isInSystemHeader(declaration->getCanonicalDecl()->getLocation());
            }

            bool is_stream_class(const clang::CXXRecordDecl* record)
            {
                constexpr llvm::StringLiteral STREAM_CLASSES[] = {
                    "basic_filebuf", "basic_fstream", "basic_ios",       "basic_iostream",
                    "basic_istream", "basic_ostream", "basic_streambuf", "ios_base",
                };

                if ((record == nullptr) || (record->getIdentifier() == nullptr) ||
                    !declared_in_std(record))
                {
                    return false;
                }

                return std::find(std::begin(STREAM_CLASSES), std::end(STREAM_CLASSES),
                                 record->getName()) != std::end(STREAM_CLASSES);
            }

            // The two kinds of object tracked: a file stream, or a file buffer used
            // directly. A class derived from either is not -- its constructor may give
            // the stream another buffer, or hide the operators.
            bool is_tracked_type(clang::QualType type)
            {
                const clang::CXXRecordDecl* record = nullptr;

                if (type.isNull() || type->isReferenceType() || type->isDependentType())
                {
                    return false;
                }

                record = type.getCanonicalType()->getAsCXXRecordDecl();
                if ((record == nullptr) ||
                    !llvm::isa<clang::ClassTemplateSpecializationDecl>(record) ||
                    (record->getIdentifier() == nullptr) || !record->isInStdNamespace())
                {
                    return false;
                }

                return (record->getName() == "basic_fstream") ||
                       (record->getName() == "basic_filebuf");
            }

            // Whether a declaration makes its stream from a file name, or by default --
            // the Microsoft library can also build one over a FILE * the program keeps,
            // which the C library's fflush and fseek then position, and such a stream is
            // passed over (the fidelity review's amendment).
            bool made_from_file_name(const clang::VarDecl* variable)
            {
                const clang::Expr*               init      = variable->getInit();
                const clang::CXXConstructExpr*   construct = nullptr;
                const clang::CXXConstructorDecl* made      = nullptr;
                clang::QualType                  first;
                const clang::CXXRecordDecl*      record    = nullptr;
                bool                             stripping = true;

                while ((init != nullptr) && stripping)
                {
                    init = init->IgnoreParens();
                    if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(init))
                    {
                        init = cleanups->getSubExpr();
                    }
                    else if (const auto* temporary =
                                 llvm::dyn_cast<clang::MaterializeTemporaryExpr>(init))
                    {
                        init = temporary->getSubExpr();
                    }
                    else if (const auto* bound =
                                 llvm::dyn_cast<clang::CXXBindTemporaryExpr>(init))
                    {
                        init = bound->getSubExpr();
                    }
                    else if (const auto* functional =
                                 llvm::dyn_cast<clang::CXXFunctionalCastExpr>(init))
                    {
                        init = functional->getSubExpr();
                    }
                    else if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(init))
                    {
                        init = (cast->getCastKind() == clang::CK_NoOp) ? cast->getSubExpr()
                                                                       : nullptr;
                    }
                    else if (const auto* copy = llvm::dyn_cast<clang::CXXConstructExpr>(init))
                    {
                        if (copy->isElidable() && (copy->getNumArgs() == 1U))
                        {
                            init = copy->getArg(0U);
                        }
                        else
                        {
                            stripping = false;
                        }
                    }
                    else
                    {
                        stripping = false;
                    }
                }

                construct = llvm::dyn_cast_or_null<clang::CXXConstructExpr>(init);
                if (construct == nullptr)
                {
                    return false;
                }

                made = construct->getConstructor();
                if ((construct->getNumArgs() == 0U) || (made->getNumParams() == 0U))
                {
                    return true;
                }

                if (made->isCopyOrMoveConstructor())
                {
                    return false;
                }

                first = made->getParamDecl(0U)->getType().getNonReferenceType();
                if (first->isPointerType())
                {
                    return first->getPointeeType()->isAnyCharacterType();
                }

                record = first->getAsCXXRecordDecl();

                return (record != nullptr) && (record->getIdentifier() != nullptr) &&
                       declared_in_std(record) &&
                       ((record->getName() == "basic_string") || (record->getName() == "path"));
            }

            const clang::Expr* receiver_of(const clang::CallExpr* call)
            {
                if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
                {
                    return member->getImplicitObjectArgument();
                }

                return (call->getNumArgs() > 0U) ? call->getArg(0U) : nullptr;
            }

            // Whether a library call hands back, by reference, the stream it was made on.
            bool returns_its_stream(const clang::CallExpr*      call,
                                    const clang::SourceManager& sources)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();
                clang::QualType            result;

                if ((callee == nullptr) || !is_library_declaration(callee, sources))
                {
                    return false;
                }

                result = callee->getReturnType();

                return result->isLValueReferenceType() &&
                       is_stream_class(result->getPointeeType()->getAsCXXRecordDecl());
            }

            // Whether a library call hands back a pointer to the buffer it was made on --
            // basic_filebuf's open and close do.
            bool returns_its_buffer(const clang::CallExpr* call)
            {
                const clang::FunctionDecl* callee = call->getDirectCallee();

                return (callee != nullptr) && callee->getReturnType()->isPointerType() &&
                       is_stream_class(
                           callee->getReturnType()->getPointeeType()->getAsCXXRecordDecl());
            }

            const clang::Expr* strip(const clang::Expr* expr)
            {
                const auto* cast = static_cast<const clang::ImplicitCastExpr*>(nullptr);

                expr = expr->IgnoreParens();
                cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr);
                while ((cast != nullptr) &&
                       ((cast->getCastKind() == clang::CK_DerivedToBase) ||
                        (cast->getCastKind() == clang::CK_UncheckedDerivedToBase) ||
                        (cast->getCastKind() == clang::CK_NoOp)))
                {
                    expr = cast->getSubExpr()->IgnoreParens();
                    cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr);
                }

                return expr;
            }

            // The variable a stream expression names, through the chain of the library's
            // operations that hand back the stream they were given.
            const clang::VarDecl* root_of(const clang::Expr*          expr,
                                          const clang::SourceManager& sources)
            {
                const clang::CallExpr* call = nullptr;

                while (expr != nullptr)
                {
                    expr = strip(expr);
                    if (const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(expr))
                    {
                        return llvm::dyn_cast<clang::VarDecl>(named->getDecl());
                    }

                    call = llvm::dyn_cast<clang::CallExpr>(expr);
                    if ((call == nullptr) || !returns_its_stream(call, sources))
                    {
                        return nullptr;
                    }

                    expr = receiver_of(call);
                }

                return nullptr;
            }

            // The function a manipulator argument names, or nullptr.
            const clang::FunctionDecl* manipulator_of(const clang::Expr* argument)
            {
                const clang::Expr* named = argument->IgnoreParenImpCasts();

                if (const auto* address = llvm::dyn_cast<clang::UnaryOperator>(named))
                {
                    if (address->getOpcode() == clang::UO_AddrOf)
                    {
                        named = address->getSubExpr()->IgnoreParenImpCasts();
                    }
                }

                const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(named);

                return (reference != nullptr)
                           ? llvm::dyn_cast<clang::FunctionDecl>(reference->getDecl())
                           : nullptr;
            }

            // The library call that made a manipulator object, read through the
            // temporaries around it -- 'std::setw( 4 )' -- or the empty name.
            llvm::StringRef producing_call(const clang::Expr*          argument,
                                           const clang::SourceManager& sources)
            {
                const clang::Expr*         made      = argument;
                const clang::FunctionDecl* callee    = nullptr;
                bool                       stripping = true;

                while (stripping)
                {
                    made = made->IgnoreParenImpCasts();
                    if (const auto* temporary =
                            llvm::dyn_cast<clang::MaterializeTemporaryExpr>(made))
                    {
                        made = temporary->getSubExpr();
                    }
                    else if (const auto* bound =
                                 llvm::dyn_cast<clang::CXXBindTemporaryExpr>(made))
                    {
                        made = bound->getSubExpr();
                    }
                    else if (const auto* copy = llvm::dyn_cast<clang::CXXConstructExpr>(made))
                    {
                        if ((copy->getNumArgs() == 1U) &&
                            copy->getConstructor()->isCopyOrMoveConstructor())
                        {
                            made = copy->getArg(0U);
                        }
                        else
                        {
                            stripping = false;
                        }
                    }
                    else
                    {
                        stripping = false;
                    }
                }

                const auto* call = llvm::dyn_cast<clang::CallExpr>(made);
                callee           = (call != nullptr) ? call->getDirectCallee() : nullptr;
                if ((callee == nullptr) || !callee->getDeclName().isIdentifier() ||
                    !is_library_declaration(callee, sources))
                {
                    return llvm::StringRef();
                }

                return callee->getName();
            }

            // Whether a type is one of the library's own whose name is reserved to the
            // implementation -- the object std::setw and its siblings return.
            bool reserved_library_record(clang::QualType type)
            {
                const clang::CXXRecordDecl* record =
                    type.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();

                return (record != nullptr) && (record->getIdentifier() != nullptr) &&
                       declared_in_std(record) && record->getName().starts_with("_");
            }

            // Which stream a manipulator function works on, from its one parameter:
            // 'b' for ios_base or basic_ios, 'o' for an output and 'i' for an input
            // stream, '?' for anything else.
            char manipulator_kind(const clang::FunctionDecl* manipulator)
            {
                const clang::CXXRecordDecl* record = nullptr;

                if (manipulator->getNumParams() != 1U)
                {
                    return '?';
                }

                record = manipulator->getParamDecl(0U)
                             ->getType()
                             .getNonReferenceType()
                             ->getAsCXXRecordDecl();
                if ((record == nullptr) || (record->getIdentifier() == nullptr))
                {
                    return '?';
                }

                if ((record->getName() == "ios_base") || (record->getName() == "basic_ios"))
                {
                    return 'b';
                }

                if (record->getName() == "basic_ostream")
                {
                    return 'o';
                }

                return (record->getName() == "basic_istream") ? 'i' : '?';
            }

            // An insertion or an extraction: a value written or read, a manipulator, or
            // the object a manipulator function of the library made.
            StreamOperation classify_transfer(const clang::CallExpr* call, bool output,
                                              const clang::SourceManager& sources)
            {
                const clang::FunctionDecl* callee      = call->getDirectCallee();
                const clang::Expr*         operand     = nullptr;
                const clang::FunctionDecl* manipulator = nullptr;
                clang::QualType            parameter;
                llvm::StringRef            name;
                llvm::StringRef            producer;
                char                       kind = '?';

                if (call->getNumArgs() < 2U)
                {
                    return StreamOperation::Escape;
                }

                operand   = call->getArg(1U);
                parameter = llvm::isa<clang::CXXMethodDecl>(callee)
                                ? callee->getParamDecl(0U)->getType()
                                : callee->getParamDecl(1U)->getType();

                if (parameter->isFunctionPointerType() || parameter->isFunctionReferenceType())
                {
                    manipulator = manipulator_of(operand);
                    if ((manipulator == nullptr) ||
                        !is_library_declaration(manipulator, sources))
                    {
                        return StreamOperation::Escape; // the project's code gets the stream
                    }

                    kind = manipulator_kind(manipulator);
                    name = manipulator->getDeclName().isIdentifier() ? manipulator->getName()
                                                                     : llvm::StringRef();
                    if (kind == 'b')
                    {
                        return StreamOperation::Neutral;
                    }

                    if (output && (kind == 'o'))
                    {
                        if ((name == "endl") || (name == "ends"))
                        {
                            return StreamOperation::Output;
                        }

                        // An unrecognised manipulator forgets the direction: it can cost a
                        // finding, never make one.
                        return (name == "flush") ? StreamOperation::Neutral
                                                 : StreamOperation::Positioning;
                    }

                    if (!output && (kind == 'i') && (name == "ws"))
                    {
                        return StreamOperation::Input;
                    }

                    return StreamOperation::Positioning;
                }

                if (!llvm::isa<clang::CXXMethodDecl>(callee) &&
                    reserved_library_record(operand->getType()))
                {
                    producer = producing_call(operand, sources);
                    if ((producer == "setw") || (producer == "setprecision") ||
                        (producer == "setfill") || (producer == "setbase") ||
                        (producer == "setiosflags") || (producer == "resetiosflags"))
                    {
                        return StreamOperation::Neutral;
                    }

                    if (output && ((producer == "quoted") || (producer == "put_money") ||
                                   (producer == "put_time")))
                    {
                        return StreamOperation::Output;
                    }

                    if (!output && ((producer == "quoted") || (producer == "get_money") ||
                                    (producer == "get_time")))
                    {
                        return StreamOperation::Input;
                    }

                    return StreamOperation::Positioning;
                }

                return output ? StreamOperation::Output : StreamOperation::Input;
            }

            // What one call of the library's does to the stream it is made on. Anything
            // whose effect on a file buffer the library leaves open -- sync, pubsync,
            // imbue, pubsetbuf, rdbuf, swap, an assignment -- lets the stream go.
            StreamOperation classify(const clang::CallExpr*      call,
                                     const clang::SourceManager& sources)
            {
                constexpr llvm::StringLiteral INPUTS[] = {
                    "get",    "getline", "ignore", "peek",   "putback",   "read",    "readsome",
                    "sbumpc", "sgetc",   "sgetn",  "snextc", "sputbackc", "sungetc", "unget",
                };
                constexpr llvm::StringLiteral OUTPUTS[] = { "put", "sputc", "sputn", "write" };
                constexpr llvm::StringLiteral POSITIONING[] = {
                    "close", "open",  "pubseekoff", "pubseekpos",
                    "seekg", "seekp", "tellg",      "tellp",
                };
                constexpr llvm::StringLiteral NEUTRAL[] = {
                    "bad",       "clear",     "eof",    "exceptions", "fail",
                    "fill",      "flags",     "flush",  "gcount",     "getloc",
                    "good",      "is_open",   "iword",  "narrow",     "operator bool",
                    "operator!", "precision", "pword",  "rdstate",    "setf",
                    "setstate",  "tie",       "unsetf", "widen",      "width",
                };

                const clang::FunctionDecl* callee = call->getDirectCallee();
                std::string                name;

                if ((callee == nullptr) || !is_library_declaration(callee, sources))
                {
                    return StreamOperation::Escape;
                }

                name = callee->getDeclName().getAsString();
                if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(callee))
                {
                    if (!is_stream_class(method->getParent()))
                    {
                        return StreamOperation::Escape;
                    }

                    if ((name == "operator>>") || (name == "operator<<"))
                    {
                        return classify_transfer(call, name == "operator<<", sources);
                    }

                    if (std::find(std::begin(INPUTS), std::end(INPUTS), name) !=
                        std::end(INPUTS))
                    {
                        return StreamOperation::Input;
                    }

                    if (std::find(std::begin(OUTPUTS), std::end(OUTPUTS), name) !=
                        std::end(OUTPUTS))
                    {
                        return StreamOperation::Output;
                    }

                    if (std::find(std::begin(POSITIONING), std::end(POSITIONING), name) !=
                        std::end(POSITIONING))
                    {
                        return StreamOperation::Positioning;
                    }

                    return (std::find(std::begin(NEUTRAL), std::end(NEUTRAL), name) !=
                            std::end(NEUTRAL))
                               ? StreamOperation::Neutral
                               : StreamOperation::Escape;
                }

                if ((name == "operator>>") || (name == "operator<<"))
                {
                    return classify_transfer(call, name == "operator<<", sources);
                }

                if ((name == "getline") || (name == "ws"))
                {
                    return StreamOperation::Input;
                }

                if ((name == "endl") || (name == "ends") || (name == "print") ||
                    (name == "println"))
                {
                    return StreamOperation::Output;
                }

                return (name == "flush") ? StreamOperation::Neutral : StreamOperation::Escape;
            }

            // The file streams a body declares, outside the lambdas and local classes in
            // it, which are analysed as functions of their own.
            class StreamCandidates : public clang::RecursiveASTVisitor<StreamCandidates>
            {
            public:
                std::vector<const clang::VarDecl*> found;

            public:
                bool TraverseLambdaExpr(clang::LambdaExpr*)
                {
                    return true;
                }

                bool TraverseCXXRecordDecl(clang::CXXRecordDecl*)
                {
                    return true;
                }

                bool VisitVarDecl(clang::VarDecl* variable)
                {
                    if (variable->hasLocalStorage() &&
                        !llvm::isa<clang::ParmVarDecl>(variable) &&
                        is_tracked_type(variable->getType()) && made_from_file_name(variable))
                    {
                        found.push_back(variable);
                    }

                    return true;
                }
            };

            // Every evaluated mention of one variable, inside the lambdas of the body as
            // well -- a mention there is a capture.
            class StreamMentions : public clang::RecursiveASTVisitor<StreamMentions>
            {
            public:
                const clang::VarDecl*                  target = nullptr;
                std::vector<const clang::DeclRefExpr*> uses;

            public:
                bool VisitDeclRefExpr(clang::DeclRefExpr* named)
                {
                    if (named->getDecl() == target)
                    {
                        uses.push_back(named);
                    }

                    return true;
                }

                bool TraverseUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr)
                {
                    if (!expr->isArgumentType() &&
                        expr->getArgumentExpr()->getType()->isVariableArrayType())
                    {
                        return clang::RecursiveASTVisitor<
                            StreamMentions>::TraverseUnaryExprOrTypeTraitExpr(expr);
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

                bool TraverseCXXTypeidExpr(clang::CXXTypeidExpr* expr)
                {
                    if (!expr->isTypeOperand() && !expr->isPotentiallyEvaluated())
                    {
                        return true;
                    }

                    return clang::RecursiveASTVisitor<StreamMentions>::TraverseCXXTypeidExpr(
                        expr);
                }
            };

            // Every statement of a subtree, for the try blocks a handler belongs to.
            class StatementCollector : public clang::RecursiveASTVisitor<StatementCollector>
            {
            public:
                std::unordered_set<const clang::Stmt*> found;

            public:
                bool VisitStmt(clang::Stmt* statement)
                {
                    found.insert(statement);

                    return true;
                }
            };
        } // namespace

        /*
         *   One function's tracked file streams, the operations on them, and the
         *   forward analysis over its graph that says which of them switch direction
         *   on every path.
         */
        class RuleVisitor::FileStreamDirections
        {
        public:
            FileStreamDirections(RuleVisitor& visitor, clang::FunctionDecl* function)
                : visitor(visitor), function(function),
                  sources(visitor.context.getSourceManager())
            {
            }

            void run()
            {
                StreamCandidates                                            candidates;
                std::unordered_map<const clang::CallExpr*, StreamOperation> saved;
                const clang::CFG*                                           graph    = nullptr;
                clang::AnalysisDeclContext*                                 analysis = nullptr;

                candidates.TraverseStmt(function->getBody());
                if (candidates.found.empty())
                {
                    return;
                }

                for (const clang::VarDecl* variable : candidates.found)
                {
                    saved = operations;
                    if (escapes(variable))
                    {
                        operations = saved;
                        continue;
                    }

                    index[variable] = streams.size();
                    streams.push_back(variable);
                }

                if (streams.empty())
                {
                    return;
                }

                analysis = visitor.analysis_for(function);
                graph    = (analysis != nullptr) ? analysis->getCFG() : nullptr;
                if (graph != nullptr)
                {
                    flow(*graph);
                }
            }

        private:
            RuleVisitor&                                                visitor;
            clang::FunctionDecl*                                        function = nullptr;
            const clang::SourceManager&                                 sources;
            std::vector<const clang::VarDecl*>                          streams;
            std::unordered_map<const clang::VarDecl*, std::size_t>      index;
            std::unordered_map<const clang::CallExpr*, StreamOperation> operations;

            // Whether anything but the library's own stream operations receives the
            // variable, or a stream one of them hands back; and whether two of its
            // operations that change what is known sit where the language does not
            // order them. Either lets the object go.
            bool escapes(const clang::VarDecl* variable)
            {
                StreamMentions                      mentions;
                const clang::Expr*                  current = nullptr;
                const clang::Stmt*                  parent  = nullptr;
                const clang::CallExpr*              call    = nullptr;
                StreamOperation                     kind    = StreamOperation::Escape;
                std::vector<const clang::CallExpr*> mine;
                std::unordered_map<const clang::Expr*, std::vector<const clang::CallExpr*>>
                     by_expression;
                bool walking = true;

                mentions.target = variable;
                mentions.TraverseStmt(function->getBody());

                for (const clang::DeclRefExpr* use : mentions.uses)
                {
                    if (use->refersToEnclosingVariableOrCapture())
                    {
                        return true;
                    }

                    current = use;
                    walking = true;
                    while (walking)
                    {
                        parent = visitor.parent_statement_of(current);
                        while ((parent != nullptr) &&
                               (llvm::isa<clang::ParenExpr>(parent) ||
                                (llvm::isa<clang::ImplicitCastExpr>(parent) &&
                                 (strip(llvm::cast<clang::Expr>(parent)) != parent))))
                        {
                            current = llvm::cast<clang::Expr>(parent);
                            parent  = visitor.parent_statement_of(current);
                        }

                        call = nullptr;
                        if (parent == nullptr)
                        {
                            return true; // bound, or in a type: reachable some other way
                        }

                        if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(parent))
                        {
                            call = llvm::dyn_cast_or_null<clang::CXXMemberCallExpr>(
                                visitor.parent_statement_of(member));
                            if ((call == nullptr) ||
                                (call->getCallee()->IgnoreParens() != member))
                            {
                                return true;
                            }
                        }
                        else if (const auto* plain = llvm::dyn_cast<clang::CallExpr>(parent))
                        {
                            if (llvm::isa<clang::CXXMemberCallExpr>(plain) ||
                                (receiver_of(plain) == nullptr) ||
                                (strip(receiver_of(plain)) != strip(current)))
                            {
                                return true; // an argument of a call, not the stream it is on
                            }

                            call = plain;
                        }
                        else if (visitor.is_value_discarded(current))
                        {
                            break;
                        }
                        else
                        {
                            return true;
                        }

                        kind = classify(call, sources);
                        if (kind == StreamOperation::Escape)
                        {
                            return true;
                        }

                        operations[call] = kind;
                        mine.push_back(call);
                        if (returns_its_buffer(call))
                        {
                            if (!buffer_result_harmless(call))
                            {
                                return true;
                            }

                            walking = false;
                        }
                        else if (returns_its_stream(call, sources))
                        {
                            current = call;
                        }
                        else
                        {
                            walking = false;
                        }
                    }
                }

                // Two operations that change what is known, of different kinds, in one
                // full expression the language does not order.
                for (const clang::CallExpr* operation : mine)
                {
                    if (operations[operation] != StreamOperation::Neutral)
                    {
                        by_expression[visitor.full_expression_of(operation)].push_back(
                            operation);
                    }
                }

                for (const auto& group : by_expression)
                {
                    if (!group_ordered(group.second))
                    {
                        return true;
                    }
                }

                return false;
            }

            bool group_ordered(const std::vector<const clang::CallExpr*>& group)
            {
                std::size_t first  = 0U;
                std::size_t second = 0U;

                for (first = 0U; first < group.size(); ++first)
                {
                    for (second = first + 1U; second < group.size(); ++second)
                    {
                        if ((operations[group[first]] != operations[group[second]]) &&
                            !ordered(group[first], group[second]))
                        {
                            return false;
                        }
                    }
                }

                return true;
            }

            // The pointer basic_filebuf's open and close hand back is the buffer itself;
            // it is harmless only thrown away, tested or compared with null.
            bool buffer_result_harmless(const clang::CallExpr* call) const
            {
                const clang::Stmt* current = call;
                const clang::Stmt* parent  = visitor.parent_statement_of(current);

                while ((parent != nullptr) && llvm::isa<clang::ParenExpr>(parent))
                {
                    current = parent;
                    parent  = visitor.parent_statement_of(current);
                }

                if (visitor.is_value_discarded(llvm::cast<clang::Expr>(current)))
                {
                    return true;
                }

                if (const auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent))
                {
                    return cast->getCastKind() == clang::CK_PointerToBoolean;
                }

                if (const auto* op = llvm::dyn_cast_or_null<clang::BinaryOperator>(parent))
                {
                    return op->isEqualityOp() &&
                           (op->getLHS()->IgnoreParenImpCasts()->isNullPointerConstant(
                                visitor.context, clang::Expr::NPC_ValueDependentIsNotNull) ||
                            op->getRHS()->IgnoreParenImpCasts()->isNullPointerConstant(
                                visitor.context, clang::Expr::NPC_ValueDependentIsNotNull));
                }

                return false;
            }

            // Whether the language orders two calls of one full expression: one inside
            // the other, or the two meeting at an operator that sequences its operands.
            // The comma, && and || and the conditional operator do so in every standard;
            // from C++17 the shifts, a built-in assignment, the overloaded forms of the
            // shifts, comma, && and ||, and a member call's object before its arguments
            // do too -- and Clang's graph lays those out in that order. An overloaded
            // assignment is not among them: C++17 evaluates its right operand first, and
            // the graph its left (the reviews' amendment).
            bool ordered(const clang::Stmt* first, const clang::Stmt* second) const
            {
                const bool later = visitor.context.getLangOpts().CPlusPlus17;
                std::vector<const clang::Stmt*> above;
                const clang::Stmt*              meet = nullptr;
                const clang::Stmt*              node = nullptr;

                for (node = first; node != nullptr; node = visitor.parent_statement_of(node))
                {
                    above.push_back(node);
                }

                for (node = second; (node != nullptr) && (meet == nullptr);
                     node = visitor.parent_statement_of(node))
                {
                    if (std::find(above.begin(), above.end(), node) != above.end())
                    {
                        meet = node;
                    }
                }

                if (meet == nullptr)
                {
                    return false;
                }

                if ((meet == first) || (meet == second))
                {
                    return true;
                }

                if (llvm::isa<clang::AbstractConditionalOperator>(meet))
                {
                    return true;
                }

                if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(meet))
                {
                    if ((op->getOpcode() == clang::BO_Comma) || op->isLogicalOp())
                    {
                        return true;
                    }

                    return later && (op->isAssignmentOp() || op->isShiftOp());
                }

                if (const auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(meet))
                {
                    return later && ((op->getOperator() == clang::OO_LessLess) ||
                                     (op->getOperator() == clang::OO_GreaterGreater) ||
                                     (op->getOperator() == clang::OO_Comma) ||
                                     (op->getOperator() == clang::OO_AmpAmp) ||
                                     (op->getOperator() == clang::OO_PipePipe));
                }

                if (const auto* call = llvm::dyn_cast<clang::CXXMemberCallExpr>(meet))
                {
                    return later && (within(first, call->getCallee(), meet) ||
                                     within(second, call->getCallee(), meet));
                }

                return false;
            }

            // Whether @p node lies inside @p holder, looking no higher than @p stop.
            bool within(const clang::Stmt* node, const clang::Stmt* holder,
                        const clang::Stmt* stop) const
            {
                while ((node != nullptr) && (node != stop))
                {
                    if (node == holder)
                    {
                        return true;
                    }

                    node = visitor.parent_statement_of(node);
                }

                return false;
            }

            // The analysis: a forward pass to a fixed point, every slot moving only towards
            // Clear, then one pass that reports.
            void flow(const clang::CFG& graph)
            {
                std::vector<std::optional<std::vector<StreamDirection>>> in(
                    graph.getNumBlockIDs());
                std::vector<const clang::CFGBlock*> pending;
                const std::vector<StreamDirection>  clear(streams.size(),
                                                          StreamDirection::Clear);
                std::unordered_map<const clang::Stmt*, std::vector<const clang::CFGBlock*>>
                                                           try_members;
                std::unordered_set<const clang::CFGBlock*> seeded;
                std::vector<StreamDirection>               state;
                const clang::CFGBlock*                     block   = nullptr;
                const clang::CFGBlock*                     reached = nullptr;
                const clang::CXXTryStmt*                   attempt = nullptr;
                StatementCollector                         collector;
                std::optional<clang::CFGStmt>              element;

                // Each handler's dispatch block, by the statements of the try block it
                // belongs to: it is seeded once one of them is reached.
                for (auto dispatch = graph.try_blocks_begin();
                     dispatch != graph.try_blocks_end(); ++dispatch)
                {
                    attempt = llvm::dyn_cast_or_null<clang::CXXTryStmt>(
                        (*dispatch)->getTerminatorStmt());
                    if (attempt == nullptr)
                    {
                        continue;
                    }

                    collector.found.clear();
                    collector.TraverseStmt(
                        const_cast<clang::CompoundStmt*>(attempt->getTryBlock()));
                    for (const clang::Stmt* member : collector.found)
                    {
                        try_members[member].push_back(*dispatch);
                    }
                }

                in[graph.getEntry().getBlockID()] = clear;
                pending.push_back(&graph.getEntry());

                while (!pending.empty())
                {
                    block = pending.back();
                    pending.pop_back();
                    state = *in[block->getBlockID()];

                    for (const clang::CFGElement& part : *block)
                    {
                        transfer(state, part, false);

                        element = part.getAs<clang::CFGStmt>();
                        if (!element.has_value() ||
                            (try_members.count(element->getStmt()) == 0U))
                        {
                            continue;
                        }

                        for (const clang::CFGBlock* dispatch : try_members[element->getStmt()])
                        {
                            if (seeded.insert(dispatch).second)
                            {
                                join(in, pending, dispatch, clear);
                            }
                        }
                    }

                    for (const clang::CFGBlock::AdjacentBlock& next : block->succs())
                    {
                        reached = next.getReachableBlock();
                        if (reached != nullptr)
                        {
                            join(in, pending, reached, state);
                        }
                    }
                }

                for (const clang::CFGBlock* current : graph)
                {
                    if (!in[current->getBlockID()].has_value())
                    {
                        continue; // no path reaches it
                    }

                    state = *in[current->getBlockID()];
                    for (const clang::CFGElement& part : *current)
                    {
                        transfer(state, part, true);
                    }
                }
            }

            // Two paths meeting: what both say is kept, what they disagree about is
            // forgotten.
            static void join(std::vector<std::optional<std::vector<StreamDirection>>>& in,
                             std::vector<const clang::CFGBlock*>&                      pending,
                             const clang::CFGBlock*                                    block,
                             const std::vector<StreamDirection>&                       state)
            {
                std::optional<std::vector<StreamDirection>>& slot    = in[block->getBlockID()];
                std::size_t                                  item    = 0U;
                bool                                         changed = false;

                if (!slot.has_value())
                {
                    slot = state;
                    pending.push_back(block);
                    return;
                }

                for (item = 0U; item < state.size(); ++item)
                {
                    if (((*slot)[item] != state[item]) &&
                        ((*slot)[item] != StreamDirection::Clear))
                    {
                        (*slot)[item] = StreamDirection::Clear;
                        changed       = true;
                    }
                }

                if (changed)
                {
                    pending.push_back(block);
                }
            }

            void transfer(std::vector<StreamDirection>& state, const clang::CFGElement& part,
                          bool report_now)
            {
                const std::optional<clang::CFGStmt> element = part.getAs<clang::CFGStmt>();
                const clang::Stmt*                  node    = nullptr;
                const clang::VarDecl*               owner   = nullptr;
                const clang::CallExpr*              call    = nullptr;
                StreamDirection*                    known   = nullptr;

                if (!element.has_value())
                {
                    return;
                }

                node = element->getStmt();
                if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(node))
                {
                    for (const clang::Decl* declared : declaration->decls())
                    {
                        owner = llvm::dyn_cast<clang::VarDecl>(declared);
                        if ((owner != nullptr) && (index.count(owner) != 0U))
                        {
                            state[index[owner]] = StreamDirection::Clear; // a new object
                        }
                    }

                    return;
                }

                call = llvm::dyn_cast<clang::CallExpr>(node);
                if ((call == nullptr) || (operations.count(call) == 0U))
                {
                    return;
                }

                owner = root_of(receiver_of(call), sources);
                if ((owner == nullptr) || (index.count(owner) == 0U))
                {
                    return;
                }

                known = &state[index[owner]];
                switch (operations[call])
                {
                case StreamOperation::Input:
                    if (report_now && (*known == StreamDirection::Write))
                    {
                        report(call, owner, true);
                    }
                    *known = StreamDirection::Read;
                    break;
                case StreamOperation::Output:
                    if (report_now && (*known == StreamDirection::Read))
                    {
                        report(call, owner, false);
                    }
                    *known = StreamDirection::Write;
                    break;
                case StreamOperation::Positioning:
                    *known = StreamDirection::Clear;
                    break;
                default:
                    break;
                }
            }

            void report(const clang::CallExpr* call, const clang::VarDecl* stream,
                        bool read_after_write)
            {
                clang::SourceLocation where = call->getBeginLoc();
                const std::string     name  = stream->getNameAsString();

                if (const auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call))
                {
                    where = op->getOperatorLoc();
                }
                else if (llvm::isa<clang::CXXMemberCallExpr>(call))
                {
                    where = call->getExprLoc();
                }

                // The requirement, never a consequence: a write directly after a read
                // that reached the end of the file is one the C library allows, and the
                // guideline still asks for a positioning call there (the reading R478-D2).
                visitor.reporter.report(
                    "R478", where,
                    std::string(read_after_write
                                    ? "Every path to this read from the file stream '"
                                    : "Every path to this write to the file stream '") +
                        name +
                        (read_after_write ? "' last wrote to it" : "' last read from it") +
                        ", with no seekg, seekp, tellg, tellp, pubseekoff or pubseekpos "
                        "between the two. A file stream shares one position between its input "
                        "and its output, and the guideline asks for one of those calls "
                        "wherever the stream changes direction" +
                        (read_after_write
                             ? " — flushing the stream with flush() or std::flush is not one."
                             : ", after a read that reached the end of the file as well.") +
                        " Reposition it first.");
            }
        };

        // R478 · MISRA C++:2023 Rule 30.0.2 — reports a read and a write on one
        // file stream with no positioning operation between them. A definition with a body
        // nobody has to instantiate, outside a system header: not a template's pattern, whose
        // instantiations answer for it, not a defaulted member, not a coroutine.
        void RuleVisitor::check_file_stream_direction(clang::FunctionDecl* function)
        {
            if (!is_cpp || (function == nullptr) || !function->isThisDeclarationADefinition() ||
                (function->getBody() == nullptr) ||
                llvm::cast<clang::DeclContext>(function)->isDependentContext() ||
                function->isDefaulted() ||
                llvm::isa<clang::CoroutineBodyStmt>(function->getBody()) ||
                context.getSourceManager().isInSystemHeader(function->getLocation()))
            {
                return;
            }

            FileStreamDirections check(*this, function);

            check.run();
        }
    } // namespace detail
} // namespace envy_ast
