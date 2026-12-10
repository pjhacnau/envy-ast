/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_lambda_pointer_arguments.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 7.11.3 (R355).
********************************************************************************
*/

/*
 * R355 non-compliant — MISRA C++:2023 Rule 7.11.3 over a lambda passed where the parameter
 * is not of pointer-to-function type. The parameter is what the standard's example reads as
 * the object being assigned to, so a lambda converted to a pointer and then to bool, for a
 * parameter of type bool or a function template instantiated with bool, lands nowhere the
 * amplification names. Neither does one converted on to a pointer to void, which Clang
 * accepts from a pointer to function as a Microsoft extension, and which is in
 * nc_cpp_function_void_pointer_microsoft.cpp.
 */
#include <cstdint>

namespace corpus
{
void take_flag(bool flag);

template <typename T>
void take(T value)
{
    static_cast<void>(value);
}

void passes_elsewhere()
{
    const auto quiet = []() {};

    take_flag(quiet);                       //@ R355 R348
    take<bool>(quiet);                      //@ R355 R348
}
} // namespace corpus
