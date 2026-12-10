/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: test_runner.cpp
* Description: Data-driven corpus test runner for envy-ast rules.
*
* Comment: For each corpus .c or .cpp, the expected violations are declared
*          inline with '//@ R###' markers on the offending line. A database case
*          also marks a source it expects refused with '//@refused <text>'.
*
*          A finding that the target decides -- the width of long, the type behind
*          va_list -- is marked for that target's system, 'windows:R###' or
*          'linux:R###', and a fixture that only one system can compile at all says
*          '//@only-on <system>' and is skipped elsewhere (exit 77, which CTest is
*          told means skipped).
********************************************************************************
*/

#include <cctype>
#include <cstdint>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <analyzer/analyzer.hpp>
#include <catalog/catalog.hpp>
#include <violation/violation.hpp>

namespace fs = std::filesystem;

namespace
{
    using Expected = std::pair<uint32_t, std::string>; // (line, rule_id)

    // What the runner returns when every case it was given is for another system.
    constexpr int SKIPPED = 77;

    // The system the corpus is parsed for. A fixture names no target, so it is the
    // default target of the Clang the analyser is built on -- the one its driver
    // parses for -- and it is named the way a fixture names it.
    const std::string& target_system()
    {
        static const std::string name = []()
        {
            const llvm::Triple triple(llvm::sys::getDefaultTargetTriple());

            if (triple.isOSWindows())
            {
                return std::string("windows");
            }

            if (triple.isOSLinux())
            {
                return std::string("linux");
            }

            return triple.getOSName().str();
        }();

        return name;
    }

    bool is_rule_id(const std::string& token)
    {
        if (token.size() < 2U || token[0] != 'R')
        {
            return false;
        }
        for (std::size_t i = 1U; i < token.size(); ++i)
        {
            if (std::isdigit(static_cast<unsigned char>(token[i])) == 0)
            {
                return false;
            }
        }
        return true;
    }

    // A fixture that emulates a Boolean type says so with '//@boolean-type <name>',
    // the same thing 'envy-ast analyse --boolean-type' says. Without it only _Bool is
    // essentially Boolean, which is what every other fixture assumes.
    std::string parse_boolean_type(const fs::path& file)
    {
        std::ifstream stream(file);
        std::string   line;
        std::string   name;

        while (std::getline(stream, line))
        {
            const std::size_t marker = line.find("//@boolean-type");
            if (marker == std::string::npos)
            {
                continue;
            }

            std::istringstream tokens(line.substr(marker + 15U));
            if (tokens >> name)
            {
                return name;
            }
        }
        return std::string();
    }

    // A whole-program group that asks Rule 2.5 of its headers' macros says so with
    // '//@unused-header-macros' in any of its files -- the same thing 'envy-ast analyse
    // --unused-header-macros' says. Without it a group is analysed as an ordinary run
    // is, the main files' macros answered per unit and the headers' not asked at all.
    bool asks_unused_header_macros(const fs::path& file)
    {
        std::ifstream stream(file);
        std::string   line;

        while (std::getline(stream, line))
        {
            if (line.find("//@unused-header-macros") != std::string::npos)
            {
                return true;
            }
        }
        return false;
    }

    // A fixture that needs a later language standard than the default says so with
    // '//@std <flag>', for example '//@std c++23'.
    //
    // The default is C++17, and holding every C++ fixture there hid a crash for as long
    // as C++ has been analysed: <compare> and <concepts> do not exist before C++20, and
    // the dependent expressions they are built from took the whole analyser down. A
    // corpus that cannot reach a language feature cannot test the code that meets it.
    std::string parse_standard(const fs::path& file)
    {
        std::ifstream stream(file);
        std::string   line;
        std::string   flag;

        while (std::getline(stream, line))
        {
            const std::size_t marker = line.find("//@std");
            if (marker == std::string::npos)
            {
                continue;
            }

            std::istringstream tokens(line.substr(marker + 6U));
            if (tokens >> flag)
            {
                return flag;
            }
        }
        return std::string();
    }

