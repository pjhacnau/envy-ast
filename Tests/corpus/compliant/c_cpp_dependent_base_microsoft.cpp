/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_cpp_dependent_base_microsoft.cpp
* Description: Compliant case for MISRA C++:2023 Rule 6.4.3 (R336).
********************************************************************************
*/

/*
 * R336 compliant — MISRA C++:2023 Rule 6.4.3 and the Microsoft extension. Nothing of
 * these names is declared outside the classes, so where each template is defined
 * ordinary lookup finds nothing at all; on the Microsoft target, the one this fixture is
 * compiled for, the compiler then searches the dependent base once it is instantiated
 * and binds the name there -- which is what a class whose base is not dependent would
 * have done, so no name here is found outside its class. A factory's instance() and a
 * call given a dependent argument are bound to the base's static member functions, and
 * a static data member, an enumerator, a member typedef and a static member called with
 * nothing are bound to the base's as well. Standard C++ rejects every one of them;
 * whether a language extension may be used is another guideline's question.
 */
//@only-on windows -- the lookup is Microsoft's; other targets reject the file
#include <cstdint>

namespace corpus
{
template <typename T>
struct OnceOnly
{
    static T instance()
    {
        return T{};
    }

    static std::int32_t bumped(std::int32_t n)
    {
        return n + 1;
    }
};

template <typename T>
struct Settings : OnceOnly<T>
{
    static T get()
    {
        return instance();
    }

    static std::int32_t next(const T& value)
    {
        return bumped(static_cast<std::int32_t>(sizeof(value)));
    }
};

struct Options
{
    std::int32_t level;
};

template <typename T>
struct Store
{
    using Item = T;

    static std::int32_t measured(const T& value)
    {
        return static_cast<std::int32_t>(sizeof(value));
    }

    static std::int32_t start()
    {
        return 1;
    }

    static T blank()
    {
        return T{};
    }

    static const std::int32_t capacity = 3;

    enum : std::uint8_t
    {
        first_slot = 1U
    };
};

template <typename T>
struct Shelf : Store<T>
{
    std::int32_t total(const T& value) const
    {
        return start() + capacity + static_cast<std::int32_t>(first_slot) + measured(value);
    }

    T fresh() const
    {
        const Item item = blank();

        return item;
    }
};

std::int32_t use()
{
    const Options             options = Settings<Options>::get();
    const Shelf<std::int32_t> shelf{};

    return options.level + Settings<Options>::next(options) + shelf.total(2) + shelf.fresh();
}
} // namespace corpus
