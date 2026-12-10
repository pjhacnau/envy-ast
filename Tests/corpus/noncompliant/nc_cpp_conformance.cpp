/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_conformance.cpp
* Description: Non-compliant case for MISRA C++:2023 Rules 4.1.1 and 4.1.2 (R310, R311).
********************************************************************************
*/

/*
 * R310 / R311 non-compliant — MISRA C++:2023 Rules 4.1.1 and 4.1.2.
 *
 * 4.1.1: a program shall conform to C++17, and the clause this analyser can
 * answer is the last sentence of its amplification — the use of language
 * extensions is not permitted. An extension ties the code to one toolchain, and
 * although a conforming implementation must document what it adds, that
 * documentation rarely covers every interaction with the rest of the language.
 *
 * 4.1.2: a feature the Standard has deprecated should not be used. The reason is
 * direction of travel rather than present danger — what is deprecated in one
 * revision is liable to be withdrawn in the next, and code using it may then
 * simply stop compiling. A dynamic exception specification is the clearest case:
 * deprecated in C++11 and gone in C++20.
 */
#include <cstdint>

namespace corpus
{
// An attribute the compiler defines rather than the Standard. Microsoft's spelling of
// one is in nc_cpp_conformance_microsoft.cpp: other targets reject it.
__attribute__((noinline)) void vendor_attribute();          //@ R310

std::int32_t statement_expression(std::int32_t given)
{
    // '({ ... })' is a GNU extension outright.
    return ({ given + 1; });                                //@ R310
}

std::int32_t compiler_builtin(std::int32_t given)
{
    return __builtin_abs(given);                            //@ R310
}

struct WithFlexibleTail
{
    std::int32_t count;
    std::int32_t tail[0];                                   //@ R310
};

// 'throw()' means noexcept and says it in a spelling the language has withdrawn.
void old_exception_specification() throw();                 //@ R311
} // namespace corpus
