/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: rule_reporter.hpp
* Description: Internal helper that turns a detected rule breach into a stored
*              Violation, shared by the AST and preprocessor detectors.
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

#pragma once

#include <llvm/Support/Path.h>

#include <cstdint>

#include <set>
#include <string>
#include <utility>
#include <vector>

#include <clang/Basic/FileEntry.h>
#include <clang/Basic/LangOptions.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Lex/Lexer.h>

#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

namespace envy_ast
{
    namespace detail
    {
        /*
         *   Turns a (rule, location, message) into a stored Violation, filling the
         *   catalog-defined fields and dropping locations in code the project does not
         *   own.
         *
         *   **Reporting scope is every file that is not a system header.** It used to be
         *   the translation unit's own main file, and that was the single largest
         *   coverage gap in the product rather than a safety measure: a memory-mapped
         *   register is a union of bit-fields declared in a header, always, so MISRA C
         *   chapters 6 and 19 were structurally silent on the construct embedded
         *   firmware is built from — 2 178 findings on one build that the tool already
         *   computed and discarded. In C++ it was worse: a class *definition* lives in a
         *   header by construction, so Rule 15.0.1 and every other rule about a class
         *   reported nothing at all, anywhere.
         *
         *   A system header is still dropped — a library's declarations are not the
         *   project's to fix — and `--no-report <glob>` remains the lever for code the
         *   project ships but did not write.
         *
         *   It is also the **language gate**, and that is a correctness guarantee rather
         *   than a tidiness one. envy-ast now analyses C and C++ in one run, but a rule
         *   states a guideline of exactly one standard: MISRA C's Rule 8.4 says an external
         *   definition must be preceded by a declaration, which in C++ a member function
         *   satisfies merely by being in its class — measured, that one rule produced seven
         *   wrong findings on 35 lines of C++. So every finding is dropped unless the
         *   rule's standard matches the language of the unit it was found in, and detectors
         *   need not each remember to ask.
         *
         *   Where the two standards state the same requirement, one detector serves both
         *   and picks the ID with RuleVisitor::twin — this gate then keeps whichever
         *   belongs to the unit in hand.
         *
         *   And it is the **disapplied gate**. A guideline the standard itself ships as
         *   Disapplied is one MISRA has withdrawn: Compliance 2020 §5.1 says violations
         *   of a disapplied guideline "are disregarded altogether", so reporting one is
         *   not a strict reading of the standard but a departure from it. MISRA C:2025
         *   disapplies Rule 15.5 (a single point of exit), which was 1 591 of 68 747
         *   findings on the reference set — 2.3 % of everything the tool said, about a
         *   rule the standard had already withdrawn.
         *
         *   The detector stays: a project is free to re-apply a disapplied guideline in
         *   its re-categorization plan, and when that plan exists this gate is where it
         *   will read from.
         *
         *   **Only the standard's withdrawal is dropped here**. A guideline the PLAN
         *   disapplies is still reported through this class, with the category
         *   "Disapplied": the evidence report's first line is what was found under
         *   the categories the standard publishes, so those findings have to be
         *   counted in the same run. analyzer.cpp counts them per guideline and
         *   removes them before anything reports or judges the run, which is why no
         *   reader downstream of the analyser ever sees one.
         *
         *   It is also where a finding is **deduplicated by physical location**, which
         *   C++ made necessary: template instantiations are traversed (see
         *   RuleVisitor::shouldVisitTemplateInstantiations), so one written line is
         *   reached once for the pattern and once more for every instantiation. A
         *   template used with four types would otherwise report its defect five
         *   times at the same line.
         *
         *   The key is the rule, the physical location and the message. Location
         *   alone is too coarse: one rule can legitimately report twice at one place
         *   for different reasons — Rule 6.4.2 reports at a derived member once per
         *   base function it conceals — and those messages differ, so they survive.
         *   Two findings identical in all three are indistinguishable to a reader,
         *   and collapsing them is what a reader would want.
         *
         *   This is per translation unit. The other half — one finding for a header
         *   included by thirteen units rather than thirteen — is done once over the
         *   merged set in analyzer.cpp, on the same key plus Violation::file_key, which
         *   is the canonical path this class fills in.
         *
         *   **Where a finding that came out of a macro is reported** is the caller's
         *   choice between two places, and the choice follows what the guideline is
         *   about, not which layer detected it:
         *
         *   - Placement::Use (Placement::Expansion for a detector reporting directly):
         *     where the code IS -- the outermost expansion of the macro, on the line
         *     that uses it. For every guideline whose violation is formed by the code at
         *     the use site: a conversion (chapter 11), an essential type (chapter 10), a
         *     side effect, a value an operation wraps or an index leaves its array with,
         *     a dead operation. FreeRTOS's
         *     `pxTCB = listGET_OWNER_OF_HEAD_ENTRY( &xPendingReadyList );` converts a
         *     void * into a TCB_t * in tasks.c, seven times in seven statements, and
         *     those are seven violations -- seven places a deviation is argued for, one
         *     at a time -- however few lines of list.h the macros are written on.
         *
         *     Unless the construct is the macro's own: a cast or an operator whose every
         *     token a macro definition wrote, nothing of it typed or passed in at the use
         *     (RuleVisitor::report_at_use, formed_in_macro). That is the same construct
         *     at every use, and is reported Written, once. An implicit conversion never
         *     is, its target being the context.
         *
         *   - Placement::Written: where the offending TOKENS were written -- the macro's
         *     definition when its body wrote them, the call when an argument did. For
         *     the guidelines about how something is spelled: a literal's suffix or base,
         *     an escape sequence, a type name, an extension, an operator that is not to
         *     be written at all. FreeRTOS's portNVIC_INT_CTRL_REG writes 0xe000ed04
         *     without its U once, in portmacro.h, and that is one violation however many
         *     times the register is touched: the fix is one edit, at the definition.
         *     RuleVisitor::report_once reports this way, once per written place.
         *
         *   Either way the finding carries the macro chain (Violation::related): each
         *   macro it came through, at the place in that macro's definition, and, for a
         *   finding reported where it was written, the expansion that reached it first.
         *   So nothing is lost by the choice: a SARIF reader sees the use and the
         *   definition both, as Clang's own "expanded from macro" notes show them.
         *
         *   A deviation anchors to the finding's own place. A record anchored at a
         *   macro's definition line therefore covers a Placement::Written finding there,
         *   and no longer covers the Placement::Use findings the macro's uses now
         *   carry -- each of those is anchored where it is, as each is argued.
         */
        class RuleReporter
        {
        public:
            // Which of a macro's two places a finding is reported at; see the class.
            //
            // Expansion and Use are the same place, and differ in what counts as one
            // finding there. Expansion, what every detector reporting directly gets, is
            // one finding per place, as it always was. Use, what report_at_use asks for,
            // is one per construct the macro wrote (Violation::written_at): a guideline
            // whose instances are counted at the use must not lose two of them to one.
            enum class Placement
            {
                Expansion,
                Use,
                Written
            };

