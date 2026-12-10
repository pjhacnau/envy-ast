/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Deviations.cpp
* Description: Reading and writing the project's deviation records.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Deviations.hpp"
#include <Document.hpp>
#include <Platform.hpp>
#include <PlanDocument.hpp>

#include <fstream>
#include <iterator>
#include <utility>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief The `name` a file this window creates carries. */
        constexpr const char* kPlanName = "deviations";

        /**
         * @brief Whether a record's guideline names the one a finding reports.
         *
         * The record may spell it as the identifier this window uses or as the
         * number a compliance document uses, and the analyser resolves both. So
         * "R107" matches "R107", and "Rule 11.4" matches the tail of
         * "MISRA C:2025 Rule 11.4" — on a component boundary, so that
         * "Rule 11.4" never matches "Rule 111.4".
         *
         * @param written   What the record says.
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

        /** @brief Written prettified: the file is committed and read by people. */
        constexpr glz::opts kPretty{ .prettify = true };
    } // namespace

    std::filesystem::path Deviations::FileIn(const std::filesystem::path& project_root)
    {
        return project_root / kFileName;
    }

    void Deviations::Clear()
    {
        root_path.clear();
        root_text.clear();
        file_path.clear();
        path_text.clear();
        problem.clear();
        records.clear();
        moved.clear();

        frame = PlanFrame();
    }

    void Deviations::Open(const std::string& project_root)
    {
        Clear();

        if (project_root.empty())
        {
            return;
        }

        /* Absolute from the start. A root named on the command line
           (`envy-ast-ui proj --run`) arrives relative, and a relative root makes
           every anchor fall back to the report's absolute spelling and every
           relative record resolve to a path no report names. */
        std::error_code whole_error;

        root_path = Platform::FromUtf8(project_root);
        root_path = std::filesystem::absolute(root_path, whole_error).lexically_normal();

        if (whole_error)
        {
            root_path = Platform::FromUtf8(project_root);
        }

        root_text  = Platform::ToUtf8(root_path);
        file_path  = FileIn(root_path);
        path_text  = Platform::ToUtf8(file_path);
        frame.name = kPlanName;

        std::error_code error;

        /* No file is the ordinary case: a project has no records until somebody
           writes one, and saying so would be reporting the absence of something
           nobody asked for. */
        if (!std::filesystem::exists(file_path, error))
        {
            return;
        }

        std::ifstream stream(file_path, std::ios::binary);

        if (!stream.is_open())
        {
            problem = "This project's deviation records could not be opened.";

            return;
        }

        const std::string buffer((std::istreambuf_iterator<char>(stream)),
                                 std::istreambuf_iterator<char>());

        plan::Profile document;

        /* Strict, exactly as the analyser reads it. A key this cannot understand
           is one the analyser would refuse the whole run over, so the useful
           thing to do with it is say so — and, above all, not rewrite the file
           and drop it. */
        const glz::error_ctx failed = glz::read_json(document, buffer);

        if (failed)
        {
            problem = "This project's deviation records could not be read: " +
                      glz::format_error(failed, buffer) +
                      "  Nothing will be written until the file is fixed.";

            return;
        }

        /* Everything the file said about itself, kept verbatim. A `$schema` is
           the project's, never this window's: kept when the file carried one,
           and never supplied, since a committed file cannot know where the
           schema beside the program is installed. */
        if (document.schema.has_value())
        {
            frame.schema = *document.schema;
        }

        if (!document.name.empty())
        {
            frame.name = document.name;
        }

        frame.extends   = document.extends;
        frame.standard  = document.standard;
        frame.supplier  = document.agreed.supplier;
        frame.acquirer  = document.agreed.acquirer;
        frame.agreed_on = document.agreed.date;

        Recategorized change;

        moved.reserve(document.recategorize.size());

        for (const plan::Recategorization& entry : document.recategorize)
        {
            change.guideline = entry.guideline;
            change.to        = entry.to;
            change.rationale = entry.rationale;

            moved.push_back(change);
        }

        Record record;

        records.reserve(document.deviations.size());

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

            records.push_back(record);
        }
    }

    std::string Deviations::Resolved(const std::string& file) const
    {
        return Document::Resolved(root_text, file);
    }

    std::string Deviations::Anchor(const std::string& file) const
    {
        return Document::Relative(root_text, file);
    }

    size_t Deviations::IndexOf(const std::string& guideline, const std::string& reference,
                               const std::string& file, uint32_t line) const
    {
        /* Both sides normalised against the project root. The finding's file is
           the absolute path the report carries and a record's may be relative
           (the way this window writes them now) or absolute (the way it wrote
           them before 2026-09-25, and the way a person may): compared as text,
           a relative record is invisible to the panel that wrote it. */
        const std::string wanted = Resolved(file);

        for (size_t i = 0U; i < records.size(); ++i)
        {
            if ((records[i].line == line) && (Resolved(records[i].file) == wanted) &&
                names_same(records[i].guideline, guideline, reference))
            {
                return i;
            }
        }

        return kNotHeld;
    }

    const Record* Deviations::Find(const std::string& guideline, const std::string& reference,
                                   const std::string& file, uint32_t line) const
    {
        const size_t at = IndexOf(guideline, reference, file, line);

        if (at == kNotHeld)
        {
            return nullptr;
        }

        return &records[at];
    }

    bool Deviations::Write(const Record& record, const std::string& reference,
                           std::string& failure)
    {
        if (!Writable())
        {
            failure = problem.empty() ? std::string("There is no project to record against.")
                                      : problem;

            return false;
        }

        /* Changed on a copy, and the copy kept only once the file has taken it.
           A write that fails halfway would otherwise leave this window showing a
           record the next run will never read. */
        std::vector<Record> next = records;

        /* Stored relative to the project root. The record it replaces is
           found by the normalised comparison, so one that carried an absolute
           anchor is replaced rather than joined by a second — and that
           replacement is the whole of the migration: this record, now,
           because the reader saved it. */
        Record stored = record;

        stored.file = Anchor(record.file);

        /* Looked for with the guideline's full reference, exactly as Find was
           asked by the panel: a record written by hand says "Rule 15.6" where
           this window says "R001", and looking for the identifier alone would
           miss the record the panel is editing and append a second beside it —
           the duplicate the analyser's last-wins merge then hides. */
        const size_t at = IndexOf(stored.guideline, reference, stored.file, stored.line);

        if (at == kNotHeld)
        {
            next.push_back(stored);
        }
        else
        {
            next[at] = stored;
        }

        return Save(next, failure);
    }

    bool Deviations::Remove(const std::string& guideline, const std::string& reference,
                            const std::string& file, uint32_t line, std::string& failure)
    {
        if (!Writable())
        {
            failure = problem.empty() ? std::string("There is no project to record against.")
                                      : problem;

            return false;
        }

        const size_t at = IndexOf(guideline, reference, file, line);

        if (at == kNotHeld)
        {
            return true;
        }

        std::vector<Record> next = records;

        next.erase(next.begin() + static_cast<std::ptrdiff_t>(at));

        return Save(next, failure);
    }

    bool Deviations::Save(const std::vector<Record>& wanted, std::string& failure)
    {
        plan::Profile document;

        /* The document as it was, not a fresh one with the records dropped into
           it. Everything here came out of the file and goes back into it. */
        if (!frame.schema.empty())
        {
            document.schema = frame.schema;
        }

        document.name            = frame.name;
        document.extends         = frame.extends;
        document.standard        = frame.standard;
        document.agreed.supplier = frame.supplier;
        document.agreed.acquirer = frame.acquirer;
        document.agreed.date     = frame.agreed_on;

        plan::Recategorization change;

        document.recategorize.reserve(moved.size());

        for (const Recategorized& entry : moved)
        {
            change.guideline = entry.guideline;
            change.to        = entry.to;
            change.rationale = entry.rationale;

            document.recategorize.push_back(change);
        }

        plan::Deviation entry;

        document.deviations.reserve(wanted.size());

        for (const Record& record : wanted)
        {
            entry.guideline = record.guideline;

            /* A scope and an anchor are never both set: one says "these files",
               the other "this line", and the analyser refuses a record that asks
               both questions with one answer. Every record this window writes is
               about one finding, so it always anchors — and a record it merely
               read keeps whichever of the two it arrived with. Writing an empty
               scope over a scoped record does not lose a field, it *widens the
               record to the whole project*, which is a different compliance
               document from the one the project committed. */
            entry.scope       = record.scope;
            entry.anchor.file = record.file;
            entry.anchor.line = record.line;
            entry.anchor.text = record.text;
            entry.rationale   = record.rationale;
            entry.precautions = record.precautions;
            entry.approved.by = record.approver;

            entry.approved.date = record.agreed_on;

            document.deviations.push_back(entry);
        }

        std::string buffer;

        if (glz::write<kPretty>(document, buffer))
        {
            failure = "The deviation records could not be composed.";

            return false;
        }

        std::error_code error;

        std::filesystem::create_directories(file_path.parent_path(), error);

        /* Written beside the file and then moved onto it. Opening the real file
           with `trunc` destroys the project's records before a byte of the
           replacement exists, so a full disk, a dropped network share or a
           process that dies in between takes a committed compliance document
           with it. A rename is the one step the filesystem will not leave half
           done. */
        std::filesystem::path draft = file_path;

        draft += ".writing";

        {
            std::ofstream stream(draft, std::ios::binary | std::ios::trunc);

            if (!stream.is_open())
            {
                failure = "The deviation records could not be written to " + path_text + ".";

                return false;
            }

            stream.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            stream.put('\n');

            /* Closed explicitly and then asked whether that worked: a stream
               flushed by its destructor reports nothing to anybody, and the
               bytes this one is carrying are the whole point of the operation. */
            stream.close();

            if (!stream.good())
            {
                std::filesystem::remove(draft, error);

                failure = "The deviation records could not be written to " + path_text + ".";

                return false;
            }
        }

        std::filesystem::rename(draft, file_path, error);

        if (error)
        {
            std::filesystem::remove(draft, error);

            failure =
                "The deviation records were written but could not replace " + path_text + ".";

            return false;
        }

        records = wanted;

        return true;
    }
} // namespace envy_ast::ui