    // A fixture only one system can compile says so with '//@only-on <system>' --
    // one that includes <windows.h>, say, or calls a function only that system's
    // library declares. Empty where the fixture runs everywhere.
    std::string parse_only_on(const fs::path& file)
    {
        std::ifstream stream(file);
        std::string   line;
        std::string   system;

        while (std::getline(stream, line))
        {
            const std::size_t marker = line.find("//@only-on");
            if (marker == std::string::npos)
            {
                continue;
            }

            std::istringstream tokens(line.substr(marker + 10U));
            if (tokens >> system)
            {
                return system;
            }
        }
        return std::string();
    }

    // A rule ID a marker expects on every system, or on the one its prefix names
    // ('linux:R098') -- empty where the token is neither, or names another system.
    std::string expected_rule(const std::string& token)
    {
        if (is_rule_id(token))
        {
            return token;
        }

        const std::size_t colon = token.find(':');
        if ((colon == std::string::npos) || (token.substr(0U, colon) != target_system()))
        {
            return std::string();
        }

        const std::string rule = token.substr(colon + 1U);

        return is_rule_id(rule) ? rule : std::string();
    }

    // The language a fixture is written in, from its extension. Everything else
    // about the two runs is identical, which is the point: a twin rule is one
    // detector and the fixtures differ only in the standard they are compiled to.
    bool is_cpp_fixture(const fs::path& file)
    {
        const std::string extension = file.extension().string();
        return (extension == ".cpp") || (extension == ".cxx") || (extension == ".cc");
    }

    // Every file a fixture's expectations may be written in.
    //
    // The fixture itself; a companion header of the same stem, which is how the corpus
    // names the pair; and any corpus file the run reported a finding in, which catches
    // the shared include-guard helpers that belong to no single fixture. Files outside
    // the corpus tree are left out — a finding in one would be a defect in the runner's
    // setup rather than something a marker should paper over.
    std::vector<fs::path> expectation_files(const fs::path&           fixture,
                                            const envy_ast::Violations& violations)
    {
        std::vector<fs::path> files;

        files.push_back(fixture);

        for (const char* suffix : { ".h", ".hpp" })
        {
            const fs::path companion = fs::path(fixture).replace_extension(suffix);
            if (fs::exists(companion))
            {
                files.push_back(companion);
            }
        }

        const fs::path directory = fixture.parent_path();

        for (const envy_ast::Violation& violation : violations)
        {
            // Asking whether the file exists beside the fixture, rather than comparing
            // parent paths — the fixture may have been named relatively and a finding
            // never is.
            const fs::path beside = directory / fs::path(violation.file).filename();

            if (fs::exists(beside))
            {
                files.push_back(beside);
            }
        }

        return files;
    }

    std::vector<std::string> compiler_args_for(const fs::path& file)
    {
        const std::string requested = parse_standard(file);

        if (!requested.empty())
        {
            return { "-std=" + requested };
        }

        if (is_cpp_fixture(file))
        {
            return { "-std=c++17" };
        }
        return { "-std=c11" };
    }

    std::vector<Expected> parse_expectations(const fs::path& file)
    {
        std::vector<Expected> expected;
        std::ifstream         stream(file);
        std::string           line;
        uint32_t              number = 0U;

        while (std::getline(stream, line))
        {
            ++number;
            const std::size_t marker = line.find("//@");
            if (marker == std::string::npos)
            {
                continue;
            }
            std::istringstream tokens(line.substr(marker + 3U));
            std::string        token;
            std::string        rule;
            while (tokens >> token)
            {
                rule = expected_rule(token);
                if (!rule.empty())
                {
                    expected.emplace_back(number, rule);
                }
            }
        }
        return expected;
    }

    // A finding that came out of a macro names the macro's places beside its own
    // (Violation::related). A fixture states one with a 'relates:R###=<file>:<line>'
    // token among a line's '//@' markers: every finding of that rule on that line must
    // name that line of that file -- by its file name, as findings are compared. Not
    // a rule ID, so it never reads as an expected finding.
    struct RelatedExpectation
    {
        uint32_t    line = 0U; // the marker's line, where the finding is
        std::string rule_id;
        std::string file; // the related place's file name
        uint32_t    related_line = 0U;
    };

