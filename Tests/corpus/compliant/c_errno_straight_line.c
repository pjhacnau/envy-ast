/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_errno_straight_line.c
* Description: Compliant case for MISRA C:2025 Rules 22.8, 22.9 and 22.10 (R181, R182, R183).
********************************************************************************
*/

/* R181 (22.8), R182 (22.9) and R183 (22.10) compliant, in bodies that mention errno. A call
   behind a test that errno is zero needs no clearing of its own, and the walk that looks for
   one stops at that test; a call whose result shows the failure -- fsetpos, fgetpos,
   wcrtomb, wcsrtombs, mbrtowc -- needs no test of errno while the program asks the result,
   directly or through the local it is kept in, in the controlling expression of an if, a
   loop, a switch or '?:' -- through '!', arithmetic and the logical operators as well as a
   comparison (whether a result kept as a size, or returned whole, is excused as well is the
   user's decision, so neither is pinned here); and five reads of errno are
   not tests of it: a return of its value, sizeof, its address, an argument of a library
   function, and a copy saved only to be put back. Each of those was an R183 finding until
   2026-10-16. A loop or a branch between a call and a test leaves the order to the paths,
   and nothing is claimed. (errno is a call on this target, so Rule 13.6 has something to say
   about it as the operand of sizeof, Rules 10.1 and 14.4 about '!' and a condition that is
   not essentially Boolean.)

   Rule 21.6 bans the stream functions, so R153 rides along on those calls. */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void report_failure(void);
static void handle_error(int32_t code);

static int64_t cleared_when_known_zero(const char* text);
static int64_t cleared_when_known_zero(const char* text)
{
    int64_t value = 0;

    errno = 0;
    value = strtoll(text, NULL, 10);

    if (0 == errno)
    {
        value = strtoll(text, NULL, 16);

        if (0 == errno)
        {
            value = value + 1;
        }
    }

    return value;
}

static int32_t second_call_after_an_early_return(const char* text, int64_t* out);
static int32_t second_call_after_an_early_return(const char* text, int64_t* out)
{
    errno = 0;
    *out  = strtoll(text, NULL, 10);

    if (errno != 0)
    {
        return -1;
    }

    *out = strtoll(text, NULL, 8);

    return (errno != 0) ? -1 : 0;
}

static void position_by_its_result(FILE* stream, const fpos_t* position);
static void position_by_its_result(FILE* stream, const fpos_t* position)
{
    errno = 0;

    if (fsetpos(stream, position) != 0)         //@ R153
    {
        handle_error(errno);
    }
}

static size_t converted_and_checked(char* out, wchar_t wide, mbstate_t* state);
static size_t converted_and_checked(char* out, wchar_t wide, mbstate_t* state)
{
    size_t written = 0U;

    errno   = 0;
    written = wcrtomb(out, wide, state);

    return (written == (size_t)-1) ? 0U : written;
}

static int32_t switched_on_the_result(const char* text, mbstate_t* state);
static int32_t switched_on_the_result(const char* text, mbstate_t* state)
{
    wchar_t wide   = 0;
    int32_t result = 0;

    errno = 0;

    switch (mbrtowc(&wide, text, 4U, state))
    {
    case 0U:
        result = 0;
        break;
    default:
        result = 1;
        break;
    }

    return result;
}

static int32_t value_handed_back(void);
static int32_t value_handed_back(void)
{
    return errno;
}

static size_t size_of_errno(void);
static size_t size_of_errno(void)
{
    return sizeof errno;                        //@ R121
}

static int32_t* address_of_errno(void);
static int32_t* address_of_errno(void)
{
    return &errno;
}

static const char* message_for_errno(void);
static const char* message_for_errno(void)
{
    return strerror(errno);
}

static void preserved_around_a_call(void);
static void preserved_around_a_call(void)
{
    const int32_t saved = errno;

    report_failure();
    errno = saved;
}

static void preserved_unless_replaced(int32_t replacement);
static void preserved_unless_replaced(int32_t replacement)
{
    const int32_t saved = errno;

    report_failure();
    errno = (replacement != 0) ? replacement : saved;
}

/* The last call before the test ran in a loop: which one that was is a question of paths. */
static int32_t tested_after_a_loop(FILE* stream);
static int32_t tested_after_a_loop(FILE* stream)
{
    wint_t wide = 0U;

    errno = 0;
    while ((wide = fgetwc(stream)) != WEOF)     //@ R153 R119
    {
        /* wint_t and wchar_t are one type on Windows; on x86-64 Linux they are
           unsigned int and int, and the argument changes category. */
        (void)fputwc(wide, stdout);             //@ R153 linux:R098
    }

    return (errno == EILSEQ) ? 1 : 0;
}

static int32_t tested_after_strtod(const char* text);
static int32_t tested_after_strtod(const char* text)
{
    double value = 0.0;

    errno = 0;
    value = strtod(text, NULL);

    return ((errno == 0) && (value > 0.0)) ? 1 : 0;
}

static size_t converted_and_tested_by_not(char* out, wchar_t wide, mbstate_t* state);
static size_t converted_and_tested_by_not(char* out, wchar_t wide, mbstate_t* state)
{
    size_t written = 0U;

    errno   = 0;
    written = wcrtomb(out, wide, state);

    if (!(written + 1U))                        //@ R096
    {
        written = 0U;
    }

    return written;
}

static size_t converted_while_it_converts(char* out, const wchar_t** wide);
static size_t converted_while_it_converts(char* out, const wchar_t** wide)
{
    size_t count = 0U;
    size_t total = 0U;

    errno = 0;
    while (((count = wcsrtombs(out, wide, 4U, NULL)) + 1U) > 1U) //@ R119
    {
        total = total + count;
    }

    return total;
}

static int32_t position_by_its_truth(FILE* stream, fpos_t* position);
static int32_t position_by_its_truth(FILE* stream, fpos_t* position)
{
    int32_t result = 0;

    errno = 0;

    if (fgetpos(stream, position))              //@ R153 R030
    {
        result = -1;
    }

    return result;
}

static int32_t converted_and_tested_beside_another(const char* text, wchar_t* wide,
                                                   mbstate_t* state);
static int32_t converted_and_tested_beside_another(const char* text, wchar_t* wide,
                                                   mbstate_t* state)
{
    size_t  read   = 0U;
    int32_t result = 0;

    errno = 0;
    read  = mbrtowc(wide, text, 4U, state);

    if ((read <= 4U) && (read != 0U))
    {
        result = 1;
    }

    return result;
}
