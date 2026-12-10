/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_casts.cpp
* Description: Non-compliant C++ case: casts.
********************************************************************************
*/

/*
 * R361 / R362 / R363 / R364 / R365 / R366 non-compliant — MISRA C++:2023 Rules
 * 8.2.3, 8.2.4, 8.2.5, 8.2.6, 8.2.7 and 8.2.8. A cast that strips const or
 * volatile from what it reaches, through a pointer and through a reference; casts
 * that cross between a pointer to function and another type; an integer, an
 * enumeration and a pointer to void cast to an object pointer; pointers cast to
 * integers, with and without the type the required rule names. Every
 * reinterpret_cast that matches neither of Rule 8.2.5's two exceptions is
 * reported by that rule as well, which is why R363 appears throughout.
 *
 * Note the pair at the bottom: a cast to std::uintptr_t satisfies Rule 8.2.8 and
 * is still reported by Rule 8.2.7, which advises against the conversion at all.
 * Only the second of the two is silent there. The first casts to std::int64_t, which
 * holds a pointer on every 64-bit target -- Rule 8.2.5's second exception -- and is not
 * named as Rule 8.2.8 requires. A cast to an integer too narrow to hold the pointer is
 * an error everywhere but in Microsoft's compatibility mode, and is in
 * nc_cpp_casts_microsoft.cpp.
 */
#include <cstdint>

namespace corpus
{
enum class Colour : std::uint8_t
{
    red = 1
};

std::int32_t* drops_const(const std::int32_t* p)
{
    return const_cast<std::int32_t*>(p);    //@ R361
}

std::int32_t& drops_const_reference(const std::int32_t& r)
{
    return const_cast<std::int32_t&>(r);    //@ R361
}

std::int32_t* drops_volatile(volatile std::int32_t* p)
{
    return const_cast<std::int32_t*>(p);    //@ R361
}

using Handler = void (*)();

void* function_to_object(Handler h)
{
    return reinterpret_cast<void*>(h);      //@ R362
}

Handler object_to_function(void* p)
{
    // 8.2.6 excludes a pointer-to-function destination by amplification, so
    // only 8.2.4 and 8.2.5 report here.
    return reinterpret_cast<Handler>(p);    //@ R362 R363
}

std::int32_t* from_integer(std::uintptr_t address)
{
    return reinterpret_cast<std::int32_t*>(address);    //@ R364 R363
}

std::int32_t* from_enumeration()
{
    return reinterpret_cast<std::int32_t*>(Colour::red);        //@ R364 R363
}

std::int32_t* from_void(void* p)
{
    return static_cast<std::int32_t*>(p);   //@ R364
}

std::int64_t as_other_integer(std::int32_t* p)  //@ R392
{
    return reinterpret_cast<std::int64_t>(p);   //@ R365 R366
}

std::uintptr_t as_wide_integer(std::int32_t* p)  //@ R392
{
    return reinterpret_cast<std::uintptr_t>(p);     //@ R365
}

} // namespace corpus