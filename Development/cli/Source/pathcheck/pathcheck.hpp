/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: pathcheck.hpp
* Description: The paths one run uses, checked before it does anything, and the
*              one warning about those that hold a space or a character outside
*              ASCII.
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

#include <cstddef>

#include <filesystem>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace envy_ast
{
    /*
     *   What a name holds that another tool may misread.
     */
    struct PathTraits
    {
        bool space     = false; // a space character
        bool non_ascii = false; // a character outside ASCII
    };

    /**
     * @brief  What a path spelled as text holds.
     * @param  spelled The path as the command line or a file gives it.
     * @return Whether it holds a space and whether it holds a byte outside ASCII.
     */
    PathTraits spelling_traits(std::string_view spelled);

    /**
     * @brief  What a path the system gave holds, read off its own code units.
     * @param  path The path.
     * @return As above. Never throws: no conversion to the code page is made.
     */
    PathTraits path_traits(const std::filesystem::path& path);

    /**
     * @brief  A path the system gave, spelt in ASCII alone, read off its own code units.
     * @param  path The path.
     * @return Its native spelling with every character outside ASCII written as
     *         `<U+` and its code point in hexadecimal, at least four digits, and `>`
     *         -- a UTF-16 surrogate pair as the one character it makes, and a lone
     *         surrogate as its own unit. Never throws: no conversion to the code
     *         page is made, so it prints the same on every console and every pipe,
     *         which is the point on a process that cannot spell the name.
     */
    std::string ascii_spelling(const std::filesystem::path& path);

    /**
     * @brief  Whether the run must stop before it reads anything, because the path
     *         envy-ast is installed at cannot be read; if so, say why.
     * @param  out          Where: stderr, so that stdout stays empty.
     * @param  executable   The running executable's path, file name included, as the
     *                      system spells it; empty when the system would not say.
     * @param  utf8_process Whether this process reads its narrow strings as UTF-8.
     * @return true when the process is not UTF-8 and the executable's path -- its own
     *         file name or the name of any directory above it -- holds a character
     *         outside ASCII, the one error having been printed; false otherwise,
     *         printing nothing. A space alone is never the cause. Never throws.
     */
    bool refuse_unreadable_installation(std::ostream&                out,
                                        const std::filesystem::path& executable,
                                        bool                         utf8_process);

    /*
     *   The paths one run uses, gathered before it starts, and reported once.
     *
     *   Only the paths that hold a space or a character outside ASCII are kept,
     *   each once however many times it is named -- relative or absolute, and in
     *   whatever case the platform folds -- in the order they were added: the
     *   first is the one the warning names. A source the run excludes is not one
     *   it uses, and is not counted.
     */
    class PathCheck
    {
    public: // Gathering
        /**
         * @brief Add a path as it is spelled: a command-line argument, a database entry.
         * @param role    What the path is, as the warning's subject: "the --out directory".
         * @param spelled The path.
         */
        void add(const std::string& role, const std::string& spelled);

        /**
         * @brief Add a path the system gave: the working directory.
         * @param role What the path is.
         * @param path The path.
         */
        void add(const std::string& role, const std::filesystem::path& path);

        /**
         * @brief Say which sources the run excludes, before any source is added.
         * @param globs The run's --exclude filters and the configuration's, each as
         *              path_filter_to_glob made it: what the analysis matches.
         */
        void exclude(const std::vector<std::string>& globs);

        /**
         * @brief Add a source the run will read, unless it is excluded.
         * @param role    What it is: "a source".
         * @param spelled The source, absolute, as the walk of the named paths found it.
         */
        void add_source(const std::string& role, const std::string& spelled);

        /**
         * @brief Add every directory and source file a compilation database names.
         *
         * Read with a reader of its own rather than Clang's, because the run has not
         * started: it costs one pass of a JSON parser over the file, and a database
         * that is not UTF-8 or does not parse is passed over here, to be refused
         * where the analysis reads it. An entry whose source is excluded is passed
         * over, its directory with it.
         *
         * @param compile_commands_path The database, as the command line names it.
         */
        void add_database(const std::string& compile_commands_path);

    public: // Reporting
        /**
         * @brief Print the one warning, if one is owed, and only the first time.
         * @param out          Where: stderr, so that stdout stays the document.
         * @param utf8_process Whether this process reads its narrow strings as UTF-8.
         * @return true when a warning was printed by this call.
         */
        bool report(std::ostream& out, bool utf8_process);

        /**
         * @brief How many distinct paths hold a space or a character outside ASCII.
         * @return The count, the one the warning names included.
         */
        std::size_t count() const;

    private: // One path the warning is about
        struct Entry
        {
            std::string role;  // what it is
            std::string shown; // as printed; empty when this code page cannot spell it
            PathTraits  traits;
        };

        /**
         * @brief Keep a path that holds something, once.
         * @param role   What it is.
         * @param key    How it is told apart from the others: absolute, lexically
         *               normal and folded as the platform folds names; empty when it
         *               could not be made.
         * @param shown  How it is printed.
         * @param traits What it holds.
         */
        void keep(const std::string& role, const std::filesystem::path::string_type& key,
                  const std::string& shown, PathTraits traits);

        /**
         * @brief Whether the run excludes a source.
         * @param file The source, absolute.
         * @return true when one of the run's exclusion globs matches it.
         */
        bool excluded(const std::string& file) const;

    private:
        std::vector<Entry>                           flagged;  // in the order they were added
        std::set<std::filesystem::path::string_type> seen;     // their keys
        std::vector<std::string>                     excludes; // what the run excludes
        bool                                         done = false; // printed, or none was owed
    };
} // namespace envy_ast
