/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Platform_win32.cpp
* Description: The Windows implementation of the platform interface.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Build metadata for both
*                                    executables, and Info
*                                    on the settings page
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* 09.12.2026    Iaroslav Zaikin      SystemFaces: the faces
*                                    Window.cpp named
* ****************************************************************************
*/

#include "Platform.hpp"

/* Rewritten by a step of every build; this is the one file that includes it. */
#include <BuildStamp.hpp>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

/* The path the build recorded for the analyser, used only when nothing is
   beside this executable. Empty unless CMake found a built envy-ast.exe. */
#ifndef ENVY_AST_UI_ANALYSER_PATH
#define ENVY_AST_UI_ANALYSER_PATH ""
#endif

namespace envy_ast::ui
{
    namespace
    {
        /**
         * @brief Full path of the running executable.
         * @return The path, empty when Windows would not say.
         */
        std::filesystem::path module_path()
        {
            std::vector<wchar_t> buffer(MAX_PATH);

            for (;;)
            {
                const DWORD written = ::GetModuleFileNameW(nullptr, buffer.data(),
                                                           static_cast<DWORD>(buffer.size()));

                if (written == 0U)
                {
                    return std::filesystem::path();
                }

                /* Truncation is reported by filling the buffer exactly, with
                   ERROR_INSUFFICIENT_BUFFER set — not by a distinct return. */
                if (written < buffer.size())
                {
                    return std::filesystem::path(std::wstring(buffer.data(), written));
                }

                buffer.resize(buffer.size() * 2U);
            }
        }

        /**
         * @brief Convert UTF-16 to UTF-8, without ever throwing.
         * @param text The wide text.
         * @return Its UTF-8 form; empty when the conversion is impossible.
         */
        std::string to_utf8(const std::wstring& text)
        {
            if (text.empty())
            {
                return std::string();
            }

            const int length = static_cast<int>(text.size());
            const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr,
                                                     0, nullptr, nullptr);

            if (needed <= 0)
            {
                return std::string();
            }

            std::string result(static_cast<std::size_t>(needed), '\0');

            ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length, result.data(), needed,
                                  nullptr, nullptr);

