/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: sourcetext.cpp
* Description: Reading source lines once, and telling UTF-8 from anything else.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "sourcetext.hpp"

#include <cstddef>

#include <algorithm>
#include <fstream>
#include <string>
#include <utility>

namespace envy_ast
{
    const std::string& SourceLines::line(const std::string& path, uint32_t number)
    {
        static const std::string nothing;

        const std::vector<std::string>& text = load(path);

        if ((number == 0U) || (number > text.size()))
        {
            return nothing;
        }

        return text[number - 1U];
    }

    bool SourceLines::in_macro_definition(const std::string& path, uint32_t number)
    {
        const std::vector<std::string>& text = load(path);

        if ((number == 0U) || (number > text.size()))
        {
            return false;
        }

        // Back to the first physical line of the logical line: the line before
        // continues into this one when it ends in a backslash. The lines are
        // trimmed, so a backslash followed by stray spaces still counts, which is
        // how Clang reads it too.
        std::size_t first = number - 1U;

        while ((first > 0U) && !text[first - 1U].empty() && (text[first - 1U].back() == '\\'))
        {
            --first;
        }

        const std::string& head = text[first];

        if (head.empty() || (head.front() != '#'))
        {
            return false;
        }

        const std::size_t name = head.find_first_not_of(" \t", 1U);

        if ((name == std::string::npos) || (head.compare(name, 6U, "define") != 0))
        {
            return false;
        }

        const std::size_t after = name + 6U;

        return (after == head.size()) || (head[after] == ' ') || (head[after] == '\t');
    }

    const std::vector<std::string>& SourceLines::load(const std::string& path)
    {
        const std::map<std::string, std::vector<std::string>>::iterator found =
            files.find(path);

        if (found != files.end())
        {
            return found->second;
        }

        std::vector<std::string> text;
        std::ifstream            stream(path, std::ios::binary);
        std::string              one;

        while (std::getline(stream, one))
        {
            text.push_back(trim(one));
        }

        return files.emplace(path, std::move(text)).first->second;
    }

    std::string SourceLines::trim(const std::string& text)
    {
        const std::size_t first = text.find_first_not_of(" \t\r\n");

        if (first == std::string::npos)
        {
            return std::string();
        }

        const std::size_t last = text.find_last_not_of(" \t\r\n");

        return text.substr(first, (last - first) + 1U);
    }

    std::size_t first_invalid_utf8(std::string_view text)
    {
        std::size_t i         = 0U;
        uint32_t    lead      = 0U;
        uint32_t    next      = 0U;
        uint32_t    value     = 0U;
        std::size_t length    = 0U;
        std::size_t k         = 0U;
        uint32_t    minimum   = 0U;
        bool        malformed = false;

        while (i < text.size())
        {
            lead = static_cast<unsigned char>(text[i]);

            if (lead < 0x80U)
            {
                ++i;
                continue;
            }

            // The sequence length from the lead byte, and the smallest value that
            // length may encode: anything below it is an overlong form, which is a
            // second spelling of a character and is not UTF-8.
            if ((lead & 0xE0U) == 0xC0U)
            {
                length  = 2U;
                value   = lead & 0x1FU;
                minimum = 0x80U;
            }
            else if ((lead & 0xF0U) == 0xE0U)
            {
                length  = 3U;
                value   = lead & 0x0FU;
                minimum = 0x800U;
            }
            else if ((lead & 0xF8U) == 0xF0U)
            {
                length  = 4U;
                value   = lead & 0x07U;
                minimum = 0x10000U;
            }
            else
            {
                return i; // a continuation byte, or 0xF8 and above
            }

            if ((text.size() - i) < length)
            {
                return i; // cut short at the end of the text
            }

            malformed = false;

            for (k = 1U; k < length; ++k)
            {
                next = static_cast<unsigned char>(text[i + k]);

                if ((next & 0xC0U) != 0x80U)
                {
                    malformed = true;
                    break;
                }

                value = (value << 6U) | (next & 0x3FU);
            }

            if (malformed || (value < minimum) || (value > 0x10FFFFU) ||
                ((value >= 0xD800U) && (value <= 0xDFFFU)))
            {
                return i;
            }

            i += length;
        }

        return std::string_view::npos;
    }

    bool is_valid_utf8(std::string_view text)
    {
        return first_invalid_utf8(text) == std::string_view::npos;
    }

    std::string utf8_problem(std::string_view text)
    {
        const std::size_t at = first_invalid_utf8(text);

        if (at == std::string_view::npos)
        {
            return std::string();
        }

        // The line a person opens the file at, counted the way an editor counts it.
        const std::size_t line =
            1U + static_cast<std::size_t>(std::count(
                     text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n'));

        return "it is not UTF-8 (line " + std::to_string(line) +
               " holds a byte no UTF-8 text contains), and envy-ast reads it as UTF-8 "
               "so that a path in it means the same file on every machine; save it "
               "as UTF-8";
    }
} // namespace envy_ast
