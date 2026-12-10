/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Plan.cpp
* Description: Reading and writing the project's plan.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 30.11.2026    Iaroslav Zaikin      Viewer: a compact
*                                    intake, the plan
*                                    dialog's own plan, a
*                                    visible caret
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Plan.hpp"
#include <PlanDocument.hpp>
#include <Platform.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief The `name` a plan this window creates carries. */
        constexpr const char* kPlanName = "project";

        /** @brief Written prettified: the file is committed and read by people. */
        constexpr glz::opts kPretty{ .prettify = true };

        /**
         * @brief Whether a plan entry names the guideline a finding reports.
         *
         * Both spellings, for the reason Deviations.cpp gives: a plan written by
         * hand names guidelines the way a compliance document does. The tail
         * match is on a component boundary, so "Dir 4.6" never matches
         * "Dir 14.6".
         *
         * @param written   What the plan says.
         * @param guideline The rule identifier.
         * @param reference The guideline in full.
         * @return true when they name the same guideline.
         */
        bool names_same(const std::string& written, const std::string& guideline,
                        const std::string& reference)
        {
            if (written.empty())
            {
                return false;
            }

            if (written == guideline)
            {
                return true;
            }

            if ((reference.size() <= written.size()) ||
                (reference.compare(reference.size() - written.size(), written.size(),
                                   written) != 0))
            {
                return false;
            }

            return reference[reference.size() - written.size() - 1U] == ' ';
        }

        /**
         * @brief Whether a string holds anything but whitespace.
         * @param text The string.
         * @return true when it does.
         */
        bool has_words(const std::string& text)
        {
            return text.find_first_not_of(" \t\r\n") != std::string::npos;
        }
    } // namespace

    std::filesystem::path Plan::FileIn(const std::filesystem::path& project_root)
    {
        return project_root / kFileName;
    }

    std::filesystem::path Plan::ShippedDirectory(const std::filesystem::path& analyser_dir)
    {
        std::error_code error;

        /* Beside the analyser first, which is where a package puts them and
           where the analyser itself looks first. The order and the reasons are
           the CLI's own: a delivered package is self-contained and never reaches
           back to a machine that does not exist. */
        if (!analyser_dir.empty())
        {
            const std::filesystem::path beside = analyser_dir / "profiles";

            if (std::filesystem::is_directory(beside, error))
            {
                return beside;
            }
        }

#ifdef ENVY_AST_UI_PROFILES_DIR
        const std::filesystem::path recorded(ENVY_AST_UI_PROFILES_DIR);

        if (!recorded.empty() && std::filesystem::is_directory(recorded, error))
        {
            return recorded;
        }
#endif

        /* Neither. The caller says so rather than offering a list it made up:
           naming a plan this installation cannot resolve would have the analyser
           refuse the run, exit 2, over a choice this window presented. */
        return std::filesystem::path();
    }

    std::vector<PlanChoice> Plan::Offered(const std::filesystem::path& analyser_dir,
                                          const std::string&           project_root)
    {
        std::vector<PlanChoice> offered;

        const std::filesystem::path shipped = ShippedDirectory(analyser_dir);

        std::error_code error;

        PlanChoice choice;

        /* The project's own, first: it is the reader's own and the one a
           committed decision belongs in, and it is what a run gets with no plan
           named. Offered before it is written too — the user's instruction of
           2026-11-29, that the list offer the reader's plan and not only the
           shipped ones. Choosing it then names no plan, and the analyser judges
           against the standard as written until a decision writes the file. */
        if (!project_root.empty())
        {
            const std::filesystem::path own = FileIn(Platform::FromUtf8(project_root));

            choice = PlanChoice();

            choice.path    = own;
            choice.project = true;
            choice.exists  = std::filesystem::is_regular_file(own, error);

            if (choice.exists)
            {
                choice.readable = Describe(own, choice);
            }

            /* Named by its file rather than by what it calls itself. A
               reader recognises `envy-ast-profile.json` — it is the name the
               analyser auto-loads and the name in their repository — where
               the `name` inside it is whatever somebody once typed. */
            choice.name = kFileName;

            offered.push_back(choice);
        }

        if (!shipped.empty())
        {
            std::vector<std::filesystem::path> files;

            for (const std::filesystem::directory_entry& entry :
                 std::filesystem::directory_iterator(shipped, error))
            {
                if (entry.is_regular_file(error) && (entry.path().extension() == ".json"))
                {
                    files.push_back(entry.path());
                }
            }

            /* By file name, so the list is the same on every machine. A
               directory iterator promises no order at all. */
            std::sort(files.begin(), files.end());

            for (const std::filesystem::path& file : files)
            {
                choice = PlanChoice();

                choice.name = file.stem().string();
                choice.path = file;

                if (Describe(file, choice))
                {
                    offered.push_back(choice);
                }
            }
        }

        return offered;
    }

    bool Plan::Describe(const std::filesystem::path& file, PlanChoice& into)
    {
        std::ifstream stream(file, std::ios::binary);

        if (!stream.is_open())
        {
            into.readable = false;

            return false;
        }

        const std::string buffer((std::istreambuf_iterator<char>(stream)),
                                 std::istreambuf_iterator<char>());

        plan::Profile document;

        if (glz::read_json(document, buffer))
        {
            into.readable = false;

            return false;
        }

        if (!document.name.empty())
        {
            into.name = document.name;
        }

        into.recategorized = static_cast<uint32_t>(document.recategorize.size());
        into.deviations    = static_cast<uint32_t>(document.deviations.size());

        for (const plan::Recategorization& change : document.recategorize)
        {
            if (change.to == kDisapplied)
            {
                ++into.disapplied;
            }
        }

        for (const plan::Deviation& record : document.deviations)
        {
            if (!record.approved.by.empty())
            {
                ++into.approved;
            }
        }

        return true;
    }

    void Plan::Clear()
    {
        file_path.clear();
        path_text.clear();
        problem.clear();
        name.clear();
        extends.clear();
        standard.clear();
        supplier.clear();
        acquirer.clear();
        agreed_on.clear();
        schema.clear();
        moves.clear();
        carried.clear();

        present = false;
        ours    = true;
    }

    bool Plan::NamesPath(const std::string& argument)
    {
        return (argument.find('/') != std::string::npos) ||
               (argument.find('\\') != std::string::npos) ||
               ((argument.size() > 5U) &&
                (argument.compare(argument.size() - 5U, 5U, ".json") == 0));
    }

    std::filesystem::path Plan::Resolve(const std::filesystem::path& analyser_dir,
                                        const std::string&           argument)
    {
        if (argument.empty())
        {
            return std::filesystem::path();
        }

        if (NamesPath(argument))
        {
            return Platform::FromUtf8(argument);
        }

        const std::filesystem::path shipped = ShippedDirectory(analyser_dir);

        /* Short rather than invented, exactly as ShippedDirectory is: naming a
           file this installation cannot produce would have a page report against
           a document nobody can read. */
        if (shipped.empty())
        {
            return std::filesystem::path();
        }

        return shipped / (argument + ".json");
    }

    void Plan::Open(const std::string& project_root)
    {
        if (project_root.empty())
        {
            Clear();

            return;
        }

        Read(FileIn(Platform::FromUtf8(project_root)), true);
    }

    void Plan::OpenElsewhere(const std::filesystem::path& file)
    {
        if (file.empty())
        {
            Clear();

            return;
        }

        Read(file, false);
    }

    void Plan::Read(const std::filesystem::path& file, bool is_ours)
    {
        Clear();

        ours = is_ours;

        file_path = file;
        path_text = Platform::ToUtf8(file_path);
        name      = kPlanName;

        std::error_code error;

        /* No plan is the ordinary case. Most projects have none until somebody
           makes a decision, and reporting the absence of one would be reporting
           that nothing has happened yet. */
        if (!std::filesystem::exists(file_path, error))
        {
            return;
        }

        present = true;

        std::ifstream stream(file_path, std::ios::binary);

        if (!stream.is_open())
        {
            problem = "This project's plan could not be opened.";

            return;
        }

        const std::string buffer((std::istreambuf_iterator<char>(stream)),
                                 std::istreambuf_iterator<char>());

        plan::Profile document;

        const glz::error_ctx failed = glz::read_json(document, buffer);

        if (failed)
        {
            problem =
                "This project's plan could not be read: " + glz::format_error(failed, buffer) +
                "  Nothing will be written until the file is fixed.";

            return;
        }

        /* A `$schema` is the project's: kept when the file carried one, never
           supplied, since a committed plan cannot know where the schema beside
           the program is installed. */
        if (document.schema.has_value())
        {
            schema = *document.schema;
        }

        if (!document.name.empty())
        {
            name = document.name;
        }

        extends   = document.extends;
        standard  = document.standard;
        supplier  = document.agreed.supplier;
        acquirer  = document.agreed.acquirer;
        agreed_on = document.agreed.date;

        Moved entry;

        moves.reserve(document.recategorize.size());

        for (const plan::Recategorization& change : document.recategorize)
        {
            entry.guideline = change.guideline;
            entry.to        = change.to;
            entry.rationale = change.rationale;

            moves.push_back(entry);
        }

        Record record;

        carried.reserve(document.deviations.size());

        for (const plan::Deviation& deviation : document.deviations)
        {
            record.guideline   = deviation.guideline;
            record.scope       = deviation.scope;
            record.file        = deviation.anchor.file;
            record.line        = deviation.anchor.line;
            record.text        = deviation.anchor.text;
            record.rationale   = deviation.rationale;
            record.precautions = deviation.precautions;
            record.approver    = deviation.approved.by;
            record.agreed_on   = deviation.approved.date;

            carried.push_back(record);
        }
    }

    size_t Plan::IndexOf(const std::string& guideline, const std::string& reference) const
    {
        for (size_t i = 0U; i < moves.size(); ++i)
        {
            if (names_same(moves[i].guideline, guideline, reference))
            {
                return i;
            }
        }

        return kNotHeld;
    }

    const Moved* Plan::Find(const std::string& guideline, const std::string& reference) const
    {
        const size_t at = IndexOf(guideline, reference);

        if (at == kNotHeld)
        {
            return nullptr;
        }

        return &moves[at];
    }

    bool Plan::Disapply(const std::string& guideline, const std::string& reference,
                        const std::string& rationale, const std::string& starts_from,
                        std::string& failure)
    {
        return Move(guideline, reference, kDisapplied, rationale, starts_from, failure);
    }

    bool Plan::Move(const std::string& guideline, const std::string& reference,
                    const std::string& to, const std::string& rationale,
                    const std::string& starts_from, std::string& failure)
    {
        if (!Writable())
        {
            failure = problem.empty() ? std::string("There is no project to record against.")
                                      : problem;

            return false;
        }

        /* The analyser requires a rationale for a Disapply and refuses the plan
           without one, exit 2, before a line of source is read. Refusing here as
           well is not belt and braces: a plan written without one would fail the
           *next* run, long after the reader had moved on. */
        if (!has_words(rationale))
        {
            failure = (to == kDisapplied)
                          ? "A guideline is withdrawn with a reason or not at all."
                          : "A guideline is re-categorized with a reason or not at all.";

            return false;
        }

        /* A plan this window creates starts from whatever the run was judged
           against, so the project's decisions read as a diff rather than as a
           replacement — which is what `extends` is for. Only on creation: a plan
           that already exists has made this choice, and it is not this window's
           to revisit. */
        if (!present && extends.empty() && (starts_from != name))
        {
            extends = starts_from;
        }

        std::vector<Moved> wanted = moves;

        const size_t at = IndexOf(guideline, reference);

        Moved entry;

        /* An entry that is already there keeps the name the file gave it. The
           plan is a document somebody maintains and reviews as a diff, so
           changing a guideline's category should change the category and not
           rename the guideline underneath it. */
        entry.guideline = (at == kNotHeld) ? guideline : moves[at].guideline;
        entry.to        = to;
        entry.rationale = rationale;

        if (at == kNotHeld)
        {
            wanted.push_back(entry);
        }
        else
        {
            wanted[at] = entry;
        }

        return Save(wanted, failure);
    }

    bool Plan::Rename(const std::string& to, const std::string& starts_from,
                      std::string& failure)
    {
        if (!Writable())
        {
            failure = problem.empty() ? std::string("There is no project to record against.")
                                      : problem;

            return false;
        }

        if (!has_words(to))
        {
            failure = "A plan is called something or it is not a document.";

            return false;
        }

        /* The same rule Move follows, and for the same reason: only on
           creation. A plan that already exists has made this choice and it is
           not this window's to revisit. */
        if (!present && extends.empty() && (starts_from != to))
        {
            extends = starts_from;
        }

        const std::string was = name;

        name = to;

        if (Save(moves, failure))
        {
            return true;
        }

        name = was;

        return false;
    }

    bool Plan::Restore(const std::string& guideline, const std::string& reference,
                       std::string& failure)
    {
        if (!Writable())
        {
            failure = problem.empty() ? std::string("There is no project to record against.")
                                      : problem;

            return false;
        }

        const size_t at = IndexOf(guideline, reference);

        if (at == kNotHeld)
        {
            return true;
        }

        std::vector<Moved> wanted = moves;

        wanted.erase(wanted.begin() + static_cast<std::ptrdiff_t>(at));

        return Save(wanted, failure);
    }

    bool Plan::Save(const std::vector<Moved>& wanted, std::string& failure)
    {
        plan::Profile document;

        /* The document as it was, with one list replaced. Everything else came
           out of the file and goes back into it untouched. */
        if (!schema.empty())
        {
            document.schema = schema;
        }

        document.name            = name;
        document.extends         = extends;
        document.standard        = standard;
        document.agreed.supplier = supplier;
        document.agreed.acquirer = acquirer;
        document.agreed.date     = agreed_on;

        plan::Recategorization change;

        document.recategorize.reserve(wanted.size());

        for (const Moved& entry : wanted)
        {
            change.guideline = entry.guideline;
            change.to        = entry.to;
            change.rationale = entry.rationale;

            document.recategorize.push_back(change);
        }

        plan::Deviation record;

        document.deviations.reserve(carried.size());

        for (const Record& held : carried)
        {
            record.guideline   = held.guideline;
            record.scope       = held.scope;
            record.anchor.file = held.file;
            record.anchor.line = held.line;
            record.anchor.text = held.text;
            record.rationale   = held.rationale;
            record.precautions = held.precautions;
            record.approved.by = held.approver;

            record.approved.date = held.agreed_on;

            document.deviations.push_back(record);
        }

        std::string buffer;

        if (glz::write<kPretty>(document, buffer))
        {
            failure = "The plan could not be composed.";

            return false;
        }

        std::error_code error;

        std::filesystem::create_directories(file_path.parent_path(), error);

        /* Written beside the file and then moved onto it, for the reason
           Deviations.cpp gives: a rename is the one step the filesystem will not
           leave half done. */
        std::filesystem::path draft = file_path;

        draft += ".writing";

        {
            std::ofstream stream(draft, std::ios::binary | std::ios::trunc);

            if (!stream.is_open())
            {
                failure = "The plan could not be written to " + path_text + ".";

                return false;
            }

            stream.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            stream.put('\n');
            stream.close();

            if (!stream.good())
            {
                std::filesystem::remove(draft, error);

                failure = "The plan could not be written to " + path_text + ".";

                return false;
            }
        }

        std::filesystem::rename(draft, file_path, error);

        if (error)
        {
            std::filesystem::remove(draft, error);

            failure = "The plan was written but could not replace " + path_text + ".";

            return false;
        }

        moves   = wanted;
        present = true;

        return true;
    }
} // namespace envy_ast::ui
