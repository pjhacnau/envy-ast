/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: digest.hpp
* Description: SHA-256, as lower-case hexadecimal, of a file or of text.
*
* Comment: The evidence report names every input and output it rests on by its
*          digest, the SARIF lists the run's inputs with theirs, and the catalog
*          records the digest of the plain text it parsed.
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
#include <string_view>

namespace envy_ast
{
    /**
     * @brief  The SHA-256 of a run of bytes.
     * @param  text The bytes.
     * @return 64 lower-case hexadecimal characters.
     */
    std::string sha256_hex_of_text(std::string_view text);

    /**
     * @brief  The SHA-256 of a file's bytes, exactly as they are on disk.
     * @param  path The file.
     * @param  hex  Receives 64 lower-case hexadecimal characters.
     * @return false when the file cannot be read, leaving @p hex empty.
     */
    bool sha256_hex_of_file(const std::string& path, std::string& hex);
} // namespace envy_ast
