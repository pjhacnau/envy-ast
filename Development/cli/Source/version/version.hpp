/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: version.hpp
* Description: The product name, its version, the Clang/LLVM version and what
*              this build is, each stated once.
*
* Comment: Every output that names a version -- `--version`, the SARIF driver,
*          the HTML footer and the evidence -- asks here, and here answers from
*          the build.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Build metadata for both
*                                    executables, and Info
*                                    on the settings page
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#pragma once

#include <string>

namespace envy_ast
{
    namespace version
    {
        /**
         * @brief  The product's name, as every output that names the product prints it.
         * @return The name, stated once in version.hpp.in until P3 settles it.
         */
        std::string product();

        /**
         * @brief  The version of this build of envy-ast.
         * @return The project version, as CMake's project() states it.
         */
        std::string tool();

        /**
         * @brief  The version of the Clang/LLVM libraries linked into this build.
         * @return The package version find_package(Clang) reported.
         */
        std::string clang();

        /**
         * @brief  The day this build was made.
         * @return The date in UTC as YYYY-MM-DD, stamped by a step of every build.
         */
        std::string built();

        /**
         * @brief  The commit this build was made from.
         * @return Its abbreviated hash, followed by " (modified)" when a tracked
         *         file differed from it; "unknown" when the build had no git or no
         *         repository.
         */
        std::string commit();

        /**
         * @brief  The system and architecture this build runs on.
         * @return For example "Windows x64".
         */
        std::string platform();

        /**
         * @brief  The compiler this build was made with.
         * @return Its CMake identifier and version, for example "MSVC 19.44.35217.0".
         */
        std::string compiler();
    } // namespace version
} // namespace envy_ast
