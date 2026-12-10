/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: main.cpp
* Description: envy-ast CLI entry point.
*
* Comment: Nothing but the entry point. All behaviour lives in the cli module
*          and the libraries it drives.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include <cli/cli.hpp>

int main(int argc, char** argv)
{
    return envy_ast::run_cli(argc, argv);
}