    std::vector<RelatedExpectation> parse_related_expectations(const fs::path& file)
    {
        std::vector<RelatedExpectation> expected;
        std::ifstream                   stream(file);
        std::string                     line;
        uint32_t                        number = 0U;

        while (std::getline(stream, line))
        {
            ++number;
            const std::size_t marker = line.find("//@");
            if (marker == std::string::npos)
            {
                continue;
            }

            std::istringstream tokens(line.substr(marker + 3U));
            std::string        token;
            while (tokens >> token)
            {
                const std::size_t equals = token.find('=');
                const std::size_t colon  = token.rfind(':');

                if ((token.rfind("relates:", 0U) != 0U) || (equals == std::string::npos) ||
                    (colon == std::string::npos) || (colon < equals))
                {
                    continue;
                }

                RelatedExpectation entry;
                entry.line    = number;
                entry.rule_id = token.substr(8U, equals - 8U);
                entry.file    = token.substr(equals + 1U, colon - equals - 1U);
                entry.related_line =
                    static_cast<uint32_t>(std::stoul(token.substr(colon + 1U)));
                expected.push_back(entry);
            }
        }
        return expected;
    }

    // The first related expectation a run does not meet, described; empty when all are
    // met. A finding the expectation names must exist, so that a marker cannot pass by
    // describing nothing.
    std::string related_defect(const std::vector<RelatedExpectation>& expected,
                               const std::string&                     file_name,
                               const envy_ast::Violations&        violations)
    {
        for (const RelatedExpectation& entry : expected)
        {
            bool found = false;

            for (const envy_ast::Violation& v : violations)
            {
                if ((v.rule_id != entry.rule_id) || (v.line != entry.line) ||
                    (fs::path(v.file).filename().string() != file_name))
                {
                    continue;
                }

                found = true;

                const bool named = std::any_of(
                    v.related.begin(), v.related.end(),
                    [&entry](const envy_ast::RelatedLocation& place)
                    {
                        return (place.line == entry.related_line) &&
                               (fs::path(place.file).filename().string() == entry.file);
                    });

                if (!named)
                {
                    std::string listed;
                    for (const envy_ast::RelatedLocation& place : v.related)
                    {
                        listed += " " + fs::path(place.file).filename().string() + ":" +
                                  std::to_string(place.line);
                    }

                    return entry.rule_id + "@" + file_name + ":" + std::to_string(entry.line) +
                           " does not name " + entry.file + ":" +
                           std::to_string(entry.related_line) + " (it names" +
                           (listed.empty() ? std::string(" nothing") : listed) + ")";
                }
            }

            if (!found)
            {
                return "no " + entry.rule_id + " at " + file_name + ":" +
                       std::to_string(entry.line) + " to name " + entry.file + ":" +
                       std::to_string(entry.related_line);
            }
        }

        return std::string();
    }

    // A produced violation must always carry catalog-derived metadata. An empty
    // standard_ref or category means a detector reported a rule ID that the
    // catalog does not define (e.g. an implemented-but-uncatalogued rule):
    // the stored violation still matches an '//@ R###' marker, so the ordinary
    // (line, rule_id) comparison would pass while the report ships blank fields.
    // Returns a description of the first such defect, or empty if metadata is sound.
    std::string metadata_defect(const envy_ast::Violations& violations)
    {
        for (const envy_ast::Violation& v : violations)
        {
            if (v.standard_ref.empty() || v.category.empty())
            {
                return v.rule_id + "@" + std::to_string(v.line) + " has empty " +
                       (v.standard_ref.empty() ? "standard_ref" : "category") +
                       " (rule id not in the catalog?)";
            }
        }
        return std::string();
    }

    void print_set(const std::vector<Expected>& items)
    {
        for (const Expected& item : items)
        {
            std::cout << " " << item.second << "@" << item.first;
        }
        if (items.empty())
        {
            std::cout << " (none)";
        }
    }

    // A whole-program ("system") case spans several files, so its expectations and
    // findings are keyed by (file basename, line, rule_id) — a bare line number is
    // ambiguous once more than one file is involved.
    using SysExpected = std::tuple<std::string, uint32_t, std::string>;

    bool is_under(const fs::path& path, const char* folder)
    {
        for (const fs::path& part : path)
        {
            if (part == folder)
            {
                return true;
            }
        }
        return false;
    }

    bool is_under_system(const fs::path& path)
    {
        return is_under(path, "system");
    }

