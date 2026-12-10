/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rules.hpp
* Description: Rule-evaluation entry point.
*
* Comment: Rules are C++ code, not data: the detection logic here is compiled
*          in.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <cstdint>

#include <string>

#include <clang/Basic/SourceLocation.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

namespace clang
{
    class CompilerInstance;
    class SourceManager;
    class ASTContext;
    class Decl;
    class IdentifierInfo;
    class Preprocessor;
} // namespace clang

namespace envy_ast
{
    /*
     *   What the preprocessor layer saw, for the rules the AST layer cannot answer
     *   alone. The two layers run one after the other over the same unit and until now
     *   shared only a violation list; Rule 5.5 needs more than that — it compares every
     *   identifier the unit declares against every macro name the unit ever defined.
     *
     *   "Ever defined" is the point. The rule applies "regardless of whether the
     *   definition is still in force", so reading the preprocessor's live macro table
     *   once parsing is done would miss exactly the names a #undef removed. They have to
     *   be collected as the directives go by.
     *
     *   One instance per translation unit, filled during preprocessing and read once the
     *   AST is built — so nothing is shared between the analyzer's worker threads.
     */
    struct MacroFacts
    {
        // Every macro name the project defined in this unit, keyed by the prefix an
        // implementation is obliged to tell apart, mapped to the name as written.
        // Macros from system headers and the compiler's predefines are excluded, as
        // they are for Rule 5.4.
        std::unordered_map<std::string, std::string> defined_names;

        // Every identifier written into a macro's *replacement list*.
        //
        // Chapter 2's "is this used at all" rules need these. A hardware-register
        // header is the case that shows why:
        //
        //     typedef struct { ... } CAN_MSG_t;
        //     #define CAN_MSG ((CAN_MSG_t *)(CAN_MSG_BASE_ADDR))
        //
        // A unit that never expands CAN_MSG produces no TypeLoc naming CAN_MSG_t, so a
        // detector reading the syntax tree alone calls the typedef unused — while the
        // name sits in plain sight two lines below it, and deleting it would break the
        // macro. The name is written in the program; that it is written in a macro
        // rather than a declarator is not a distinction those rules draw.
        std::unordered_set<std::string> mentioned_names;
    };

    /*
     *   One error the compiler reported while it built a unit's tree: where, and whether
     *   it was fatal -- after a fatal error the compiler reports nothing more, so what it
     *   built from there on cannot be told apart from what it silently dropped.
     */
    struct ParseError
    {
        clang::SourceLocation where;
        bool                  fatal = false;
    };

    /*
     *   Which of the compiler's lifetime warnings a C++ unit raised: a local variable
     *   left referring to a temporary that its own initialization destroys, the same left
     *   by an assignment, and a return handing back storage of the function's own frame
     *   or of a temporary. MISRA C++ Rule 6.8.1 (R341) reads them, and the AST layer
     *   decides which describe an access it can prove.
     */
    enum class LifetimeWarning : uint8_t
    {
        DanglingVariable,
        DanglingAssignment,
        ReturnedLocal,
        ReturnedTemporary
    };

    struct LifetimeDiagnostic
    {
        LifetimeWarning       kind = LifetimeWarning::DanglingVariable;
        clang::SourceLocation where;

        // What the compiler was instantiating when it warned, outermost first, each by
        // its canonical declaration -- empty for a warning about code no template made.
        // A warning in one specialization carries the pattern's place, which every
        // other specialization shares, so this says which one it is about.
        std::vector<const clang::Decl*> instantiating;
    };

    /*
     *   What the diagnostic surface saw that another layer has to decide.
     *
     *   Rule 20.14 has a case the two surfaces answer between them. Clang reports an
     *   #else or #elif that has no #if in its own file, and says nothing more -- but
     *   whether that branch is the far end of a conditional the INCLUDING file opened
     *   around the #include, and closed again itself, is a question about directives the
     *   compiler has already handed to the callbacks. The diagnostic arrives while the
     *   included file is being read, before the includer's #endif has been seen, so the
     *   consumer records where the branch is and the preprocessor layer decides once the
     *   unit has been read.
     *
     *   And the AST layer reads where the parse failed (errors, built_with_errors): a
     *   rule that answers from what the tree LACKS cannot trust a stretch of it the
     *   compiler could not build.
     *
     *   One instance per translation unit, like MacroFacts.
     */
    struct DirectiveDiagnostics
    {
        // Every #else, #elif, #elifdef and #elifndef Clang reported as having no #if
        // in its own file, in the order reported.
        std::vector<clang::SourceLocation> orphan_branches;

        // The build's own -Wundef-prefix warnings, owed to it. Clang issues that
        // warning only while -Wundef is ignored, and the diagnostic surface turns
        // -Wundef on as a remark so that Rule 20.9 can read it -- which silences the
        // prefix warning the build asked for. Each one is recorded here, with the
        // identifier it is about, and the preprocessor layer issues it once the
        // controlling expression has been evaluated.
        std::vector<std::pair<clang::SourceLocation, const clang::IdentifierInfo*>>
            undef_prefix_owed;

