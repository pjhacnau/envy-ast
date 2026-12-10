/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_numeric_system_macros.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 7.0.6 (R352).
********************************************************************************
*/

/*
 * R352 — MISRA C++:2023 Rule 7.0.6 where a system header's macro supplies part of what
 * the project wrote. A context a system header's macro writes whole is the library's
 * (c_cpp_numeric_system_macros.cpp); one where such a macro names the callee alone is
 * the project's, because the project wrote the call and its arguments (the fidelity
 * review's amendment 7). So Windows' MessageBox, the macro that names MessageBoxA where
 * UNICODE is not defined, is judged exactly as the direct call beside it: an int constant
 * passed to a UINT parameter of an extensible call.
 *
 * And a system header's macro used as the SOURCE of an assignment is the project's
 * assignment: UINT_MAX into an 8-bit unsigned object and INT_MAX into a 16-bit signed
 * one are integer constants the targets cannot hold, whichever header spells them.
 */
//@only-on windows -- <windows.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <climits>
#include <cstdint>

namespace corpus
{
    void         alias_and_direct();
    std::uint8_t limits(std::uint8_t u8);

    void alias_and_direct()
    {
        static_cast<void>(MessageBoxA(nullptr, "text", "caption", 0)); //@ R352
        static_cast<void>(MessageBox(nullptr, "text", "caption", 0));  //@ R352
    }

    std::uint8_t limits(std::uint8_t u8)
    {
        u8                       = UINT_MAX; //@ R352 R302
        const std::int16_t small = INT_MAX;  //@ R352

        return static_cast<std::uint8_t>(static_cast<std::int32_t>(u8) +
                                         static_cast<std::int32_t>(small));
    }
} // namespace corpus
