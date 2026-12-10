/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: pathcheck.cpp
* Description: Telling which paths hold a space or a character outside ASCII,
*              and the one warning that says so.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "pathcheck.hpp"

#include <cstdint>

#include <fstream>
#include <iterator>
#include <system_error>
#include <type_traits>

#include <glaze/glaze.hpp>

#include <config/config.hpp>
#include <platform/platform.hpp>
#include <sourcetext/sourcetext.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    // Named rather than anonymous: glaze reflects only a type with linkage.
    namespace pathcheck_in
    {
        // One entry of a compilation database, as far as this check reads it: the
        // keys it names paths by. Every other key is skipped by the reader.
        struct DatabaseEntry
        {
            std::string directory;
            std::string file;
        };
    } // namespace pathcheck_in

    namespace
    {
        // The width the warning's prose is set to, as the CLI's other warnings are.
        constexpr std::size_t wrap_width = 92U;

        // How each message's lines open: its first line, and every line after it, set
        // to sit under the text after the label.
        constexpr const char* warning_opening = "warning: ";
        constexpr const char* warning_indent  = "         ";
        constexpr const char* error_opening   = "error: ";
        constexpr const char* error_indent    = "       ";
        constexpr const char* note_opening    = "note: ";
        constexpr const char* note_indent     = "      ";

        // Where a path a message names is set: under its text, two spaces in.
        constexpr const char* path_indent = "           ";

        // The hexadecimal digits a code point is written in.
        constexpr const char* hex_digits = "0123456789ABCDEF";

        // The legacy code page's warning as it stood before this check, for a run
        // whose paths are all plain -- but for the installation, which it no longer
        // names: a name outside ASCII anywhere in the executable's path, its own file
        // name included, now stops the run before this is printed
        // (refuse_unreadable_installation), so the path it is printed from is plain.
        constexpr const char* legacy_only =
            "warning: this Windows does not run envy-ast in UTF-8, which it does from Windows "
            "10\n"
            "         version 1903; a path or a value that is not ASCII -- an argument, the\n"
            "         working directory or a path in the compilation database -- may be read\n"
            "         wrongly or stop the run.\n";

        /*
         *   Absolute, lexically normal, with no trailing separator but a root's, and
         *   folded as the platform folds names: `my file.c` on the command line and
         *   the walk's absolute spelling of it are one path, and so, on Windows, are
         *   a database's `c:/proj dir` and the working directory `C:\Proj Dir` -- two
         *   spellings of one path count once. Empty when it cannot be made. Never
         *   throws.
         */
        fs::path::string_type key_of(const fs::path& path)
        {
            std::error_code ec;
            fs::path        normal;

            try
            {
                normal = fs::absolute(path, ec);

                if (ec)
                {
                    normal = path;
                }

                normal = normal.lexically_normal();

                if (!normal.has_filename() && normal.has_relative_path())
                {
                    normal = normal.parent_path();
                }

                return name_key(normal);
            }
            catch (const std::exception&)
            {
                return fs::path::string_type();
            }
        }

        // A source as the analysis matches it against an exclusion: lexically
        // normal. Its spelling where it cannot be made one. Never throws.
        std::string normal_text(const std::string& spelled)
        {
            try
            {
                return fs::path(spelled).lexically_normal().string();
            }
            catch (const std::exception&)
            {
                return spelled;
            }
        }

        // Whether a database's `file` is already absolute, read off its spelling.
        bool spelled_absolute(const std::string& file)
        {
            if (!file.empty() && ((file.front() == '/') || (file.front() == '\\')))
            {
                return true;
            }

            return (file.size() > 2U) && (file[1] == ':') &&
                   ((file[2] == '/') || (file[2] == '\\'));
        }

        // What a path holds, as the warning words it.
        std::string traits_phrase(PathTraits traits)
        {
            if (traits.space && traits.non_ascii)
            {
                return "a space and a character outside ASCII";
            }

            return traits.space ? "a space" : "a character outside ASCII";
        }

        // Prose set at the warning's width, the first line opened with `opening` --
        // "warning: ", or the indent itself to carry on a paragraph -- and every line
        // after it with `indent`, to sit under the text after "warning: " or "error: ".
        void append_wrapped(std::string& out, const std::string& prose,
                            const std::string& opening, const std::string& indent)
        {
            std::string line = opening;
            std::string word;
            std::size_t at     = 0U;
            std::size_t next   = 0U;
            bool        opened = false;

            while (at < prose.size())
            {
                next = prose.find(' ', at);

                if (next == std::string::npos)
                {
                    next = prose.size();
                }

                word = prose.substr(at, next - at);
                at   = next + 1U;

                if (opened && ((line.size() + 1U + word.size()) > wrap_width))
                {
                    out += line + "\n";
                    line   = indent;
                    opened = false;
                }

                line += (opened ? " " : "") + word;
                opened = true;
            }

            out += line + "\n";
        }
    } // namespace

    PathTraits spelling_traits(std::string_view spelled)
    {
        PathTraits traits;

        for (const char c : spelled)
        {
            if (c == ' ')
            {
                traits.space = true;
            }
            else if (static_cast<uint8_t>(c) > 0x7FU)
            {
                traits.non_ascii = true;
            }
        }

        return traits;
    }

    PathTraits path_traits(const fs::path& path)
    {
        using Unit = std::make_unsigned_t<fs::path::value_type>;

        PathTraits traits;

        for (const fs::path::value_type c : path.native())
        {
            if (c == static_cast<fs::path::value_type>(' '))
            {
                traits.space = true;
            }
            else if (static_cast<uint32_t>(static_cast<Unit>(c)) > 0x7FU)
            {
                traits.non_ascii = true;
            }
        }

        return traits;
    }

    std::string ascii_spelling(const fs::path& path)
    {
        using Unit = std::make_unsigned_t<fs::path::value_type>;

        const fs::path::string_type& native = path.native();
        std::string                  spelled;
        std::string                  digits;
        std::size_t                  at   = 0U;
        uint32_t                     unit = 0U;
        uint32_t                     next = 0U;

        try
        {
            for (at = 0U; at < native.size(); ++at)
            {
                unit = static_cast<uint32_t>(static_cast<Unit>(native[at]));

                if (unit <= 0x7FU)
                {
                    spelled += static_cast<char>(unit);
                    continue;
                }

                // A name spelt in UTF-16, as Windows spells one: a high surrogate
                // followed by a low one is one character beyond the first 65 536.
                if ((unit >= 0xD800U) && (unit <= 0xDBFFU) && ((at + 1U) < native.size()))
                {
                    next = static_cast<uint32_t>(static_cast<Unit>(native[at + 1U]));

                    if ((next >= 0xDC00U) && (next <= 0xDFFFU))
                    {
                        unit = 0x10000U + ((unit - 0xD800U) << 10U) + (next - 0xDC00U);
                        ++at;
                    }
                }

                digits.clear();

                while ((unit != 0U) || (digits.size() < 4U))
                {
                    digits.insert(digits.begin(), hex_digits[unit & 0xFU]);
                    unit >>= 4U;
                }

                spelled += "<U+" + digits + ">";
            }
        }
        catch (const std::exception&)
        {
            // Out of memory: what was spelt so far is all there is.
        }

        return spelled;
    }

    bool refuse_unreadable_installation(std::ostream& out, const fs::path& executable,
                                        bool utf8_process)
    {
        std::string text;

        /*
         *   Asked of the path as the system spells it, so that the question has one
         *   answer whatever the code page, and asking it cannot throw where the code
         *   page cannot spell the name. Whether this code page could spell it does
         *   not matter: on code page 1251 a Cyrillic directory converts, and the
         *   bytes it converts to are still not UTF-8, which every narrow string in
         *   envy-ast is read as -- measured, Clang handed the resource directory in
         *   those bytes could not open it and parsed against the host's headers, a
         *   run that ends with findings and no error. A space alone is ASCII, and is
         *   read on every code page.
         *
         *   **The executable's whole path, its own file name included** -- the user's
         *   answer of 2026-10-22. Asked of the directory alone, a copy renamed in
         *   Cyrillic in a plain directory ran, and an incremental run stopped at the
         *   backstop when the cache converted the executable's path to identify the
         *   binary.
         */
        if (utf8_process || !path_traits(executable).non_ascii)
        {
            return false;
        }

        try
        {
            // The path is what is asked and what is named: the commonest trigger is a
            // directory above the installation -- a user's own, named in Cyrillic --
            // and not the installation directory's or the executable's own name.
            append_wrapped(text,
                           "envy-ast cannot run from where it is installed: the path of its "
                           "executable holds a character outside ASCII:",
                           error_opening, error_indent);

            text += path_indent + ascii_spelling(executable) + "\n";

            append_wrapped(text,
                           "This Windows does not run envy-ast in UTF-8, which it does from "
                           "Windows 10 version 1903, so a character outside ASCII in that path "
                           "-- the executable's file name or a directory above it -- cannot be "
                           "read, and no command can run.",
                           error_indent, error_indent);

            append_wrapped(text,
                           "install envy-ast under a path of ASCII characters, its file name "
                           "included, or run it on Windows 10 version 1903 or later. Each "
                           "character outside ASCII is written above as its code point, "
                           "<U+XXXX>.",
                           note_opening, note_indent);

            out << text;
        }
        catch (const std::exception&)
        {
            // The run is stopped all the same: it could not have worked.
        }

        return true;
    }

    void PathCheck::keep(const std::string& role, const fs::path::string_type& key,
                         const std::string& shown, PathTraits traits)
    {
        // A path no key could be made for is still counted, once for each time it is
        // named: it cannot be told apart from the others.
        if (!key.empty() && !seen.insert(key).second)
        {
            return;
        }

        flagged.push_back(Entry{ role, shown, traits });
    }

    bool PathCheck::excluded(const std::string& file) const
    {
        for (const std::string& glob : excludes)
        {
            if (glob_match(glob, file))
            {
                return true;
            }
        }

        return false;
    }

    void PathCheck::exclude(const std::vector<std::string>& globs)
    {
        excludes = globs;
    }

    void PathCheck::add(const std::string& role, const std::string& spelled)
    {
        const PathTraits      traits = spelling_traits(spelled);
        fs::path::string_type key;

        // Most paths hold neither, and they cost the two loops above and nothing more.
        if (!traits.space && !traits.non_ascii)
        {
            return;
        }

        // A path built from bytes this code page cannot read throws; it is then
        // kept with no key.
        try
        {
            key = key_of(fs::path(spelled));
        }
        catch (const std::exception&)
        {
            key.clear();
        }

        keep(role, key, spelled, traits);
    }

    void PathCheck::add_source(const std::string& role, const std::string& spelled)
    {
        const PathTraits traits = spelling_traits(spelled);

        if ((!traits.space && !traits.non_ascii) || excluded(spelled))
        {
            return;
        }

        add(role, spelled);
    }

    void PathCheck::add(const std::string& role, const fs::path& path)
    {
        const PathTraits traits = path_traits(path);
        std::string      shown;

        if (!traits.space && !traits.non_ascii)
        {
            return;
        }

        try
        {
            shown = path.string();
        }
        catch (const std::exception&)
        {
            shown.clear();
        }

        keep(role, key_of(path), shown, traits);
    }

    void PathCheck::add_database(const std::string& compile_commands_path)
    {
        std::ifstream stream(compile_commands_path, std::ios::binary);
        std::vector<pathcheck_in::DatabaseEntry> entries;
        std::string                              file;
        PathTraits                               directory_traits;
        PathTraits                               file_traits;

        if (!stream)
        {
            return;
        }

        const std::string text((std::istreambuf_iterator<char>(stream)),
                               std::istreambuf_iterator<char>());

        // Refused where the analysis reads it; here it is simply not looked into.
        if (!utf8_problem(text).empty())
        {
            return;
        }

        constexpr glz::opts tolerant{ .error_on_unknown_keys = false };

        if (glz::read<tolerant>(entries, text))
        {
            return;
        }

        for (const pathcheck_in::DatabaseEntry& entry : entries)
        {
            // A relative `file` means what it means against its own `directory`,
            // which is how the analysis reads it too.
            file = (spelled_absolute(entry.file) || entry.directory.empty())
                       ? entry.file
                       : (entry.directory + "/" + entry.file);

            directory_traits = spelling_traits(entry.directory);
            file_traits      = spelling_traits(file);

            // Most entries hold neither, and cost the two loops and nothing more. One
            // the run excludes is never parsed: it is passed over, its directory with
            // it, so that the count is of paths the run uses.
            if ((!directory_traits.space && !directory_traits.non_ascii && !file_traits.space &&
                 !file_traits.non_ascii) ||
                excluded(normal_text(file)))
            {
                continue;
            }

            add("a directory the compilation database names", entry.directory);
            add("a source the compilation database names", file);
        }
    }

    bool PathCheck::report(std::ostream& out, bool utf8_process)
    {
        std::string text;
        bool        outside_ascii = false;

        if (done)
        {
            return false;
        }

        done = true;

        if (flagged.empty())
        {
            if (utf8_process)
            {
                return false;
            }

            out << legacy_only;

            return true;
        }

        for (const Entry& entry : flagged)
        {
            outside_ascii = outside_ascii || entry.traits.non_ascii;
        }

        const Entry& first = flagged.front();
        std::string  prose;

        append_wrapped(text, first.role + " holds " + traits_phrase(first.traits) + ":",
                       warning_opening, warning_indent);

        text += path_indent +
                (first.shown.empty() ? std::string("(a name this Windows cannot spell)")
                                     : first.shown) +
                "\n";

        if (flagged.size() == 2U)
        {
            prose = "1 more path this run uses holds a space or a character outside ASCII as "
                    "well. ";
        }
        else if (flagged.size() > 2U)
        {
            prose = std::to_string(flagged.size() - 1U) +
                    " more paths this run uses hold a space or a character outside ASCII as "
                    "well. ";
        }

        const std::string other_tools =
            "another tool in the build -- a makefile, a script, an older compiler or "
            "linker -- may not.";

        if (utf8_process)
        {
            prose += "envy-ast reads such a name correctly; " + other_tools;
        }
        else if (outside_ascii)
        {
            prose += "This Windows does not run envy-ast in UTF-8, which it does from Windows 10 "
                     "version 1903, so a name outside ASCII will fail here. envy-ast reads a "
                     "space correctly; " +
                     other_tools;
        }
        else
        {
            prose +=
                "envy-ast reads such a name correctly; " + other_tools +
                " This Windows does not run envy-ast in UTF-8, which it does from Windows 10 "
                "version 1903, so a name outside ASCII anywhere else -- an argument, the "
                "working directory or a path in the compilation database -- may be read "
                "wrongly or stop the run.";
        }

        append_wrapped(text, prose, warning_indent, warning_indent);

        out << text;

        return true;
    }

    std::size_t PathCheck::count() const
    {
        return flagged.size();
    }
} // namespace envy_ast
