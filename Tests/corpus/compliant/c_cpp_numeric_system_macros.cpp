/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_cpp_numeric_system_macros.cpp
* Description: Compliant case for MISRA C++:2023 Rules 7.0.5 and 7.0.6 (R351, R352).
********************************************************************************
*/

/*
 * R351 and R352 (C++ 7.0.5 and 7.0.6) compliant: conversions a system header's macro
 * writes whole are the library's, not the project's.
 *
 * Windows' ZeroMemory is a macro that writes a call to memset, parentheses and all, so a
 * 32-bit signed count it hands on to memset's std::size_t parameter is the macro's
 * argument, not the project's; RGB writes its shifts and its or of 8-bit unsigned values,
 * every one promoted to int, inside the macro, and the value it gives is already of the
 * type the project's object has; and the C library's stdout is a macro that calls a
 * function of the library with an int constant for an unsigned parameter. The guard is
 * on the context -- the call's parentheses, the operator -- so the same call or operator
 * written by the project is judged (nc_cpp_numeric_system_macros.cpp).
 */
//@only-on windows -- <windows.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>

namespace corpus
{
    COLORREF   written_by_the_library(char* buffer, std::int32_t count, std::uint8_t red,
                                      std::uint8_t green, std::uint8_t blue);
    std::FILE* standard_output();

    COLORREF written_by_the_library(char* buffer, std::int32_t count, std::uint8_t red,
                                    std::uint8_t green, std::uint8_t blue)
    {
        static_cast<void>(ZeroMemory(buffer, count));

        const COLORREF colour = RGB(red, green, blue);

        return colour;
    }

    std::FILE* standard_output()
    {
        return stdout;
    }
} // namespace corpus