        // Every error of the parse that may have cost the tree something, in the order
        // reported: an error of the language and every fatal error, never a warning the
        // build made an error, after which the compiler built what it always builds. A
        // fatal error with no place of its own -- "too many errors" -- takes the place
        // of the error before it.
        std::vector<ParseError> errors;

        // The lifetime warnings of a C++ unit, in the order issued, wherever the build
        // shows them and, where it silenced the whole family, as remarks this surface
        // consumes (install_diagnostic_rules). Nothing is reported from them here.
        std::vector<LifetimeDiagnostic> lifetime;

        // The build silenced some of those warnings and not the whole family, so none
        // is turned on and the shapes of Rule 6.8.1 that read the silenced ones are not
        // asked in this unit -- which the evidence states of the run. A '#pragma clang
        // diagnostic' in the source is not seen.
        bool lifetime_partly_silenced = false;
    };

    /**
     * @brief Whether the compiler may have dropped part of a declaration's tree.
     * @param diagnostics What the diagnostic surface recorded for the unit.
     * @param sources     The unit's source manager.
     * @param scope       The declaration asked about -- a function definition, for the
     *                    rules that ask this; null answers no.
     * @return True when an error was reported inside the declaration, or a fatal one
     *         before its end, or one with no place at all.
     *
     * Clang recovers from an error by dropping what it could not build -- a statement,
     * a declaration, and every reference written in it -- and goes on. Three guidelines
     * answer from the ABSENCE of something in a function, and on such a function the
     * absence may be the compiler's: Rules 17.4, 2.7 and 2.8's block-scope half, and
     * their MISRA C++ twins 9.6.5, 0.2.2 and 0.2.1. They stand down where this says
     * yes. The unit is a parse failure all the same.
     */
    bool built_with_errors(const DirectiveDiagnostics& diagnostics,
                           const clang::SourceManager& sources, const clang::Decl* scope);

    /**
     * @brief Whether an error of the unit's parse may come after a place in it.
     * @param diagnostics What the diagnostic surface recorded for the unit.
     * @param sources     The unit's source manager.
     * @param where       The place asked about, a declaration's location.
     * @return True when an error, fatal or not, was reported at or after it, a fatal
     *         one before it -- after which the compiler diagnoses nothing more, so an
     *         error there is not seen -- or one with no place at all.
     *
     * A statement the compiler dropped anywhere after an object's definition may have
     * held its only use: one an error that is not fatal costs a function, and all that
     * follows a fatal one. Rules 2.8 and 0.2.1 stand down for an object of internal or
     * no linkage defined where this says yes -- the user's decision of 2026-10-18,
     * stated for both kinds alike -- and for a local, as before, where its own function
     * holds an error (built_with_errors).
     */
    bool error_may_follow(const DirectiveDiagnostics& diagnostics,
                          const clang::SourceManager& sources, clang::SourceLocation where);

    /*
     *   One macro a project HEADER defines, where it defines it -- a candidate for Rule
     *   2.5 asked over the whole program (--unused-header-macros).
     *
     *   The place is the one a finding would carry, worked out by the reporter that
     *   would report it: the file spelled as the build spelled it (made absolute where
     *   the build spelled it relatively), its canonical path, the line and the column.
     */
    struct HeaderMacroFact
    {
        std::string name;
        std::string file;
        std::string file_key;
        uint32_t    line   = 0U;
        uint32_t    column = 0U;
    };

    /*
     *   What one translation unit tells the whole program about Rule 2.5's header half.
     *
     *   Filled only on a run asked for --unused-header-macros: the definitions are the
     *   macros a project header defined in this unit -- never one the main file defined,
     *   which is answered per unit as it always was, and never one a system header
     *   defined -- and the uses are every macro name the unit used, in the one sense the
     *   rule counts a use (an expansion, a test by #ifdef, #ifndef, #elifdef, #elifndef
     *   or defined, and an #undef that removes a definition in force). A use is matched
     *   by NAME across the program, so an include guard tested before it is defined is
     *   used, and a macro another unit tests is used whichever unit defines it.
     *
     *   A definition this unit itself uses is not recorded: its name is a use, so the
     *   program cannot find it unused. Cached with the unit's other facts.
     */
    struct HeaderMacroFacts
    {
        std::vector<HeaderMacroFact> definitions;
        std::vector<std::string>     uses; // sorted, without repeats
    };

    /*
     *   Rule 2.5 for the main file of a source the compilation database compiles more
     *   than once -- a file shared by a library and its test, two configurations of one
     *   target. Every command is a unit of the one program, and the file is one place:
     *   a macro of it that one command uses is used, whatever the others do.
     *
     *   Each command hands over the findings it would have reported for its main file's
     *   macros, each with the macro's name, and every name it used, in the one sense the
     *   rule counts a use. A file compiled once is not given one, and answers for its
     *   own macros as it always has.
     */
    struct MainMacroCandidates
    {
        std::vector<std::pair<std::string, Violation>> unused; // name, finding as reported
        std::unordered_set<std::string>                uses;
    };

