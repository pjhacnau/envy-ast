/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Extract.cpp
* Description: Reading the source around a finding, and lexing it.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Extract.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Columns a tab advances to, for display. */
        constexpr size_t kTabStop = 4U;

        /** @brief Longest file this will read, in bytes. */
        constexpr size_t kSizeLimit = 64U * 1024U * 1024U;

        /*
         *   The keywords of both languages in one list.
         *
         *   One list rather than two because the alternative is asking which
         *   language a file is in, and the honest answer for a header is *the
         *   one the unit including it was compiled as* — which is a property of
         *   a compile command this window does not have. Colouring `template` in
         *   a .c file is a miscolouring; going to look for the flags that would
         *   settle it would be this window deciding something about the code.
         */
        const char* const keywords[] = { "alignas",      "alignof",
                                         "and",          "asm",
                                         "auto",         "bitand",
                                         "bitor",        "bool",
                                         "break",        "case",
                                         "catch",        "char",
                                         "char16_t",     "char32_t",
                                         "char8_t",      "class",
                                         "compl",        "concept",
                                         "const",        "consteval",
                                         "constexpr",    "constinit",
                                         "const_cast",   "continue",
                                         "co_await",     "co_return",
                                         "co_yield",     "decltype",
                                         "default",      "delete",
                                         "do",           "double",
                                         "dynamic_cast", "else",
                                         "enum",         "explicit",
                                         "export",       "extern",
                                         "false",        "float",
                                         "for",          "friend",
                                         "goto",         "if",
                                         "inline",       "int",
                                         "long",         "mutable",
                                         "namespace",    "new",
                                         "noexcept",     "not",
                                         "nullptr",      "operator",
                                         "or",           "private",
                                         "protected",    "public",
                                         "register",     "reinterpret_cast",
                                         "requires",     "restrict",
                                         "return",       "short",
                                         "signed",       "sizeof",
                                         "static",       "static_assert",
                                         "static_cast",  "struct",
                                         "switch",       "template",
                                         "this",         "thread_local",
                                         "throw",        "true",
                                         "try",          "typedef",
                                         "typeid",       "typename",
                                         "union",        "unsigned",
                                         "using",        "virtual",
                                         "void",         "volatile",
                                         "wchar_t",      "while",
                                         "xor",          "_Alignas",
                                         "_Alignof",     "_Atomic",
                                         "_Bool",        "_Complex",
                                         "_Generic",     "_Imaginary",
                                         "_Noreturn",    "_Static_assert",
                                         "_Thread_local" };

        /**
         * @brief Whether a run of characters is a keyword of either language.
         * @param text  The line.
         * @param begin First byte of the run.
         * @param end   One past its last byte.
         * @return true when it is.
         */
        bool is_keyword(const std::string& text, size_t begin, size_t end)
        {
            const size_t width = end - begin;

            for (const char* const word : keywords)
            {
                if ((std::strlen(word) == width) &&
                    (std::memcmp(word, text.data() + begin, width) == 0))
                {
                    return true;
                }
            }

            return false;
        }

        /**
         * @brief Whether a byte may begin an identifier.
         * @param letter The byte.
         * @return true when it may.
         */
        bool starts_word(char letter)
        {
            const unsigned char byte = static_cast<unsigned char>(letter);

            return ((byte >= 'A') && (byte <= 'Z')) || ((byte >= 'a') && (byte <= 'z')) ||
                   (byte == '_') || (byte == '$') || (byte >= 0x80U);
        }

        /**
         * @brief Whether a byte may continue an identifier.
         * @param letter The byte.
         * @return true when it may.
         */
        bool continues_word(char letter)
        {
            const unsigned char byte = static_cast<unsigned char>(letter);

            return starts_word(letter) || ((byte >= '0') && (byte <= '9'));
        }

        /**
         * @brief Whether a byte is a decimal digit.
         * @param letter The byte.
         * @return true when it is.
         */
        bool is_digit(char letter)
        {
            return (letter >= '0') && (letter <= '9');
        }

        /**
         * @brief Cut the leading and trailing whitespace off a run of bytes.
         *
         * **The same characters the analyser trims, over the same bytes.** A
         * deviation record's anchor carries this string and the CLI compares it
         * against its own trim of the line, taken from the file as written — so
         * a tab in the middle of the line has to stay a tab here. Trimming the
         * copy this file expands tabs in would make every record this window
         * writes read as stale on the next run, which is the failure the check
         * exists to report and the last one to manufacture.
         *
         * @param buffer The file.
         * @param begin  First byte of the line.
         * @param end    One past its last byte.
         * @return What is left of it.
         */
        std::string trimmed(const std::string& buffer, size_t begin, size_t end)
        {
            static const char* const kSpace = " \t\r\n";

            while ((begin < end) && (std::strchr(kSpace, buffer[begin]) != nullptr) &&
                   (buffer[begin] != '\0'))
            {
                ++begin;
            }

            while ((end > begin) && (std::strchr(kSpace, buffer[end - 1U]) != nullptr) &&
                   (buffer[end - 1U] != '\0'))
            {
                --end;
            }

            return buffer.substr(begin, end - begin);
        }
    } // namespace

    void Extract::Clear()
    {
        lines.clear();
        problem.clear();
        focus_text.clear();

        focus  = 0U;
        digits = 1U;
    }

    bool Extract::ReadWholeFile(const std::filesystem::path& file, std::string& into)
    {
        std::error_code error;

        const std::uintmax_t size = std::filesystem::file_size(file, error);

        if (error)
        {
            return false;
        }

        if (size > kSizeLimit)
        {
            return false;
        }

        std::ifstream stream(file, std::ios::binary);

        if (!stream.is_open())
        {
            return false;
        }

        into.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());

        return true;
    }

    std::string Extract::LineText(const std::string& buffer, size_t begin, size_t end)
    {
        std::string text;

        text.reserve(end - begin);

        size_t column = 0U;
        size_t stop   = 0U;
        size_t pad    = 0U;

        for (size_t i = begin; i < end; ++i)
        {
            if (buffer[i] == '\t')
            {
                stop = ((column / kTabStop) + 1U) * kTabStop;
                pad  = stop - column;

                text.append(pad, ' ');
                column = stop;

                continue;
            }

            text.push_back(buffer[i]);
            ++column;
        }

        return text;
    }

    void Extract::Tokenize(const std::string& text, bool& open_comment, std::vector<Span>& into)
    {
        const size_t size = text.size();

        size_t at      = 0U;
        size_t begin   = 0U;
        char   quote   = '\0';
        Token  kind    = Token::Plain;
        bool   hash    = false;
        bool   pending = false;
        bool   include = false;

        into.clear();

        /* A directive is decided from the first character that is not a space,
           and it colours only the hash and the word after it: what follows is
           an expression, a header name or a macro body, and all three read
           better lexed as themselves. `pending` is what carries the hash across
           the space between it and its word, which `#  include` really does
           write and which reading the previous span would get wrong. */
        while ((at < size) && ((text[at] == ' ') || (text[at] == '\t')))
        {
            ++at;
        }

        if (!open_comment && (at < size) && (text[at] == '#'))
        {
            hash = true;
        }

        at = 0U;

        while (at < size)
        {
            begin = at;

            if (open_comment)
            {
                while (at < size)
                {
                    if (((at + 1U) < size) && (text[at] == '*') && (text[at + 1U] == '/'))
                    {
                        at += 2U;
                        open_comment = false;

                        break;
                    }

                    ++at;
                }

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Comment });

                continue;
            }

            const char letter = text[at];

            /* A line comment, and a block one, in that order: both open on a
               slash and only the second character tells them apart. */
            if ((letter == '/') && ((at + 1U) < size) && (text[at + 1U] == '/'))
            {
                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(size),
                                     Token::Comment });

                return;
            }

            if ((letter == '/') && ((at + 1U) < size) && (text[at + 1U] == '*'))
            {
                /* The opener is consumed here and the span starts on it, which
                   is two separate reasons in one line. A span that began after
                   it left those two characters covered by nothing at all, and
                   nothing at all is what got drawn — a comment with no opener,
                   which is what a capture of a real file showed. And the scan
                   for the terminator has to start past the opener, or the one
                   in a bare block comment written as a slash, star, slash
                   closes it on its own star. */
                at += 2U;
                open_comment = true;

                while (at < size)
                {
                    if (((at + 1U) < size) && (text[at] == '*') && (text[at + 1U] == '/'))
                    {
                        at += 2U;
                        open_comment = false;

                        break;
                    }

                    ++at;
                }

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Comment });

                continue;
            }

            if ((letter == '"') || (letter == '\''))
            {
                quote = letter;
                ++at;

                while (at < size)
                {
                    if ((text[at] == '\\') && ((at + 1U) < size))
                    {
                        at += 2U;

                        continue;
                    }

                    if (text[at] == quote)
                    {
                        ++at;

                        break;
                    }

                    ++at;
                }

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Text });

                continue;
            }

            /* An angled header name, which is a literal only because an include
               opened the line. Anywhere else the same characters are two
               comparisons, and colouring them as a string is how a highlighter
               starts telling a reader something untrue. */
            if (include && (letter == '<'))
            {
                while ((at < size) && (text[at] != '>'))
                {
                    ++at;
                }

                if (at < size)
                {
                    ++at;
                }

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Text });

                continue;
            }

            if (is_digit(letter) ||
                ((letter == '.') && ((at + 1U) < size) && is_digit(text[at + 1U])))
            {
                /* Taken as one run to the end of what a number may hold, the
                   exponent's sign included, rather than parsed into a value: a
                   number's value is not something this window has any business
                   working out. */
                while (at < size)
                {
                    if (((text[at] == '+') || (text[at] == '-')) && (at > begin) &&
                        ((text[at - 1U] == 'e') || (text[at - 1U] == 'E') ||
                         (text[at - 1U] == 'p') || (text[at - 1U] == 'P')))
                    {
                        ++at;

                        continue;
                    }

                    if (!continues_word(text[at]) && (text[at] != '.'))
                    {
                        break;
                    }

                    ++at;
                }

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Number });

                continue;
            }

            if (starts_word(letter))
            {
                while ((at < size) && continues_word(text[at]))
                {
                    ++at;
                }

                kind = Token::Plain;

                if (pending)
                {
                    kind    = Token::Preprocessor;
                    pending = false;
                    include = ((at - begin) == 7U) &&
                              (std::memcmp("include", text.data() + begin, 7U) == 0);
                }
                else if (is_keyword(text, begin, at))
                {
                    kind = Token::Keyword;
                }
                else if ((at < size) && (text[at] == '('))
                {
                    kind = Token::Function;
                }

                into.push_back(
                    Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at), kind });

                continue;
            }

            if ((letter == ' ') || (letter == '\t') || (letter == '\r'))
            {
                while ((at < size) &&
                       ((text[at] == ' ') || (text[at] == '\t') || (text[at] == '\r')))
                {
                    ++at;
                }

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Plain });

                continue;
            }

            ++at;

            if (hash && (letter == '#'))
            {
                pending = true;

                into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                     Token::Preprocessor });

                continue;
            }

            into.push_back(Span{ static_cast<uint32_t>(begin), static_cast<uint32_t>(at),
                                 Token::Punctuation });
        }
    }

    bool Extract::Open(const std::filesystem::path& file, uint32_t line, uint32_t context)
    {
        Clear();

        focus = line;

        if (line == 0U)
        {
            problem = "The report gives no line for this finding, so there is nothing to show.";

            return false;
        }

        std::error_code error;

        if (!std::filesystem::exists(file, error))
        {
            problem =
                "This file is not where the run found it, so the extract cannot be shown.";

            return false;
        }

        std::string buffer;

        if (!ReadWholeFile(file, buffer))
        {
            problem = "This file could not be read, so the extract cannot be shown.";

            return false;
        }

        const uint32_t first = (line > context) ? (line - context) : 1U;
        const uint32_t last  = line + context;

        /* One pass over the whole file, because line 1 204 cannot be reached
           without passing the 1 203 before it. What the pass is for besides
           counting newlines is the block-comment state at the head of each line
           that will be shown -- the one thing a line cannot decide about itself. */
        bool     open_comment = false;
        bool     reached      = false;
        bool     ended        = false;
        uint32_t number       = 1U;
        size_t   begin        = 0U;
        size_t   end          = 0U;
        size_t   cut          = 0U;

        SourceLine entry;

        while (!ended && (number <= last))
        {
            end = buffer.find('\n', begin);

            if (end == std::string::npos)
            {
                end   = buffer.size();
                ended = true;
            }

            cut = end;

            if ((cut > begin) && (buffer[cut - 1U] == '\r'))
            {
                --cut;
            }

            entry.text = LineText(buffer, begin, cut);

            /* Every line is lexed, shown or not: the state that carries forward
               is produced by the lexing, so skipping one would lose it. */
            Tokenize(entry.text, open_comment, entry.spans);

            if (number >= first)
            {
                entry.number = number;

                lines.push_back(entry);
            }

            if (number == line)
            {
                focus_text = trimmed(buffer, begin, cut);
                reached    = true;
            }

            ++number;
            begin = end + 1U;

            /* A file that ends with a newline ends there. Stepping past it left
               `begin == buffer.size()`, which `find` answers with npos and the
               branch above turns into one more empty line — so a ten-line file
               reported eleven, and a report naming line 11 was answered with a
               blank line instead of *this file has changed since the run*. The
               staleness guard that answer feeds is the whole point of it. */
            if (begin >= buffer.size())
            {
                ended = true;
            }
        }

        if (!reached)
        {
            lines.clear();

            problem = "This file is shorter than the line the report names, so it is not the "
                      "file the run read.";

            return false;
        }

        char widest[16];

        std::snprintf(widest, sizeof(widest), "%u", static_cast<unsigned>(lines.back().number));
        digits = static_cast<uint32_t>(std::strlen(widest));

        return true;
    }
} // namespace envy_ast::ui
