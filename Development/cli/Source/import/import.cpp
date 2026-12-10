/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: import.cpp
* Description: MSBuild project reading, property expansion and MSVC-to-Clang
*              flag translation.
*
* Comment: The XML reader here is deliberately small and deliberately private.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "import.hpp"

#include <cstddef>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <glaze/glaze.hpp>

#include <sourcetext/sourcetext.hpp>

namespace fs = std::filesystem;

namespace envy_ast
{
    namespace
    {
        /* ------------------------------------------------------------------ */
        /*  A very small XML tree                                             */
        /* ------------------------------------------------------------------ */

        struct XmlNode
        {
            std::string                                      name;
            std::vector<std::pair<std::string, std::string>> attributes;
            std::string                                      text;
            std::vector<XmlNode>                             children;

            const std::string* attribute(const std::string& key) const
            {
                for (const std::pair<std::string, std::string>& entry : attributes)
                {
                    if (entry.first == key)
                    {
                        return &entry.second;
                    }
                }

                return nullptr;
            }
        };

        std::string decode_entities(const std::string& text)
        {
            std::string out;
            std::size_t i = 0U;

            out.reserve(text.size());
            while (i < text.size())
            {
                if (text[i] != '&')
                {
                    out += text[i];
                    ++i;
                    continue;
                }

                const std::size_t end = text.find(';', i);
                if (end == std::string::npos)
                {
                    out += text[i];
                    ++i;
                    continue;
                }

                const std::string name = text.substr(i + 1U, end - i - 1U);
                if (name == "amp")
                {
                    out += '&';
                }
                else if (name == "lt")
                {
                    out += '<';
                }
                else if (name == "gt")
                {
                    out += '>';
                }
                else if (name == "quot")
                {
                    out += '"';
                }
                else if (name == "apos")
                {
                    out += '\'';
                }
                else
                {
                    // Not one of the five the format needs; keep it verbatim
                    // rather than invent a translation.
                    out += text.substr(i, end - i + 1U);
                }

                i = end + 1U;
            }

            return out;
        }

        void skip_space(const std::string& text, std::size_t& i)
        {
            while ((i < text.size()) && ((text[i] == ' ') || (text[i] == '\t') ||
                                         (text[i] == '\r') || (text[i] == '\n')))
            {
                ++i;
            }
        }

        // Skips <?...?>, <!--...-->, <!...>. Returns false only on an unterminated one.
        bool skip_non_element(const std::string& text, std::size_t& i, bool& skipped)
        {
            skipped = false;
            if ((i + 1U >= text.size()) || (text[i] != '<'))
            {
                return true;
            }

            std::size_t end = std::string::npos;
            if (text.compare(i, 4U, "<!--") == 0)
            {
                end = text.find("-->", i + 4U);
                if (end == std::string::npos)
                {
                    return false;
                }
                i       = end + 3U;
                skipped = true;
            }
            else if ((text[i + 1U] == '?') || (text[i + 1U] == '!'))
            {
                end = text.find('>', i);
                if (end == std::string::npos)
                {
                    return false;
                }
                i       = end + 1U;
                skipped = true;
            }

            return true;
        }

        bool is_name_char(char c)
        {
            return (std::isalnum(static_cast<unsigned char>(c)) != 0) || (c == '_') ||
                   (c == '-') || (c == ':') || (c == '.');
        }

        bool parse_element(const std::string& text, std::size_t& i, XmlNode& node);

        // Reads children and text until the matching close tag.
        bool parse_content(const std::string& text, std::size_t& i, XmlNode& node)
        {
            std::string collected;
            bool        skipped = false;

            for (;;)
            {
                if (i >= text.size())
                {
                    return false; // unterminated element
                }

                if (text[i] != '<')
                {
                    collected += text[i];
                    ++i;
                    continue;
                }

                if (text.compare(i, 2U, "</") == 0)
                {
                    const std::size_t end = text.find('>', i);
                    if (end == std::string::npos)
                    {
                        return false;
                    }
                    i         = end + 1U;
                    node.text = decode_entities(collected);
                    return true;
                }

                if (!skip_non_element(text, i, skipped))
                {
                    return false;
                }
                if (skipped)
                {
                    continue;
                }

                XmlNode child;
                if (!parse_element(text, i, child))
                {
                    return false;
                }
                node.children.push_back(std::move(child));
            }
        }