    /**
     * @brief Evaluate every single-translation-unit rule over one parsed unit.
     * @param context The AST context for the translation unit.
     * @param out     Violations found are appended here.
     * @param catalog The rule catalog, used to fill each violation's metadata.
     * @param macros  What the preprocessor layer recorded for this same unit.
     * @param preprocessor The unit's preprocessor, still alive at this point. Clang's
     *                     reachability analysis needs it to tell code made unreachable
     *                     by a configuration macro from code that is simply dead.
     * @param diagnostics  What the diagnostic surface recorded for this same unit --
     *                     where the parse failed, which the rules that answer from an
     *                     absence read (built_with_errors).
     */
    void run_rules(clang::ASTContext& context, Violations& out, const Catalog& catalog,
                   const MacroFacts& macros, clang::Preprocessor& preprocessor,
                   const DirectiveDiagnostics& diagnostics);

    /**
     * @brief Name the typedef this project uses as its Boolean type.
     * @param name A typedef name (e.g. "bool_t"), or empty for none.
     *
     * C90 has no Boolean type and C99's `bool` is a <stdbool.h> macro, so a bare-metal
     * project defines its own and nothing in the source marks it as meaning truth
     * rather than a small number. Told which typedef it is, the essential type model
     * treats it as essentially Boolean and chapter 10's Boolean clauses come alive on
     * such a codebase; left unset, only `_Bool` counts, as before.
     *
     * Must be called before analysis begins: it is configuration fixed for a whole run
     * and the per-unit worker threads only read it.
     */
    void set_boolean_type(const std::string& name);

    /**
     * @brief Install the detectors that work at the preprocessor level.
     *
     * Some guidelines constrain the source before it becomes an AST — which headers
     * are included, which macros are defined, undefined or expanded — and none of
     * that survives into a syntax tree. This attaches Clang's preprocessor callbacks
     * to one translation unit; findings are appended to @p out as directives are
     * seen, i.e. before run_rules is called for the same unit.
     *
     * Must be called before preprocessing begins (the frontend action does so when
     * it creates its AST consumer). Each translation unit gets its own callbacks and
     * its own violation list, so this is safe under the analyzer's worker threads.
     *
     * @param preprocessor The translation unit's preprocessor.
     * @param out          Violations found are appended here.
     * @param catalog      The rule catalog, used to fill each violation's metadata.
     * @param macros       Filled as directives are seen, for the AST layer to read.
     * @param directives   Filled by the diagnostic surface; read at the end of the unit,
     *                     and the warnings owed to the build drained as they fall due.
     * @param header_macros Filled with Rule 2.5's header half for the whole program, or
     *                     null on a run that does not ask it (--unused-header-macros
     *                     absent), which then records nothing at all. Added to, so that
     *                     every command of one file can share it.
     * @param main_macros  Null for a file the database compiles once, which reports its
     *                     main file's unused macros itself; set for one it compiles more
     *                     than once, which hands them over to be answered for the file
     *                     (report_unused_main_macros).
     */
    void install_preprocessor_rules(clang::Preprocessor& preprocessor, Violations& out,
                                    const Catalog& catalog, MacroFacts& macros,
                                    DirectiveDiagnostics& directives,
                                    HeaderMacroFacts*     header_macros = nullptr,
                                    MainMacroCandidates*  main_macros   = nullptr);

    /**
     * @brief Report the main-file macros of a file compiled several times that no
     *        command of it used, and empty the candidates.
     * @param candidates What every command of the file handed over.
     * @param out        Rule 2.5 findings are appended here, as each command's reporter
     *                   formed them; two commands leaving one macro unused give two
     *                   exact copies, which the caller drops as it drops any.
     */
    void report_unused_main_macros(MainMacroCandidates& candidates, Violations& out);

    /**
     * @brief Report every macro a project header defines that no unit of the program uses.
     * @param definitions Every unit's header definitions, in any order.
     * @param uses        Every macro name any unit of the program used.
     * @param catalog     The rule catalog, used to fill each violation's metadata.
     * @param out         Rule 2.5 findings are appended here, one per definition; a
     *                    place two units spelled alike yields copies, which the caller's
     *                    collapse by location removes as for any finding.
     *
     * The whole-program half of Rule 2.5, asked only under --unused-header-macros. The
     * main file's macros are not here: each unit answers for its own, as it always has.
     */
    void report_unused_header_macros(const std::vector<HeaderMacroFact>&    definitions,
                                     const std::unordered_set<std::string>& uses,
                                     const Catalog& catalog, Violations& out);

