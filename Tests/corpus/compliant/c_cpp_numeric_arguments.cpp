/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_cpp_numeric_arguments.cpp
* Description: Compliant case for MISRA C++:2023 Rule 7.0.6 (R352).
********************************************************************************
*/

/*
 * R352 (C++ 7.0.6) compliant: arguments the rule permits.
 *
 * The standard's own compliant shapes, written afresh: a call through a pointer to
 * function, which is overload-independent, given an int constant for a 64-bit
 * parameter; a qualified member call whose every overload callable with two arguments
 * takes a std::size_t first -- a deleted one is not callable -- given a constant it can
 * hold; the same in a class template's specialization, whose parameter type is the
 * template's argument and no parameter of a function template; and a constructor
 * callable with one numeric argument in a class with no other, given a narrower value of
 * its signedness -- the exception -- directly and inside a call.
 *
 * Then: an argument of exactly its parameter's type; a narrow sum, which is int already;
 * a name widened where the call is overload-independent -- a lambda, a std::function, a
 * qualified member call and a qualified static one; the exception for a class template's
 * constructor and an inherited one (the fidelity review's amendment 1); and parameters
 * taken by reference, which the definition leaves out of the rule (R352-D5).
 *
 * And bit-fields, each read as the smallest type of its signedness that holds it: the
 * standard's two-bit field passed to an extensible call whose one parameter is that
 * smallest type; and a field declared 'unsigned long' or 'long' of 32 bits or of 31,
 * which on Windows ties with 'unsigned int' and 'int' for the smallest type and is
 * read as the type it was declared with, so that passing it to a parameter of that type
 * converts nothing. On x86-64 Linux a long is 64 bits, nothing ties, the fields are read
 * as 'unsigned int' and 'int', and each is widened to a parameter of an extensible call.
 */
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace corpus
{
    void far_value(std::int64_t value);

    struct Setter
    {
        void set(std::int16_t value);
        void set(std::size_t index, std::int32_t value);
        void set(std::size_t index, const std::string& value);
        void set(std::int32_t index, double value) = delete;
    };

    template<typename T>
    struct Keyed
    {
        void put(T index, std::int32_t value);
        void put(T index, const std::string& value);
    };

    struct Wrapped
    {
        explicit Wrapped(std::int32_t value);
        Wrapped(std::int32_t first, std::int32_t second);
    };

    template<typename T>
    struct Boxed
    {
        explicit Boxed(T value);
    };

    struct Base
    {
        explicit Base(std::int64_t value);
    };

    struct Derived : Base //@ R415
    {
        using Base::Base;
    };

    struct Store
    {
        void         put(std::int64_t value);
        static void  shared(std::int64_t value);
    };

    void takes_wrapped(Wrapped value);
    void takes_int(std::int32_t value);

    struct Flags
    {
        std::uint32_t two : 2;           //@ R404
        unsigned long full : 32;         //@ R346 R404
        long          signed_full : 32;  //@ R346 R404
        unsigned long part : 31;         //@ R346 R404
    };

    void take_byte(std::uint8_t value);
    void take_unsigned_long(unsigned long value); //@ R346
    void take_long(long value);                   //@ R346

    void fields(const Flags& flags)
    {
        take_byte(flags.two);
        take_unsigned_long(flags.full);         //@ linux:R352
        take_long(flags.signed_full);           //@ linux:R352
        take_unsigned_long(flags.part);         //@ linux:R352
    }

    void arguments(Setter& setter, Keyed<std::uint64_t>& keyed, Store& store, std::int16_t s16,
                   std::int32_t s32, std::vector<std::int32_t>& values,
                   const std::function<void(std::int64_t)>& sink)
    {
        void (*pointer)(std::int64_t) = &far_value;
        const auto take = [](std::int64_t value) { static_cast<void>(value); };

        pointer(2);
        setter.set(42U, 1);
        keyed.put(42U, 1);
        takes_wrapped(Wrapped{ s16 });
        const Wrapped wrapped{ s16 };
        const Boxed<std::int64_t> boxed(s32);
        const Derived derived{ s32 };

        takes_int(s32);
        takes_int(s16 + s16);
        take(s32);
        sink(s32);
        store.put(s32);
        Store::shared(s32);

        const std::int32_t larger = std::max(s32, values.front());
        values.push_back(larger);

        static_cast<void>(wrapped);
        static_cast<void>(boxed);
        static_cast<void>(derived);
    }
} // namespace corpus