        bool parse_element(const std::string& text, std::size_t& i, XmlNode& node)
        {
            if ((i >= text.size()) || (text[i] != '<'))
            {
                return false;
            }
            ++i;

            const std::size_t name_start = i;
            while ((i < text.size()) && is_name_char(text[i]))
            {
                ++i;
            }
            if (i == name_start)
            {
                return false;
            }
            node.name = text.substr(name_start, i - name_start);

            // Attributes.
            for (;;)
            {
                skip_space(text, i);
                if (i >= text.size())
                {
                    return false;
                }

                if (text.compare(i, 2U, "/>") == 0)
                {
                    i += 2U;
                    return true; // self-closing: no content
                }

                if (text[i] == '>')
                {
                    ++i;
                    return parse_content(text, i, node);
                }

                const std::size_t key_start = i;
                while ((i < text.size()) && is_name_char(text[i]))
                {
                    ++i;
                }
                if (i == key_start)
                {
                    return false;
                }
                const std::string key = text.substr(key_start, i - key_start);

                skip_space(text, i);
                if ((i >= text.size()) || (text[i] != '='))
                {
                    return false;
                }
                ++i;
                skip_space(text, i);

                if ((i >= text.size()) || ((text[i] != '"') && (text[i] != '\'')))
                {
                    return false;
                }
                const char        quote       = text[i];
                const std::size_t value_start = ++i;
                while ((i < text.size()) && (text[i] != quote))
                {
                    ++i;
                }
                if (i >= text.size())
                {
                    return false;
                }
                node.attributes.emplace_back(
                    key, decode_entities(text.substr(value_start, i - value_start)));
                ++i;
            }
        }

        bool parse_xml(const std::string& text, XmlNode& root)
        {
            std::size_t i       = 0U;
            bool        skipped = false;

            for (;;)
            {
                skip_space(text, i);
                if (i >= text.size())
                {
                    return false; // no root element
                }
                if (text[i] != '<')
                {
                    return false;
                }

                if (!skip_non_element(text, i, skipped))
                {
                    return false;
                }
                if (!skipped)
                {
                    return parse_element(text, i, root);
                }
            }
        }

        /* ------------------------------------------------------------------ */
        /*  Files                                                             */
        /* ------------------------------------------------------------------ */

        bool read_file(const std::string& path, std::string& out)
        {
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                return false;
            }

            std::ostringstream buffer;
            buffer << stream.rdbuf();
            out = buffer.str();

            // MSBuild writes a UTF-8 BOM; it is not part of the first tag.
            if ((out.size() >= 3U) && (static_cast<unsigned char>(out[0]) == 0xEFU) &&
                (static_cast<unsigned char>(out[1]) == 0xBBU) &&
                (static_cast<unsigned char>(out[2]) == 0xBFU))
            {
                out.erase(0U, 3U);
            }

            return true;
        }

        /* ------------------------------------------------------------------ */
        /*  MSBuild property expansion                                        */
        /* ------------------------------------------------------------------ */

        struct Properties
        {
            std::vector<std::pair<std::string, std::string>> entries;

            void set(const std::string& key, const std::string& value)
            {
                for (std::pair<std::string, std::string>& entry : entries)
                {
                    if (entry.first == key)
                    {
                        entry.second = value;
                        return;
                    }
                }

                entries.emplace_back(key, value);
            }

            const std::string* get(const std::string& key) const
            {
                for (const std::pair<std::string, std::string>& entry : entries)
                {
                    if (entry.first == key)
                    {
                        return &entry.second;
                    }
                }

                return nullptr;
            }
        };

        /*
         *   Expand $(Name) against the properties gathered so far.
         *
         *   An unknown property expands to nothing, which is what MSBuild itself
         *   does — but unlike MSBuild we say so, because an include directory
         *   that silently became the empty string is a directory the compiler
         *   will not search and nobody will notice.
         */
        std::string expand(const std::string& text, const Properties& properties,
                           std::vector<std::string>* unknown)
        {
            std::string out;
            std::size_t i = 0U;

            out.reserve(text.size());
            while (i < text.size())
            {
                if ((text[i] == '$') && ((i + 1U) < text.size()) && (text[i + 1U] == '('))
                {
                    const std::size_t end = text.find(')', i + 2U);
                    if (end == std::string::npos)
                    {
                        out += text[i];
                        ++i;
                        continue;
                    }

                    const std::string  name = text.substr(i + 2U, end - i - 2U);
                    const std::string* held = properties.get(name);
                    if (held != nullptr)
                    {
                        out += *held;
                    }
                    else if (unknown != nullptr)
                    {
                        if (std::find(unknown->begin(), unknown->end(), name) == unknown->end())
                        {
                            unknown->push_back(name);
                        }
                    }

                    i = end + 1U;
                    continue;
                }

                out += text[i];
                ++i;
            }

            return out;
        }

        // MSBuild's "and whatever the parent had" token. It has no meaning outside
        // an evaluation we are not performing, so it is removed rather than kept.
        std::string strip_inherit(const std::string& text)
        {
            std::string out;
            std::size_t i = 0U;

            while (i < text.size())
            {
                if ((text[i] == '%') && ((i + 1U) < text.size()) && (text[i + 1U] == '('))
                {
                    const std::size_t end = text.find(')', i + 2U);
                    if (end != std::string::npos)
                    {
                        i = end + 1U;
                        continue;
                    }
                }

                out += text[i];
                ++i;
            }

            return out;
        }

