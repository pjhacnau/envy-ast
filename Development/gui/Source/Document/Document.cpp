/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Document.cpp
* Description: Dates and paths, as a compliance document spells them.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Document.hpp"
#include <Platform.hpp>

#include <imgui.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief How many characters a written date takes: dd-mm-yyyy. */
        constexpr size_t kDateLength = 10U;

        /**
         * @brief A path as a committed document spells one, with `/` between the parts.
         * @param path The path.
         * @return Its UTF-8 text, forward-slashed.
         */
        std::string forward_slashed(const std::filesystem::path& path)
        {
            std::string text = Platform::ToUtf8(path);

            for (char& letter : text)
            {
                if (letter == '\\')
                {
                    letter = '/';
                }
            }

            return text;
        }

        /**
         * @brief The project root, absolute and normal.
         *
         * A root named on the command line may be relative, and is then relative
         * to this window's working directory — which is also where the analyser
         * is started from, so `std::filesystem::absolute` against it is the
         * analyser's own reading. Where even that cannot be answered, the root
         * is used as given.
         *
         * @param root The project root, as UTF-8.
         * @return The root as a path.
         */
        std::filesystem::path whole_root(const std::string& root)
        {
            std::error_code error;

            const std::filesystem::path given = Platform::FromUtf8(root);
            const std::filesystem::path whole = std::filesystem::absolute(given, error);

            return (error ? given : whole).lexically_normal();
        }

        /**
         * @brief Every digit of a string, in order.
         * @param text The string.
         * @param cap  How many digits to keep at most.
         * @return The digits.
         */
        std::string digits_of(const std::string& text, size_t cap)
        {
            std::string kept;

            for (const char letter : text)
            {
                if ((letter >= '0') && (letter <= '9'))
                {
                    kept.push_back(letter);

                    if (kept.size() == cap)
                    {
                        break;
                    }
                }
            }

            return kept;
        }

        /**
         * @brief Put the separators of a day-first date back in.
         * @param digits Up to eight digits.
         * @return The date, as far as it has been typed.
         */
        std::string grouped_date(const std::string& digits)
        {
            std::string out;

            for (size_t i = 0U; i < digits.size(); ++i)
            {
                if ((i == 2U) || (i == 4U))
                {
                    out.push_back('-');
                }

                out.push_back(digits[i]);
            }

            return out;
        }

        /**
         * @brief Whether a run of characters is all digits.
         * @param text  The string.
         * @param from  Where to start.
         * @param count How many.
         * @return true when every one of them is a digit.
         */
        bool all_digits(const std::string& text, size_t from, size_t count)
        {
            if (text.size() < (from + count))
            {
                return false;
            }

            for (size_t i = from; i < (from + count); ++i)
            {
                if ((text[i] < '0') || (text[i] > '9'))
                {
                    return false;
                }
            }

            return true;
        }
    } // namespace

    std::string Document::Today()
    {
        /* The machine's own day. `current_zone()` is what makes it local rather
           than UTC, and a zone this build cannot resolve is not a reason to
           report the wrong date silently — the UTC day is the honest fallback
           and is never more than a day out. */
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now();

        std::chrono::year_month_day date{ std::chrono::floor<std::chrono::days>(now) };

        try
        {
            const std::chrono::zoned_time here{ std::chrono::current_zone(), now };

            date = std::chrono::year_month_day{ std::chrono::floor<std::chrono::days>(
                here.get_local_time()) };
        }
        catch (const std::exception&)
        {
            /* Left as the UTC day. */
        }

        char text[16];

        std::snprintf(text, sizeof(text), "%02u-%02u-%04d", static_cast<unsigned>(date.day()),
                      static_cast<unsigned>(date.month()), static_cast<int>(date.year()));

        return std::string(text);
    }

    std::string Document::DayFirst(const std::string& stored)
    {
        if (stored.size() != kDateLength)
        {
            return stored;
        }

        if ((stored[2] == '-') && (stored[5] == '-') && all_digits(stored, 0U, 2U) &&
            all_digits(stored, 3U, 2U) && all_digits(stored, 6U, 4U))
        {
            return stored;
        }

        /* Year-first, which is what a record written before 2026-09-16 carries.
           Turned round for the field and the row; the file is only rewritten
           when somebody edits that record, which migrates it once with a person
           watching rather than behind their back. */
        if ((stored[4] == '-') && (stored[7] == '-') && all_digits(stored, 0U, 4U) &&
            all_digits(stored, 5U, 2U) && all_digits(stored, 8U, 2U))
        {
            return stored.substr(8U, 2U) + "-" + stored.substr(5U, 2U) + "-" +
                   stored.substr(0U, 4U);
        }

        return stored;
    }

    bool Document::IsDate(const std::string& text)
    {
        if (text.size() != kDateLength)
        {
            return false;
        }

        if ((text[2] != '-') || (text[5] != '-') || !all_digits(text, 0U, 2U) ||
            !all_digits(text, 3U, 2U) || !all_digits(text, 6U, 4U))
        {
            return false;
        }

        const uint32_t day   = static_cast<uint32_t>(std::stoul(text.substr(0U, 2U)));
        const uint32_t month = static_cast<uint32_t>(std::stoul(text.substr(3U, 2U)));
        const uint32_t year  = static_cast<uint32_t>(std::stoul(text.substr(6U, 4U)));

        /* Year 0000 is refused, as the analyser refuses it (`is_real` in the
           CLI's `date/`). `std::chrono::year` runs from -32767, so `ok()` alone
           would take it, and a date this window accepts and the analyser then
           refuses is a usage error the reader was told could not happen. */
        if (year == 0U)
        {
            return false;
        }

        const std::chrono::year_month_day date{ std::chrono::year(static_cast<int>(year)),
                                                std::chrono::month(month),
                                                std::chrono::day(day) };

        return date.ok();
    }

    int32_t Document::DateField(void* data)
    {
        ImGuiInputTextCallbackData* callback = static_cast<ImGuiInputTextCallbackData*>(data);

        if (callback == nullptr)
        {
            return 0;
        }

        if (callback->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
        {
            const ImWchar typed = callback->EventChar;

            /* A separator is accepted and then thrown away by the edit pass
               below, so that somebody who types the dashes and somebody who does
               not both end with the same text. Everything else is refused at the
               keystroke, where a reader can see it did not go in. */
            if (((typed >= '0') && (typed <= '9')) || (typed == '-') || (typed == '.') ||
                (typed == '/'))
            {
                return 0;
            }

            return 1;
        }

        if (callback->EventFlag == ImGuiInputTextFlags_CallbackEdit)
        {
            const std::string was(callback->Buf, static_cast<size_t>(callback->BufTextLen));
            const std::string now = grouped_date(digits_of(was, 8U));

            if (now != was)
            {
                callback->DeleteChars(0, callback->BufTextLen);
                callback->InsertChars(0, now.c_str());
                callback->SelectionStart = callback->SelectionEnd = callback->CursorPos;
            }
        }

        return 0;
    }

    std::string Document::Resolved(const std::string& root, const std::string& path)
    {
        if (path.empty())
        {
            return path;
        }

        std::filesystem::path file = Platform::FromUtf8(path);

        if (file.is_relative() && !root.empty())
        {
            file = whole_root(root) / file;
        }

        return forward_slashed(file.lexically_normal());
    }

    std::string Document::Relative(const std::string& root, const std::string& path)
    {
        if (root.empty() || path.empty())
        {
            return path;
        }

        /* Lexical on both sides, never `std::filesystem::relative`: that one asks
           the filesystem, resolves links, and resolves a relative argument
           against this window's working directory — and could answer with a
           spelling the analyser, which resolves an anchor lexically against the
           directory it is started in, would then fail to match. A file beside
           the root rather than under it comes back beginning `..`, which is
           still relative to the root: the analyser resolves it the same way,
           and it carries no drive letter and no home directory. */
        const std::filesystem::path whole = Platform::FromUtf8(Resolved(root, path));
        const std::filesystem::path near  = whole.lexically_relative(whole_root(root));

        /* No relative form at all: the file is on another drive or share, or
           names its drive in a different case — a root name the lexical
           comparison cannot cross. The whole path is the only spelling that
           still means this file. */
        if (near.empty() || near.is_absolute())
        {
            return path;
        }

        return forward_slashed(near);
    }
} // namespace envy_ast::ui
