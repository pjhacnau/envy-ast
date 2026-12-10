/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_function_decay_arguments.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 7.11.3 (R355).
********************************************************************************
*/

/*
 * R355 non-compliant — MISRA C++:2023 Rule 7.11.3 over arguments whose parameter is
 * not of pointer-to-function type. The parameter is what the standard's example
 * reads as the object being assigned to, so where it is something else the
 * conversion lands nowhere the amplification names: a parameter of type bool, a
 * function template instantiated with bool, and an argument in the variadic part of a
 * call, which initializes no parameter at all. Rule 8.2.11 is silent on the last: it is
 * about an object of class type passed through an ellipsis. A parameter that is a
 * pointer to void, which Clang accepts from a pointer to function as a Microsoft
 * extension, is in nc_cpp_function_void_pointer_microsoft.cpp.
 */
#include <cstdint>

namespace corpus
{
void plain();
void take_flag(bool flag);
void take_many(std::int32_t count, ...);

template <typename T>
void take(T value)
{
    static_cast<void>(value);
}

void passes_elsewhere()
{
    take_flag(plain);                       //@ R355 R348
    take<bool>(plain);                      //@ R355 R348
    take_many(1, plain);                    //@ R355
}
} // namespace corpus
