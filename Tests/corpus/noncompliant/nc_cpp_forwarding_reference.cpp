/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_forwarding_reference.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 28.6.2 (R474).
********************************************************************************
*/

/*
 * R474 non-compliant — MISRA C++:2023 Rule 28.6.2, a forwarding reference handed on
 * without std::forward, and the verdicts the standard's own example gives, one shape to
 * a function: a forwarding reference named as it stands calls the lvalue overload
 * whatever the caller passed, std::move makes an rvalue of what the caller may still
 * own, std::forward given another parameter's type moves it whatever the caller passed,
 * std::forward on an lvalue reference parameter forwards what is not a forwarding
 * reference, and a generic lambda's auto && is a forwarding reference passed bare.
 * std::forward with the parameter's own type is the compliant form, and std::move on an
 * lvalue reference parameter is outside the guideline. Where one of them moves from an
 * object its caller passed as an lvalue, a reference parameter is left moved from, which
 * is Rule 28.6.3's.
 *
 * The rest: a pack passed on as it stands and in a fold, a member call and a call
 * through a callable taking it, a member template of a class template, the three-
 * argument std::move -- which moves the range, and takes the forwarding reference
 * itself as it stands -- a parameter passed bare twice, and one handed to a function
 * that binds only lvalues. For the last two no std::forward makes the function
 * compliant -- forwarded twice is Rule 28.6.3's, and an rvalue does not bind there --
 * and the guideline leaves the signature to change; they are reported by the letter.
 *
 * C++17 on the Microsoft target delays parsing templates, and a function template
 * nothing instantiates keeps no body to read: there unused() below is not reported, and
 * the same code instantiated is. Other targets parse the template where it is written,
 * and its body is reported as it stands.
 */
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace corpus
{
void take(std::string& text);
void take(std::string&& text);
void take_both(const std::string& first, const std::string& second);

template <typename Item>
void bare(Item&& item)
{
    take(item);   //@ R474
}

template <typename Item>
void forwarded(Item&& item)
{
    take(std::forward<Item>(item));
}

template <typename Item, typename Spare>
void forwarded_as(Item&& item, const Spare& spare)
{
    take(std::forward<Spare>(item));   //@ R474 R475
    static_cast<void>(spare);
}

template <typename Item>
void forwarded_reference(Item& item)
{
    take(std::forward<Item>(item));   //@ R474 R475
}

template <typename Item>
void moved(Item&& item)
{
    take(std::move(item));   //@ R474 R475
}

template <typename Item>
void moved_reference(Item& item)
{
    take(std::move(item));   //@ R475
}

inline void generic_bare()
{
    const auto each = [](auto&& element) { take(element); };   //@ R474
    std::string text;

    each(text);
    each(std::string{});
}

template <typename... Ts>
void spread(Ts&&... ts)
{
    take_both(ts...);   //@ R474
    (take(ts), ...);    //@ R474
}

template <typename T>
void store(std::vector<std::string>& into, T&& t)
{
    into.push_back(t);   //@ R474
}

template <typename F, typename T>
void call(F&& f, T&& t)
{
    std::forward<F>(f)(t);   //@ R474
}

template <typename Key>
struct Table
{
    template <typename U>
    void insert(U&& u)
    {
        take(u);   //@ R474
    }
};

template <typename In, typename Out>
void copy_range(In first, In last, Out&& out)
{
    static_cast<void>(std::move(first, last, out));   //@ R474
}

template <typename T>
void twice(T&& t)
{
    take_both(t, t);   //@ R474 R474
}

template <typename T>
void address(T&& t)
{
    const std::string* where = std::addressof(t);   //@ R474 R302
    static_cast<void>(where);
}

template <typename T>
void unused(T&& t)
{
    take(t);   //@ linux:R474
}

void drive()
{
    std::string                 text;
    std::vector<std::string>    texts;
    std::vector<std::string>    copies(1U);   //@ R352
    Table<std::int32_t>         table;
    std::function<void(std::string&)> sink = [](std::string& s) { take(s); };

    bare(std::string{ "a" });
    bare(text);
    forwarded(std::string{ "b" });
    forwarded(text);
    forwarded_as(std::string{ "c" }, text);
    forwarded_as(text, text);
    forwarded_reference(text);
    moved(std::string{ "d" });
    moved(text);
    moved_reference(text);
    generic_bare();
    spread(text, text);
    store(texts, text);
    call(sink, text);
    table.insert(text);
    copy_range(texts.begin(), texts.end(), copies.begin());
    twice(text);
    address(text);
}
} // namespace corpus
