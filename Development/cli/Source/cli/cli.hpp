/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: cli.hpp
* Description: Command-line entry point and dispatch.
*
* Comment: Owns argument parsing, command dispatch and the exit-code contract.
*          All analysis logic lives in other modules.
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
#include <vector>

namespace envy_ast
{
    /**
     * @brief  Run the envy-ast command-line interface.
     * @param  argc Argument count from main().
     * @param  argv Argument vector from main().
     * @return Process exit code: 0 clean, 1 violations, 2 usage error, 3 execution error.
     */
    int run_cli(int argc, char** argv);

    /**
     * @brief  Make a fatal error inside Clang/LLVM end the process with one message
     *         on stderr and exit 3, never with an exit code outside the documented ones.
     *
     * Installed for the life of the process and never removed: LLVM can raise one
     * from a static destructor too, after run_cli has returned. An output stream it
     * wrote to and could not -- stderr closed -- is not one: run_cli clears what the
     * stream recorded, so the run keeps its own exit code. Out of memory -- in LLVM's own
     * allocators, and in operator new in any thread, which then never throws
     * std::bad_alloc -- ends the same way, with a message that allocates nothing.
     * Safe to call more than once; only the first call installs anything.
     */
    void install_fatal_error_handlers();
} // namespace envy_ast
