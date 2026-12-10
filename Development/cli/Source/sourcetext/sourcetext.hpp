/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: sourcetext.hpp
* Description: The text of a source line, as a record about it compares it, and
*              whether a run of bytes is well-formed UTF-8.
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

#include <cstddef>
#include <cstdint>

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace envy_ast
{
    /*
     *   The lines of the source files a run's records point at, trimmed, read once.
     *
     *   A plan anchors a handful of lines, but they cluster in the same few files,
     *   and re-reading one per record would be the only file I/O on that path done
     *   badly. Trimming is of leading and trailing whitespace only: re-indenting a
     *   line should not invalidate a deviation, and changing what it does should.
     */
    class SourceLines
    {
    public:
        /**
         * @brief  One line of a file, trimmed.
         * @param  path   The file, as the finding names it.
         * @param  number The 1-based line.
         * @return The line, or an empty string when the file cannot be read or has
         *         no such line.
         */
        const std::string& line(const std::string& path, uint32_t number);

        /**
         * @brief  Whether a line belongs to a macro definition.
         * @param  path   The file, as the finding names it.
         * @param  number The 1-based line.
         * @return true when the logical line holding @p number -- the physical lines
         *         joined by a trailing backslash -- is a `#define` directive.
         *
         * A finding located in a definition is about every expansion of it rather
         * than one line of running code, and the evidence says so beside the
         * location (Schedule C).
         */
        bool in_macro_definition(const std::string& path, uint32_t number);

    private:
        const std::vector<std::string>& load(const std::string& path);

        static std::string trim(const std::string& text);

    private:
        std::map<std::string, std::vector<std::string>> files;
    };

    /**
     * @brief  Whether a run of bytes is well-formed UTF-8.
     * @param  text The bytes.
     * @return true when every sequence is a shortest-form encoding of a scalar
     *         value: no overlong form, no surrogate, nothing past U+10FFFF, and no
     *         sequence cut short.
     *
     * The strict reading, because the answer decides whether a byte is drawn as
     * the character it encodes or as the escape that says it could not be read.
     */
    bool is_valid_utf8(std::string_view text);

    /**
     * @brief  Where a run of bytes stops being well-formed UTF-8.
     * @param  text The bytes.
     * @return The offset of the first byte of the first sequence is_valid_utf8
     *         would refuse, or std::string_view::npos when there is none.
     */
    std::size_t first_invalid_utf8(std::string_view text);

    /**
     * @brief  Why a file envy-ast reads as UTF-8 cannot be, in a sentence.
     * @param  text The whole file.
     * @return An empty string when the text is UTF-8; otherwise the reason,
     *         naming the line of the first byte that is not, for the caller to
     *         put after the file's name.
     *
     * The boundary check for every file a path is read out of -- a compilation
     * database, a plan or record file, config.json, an MSBuild project. The
     * process code page is UTF-8 (platform_win32.manifest), so a path built from
     * bytes that are not throws out of MSVC's std::filesystem::path rather than
     * meaning a different file; refusing the file names the cause where a throw
     * would name nothing.
     */
    std::string utf8_problem(std::string_view text);
} // namespace envy_ast
