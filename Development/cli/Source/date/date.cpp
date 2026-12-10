/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: date.cpp
* Description: Reading and printing dd-mm-yyyy, and reading yyyy-mm-dd where a
*              record still holds it.
*
* Comment: No clock is read here and no locale is consulted. A date is ten
*          characters in one of two fixed shapes, and the only arithmetic is the
*          Gregorian month length.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "date.hpp"

#include <cstddef>

#include <charconv>

namespace envy_ast
{
    namespace
    {
        // A run of exactly `count` decimal digits at `at`, as a number.
        bool digits(std::string_view text, std::size_t at, std::size_t count, uint32_t& out)
        {
            std::size_t i     = 0U;
            uint32_t    value = 0U;
            char        c     = '\0';

            if ((at + count) > text.size())
            {
                return false;
            }

            for (i = 0U; i < count; ++i)
            {
                c = text[at + i];

                if ((c < '0') || (c > '9'))
                {
                    return false;
                }

                value = (value * 10U) + static_cast<uint32_t>(c - '0');
            }

            out = value;
            return true;
        }

        bool is_leap(uint32_t year)
        {
            return (((year % 4U) == 0U) && ((year % 100U) != 0U)) || ((year % 400U) == 0U);
        }

        // Whether the three numbers name a day that exists.
        bool is_real(const Date& date)
        {
            static const uint32_t lengths[12] = { 31U, 28U, 31U, 30U, 31U, 30U,
                                                  31U, 31U, 30U, 31U, 30U, 31U };

            uint32_t length = 0U;

            if ((date.year == 0U) || (date.month == 0U) || (date.month > 12U) ||
                (date.day == 0U))
            {
                return false;
            }

            length = lengths[date.month - 1U];

            if ((date.month == 2U) && is_leap(date.year))
            {
                length = 29U;
            }

            return date.day <= length;
        }

        // dd-mm-yyyy, exactly ten characters.
        bool read_dmy(std::string_view text, Date& out)
        {
            Date date;

            if ((text.size() != 10U) || (text[2] != '-') || (text[5] != '-'))
            {
                return false;
            }

            if (!digits(text, 0U, 2U, date.day) || !digits(text, 3U, 2U, date.month) ||
                !digits(text, 6U, 4U, date.year) || !is_real(date))
            {
                return false;
            }

            out = date;
            return true;
        }

        // yyyy-mm-dd, exactly ten characters.
        bool read_ymd(std::string_view text, Date& out)
        {
            Date date;

            if ((text.size() != 10U) || (text[4] != '-') || (text[7] != '-'))
            {
                return false;
            }

            if (!digits(text, 0U, 4U, date.year) || !digits(text, 5U, 2U, date.month) ||
                !digits(text, 8U, 2U, date.day) || !is_real(date))
            {
                return false;
            }

            out = date;
            return true;
        }

        std::string_view trimmed(std::string_view text)
        {
            const std::size_t first = text.find_first_not_of(" \t\r\n");

            if (first == std::string_view::npos)
            {
                return std::string_view();
            }

            const std::size_t last = text.find_last_not_of(" \t\r\n");

            return text.substr(first, (last - first) + 1U);
        }

        // A number printed with at least `width` digits, zeros in front.
        std::string padded(uint32_t value, std::size_t width)
        {
            char buffer[16] = {};

            const std::to_chars_result written =
                std::to_chars(buffer, buffer + sizeof(buffer), value);
            std::string text(buffer, written.ptr);

            if (text.size() < width)
            {
                text.insert(0U, width - text.size(), '0');
            }

            return text;
        }
    } // namespace

    DateRead parse_record_date(std::string_view text)
    {
        DateRead               read;
        const std::string_view field = trimmed(text);

        if (field.empty())
        {
            read.state = DateState::Missing;
            return read;
        }

        if (read_dmy(field, read.date) || read_ymd(field, read.date))
        {
            read.state = DateState::Valid;
            return read;
        }

        read.state = DateState::Unreadable;
        return read;
    }

    bool parse_report_date(std::string_view text, Date& out)
    {
        return read_dmy(text, out);
    }

    std::string format_dmy(const Date& date)
    {
        return padded(date.day, 2U) + "-" + padded(date.month, 2U) + "-" +
               padded(date.year, 4U);
    }
} // namespace envy_ast