        std::vector<std::string> split_list(const std::string& text)
        {
            std::vector<std::string> parts;
            std::string              current;

            for (const char c : text)
            {
                if ((c == ';') || (c == ','))
                {
                    if (!current.empty())
                    {
                        parts.push_back(current);
                    }
                    current.clear();
                }
                else
                {
                    current += c;
                }
            }
            if (!current.empty())
            {
                parts.push_back(current);
            }

            return parts;
        }

        std::string trim(const std::string& text)
        {
            std::size_t first = 0U;
            std::size_t last  = text.size();

            while ((first < last) &&
                   (std::isspace(static_cast<unsigned char>(text[first])) != 0))
            {
                ++first;
            }
            while ((last > first) &&
                   (std::isspace(static_cast<unsigned char>(text[last - 1U])) != 0))
            {
                --last;
            }

            return text.substr(first, last - first);
        }

        /* ------------------------------------------------------------------ */
        /*  Conditions                                                        */
        /* ------------------------------------------------------------------ */

        /*
         *   Only the one condition shape that carries compile settings is
         *   understood: '$(Configuration)|$(Platform)'=='Release|x64'. Anything
         *   else is treated as not matching, which is the safe direction — a
         *   group wrongly skipped shows up as missing settings, where a group
         *   wrongly applied shows up as a database describing another build.
         */
        bool condition_matches(const std::string& condition, const Properties& properties)
        {
            if (trim(condition).empty())
            {
                return true; // unconditional
            }

            const std::size_t op = condition.find("==");
            if (op == std::string::npos)
            {
                return false;
            }

            std::string left  = trim(condition.substr(0U, op));
            std::string right = trim(condition.substr(op + 2U));

            const auto unquote = [](std::string& value)
            {
                if ((value.size() >= 2U) && (value.front() == '\'') && (value.back() == '\''))
                {
                    value = value.substr(1U, value.size() - 2U);
                }
            };
            unquote(left);
            unquote(right);

            return expand(left, properties, nullptr) == expand(right, properties, nullptr);
        }

        /* ------------------------------------------------------------------ */
        /*  MSVC to Clang                                                     */
        /* ------------------------------------------------------------------ */