            // A place to name beside the finding's own, given by a detector that knows
            // one the macro chain cannot show -- the definition of the macro whose
            // expansion it judged, say.
            struct Also
            {
                clang::SourceLocation location;
                std::string           message;
            };

        public:
            RuleReporter(clang::SourceManager& source_manager, Violations& out,
                         const Catalog& catalog, RuleLanguage language,
                         const clang::LangOptions& lang_options)
                : source_manager(source_manager), out(out), catalog(catalog),
                  language(language), lang_options(lang_options)
            {
            }

        public:
            void report(const std::string& rule_id, clang::SourceLocation location,
                        std::string message, Placement placement = Placement::Expansion,
                        const std::vector<Also>& also = std::vector<Also>())
            {
                // The finding's own place. Written means the token's spelling, unless
                // the token was PASTED by '##', whose spelling is Clang's scratch buffer
                // -- no line anybody can open -- and then the expansion stands in.
                clang::SourceLocation primary = source_manager.getExpansionLoc(location);

                if ((placement == Placement::Written) && location.isMacroID())
                {
                    const clang::SourceLocation spelling =
                        source_manager.getSpellingLoc(location);

                    if (!source_manager.isWrittenInScratchSpace(spelling))
                    {
                        primary = spelling;
                    }
                    else if (source_manager.isInSystemMacro(location))
                    {
                        // Pasted by a standard header's own macro: the library's doing,
                        // as literal_written_at has long said of a pasted literal.
                        return;
                    }
                }

                // The finding must be in code the project owns: anywhere at all except
                // a system header, whose declarations belong to whoever wrote the
                // library.
                //
                // Clang's synthesised buffers — the predefined macros and the
                // command-line definitions the preprocessor layer does see directives
                // in — are not system headers and are not real files either, so they
                // are turned away by the file-entry test below rather than by this one.
                const clang::SourceLocation expansion = primary;
                if (expansion.isInvalid() || source_manager.isInSystemHeader(expansion))
                {
                    return;
                }

                const clang::OptionalFileEntryRef entry =
                    source_manager.getFileEntryRefForID(source_manager.getFileID(expansion));
                if (!entry.has_value())
                {
                    return; // a virtual buffer, not a file anyone can edit
                }
                const clang::PresumedLoc presumed = source_manager.getPresumedLoc(expansion);
                if (presumed.isInvalid())
                {
                    return;
                }

                const RuleInfo* rule = catalog.find(rule_id);

                // The language gate. An uncatalogued ID cannot be placed in a standard,
                // so it is let through and the test runner's metadata check catches it:
                // silently dropping it would turn a missing catalog entry into a missing
                // detector, which is much harder to see.
                if ((rule != nullptr) && (language_of(*rule) != language))
                {
                    return;
                }

                // The disapplied gate — see the note on the class. A guideline the
                // standard has withdrawn, and the plan has not re-applied, is
                // disregarded altogether. One the plan disapplies passes, carrying
                // the category "Disapplied", to be counted and withheld later.
                if ((rule != nullptr) && withdrawn_by_standard(*rule))
                {
                    return;
                }

                // Where in a macro a finding reported at its use was written, so that two
                // violations one expansion forms stay two (Violation::written_at).
                const std::string written_at = (placement == Placement::Use)
                                                   ? canonical_spelling(location)
                                                   : std::string();

                // Deduplicate by rule, physical location and message — see the note
                // on the class. Composed into one key rather than a tuple so the set
                // holds one allocation per finding.
                std::string key = rule_id;
                key += '\0';
                key += presumed.getFilename();
                key += '\0';
                key += std::to_string(presumed.getLine());
                key += '\0';
                key += std::to_string(presumed.getColumn());
                key += '\0';
                key += message;
                key += '\0';
                key += written_at;

                if (!seen.insert(std::move(key)).second)
                {
                    return;
                }

                Violation violation;
                violation.rule_id      = rule_id;
                violation.standard_ref = (rule != nullptr) ? rule->standard_ref : std::string();
                violation.category     = (rule != nullptr) ? rule->category : std::string();
                violation.severity     = Catalog::severity_for(violation.category);
                // The identity behind the spelling, for the cross-unit deduplication
                // that reporting from headers makes necessary -- and, since 2026-09-16,
                // the answer to a path the build spelled relatively.
                const llvm::StringRef real    = entry->getFileEntry().tryGetRealPathName();
                const llvm::StringRef spelled = presumed.getFilename();

                // A compilation database may say 'clang -c sensor.c', and then this is
                // what every consumer of the report is given: a path relative to a
                // directory the report does not name. The damage is not only that a
                // viewer cannot open it. apply_deviations makes a record's anchor
                // ABSOLUTE and then compares it against this, so on such a project an
                // anchored deviation could never match -- it was accepted, validated,
                // and reported as covering nothing, whatever the viewer wrote into it.
                // Resolved once, here, where the violation is recorded, rather than
                // guessed at by each reader.
                //
                // Only a RELATIVE spelling is replaced, so a path the build already
                // stated absolutely is passed through untouched and no existing report
                // moves. And only when the two name the same file: a #line directive can
                // make the presumed name something other than the file on disk, and the
                // report must then say what the directive says.
                const bool same_file =
                    llvm::sys::path::filename(real) == llvm::sys::path::filename(spelled);

                violation.file =
                    (!real.empty() && same_file && llvm::sys::path::is_relative(spelled))
                        ? real.str()
                        : spelled.str();

                violation.line    = static_cast<uint32_t>(presumed.getLine());
                violation.column  = static_cast<uint32_t>(presumed.getColumn());
                violation.message = std::move(message);

                violation.file_key   = real.empty() ? entry->getName().str() : real.str();
                violation.written_at = written_at;

                if (location.isMacroID())
                {
                    relate_macro_chain(location, primary, placement, violation.related);
                }

                for (const Also& place : also)
                {
                    relate(source_manager.getExpansionLoc(place.location), place.message,
                           primary, violation.related);
                }

                out.push_back(std::move(violation));
            }

