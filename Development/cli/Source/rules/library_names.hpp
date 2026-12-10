/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: library_names.hpp
* Description: The Standard Library identifiers and headers that MISRA C:2025
*              chapter 21 forbids, with the rule that forbids each — and, where
*              MISRA C++:2023 forbids the same names, the rule that does so
*              there.
*
* Comment: Facts extracted from the standard — names and rule numbers only.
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

#include <string_view>

#include <clang/Basic/FileEntry.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Path.h>

namespace envy_ast
{
    namespace detail
    {
        /**
         * @brief  Whether a declaration or a macro definition belongs to the standard
         *         <fenv.h>: written in a system header of that name, or in a header such a
         *         header includes from a 'bits' directory, which is how glibc and musl
         *         split it. Rule 21.12 forbids the header's types and macros as well as
         *         its functions.
         * @param  sources  The unit's source manager.
         * @param  location Where the declaration or the definition is written.
         * @return True when the header is the standard one.
         *
         * The file is asked, never the name: a project is free to declare its own
         * 'fenv_t', and the rule says nothing about that. Two layers ask it -- the AST one
         * for a type, the preprocessor one for a macro -- so it is written here once.
         */
        inline bool in_standard_fenv_header(const clang::SourceManager& sources,
                                            clang::SourceLocation       location)
        {
            const clang::SourceLocation written = sources.getSpellingLoc(location);
            if (written.isInvalid() || !sources.isInSystemHeader(written))
            {
                return false;
            }

            const clang::FileID               file  = sources.getFileID(written);
            const clang::OptionalFileEntryRef entry = sources.getFileEntryRefForID(file);
            if (!entry.has_value())
            {
                return false;
            }

            const llvm::StringRef name = entry->getName();
            if (llvm::sys::path::filename(name) == "fenv.h")
            {
                return true;
            }

            if (llvm::sys::path::filename(llvm::sys::path::parent_path(name)) != "bits")
            {
                return false;
            }

            const clang::SourceLocation included = sources.getIncludeLoc(file);
            if (included.isInvalid())
            {
                return false;
            }

            const clang::OptionalFileEntryRef includer =
                sources.getFileEntryRefForID(sources.getFileID(included));

            return includer.has_value() &&
                   (llvm::sys::path::filename(includer->getName()) == "fenv.h");
        }

        /*
         *   One Standard Library identifier a chapter-21 rule forbids: the rule that
         *   forbids it, and what envy-ast suggests in its place.
         */
        struct BannedLibraryFunction
        {
            std::string_view name;
            const char*      rule_id; // MISRA C, or nullptr where only C++ forbids it
            const char*      advice;
            const char*      cpp_rule_id = nullptr; // set only where the rule map cannot
                                                    // answer: a name C does not forbid
        };

        /*
         *   One standard header a chapter-21 rule forbids including.
         */
        struct BannedLibraryHeader
        {
            std::string_view name;
            const char*      rule_id; // MISRA C, or nullptr where only C++ forbids it
            const char*      advice;
            const char*      cpp_rule_id = nullptr; // MISRA C++, where it forbids it too
        };

        /**
         * @brief  The MISRA C++ rule that forbids the same names as a chapter-21 C rule.
         * @param  c_rule_id The envy-ast ID of the MISRA C rule.
         * @return The MISRA C++ ID, or nullptr if C++ does not state the same thing.
         *
         * Only where the requirement is genuinely the same over the same names. Two
         * that are deliberately absent: C Rule 21.13 (R160) constrains the *value*
         * passed to a character-handling function while C++ 24.5.1 bans those
         * functions outright, and C Rule 22.8 (R181) is about clearing errno before a
         * call while C++ 22.4.1 restricts what may be assigned to it. Both need
         * detectors of their own rather than a row here.
         */
        inline const char* cpp_twin_of_library_rule(std::string_view c_rule_id)
        {
            if (c_rule_id == "R150") // 21.3  -> 21.6.2, the C allocation functions
            {
                return "R456";
            }
            if (c_rule_id == "R151") // 21.4  -> 21.10.2, the non-local jump facility
            {
                return "R461";
            }
            if (c_rule_id == "R152") // 21.5  -> 21.10.3, the signal handling facility
            {
                return "R462";
            }
            if (c_rule_id == "R153") // 21.6  -> 30.0.1, the C input/output functions
            {
                return "R477";
            }
            if (c_rule_id == "R154") // 21.7  -> 21.2.1, the atof family
            {
                return "R451";
            }
            if (c_rule_id == "R155") // 21.8  -> 18.5.2, the terminating functions
            {
                return "R434";
            }
            if (c_rule_id == "R168") // 21.21 -> 21.2.3, system
            {
                return "R453";
            }

            return nullptr;
        }

