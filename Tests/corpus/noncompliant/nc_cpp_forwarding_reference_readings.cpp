/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_forwarding_reference_readings.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 28.6.2 (R474).
********************************************************************************
*/

//@std c++20
/*
 * R474 non-compliant — MISRA C++:2023 Rule 28.6.2, and the shapes passed over by a
 * reading the user may reverse. Each unmarked line below is one, and moves to a marker
 * if its reading is reversed; none of them belongs among the compliant fixtures, which
 * hold only what the guideline's letter allows.
 *
 *   constructions      an object initialized from a forwarding reference: a template
 *                      cannot say whether a constructor -- a function -- runs;
 *   static_cast<T &&>  std::forward written out, which Rule 28.6.3 treats as the same;
 *   operators          an overloaded operator is a call, but which a template's
 *                      operator expression is depends on what lookup found;
 *   captures           a lambda's use of a forwarding reference it captured;
 *   T &&, decltype(t) &&
 *                      given to std::forward, they collapse to what T and decltype(t)
 *                      say;
 *   'auto &&' variables
 *                      std::forward<decltype(e)>( e) -- decltype written directly or
 *                      through an alias -- on an 'auto &&' variable, a range-for's
 *                      element or a binding of a structured binding declared 'auto &&',
 *                      which bind the way a forwarding reference parameter does, where
 *                      the guideline's term names parameters. Given any other type, or
 *                      on a binding declared by value, std::forward is reported.
 *
 * The two marked lines are what the same functions report, so that nothing here can
 * pass because nothing was read.
 */
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace corpus
{
void take(std::string& text);
void take(std::string&& text);

struct Box
{
    std::string text;
};

struct Wrap
{
    explicit Wrap(const std::string& from) : text(from)
    {
    }

    std::string text;
};

template <typename T>
struct Keeper
{
    std::string kept;

    template <typename U>
    explicit Keeper(U&& u) : kept(u)
    {
    }
};

template <typename T>
std::string constructions(T&& t)
{
    const Box  boxed{ t };
    const Wrap wrapped(t);
    Wrap*      made = new Wrap(t);   //@ R456
    std::string copy = boxed.text + wrapped.text + made->text;

    delete made;   //@ R456

    return copy;
}

template <typename T>
void spelled_out(T&& t)
{
    take(static_cast<T&&>(t));
}

template <typename T>
bool operators(T&& t, const std::string& other)
{
    return t == other;
}

template <typename T>
void captures(T&& t)
{
    const auto by_reference = [&t]() { take(t); };

    by_reference();
}

template <typename T>
void collapsed(T&& t)
{
    take(std::forward<T&&>(t));
}

inline void collapsed_lambda()
{
    const auto each = [](auto&& x) { take(std::forward<decltype(x)&&>(x)); };
    std::string text;

    each(text);
}

inline void elements(std::vector<std::pair<std::string, std::string>>& range)
{
    for (auto&& element : range)
    {
        take(std::forward<decltype(element)>(element).first);
    }

    auto&& [first, second] = range[0U];   //@ R352
    take(std::forward<decltype(first)>(first));
    static_cast<void>(second);

    auto&& last = range[0U];   //@ R352
    using Last  = decltype(last);
    take(std::forward<Last>(last).second);
}

template <typename T>
void read(T&& t)
{
    take(t);   //@ R474
}

inline void drive()
{
    std::string                                       text;
    std::vector<std::pair<std::string, std::string>> pairs(1U);   //@ R352
    const Keeper<std::int8_t>                         keeper(text);

    static_cast<void>(constructions(text));
    spelled_out(text);
    static_cast<void>(operators(text, text));
    captures(text);
    collapsed(text);
    collapsed_lambda();
    elements(pairs);
    read(text);
    static_cast<void>(keeper);
}
} // namespace corpus