    // A compilation-database case lives under corpus/database/<case>/: its own
    // compile_commands.json and the sources it lists. It is the one kind of case that
    // reaches the product's database entry point -- the compiler's name, the target it
    // states, what the driver says of a command -- which a fixture handed straight to
    // the parser with '-std=' never does.
    bool is_under_database(const fs::path& path)
    {
        return is_under(path, "database");
    }

    // A source the case expects the run to refuse says so with '//@refused <text>':
    // the unit must be refused, not analysed, and one of the driver's errors for it must
    // contain <text>. Empty for a source the case expects to be read.
    std::string parse_refusal(const fs::path& file)
    {
        std::ifstream stream(file);
        std::string   line;

        while (std::getline(stream, line))
        {
            const std::size_t marker = line.find("//@refused");
            if (marker == std::string::npos)
            {
                continue;
            }

            std::string text = line.substr(marker + 10U);

            text.erase(0U, text.find_first_not_of(" \t"));
            text.erase(text.find_last_not_of(" \t\r") + 1U);
            return text;
        }
        return std::string();
    }

    /*
     *   The case's compile_commands.json, written where the analyser can read it.
     *
     *   A database names absolute directories and the corpus is wherever it was checked
     *   out, so the case's own file writes '@CASE_DIR@' for its directory and this writes
     *   a copy with the real one in, '/'-separated so that nothing in it needs escaping
     *   as JSON. The copy goes to the system's temporary directory, in a folder of the
     *   case's own name, so that cases run side by side do not share one. Empty when it
     *   could not be written.
     */
    fs::path write_case_database(const fs::path& case_dir)
    {
        std::ifstream      in(case_dir / "compile_commands.json", std::ios::binary);
        std::ostringstream text;

        text << in.rdbuf();

        std::string       database = text.str();
        const std::string marker   = "@CASE_DIR@";
        const std::string absolute = fs::absolute(case_dir).lexically_normal().generic_string();

        for (std::size_t at = database.find(marker); at != std::string::npos;
             at             = database.find(marker, at + absolute.size()))
        {
            database.replace(at, marker.size(), absolute);
        }

        std::error_code ec;
        const fs::path  folder = fs::temp_directory_path(ec) /
                                 ("envy_ast_tests-" + case_dir.filename().string());

        fs::create_directories(folder, ec);

        const fs::path written = folder / "compile_commands.json";
        std::ofstream  out(written, std::ios::binary | std::ios::trunc);

        out << database;
        out.close();

        return out.fail() ? fs::path() : written;
    }

    void print_sys_set(const std::vector<SysExpected>& items)
    {
        for (const SysExpected& item : items)
        {
            std::cout << " " << std::get<2>(item) << "@" << std::get<0>(item) << ":"
                      << std::get<1>(item);
        }
        if (items.empty())
        {
            std::cout << " (none)";
        }
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "usage: envy_ast_tests <file-or-dir> ...\n";
        return 2;
    }

    std::vector<fs::path> files;
    std::vector<fs::path> system_groups; // each subdir of a 'system/' folder is one program
    std::vector<fs::path> database_cases; // each subdir of a 'database/' folder is one run

    // Every subdirectory of a 'system' or 'database' folder, into its list.
    const auto add_subdirectories = [](const fs::path& folder, std::vector<fs::path>& out)
    {
        for (const fs::directory_entry& entry : fs::directory_iterator(folder))
        {
            if (entry.is_directory())
            {
                out.push_back(entry.path());
            }
        }
    };

