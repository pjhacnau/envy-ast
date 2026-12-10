/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Survey.cpp
* Description: What the analyser says a dropped path is — implementation.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "Survey.hpp"

#include <glaze/glaze.hpp>

namespace envy_ast::ui
{
    namespace wire
    {
        /*
         *   The parts of envy-ast-describe/1 this screen shows.
         *
         *   Named for the document rather than for the screen, and read leniently:
         *   a field the analyser adds later must not stop this window reading the
         *   ones it already understands. The same convention Report/ follows.
         */
        struct UnitsIn
        {
            uint32_t total   = 0U;
            uint32_t c       = 0U;
            uint32_t cpp     = 0U;
            uint32_t skipped = 0U;
        };

        struct DescribeIn
        {
            std::string              schema;
            std::string              input;
            bool                     readable = false;
            std::string              problem;
            UnitsIn                  units;
            std::string              source_root;
            std::vector<std::string> warnings;
        };
    } // namespace wire

    namespace
    {
        /** @brief Ignore keys this viewer does not model; see the wire comment. */
        constexpr glz::opts kLenient{ .error_on_unknown_keys = false };

        /*
         *   Which flags a path wants.
         *
         *   A directory has to be walked, and the analyser refuses to walk one
         *   unless asked — the same refusal `analyse` makes, and for the same
         *   reason. Everything else names itself.
         */
        bool needs_recursive(const std::filesystem::path& path)
        {
            std::error_code ec;

            return std::filesystem::is_directory(path, ec);
        }
    } // namespace

    bool Survey::Start(const Analyser& analyser, const std::filesystem::path& path)
    {
        Reset();

        asked = true;

        if (analyser.origin == AnalyserOrigin::Missing)
        {
            problem  = "No analyser to ask.";
            finished = true;

            return false;
        }

        std::vector<std::string> arguments = { "describe", "--format=json" };

        if (needs_recursive(path))
        {
            arguments.emplace_back("--recursive");
        }

        arguments.push_back(path.string());

        /*
         *   Separate, and this is the first call in the product that asks for it.
         *   Standard output is a document here, and any note the analyser writes
         *   goes to standard error — through one pipe such a note would be the
         *   first thing glaze met.
         */
        if (!child.Start(analyser.path, arguments, std::filesystem::path(), problem,
                         Process::Streams::Separate))
        {
            finished = true;

            return false;
        }

        return true;
    }

    void Survey::Pump()
    {
        if (!asked || finished)
        {
            return;
        }

        document += child.TakeOutput();

        if (child.Running())
        {
            return;
        }

        /* Once more after it stopped: the reader thread appends what was in the pipe
           before it saw the end, and a document is exactly the thing that cannot be
           read short. The same reason Analysis::Pump takes a second helping. */
        document += child.TakeOutput();

        finished = true;

        /*
         *   The exit code before the document, which is the order a consumer is to
         *   read them in: a refused command exits with standard
         *   output EMPTY, and parsing first would report a malformed
         *   document where the honest answer is that nothing was produced.
         */
        const int32_t code = child.ExitCode();

        if (code != 0)
        {
            const std::string said = child.TakeDiagnostics();

            problem = said.empty() ? ("The analyser could not describe this project (exit " +
                                      std::to_string(code) + ").")
                                   : said;

            return;
        }

        wire::DescribeIn described;
        const auto       error = glz::read<kLenient>(described, document);

        if (error)
        {
            problem = "The analyser's description could not be read.";

            return;
        }

        readable      = described.readable;
        units.total   = described.units.total;
        units.c       = described.units.c;
        units.cpp     = described.units.cpp;
        units.skipped = described.units.skipped;
        warnings      = described.warnings;
        source_root   = Platform::FromUtf8(described.source_root);

        if (!readable)
        {
            problem = described.problem;
        }
    }

    void Survey::Reset()
    {
        child.Stop();

        asked    = false;
        finished = false;
        readable = false;
        units    = Units();

        document.clear();
        problem.clear();
        warnings.clear();
        source_root.clear();
    }

    std::string Survey::Line() const
    {
        if (!asked || !finished)
        {
            return std::string();
        }

        if (!readable)
        {
            return problem.empty() ? std::string("Nothing here envy-ast can read.") : problem;
        }

        if (units.total == 0U)
        {
            /* Worth saying plainly rather than as a zero. A project with sources but
               none envy-ast reads is one this tool is the wrong instrument for, and the
               reader should hear that before a run, not after an empty report. */
            return (units.skipped == 0U)
                       ? std::string("No translation units.")
                       : ("No C or C++ here: " + std::to_string(units.skipped) +
                          " unit(s) in neither language.");
        }

        std::string line = std::to_string(units.total) + " translation unit";

        if (units.total != 1U)
        {
            line += "s";
        }

        /* Both languages only where both are there: "1315 C, 0 C++" invites the reader
           to wonder what the zero is for. */
        if ((units.c != 0U) && (units.cpp != 0U))
        {
            line +=
                " — " + std::to_string(units.c) + " C, " + std::to_string(units.cpp) + " C++";
        }
        else if (units.cpp != 0U)
        {
            line += " — C++";
        }
        else
        {
            line += " — C";
        }

        if (units.skipped != 0U)
        {
            line += ", " + std::to_string(units.skipped) + " skipped";
        }

        return line;
    }
} // namespace envy_ast::ui
