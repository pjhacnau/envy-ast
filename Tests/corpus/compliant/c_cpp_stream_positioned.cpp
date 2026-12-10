/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_cpp_stream_positioned.cpp
* Description: Compliant case for MISRA C++:2023 Rule 30.0.2 (R478).
********************************************************************************
*/

/*
 * R478 compliant — MISRA C++:2023 Rule 30.0.2, every switch between reading and writing
 * separated by a positioning call: seekg, seekp, tellg and tellp on a file stream,
 * pubseekoff on a file buffer; a close and an open between a write and a read; a loop
 * that saves the position, writes and seeks back before the next read; a stream
 * declared afresh on each pass; format manipulators after a read with a seekp before
 * the value; a read whose result decides the subscript of a write after a tellg that
 * C++17 runs first; and a stream given a new value by assignment, which opens another
 * file.
 *
 * What else is reported belongs to the library. Microsoft's makes std::ios::openmode an
 * int, so each operand of | is a signed bit pattern (Rule 7.0.4, R350); libstdc++ makes
 * it an enumeration whose | is a function. And std::setw takes a std::streamsize there,
 * and an int, as the standard declares it, in libstdc++, so the streamsize passed to it
 * converts (Rule 7.0.6, R352).
 */
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <ios>
#include <string>
#include <vector>

namespace corpus
{
void each_call(std::int32_t value)
{
    std::fstream f{ "positions.txt" };
    std::int32_t back = 0;
    f << value;
    static_cast<void>(f.seekg(0));
    f >> back;
    static_cast<void>(f.seekp(0));
    f << back;
    static_cast<void>(f.tellg());
    f >> back;
    static_cast<void>(f.tellp());
    f << back;
}

void buffer_position()
{
    std::filebuf buffer;
    static_cast<void>(buffer.open("raw.bin", std::ios::in | std::ios::out));   //@ windows:R350 windows:R350
    static_cast<void>(buffer.sputc('a'));
    static_cast<void>(buffer.pubseekoff(0, std::ios::beg));
    static_cast<void>(buffer.sgetc());
}

void reopened(std::int32_t value)
{
    std::fstream f{ "reopen.txt" };
    std::int32_t back = 0;
    f << value;
    f.close();
    f.open("reopen.txt");
    f >> back;
}

void saved_position(std::int32_t count)
{
    std::fstream f{ "records.txt" };
    std::int32_t value = 0;
    for (std::int32_t index = 0; index < count; ++index)
    {
        const std::fstream::pos_type here = f.tellg();
        f << index;
        static_cast<void>(f.seekg(here));
        f >> value;
        static_cast<void>(f.seekp(0, std::ios::end));
    }
}

void fresh_stream(std::int32_t count)
{
    for (std::int32_t index = 0; index < count; ++index)
    {
        std::fstream f{ "fresh.txt" };
        std::int32_t value = 0;
        f >> value;
    }
}

void manipulators_then_seek()
{
    std::fstream f{ "format.txt" };
    std::int32_t value = 0;
    f >> value;
    f << std::hex << std::setw(std::streamsize{4}) << std::setfill('0');   //@ linux:R352
    static_cast<void>(f.seekp(0));
    f << value;
}

void assignment_order(std::vector<std::string>& texts)
{
    std::fstream f{ "order.txt" };
    std::int32_t value = 0;
    f >> value;
    texts[(f << 1).good() ? std::size_t{1U} : std::size_t{0U}] = std::to_string(f.tellg());
}

void assigned_afresh(std::int32_t value)
{
    std::fstream f{ "first.txt" };
    std::int32_t back = 0;
    f << value;
    f = std::fstream{ "second.txt" };
    f >> back;
}
} // namespace corpus