            /*
             *   Whether a construct reached through a macro was WRITTEN by the
             *   implementation rather than the project: spelled in a system header, or
             *   in a buffer no file holds -- a built-in macro, a command-line definition.
             *   A token '##' pasted is spelled in the scratch buffer, and the macro that
             *   pasted it is asked instead, as SourceManager::isInSystemMacro asks.
             *
             *   Such a construct is the library's, whichever line uses it: an essential
             *   type mixed inside UINT_MAX, a conversion inside assert. It was never
             *   reported while every Placement::Use guideline reported where it was
             *   written, and moving those findings to the use must not start reporting
             *   it. What the project passes INTO such a macro is still its own -- an
             *   argument is spelled where the call wrote it -- so `assert( p = q )` is
             *   asked as before.
             */
            bool written_by_implementation(clang::SourceLocation location) const
            {
                if (!location.isMacroID())
                {
                    return false;
                }

                clang::SourceLocation written = location;

                while (written.isMacroID() && source_manager.isWrittenInScratchSpace(
                                                  source_manager.getSpellingLoc(written)))
                {
                    written = source_manager.getImmediateMacroCallerLoc(written);
                }

                const clang::SourceLocation spelling = source_manager.getSpellingLoc(written);

                return source_manager.isInSystemHeader(spelling) ||
                       !source_manager.getFileEntryRefForID(source_manager.getFileID(spelling))
                            .has_value();
            }

