/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: install.cpp
* Description: Resolving shipped components against the executable's directory.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "install.hpp"

#include <filesystem>
#include <system_error>

#include <platform/platform.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    std::string installation_directory()
    {
        const fs::path executable = executable_path();
        if (executable.empty())
        {
            return std::string();
        }

        return executable.parent_path().string();
    }

    std::string shipped_path(const std::string& relative, const std::string& fallback,
                             InstallOrigin* origin)
    {
        std::error_code ec;

        const auto answer = [&origin](const std::string& path, InstallOrigin where)
        {
            if (origin != nullptr)
            {
                *origin = where;
            }

            return path;
        };

        // Beside the executable: the shipping layout, and the one that must win.
        // A package carries its own catalog, and reaching past it to a build path
        // that happens to still exist would analyse against a catalog the package
        // was never verified with.
        const std::string directory = installation_directory();
        if (!directory.empty())
        {
            const fs::path candidate = (fs::path(directory) / relative).lexically_normal();
            if (fs::exists(candidate, ec))
            {
                return answer(candidate.string(), InstallOrigin::Installed);
            }
        }

        // The build tree, so that running from Development/cli/out/ keeps working
        // during development without copying data files around after every build.
        if (!fallback.empty() && fs::exists(fs::path(fallback), ec))
        {
            return answer(fallback, InstallOrigin::BuildTree);
        }

        return answer(std::string(), InstallOrigin::Missing);
    }
} // namespace envy_ast