    /**
     * @brief  Install the diagnostic-backed rules on a compiler instance.
     * @param  compiler   The instance about to parse the unit.
     * @param  out        Where findings go, the same list every other layer fills.
     * @param  catalog    Rule catalog, for the violation metadata.
     * @param  directives What the preprocessor layer decides from, filled here.
     *
     * The sixth detection surface, for the guidelines whose construct the *language*
     * also rejects, so that nothing of it survives into a syntax tree -- Rule 20.14 (a
     * conditional inclusion left open across a file boundary), Rule 11.10 (_Atomic
     * applied to void), Rule 20.3's bare-token include and Rule 20.15's 'defined' --
     * and for two the compiler answers exactly where the token layer could only
     * approximate: Rule 20.9 (an identifier the controlling expression EVALUATES
     * while it is undefined) and Rule 20.3's tokens after a header name.
     *
     * **It is not "report what the compiler reported"** — that is Dir 2.1, which
     * was declined outright. Specific diagnostics are mapped to specific
     * guidelines, one at a time; see the note at the top of rules_diagnostics.cpp
     * for why that distinction is the whole justification for the surface.
     */
    /**
     * @brief  Record which phase of the analysis is running, for fault reporting.
     * @param  name A literal naming the phase; must outlive the call.
     *
     * Thread-local, because units are analysed in parallel. Costs a pointer store
     * per phase — three per translation unit — and turns "this file could not be
     * analysed" into "it faulted while collecting whole-program facts", which is
     * the difference between a bug report someone can act on and one they cannot.
     */
    void set_analysis_phase(const char* name);

    /**
     * @brief  The phase last entered on this thread, or nullptr.
     */
    const char* current_analysis_phase();

    void install_diagnostic_rules(clang::CompilerInstance& compiler, Violations& out,
                                  const Catalog& catalog, DirectiveDiagnostics& directives);

    /*
     *   Which name space a recorded declaration belongs to. C keeps tags in a name
     *   space of their own and typedefs among the ordinary identifiers, and chapter 5's
     *   uniqueness rules compare names *across* name spaces — so the kind has to travel
     *   with the name.
     */
    enum class SymbolKind : uint8_t
    {
        Object,
        Function,
        Typedef,
        Tag
    };

    /*
     *   One recorded declaration, gathered per translation unit so that whole-program
     *   ("System") rules can compare declarations across files — all declarations of the
     *   same entity (Rule 8.15, consistent alignment), or every declaration of a name
     *   against every other (Rules 5.6 and 5.7, uniqueness). Unlike the single-TU rules,
     *   collection is NOT confined to the main file: a project header's declaration is
     *   relevant. System-header declarations are excluded.
     */
    struct SymbolFact
    {
        std::string name;                      // identifier (external symbols share a name)
        SymbolKind  kind = SymbolKind::Object; // which name space this declaration is in
        bool        self_associated   = false; // a typedef naming a tag of the same name
        bool        external          = false; // external linkage (else internal)
        bool        is_function       = false; // a function (else an object)
        uint32_t    tu_id             = 0U;    // keys internal-linkage symbols per unit
        bool        has_alignment     = false; // an explicit _Alignas is present (objects)
        bool        alignment_is_type = false;
        int64_t     alignment_value   = 0; // expr-form value (when !alignment_is_type)
        std::string alignment_type;        // type-form spelling (when alignment_is_type)
        bool        is_definition = false; // an external definition (8.6 sense)
        bool        is_tentative  = false; // a file-scope object with no initializer (8.18)

        // This declaration has no linkage at all — a block-scope object, or (C++ only)
        // a block-scope class or enumeration.
        //
        // The two engines read it for opposite purposes, and both readings are needed.
        //
        // In C, Rules 5.8 and 5.9 are the only rules that want these: both ask whether
        // a name that *defines* something with linkage is reused anywhere else in the
        // program, and both say "even if it denotes an object with no linkage". Every
        // other C System rule is about entities that link, so run_system_rules filters
        // these out once and hands the smaller list to all of them.
        //
        // In C++ nothing is filtered — Rules 0.2.1 and 0.2.3 are about entities nothing
        // outside the unit can name — and this instead tells entity_key that the
        // declaration is an entity of its own, which stops the one-implementation-site
        // and one-type rules reading two unrelated locals as one entity declared twice.
        // Set for a C++ TAG in VisitTagDecl and for any block-scope OBJECT in
        // VisitVarDecl; a C++ block-scope TYPEDEF is a known gap.
        bool no_linkage = false;

        // A parameter -- of a function definition, a prototype or a function type -- a
        // structure or union member, an enumeration constant or a label: an identifier
        // that is not an object and has no linkage. Recorded for a C unit since
        // 2026-10-17, for Rules 5.8 and 5.9 alone -- both forbid giving a name that
        // defines something with linkage to anything else, whatever its name space, and
        // until then only objects, typedefs and tags were in the fact set to compare
        // against. The parameters of prototypes and function types were added on
        // 2026-10-18, the user's decision. Always no_linkage as well, so no other C rule
        // ever sees one. Kept apart in the location-keyed collapse (run_system_rules),
        // because a macro that writes a declaration and its members expands them all at
        // one place, and one of these must not push the declaration it sits beside out
        // of the fact set.
        bool reuse_only = false;

