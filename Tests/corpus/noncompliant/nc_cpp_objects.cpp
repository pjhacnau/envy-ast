/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_objects.cpp
* Description: Non-compliant C++ case: objects.
********************************************************************************
*/

/*
 * R339 / R340 / R353 / R391 / R399 / R414 / R419 non-compliant — MISRA C++:2023
 * Rules 6.7.1, 6.7.2, 7.11.1, 10.0.1, 11.3.1, 14.1.1 and 15.1.3. A local that
 * survives between calls; variables at namespace scope and a static data member,
 * which anything that can see them may change; the null pointer constant written
 * as an integer; several declarators sharing one declaration; variables of array
 * type, whose length is not part of what gets passed on; a class mixing public
 * and private data; and a converting constructor and a conversion operator that
 * the compiler may apply without being asked.
 */
#include <cstddef>
#include <cstdint>

namespace corpus
{
std::int32_t call_count = 0;                //@ R340
std::uint32_t error_mask = 0U;              //@ R340

std::int32_t buffer[16];                    //@ R340 R399

std::int32_t next_id()
{
    static std::int32_t counter = 0;        //@ R339
    ++counter;
    return counter;
}

std::int32_t* find_nothing()
{
    return 0;                               //@ R353
}

bool is_null(const std::int32_t* p)
{
    return p == NULL;                       //@ R353
}

void several()
{
    std::int32_t first = 0, second = 0;     //@ R391
    std::int32_t third = 1, fourth = 2, fifth = 3;      //@ R391

    call_count = first + second + third + fourth + fifth;
}

void local_array()
{
    std::int32_t samples[4] = { 0, 0, 0, 0 };   //@ R399
    error_mask               = static_cast<std::uint32_t>(samples[0]);
}

class Mixed                                 //@ R414
{
public:
    std::int32_t visible = 0;

private:
    std::int32_t hidden = 0;
};

class Converts
{
public:
    Converts(std::int32_t value) : held(value)      //@ R419
    {
    }

    operator std::int32_t() const           //@ R419
    {
        return held;
    }

    static std::int32_t instances;          //@ R340

private:
    std::int32_t held;
};

} // namespace corpus