    for (int i = 1; i < argc; ++i)
    {
        const fs::path path = argv[i];
        if (fs::is_directory(path) && path.filename() == "system")
        {
            // The 'system' folder itself: every subdirectory is one program.
            add_subdirectories(path, system_groups);
        }
        else if (fs::is_directory(path) && path.filename() == "database")
        {
            // The 'database' folder itself: every subdirectory is one database run.
            add_subdirectories(path, database_cases);
        }
        else if (fs::is_directory(path) && is_under_system(path))
        {
            // A single whole-program case, named directly (as CTest does).
            system_groups.push_back(path);
        }
        else if (fs::is_directory(path) && is_under_database(path))
        {
            // A single database case, named directly (as CTest does).
            database_cases.push_back(path);
        }
        else if (fs::is_directory(path))
        {
            for (const fs::directory_entry& entry : fs::recursive_directory_iterator(path))
            {
                if (entry.is_regular_file() && !is_under_system(entry.path()) &&
                    !is_under_database(entry.path()) &&
                    ((entry.path().extension() == ".c") || is_cpp_fixture(entry.path())))
                {
                    files.push_back(entry.path());
                }
            }

            if (fs::is_directory(path / "system"))
            {
                add_subdirectories(path / "system", system_groups);
            }

            if (fs::is_directory(path / "database"))
            {
                add_subdirectories(path / "database", database_cases);
            }
        }
        else
        {
            files.push_back(path);
        }
    }
    std::sort(files.begin(), files.end());
    std::sort(system_groups.begin(), system_groups.end());
    std::sort(database_cases.begin(), database_cases.end());

    envy_ast::Catalog catalog;
    if (!catalog.load_from_file(envy_ast::default_catalog_path()))
    {
        std::cerr << "error: the rule catalog (rules.json) could not be loaded.\n";
        return 3;
    }

    // The C++ half of the catalog. Required here, unlike at run time, where its
    // absence is a C-only entitlement: a .cpp fixture's findings would otherwise
    // carry no metadata and the metadata check below would report the fixture as
    // broken rather than the catalog as missing.
    if (!catalog.append_from_file(envy_ast::default_cpp_catalog_path()))
    {
        std::cerr << "error: the C++ rule catalog (rules_cpp.json) could not be loaded.\n";
        return 3;
    }

    uint32_t passed  = 0U;
    uint32_t failed  = 0U;
    uint32_t skipped = 0U;

    for (const fs::path& file : files)
    {
        const std::string only_on = parse_only_on(file);
        if (!only_on.empty() && (only_on != target_system()))
        {
            ++skipped;
            std::cout << "SKIP " << file.filename().string() << " (only on " << only_on
                      << ", and this is " << target_system() << ")\n";
            continue;
        }

        const envy_ast::Violations violations = envy_ast::analyze_source_file(
            file.string(), compiler_args_for(file), catalog, parse_boolean_type(file));

        // A fixture is no longer only its own file. Reporting scope is every file the
        // project owns, so a finding can land in a header the fixture includes — and a
        // marker has to be able to live there. Expectations are read from the fixture,
        // from a companion header of the same stem (the corpus convention), and from
        // any other corpus file the run actually reported in, which is what reaches the
        // few shared helpers like guarded.h that no single fixture is named after.
        //
        // The comparison is by file *and* line for the same reason the system-group
        // runner has always compared that way: two files can have a finding on line 20.
        std::vector<SysExpected> expected;
        std::set<std::string>    sources_read;
        std::string              bad_related;

        for (const fs::path& companion : expectation_files(file, violations))
        {
            // By filename, because the same file arrives spelled two ways: as the path
            // the runner was invoked with, and as the absolute path a finding carries.
            if (!sources_read.insert(companion.filename().string()).second)
            {
                continue;
            }

            for (const Expected& marker : parse_expectations(companion))
            {
                expected.emplace_back(companion.filename().string(), marker.first,
                                      marker.second);
            }

            if (bad_related.empty())
            {
                bad_related = related_defect(parse_related_expectations(companion),
                                             companion.filename().string(), violations);
            }
        }

        std::vector<SysExpected> got;
        for (const envy_ast::Violation& v : violations)
        {
            got.emplace_back(fs::path(v.file).filename().string(), v.line, v.rule_id);
        }
        std::sort(expected.begin(), expected.end());
        std::sort(got.begin(), got.end());

        const std::string bad_metadata = metadata_defect(violations);

        if (expected == got && bad_metadata.empty() && bad_related.empty())
        {
            ++passed;
            std::cout << "PASS " << file.filename().string() << " (" << got.size()
                      << " violation(s))\n";
        }
        else
        {
            ++failed;
            std::cout << "FAIL " << file.filename().string() << "\n";
            if (expected != got)
            {
                std::cout << "  expected:";
                print_sys_set(expected);
                std::cout << "\n  actual:  ";
                print_sys_set(got);
                std::cout << "\n";
            }
            if (!bad_metadata.empty())
            {
                std::cout << "  metadata defect: " << bad_metadata << "\n";
            }
            if (!bad_related.empty())
            {
                std::cout << "  related location: " << bad_related << "\n";
            }
        }
    }