            return result;
        }

        /**
         * @brief Convert UTF-8 to UTF-16, without ever throwing.
         *
         * With no flags, the conversion is lenient: an invalid sequence becomes
         * a replacement character rather than a failure. That is what makes the
         * function total, and being total is the point — the std::filesystem
         * char8_t constructor is strict and throws, which on a path that is not
         * really UTF-8 leaves an exception travelling out of a helper nobody
         * guards.
         *
         * @param text The UTF-8 text.
         * @return Its UTF-16 form; empty when the conversion is impossible.
         */
        std::wstring from_utf8(const std::string& text)
        {
            if (text.empty())
            {
                return std::wstring();
            }

            const int length = static_cast<int>(text.size());
            const int needed =
                ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0);

            if (needed <= 0)
            {
                return std::wstring();
            }

            std::wstring result(static_cast<std::size_t>(needed), L'\0');

            ::MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), needed);

            return result;
        }

        /**
         * @brief Whether a path names an existing regular file.
         * @param path The candidate.
         * @return true when it is there and is a file.
         */
        bool is_file(const std::filesystem::path& path)
        {
            std::error_code error;
            const bool      found = std::filesystem::is_regular_file(path, error);

            return found && !error;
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
        PWSTR                 folder = nullptr;
        std::filesystem::path where;

        /* FOLDERID_Fonts rather than "C:/Windows/Fonts": Windows need not be on
           C:, and on a machine where it is not, the hard-coded spelling fails
           in the one way that is hardest to see — the interface still opens,
           and every Cyrillic character in it is a replacement box. */
        if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Fonts, 0, nullptr, &folder)))
        {
            where = std::filesystem::path(folder);
            ::CoTaskMemFree(folder);
        }

        return where;
    }

    FontFaces Platform::SystemFaces()
    {
        FontFaces faces;

        /* Segoe UI first, then the two faces that have shipped with Windows
           since long before it. All three carry Cyrillic; the built-in ImGui
           font does not, which is what makes this a fallback chain rather than
           a preference. Segoe UI Variable is deliberately absent: ImGui
           rasterizes with stb_truetype, which has no variable-font support. */
        faces.body = { "segoeui.ttf", "tahoma.ttf", "arial.ttf" };

        /* Segoe UI Bold ships beside the regular cut on every Windows since
           Vista, and when it is missing the regular face stands in. */
        faces.bold = { "segoeuib.ttf" };

        /* Consolas, and not CascadiaCode.ttf: the latter ships with Windows
           Terminal rather than with Windows, so a copy in the font directory is
           a leftover that a reinstall removes. */
        faces.mono = { "consola.ttf" };

        /* Segoe Fluent Icons on Windows 11, Segoe MDL2 Assets on Windows 10. */
        faces.icon = { "SegoeIcons.ttf", "segmdl2.ttf" };

        return faces;
    }

    std::string Platform::Environment(const char* name)
    {
        if ((name == nullptr) || (name[0] == '\0'))
        {
            return std::string();
        }

        std::wstring wide_name;

        for (const char* letter = name; *letter != '\0'; ++letter)
        {
            wide_name.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*letter)));
        }

        const DWORD needed = ::GetEnvironmentVariableW(wide_name.c_str(), nullptr, 0);

        if (needed == 0)
        {
            return std::string();
        }

        std::wstring value(needed, L'\0');

        const DWORD written =
            ::GetEnvironmentVariableW(wide_name.c_str(), value.data(), needed);

        if ((written == 0) || (written >= needed))
        {
            return std::string();
        }

        value.resize(written);

        return to_utf8(value);
    }

    std::filesystem::path Platform::RunDir()
    {
        std::error_code error;

        const std::filesystem::path base = std::filesystem::temp_directory_path(error);

        if (error)
        {
            return std::filesystem::path();
        }

        /* One directory per process. Two viewers open at once are two readers
           looking at two projects, and a shared directory would have the second
           run overwrite the first reader's report underneath them. */
        const std::filesystem::path where =
            base /
            ("envy-ast-ui-" + std::to_string(static_cast<uint32_t>(::GetCurrentProcessId())));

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

        /* Nothing exists: hand back the shipping location, so that whatever
           reports the failure names the place the file was supposed to be. */
        return beside;
    }

    Analyser Platform::FindAnalyser()
    {
        Analyser    found;
        std::string name = build::analyser;

        name += ".exe";

        const std::filesystem::path beside = ExeDir() / name;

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
        /* argc and argv are deliberately unused on this platform. The narrow
           argv the C runtime builds is in the system ANSI code page, so on a
           Russian-locale machine a path with Cyrillic in it is not UTF-8 and
           anything downstream that assumes otherwise is wrong. The real command
           line is UTF-16, and it is read as such. */
        (void)argc;
        (void)argv;

        std::vector<std::string> arguments;

        int     count = 0;
        LPWSTR* wide  = ::CommandLineToArgvW(::GetCommandLineW(), &count);

        if (wide == nullptr)
        {
            return arguments;
        }

        arguments.reserve(static_cast<std::size_t>(count));

        for (int i = 0; i < count; ++i)
        {
            arguments.push_back(to_utf8(std::wstring(wide[i])));
        }

        ::LocalFree(wide);

        return arguments;
    }

    std::string Platform::ToUtf8(const std::filesystem::path& path)
    {
        /* wstring() is the native form on this platform, so it converts nothing
           and cannot fail; the UTF-8 step is then explicit and total. */
        return to_utf8(path.wstring());
    }

    std::filesystem::path Platform::FromUtf8(const std::string& text)
    {
        return std::filesystem::path(from_utf8(text));
    }

    bool Platform::SameName(const std::filesystem::path& one,
                            const std::filesystem::path& other)
    {
        /* Ordinal with case ignored is how NTFS itself compares names: by code
           point after its own upper-casing table, with no locale and no
           linguistic folding. A locale-aware comparison would call two names
           equal that the filesystem keeps apart. */
        const std::wstring& left  = one.native();
        const std::wstring& right = other.native();

        return ::CompareStringOrdinal(left.c_str(), static_cast<int>(left.size()),
                                      right.c_str(), static_cast<int>(right.size()),
                                      TRUE) == CSTR_EQUAL;
    }

    std::string Platform::PickFolder(const std::string& title, const std::string& initial)
    {
        /* Apartment-threaded, and initialised per call: the dialog is the only
           thing in this program that uses COM, and it is opened by a person
           once in a while rather than by the frame loop. */
        const HRESULT started =
            ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const bool owned = SUCCEEDED(started);

        std::string      chosen;
        IFileOpenDialog* dialog = nullptr;

        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(&dialog))))
        {
            DWORD options = 0U;

            if (SUCCEEDED(dialog->GetOptions(&options)))
            {
                (void)dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                         FOS_PATHMUSTEXIST);
            }

            if (!title.empty())
            {
                const std::filesystem::path caption = FromUtf8(title);

                (void)dialog->SetTitle(caption.c_str());
            }

            if (!initial.empty())
            {
                const std::filesystem::path where = FromUtf8(initial);
                IShellItem*                 start = nullptr;

                if (SUCCEEDED(::SHCreateItemFromParsingName(where.c_str(), nullptr,
                                                            IID_PPV_ARGS(&start))))
                {
                    (void)dialog->SetFolder(start);
                    start->Release();
                }
            }

            if (SUCCEEDED(dialog->Show(nullptr)))
            {
                IShellItem* item = nullptr;

                if (SUCCEEDED(dialog->GetResult(&item)))
                {
                    PWSTR name = nullptr;

                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)))
                    {
                        chosen = ToUtf8(std::filesystem::path(name));
                        ::CoTaskMemFree(name);
                    }

                    item->Release();
                }
            }

            dialog->Release();
        }

        if (owned)
        {
            ::CoUninitialize();
        }

        return chosen;
    }

    bool Platform::OpenWithSystem(const std::filesystem::path& path, std::string& problem)
    {
        /* COM for the call's duration, as the shell asks of a caller: the
           handler a verb resolves to may be a COM object, and this thread has
           no apartment of its own. Initialised per call for the reason the
           folder dialog gives -- it is a person's click, not the frame loop. */
        const HRESULT started =
            ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const bool owned = SUCCEEDED(started);

        SHELLEXECUTEINFOW request = {};

        /* NOASYNC because the apartment above is torn down as soon as this
           returns; without it the shell may still be resolving the verb on a
           thread that has already let COM go. The "open with" chooser is left
           enabled: a machine with nothing registered for PDF is one where the
           reader should be asked, not told. */
        request.cbSize = sizeof(request);
        request.fMask  = SEE_MASK_NOASYNC;
        request.lpVerb = L"open";
        request.lpFile = path.c_str();
        request.nShow  = SW_SHOWNORMAL;

        const BOOL  opened = ::ShellExecuteExW(&request);
        const DWORD error  = opened ? ERROR_SUCCESS : ::GetLastError();

        if (owned)
        {
            ::CoUninitialize();
        }

        if (opened)
        {
            return true;
        }

        switch (error)
        {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
            problem = "the file is not there";
            break;

        case ERROR_NO_ASSOCIATION:
            problem = "no program on this computer is set to open PDF documents";
            break;

        case ERROR_CANCELLED:
            problem = "the choice of a program to open it with was cancelled";
            break;

        case ERROR_ACCESS_DENIED:
            problem = "Windows refused access to it";
            break;

        default:
            problem = "Windows could not open it (error " +
                      std::to_string(static_cast<unsigned long>(error)) + ")";
            break;
        }

        return false;
    }

    void Platform::ReportNotice(const std::string& title, const std::string& message)
    {
        const std::filesystem::path caption = FromUtf8(title);
        const std::filesystem::path body    = FromUtf8(message);

        ::MessageBoxW(nullptr, body.c_str(), caption.c_str(),
                      MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TASKMODAL);
    }

    void Platform::ReportFatal(const std::string& title, const std::string& message)
    {
        const std::filesystem::path caption = FromUtf8(title);
        const std::filesystem::path body    = FromUtf8(message);

        /* MB_TASKMODAL because there is no owner window to be modal to — by the
           time this is called, not having one is usually the problem. */
        ::MessageBoxW(nullptr, body.c_str(), caption.c_str(),
                      MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TASKMODAL);
    }

    /* ---- Process ----------------------------------------------------------- */

    namespace
    {
        /**
         * @brief Quote one argument the way the C runtime will take it apart again.
         *
         * Windows hands a child a single string, and the rule for reversing
         * CommandLineToArgvW is not the shell's. The awkward case is a backslash
         * run immediately before a quote: those backslashes are escapes, so each
         * has to be doubled, while a backslash anywhere else is literal. A project
         * directory ending in a separator is exactly where that turns up, and
         * getting it wrong does not fail — it hands the analyser a different path.
         *
         * @param argument The argument, as UTF-8.
         * @return It, quoted if it needs to be.
         */
        std::string quote_argument(const std::string& argument)
        {
            const bool needs =
                argument.empty() || (argument.find_first_of(" \t\n\v\"") != std::string::npos);

            if (!needs)
            {
                return argument;
            }

            std::string quoted;
            std::size_t backslashes = 0U;

            quoted.push_back('"');

            for (const char c : argument)
            {
                if (c == '\\')
                {
                    ++backslashes;
                    continue;
                }

                if (c == '"')
                {
                    /* Escaping the quote, so the run before it escapes too. */
                    quoted.append((backslashes * 2U) + 1U, '\\');
                    quoted.push_back('"');
                }
                else
                {
                    quoted.append(backslashes, '\\');
                    quoted.push_back(c);
                }

                backslashes = 0U;
            }

            /* The closing quote is a quote as well: double the run before it. */
            quoted.append(backslashes * 2U, '\\');
            quoted.push_back('"');

            return quoted;
        }
    } // namespace

    struct Process::State
    {
        HANDLE            child   = nullptr; ///< The process.
        HANDLE            reading = nullptr; ///< Our end of its standard-output pipe.
        HANDLE            failing = nullptr; ///< Our end of its standard-error pipe, or null.
        std::thread       reader;            ///< Drains standard output; see the header.
        std::thread       errors;            ///< Drains standard error, when there are two.
        std::mutex        guard;             ///< Protects both buffers below.
        std::string       collected;         ///< Standard output not yet taken.
        std::string       diagnostics; ///< Standard error not yet taken; empty when merged.
        std::atomic<bool> finished{ false }; ///< Set when BOTH pipes have reached their end.
        std::atomic<int32_t> code{ -1 };     ///< The child's exit code.
    };

    namespace
    {
        /*
         *   Move one pipe's bytes into one buffer until the pipe reaches its end.
         *
         *   Written once because two threads run it. `into` is a member of the same
         *   State the caller owns, and `guard` is the one mutex both share -- the
         *   two buffers are locked together rather than separately, so that a
         *   caller taking one cannot see a half-written append to the other.
         */
        void drain_pipe(HANDLE pipe, std::mutex& guard, std::string& into)
        {
            std::array<char, 4096> buffer{};

            for (;;)
            {
                DWORD read = 0U;

                if (!::ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &read,
                                nullptr) ||
                    (read == 0U))
                {
                    break;
                }

                const std::lock_guard<std::mutex> lock(guard);

                into.append(buffer.data(), read);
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
        }

        SECURITY_ATTRIBUTES inheritable = { sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };

        HANDLE reading = nullptr;
        HANDLE writing = nullptr;

        if (!::CreatePipe(&reading, &writing, &inheritable, 0))
        {
            problem = "could not create a pipe to read the analyser's output";

            return false;
        }

        /* The second pipe exists only when the caller asked for one. Under
           Streams::Merged both of the child's handles point at the first, which
           is what an analysis run needs: `Analysis::Absorb` reads the analyser's
           `progress:` lines out of the same stream as its summary, so the two
           arriving together is a dependency there and not a convenience. */
        HANDLE failing         = nullptr;
        HANDLE failing_writing = nullptr;

        if ((streams == Streams::Separate) &&
            !::CreatePipe(&failing, &failing_writing, &inheritable, 0))
        {
            ::CloseHandle(reading);
            ::CloseHandle(writing);
            problem = "could not create a pipe to read the analyser's diagnostics";

            return false;
        }

        /* Our end must NOT be inherited. If the child holds a copy of the read
           end, the pipe never reaches its end when the child exits — the reader
           thread waits forever on a handle the child is keeping open, and the
           interface says "analysing" for as long as it is left running. */
        if (!::SetHandleInformation(reading, HANDLE_FLAG_INHERIT, 0) ||
            ((failing != nullptr) && !::SetHandleInformation(failing, HANDLE_FLAG_INHERIT, 0)))
        {
            ::CloseHandle(reading);
            ::CloseHandle(writing);

            if (failing != nullptr)
            {
                ::CloseHandle(failing);
                ::CloseHandle(failing_writing);
            }

            problem = "could not detach the read end of the pipe";

            return false;
        }

        STARTUPINFOW startup = {};

        startup.cb         = sizeof(startup);
        startup.dwFlags    = STARTF_USESTDHANDLES;
        startup.hStdOutput = writing;

        /* Merged by default, so warnings and findings stay in the order the child
           produced them; separate when the caller said its standard output is a
           document that nothing else may be written into. */
        startup.hStdError = (failing_writing != nullptr) ? failing_writing : writing;
        startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);

        std::wstring command = from_utf8(CommandLineText(exe, arguments));

        command.push_back(L'\0'); /* CreateProcessW may write into this buffer */

        /* Null when nothing was named, which is what CreateProcessW takes to
           mean "the parent's". Held in a variable of its own because the string
           has to outlive the call. */
        const std::wstring directory = working.empty() ? std::wstring() : working.wstring();
        const wchar_t*     where     = directory.empty() ? nullptr : directory.c_str();

        PROCESS_INFORMATION created = {};

        /* CREATE_NO_WINDOW, not DETACHED_PROCESS: the child is a console program
           and this parent is windowed, so without saying so Windows gives it a
           console of its own and flashes it on screen. DETACHED_PROCESS would
           also suppress the window but leaves the child with no console at all,
           which changes how its own runtime behaves for no benefit here. */
        const BOOL started = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                              CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                              nullptr, where, &startup, &created);

        /* Ours whether or not it started: the child has its own copy, and while
           this one is open the pipe cannot reach its end. */
        ::CloseHandle(writing);

        if (failing_writing != nullptr)
        {
            ::CloseHandle(failing_writing);
        }

        if (!started)
        {
            ::CloseHandle(reading);

            if (failing != nullptr)
            {
                ::CloseHandle(failing);
            }

            problem = "could not start " + Platform::ToUtf8(exe);

            return false;
        }

        ::CloseHandle(created.hThread);

        state->child   = created.hProcess;
        state->reading = reading;
        state->failing = failing;

        State* const owned = state.get();

        /* A thread of its own, because two pipes cannot be drained by one reader
           without polling: whichever it blocked on first would let the other fill
           and stall the child that is writing to it. It is started before the
           standard-output reader so that no bytes are waiting when that one runs. */
        if (owned->failing != nullptr)
        {
            state->errors = std::thread(
                [owned]() { drain_pipe(owned->failing, owned->guard, owned->diagnostics); });
        }

        state->reader = std::thread(
            [owned]()
            {
                drain_pipe(owned->reading, owned->guard, owned->collected);

                /* BOTH pipes before the exit code, and the exit code before
                   `finished`. Running() promises the caller that a false answer
                   means the child has exited AND everything it said has been
                   read; joining here is what keeps that true of the second
                   stream as well as the first. */
                if (owned->errors.joinable())
                {
                    owned->errors.join();
                }

                DWORD status = 0U;

                ::WaitForSingleObject(owned->child, INFINITE);

                if (::GetExitCodeProcess(owned->child, &status))
                {
                    owned->code.store(static_cast<int32_t>(status));
                }

                /* Last, and after the exit code: the interface reads this to
                   decide the run is over, and must never see that before the
                   code it is about to report. */
                owned->finished.store(true);
            });

        return true;
    }

    bool Process::Running() const
    {
        return (state->child != nullptr) && !state->finished.load();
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
        if (state->child == nullptr)
        {
            return;
        }

        if (!state->finished.load())
        {
            /* Exit code 3 in envy-ast's vocabulary: the tool did not complete. What
               it would have said is discarded with it, which is what the reader
               asked for by closing the window. */
            ::TerminateProcess(state->child, 3U);
        }

        /* The standard-output reader joins the other one itself, so joining it
           here is enough -- but a child that never started leaves an errors
           thread nobody joined, and a thread destroyed while joinable calls
           std::terminate. Both are asked, and asking twice is harmless. */
        if (state->reader.joinable())
        {
            state->reader.join();
        }

        if (state->errors.joinable())
        {
            state->errors.join();
        }

        ::CloseHandle(state->child);
        ::CloseHandle(state->reading);

        if (state->failing != nullptr)
        {
            ::CloseHandle(state->failing);
        }

        state->child   = nullptr;
        state->reading = nullptr;
        state->failing = nullptr;
    }
} // namespace envy_ast::ui