        private:
            // Where a macro location's token was written, canonically -- the real path,
            // line and column -- or empty for a location no macro is behind, or whose
            // token no file holds.
            std::string canonical_spelling(clang::SourceLocation location) const
            {
                if (!location.isMacroID())
                {
                    return std::string();
                }

                const clang::SourceLocation spelling = source_manager.getSpellingLoc(location);
                const clang::OptionalFileEntryRef entry =
                    source_manager.getFileEntryRefForID(source_manager.getFileID(spelling));
                const clang::PresumedLoc presumed = source_manager.getPresumedLoc(spelling);

                if (!entry.has_value() || presumed.isInvalid())
                {
                    return std::string();
                }

                const llvm::StringRef real = entry->getFileEntry().tryGetRealPathName();

                return (real.empty() ? entry->getName().str() : real.str()) + ":" +
                       std::to_string(presumed.getLine()) + ":" +
                       std::to_string(presumed.getColumn());
            }

            /*
             *   The macros a location came through, each at the place in its definition
             *   the construct was written, outermost first -- the walk Clang's own
             *   "expanded from macro" notes make (DiagnosticRenderer::emitMacroExpansions),
             *   so a SARIF reader is shown what a compiler user already knows. An argument
             *   is followed to where the macro uses its parameter, not to the call, which
             *   the finding's own place or the expansion already names.
             *
             *   For a finding reported where it was written, the expansion that reached
             *   it comes first, so that the definition's reader can find a use.
             *
             *   Sixteen macros deep at most: a chain longer than that says nothing a
             *   reader can follow, and SQLite expands far deeper than anyone reads.
             */
            void relate_macro_chain(clang::SourceLocation location,
                                    clang::SourceLocation primary, Placement placement,
                                    std::vector<RelatedLocation>& related)
            {
                constexpr std::size_t deepest = 16U;

                std::vector<std::pair<clang::SourceLocation, std::string>> stack;
                clang::SourceLocation                                      at = location;

                while (at.isMacroID() && (stack.size() < deepest))
                {
                    const clang::SourceLocation in_definition =
                        source_manager.isMacroArgExpansion(at)
                            ? source_manager.getImmediateExpansionRange(at).getBegin()
                            : at;

                    if (!in_definition.isMacroID())
                    {
                        break;
                    }

                    stack.emplace_back(in_definition,
                                       clang::Lexer::getImmediateMacroNameForDiagnostics(
                                           in_definition, source_manager, lang_options)
                                           .str());

                    at = source_manager.getImmediateMacroCallerLoc(at);

                    // Once out of the macros, step through the last one found: an
                    // argument's own macro is reached that way, as Clang reaches it.
                    if (at.isFileID())
                    {
                        at = source_manager.getImmediateMacroCallerLoc(stack.back().first);
                    }
                }

                if (stack.empty())
                {
                    return;
                }

                if (placement == Placement::Written)
                {
                    const std::string& outermost = stack.back().second;

                    relate(source_manager.getExpansionLoc(location),
                           outermost.empty() ? std::string("The macro is expanded here.")
                                             : "Macro '" + outermost + "' is expanded here.",
                           primary, related);
                }

                for (auto frame = stack.rbegin(); frame != stack.rend(); ++frame)
                {
                    relate(source_manager.getSpellingLoc(frame->first),
                           frame->second.empty()
                               ? std::string("Written in a macro definition here.")
                               : "Written in the definition of macro '" + frame->second + "'.",
                           primary, related);
                }
            }

