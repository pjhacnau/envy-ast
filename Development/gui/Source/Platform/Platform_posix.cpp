/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Platform_posix.cpp
* Description: The POSIX (Linux, macOS) implementation of Platform.hpp.
*
* Comment: CMake compiles this file everywhere but Windows. Native dialogs are
*          delegated to zenity or kdialog when one is installed, and the system
*          opener is xdg-open (open on macOS); nothing is linked for them.
********************************************************************************
*/

#include "Platform.hpp"

/* Rewritten by a step of every build; this is the one file that includes it. */
#include <BuildStamp.hpp>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace envy_ast::ui
{
    namespace
    {
        bool is_file(const std::filesystem::path& path)
        {
            std::error_code error;
            const bool      found = std::filesystem::is_regular_file(path, error);

            return found && !error;
        }

        std::filesystem::path module_path()
        {
#if defined(__APPLE__)
            uint32_t size = 0U;

            _NSGetExecutablePath(nullptr, &size);

            std::vector<char> buffer(size + 1U);

            if (_NSGetExecutablePath(buffer.data(), &size) != 0)
            {
                return std::filesystem::path();
            }

            std::error_code error;
            const auto      resolved = std::filesystem::canonical(buffer.data(), error);

            return error ? std::filesystem::path(buffer.data()) : resolved;
#else
            std::error_code error;
            const auto      resolved = std::filesystem::read_symlink("/proc/self/exe", error);

            return error ? std::filesystem::path() : resolved;
#endif
        }

        bool on_path(const char* program)
        {
            const char* const path = std::getenv("PATH");

            if (path == nullptr)
            {
                return false;
            }

            const std::string all = path;
            std::size_t       from = 0U;

            while (from <= all.size())
            {
                std::size_t to = all.find(':', from);

                if (to == std::string::npos)
                {
                    to = all.size();
                }

                const std::filesystem::path candidate =
                    std::filesystem::path(all.substr(from, to - from)) / program;

                if (::access(candidate.c_str(), X_OK) == 0)
                {
                    return true;
                }

                from = to + 1U;
            }

            return false;
        }

        /* Run a program to completion and return what it wrote to standard output;
           standard error and input go nowhere. */
        bool run_capture(const std::vector<std::string>& command, std::string& output,
                         int& status)
        {
            int pipes[2];

            if (::pipe(pipes) != 0)
            {
                return false;
            }

            std::vector<char*> argv;

            for (const std::string& part : command)
            {
                argv.push_back(const_cast<char*>(part.c_str()));
            }

            argv.push_back(nullptr);

            const pid_t child = ::fork();

            if (child < 0)
            {
                ::close(pipes[0]);
                ::close(pipes[1]);

                return false;
            }

            if (child == 0)
            {
                const int null = ::open("/dev/null", O_RDWR);

                ::dup2(pipes[1], STDOUT_FILENO);
                ::dup2(null, STDERR_FILENO);
                ::dup2(null, STDIN_FILENO);
                ::close(pipes[0]);
                ::close(pipes[1]);
                ::execvp(argv[0], argv.data());
                ::_exit(127);
            }

            ::close(pipes[1]);

            std::array<char, 4096> buffer{};
            ssize_t                got = 0;

            while ((got = ::read(pipes[0], buffer.data(), buffer.size())) > 0)
            {
                output.append(buffer.data(), static_cast<std::size_t>(got));
            }

            ::close(pipes[0]);

            int wait_status = 0;

            while ((::waitpid(child, &wait_status, 0) < 0) && (errno == EINTR))
            {
            }

            status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : -1;

            return true;
        }

        std::string shell_quote(const std::string& text)
        {
            std::string quoted = "'";

            for (const char letter : text)
            {
                if (letter == '\'')
                {
                    quoted += "'\\''";
                }
                else
                {
                    quoted.push_back(letter);
                }
            }

            quoted.push_back('\'');

            return quoted;
        }
    } // namespace

    const char* build::Date()
    {
        return ENVY_AST_UI_BUILD_DATE;
    }

    const char* build::Commit()
    {
        return ENVY_AST_UI_BUILD_COMMIT;
    }

    std::filesystem::path Platform::ExeDir()
    {
        const std::filesystem::path self = module_path();

        if (self.empty())
        {
            return std::filesystem::path(".");
        }

        return self.parent_path();
    }

    std::filesystem::path Platform::FontDir()
    {
        static const char* const candidates[] = {
#if defined(__APPLE__)
            "/System/Library/Fonts/Supplemental", "/Library/Fonts",
#endif
            "/usr/share/fonts/truetype/dejavu", "/usr/share/fonts/dejavu",
            "/usr/share/fonts/TTF"
        };

        for (const char* const directory : candidates)
        {
            std::error_code error;

            if (std::filesystem::is_directory(directory, error) && !error)
            {
                return std::filesystem::path(directory);
            }
        }

        return std::filesystem::path();
    }

    std::string Platform::Environment(const char* name)
    {
        if ((name == nullptr) || (name[0] == '\0'))
        {
            return std::string();
        }

        const char* const value = std::getenv(name);

        return (value == nullptr) ? std::string() : std::string(value);
    }

    std::filesystem::path Platform::RunDir()
    {
        std::error_code error;

        const std::filesystem::path base = std::filesystem::temp_directory_path(error);

        if (error)
        {
            return std::filesystem::path();
        }

        /* One directory per process; see the Windows implementation. */
        const std::filesystem::path where =
            base / ("envy-ast-ui-" + std::to_string(static_cast<long>(::getpid())));

        std::filesystem::create_directories(where, error);

        if (error)
        {
            return std::filesystem::path();
        }

        return where;
    }

    std::filesystem::path Platform::Resolve(const std::filesystem::path& relative)
    {
        std::error_code error;

        const std::filesystem::path beside = ExeDir() / relative;

        if (std::filesystem::exists(beside, error) && !error)
        {
            return beside;
        }

        const std::filesystem::path working = std::filesystem::current_path(error);

        if (!error)
        {
            const std::filesystem::path here = working / relative;

            if (std::filesystem::exists(here, error) && !error)
            {
                return here;
            }
        }

        return beside;
    }

    Analyser Platform::FindAnalyser()
    {
        Analyser found;

        const std::filesystem::path beside = ExeDir() / build::analyser;

        if (is_file(beside))
        {
            found.path   = beside;
            found.origin = AnalyserOrigin::Installed;

            return found;
        }

        const std::string recorded = ENVY_AST_UI_ANALYSER_PATH;

        if (!recorded.empty())
        {
            const std::filesystem::path built = FromUtf8(recorded);

            if (is_file(built))
            {
                found.path   = built;
                found.origin = AnalyserOrigin::BuildTree;

                return found;
            }
        }

        return found;
    }

    std::vector<std::string> Platform::CommandLine(int argc, char** argv)
    {
        /* argv is already UTF-8 here. */
        std::vector<std::string> arguments;

        for (int index = 0; index < argc; ++index)
        {
            arguments.emplace_back(argv[index]);
        }

        return arguments;
    }

    std::string Platform::ToUtf8(const std::filesystem::path& path)
    {
        return path.string();
    }

    std::filesystem::path Platform::FromUtf8(const std::string& text)
    {
        return std::filesystem::path(text);
    }

    bool Platform::SameName(const std::filesystem::path& one, const std::filesystem::path& other)
    {
        return one.native() == other.native();
    }

    std::string Platform::PickFolder(const std::string& title, const std::string& initial)
    {
        std::vector<std::string> command;

        if (on_path("zenity"))
        {
            command = { "zenity", "--file-selection", "--directory", "--title=" + title };

            if (!initial.empty())
            {
                command.push_back("--filename=" + initial + "/");
            }
        }
        else if (on_path("kdialog"))
        {
            command = { "kdialog", "--title", title, "--getexistingdirectory",
                        initial.empty() ? std::string(".") : initial };
        }
        else
        {
            return std::string();
        }

        std::string output;
        int         status = -1;

        if (!run_capture(command, output, status) || (status != 0))
        {
            return std::string();
        }

        while (!output.empty() && ((output.back() == '\n') || (output.back() == '\r')))
        {
            output.pop_back();
        }

        return output;
    }

    bool Platform::OpenWithSystem(const std::filesystem::path& path, std::string& problem)
    {
#if defined(__APPLE__)
        const char* const opener = "open";
#else
        const char* const opener = "xdg-open";
#endif

        if (!on_path(opener))
        {
            problem = std::string(opener) + " is not installed";

            return false;
        }

        const std::string document = ToUtf8(path);

        /* Double fork so the viewer is never a zombie of ours and outlives this call. */
        const pid_t first = ::fork();

        if (first < 0)
        {
            problem = "could not start " + std::string(opener);

            return false;
        }

        if (first == 0)
        {
            if (::fork() == 0)
            {
                const int null = ::open("/dev/null", O_RDWR);

                ::dup2(null, STDIN_FILENO);
                ::dup2(null, STDOUT_FILENO);
                ::dup2(null, STDERR_FILENO);
                ::execlp(opener, opener, document.c_str(), static_cast<char*>(nullptr));
                ::_exit(127);
            }

            ::_exit(0);
        }

        int status = 0;

        while ((::waitpid(first, &status, 0) < 0) && (errno == EINTR))
        {
        }

        return true;
    }

    void Platform::ReportNotice(const std::string& title, const std::string& message)
    {
        std::string output;
        int         status = 0;

        if (!on_path("zenity") ||
            !run_capture({ "zenity", "--info", "--no-markup", "--title=" + title,
                           "--text=" + message },
                         output, status))
        {
            std::fprintf(stderr, "%s: %s\n", title.c_str(), message.c_str());
        }
    }

    void Platform::ReportFatal(const std::string& title, const std::string& message)
    {
        std::string output;
        int         status = 0;

        std::fprintf(stderr, "%s: %s\n", title.c_str(), message.c_str());

        if (on_path("zenity"))
        {
            run_capture({ "zenity", "--warning", "--no-markup", "--title=" + title,
                          "--text=" + message },
                        output, status);
        }
    }

    namespace
    {
        std::string quote_argument(const std::string& argument)
        {
            const bool plain =
                !argument.empty() &&
                (argument.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                            "0123456789_-+=./:,@%") == std::string::npos);

            return plain ? argument : shell_quote(argument);
        }
    } // namespace

    struct Process::State
    {
        pid_t             child   = -1;      ///< The process.
        int               reading = -1;      ///< Our end of its standard-output pipe.
        int               failing = -1;      ///< Our end of its standard-error pipe, or -1.
        std::thread       reader;            ///< Drains standard output.
        std::thread       errors;            ///< Drains standard error, when there are two.
        std::mutex        guard;             ///< Protects both buffers below.
        std::string       collected;         ///< Standard output not yet taken.
        std::string       diagnostics;       ///< Standard error not yet taken.
        std::atomic<bool> finished{ false }; ///< Set when BOTH pipes have reached their end.
        std::atomic<int32_t> code{ -1 };     ///< The child's exit code.
    };

    namespace
    {
        void drain_pipe(int pipe, std::mutex& guard, std::string& into)
        {
            std::array<char, 4096> buffer{};

            for (;;)
            {
                const ssize_t got = ::read(pipe, buffer.data(), buffer.size());

                if (got < 0)
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }

                    break;
                }

                if (got == 0)
                {
                    break;
                }

                const std::lock_guard<std::mutex> lock(guard);

                into.append(buffer.data(), static_cast<std::size_t>(got));
            }
        }
    } // namespace

    Process::Process() : state(std::make_unique<State>())
    {
    }

    Process::~Process()
    {
        Stop();
    }

    std::string Process::CommandLineText(const std::filesystem::path&    exe,
                                         const std::vector<std::string>& arguments)
    {
        std::string line = quote_argument(Platform::ToUtf8(exe));

        for (const std::string& argument : arguments)
        {
            line += " ";
            line += quote_argument(argument);
        }

        return line;
    }

    bool Process::Start(const std::filesystem::path&    exe,
                        const std::vector<std::string>& arguments,
                        const std::filesystem::path& working, std::string& problem,
                        Streams streams)
    {
        Stop();

        state->finished.store(false);
        state->code.store(-1);

        {
            const std::lock_guard<std::mutex> lock(state->guard);
            state->collected.clear();
            state->diagnostics.clear();
        }

        int out[2] = { -1, -1 };
        int err[2] = { -1, -1 };

        if (::pipe2(out, O_CLOEXEC) != 0)
        {
            problem = "could not create a pipe to read the analyser's output";

            return false;
        }

        if ((streams == Streams::Separate) && (::pipe2(err, O_CLOEXEC) != 0))
        {
            ::close(out[0]);
            ::close(out[1]);
            problem = "could not create a pipe to read the analyser's diagnostics";

            return false;
        }

        // Everything the child needs is built before the fork: only
        // async-signal-safe calls may follow it in a threaded process.
        const std::string        program = Platform::ToUtf8(exe);
        const std::string        directory = Platform::ToUtf8(working);
        std::vector<std::string> storage;

        storage.push_back(program);
        storage.insert(storage.end(), arguments.begin(), arguments.end());

        std::vector<char*> argv;

        for (std::string& part : storage)
        {
            argv.push_back(part.data());
        }

        argv.push_back(nullptr);

        const int out_write = out[1];
        const int err_write = (err[1] >= 0) ? err[1] : out[1];

        // A failed exec is reported through a pipe that closes on success.
        int report[2] = { -1, -1 };

        if (::pipe2(report, O_CLOEXEC) != 0)
        {
            report[0] = report[1] = -1;
        }

        const pid_t child = ::fork();

        if (child < 0)
        {
            ::close(out[0]);
            ::close(out[1]);

            if (err[0] >= 0)
            {
                ::close(err[0]);
                ::close(err[1]);
            }

            problem = "could not start " + program;

            return false;
        }

        if (child == 0)
        {
            ::dup2(out_write, STDOUT_FILENO);
            ::dup2(err_write, STDERR_FILENO);

            if (!directory.empty() && (::chdir(directory.c_str()) != 0))
            {
                const char failed = 1;

                if (report[1] >= 0)
                {
                    static_cast<void>(::write(report[1], &failed, 1));
                }

                ::_exit(127);
            }

            ::execv(program.c_str(), argv.data());

            const char failed = 1;

            if (report[1] >= 0)
            {
                static_cast<void>(::write(report[1], &failed, 1));
            }

            ::_exit(127);
        }

        /* Ours whether or not it started: while this one is open the pipe cannot
           reach its end. */
        ::close(out[1]);

        if (err[1] >= 0)
        {
            ::close(err[1]);
        }

        bool exec_failed = false;

        if (report[1] >= 0)
        {
            ::close(report[1]);

            char    byte = 0;
            ssize_t got  = 0;

            while (((got = ::read(report[0], &byte, 1)) < 0) && (errno == EINTR))
            {
            }

            exec_failed = (got > 0);
            ::close(report[0]);
        }

        if (exec_failed)
        {
            int status = 0;

            ::waitpid(child, &status, 0);
            ::close(out[0]);

            if (err[0] >= 0)
            {
                ::close(err[0]);
            }

            problem = "could not start " + program;

            return false;
        }

        state->child   = child;
        state->reading = out[0];
        state->failing = err[0];

        State* const owned = state.get();

        if (owned->failing >= 0)
        {
            state->errors = std::thread(
                [owned]() { drain_pipe(owned->failing, owned->guard, owned->diagnostics); });
        }

        state->reader = std::thread(
            [owned]()
            {
                drain_pipe(owned->reading, owned->guard, owned->collected);

                /* BOTH pipes before the exit code, and the exit code before
                   `finished`; see the Windows implementation. */
                if (owned->errors.joinable())
                {
                    owned->errors.join();
                }

                int status = 0;

                while ((::waitpid(owned->child, &status, 0) < 0) && (errno == EINTR))
                {
                }

                if (WIFEXITED(status))
                {
                    owned->code.store(WEXITSTATUS(status));
                }
                else if (WIFSIGNALED(status))
                {
                    owned->code.store(128 + WTERMSIG(status));
                }

                owned->finished.store(true);
            });

        return true;
    }

    bool Process::Running() const
    {
        return (state->child >= 0) && !state->finished.load();
    }

    std::string Process::TakeOutput()
    {
        std::string taken;

        const std::lock_guard<std::mutex> lock(state->guard);

        taken.swap(state->collected);

        return taken;
    }

    std::string Process::TakeDiagnostics()
    {
        std::string taken;

        const std::lock_guard<std::mutex> lock(state->guard);

        taken.swap(state->diagnostics);

        return taken;
    }

    int32_t Process::ExitCode() const
    {
        return state->code.load();
    }

    void Process::Stop()
    {
        if (state->child < 0)
        {
            return;
        }

        if (!state->finished.load())
        {
            ::kill(state->child, SIGKILL);
        }

        if (state->reader.joinable())
        {
            state->reader.join();
        }

        if (state->errors.joinable())
        {
            state->errors.join();
        }

        ::close(state->reading);

        if (state->failing >= 0)
        {
            ::close(state->failing);
        }

        state->child   = -1;
        state->reading = -1;
        state->failing = -1;
    }
} // namespace envy_ast::ui