        std::string standard_flag(const std::string& value, bool c_language)
        {
            const std::string lowered = [&value]
            {
                std::string out = value;
                std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c)
                               { return static_cast<char>(std::tolower(c)); });
                return out;
            }();

            if (c_language)
            {
                if (lowered == "stdc11")
                {
                    return "-std=c11";
                }
                if (lowered == "stdc17")
                {
                    return "-std=c17";
                }
                if (lowered == "stdclatest")
                {
                    return "-std=c23";
                }

                return std::string();
            }

            if (lowered == "stdcpp14")
            {
                return "-std=c++14";
            }
            if (lowered == "stdcpp17")
            {
                return "-std=c++17";
            }
            if (lowered == "stdcpp20")
            {
                return "-std=c++20";
            }
            if (lowered == "stdcpp23")
            {
                return "-std=c++23";
            }
            if (lowered == "stdcpplatest")
            {
                return "-std=c++23";
            }

            return std::string();
        }

        std::string target_triple(const std::string& platform)
        {
            if ((platform == "x64") || (platform == "X64"))
            {
                return "x86_64-pc-windows-msvc";
            }
            if ((platform == "Win32") || (platform == "x86"))
            {
                return "i386-pc-windows-msvc";
            }
            if (platform == "ARM64")
            {
                return "aarch64-pc-windows-msvc";
            }
            if (platform == "ARM")
            {
                return "arm-pc-windows-msvc";
            }

            return std::string();
        }

        /*
         *   Translate the AdditionalOptions the analyser can act on, and say
         *   nothing about the rest.
         *
         *   Most MSVC switches describe code generation — /O2, /GL, /Gy — which
         *   changes nothing a syntax tree can see, so passing them through would
         *   only give Clang something to reject. The ones kept are those that
         *   change *what the program means*: another define, another include
         *   path, another language level.
         */
        void translate_options(const std::string& options, std::vector<std::string>& out)
        {
            const std::vector<std::string> parts = [&options]
            {
                std::vector<std::string> words;
                std::string              current;
                bool                     quoted = false;

                for (const char c : options)
                {
                    if (c == '"')
                    {
                        quoted = !quoted;
                        continue;
                    }
                    if (!quoted && ((c == ' ') || (c == '\t')))
                    {
                        if (!current.empty())
                        {
                            words.push_back(current);
                        }
                        current.clear();
                        continue;
                    }
                    current += c;
                }
                if (!current.empty())
                {
                    words.push_back(current);
                }

                return words;
            }();

            for (const std::string& part : parts)
            {
                if (part.size() < 2U)
                {
                    continue;
                }

                const char        lead = part[0];
                const std::string body = part.substr(2U);
                if ((lead != '/') && (lead != '-'))
                {
                    continue;
                }

                if ((part[1] == 'D') && !body.empty())
                {
                    out.push_back("-D" + body);
                }
                else if ((part[1] == 'I') && !body.empty())
                {
                    out.push_back("-I" + body);
                }
                else if ((part[1] == 'U') && !body.empty())
                {
                    out.push_back("-U" + body);
                }
            }
        }

        /* ------------------------------------------------------------------ */
        /*  Project evaluation                                                */
        /* ------------------------------------------------------------------ */

        struct CompileSettings
        {
            std::vector<std::string> includes;
            std::vector<std::string> external_includes;
            std::vector<std::string> defines;
            std::string              language_standard;
            std::string              language_standard_c;
            std::string              options;
        };

        void absorb_clcompile(const XmlNode& node, const Properties& properties,
                              CompileSettings& settings, std::vector<std::string>* unknown)
        {
            std::vector<std::string> parts;
            std::string              value;

            for (const XmlNode& child : node.children)
            {
                value = strip_inherit(expand(child.text, properties, unknown));

                if (child.name == "AdditionalIncludeDirectories")
                {
                    parts = split_list(value);
                    for (const std::string& part : parts)
                    {
                        if (!trim(part).empty())
                        {
                            settings.includes.push_back(trim(part));
                        }
                    }
                }
                else if (child.name == "ExternalIncludeDirectories")
                {
                    // MSVC's own notion of "not my code" (/external:I, VS 16.10+),
                    // and it maps exactly onto -isystem. Worth reading even though
                    // few projects set it: a header reached this way is excluded
                    // from reporting by the same mechanism the analyser already
                    // uses for system headers. Where a project does not set it,
                    // everything arrives as /I and the answer is --no-report on the
                    // analyse that follows.
                    parts = split_list(value);
                    for (const std::string& part : parts)
                    {
                        if (!trim(part).empty())
                        {
                            settings.external_includes.push_back(trim(part));
                        }
                    }
                }
                else if (child.name == "PreprocessorDefinitions")
                {
                    parts = split_list(value);
                    for (const std::string& part : parts)
                    {
                        if (!trim(part).empty())
                        {
                            settings.defines.push_back(trim(part));
                        }
                    }
                }
                else if (child.name == "LanguageStandard")
                {
                    settings.language_standard = trim(value);
                }
                else if (child.name == "LanguageStandard_C")
                {
                    settings.language_standard_c = trim(value);
                }
                else if (child.name == "AdditionalOptions")
                {
                    settings.options += " " + value;
                }
            }
        }

        bool is_cpp_source(const std::string& path)
        {
            const std::string extension = fs::path(path).extension().string();

            return (extension == ".cpp") || (extension == ".cc") || (extension == ".cxx") ||
                   (extension == ".c++") || (extension == ".CPP");
        }

        /*
         *   How deep a chain of imports is followed before giving up.
         *
         *   Not a correctness limit — a real chain is two or three deep — but a
         *   guard against an import graph that is broken in a way the cycle check
         *   cannot see, since a project may legally import the same file twice by
         *   two different spellings of its path.
         */
        constexpr std::size_t max_import_depth = 32U;

        /*
         *   The imports that are Microsoft's rather than the project's. They carry
         *   toolchain defaults, they live under the Visual Studio installation, and
         *   following them would drag in the whole MSBuild target system for
         *   nothing an analyser can use. Skipped silently, because naming them
         *   would bury the one import that matters under noise present in every
         *   project ever generated.
         */
        bool is_toolchain_import(const std::string& path)
        {
            return (path.find("Microsoft.Cpp") != std::string::npos) ||
                   (path.find("VCTargetsPath") != std::string::npos) ||
                   (path.find("MSBuildExtensionsPath") != std::string::npos) ||
                   (path.find("MSBuildToolsPath") != std::string::npos);
        }

        /*
         *   A top-level element, together with the file it was written in.
         *
         *   The file has to travel with the element and cannot be recovered later:
         *   $(MSBuildThisFileDirectory) means "beside the file holding this text",
         *   and the passes below expand that text long after the walk has left the
         *   file. Carrying only the elements produced exactly the failure this
         *   module exists to prevent — an include path that resolved against the
         *   project directory instead of the property sheet's, pointing at a real
         *   directory that was the wrong one, with nothing to show it.
         */
        struct FlatElement
        {
            XmlNode     node;
            std::string this_file_directory;
            std::string this_file_name;
        };

        void flatten_project(const XmlNode& project, const fs::path& file,
                             Properties& properties, ImportResult& result,
                             std::vector<std::string>& visiting, std::size_t depth,
                             std::vector<FlatElement>& out);

        /*
         *   Follow one <Import Project="..."/>.
         *
         *   The path is resolved against the *importing* file's directory, which is
         *   what MSBuild does and what makes a chain of property sheets in sibling
         *   directories work at all.
         */
        void follow_import(const XmlNode& node, const fs::path& file, Properties& properties,
                           ImportResult& result, std::vector<std::string>& visiting,
                           std::size_t depth, std::vector<FlatElement>& out)
        {
            const std::string* attribute = node.attribute("Project");
            if (attribute == nullptr)
            {
                return;
            }

            const std::string* condition = node.attribute("Condition");
            if ((condition != nullptr) && !condition_matches(*condition, properties))
            {
                return;
            }

            const std::string expanded = expand(*attribute, properties, nullptr);
            if (expanded.empty() || is_toolchain_import(expanded))
            {
                return;
            }

            const auto give_up = [&](const std::string& why)
            {
                const std::string note = expanded + " (" + why + ")";
                if (std::find(result.unresolved_imports.begin(),
                              result.unresolved_imports.end(),
                              note) == result.unresolved_imports.end())
                {
                    result.unresolved_imports.push_back(note);
                }
            };

            if (depth >= max_import_depth)
            {
                give_up("import chain too deep");
                return;
            }

            std::error_code ec;
            fs::path        target(expanded);
            if (target.is_relative())
            {
                target = file.parent_path() / target;
            }
            target = target.lexically_normal();

            if (!fs::exists(target, ec))
            {
                // MSBuild treats a missing import as an error; here it is a warning,
                // because the useful answer is the database for everything that *did*
                // resolve, plus the name of what did not.
                give_up("not found");
                return;
            }

            const std::string key = target.string();
            if (std::find(visiting.begin(), visiting.end(), key) != visiting.end())
            {
                give_up("already being imported — cycle");
                return;
            }

            std::string text;
            if (!read_file(key, text))
            {
                give_up("could not be read");
                return;
            }

            // Its paths become std::filesystem paths, which under the UTF-8 process
            // code page throw on bytes that are not UTF-8.
            if (!is_valid_utf8(text))
            {
                give_up("not UTF-8, which is how envy-ast reads a property sheet");
                return;
            }

            XmlNode imported;
            if (!parse_xml(text, imported))
            {
                give_up("not readable as XML");
                return;
            }

            visiting.push_back(key);
            flatten_project(imported, target, properties, result, visiting, depth + 1U, out);
            visiting.pop_back();

            if (std::find(result.followed_imports.begin(), result.followed_imports.end(),
                          key) == result.followed_imports.end())
            {
                result.followed_imports.push_back(key);
            }
        }

        /*
         *   Walk one project's top-level elements in order, splicing in whatever its
         *   imports hold at the position each import was written.
         *
         *   Properties are evaluated *during* the walk and not in a pass afterwards,
         *   because an import's path may name one — $(SolutionDir)common.props is
         *   the ordinary case — and a property set after the import must not be
         *   visible to it.
         */
        void flatten_project(const XmlNode& project, const fs::path& file,
                             Properties& properties, ImportResult& result,
                             std::vector<std::string>& visiting, std::size_t depth,
                             std::vector<FlatElement>& out)
        {
            // Well-known and per-file: an import written as
            // $(MSBuildThisFileDirectory)x.props means "beside *this* file", so it
            // has to be re-set for each file entered and restored on the way out.
            const std::string* held  = properties.get("MSBuildThisFileDirectory");
            const std::string  saved = (held != nullptr) ? *held : std::string();

            properties.set("MSBuildThisFileDirectory", file.parent_path().string() + "\\");
            properties.set("MSBuildThisFileName", file.stem().string());

            for (const XmlNode& child : project.children)
            {
                if (child.name == "Import")
                {
                    follow_import(child, file, properties, result, visiting, depth, out);
                    continue;
                }

                if (child.name == "ImportGroup")
                {
                    const std::string* condition = child.attribute("Condition");
                    if ((condition != nullptr) && !condition_matches(*condition, properties))
                    {
                        continue;
                    }

                    for (const XmlNode& nested : child.children)
                    {
                        if (nested.name == "Import")
                        {
                            follow_import(nested, file, properties, result, visiting, depth,
                                          out);
                        }
                    }
                    continue;
                }

                // Properties take effect where they are written, so that an import
                // below this point can use them.
                if (child.name == "PropertyGroup")
                {
                    const std::string* condition = child.attribute("Condition");
                    if ((condition == nullptr) || condition_matches(*condition, properties))
                    {
                        for (const XmlNode& entry : child.children)
                        {
                            const std::string* entry_condition = entry.attribute("Condition");
                            if ((entry_condition != nullptr) &&
                                !condition_matches(*entry_condition, properties))
                            {
                                continue;
                            }

                            properties.set(entry.name, expand(entry.text, properties, nullptr));
                        }
                    }
                }

                out.push_back(FlatElement{ child, file.parent_path().string() + "\\",
                                           file.stem().string() });
            }

            properties.set("MSBuildThisFileDirectory", saved);
        }

        void collect_configurations(const XmlNode& node, std::vector<std::string>& out)
        {
            if (node.name == "ProjectConfiguration")
            {
                const std::string* include = node.attribute("Include");
                if ((include != nullptr) &&
                    (std::find(out.begin(), out.end(), *include) == out.end()))
                {
                    out.push_back(*include);
                }
            }

            for (const XmlNode& child : node.children)
            {
                collect_configurations(child, out);
            }
        }
    } // namespace

    /*
     *   One compile_commands.json entry.
     *
     *   The member names are the compilation-database format's, read by Clang's
     *   own JSONCompilationDatabase, so they are not ours to tidy into house
     *   style. It lives at namespace scope and not inside the function that uses
     *   it, nor in an anonymous namespace: glaze reflects on the member names,
     *   and a local or internal-linkage type trips MSVC C7631 in its get_name
     *   machinery — the same trap report.cpp records for its SARIF types.
     */
    struct CompilationDatabaseEntry
    {
        std::string              directory;
        std::string              file;
        std::vector<std::string> arguments;
    };

    /* ---------------------------------------------------------------------- */

    ImportResult import_msbuild(const std::string& path, const std::string& configuration,
                                const std::string& platform)
    {
        ImportResult    result;
        std::error_code ec;
        std::string     encoding_problem;

        const fs::path project_path = fs::absolute(fs::path(path), ec).lexically_normal();
        if (ec || !fs::exists(project_path, ec))
        {
            result.failed = true;
            result.error  = "'" + path + "' does not exist.";
            return result;
        }

        // A solution is a list of projects; import each and concatenate. The
        // format is not XML, so it is read line by line for its Project() lines.
        if (project_path.extension() == ".sln")
        {
            std::string text;
            if (!read_file(project_path.string(), text))
            {
                result.failed = true;
                result.error  = "could not read '" + path + "'.";
                return result;
            }

            // Every path in it becomes a std::filesystem path, which under the
            // UTF-8 process code page throws on anything else. Visual Studio
            // writes UTF-8; a file that is not is refused.
            encoding_problem = utf8_problem(text);
            if (!encoding_problem.empty())
            {
                result.failed = true;
                result.error  = "'" + path + "' could not be read: " + encoding_problem + ".";
                return result;
            }

            std::istringstream lines(text);
            std::string        line;
            std::size_t        quote = 0U;
            while (std::getline(lines, line))
            {
                if (line.compare(0U, 8U, "Project(") != 0)
                {
                    continue;
                }

                // Project("{GUID}") = "Name", "Relative\Path.vcxproj", "{GUID}"
                std::vector<std::string> fields;
                quote = 0U;
                for (;;)
                {
                    const std::size_t open = line.find('"', quote);
                    if (open == std::string::npos)
                    {
                        break;
                    }
                    const std::size_t close = line.find('"', open + 1U);
                    if (close == std::string::npos)
                    {
                        break;
                    }
                    fields.push_back(line.substr(open + 1U, close - open - 1U));
                    quote = close + 1U;
                }

                for (const std::string& field : fields)
                {
                    if (fs::path(field).extension() != ".vcxproj")
                    {
                        continue;
                    }

                    const fs::path child =
                        (project_path.parent_path() / fs::path(field)).lexically_normal();
                    ImportResult one = import_msbuild(child.string(), configuration, platform);

                    for (const ImportedUnit& unit : one.units)
                    {
                        result.units.push_back(unit);
                    }
                    for (const std::string& entry : one.projects)
                    {
                        result.projects.push_back(entry);
                    }
                    for (const std::string& entry : one.unresolved_imports)
                    {
                        result.unresolved_imports.push_back(entry);
                    }
                    for (const std::string& entry : one.followed_imports)
                    {
                        result.followed_imports.push_back(entry);
                    }
                    for (const std::string& entry : one.warnings)
                    {
                        result.warnings.push_back(entry);
                    }
                    for (const std::string& entry : one.available)
                    {
                        if (std::find(result.available.begin(), result.available.end(),
                                      entry) == result.available.end())
                        {
                            result.available.push_back(entry);
                        }
                    }
                    if (one.failed)
                    {
                        result.warnings.push_back("project '" + child.string() +
                                                  "' was not imported: " + one.error);
                    }
                    else
                    {
                        result.configuration = one.configuration;
                        result.platform      = one.platform;
                    }
                }
            }

            if (result.units.empty())
            {
                result.failed = true;
                result.error  = "no C or C++ sources came out of '" + path + "'.";
            }

            return result;
        }

        std::string text;
        if (!read_file(project_path.string(), text))
        {
            result.failed = true;
            result.error  = "could not read '" + path + "'.";
            return result;
        }

        // As for a solution above: a path read out of bytes that are not UTF-8
        // throws rather than naming a file.
        encoding_problem = utf8_problem(text);
        if (!encoding_problem.empty())
        {
            result.failed = true;
            result.error  = "'" + path + "' could not be read: " + encoding_problem + ".";
            return result;
        }

        XmlNode root;
        if (!parse_xml(text, root))
        {
            result.failed = true;
            result.error  = "'" + path + "' is not readable as XML.";
            return result;
        }

        result.projects.push_back(project_path.string());
        collect_configurations(root, result.available);

        /*
         *   Decide which configuration|platform to evaluate for.
         *
         *   Anything the caller named is a filter, not a suggestion. Of what is
         *   left, a Release configuration wins: its defines are the ones that
         *   describe what ships, and analysing a Debug build would report on code
         *   the customer does not deliver. Failing that, the first the project
         *   lists, which is MSBuild's own default.
         */
        if (!configuration.empty() && !platform.empty())
        {
            result.configuration = configuration;
            result.platform      = platform;
        }
        else
        {
            std::size_t bar = 0U;
            for (const std::string& entry : result.available)
            {
                bar = entry.find('|');
                if (bar == std::string::npos)
                {
                    continue;
                }

                const std::string entry_config   = entry.substr(0U, bar);
                const std::string entry_platform = entry.substr(bar + 1U);

                if (!configuration.empty() && (entry_config != configuration))
                {
                    continue;
                }
                if (!platform.empty() && (entry_platform != platform))
                {
                    continue;
                }

                // First acceptable candidate, then upgrade to a Release one if a
                // later entry offers it. Without the second half the project's
                // declaration order decides, and Debug is conventionally first.
                if (result.configuration.empty() || (entry_config == "Release"))
                {
                    result.configuration = entry_config;
                    result.platform      = entry_platform;
                }

                if (result.configuration == "Release")
                {
                    break;
                }
            }
        }

        if (result.configuration.empty() || result.platform.empty())
        {
            result.failed = true;
            result.error  = "'" + path + "' declares no configuration to import.";
            return result;
        }

        const std::string wanted = result.configuration + "|" + result.platform;
        if (!result.available.empty() &&
            (std::find(result.available.begin(), result.available.end(), wanted) ==
             result.available.end()))
        {
            result.failed = true;
            result.error  = "'" + path + "' has no configuration '" + wanted + "'.";
            return result;
        }

        Properties properties;
        properties.set("Configuration", result.configuration);
        properties.set("Platform", result.platform);
        properties.set("ProjectDir", project_path.parent_path().string() + "\\");
        properties.set("ProjectName", project_path.stem().string());
        properties.set("ProjectFileName", project_path.filename().string());
        properties.set("SolutionDir", project_path.parent_path().string() + "\\");
        properties.set("MSBuildProjectDirectory", project_path.parent_path().string());

        std::vector<std::string> unknown_properties;

        /*
         *   Flatten the project: follow every Import and splice what it holds into
         *   the position it was written at, so the passes below see one ordered
         *   list of elements and need to know nothing about imports at all.
         *
         *   Splicing in place rather than appending is the whole of the semantics
         *   that matters here. MSBuild evaluates a project in document order and an
         *   import is evaluated where it is written, so a PropertyGroup after an
         *   import overrides what the import set, and one before it does not. Read
         *   the imports separately and that ordering is lost.
         */
        std::vector<FlatElement> flattened;
        std::vector<std::string> visiting;
        flatten_project(root, project_path, properties, result, visiting, 0U, flattened);

        // Pass one: properties, so that a later expansion can see them.
        for (const FlatElement& element : flattened)
        {
            // Restore the file the element was written in, so that
            // $(MSBuildThisFileDirectory) in its text means what it meant there.
            properties.set("MSBuildThisFileDirectory", element.this_file_directory);
            properties.set("MSBuildThisFileName", element.this_file_name);
            const XmlNode& group = element.node;
            if (group.name != "PropertyGroup")
            {
                continue;
            }

            const std::string* condition = group.attribute("Condition");
            if ((condition != nullptr) && !condition_matches(*condition, properties))
            {
                continue;
            }

            for (const XmlNode& entry : group.children)
            {
                const std::string* entry_condition = entry.attribute("Condition");
                if ((entry_condition != nullptr) &&
                    !condition_matches(*entry_condition, properties))
                {
                    continue;
                }

                properties.set(entry.name, expand(entry.text, properties, nullptr));
            }
        }

        // Pass two: the compile settings for the chosen configuration.
        CompileSettings settings;
        for (const FlatElement& element : flattened)
        {
            // Restore the file the element was written in, so that
            // $(MSBuildThisFileDirectory) in its text means what it meant there.
            properties.set("MSBuildThisFileDirectory", element.this_file_directory);
            properties.set("MSBuildThisFileName", element.this_file_name);
            const XmlNode& group = element.node;
            if (group.name != "ItemDefinitionGroup")
            {
                continue;
            }

            const std::string* condition = group.attribute("Condition");
            if ((condition != nullptr) && !condition_matches(*condition, properties))
            {
                continue;
            }

            for (const XmlNode& tool : group.children)
            {
                if (tool.name == "ClCompile")
                {
                    absorb_clcompile(tool, properties, settings, &unknown_properties);
                }
            }
        }

        // Pass three: the sources, each with whatever it overrides for itself.
        const std::string         directory = project_path.parent_path().string();
        const std::string         triple    = target_triple(result.platform);
        std::vector<ImportedUnit> units;

        for (const FlatElement& element : flattened)
        {
            // Restore the file the element was written in, so that
            // $(MSBuildThisFileDirectory) in its text means what it meant there.
            properties.set("MSBuildThisFileDirectory", element.this_file_directory);
            properties.set("MSBuildThisFileName", element.this_file_name);
            const XmlNode& group = element.node;
            if (group.name != "ItemGroup")
            {
                continue;
            }

            const std::string* group_condition = group.attribute("Condition");
            if ((group_condition != nullptr) &&
                !condition_matches(*group_condition, properties))
            {
                continue;
            }

            for (const XmlNode& item : group.children)
            {
                if (item.name != "ClCompile")
                {
                    continue;
                }

                const std::string* include = item.attribute("Include");
                if (include == nullptr)
                {
                    continue;
                }

                const std::string* item_condition = item.attribute("Condition");
                if ((item_condition != nullptr) &&
                    !condition_matches(*item_condition, properties))
                {
                    continue;
                }

                const std::string expanded = expand(*include, properties, &unknown_properties);
                fs::path          source(expanded);
                if (source.is_relative())
                {
                    source = fs::path(directory) / source;
                }
                source = source.lexically_normal();

                if (!fs::exists(source, ec))
                {
                    result.warnings.push_back("source '" + source.string() +
                                              "' is named by the project but not on disk.");
                    continue;
                }

                // Per-file settings, layered over the configuration's.
                CompileSettings merged = settings;
                absorb_clcompile(item, properties, merged, &unknown_properties);

                const bool cpp = is_cpp_source(source.string());

                ImportedUnit unit;
                unit.file      = source.string();
                unit.directory = directory;
                unit.arguments.push_back("clang");

                const std::string standard = standard_flag(
                    cpp ? merged.language_standard : merged.language_standard_c, !cpp);
                if (!standard.empty())
                {
                    unit.arguments.push_back(standard);
                }

                if (!triple.empty())
                {
                    unit.arguments.push_back("--target=" + triple);
                }

                for (const std::string& define : merged.defines)
                {
                    unit.arguments.push_back("-D" + define);
                }
                const auto add_include = [&](const std::string& include_dir, const char* flag)
                {
                    fs::path resolved(include_dir);
                    if (resolved.is_relative())
                    {
                        resolved = fs::path(directory) / resolved;
                    }
                    unit.arguments.push_back(std::string(flag) +
                                             resolved.lexically_normal().string());
                };

                for (const std::string& include_dir : merged.includes)
                {
                    add_include(include_dir, "-I");
                }
                for (const std::string& include_dir : merged.external_includes)
                {
                    add_include(include_dir, "-isystem");
                }

                translate_options(merged.options, unit.arguments);

                unit.arguments.push_back("-c");
                unit.arguments.push_back(source.string());

                units.push_back(std::move(unit));
            }
        }

        result.units = std::move(units);

        for (const std::string& name : unknown_properties)
        {
            result.warnings.push_back("$(" + name +
                                      ") is not a property this importer knows; it expanded to "
                                      "nothing.");
        }

        if (result.units.empty())
        {
            result.failed = true;
            result.error  = "'" + path + "' lists no ClCompile sources for " + wanted + ".";
        }

        return result;
    }

    bool write_compilation_database(const ImportResult& result, const std::string& path)
    {
        std::vector<CompilationDatabaseEntry> entries;
        entries.reserve(result.units.size());
        for (const ImportedUnit& unit : result.units)
        {
            entries.push_back(
                CompilationDatabaseEntry{ unit.directory, unit.file, unit.arguments });
        }

        std::string buffer;
        if (glz::write<glz::opts{ .prettify = true }>(entries, buffer))
        {
            return false;
        }

        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            return false;
        }
        stream << buffer;

        return stream.good();
    }
} // namespace envy_ast