        /**
         * @brief  Which rule forbids a name, for the language of the unit in hand.
         * @return The envy-ast rule ID, or nullptr if that language does not forbid it.
         */
        template <typename Entry>
        inline const char* library_rule_for(const Entry& entry, bool cpp)
        {
            if (!cpp)
            {
                return entry.rule_id;
            }

            // An explicit C++ ID wins: it is there for the names only C++ forbids,
            // where there is no C rule for the map to translate.
            if (entry.cpp_rule_id != nullptr)
            {
                return entry.cpp_rule_id;
            }

            return (entry.rule_id == nullptr) ? nullptr
                                              : cpp_twin_of_library_rule(entry.rule_id);
        }

        inline constexpr const char* ALLOCATION_ADVICE =
            "allocate from storage whose size is fixed before the program runs, so the "
            "memory it needs can be bounded";
        inline constexpr const char* CONVERSION_ADVICE =
            "use a conversion function that reports failure through an end pointer and an "
            "error indication";
        inline constexpr const char* TERMINATION_ADVICE =
            "report the failure to the caller instead of ending the program from an "
            "arbitrary point";
        inline constexpr const char* SEARCH_ADVICE =
            "write the search or sort out in the project, so the comparison it depends on "
            "can be reviewed";
        inline constexpr const char* SYSTEM_ADVICE =
            "do not hand a command to the execution environment; its behaviour is largely "
            "implementation-defined";
        inline constexpr const char* RANDOM_ADVICE =
            "use a generator whose sequence and period are specified, if random numbers are "
            "genuinely required";
        inline constexpr const char* JUMP_ADVICE =
            "a non-local jump leaves scopes without the control flow showing it; structure "
            "the error path with ordinary returns";
        inline constexpr const char* STDARG_ADVICE =
            "its arguments are read with nothing to check that their number and types are "
            "the ones the function expects, and a mismatch is undefined behaviour no "
            "compiler is required to diagnose";
        inline constexpr const char* SIGNAL_ADVICE =
            "a handler runs asynchronously and what it may safely do is largely "
            "implementation-defined";
        inline constexpr const char* TIME_ADVICE =
            "the time facilities carry unspecified and implementation-defined behaviour, and "
            "several return a pointer into storage the next call overwrites";
        inline constexpr const char* TGMATH_ADVICE =
            "the type-generic macros hide which function is called, and so the precision "
            "used, at the point of call";
        inline constexpr const char* IO_ADVICE =
            "stream input and output carries unspecified, undefined and "
            "implementation-defined behaviour a program cannot reason about portably — "
            "buffering, mixing reads and writes on one stream, and file positioning above "
            "all";
        inline constexpr const char* FENV_ADVICE =
            "the floating-point status flags are unspecified in several situations and are "
            "only meaningful in a mode most compilers do not enable";
        inline constexpr const char* STRING_HANDLING_ADVICE =
            "these depend on a terminator being present and on the destination being large "
            "enough, and a function taking a bare pointer can check neither";
        inline constexpr const char* CTYPE_ADVICE =
            "the argument must be representable as an unsigned char or equal to EOF, which "
            "a plain char that happens to be signed is not; the classification functions of "
            "<locale> carry no such precondition";
        inline constexpr const char* MEMBLOCK_ADVICE =
            "these copy or compare object representations: overlapping or potentially "
            "overlapping regions are undefined, padding makes two equal objects compare "
            "unequal, and a non-trivially-copyable type must not be copied this way";
        inline constexpr const char* LOCALE_ADVICE =
            "changing the global locale races with every library function that reads it; "
            "pass a locale to the functions that accept one instead";
        inline constexpr const char* ADVANCED_MEMORY_ADVICE =
            "this hands the program storage that does or does not hold live objects, and "
            "keeping track of which is exactly the reasoning the object model exists to "
            "remove";
        inline constexpr const char* EMERGENT_ADVICE =
            "the bounds-checking interfaces are an optional annex, are absent from most "
            "implementations and are still changing, so a program that uses them is "
            "neither portable nor stable";