        // Something outside the C program addresses this — __attribute__((used)),
        // ((retain)), ((section(...))) or ((weak)). The usage rules must not speak about these:
        // 'used' exists precisely to say "keep this although nothing references it",
        // and an object pinned to a named section is reached by a linker script, a boot
        // ROM or the hardware, and a *weak* definition exists so another unit may
        // override it — telling the programmer to make an STM32 HAL callback static
        // would break the very mechanism it is written for. A firmware build-info
        // block, an interrupt vector table and every __weak HAL callback are of this
        // kind, and all were reported before this existed.
        bool externally_anchored = false;

        // Rule 8.3 — how this declaration *spells* the interface, which is a different
        // question from whether the types are compatible. Sugar is deliberately kept:
        // 'width_t' and 'height_t' can be the same basic type and still break the rule,
        // and the standard's own example says so. Empty parameter names are the unnamed
        // ones, which Exception 2 hands to Rule 8.2 instead.
        //
        // For a C++ unit the parameter spellings drop their *top-level* qualifiers, and
        // for a reason the C rule never meets: 'void h(Index)' and 'void h(Index const)'
        // declare one function, because a top-level qualifier is not part of a function
        // type, and MISRA C++ Rule 6.9.1's own example calls the pair compliant. Keeping
        // the qualifier would make the two spellings differ and report it.
        std::vector<std::string> parameter_names;
        std::vector<std::string> parameter_types;
        std::string              type_spelling;        // return type, or an object's own type
        bool                     is_prototype = false; // a function declared with (), no list
        bool                     in_header = false; // declared outside the unit's own main file
        std::string              file;              // as the source spelled it — for reporting
        uint32_t                 line   = 0U;
        uint32_t                 column = 0U;

        // The same physical file, canonically. A header reached through two include
        // roots is spelled two ways -- <gpio.h> via -Iinc/GPIO and <GPIO/gpio.h> via
        // -Iinc name one file -- and 'file' records the spelling, so it cannot answer
        // "is this the same file?". Rule 8.5 asks exactly that, and answering it with
        // the spelling reported one header as two and produced a finding on correct
        // code. Anything comparing *identity* uses this; anything shown to a user uses
        // 'file'.
        std::string file_key;

        // The language of the unit this declaration came from.
        //
        // The whole-program phase now sees C and C++ alike, and that makes this the
        // System engine's language gate — the equivalent of the one RuleReporter
        // applies on the AST layer, and needed for the same reason. A C guideline and
        // a C++ guideline may not be answered from one pool of facts: MISRA C Rule 8.6
        // asks whether an identifier has exactly one external definition, which of a
        // C++ overload set is not even a well-formed question. So the facts are
        // partitioned before any rule sees them, and emit() checks the partition again
        // on the way out.
        bool is_cpp = false;

        // Whether this declaration has what MISRA C++:2023 calls *limited visibility*.
        //
        // Both halves of Rule 0.2 turn on it, and the standard defines it once per kind:
        // a **variable** has limited visibility when it is not a function parameter and
        // has internal or no linkage; a **type** has it when declared in block scope or
        // in an unnamed namespace. In each case nothing outside this translation unit
        // can possibly name the entity, which is what makes "nobody uses it" answerable
        // from one unit — and why those rules are classed Single Translation Unit even
        // though they ride the whole-program fact set.
        bool limited_visibility = false;

        // ---- C++ entity identity -------------------------------------------------
        //
        // A C entity is identified by its name and, for an internal one, its unit.
        // A C++ entity is not, and each field below exists because one of the ways it
        // differs breaks a rule that groups declarations by name. No MISRA C rule reads
        // any of them, and they are filled only for a C++ unit, so the C fact set and
        // every count taken from it are unchanged.

        // The name with its enclosing namespaces and classes, as Clang spells it.
        // 'namespace A { void f(); }' and 'namespace B { void f(); }' are two entities;
        // grouped by 'name' alone they merge, and a rule then reports one entity
        // "declared in two files" that is really two entities declared in one each.
        std::string qualified_name;

        // The parameter list, joined, plus the cv- and ref-qualifiers a member function
        // may carry. Overloading means the name is not the key: 'f(int)' and 'f(double)'
        // are different entities, and 'f() const' is a third. parameter_types has always
        // been collected for Rule 8.3; what was missing is that the *grouping* ignored
        // it, so an overload set read as one entity declared several times.
        std::string signature;

        // Whether the language treats this definition as inline — the explicit keyword,
        // a member function defined in its class body, or constexpr, all of which permit
        // a definition in every translation unit that includes the header. Without this
        // the one-definition rules report the commonest shape in C++ as a defect.
        bool is_inline = false;

