/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: platform_linux.cpp
* Description: The Linux implementation of platform.hpp.
*
* Comment: CMake compiles this file on Linux only, as it compiles
*          platform_win32.cpp on Windows only; neither carries a conditional on
*          the system. Another system is another file beside these two.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 09.12.2026    Peter Howard         Draft                    #1
* 09.12.2026    Iaroslav Zaikin      Linux alone, without
*                                    the macOS branches
********************************************************************************
*/

#include "platform.hpp"

#include <csignal>
#include <ctime>
#include <setjmp.h> /* sigsetjmp / siglongjmp: POSIX, not in <csetjmp> */
#include <signal.h> /* sigaction / sigaltstack */
#include <time.h>   /* localtime_r */
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

namespace envy_ast
{
    std::filesystem::path executable_path()
    {
        /*
         *   readlink truncates rather than failing when the buffer is too small,
         *   so the buffer grows until the answer fits, as GetModuleFileNameW's
         *   does on Windows and for the same reason.
         */
        std::vector<char> buffer(4096U);

        for (;;)
        {
            const ssize_t written = ::readlink("/proc/self/exe", buffer.data(), buffer.size());

            if (written < 0)
            {
                return std::filesystem::path();
            }

            if (static_cast<std::size_t>(written) < buffer.size())
            {
                return std::filesystem::path(
                    std::string(buffer.data(), static_cast<std::size_t>(written)));
            }

            if (buffer.size() >= (1U << 20U))
            {
                return std::filesystem::path();
            }

            buffer.resize(buffer.size() * 2U);
        }
    }

    namespace
    {
        // Each thread runs its own units, so each has its own recovery point.
        thread_local sigjmp_buf* t_recovery = nullptr;
        thread_local int         t_signal   = 0;

        void fault_handler(int signal_number)
        {
            if (t_recovery == nullptr)
            {
                // Not inside run_guarded: restore the default action and re-raise.
                std::signal(signal_number, SIG_DFL);
                std::raise(signal_number);

                return;
            }

            t_signal = signal_number;
            siglongjmp(*t_recovery, 1);
        }

        struct AltStack
        {
            std::unique_ptr<char[]> memory;
            stack_t                 stack{};

            AltStack()
            {
                constexpr std::size_t size = 1U << 16U;

                memory         = std::make_unique<char[]>(size);
                stack.ss_sp    = memory.get();
                stack.ss_size  = size;
                stack.ss_flags = 0;

                if (sigaltstack(&stack, nullptr) != 0)
                {
                    memory.reset();
                }
            }

            ~AltStack()
            {
                stack_t disable{};

                disable.ss_flags = SS_DISABLE;
                sigaltstack(&disable, nullptr);
            }
        };

        void install_handlers()
        {
            static const bool installed = []
            {
                struct sigaction action{};

                action.sa_handler = fault_handler;
                sigemptyset(&action.sa_mask);
                action.sa_flags = SA_ONSTACK | SA_NODEFER;

                for (const int number : { SIGSEGV, SIGBUS, SIGFPE, SIGILL })
                {
                    sigaction(number, &action, nullptr);
                }

                return true;
            }();

            static_cast<void>(installed);
        }
    } // namespace

    bool run_guarded(const std::function<void()>& work, uint32_t& fault)
    {
        fault = 0U;

        install_handlers();

        thread_local AltStack alt_stack;

        static_cast<void>(alt_stack);

        sigjmp_buf  recovery;
        sigjmp_buf* previous = t_recovery;

        if (sigsetjmp(recovery, 1) != 0)
        {
            /* The platform fault code here is the signal's number (SIGSEGV is
               11), where Windows reports its exception code. */
            t_recovery = previous;
            fault      = static_cast<uint32_t>(t_signal);

            return false;
        }

        t_recovery = &recovery;

        work();

        t_recovery = previous;

        return true;
    }

    bool local_date(uint32_t& year, uint32_t& month, uint32_t& day)
    {
        year  = 0U;
        month = 0U;
        day   = 0U;

        const std::time_t now = std::time(nullptr);
        std::tm           local{};

        if ((now == static_cast<std::time_t>(-1)) || (localtime_r(&now, &local) == nullptr))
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
        // Narrow strings are bytes here and paths are passed through unchanged.
        return true;
    }

    std::filesystem::path::string_type name_key(const std::filesystem::path& path)
    {
        // Case-sensitive filesystems: two spellings are two names.
        return path.native();
    }

    void restore_text_stdout()
    {
        // No line-end translation to undo.
    }
} // namespace envy_ast
