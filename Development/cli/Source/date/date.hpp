/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: date.hpp
* Description: The two dates a compliance document carries — the date a
*              deviation was approved, and the date the document is issued —
*              read and printed the way this product spells a date.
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
#include <string_view>

namespace envy_ast
{
    /*
     *   A calendar date. Zero in every field until something has been read into it.
     */
    struct Date
    {
        uint32_t year  = 0U;
        uint32_t month = 0U; // 1..12
        uint32_t day   = 0U; // 1..31, as the month allows
    };

    /*
     *   What a record's date field turned out to hold.
     */
    enum class DateState
    {
        Valid,     // a real date, in either accepted order
        Missing,   // the field is empty, or whitespace only
        Unreadable // something is written there, and it is not a date this reads
    };

    /*
     *   A record's date as read: the state, and the date when there is one.
     */
    struct DateRead
    {
        DateState state = DateState::Missing;
        Date      date;
    };

    /**
     * @brief  Read a deviation record's approval date, leniently.
     * @param  text The field as the record holds it.
     * @return Valid with the date for `dd-mm-yyyy` or `yyyy-mm-dd` naming a real
     *         calendar date; Missing for an empty field; Unreadable otherwise —
     *         including a single-digit day or month, and 31-02-2026.
     */
    DateRead parse_record_date(std::string_view text);

    /**
     * @brief  Read the issue date the command line gives, strictly.
     * @param  text The option's value.
     * @param  out  Set on success; untouched otherwise.
     * @return true for `dd-mm-yyyy` naming a real calendar date, and only for that.
     */
    bool parse_report_date(std::string_view text, Date& out);

    /**
     * @brief  Print a date the way this product spells one.
     * @param  date The date.
     * @return `dd-mm-yyyy`, zero-padded.
     */
    std::string format_dmy(const Date& date);
} // namespace envy_ast