        // A template, or something generated from one. A template's definition belongs
        // in a header and is expected to be seen by every unit that instantiates it, so
        // the definition-site rules exempt it for the same reason they exempt inline.
        bool is_template = false;

        // What tells one template, or one specialization of it, from another that
        // shares its qualified name and its parameter list.
        //
        // Two things go in. A **specialization's arguments**: 'Trait<double>' and
        // 'Trait<T*>' are different entities from the primary template and from each
        // other, and the guideline says so in as many words — "different specializations
        // of one template ... are different entities". And a **template's own parameter
        // list**, together with its return type, because the language counts both in a
        // template's signature where it counts neither in a function's: the enable_if
        // idiom writes two overloads that agree in every other respect, and grouping
        // them together made one entity that is "declared with two different types".
        // Empty for anything that is neither a template nor a specialization, so a C
        // entity's key is unchanged.
        std::string template_key;

        // The entity key of the function this one overrides, empty when it overrides
        // nothing. Rule 13.3.3 reaches overrides as well as redeclarations, and an
        // override lives in a different class, so it cannot be found by grouping on the
        // qualified name — the link has to be recorded where the class hierarchy is
        // still in front of us, which is the collector.
        std::string overridden_key;

        // The return type (or an object's type) canonically, with an array bound
        // dropped exactly as the written spelling drops it. Rule 6.2.2 asks whether two
        // declarations give an entity the same *type*, which is a different question
        // from Rule 6.9.1's "do they spell it through the same alias" — so the two
        // spellings are kept side by side rather than one being derived from the other
        // at the point of use.
        std::string canonical_type;

        // Attributes and specifiers that are not part of the type but that every
        // declaration must nonetheless agree on. Rule 6.2.2 names [[noreturn]] outright;
        // the exception specification is part of the type since C++17, yet two
        // translation units can still disagree, which is the undefined behaviour the
        // rule exists to stop.
        bool is_noreturn = false;
        bool is_noexcept = false;

        // What a type definition consists of, flattened to a string: the tag's own
        // kind, its bases, and each member's name and canonical type — or, for an
        // enumeration, each enumerator and its value.
        //
        // Rule 6.2.1's headline example is one struct defined in two files with its
        // members in a different order, which no linker is required to diagnose and
        // which silently makes one function read another's field. Nothing else in the
        // fact set can see that; the names and the locations of the two definitions are
        // identical, and only their contents differ. Empty for anything that is not a
        // type definition.
        std::string definition_fingerprint;

        // R330 (MISRA C++ Rule 6.2.1), the units' half: which unit compiled this copy of
        // a definition written in a header, to which language standard and for which
        // target.
        //
        // A header's facts are kept once per place (run_system_rules), so two units that
        // compile one definition differently -- a macro defined before the include in one
        // of them, another overload declared before it -- were read as one definition,
        // and the copy the second unit compiled was never compared with the first. Every
        // fact carrying these is compared with the other copies at its place instead
        // (report_units_disagree, rules_cpp_system.cpp), and no other rule reads them.
        //
        // Filled for a C++ definition in a header that carries a definition_fingerprint
        // and has external linkage -- one entity in every unit; a function taking a type
        // of an unnamed namespace is another function in each -- in a unit whose parse
        // reported no error -- a tree the compiler recovered may differ from another
        // unit's for the error alone -- and empty on every other fact. unit_file is the unit's
        // main file, canonically; unit_dialect its language standard and target triple, and
        // only copies of one dialect are compared: two standards represent one body differently
        // where it means the same, and two targets are two programs -- a host tool and the
        // firmware it serves, sharing a header whose size_t member is another type in each.
        std::string unit_file;
        std::string unit_dialect;

        // The same copy of an inline function's definition with every name resolved to
        // the entity it denotes and every type canonical, hashed: the half that tells two
        // units' copies alike where Clang's hash, the definition_fingerprint, says they
        // differ for HOW a name was found. That hash records a using-declaration as a
        // type of its own, so a header's 'size_t' reached through 'using std::size_t;' in
        // one unit and through the typedef in another hashes differently while it names
        // one type. Two copies are compared as different only where both differ. Filled
        // only on a copy of a function, beside unit_file; a type's fingerprint is
        // canonical already.
        std::string resolved_fingerprint;

        // For a class with no linkage that is local to an inline function of external
        // linkage -- part of that function's one definition, and so one entity in every
        // unit -- the enclosing function's entity key, which stands in for the class's
        // own: that key carries the unit, a class with no linkage being a different
        // entity from every other. Empty on every other fact, whose copies are grouped
        // by entity_key.
        std::string unit_scope;

        // Whether this declaration carries an implementation, asked without the C
        // qualification 'is_definition' applies. That field answers Rule 8.6's question
        // — is this an *external* definition — and so calls an inline function's body no
        // definition at all. Rules 6.2.1, 6.2.3 and 6.2.4 need the plain fact instead:
        // an inline function defined in a header is definitely implemented there, and
        // whether that is permitted is the very thing they decide.
        bool has_implementation = false;

