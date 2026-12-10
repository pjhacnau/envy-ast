/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Project.cpp
* Description: Intake classification implementation.
*
* Comment:
*   Extensions are compared case-insensitively, because Windows hands back
*   whatever the file system stored and a solution saved by an older Visual
*   Studio is as likely to be .SLN as .sln.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Project.hpp"
#include <Platform.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <system_error>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief The compilation database envy-ast reads, by name. */
        constexpr const char* kDatabaseName = "compile_commands.json";

        /** @brief Directories a sweep does not open, whatever they contain. */
        const char* const kSkipped[] = {
            ".git", ".svn",  ".hg", ".vs", ".vscode", ".idea", ".envy-ast", "node_modules",
            "out",  "build", "bin", "obj", "x64",     "Debug", "Release"
        };

        /**
         * @brief Lower-case an ASCII string.
         * @param text The string.
         * @return Its lower-case form.
         */
        std::string lowered(const std::string& text)
        {
            std::string result = text;

            std::transform(result.begin(), result.end(), result.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            return result;
        }

        /**
         * @brief Whether a path has the given extension, ignoring case.
         * @param path      The path.
         * @param extension The extension including its dot, lower case.
         * @return true when they match.
         */
        bool has_extension(const std::filesystem::path& path, const char* extension)
        {
            return lowered(Platform::ToUtf8(path.extension())) == extension;
        }

        /**
         * @brief Whether a directory is one the sweep declines to open.
         * @param name The directory name, as UTF-8.
         * @return true when it is skipped.
         */
        bool is_skipped(const std::string& name)
        {
            if (!name.empty() && name.front() == '.')
            {
                return true;
            }

            const std::string lower = lowered(name);

            for (const char* skipped : kSkipped)
            {
                if (lower == lowered(skipped))
                {
                    return true;
                }
            }

            return false;
        }

        /**
         * @brief Record one file against whichever list it belongs to.
         * @param intake The result being built.
         * @param entry  The file.
         * @param root   The folder the sweep started from, for the display name.
         */
        void classify_entry(Intake& intake, const std::filesystem::path& entry,
                            const std::filesystem::path& root)
        {
            std::error_code error;

            const std::filesystem::path relative =
                std::filesystem::relative(entry, root, error);
            const std::filesystem::path shown = error ? entry.filename() : relative;

            Candidate candidate;
            candidate.path    = entry;
            candidate.display = Platform::ToUtf8(shown);

            const std::string name = lowered(Platform::ToUtf8(entry.filename()));

            if (name == kDatabaseName)
            {
                intake.databases.push_back(candidate);
            }
            else if (has_extension(entry, ".sln"))
            {
                intake.solutions.push_back(candidate);
            }
            else if (has_extension(entry, ".vcxproj"))
            {
                intake.projects.push_back(candidate);
            }
        }

        /**
         * @brief Look at every file directly inside one directory.
         * @param intake    The result being built.
         * @param directory The directory to read.
         * @param root      The folder the sweep started from.
         * @param folders   Collected subdirectories, appended to.
         */
        void sweep_one(Intake& intake, const std::filesystem::path& directory,
                       const std::filesystem::path&        root,
                       std::vector<std::filesystem::path>& folders)
        {
            std::error_code error;

            /* skip_permission_denied is the whole reason this is not a range-for
               over directory_iterator(directory): somebody else's tree contains
               directories this account cannot open, and the default iterator
               throws on the first of them. */
            std::filesystem::directory_iterator entry(
                directory, std::filesystem::directory_options::skip_permission_denied, error);

            if (error)
            {
                return;
            }

            const std::filesystem::directory_iterator end;

            while (entry != end)
            {
                const std::filesystem::path path = entry->path();

                if (entry->is_directory(error) && !error)
                {
                    if (!is_skipped(Platform::ToUtf8(path.filename())))
                    {
                        folders.push_back(path);
                    }
                }
                else if (entry->is_regular_file(error) && !error)
                {
                    classify_entry(intake, path, root);
                }

                entry.increment(error);

                if (error)
                {
                    return;
                }
            }
        }

        /**
         * @brief Sweep a folder for the things envy-ast can start from.
         * @param intake The result being built; `root` must already be set.
         */
        void sweep(Intake& intake)
        {
            std::vector<std::filesystem::path> folders;

            intake.swept = true;

            sweep_one(intake, intake.root, intake.root, folders);

            /* One level below, and no further. A deeper walk would find a stale
               database in some vendor subtree as readily as the project's own,
               and the screen has no way to tell the reader which is which. */
            const int limit = static_cast<int>(folders.size()) > Project::kSweepDirectories
                                  ? Project::kSweepDirectories
                                  : static_cast<int>(folders.size());

            intake.truncated = limit < static_cast<int>(folders.size());

            std::vector<std::filesystem::path> deeper;

            for (int i = 0; i < limit; ++i)
            {
                sweep_one(intake, folders[static_cast<std::size_t>(i)], intake.root, deeper);
            }
        }
    } // namespace

    Intake Project::Classify(const std::string& utf8_path)
    {
        Intake intake;

        intake.display = utf8_path;

        if (utf8_path.empty())
        {
            return intake;
        }

        std::error_code error;

        /* Absolute from here on. A drop always arrives absolute, but a path on
           the command line (`envy-ast-ui proj --run`) is relative to this
           window's working directory — and the analyser is started in the
           project root, not there, so every path this window hands it
           afterwards (`--deviations=`, `--out=`) would name a directory inside
           the project that does not exist, and a record anchored relative to a
           relative root is found by nothing. Lexical, as the analyser resolves
           paths; where even `absolute` cannot answer, the path is kept as
           given. */
        intake.root = Platform::FromUtf8(utf8_path);

        const std::filesystem::path whole = std::filesystem::absolute(intake.root, error);

        if (!error)
        {
            intake.root = whole.lexically_normal();
        }

        error.clear();

        if (!std::filesystem::exists(intake.root, error) || error)
        {
            intake.kind    = IntakeKind::Unusable;
            intake.problem = "That path is not there any more.";

            return intake;
        }

        if (std::filesystem::is_directory(intake.root, error) && !error)
        {
            intake.kind = IntakeKind::Folder;
            sweep(intake);

            if (intake.databases.empty() && intake.solutions.empty() && intake.projects.empty())
            {
                intake.problem =
                    "No compile_commands.json, .sln or .vcxproj in this folder or "
                    "one level below it. envy-ast can still be pointed at the sources "
                    "directly, but it will have to be told the compile flags.";
            }

            return intake;
        }

        const std::string name = Platform::ToUtf8(intake.root.filename());

        if (lowered(name) == kDatabaseName)
        {
            intake.kind = IntakeKind::CompileDatabase;

            return intake;
        }

        if (has_extension(intake.root, ".sln"))
        {
            intake.kind = IntakeKind::Solution;

            return intake;
        }

        if (has_extension(intake.root, ".vcxproj"))
        {
            intake.kind = IntakeKind::VcxProject;

            return intake;
        }

        intake.kind    = IntakeKind::Unusable;
        intake.problem = "envy-ast starts from a folder, a .sln, a .vcxproj or a "
                         "compile_commands.json. That is a " +
                         Platform::ToUtf8(intake.root.extension()) + " file.";

        if (intake.root.extension().empty())
        {
            intake.problem = "envy-ast starts from a folder, a .sln, a .vcxproj or a "
                             "compile_commands.json. That file is none of them.";
        }

        return intake;
    }

    bool Project::Usable(const Intake& intake)
    {
        switch (intake.kind)
        {
        case IntakeKind::Solution:
        case IntakeKind::VcxProject:
        case IntakeKind::CompileDatabase:
            return true;

        case IntakeKind::Folder:
            /* A folder is usable whatever the sweep found: the direct-source
               mode analyses one, and the sweep only decides whether the flags
               come out of a build file or have to be typed. */
            return true;

        case IntakeKind::None:
        case IntakeKind::Unusable:
            break;
        }

        return false;
    }

    const char* Project::Describe(IntakeKind kind)
    {
        switch (kind)
        {
        case IntakeKind::Folder:
            return "folder";

        case IntakeKind::Solution:
            return "Visual Studio solution";

        case IntakeKind::VcxProject:
            return "Visual Studio project";

        case IntakeKind::CompileDatabase:
            return "compilation database";

        case IntakeKind::Unusable:
            return "not something to start from";

        case IntakeKind::None:
            break;
        }

        return "nothing";
    }

    std::string Project::Caution(const std::string& utf8_path)
    {
        bool space     = false;
        bool non_ascii = false;

        /* Bytes, not characters: in UTF-8 every byte of a character outside ASCII
           has its high bit set, and nothing else does. */
        for (const char letter : utf8_path)
        {
            if (letter == ' ')
            {
                space = true;
            }
            else if (static_cast<uint8_t>(letter) > 0x7FU)
            {
                non_ascii = true;
            }
        }

        if (space && non_ascii)
        {
            return "a space and a character outside ASCII";
        }

        if (space)
        {
            return "a space";
        }

        return non_ascii ? "a character outside ASCII" : std::string();
    }
} // namespace envy_ast::ui
