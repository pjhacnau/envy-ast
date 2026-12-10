/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_library.cpp
* Description: Non-compliant C++ case: library.
********************************************************************************
*/

/*
 * R434 / R451 / R453 / R460 / R461 / R462 / R477 non-compliant — MISRA C++:2023
 * Rules 18.5.2, 21.2.1, 21.2.3, 21.10.1, 21.10.2, 21.10.3 and 30.0.1. The C
 * library facilities C++ inherits and MISRA forbids: the string-to-number
 * conversions with no way to report failure, the command-execution function, the
 * variable-argument macros that turn off type checking, the non-local jump that
 * skips destructors, signal handling, the C input/output functions, and the
 * functions that end the program without unwinding the stack.
 *
 * The header is reported too, because Rule 21.10.2 forbids <csetjmp> itself and
 * not only its facilities.
 *
 * What std::va_list is belongs to the target. On Windows it is a pointer, which the
 * definition leaves without a value; on x86-64 Linux it is an array of one structure,
 * so the same definition declares an array, as std::jmp_buf does everywhere, whose
 * one element's members are left without values.
 */
#include <cstdint>
#include <csetjmp>                          //@ R461
#include <exception>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

namespace corpus
{
std::int32_t convert(const char* text)
{
    return std::atoi(text);                 //@ R451
}

std::int32_t shell(const char* command)
{
    return std::system(command);            //@ R453
}

std::int32_t sum(std::int32_t count, ...)
{
    std::va_list arguments;                 //@ R460 windows:R401 linux:R399 linux:R420
    std::int32_t          total = 0;

    va_start(arguments, count);             //@ R460
    for (std::int32_t i = 0; i < count; ++i)
    {
        total = total + va_arg(arguments, std::int32_t);  //@ R460
    }
    va_end(arguments);                      //@ R460

    return total;
}

void report(const char* message)
{
    std::printf("%s\n", message);           //@ R477 R303
}

void raise_alarm()
{
    std::raise(SIGTERM);                    //@ R462 R303
}

void give_up()
{
    std::abort();                           //@ R434
}

void stop()
{
    std::exit(1);                           //@ R434
}

void finish()
{
    std::terminate();                       //@ R434
}

} // namespace corpus