/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_conformance_microsoft.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 4.1.1 (R310).
********************************************************************************
*/

/*
 * R310 non-compliant — MISRA C++:2023 Rule 4.1.1, a language extension in Microsoft's
 * spelling: an attribute written with __declspec, which other targets reject unless
 * asked to accept it. The GNU spelling, and the rest of the rule, are in
 * nc_cpp_conformance.cpp.
 */
//@only-on windows -- __declspec

namespace corpus
{
// An attribute the compiler defines rather than the Standard.
__declspec(noinline) void vendor_attribute();               //@ R310
} // namespace corpus
