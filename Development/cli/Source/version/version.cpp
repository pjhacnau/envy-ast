/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: version.cpp
* Description: The name, the two versions and the build's own facts, read from
*              the headers the build generates.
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

#include "version.hpp"

#include <build_stamp.hpp>
#include <version_values.hpp>

namespace envy_ast
{
    namespace version
    {
        std::string product()
        {
            return ENVY_AST_PRODUCT_NAME_STRING;
        }

        std::string tool()
        {
            return ENVY_AST_TOOL_VERSION_STRING;
        }

        std::string clang()
        {
            return ENVY_AST_CLANG_VERSION_STRING;
        }

        std::string built()
        {
            return ENVY_AST_BUILD_DATE_STRING;
        }

        std::string commit()
        {
            return ENVY_AST_BUILD_COMMIT_STRING;
        }

        std::string platform()
        {
            return ENVY_AST_PLATFORM_STRING;
        }

        std::string compiler()
        {
            return ENVY_AST_COMPILER_STRING;
        }
    } // namespace version
} // namespace envy_ast