            // One related place, spelled as a finding's own is, unless it is the finding's
            // own place, a place already named, or no file anyone can open.
            void relate(clang::SourceLocation place, std::string message,
                        clang::SourceLocation primary, std::vector<RelatedLocation>& related)
            {
                if (place.isInvalid() || (place == primary))
                {
                    return;
                }

                const clang::OptionalFileEntryRef entry =
                    source_manager.getFileEntryRefForID(source_manager.getFileID(place));
                const clang::PresumedLoc presumed = source_manager.getPresumedLoc(place);

                if (!entry.has_value() || presumed.isInvalid())
                {
                    return;
                }

                const llvm::StringRef real    = entry->getFileEntry().tryGetRealPathName();
                const llvm::StringRef spelled = presumed.getFilename();
                const bool            same_file =
                    llvm::sys::path::filename(real) == llvm::sys::path::filename(spelled);

                RelatedLocation where;
                where.file =
                    (!real.empty() && same_file && llvm::sys::path::is_relative(spelled))
                        ? real.str()
                        : spelled.str();
                where.line    = static_cast<uint32_t>(presumed.getLine());
                where.column  = static_cast<uint32_t>(presumed.getColumn());
                where.message = std::move(message);

                for (const RelatedLocation& named : related)
                {
                    if ((named.file == where.file) && (named.line == where.line) &&
                        (named.column == where.column))
                    {
                        return;
                    }
                }

                related.push_back(std::move(where));
            }

        private:
            clang::SourceManager&     source_manager;
            Violations&               out;
            const Catalog&            catalog;
            RuleLanguage              language;
            const clang::LangOptions& lang_options;

            // Every finding already reported by this unit, as the key described on the
            // class. One reporter serves one translation unit, which is the scope the
            // instantiation duplicates arise in.
            std::set<std::string> seen;
        };
    } // namespace detail
} // namespace envy_ast
