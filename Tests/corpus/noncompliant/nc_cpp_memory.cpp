/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_memory.cpp
* Description: Non-compliant C++ case: memory.
********************************************************************************
*/

/*
 * R456 / R457 / R459 / R465 / R466 / R467 / R468 / R476 non-compliant — MISRA
 * C++:2023 Rules 21.6.2, 21.6.3, 21.6.5, 23.11.1, 24.5.1, 24.5.2, 25.5.1 and
 * 28.6.4. Memory allocated and released by hand; a placement new, which hands the
 * object model storage it cannot reason about; a delete through a pointer to an
 * incomplete class; a smart pointer adopting a raw pointer after the fact; the
 * character-handling functions whose argument has a precondition nothing checks;
 * the block copy and compare functions; the function that sets the global locale;
 * and algorithm results dropped, which leaves the container exactly as it was.
 */
#include <algorithm>
#include <clocale>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

namespace corpus
{
class Opaque;

void deletes_incomplete(Opaque* p)
{
    delete p;                               //@ R459 R456
}

std::int32_t* allocate_by_hand()
{
    return new std::int32_t(0);             //@ R456
}

void release_by_hand(std::int32_t* p)
{
    delete p;                               //@ R456
}

void constructs_in_place(void* storage)
{
    static_cast<void>(new (storage) std::int32_t(0));    //@ R457
}

std::unique_ptr<std::int32_t> adopts_raw()
{
    return std::unique_ptr<std::int32_t>(new std::int32_t(1));   //@ R456 R465
}

bool is_a_digit(char c)
{
    return std::isdigit(c) != 0;            //@ R466 R349
}

char lowered(char c)
{
    return static_cast<char>(std::tolower(c));      //@ R466 R349 R349
}

void copy_block(void* to, const void* from, std::size_t n)
{
    static_cast<void>(std::memcpy(to, from, n));    //@ R467
}

std::int32_t compare_block(const void* a, const void* b, std::size_t n)
{
    return std::memcmp(a, b, n);            //@ R467
}

void set_the_locale()
{
    static_cast<void>(std::setlocale(0, "C"));      //@ R468
}

void drops_results(std::vector<std::int32_t>& values)
{
    std::remove(values.begin(), values.end(), 0);   //@ R476 R303
    static_cast<void>(values.empty());              //@ R476
}

} // namespace corpus