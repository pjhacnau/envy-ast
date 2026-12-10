/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_cpp_stream_switch_kinds.cpp
* Description: Non-compliant case for MISRA C++:2023 Rule 30.0.2 (R478).
********************************************************************************
*/

/*
 * R478 non-compliant — MISRA C++:2023 Rule 30.0.2 across the kinds of file stream and of
 * operation. A wide file stream; a file buffer used directly; a value written after a
 * read with format manipulators before it, reported at the value and not at hex or setw,
 * which write nothing; a function template's two instantiations, reported once at the
 * line they share; and a lambda's own stream.
 *
 * A stream opened for one direction only is still a file stream whose read follows its
 * write, and the guideline names no exception for it, so all four spellings of an
 * output-only mode are reported alike. And input that reached the end of the file,
 * followed by a write once the state is cleared, which the C library permits and the
 * guideline does not except (R478-D2): a loop that reads to the end, a peek that finds
 * the end, and a failed extraction -- the last indistinguishable from a read that
 * failed for another reason.
 *
 * The open modes and std::setw are the library's to declare. Microsoft's makes
 * std::ios::openmode an int, so each operand of | is a signed bit pattern (Rule 7.0.4,
 * R350), and std::setw takes a std::streamsize, to which the int 4 converts (Rule
 * 7.0.6, R352);
 * libstdc++ makes the mode an enumeration whose | is a function, and std::setw take an
 * int, as the standard declares it.
 */
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <ios>
#include <string>

namespace corpus
{
void wide_stream()
{
    std::wfstream f{ "wide.txt" };
    std::wstring  line{};
    f << L"wide\n";
    static_cast<void>(std::getline(f, line));   //@ R478
}

void file_buffer()
{
    std::filebuf buffer;
    static_cast<void>(buffer.open("raw.bin", std::ios::in | std::ios::out));   //@ windows:R350 windows:R350
    static_cast<void>(buffer.sputc('a'));
    static_cast<void>(buffer.sgetc());   //@ R478
}

void manipulators()
{
    std::fstream f{ "hex.txt" };
    std::int32_t value = 0;
    f >> value;
    f << std::hex << std::setw(4) << value;   //@ R478 windows:R352
}

template <typename Tag>
void through_template()
{
    std::fstream f{ "template.txt" };
    std::int32_t value = 0;
    f << sizeof(Tag);
    f >> value;   //@ R478
}

void use_template()
{
    through_template<char>();
    through_template<std::int32_t>();
}

void in_lambda()
{
    const auto task = []() {
        std::fstream f{ "lambda.txt" };
        std::int32_t value = 0;
        f << 2;
        f >> value;   //@ R478
        return value;
    };
    static_cast<void>(task());
}

void one_direction_modes()
{
    constexpr std::ios::openmode write_only = std::ios::out;
    std::int32_t                 value      = 0;

    std::fstream direct{ "out1.txt", std::ios::out };
    direct << 1;
    direct >> value;   //@ R478

    std::fstream copied = std::fstream("out2.txt", std::ios::out);
    copied << 2;
    copied >> value;   //@ R478

    std::fstream cast{ "out3.txt", static_cast<std::ios::openmode>(std::ios::out) };
    cast << 3;
    cast >> value;   //@ R478

    std::fstream named{ "out4.txt", write_only };
    named << 4;
    named >> value;   //@ R478
}

void after_end_of_file()
{
    std::fstream f{ "append.txt", std::ios::in | std::ios::out | std::ios::app };   //@ windows:R350 windows:R350 windows:R350 windows:R350
    std::string  line{};
    while (std::getline(f, line))
    {
    }
    f.clear();
    f << "tail\n";   //@ R478
}

void empty_file_header()
{
    std::fstream f{ "header.txt", std::ios::in | std::ios::out | std::ios::app };   //@ windows:R350 windows:R350 windows:R350 windows:R350
    if (f.peek() == std::fstream::traits_type::eof())
    {
        f.clear();
        f << "header\n";   //@ R478
    }
}

void failed_extraction()
{
    std::fstream f{ "number.txt" };
    std::int32_t value = 0;
    if (!(f >> value))
    {
        f.clear();
        f << 42;   //@ R478
    }
}
} // namespace corpus
