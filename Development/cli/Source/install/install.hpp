/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: install.hpp
* Description: Finding the files delivered alongside the executable.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <string>

namespace envy_ast
{
    /*
     *   Where a shipped component was found, which the CLI reports when asked.
     *   Kept apart from the path itself because "missing" and "found in the build
     *   tree" are different answers and a package must produce neither.
     */
    enum class InstallOrigin
    {
        Missing,   // nowhere: the installation is incomplete
        Installed, // beside the executable — the shipping layout
        BuildTree  // the absolute path baked in at build time
    };

    /**
     * @brief  The directory holding the running executable.
     * @return The directory, or an empty string when it cannot be determined.
     */
    std::string installation_directory();

    /**
     * @brief  Locate a file or directory shipped with envy-ast.
     * @param  relative  Its name relative to the installation, e.g. "rules.json".
     * @param  fallback  The build-time absolute path, used when it is not beside
     *                   the executable. May be empty.
     * @param  origin    Set to where it was found, when not null.
     * @return The path that exists, or an empty string when neither does.
     */
    std::string shipped_path(const std::string& relative, const std::string& fallback,
                             InstallOrigin* origin = nullptr);
} // namespace envy_ast