        // Declared directly in a namespace (or the global scope) rather than in a class.
        // Rule 6.5.1 is about namespace-scope entities only, while Rule 6.2.4 reaches
        // member functions and static data members as well, so the two need telling
        // apart.
        bool at_namespace_scope = false;

        // A function declared or defined with 'static' at namespace scope, a private
        // non-virtual member, or a member of an unnamed-namespace class -- the function
        // half of what Rule 0.2.4 calls unreachable from the rest of the program. It is
        // separate from limited_visibility, which the standard defines for variables and
        // types in terms the function case does not share.
        bool unreachable_function = false;

        // Rule 0.2.4 puts these outside itself: a special member (Clang may also have
        // generated it, in which case there is no source to remove), an explicitly
        // deleted function, and anything the author marked [[maybe_unused]].
        bool exempt_from_unused = false;

        // The same question for a *variable*, which Rule 0.2.1 answers differently.
        // A variable of class type with a user-provided constructor or destructor
        // counts as used however little the rest of the function says about it: that is
        // what makes a scoped lock, or any other RAII guard, a legitimate thing to
        // declare and never name again. [[maybe_unused]] is outside the rule too.
        bool retained_object = false;

        // An object a statement the compiler dropped may have used: one that an error of
        // its unit may follow (error_may_follow) -- in a C++ unit, one of a unit holding
        // any error -- and a block-scope variable of a function holding an error of the
        // parse, or ending after a fatal one (built_with_errors). A reference written in
        // a statement the compiler dropped is gone with it, so Rules 2.8 and 0.2.1 cannot
        // tell such an object unused, and stand down. Set by the fact collector for
        // objects only, and cached with the unit. The whole program sets it as well,
        // never in the cache (mark_lost_uses): on every object of external linkage of a
        // run one of whose units recovered, on every copy of an object a header defines
        // where one copy has it, and on every declaration of an object of internal
        // linkage where one declaration has it.
        bool in_recovered_tree = false;

        // A unit the run did not analyse may refer to it: refused for the directory its
        // command names, its source missing, faulted, or refused for its command line --
        // a unit whose tree the rules never read, so none of its references is in the
        // fact set. Set on the merged facts only, never by the collector and never in
        // the cache (mark_lost_uses): on everything a header declares and on every C
        // object and function of external linkage where a unit of that language was not
        // analysed, and on the second alone where a C++ one was not, a C++ unit naming
        // those through C language linkage. Rules 2.3, 2.4, 2.8, 8.7 and 8.9, and MISRA
        // C++ Rules 0.2.1, 0.2.3 and 0.2.4, conclude from a reference nowhere to be
        // seen, and stand down for it.
        bool use_unseen = false;

        // A complete tag that is a union. Rule 19.2 reports the union keyword where it
        // is written only for a union the program's own code does not define -- one that
        // it does define is reported once, at its definition -- and which unions the
        // program defines is a question about every unit at once: a header may declare a
        // union that one source file defines and others only use. Read by both languages.
        bool is_union = false;

        // ---- The call graph: Rule 17.2 and MISRA C++ Rule 8.2.10 -----------------
        //
        // A function that calls itself through other functions is recursive as surely
        // as one that calls itself directly, and when the functions are in different
        // units no one unit can see it. So a definition records what its body calls,
        // and the whole-program phase looks for a cycle.
        //
        // 'callees' holds the entity keys of the functions the body calls by name, as
        // direct_calls.hpp counts a call -- evaluated code, outside a nested lambda,
        // block or local class -- sorted and without repeats. A callee with no linkage,
        // with a name that is not an identifier, or generated from a template is left
        // out, because no fact exists for it to be matched against: a missing edge can
        // only lose a cycle, never invent one. Set, with has_body, on a definition
        // whose body this unit parsed.
        bool                     has_body = false;
        std::vector<std::string> callees;

        // The body calls its own function -- the direct half, which the AST layer has
        // already reported at this same place, so the indirect half does not report it
        // again.
        bool calls_itself = false;

        // A C++ constexpr function, which both halves exempt (rules_functions.cpp).
        bool is_constexpr = false;
    };

    using SymbolFacts = std::vector<SymbolFact>;

    /*
     *   What one translation unit *referenced*, as against what it declared.
     *
     *   The System engine has always recorded declarations; several guidelines ask the
     *   opposite question — is this thing used, and from where. 8.7 wants the set of
     *   units that reference a symbol, 8.9 wants to know whether every reference sits in
     *   one function, and 2.8 wants to know whether there are any at all.
     *
     *   Aggregated per unit and per name while collecting, not one record per reference:
     *   a unit naming `count` two hundred times yields one of these. That is what keeps
     *   the fact set the same order of magnitude as the declarations it accompanies.
     */
    struct UsageFact
    {
        std::string name;
        SymbolKind  kind  = SymbolKind::Object;
        uint32_t    tu_id = 0U;

