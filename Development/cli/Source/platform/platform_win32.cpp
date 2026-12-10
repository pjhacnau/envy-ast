/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: platform_win32.cpp
* Description: The Windows implementation of platform.hpp.
*
* Comment: The only file in the project allowed to include <windows.h>, and one
*          of the only ones allowed a '#ifdef _WIN32' — which it does not need,
*          because CMake compiles this file only on Windows.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "platform.hpp"

#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <io.h>

#include <functional>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace envy_ast
{
    std::filesystem::path executable_path()
    {
        /*
         *   GetModuleFileNameW truncates rather than failing when the buffer is
         *   too small, and on the ANSI path it would also mangle a non-ASCII
         *   install directory. Both are why this grows a wide buffer until the
         *   call fits: a truncated path is not an error the caller can see, and
         *   it would send every shipped-file lookup somewhere plausible and
         *   wrong.
         */
        std::vector<wchar_t> buffer(MAX_PATH);

        for (;;)
        {
            const DWORD written =
                GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));

            if (written == 0U)
            {
                return std::filesystem::path();
            }

            if (written < buffer.size())
            {
                return std::filesystem::path(std::wstring(buffer.data(), written));
            }

            if (buffer.size() >= 32768U)
            {
                // The Windows path limit; a longer answer is not coming.
                return std::filesystem::path();
            }

            buffer.resize(buffer.size() * 2U);
        }
    }

    namespace
    {
        /*
         *   The __try block itself, kept in a function of its own.
         *
         *   MSVC refuses to compile a __try in any function that also needs C++
         *   unwinding, so the structured-exception frame and the C++ objects have
         *   to live apart. Calling std::function through a raw pointer here is
         *   what keeps this function free of anything requiring a destructor.
         */
        bool guarded_call(const std::function<void()>* work, uint32_t* fault)
        {
            __try
            {
                (*work)();
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                *fault = static_cast<uint32_t>(GetExceptionCode());
                return false;
            }
        }
    } // namespace

    bool run_guarded(const std::function<void()>& work, uint32_t& fault)
    {
        fault = 0U;

        return guarded_call(&work, &fault);
    }

    bool local_date(uint32_t& year, uint32_t& month, uint32_t& day)
    {
        year  = 0U;
        month = 0U;
        day   = 0U;

        const std::time_t now = std::time(nullptr);
        std::tm           local{};

        if ((now == static_cast<std::time_t>(-1)) || (localtime_s(&local, &now) != 0))
        {
            return false;
        }

        year  = static_cast<uint32_t>(local.tm_year + 1900);
        month = static_cast<uint32_t>(local.tm_mon + 1);
        day   = static_cast<uint32_t>(local.tm_mday);

        return true;
    }

    bool process_code_page_is_utf8()
    {
        /*
         *   GetACP is the code page argv was converted into and the one MSVC's
         *   std::filesystem::path(std::string) reads: UTF-8 when the manifest's
         *   activeCodePage was honoured, the machine's legacy one when it was not.
         *   Nothing narrower is asked. A first cut looked only for non-ASCII in
         *   the wide command line, and missed the ordinary case -- ASCII
         *   arguments, a Cyrillic working directory -- while firing on the
         *   installation path in argv[0].
         */
        return GetACP() == CP_UTF8;
    }

    std::filesystem::path::string_type name_key(const std::filesystem::path& path)
    {
        /*
         *   NTFS compares names ordinally after its own upper-casing, with no
         *   locale; the invariant locale's upper-casing is the mapping
         *   CompareStringOrdinal documents for that comparison, so two spellings
         *   the filesystem calls one name fold to one key. A name the mapping
         *   cannot take is kept as it is spelt.
         */
        const std::wstring& native = path.native();

        if (native.empty() || (native.size() > static_cast<std::size_t>(INT32_MAX)))
        {
            return native;
        }

        const int length = static_cast<int>(native.size());
        const int needed =
            ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, native.c_str(), length,
                            nullptr, 0, nullptr, nullptr, 0);

        if (needed <= 0)
        {
            return native;
        }

        std::wstring folded(static_cast<std::size_t>(needed), L'\0');

        if (::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, native.c_str(), length,
                            folded.data(), needed, nullptr, nullptr, 0) != needed)
        {
            return native;
        }

        return folded;
    }

    void restore_text_stdout()
    {
        /*
         *   LLVM's own stream on stdout calls _setmode( _fileno( stdout ), _O_BINARY)
         *   when it is constructed (sys::ChangeStdoutMode), and the C runtime then
         *   writes every line feed of every later write as it stands. The C runtime
         *   translates at the write to the descriptor, so what std::cout still holds
         *   is written with CR LF once the mode is text again, and nothing is flushed
         *   here. A process given no stdout has no descriptor for it: left alone.
         */
        const int descriptor = _fileno(stdout);

        if (descriptor >= 0)
        {
            static_cast<void>(_setmode(descriptor, _O_TEXT));
        }
    }
} // namespace envy_ast
