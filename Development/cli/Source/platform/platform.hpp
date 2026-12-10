/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: platform.hpp
* Description: The portable interface to what only the operating system can
*              answer.
*
* Comment: This header contains no conditional compilation and never will.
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

#include <filesystem>
#include <functional>

namespace envy_ast
{
    /**
     * @brief  The full path of the running executable.
     * @return The path, or an empty path if the system would not say.
     *
     * Needed because a shipped envy-ast has to find the files delivered beside it
     * — the rule catalogs, the profiles, Clang's resource headers — and the
     * working directory is the user's project, not the installation. Argv[0] is
     * not a substitute: it is whatever the caller chose to put there.
     */
    std::filesystem::path executable_path();

    /**
     * @brief  Run @p work, surviving a hardware fault inside it.
     * @param  work  What to run.
     * @param  fault Set to the platform fault code when one is caught.
     * @return True when @p work completed, false when it faulted.
     *
     * **A static analyser must never die on the customer's code.** Whatever the
     * defect, the useful behaviour is to say which translation unit could not be
     * analysed and carry on with the rest: a run that reports 44 units and names
     * the one it could not is worth having, where a process that vanishes tells
     * nobody anything and leaves the user unable to tell whether their code or
     * the tool is at fault.
     *
     * The honest caveat: after a memory fault the process state cannot be
     * *guaranteed* sound, so this is recovery on a best-effort basis. It is the
     * right trade because the alternative delivers nothing at all, and because
     * each unit is parsed into its own Clang context, so the blast radius of a
     * null dereference inside one is small in practice. It is a safety net, never
     * a licence to leave the underlying defect unfixed.
     */
    bool run_guarded(const std::function<void()>& work, uint32_t& fault);

    /**
     * @brief  Today's date on this machine's calendar, read from the clock.
     * @param  year  Receives the year, e.g. 2026.
     * @param  month Receives the month, 1..12.
     * @param  day   Receives the day of the month, 1..31.
     * @return false when the system would not say, leaving all three at zero.
     *
     * The one clock read in the evidence path, and only when the issue date was
     * not given: the caller reads it once, so a run that crosses midnight still
     * issues one date. Local rather than UTC because the date is printed beside
     * a signature, and the person signing means the date on their own calendar.
     * A platform call rather than std::chrono::current_zone, which on Windows
     * depends on the ICU time-zone database being present.
     */
    bool local_date(uint32_t& year, uint32_t& month, uint32_t& day);

    /**
     * @brief  Whether this process reads and writes its narrow strings as UTF-8.
     * @return true when the process code page is UTF-8.
     *
     * Every narrow string in envy-ast is UTF-8 — a path built from one, the
     * compilation database, a record, what Clang is given — and on Windows that
     * holds for the command line, the working directory, the installation path
     * and every std::filesystem::path only because the executable declares UTF-8
     * as its process code page (platform_win32.manifest). A Windows older than 10
     * version 1903 ignores that declaration, and then ANY name that is not ASCII
     * may be misread or stop the process — an argument, the directory the run is
     * started in, the directory envy-ast is installed in, a path inside the
     * compilation database. The command line alone cannot say which of those a
     * run will meet, so the answer is about the process and not about argv: asked
     * by the command line, which stops at once when the executable's path -- its
     * file name or a directory above it -- holds a character outside ASCII, warns
     * otherwise, and does not call a failure it did not expect a defect.
     */
    bool process_code_page_is_utf8();

    /**
     * @brief  A path spelt as this platform tells names apart, for use as a key.
     * @param  path A path, absolute and lexically normal.
     * @return Its native spelling, folded to one case where the platform folds
     *         names, and unchanged where it does not. Never throws.
     *
     * Lexical, never a question put to the filesystem. On Windows `Proj` and
     * `proj` are one directory, so a compilation database spelling the project
     * in lower case and the working directory spelt as the system gives it name
     * one path, and the path warning counts it once; on a case-sensitive system
     * they are two directories and must stay two.
     */
    std::filesystem::path::string_type name_key(const std::filesystem::path& path);

    /**
     * @brief  Put the C runtime's stdout back to writing text, line ends translated.
     *
     * Clang's driver writes what a command asks it to print -- `-print-search-dirs`,
     * `--help` -- through LLVM's own stream on stdout, and constructing that stream
     * sets the C runtime's stdout to binary on a platform that translates line ends,
     * for the rest of the process. Measured on Windows: a run one of whose commands
     * the driver answered printed every line of envy-ast's own stdout after it with a
     * bare line feed, where every other run prints CR LF. Called once the units have
     * been read, before the run prints anything of its own. Nothing is flushed, so
     * that what is still buffered is written translated; a stdout the process was
     * not given is left alone. Where line ends are not translated it does nothing.
     */
    void restore_text_stdout();
} // namespace envy_ast
