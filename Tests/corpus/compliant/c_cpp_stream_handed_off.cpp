/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_cpp_stream_handed_off.cpp
* Description: Compliant case for MISRA C++:2023 Rule 30.0.2 (R478).
********************************************************************************
*/

/*
 * R478 compliant — MISRA C++:2023 Rule 30.0.2, streams handed to code that repositions
 * them between a write and a read. A function of the project taking the stream by
 * reference; the project's own insertion operator, which positions before it writes; a
 * lambda capturing the stream by reference; the buffer reached through rdbuf(); a
 * reference bound to the stream; and the pointer a file buffer's open hands back, which
 * is the buffer itself. Each lets the stream go: the code it reaches may reposition it,
 * and here each does.
 */
#include <cstdint>
#include <fstream>
#include <ios>
#include <istream>
#include <ostream>

namespace corpus
{
struct Record
{
    std::int32_t value;
};

std::ostream& operator<<(std::ostream& out, const Record& record)
{
    static_cast<void>(out.seekp(0, std::ios::end));
    return out << record.value;
}

void rewind_stream(std::fstream& f)
{
    static_cast<void>(f.seekg(0));
}

void through_function(std::int32_t value)
{
    std::fstream f{ "function.txt" };
    std::int32_t back = 0;
    f << value;
    rewind_stream(f);
    f >> back;
}

void through_operator()
{
    std::fstream f{ "operator.txt" };
    std::int32_t value = 0;
    f >> value;
    f << Record{ value };
}

void through_lambda(std::int32_t value)
{
    std::fstream f{ "lambda.txt" };
    std::int32_t back   = 0;
    const auto   rewind = [&f]() { static_cast<void>(f.seekg(0)); };
    f << value;
    rewind();
    f >> back;
}

void through_buffer(std::int32_t value)
{
    std::fstream f{ "buffer.txt" };
    std::int32_t back = 0;
    f << value;
    static_cast<void>(f.rdbuf()->pubseekoff(0, std::ios::beg));
    f >> back;
}

void through_reference(std::int32_t value)
{
    std::fstream  f{ "reference.txt" };
    std::iostream& alias = f;
    std::int32_t  back  = 0;
    f << value;
    static_cast<void>(alias.seekg(0));
    f >> back;
}

void through_returned_buffer()
{
    std::filebuf        buffer;
    // Microsoft's std::ios::openmode is an int, libstdc++'s an enumeration whose | is a
    // function: Rule 7.0.4 (R350) is asked only of the first.
    std::filebuf* const opened = buffer.open("opened.bin", std::ios::in | std::ios::out);   //@ windows:R350 windows:R350
    static_cast<void>(buffer.sputc('a'));
    if (opened != nullptr)
    {
        static_cast<void>(opened->pubseekoff(0, std::ios::beg));
    }
    static_cast<void>(buffer.sgetc());
}
} // namespace corpus
