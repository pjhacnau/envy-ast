/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_function_decay_to_bool.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 7.11.3 (R355).
********************************************************************************
*/

/*
 * R355 non-compliant — MISRA C++:2023 Rule 7.11.3 where a function becomes a pointer
 * and the pointer is converted again, to bool or to a pointer to void. The standard's
 * own example marks `<< f` non-compliant for this, and the rationale's first example
 * is `if ( f )`: whether the address was meant to be tested or a call's parentheses
 * were forgotten is exactly what the code does not say.
 *
 * Until 2026-10-18 none of these was reported: the detector followed the decay up
 * into the second conversion, which is not a decay, and stopped there with no
 * finding. The stream's operator takes `const void *` on Windows, which Clang
 * accepts from a pointer to function as a Microsoft extension; elsewhere no such
 * conversion exists, the operator taking bool is chosen, and the pointer is converted
 * to bool, which Rule 7.0.1 reports as well. The test is invariant as well, since a
 * function's address is never null, and Rule 0.0.2 reports it.
 */
#include <cstdint>
#include <iostream>

namespace corpus
{
extern std::int32_t* lookup();
void                 plain();
void                 take_flag(bool flag);

void tests_addresses(const bool other)
{
    std::cout << lookup;                    //@ R355 linux:R348

    if (lookup)                             //@ R301 R355
    {
        take_flag(other);
    }

    take_flag(plain);                       //@ R355 R348

    const bool negated = !plain;            //@ R355
    const bool both    = other && plain;    //@ R355

    take_flag(negated);
    take_flag(both);
}
} // namespace corpus