        inline constexpr BannedLibraryFunction BANNED_LIBRARY_FUNCTIONS[] = {
            // Rule 21.3 — dynamic memory allocation and deallocation.
            { "malloc", "R150", ALLOCATION_ADVICE },
            { "calloc", "R150", ALLOCATION_ADVICE },
            { "realloc", "R150", ALLOCATION_ADVICE },
            { "aligned_alloc", "R150", ALLOCATION_ADVICE },
            { "free", "R150", ALLOCATION_ADVICE },

            // Rule 21.4 — the non-local jump facility of <setjmp.h>.
            { "setjmp", "R151", JUMP_ADVICE },
            { "longjmp", "R151", JUMP_ADVICE },

            // Rule 21.5 — the signal handling facility of <signal.h>.
            { "signal", "R152", SIGNAL_ADVICE },
            { "raise", "R152", SIGNAL_ADVICE },

            // Rule 21.6 — the input/output functions of <stdio.h>, and the
            //             wide-character equivalents of <wchar.h>. The rule names the
            //             functions, not the headers, so including <stdio.h> for its
            //             types alone raises nothing.
            { "remove", "R153", IO_ADVICE },
            { "rename", "R153", IO_ADVICE },
            { "tmpfile", "R153", IO_ADVICE },
            { "tmpnam", "R153", IO_ADVICE },
            { "fclose", "R153", IO_ADVICE },
            { "fflush", "R153", IO_ADVICE },
            { "fopen", "R153", IO_ADVICE },
            { "freopen", "R153", IO_ADVICE },
            { "setbuf", "R153", IO_ADVICE },
            { "setvbuf", "R153", IO_ADVICE },
            { "fprintf", "R153", IO_ADVICE },
            { "fscanf", "R153", IO_ADVICE },
            { "printf", "R153", IO_ADVICE },
            { "scanf", "R153", IO_ADVICE },
            { "snprintf", "R153", IO_ADVICE },
            { "sprintf", "R153", IO_ADVICE },
            { "sscanf", "R153", IO_ADVICE },
            { "vfprintf", "R153", IO_ADVICE },
            { "vfscanf", "R153", IO_ADVICE },
            { "vprintf", "R153", IO_ADVICE },
            { "vscanf", "R153", IO_ADVICE },
            { "vsnprintf", "R153", IO_ADVICE },
            { "vsprintf", "R153", IO_ADVICE },
            { "vsscanf", "R153", IO_ADVICE },
            { "fgetc", "R153", IO_ADVICE },
            { "fgets", "R153", IO_ADVICE },
            { "fputc", "R153", IO_ADVICE },
            { "fputs", "R153", IO_ADVICE },
            { "getc", "R153", IO_ADVICE },
            { "getchar", "R153", IO_ADVICE },
            { "gets", "R153", IO_ADVICE }, // removed in C11, still in scope for C90/C99
            { "putc", "R153", IO_ADVICE },
            { "putchar", "R153", IO_ADVICE },
            { "puts", "R153", IO_ADVICE },
            { "ungetc", "R153", IO_ADVICE },
            { "fread", "R153", IO_ADVICE },
            { "fwrite", "R153", IO_ADVICE },
            { "fgetpos", "R153", IO_ADVICE },
            { "fseek", "R153", IO_ADVICE },
            { "fsetpos", "R153", IO_ADVICE },
            { "ftell", "R153", IO_ADVICE },
            { "rewind", "R153", IO_ADVICE },
            { "clearerr", "R153", IO_ADVICE },
            { "feof", "R153", IO_ADVICE },
            { "ferror", "R153", IO_ADVICE },
            { "perror", "R153", IO_ADVICE },
            { "fwprintf", "R153", IO_ADVICE },
            { "fwscanf", "R153", IO_ADVICE },
            { "swprintf", "R153", IO_ADVICE },
            { "swscanf", "R153", IO_ADVICE },
            { "vfwprintf", "R153", IO_ADVICE },
            { "vfwscanf", "R153", IO_ADVICE },
            { "vswprintf", "R153", IO_ADVICE },
            { "vswscanf", "R153", IO_ADVICE },
            { "vwprintf", "R153", IO_ADVICE },
            { "vwscanf", "R153", IO_ADVICE },
            { "wprintf", "R153", IO_ADVICE },
            { "wscanf", "R153", IO_ADVICE },
            { "fgetwc", "R153", IO_ADVICE },
            { "fgetws", "R153", IO_ADVICE },
            { "fputwc", "R153", IO_ADVICE },
            { "fputws", "R153", IO_ADVICE },
            { "fwide", "R153", IO_ADVICE },
            { "getwc", "R153", IO_ADVICE },
            { "getwchar", "R153", IO_ADVICE },
            { "putwc", "R153", IO_ADVICE },
            { "putwchar", "R153", IO_ADVICE },
            { "ungetwc", "R153", IO_ADVICE },

            // Rule 21.7 — string-to-number conversions that cannot report failure.
            { "atof", "R154", CONVERSION_ADVICE },
            { "atoi", "R154", CONVERSION_ADVICE },
            { "atol", "R154", CONVERSION_ADVICE },
            { "atoll", "R154", CONVERSION_ADVICE },

            // MISRA C++:2023 Rule 21.2.2 — the C string-handling functions. All of
            // them depend on a terminator being present and on the destination being
            // large enough, and neither is anything the function can check.
            //
            // fgetwc and fputwc are named by this rule too, but they are already in
            // the table under the input/output rule, which is their primary home; a
            // name maps to one rule here, so 21.2.2 does not additionally report
            // them.
            { "strcat", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strchr", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strcmp", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strcoll", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strcpy", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strcspn", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strerror", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strlen", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strncat", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strncmp", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strncpy", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strpbrk", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strrchr", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strspn", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strstr", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strtok", nullptr, STRING_HANDLING_ADVICE, "R452" },
            { "strxfrm", nullptr, STRING_HANDLING_ADVICE, "R452" },

            { "strtol", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtoll", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtoul", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtoull", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtod", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtof", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtold", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstol", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstoll", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstoul", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstoull", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstod", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstof", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstold", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtoumax", nullptr, CONVERSION_ADVICE, "R452" },
            { "strtoimax", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstoumax", nullptr, CONVERSION_ADVICE, "R452" },
            { "wcstoimax", nullptr, CONVERSION_ADVICE, "R452" },
            // MISRA C++:2023 Rule 24.5.1 — the character classification and case
            // mapping functions, in both the narrow and the wide form. MISRA C does not
            // ban these: its Rule 21.13 constrains the *value* passed to one instead,
            // which is a different requirement and a different detector (R160).
            { "isalnum", nullptr, CTYPE_ADVICE, "R466" },
            { "isalpha", nullptr, CTYPE_ADVICE, "R466" },
            { "isblank", nullptr, CTYPE_ADVICE, "R466" },
            { "iscntrl", nullptr, CTYPE_ADVICE, "R466" },
            { "isdigit", nullptr, CTYPE_ADVICE, "R466" },
            { "isgraph", nullptr, CTYPE_ADVICE, "R466" },
            { "islower", nullptr, CTYPE_ADVICE, "R466" },
            { "isprint", nullptr, CTYPE_ADVICE, "R466" },
            { "ispunct", nullptr, CTYPE_ADVICE, "R466" },
            { "isspace", nullptr, CTYPE_ADVICE, "R466" },
            { "isupper", nullptr, CTYPE_ADVICE, "R466" },
            { "isxdigit", nullptr, CTYPE_ADVICE, "R466" },
            { "tolower", nullptr, CTYPE_ADVICE, "R466" },
            { "toupper", nullptr, CTYPE_ADVICE, "R466" },
            { "iswalnum", nullptr, CTYPE_ADVICE, "R466" },
            { "iswalpha", nullptr, CTYPE_ADVICE, "R466" },
            { "iswblank", nullptr, CTYPE_ADVICE, "R466" },
            { "iswcntrl", nullptr, CTYPE_ADVICE, "R466" },
            { "iswdigit", nullptr, CTYPE_ADVICE, "R466" },
            { "iswgraph", nullptr, CTYPE_ADVICE, "R466" },
            { "iswlower", nullptr, CTYPE_ADVICE, "R466" },
            { "iswprint", nullptr, CTYPE_ADVICE, "R466" },
            { "iswpunct", nullptr, CTYPE_ADVICE, "R466" },
            { "iswspace", nullptr, CTYPE_ADVICE, "R466" },
            { "iswupper", nullptr, CTYPE_ADVICE, "R466" },
            { "iswxdigit", nullptr, CTYPE_ADVICE, "R466" },
            { "iswctype", nullptr, CTYPE_ADVICE, "R466" },
            { "wctype", nullptr, CTYPE_ADVICE, "R466" },
            { "towlower", nullptr, CTYPE_ADVICE, "R466" },
            { "towupper", nullptr, CTYPE_ADVICE, "R466" },
            { "towctrans", nullptr, CTYPE_ADVICE, "R466" },
            { "wctrans", nullptr, CTYPE_ADVICE, "R466" },

            // MISRA C++:2023 Rule 24.5.2 — the block copy, move and compare functions.
            { "memcpy", nullptr, MEMBLOCK_ADVICE, "R467" },
            { "memmove", nullptr, MEMBLOCK_ADVICE, "R467" },
            { "memcmp", nullptr, MEMBLOCK_ADVICE, "R467" },

            // MISRA C++:2023 Rule 25.5.1 — the function that sets the global locale.
            // std::locale::global is the other half of this rule and is a member
            // function, so it is not answerable from a name table.
            { "setlocale", nullptr, LOCALE_ADVICE, "R468" },

            // MISRA C++:2023 Rule 21.6.3 — the advanced memory-management facilities.
            // The new and delete overloads the rule also names are found on their own
            // expression nodes, in rules_cpp_memory.cpp.
            { "launder", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_default_construct", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_default_construct_n", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_value_construct", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_value_construct_n", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_copy", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_copy_n", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_move", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_move_n", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_fill", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "uninitialized_fill_n", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "destroy", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "destroy_at", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },
            { "destroy_n", nullptr, ADVANCED_MEMORY_ADVICE, "R457" },

            // MISRA C++:2023 Rule 18.5.2 adds std::terminate to the C list below. It
            // has no MISRA C counterpart, so the row carries the C++ ID directly and
            // the language gate keeps it off a C unit.
            { "terminate", nullptr, TERMINATION_ADVICE, "R434" },

            // Rule 21.8 — program termination.
            { "abort", "R155", TERMINATION_ADVICE },
            { "exit", "R155", TERMINATION_ADVICE },
            { "_Exit", "R155", TERMINATION_ADVICE },
            { "quick_exit", "R155", TERMINATION_ADVICE },

            // Rule 21.9 — the search and sort functions that call back into user code.
            { "bsearch", "R156", SEARCH_ADVICE },
            { "qsort", "R156", SEARCH_ADVICE },

            // Rule 21.10 — the time and date facilities of <time.h>, plus the
            //              wide-character time formatting function of <wchar.h>.
            { "clock", "R157", TIME_ADVICE },
            { "difftime", "R157", TIME_ADVICE },
            { "mktime", "R157", TIME_ADVICE },
            { "time", "R157", TIME_ADVICE },
            { "asctime", "R157", TIME_ADVICE },
            { "ctime", "R157", TIME_ADVICE },
            { "gmtime", "R157", TIME_ADVICE },
            { "localtime", "R157", TIME_ADVICE },
            { "strftime", "R157", TIME_ADVICE },
            { "timespec_get", "R157", TIME_ADVICE },
            { "wcsftime", "R157", TIME_ADVICE },

            // Rule 21.12 — the floating-point environment of <fenv.h>.
            { "feclearexcept", "R159", FENV_ADVICE },
            { "fegetexceptflag", "R159", FENV_ADVICE },
            { "feraiseexcept", "R159", FENV_ADVICE },
            { "fesetexceptflag", "R159", FENV_ADVICE },
            { "fetestexcept", "R159", FENV_ADVICE },
            { "fegetround", "R159", FENV_ADVICE },
            { "fesetround", "R159", FENV_ADVICE },
            { "fegetenv", "R159", FENV_ADVICE },
            { "feholdexcept", "R159", FENV_ADVICE },
            { "fesetenv", "R159", FENV_ADVICE },
            { "feupdateenv", "R159", FENV_ADVICE },

            // Rule 21.21 — handing a command to the execution environment.
            { "system", "R168", SYSTEM_ADVICE },

            // Rule 21.24 — the random number generator.
            { "rand", "R171", RANDOM_ADVICE },
            { "srand", "R171", RANDOM_ADVICE },

            // Rule 1.4 — the bounds-checking interfaces of the Standard's optional
            //            annex. Chapter 1 rather than chapter 21, but the mechanism is
            //            the same one: a use of the identifier is what is forbidden, and
            //            a project's own function of the same name is not that.
            { "set_constraint_handler_s", "R049", EMERGENT_ADVICE },
            { "abort_handler_s", "R049", EMERGENT_ADVICE },
            { "ignore_handler_s", "R049", EMERGENT_ADVICE },
            { "tmpfile_s", "R049", EMERGENT_ADVICE },
            { "tmpnam_s", "R049", EMERGENT_ADVICE },
            { "fopen_s", "R049", EMERGENT_ADVICE },
            { "freopen_s", "R049", EMERGENT_ADVICE },
            { "fprintf_s", "R049", EMERGENT_ADVICE },
            { "fscanf_s", "R049", EMERGENT_ADVICE },
            { "printf_s", "R049", EMERGENT_ADVICE },
            { "scanf_s", "R049", EMERGENT_ADVICE },
            { "snprintf_s", "R049", EMERGENT_ADVICE },
            { "sprintf_s", "R049", EMERGENT_ADVICE },
            { "sscanf_s", "R049", EMERGENT_ADVICE },
            { "vfprintf_s", "R049", EMERGENT_ADVICE },
            { "vfscanf_s", "R049", EMERGENT_ADVICE },
            { "vprintf_s", "R049", EMERGENT_ADVICE },
            { "vscanf_s", "R049", EMERGENT_ADVICE },
            { "vsnprintf_s", "R049", EMERGENT_ADVICE },
            { "vsprintf_s", "R049", EMERGENT_ADVICE },
            { "vsscanf_s", "R049", EMERGENT_ADVICE },
            { "gets_s", "R049", EMERGENT_ADVICE },
            { "getenv_s", "R049", EMERGENT_ADVICE },
            { "bsearch_s", "R049", EMERGENT_ADVICE },
            { "qsort_s", "R049", EMERGENT_ADVICE },
            { "wctomb_s", "R049", EMERGENT_ADVICE },
            { "mbstowcs_s", "R049", EMERGENT_ADVICE },
            { "wcstombs_s", "R049", EMERGENT_ADVICE },
            { "memcpy_s", "R049", EMERGENT_ADVICE },
            { "memmove_s", "R049", EMERGENT_ADVICE },
            { "memset_s", "R049", EMERGENT_ADVICE },
            { "strcpy_s", "R049", EMERGENT_ADVICE },
            { "strncpy_s", "R049", EMERGENT_ADVICE },
            { "strcat_s", "R049", EMERGENT_ADVICE },
            { "strncat_s", "R049", EMERGENT_ADVICE },
            { "strtok_s", "R049", EMERGENT_ADVICE },
            { "strerror_s", "R049", EMERGENT_ADVICE },
            { "strerrorlen_s", "R049", EMERGENT_ADVICE },
            { "strnlen_s", "R049", EMERGENT_ADVICE },
            { "asctime_s", "R049", EMERGENT_ADVICE },
            { "ctime_s", "R049", EMERGENT_ADVICE },
            { "gmtime_s", "R049", EMERGENT_ADVICE },
            { "localtime_s", "R049", EMERGENT_ADVICE },
            { "fwprintf_s", "R049", EMERGENT_ADVICE },
            { "fwscanf_s", "R049", EMERGENT_ADVICE },
            { "snwprintf_s", "R049", EMERGENT_ADVICE },
            { "swprintf_s", "R049", EMERGENT_ADVICE },
            { "swscanf_s", "R049", EMERGENT_ADVICE },
            { "vfwprintf_s", "R049", EMERGENT_ADVICE },
            { "vfwscanf_s", "R049", EMERGENT_ADVICE },
            { "vsnwprintf_s", "R049", EMERGENT_ADVICE },
            { "vswprintf_s", "R049", EMERGENT_ADVICE },
            { "vswscanf_s", "R049", EMERGENT_ADVICE },
            { "vwprintf_s", "R049", EMERGENT_ADVICE },
            { "vwscanf_s", "R049", EMERGENT_ADVICE },
            { "wprintf_s", "R049", EMERGENT_ADVICE },
            { "wscanf_s", "R049", EMERGENT_ADVICE },
            { "wcscpy_s", "R049", EMERGENT_ADVICE },
            { "wcsncpy_s", "R049", EMERGENT_ADVICE },
            { "wmemcpy_s", "R049", EMERGENT_ADVICE },
            { "wmemmove_s", "R049", EMERGENT_ADVICE },
            { "wcscat_s", "R049", EMERGENT_ADVICE },
            { "wcsncat_s", "R049", EMERGENT_ADVICE },
            { "wcstok_s", "R049", EMERGENT_ADVICE },
            { "wcsnlen_s", "R049", EMERGENT_ADVICE },
            { "wcrtomb_s", "R049", EMERGENT_ADVICE },
            { "mbsrtowcs_s", "R049", EMERGENT_ADVICE },
            { "wcsrtombs_s", "R049", EMERGENT_ADVICE },
        };

        inline constexpr const char* CODECVT_ADVICE =
            "this header is deprecated by the C++ Standard and offers no replacement of its "
            "own — what is deprecated in one revision is liable to be withdrawn in the "
            "next, so code using it may simply stop compiling";

        inline constexpr BannedLibraryHeader BANNED_LIBRARY_HEADERS[] = {
            // MISRA C++:2023 Rule 21.10.2 forbids the header itself, in either
            // spelling, exactly as C Rule 21.4 does.
            { "setjmp.h", "R151", JUMP_ADVICE, "R461" }, // Rule 21.4 / 21.10.2
            { "csetjmp", nullptr, JUMP_ADVICE, "R461" }, //           / 21.10.2

            // <signal.h> deliberately has no C++ counterpart here. C Rule 21.5 forbids
            // the header; C++ Rule 21.10.3 forbids the *facilities* it provides, so
            // including <csignal> and using nothing from it breaks no C++ rule and
            // reporting it would be a false positive. The names are covered instead.
            { "signal.h", "R152", SIGNAL_ADVICE }, // Rule 21.5

            // MISRA C:2025 Rule 17.1 forbids including <stdarg.h> as well as using what
            // it provides, which C:2012 did not; its example marks the directive. C++
            // Rule 21.10.1 forbids the features only, and its example leaves the
            // include of <cstdarg> unmarked -- so, like <signal.h>, this row is C's.
            { "stdarg.h", "R015", STDARG_ADVICE }, // Rule 17.1
            { "time.h", "R157", TIME_ADVICE },     // Rule 21.10
            { "tgmath.h", "R158", TGMATH_ADVICE }, // Rule 21.11
            { "fenv.h", "R159", FENV_ADVICE },     // Rule 21.12

            // MISRA C++:2023 Rule 4.1.2 — <codecvt> is deprecated by Annex D
            // [depr.locale.stdcvt] and is the standard's own example for that rule.
            // C++-only, which the null C entry says: MISRA C has no rule about it.
            { "codecvt", nullptr, CODECVT_ADVICE, "R311" },
        };

        /**
         * @brief  Find the chapter-21 rule that forbids a Standard Library identifier.
         * @param  name The identifier as written.
         * @return The table entry, or nullptr if no rule forbids the name.
         */
        inline const BannedLibraryFunction* lookup_banned_function(std::string_view name)
        {
            for (const BannedLibraryFunction& entry : BANNED_LIBRARY_FUNCTIONS)
            {
                if (name == entry.name)
                {
                    return &entry;
                }
            }

            return nullptr;
        }

        /**
         * @brief  Find the chapter-21 rule that forbids including a standard header.
         * @param  name The header name exactly as written in the directive.
         * @return The table entry, or nullptr if no rule forbids the header.
         */
        inline const BannedLibraryHeader* lookup_banned_header(std::string_view name)
        {
            for (const BannedLibraryHeader& entry : BANNED_LIBRARY_HEADERS)
            {
                if (name == entry.name)
                {
                    return &entry;
                }
            }

            return nullptr;
        }
    } // namespace detail
} // namespace envy_ast
