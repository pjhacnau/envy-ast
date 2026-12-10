/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: config.cpp
* Description: Read/write .envy-ast configuration and glob matching.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "config.hpp"

#include <cstddef>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <glaze/glaze.hpp>

#include <sourcetext/sourcetext.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    Config default_config()
    {
        return Config{};
    }

    bool write_config(const std::string& envy_ast_dir, const Config& config)
    {
        std::error_code ec;
        fs::create_directories(envy_ast_dir, ec);

        std::string buffer;
        if (glz::write_json(config, buffer))
        {
            return false;
        }

        const fs::path path = fs::path(envy_ast_dir) / "config.json";
        std::ofstream  stream(path, std::ios::binary);
        if (!stream)
        {
            return false;
        }
        stream.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        return static_cast<bool>(stream);
    }

    Config read_config(const std::string& envy_ast_dir, std::string& problem)
    {
        problem.clear();

        const fs::path path = fs::path(envy_ast_dir) / "config.json";
        std::ifstream  stream(path, std::ios::binary);

        if (!stream)
        {
            return default_config(); // no file is not a problem: it is the default
        }

        const std::string buffer((std::istreambuf_iterator<char>(stream)),
                                 std::istreambuf_iterator<char>());

        Config config;

        // Its globs become paths, and under the UTF-8 process code page a path
        // from bytes that are not UTF-8 throws: said as a problem and not read,
        // the same as a file that does not parse.
        const std::string encoding_problem = utf8_problem(buffer);
        if (!encoding_problem.empty())
        {
            problem = (path.string() + " could not be read: " + encoding_problem);
            return default_config();
        }

        /*
         *   **Unknown keys are ignored, and that is a compatibility requirement rather
         *   than laxity.** A config.json written by an older envy-ast carries fields a
         *   newer one has removed — `disabled_rules` went on 2026-09-03 — and with
         *   glaze's default the whole parse fails on the first one it does not know.
         *
         *   That is not a hypothetical: it happened. Removing the field made three
         *   embedded reference builds silently lose `boolean_type: bool_t`, which changed
         *   192 findings under Rule 10.3 alone, because the parse failed and the code
         *   below quietly substituted defaults.
         */
        constexpr glz::opts tolerant{ .error_on_unknown_keys = false };

        if (glz::read<tolerant>(config, buffer))
        {
            /*
             *   **A configuration that cannot be read is reported, not replaced.**
             *
             *   Falling back to defaults in silence is the worst of the three
             *   possibilities: the run continues, produces a different answer, and says
             *   nothing. `boolean_type` alone moves 139 findings on those builds, so
             *   "the config did not parse" and "there is no config" must not look the
             *   same to a customer.
             */
            problem = (path.string() + " could not be read as JSON");
            return default_config();
        }

        return config;
    }
    // A path separator is a spelling, not a distinction. On Windows the compilation
    // database holds native paths while a violation's location holds forward slashes,
    // so matching the two literally meant '*/Drivers/*' silently excluded nothing and
    // '*\\Drivers\\*' worked -- with the opposite true for the same glob passed to
    // --no-report. A glob that quietly matches nothing is worse than one that errors,
    // so both sides are normalised and either spelling works on either platform.
    std::string with_forward_slashes(const std::string& path)
    {
        std::string normalised(path);
        for (char& character : normalised)
        {
            if (character == '\\')
            {
                character = '/';
            }
        }

        return normalised;
    }

    bool glob_match(const std::string& raw_pattern, const std::string& raw_text)
    {
        const std::string pattern = with_forward_slashes(raw_pattern);
        const std::string text    = with_forward_slashes(raw_text);

        // Classic iterative wildcard match with backtracking on '*'.
        std::size_t p          = 0U;
        std::size_t t          = 0U;
        std::size_t star       = std::string::npos;
        std::size_t star_match = 0U;

        while (t < text.size())
        {
            if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t]))
            {
                ++p;
                ++t;
            }
            else if (p < pattern.size() && pattern[p] == '*')
            {
                star       = p;
                star_match = t;
                ++p;
            }
            else if (star != std::string::npos)
            {
                p = star + 1U;
                ++star_match;
                t = star_match;
            }
            else
            {
                return false;
            }
        }

        while (p < pattern.size() && pattern[p] == '*')
        {
            ++p;
        }
        return p == pattern.size();
    }

    // A path filter is written one of two ways: as a glob, or as the plain path of
    // the thing it means. The directory case is the one that matters -- it stands
    // for everything beneath it, at any depth, because listing a vendor tree one
    // file per flag is not something anyone does. Resolution is deliberately
    // *lexical*: making the path absolute is what lines it up with the compilation
    // database, whose paths are absolute, whereas canonicalising it would ask the
    // filesystem how the name is spelled and could answer with a case the database
    // never uses. Separators are left to glob_match, which normalises both sides.
    std::string path_filter_to_glob(const std::string& argument)
    {
        const bool is_glob = (argument.find('*') != std::string::npos) ||
                             (argument.find('?') != std::string::npos);
        if (argument.empty() || is_glob)
        {
            return argument;
        }

        std::error_code ec;
        const fs::path  path = fs::absolute(fs::path(argument), ec).lexically_normal();
        if (ec)
        {
            return argument;
        }

        if (fs::is_directory(path, ec))
        {
            // glob_match's '*' spans separators, so one star is the whole subtree.
            return (path / "*").string();
        }

        return path.string();
    }
} // namespace envy_ast