    // Whole-program cases: every source in the group directory is one program,
    // analysed together, with '//@ R###' markers spread across the files.
    //
    // A group is one language, and its extension picks it exactly as a single-file
    // fixture's does — the whole group is compiled with one standard, so a group
    // mixing .c and .cpp would be compiling half of it wrongly. That is also why the
    // C++ System rules could not be tested by ordinary fixtures: an ordinary fixture
    // never reaches the whole-program phase at all.
    for (const fs::path& group : system_groups)
    {
        std::vector<fs::path>    group_files;
        std::vector<std::string> sources;
        bool                     cpp_group = false;
        // Recursive, because a group's header may sit in a subdirectory — which is the
        // whole point of c_header_two_spellings, where one header is reached by two
        // different paths. Now that a finding can land in a header, its markers have to
        // be found there.
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(group))
        {
            if (!entry.is_regular_file())
            {
                continue;
            }
            group_files.push_back(entry.path());
            if (entry.path().extension() == ".c")
            {
                sources.push_back(entry.path().string());
            }
            else if (is_cpp_fixture(entry.path()))
            {
                sources.push_back(entry.path().string());
                cpp_group = true;
            }
        }
        std::sort(group_files.begin(), group_files.end());
        std::sort(sources.begin(), sources.end());

        std::string group_standard;
        for (const fs::path& file : group_files)
        {
            group_standard = parse_standard(file);
            if (!group_standard.empty())
            {
                break;
            }
        }

        if (group_standard.empty())
        {
            group_standard = cpp_group ? "c++17" : "c11";
        }

        bool header_macros = false;
        for (const fs::path& file : group_files)
        {
            header_macros = header_macros || asks_unused_header_macros(file);
        }

        const envy_ast::Violations violations = envy_ast::analyze_source_files(
            sources, std::vector<std::string>{ "-std=" + group_standard }, catalog,
            header_macros);

        std::vector<SysExpected> expected;
        for (const fs::path& file : group_files)
        {
            const std::string base = file.filename().string();
            for (const Expected& marker : parse_expectations(file))
            {
                expected.emplace_back(base, marker.first, marker.second);
            }
        }
        std::vector<SysExpected> got;
        for (const envy_ast::Violation& v : violations)
        {
            got.emplace_back(fs::path(v.file).filename().string(), v.line, v.rule_id);
        }
        std::sort(expected.begin(), expected.end());
        std::sort(got.begin(), got.end());

        const std::string bad_metadata = metadata_defect(violations);