        // The single function every reference in this unit appeared in. Empty when a
        // reference sat outside any function — a file-scope initializer, say — which is
        // also a reason 8.9 cannot suggest moving the object into one.
        std::string sole_function;
        bool        many_functions = false;

        // This record comes from a name written in a macro replacement list rather than
        // from a reference the syntax tree carries. It answers "is this used at all" and
        // nothing more: Rules 8.7 and 8.9 ask *where* a name is used, and a mention
        // inside a macro that may never be expanded does not answer that.
        bool from_macro = false;

        // The language of the unit this reference came from; see SymbolFact::is_cpp.
        bool is_cpp = false;

        // A C++ unit's reference to an object or function of C language linkage the
        // project declares, recorded beside the ordinary one for the C engine alone:
        // it names the entity a C unit defines, one symbol to the linker, and MISRA
        // C's usage rules ask about the whole program. The whole-program phase hands
        // it to the C rules and keeps it from the C++ ones, which read the ordinary
        // record of the same reference.
        bool c_linkage = false;
    };

    using UsageFacts = std::vector<UsageFact>;

    /**
     * @brief Gather symbol facts for whole-program rules from one translation unit.
     * @param context The AST context for the translation unit.
     * @param out     Declaration facts are appended here.
     * @param usage   Reference facts are appended here, aggregated per name.
     * @param macros  What the preprocessor layer recorded for this same unit.
     * @param tu_id   Index of this translation unit (distinguishes internal symbols).
     * @param diagnostics What the diagnostic surface recorded for it -- where the parse
     *                failed, which an object's fact records
     *                (SymbolFact::in_recovered_tree).
     */
    void collect_symbol_facts(clang::ASTContext& context, SymbolFacts& out, UsageFacts& usage,
                              const MacroFacts& macros, uint32_t tu_id,
                              const DirectiveDiagnostics& diagnostics);

    /**
     * @brief Mark the objects a unit the compiler recovered may have taken a use of, and
     *        everything a unit the run did not analyse may refer to.
     * @param facts            Every unit's facts, merged, before the whole-program phase.
     * @param c_recovered      Whether a C unit of the run recorded an error of its parse.
     * @param cpp_recovered    The same for a C++ unit.
     * @param c_not_analysed   Whether a C unit of the run was not analysed -- no tree of
     *                         it read, so none of its facts is here.
     * @param cpp_not_analysed The same for a C++ unit.
     *
     * The fact collector reads one declaration at a time and marks what its unit's own
     * errors may have cost it (SymbolFact::in_recovered_tree). Three things only the
     * merged facts can see: an object of external linkage may be named in any unit of
     * the run -- a C++ unit names a C object through C language linkage -- so where one
     * of them recovered, its only use may have gone with a statement that unit's
     * compiler dropped; an object a header defines is one place however many units read
     * it, kept once by the whole-program phase, so a use one unit lost is lost to every
     * copy; and an object of internal linkage declared twice -- a tentative definition
     * before the error, the definition after it -- is one object. All three are marked
     * here, for Rules 2.8 and 0.2.1 to stand down.
     *
     * A unit not analysed loses more than a recovered one: every reference it holds,
     * not only those after an error. What it may refer to is what another unit can name
     * -- anything a header declares, and an object or function of external linkage --
     * and that is marked SymbolFact::use_unseen, for every rule that concludes from a
     * reference nowhere to be seen to stand down. A run every unit of which was
     * analysed, and parsed, is left untouched, which is what keeps its output byte for
     * byte what it was.
     */
    void mark_lost_uses(SymbolFacts& facts, bool c_recovered, bool cpp_recovered,
                        bool c_not_analysed, bool cpp_not_analysed);

    /**
     * @brief Withdraw the units' union-keyword findings for a union the program defines.
     * @param facts Every unit's facts, merged.
     * @param out   The findings the units reported; an R133 or R407 finding on a keyword
     *              written for a union some unit's own code defines is removed.
     *
     * run_system_rules makes the same withdrawal from the findings it is handed, which on
     * a run over a compilation database are its own and never the units' -- so until
     * 2026-10-22 every keyword a unit wrote for a union another unit defines was
     * reported, saying the program defines no such union, while the corpus, whose runner
     * hands run_system_rules the units' findings, passed. The analyser asks this over the
     * units' findings as well.
     */
    void withdraw_defined_union_keywords(const SymbolFacts& facts, Violations& out);

    /**
     * @brief Evaluate the whole-program ("System") rules over merged symbol facts.
     * @param facts   Facts collected from every translation unit.
     * @param catalog The rule catalog, used to fill each violation's metadata.
     * @param out     Violations found are appended here.
     */
    void run_system_rules(const SymbolFacts& facts, const UsageFacts& usage,
                          const Catalog& catalog, Violations& out);
} // namespace envy_ast
