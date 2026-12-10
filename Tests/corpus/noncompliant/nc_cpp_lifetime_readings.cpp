/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_lifetime_readings.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 6.8.1 (R341).
********************************************************************************
*/

// R341 (C++ 6.8.1): the shapes the detector passes over, unmarked, beside one shape it
// reports. Each unmarked line reaches an object outside its lifetime on at least one
// execution, and each is left alone for a reason:
//
//   - a pointer copied before the end, used through the copy (aliases are not followed);
//   - a raw pointer taken from a smart pointer that is then reset (an end inside a call);
//   - an object a variable names, destroyed and reached, where its address is taken
//     anywhere in the function -- here by the placement new that follows -- since code the
//     rule cannot see could then create it again;
//   - a loan taken on one path only, or inside a loop, or from two sources at once, or
//     bound to one of two objects by a conditional;
//   - a loan the use may be reached without: a goto from before the loan to a label
//     after it, a goto past the write that gives the pointer another value, a case label
//     between the loan and the use;
//   - a reference or a pointer whose value comes from two sources, whichever it is bound
//     to: std::max over a variable and a temporary, an annotated function given a
//     parameter and a temporary, a conditional of a view and a temporary, a returned
//     std::max over a parameter and a temporary, and a pointer one of two objects is
//     chosen for and returned;
//   - an array that decays, and a pointer kept in a member (the analysis follows neither);
//   - a union written on one path and read after;
//   - a union read through a character type, whose answer waits on a decision;
//   - a destructor called by name and then run again at the end of the scope;
//   - a container cleared while a pointer into it is kept, which the detector does not ask.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace corpus
{
    struct Plain
    {
        std::int32_t value = 0;
    };

    union Bytes //@ R407
    {
        std::uint32_t word;
        std::uint8_t  bytes[4];
    };

    union Word //@ R407
    {
        std::int32_t  whole;
        std::uint16_t halves[2];
    };

    std::int32_t g_value = 0; //@ R340

    void sink(std::int32_t value);

    void sink_char(char value);

    void reported_beside_the_readings(Plain* object)
    {
        delete object;     //@ R456
        object->value = 1; //@ R341
    }

    void through_a_copy(Plain* object)
    {
        Plain* copy = object;

        delete object; //@ R456
        copy->value = 1;
    }

    void smart_pointer_reset(std::unique_ptr<Plain>& owner)
    {
        Plain* raw = owner.get();

        owner.reset();
        raw->value = 1;
    }

    void destroyed_then_created_after_the_access()
    {
        Plain local;

        local.~Plain();
        local.value = 1;
        ::new (&local) Plain{}; //@ R457
    }

    void loan_on_one_path(bool chosen)
    {
        std::int32_t* pointer = &g_value;

        {
            std::int32_t local = 1;

            if (chosen)
            {
                pointer = &local; //@ R343
            }
        }

        *pointer = 2;
    }

    void scope_entered_on_one_path(bool chosen)
    {
        std::int32_t* pointer = &g_value;

        if (chosen)
        {
            std::int32_t local = 1;

            pointer = &local; //@ R343
        }

        *pointer = 2;
    }

    void scope_of_a_case_left_by_falling_through(std::int32_t step)
    {
        std::int32_t* pointer = &g_value;

        switch (step)
        {
        case 1: //@ R383
        {
            std::int32_t local = 1;

            pointer = &local; //@ R343
        }
        default:
        {
            sink(0);
            break;
        }
        }

        *pointer = 2;
    }

    void loan_in_an_else(bool chosen)
    {
        std::int32_t* pointer = &g_value;

        if (chosen)
        {
            sink(0);
        }
        else
        {
            std::int32_t local = 1;

            pointer = &local; //@ R343
        }

        *pointer = 2;
    }

    void view_of_a_string_on_one_path(bool chosen)
    {
        std::string_view view = "literal";

        if (chosen)
        {
            std::string text = "abc";

            view = text;
        }

        sink_char(view.front());
    }

    void loan_in_a_loop()
    {
        std::int32_t* pointer = &g_value;

        for (std::int32_t index = 0; index < 3; ++index)
        {
            std::int32_t local = index;

            sink(*pointer);
            pointer = &local; //@ R343
        }
    }

    void loan_jumped_past(bool chosen)
    {
        std::int32_t* pointer = &g_value;

        if (chosen)
        {
            goto inside; //@ R386 R387
        }

        // Declared without a value, so that the jump into its scope is one the language
        // permits: past an initialiser it is an error everywhere but in Microsoft's
        // compatibility mode.
        {
            std::int32_t local; //@ R401

            local   = 1;
            pointer = &local; //@ R343

        inside:
            sink(0);
        }

        *pointer = 1;
    }

    void write_jumped_past(bool chosen)
    {
        std::int32_t* pointer = &g_value;

        {
            std::int32_t local = 1;

            pointer = &local; //@ R302 R343

            if (chosen)
            {
                goto done; //@ R386
            }

            pointer = &g_value;
        }

    done:
        *pointer = 2;
    }

    void case_label_between_the_loan_and_the_use(std::int32_t step)
    {
        std::int32_t* pointer = &g_value;

        switch (step)
        {
        case 0: //@ R383
            sink(0);

            {
                std::int32_t local = 1;

                pointer = &local; //@ R343
            }
        case 1:
            *pointer = 2;
            break;
        default:
            break;
        }
    }

    void loan_from_two_sources()
    {
        const std::int32_t* pointer = &g_value;

        {
            const std::int32_t first  = 1;
            const std::int32_t second = 2;

            pointer = &std::max(first, second); //@ R302
        }

        sink(*pointer);
    }

    void array_that_decays()
    {
        std::int32_t* pointer = &g_value;

        {
            std::int32_t local[4] = {}; //@ R399

            pointer = local; //@ R302 R343
        }

        pointer[1] = 3;
    }

    void union_written_on_one_path(bool chosen)
    {
        Word word;

        word.whole = 1;

        if (chosen)
        {
            word.halves[0] = 2U;
        }

        sink(word.halves[0]); //@ R352
    }

    std::uint8_t union_read_as_bytes()
    {
        Bytes value;

        value.word = 0x01020304U;

        return value.bytes[0];
    }

    void destructor_run_twice()
    {
        Plain local;

        local.~Plain();
    }

    void cleared_while_pointed_into()
    {
        std::vector<std::int32_t> numbers{ 1, 2 };
        const std::int32_t*       first = &numbers.front();

        numbers.clear();
        sink(*first);
    }

    std::string make_text();

    const std::string& pick(const std::string& first [[clang::lifetimebound]],
                            const std::string& second [[clang::lifetimebound]]);

    void larger_of_a_variable_and_a_temporary(std::int32_t given)
    {
        const std::int32_t& larger = std::max(given, 2);

        sink(larger);
    }

    void annotated_function_given_two_sources(const std::string& kept)
    {
        const std::string& chosen = pick(kept, make_text());

        sink_char(chosen.front());
    }

    void conditional_of_a_view_and_a_temporary(bool chosen, std::string_view given)
    {
        std::string_view view = chosen ? given : std::string_view(make_text()); //@ R360

        sink_char(view.front());
    }

    const std::int32_t& larger_returned(const std::int32_t& given)
    {
        return std::max(given, 2);
    }

    std::int32_t* one_of_two_objects_returned(bool chosen)
    {
        std::int32_t  local   = 1;
        std::int32_t* pointer = chosen ? &local : &g_value;

        return pointer;
    }

    void smaller_of_a_local_and_a_global_kept()
    {
        const std::int32_t* pointer = &g_value;

        {
            const std::int32_t local = 1;

            pointer = &std::min(local, g_value); //@ R302
        }

        sink(*pointer);
    }
} // namespace corpus