        if (expected == got && bad_metadata.empty())
        {
            ++passed;
            std::cout << "PASS [system] " << group.filename().string() << " (" << got.size()
                      << " violation(s))\n";
        }
        else
        {
            ++failed;
            std::cout << "FAIL [system] " << group.filename().string() << "\n";
            if (expected != got)
            {
                std::cout << "  expected:";
                print_sys_set(expected);
                std::cout << "\n  actual:  ";
                print_sys_set(got);
                std::cout << "\n";
            }
            if (!bad_metadata.empty())
            {
                std::cout << "  metadata defect: " << bad_metadata << "\n";
            }
        }
    }

    /*
     *   Compilation-database cases: the case's compile_commands.json is run through the
     *   product's own entry point, as 'analyse --compile-db' runs it, so that what a
     *   database states -- the compiler's name, the target that name states, a command the
     *   driver rejects -- reaches the parser the way it does for a user. Findings are
     *   compared as a system group's are, by file, line and rule.
     *
     *   And the run must account for every unit, which the findings alone cannot show: a
     *   source marked '//@refused <text>' refused, with <text> in what the driver said of
     *   it, and every other unit read whole -- no parse failure, no tree the compiler had to
     *   recover. A unit parsed for the wrong machine is what a case catches with an error
     *   only the right machine avoids, so a recovered tree is a failure of the case, not a
     *   detail of it.
     */
    for (const fs::path& case_dir : database_cases)
    {
        std::vector<fs::path> case_files;
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(case_dir))
        {
            if (entry.is_regular_file())
            {
                case_files.push_back(entry.path());
            }
        }
        std::sort(case_files.begin(), case_files.end());

        std::vector<std::string>     problems;
        envy_ast::AnalysisResult result;

        const fs::path database = write_case_database(case_dir);
        if (database.empty())
        {
            problems.emplace_back("its compile_commands.json could not be written out");
        }
        else
        {
            result = envy_ast::analyze_compilation_database(database.string(), catalog,
                                                                std::vector<std::string>(),
                                                                std::vector<std::string>());

            std::error_code ec;
            fs::remove_all(database.parent_path(), ec);

            if (result.database_error)
            {
                problems.emplace_back("the database could not be read: " +
                                      result.database_problem);
            }
        }

        std::vector<SysExpected>           expected;
        std::map<std::string, std::string> expected_refusals; // file name -> what is said
        for (const fs::path& file : case_files)
        {
            const std::string base = file.filename().string();
            for (const Expected& marker : parse_expectations(file))
            {
                expected.emplace_back(base, marker.first, marker.second);
            }

            const std::string refusal = parse_refusal(file);
            if (!refusal.empty())
            {
                expected_refusals[base] = refusal;
            }
        }

        std::vector<SysExpected> got;
        for (const envy_ast::Violation& v : result.violations)
        {
            got.emplace_back(fs::path(v.file).filename().string(), v.line, v.rule_id);
        }
        std::sort(expected.begin(), expected.end());
        std::sort(got.begin(), got.end());

        std::set<std::string> refused_seen;
        for (const envy_ast::RefusedUnit& unit : result.refused_units)
        {
            const std::string base = fs::path(unit.file).filename().string();
            std::string       said;

            for (const std::string& error : unit.errors)
            {
                said += (said.empty() ? "" : "; ") + error;
            }

            refused_seen.insert(base);

            const auto wanted = expected_refusals.find(base);
            if (wanted == expected_refusals.end())
            {
                problems.emplace_back(base +
                                      " was refused, and no //@refused expects it: " + said);
            }
            else if (said.find(wanted->second) == std::string::npos)
            {
                problems.emplace_back(base + " was refused, but not for \"" + wanted->second +
                                      "\": " + said);
            }
        }

        for (const auto& [base, text] : expected_refusals)
        {
            if (refused_seen.count(base) == 0U)
            {
                problems.emplace_back(base + " was not refused, though //@refused expects it");
            }
        }

        if (result.parse_failures != result.refused_units.size())
        {
            problems.emplace_back(std::to_string(result.parse_failures) +
                                  " parse failure(s) for " +
                                  std::to_string(result.refused_units.size()) +
                                  " refused unit(s): a unit was not read whole");
        }

        if ((result.recovered_c_units + result.recovered_cpp_units) != 0U)
        {
            problems.emplace_back(
                std::to_string(result.recovered_c_units + result.recovered_cpp_units) +
                " unit(s) parsed with an error the compiler recovered from");
        }

        if (!result.faulted_units.empty() || !result.unenterable_units.empty())
        {
            problems.emplace_back("a unit faulted or its directory could not be entered");
        }

        const std::string bad_metadata = metadata_defect(result.violations);

        if (expected == got && bad_metadata.empty() && problems.empty())
        {
            ++passed;
            std::cout << "PASS [database] " << case_dir.filename().string() << " ("
                      << got.size() << " violation(s), " << result.refused_units.size()
                      << " refused)\n";
        }
        else
        {
            ++failed;
            std::cout << "FAIL [database] " << case_dir.filename().string() << "\n";
            if (expected != got)
            {
                std::cout << "  expected:";
                print_sys_set(expected);
                std::cout << "\n  actual:  ";
                print_sys_set(got);
                std::cout << "\n";
            }
            if (!bad_metadata.empty())
            {
                std::cout << "  metadata defect: " << bad_metadata << "\n";
            }
            for (const std::string& problem : problems)
            {
                std::cout << "  " << problem << "\n";
            }
        }
    }

    std::cout << "\n"
              << passed << " passed, " << failed << " failed, " << skipped << " skipped.\n";

    if (failed != 0U)
    {
        return 1;
    }

    return ((passed == 0U) && (skipped != 0U)) ? SKIPPED : 0;
}
