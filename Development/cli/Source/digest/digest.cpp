/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: digest.cpp
* Description: SHA-256 over llvm::SHA256, printed as lower-case hexadecimal.
*
* Comment: A file is hashed as the bytes on disk, read in binary: a digest that
*          depended on a newline translation would name a file nobody holds.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "digest.hpp"

#include <cstddef>
#include <cstdint>

#include <array>
#include <fstream>
#include <iterator>

#include <llvm/ADT/ArrayRef.h>
#include <llvm/Support/SHA256.h>

namespace envy_ast
{
    namespace
    {
        std::string to_hex(const std::array<uint8_t, 32>& bytes)
        {
            static const char digits[] = "0123456789abcdef";

            std::string text;
            text.reserve(bytes.size() * 2U);

            for (const uint8_t byte : bytes)
            {
                text += digits[(byte >> 4U) & 0x0FU];
                text += digits[byte & 0x0FU];
            }

            return text;
        }
    } // namespace

    std::string sha256_hex_of_text(std::string_view text)
    {
        const llvm::ArrayRef<uint8_t> bytes(reinterpret_cast<const uint8_t*>(text.data()),
                                            text.size());

        return to_hex(llvm::SHA256::hash(bytes));
    }

    bool sha256_hex_of_file(const std::string& path, std::string& hex)
    {
        hex.clear();

        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return false;
        }

        const std::string content((std::istreambuf_iterator<char>(stream)),
                                  std::istreambuf_iterator<char>());

        if (stream.bad())
        {
            return false;
        }

        hex = sha256_hex_of_text(content);

        return true;
    }
} // namespace envy_ast
