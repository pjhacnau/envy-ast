/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_function_void_pointer_microsoft.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 7.11.3 (R355).
********************************************************************************
*/

/*
 * R355 non-compliant — MISRA C++:2023 Rule 7.11.3 where a function, and a lambda converted
 * to a pointer to function, is passed to a parameter that is a pointer to void. Clang
 * accepts that conversion as a Microsoft extension, on that target only; elsewhere there is
 * no conversion and the call is an error. The parameter is not of pointer-to-function
 * type, so the conversion lands nowhere the amplification names
 * (nc_cpp_function_decay_arguments.cpp, nc_cpp_lambda_pointer_arguments.cpp).
 */
//@only-on windows -- a pointer to function converted to a pointer to void

namespace corpus
{
void plain();
void take_address(const void* address);

void passes_a_function()
{
    take_address(plain);                    //@ R355
}

void passes_a_lambda()
{
    const auto quiet = []() {};

    take_address(quiet);                    //@ R355
}
} // namespace corpus
