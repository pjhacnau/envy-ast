/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_casts_microsoft.cpp
* Description: Non-compliant case for MISRA C++:2023 Rules 8.2.5, 8.2.7 and 8.2.8.
********************************************************************************
*/

/*
 * R363 / R365 / R366 non-compliant — MISRA C++:2023 Rules 8.2.5, 8.2.7 and 8.2.8, a
 * pointer cast to an integer too narrow to hold it: Rule 8.2.5's exception for a pointer
 * cast to an integer does not reach it, the advisory rule advises against the
 * conversion at all, and the integer is not named as the required rule asks. Clang
 * accepts the cast in Microsoft's compatibility mode only; other targets reject it. The
 * cast to an integer that can hold the pointer is in nc_cpp_casts.cpp.
 */
//@only-on windows -- a pointer cast to a narrower integer
#include <cstdint>

namespace corpus
{
std::int32_t as_narrow_integer(std::int32_t* p)  //@ R392
{
    return reinterpret_cast<std::int32_t>(p);   //@ R365 R366 R363
}
} // namespace corpus
