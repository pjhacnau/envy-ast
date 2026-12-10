/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Deviations.hpp
* Description: The deviation records a reviewer wrote, in the file the next run
*              reads them back from.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   One deviation record, in the shape the analyser reads.
     *
     *   Flattened out of the analyser's nested structure on purpose: the panel
     *   asks about one finding, and a record it can fill in from a `Finding` and
     *   a rationale is one the screen can hold without a second vocabulary. The
     *   nesting is put back on the way to the file.
     */
    struct Record
    {
        std::string guideline;   ///< As the record spells it: "R001", "Rule 15.6", "Dir 4.6".
        std::string scope;       ///< A path or a glob, for a record that is not anchored.
        std::string file;        ///< The source file; project-relative when written here.
        uint32_t    line = 0U;   ///< The line the finding is on.
        std::string text;        ///< That line, trimmed — the staleness check.
        std::string rationale;   ///< Why the project deviates. Never empty.
        std::string precautions; ///< What keeps the deviation safe.
        std::string approver;    ///< Who agreed it; empty means it is a proposal.
        std::string agreed_on;   ///< When they agreed it.
    };

    /*
     *   One guideline the file moves to another category.
     *
     *   Never written by this window — the analyser refuses a deviations file
     *   that re-categorizes anything, and says so: that belongs in the plan,
     *   where it can be read as one document. It is carried here **only so that
     *   a file which has one is written back with it**. Dropping it would be
     *   this window quietly repairing a file the analyser would have refused,
     *   and the reviewer would never learn why their run had changed.
     */
    struct Recategorized
    {
        std::string guideline; ///< As the file spells it.
        std::string to;        ///< The category it is judged at.
        std::string rationale; ///< Why, which the analyser requires for a Disapply.
    };

    /*
     *   Everything in the file that is not a deviation record.
     *
     *   A deviations file is a *plan* document, and a project may have written
     *   any of this into it by hand: the standard it is against, the two
     *   organisations that agreed it, the built-in plan it extends. None of it
     *   is this window's, and all of it has to survive this window writing to
     *   the same file.
     */
    struct PlanFrame
    {
        std::string schema;    ///< "$schema" on the wire.
        std::string name;      ///< What the file calls itself.
        std::string extends;   ///< A built-in plan it starts from.
        std::string standard;  ///< Documentation, for a reader.
        std::string supplier;  ///< The parties to the agreement, and its date.
        std::string acquirer;  ///< …
        std::string agreed_on; ///< …
    };

    /*
     *   The project's file of deviation records.
     *
     *   Open() is total and an absent file is the ordinary case, not a fault:
     *   a project has no records until somebody writes one. Every method that
     *   changes the file writes the whole of it and says whether it could.
     */
    class Deviations
    {
    public: // Opening
        /**
         * @brief Read the project's records, if it has any.
         * @param project_root The project root, as UTF-8.
         */
        void Open(const std::string& project_root);

        /** @brief Forget the project. */
        void Clear();

    public: // What is there
        /** @brief Where the records are kept, as UTF-8; empty when no project is open. */
        const std::string& Path() const
        {
            return path_text;
        }

        /**
         * @brief Why the file could not be read; empty when it could, or is absent.
         *
         * A file that is there and unreadable is the one state in which nothing
         * may be written: see the note on this class.
         */
        const std::string& Problem() const
        {
            return problem;
        }

        /** @brief Whether a record may be written. */
        bool Writable() const
        {
            return !path_text.empty() && problem.empty();
        }

        /** @brief How many records the file holds. */
        size_t Count() const
        {
            return records.size();
        }

        /**
         * @brief Every record, in the order the file carries them.
         *
         * For the page that reads a hundred of them at once. A record is written
         * from one finding's panel and reviewed here, and those are different
         * jobs: one needs the finding in front of it, the other needs all of
         * them beside each other.
         */
        const std::vector<Record>& Held() const
        {
            return records;
        }

        /**
         * @brief The record covering one finding, if this file holds one.
         *
         * A record names its guideline the way a compliance document does, and
         * a person writing one by hand writes *"Rule 11.4"* where this window
         * writes *"R107"*. The analyser resolves both to the same guideline, so
         * a lookup that knew only the identifier would call a record invisible,
         * offer to write a second one, and leave the file with two records for
         * one finding. Both spellings are therefore accepted.
         *
         * @param guideline The rule identifier, e.g. "R107".
         * @param reference The guideline in full, e.g. "MISRA C:2025 Rule 11.4".
         * @param file      The source file, as the report spells it.
         * @param line      The line.
         * @return The record, or null when there is none.
         */
        const Record* Find(const std::string& guideline, const std::string& reference,
                           const std::string& file, uint32_t line) const;

        /**
         * @brief How a record written now names a file: relative to the project root.
         *
         * `/`-separated whatever the platform, because the file is committed and
         * read on other machines; `Document::Relative`, so that the anchor stored
         * and the anchor a row shows are one spelling. A file beside the root
         * begins `..`; only a file on another drive or share, which has no
         * relative form, keeps the spelling it was given.
         *
         * @param file The source file, as the report spells it.
         * @return The anchor to store.
         */
        std::string Anchor(const std::string& file) const;

    public: // Changing
        /**
         * @brief Add a record, or replace the one already covering that finding.
         *
         * The record's file is stored as Anchor() spells it, so a record that
         * carried an absolute anchor is migrated by being saved.
         *
         * @param record    What to write.
         * @param reference The guideline in full, as Find() was given it: the
         *                  record being replaced may name its guideline by
         *                  number, and is found only through this.
         * @param failure   Why it could not be written, when it could not.
         * @return true when the file was written.
         */
        bool Write(const Record& record, const std::string& reference, std::string& failure);

        /**
         * @brief Take a record out and write the file again.
         * @param guideline The rule identifier.
         * @param reference The guideline in full.
         * @param file      The source file.
         * @param line      The line.
         * @param failure   Why it could not be written, when it could not.
         * @return true when the file was written.
         */
        bool Remove(const std::string& guideline, const std::string& reference,
                    const std::string& file, uint32_t line, std::string& failure);

    public: // The name the analyser is pointed at
        /**
         * @brief Where a project keeps its records.
         * @param project_root The project root.
         * @return The path, whether or not anything is there.
         */
        static std::filesystem::path FileIn(const std::filesystem::path& project_root);

        /** @brief The file name, beside `envy-ast-profile.json` and named to match. */
        static constexpr const char* kFileName = "envy-ast-deviations.json";

    private: // Writing
        /**
         * @brief Write a set of records out, and keep it only if the file took it.
         *
         * The set is passed in rather than taken from the member, so that a
         * write which fails halfway leaves this object saying exactly what the
         * file still says.
         *
         * @param wanted  What the file should hold.
         * @param failure Why it could not be written, when it could not.
         * @return true when the file was written.
         */
        bool Save(const std::vector<Record>& wanted, std::string& failure);

        /**
         * @brief Where a record covering one finding sits in the list.
         * @param guideline The rule identifier.
         * @param reference The guideline in full.
         * @param file      The source file.
         * @param line      The line.
         * @return The index, or `kNotHeld`.
         */
        size_t IndexOf(const std::string& guideline, const std::string& reference,
                       const std::string& file, uint32_t line) const;

        /**
         * @brief A file as the analyser would resolve it: absolute, normal, `/`-separated.
         *
         * `Document::Resolved` against this project's root. The analyser
         * resolves `.` and `..` lexically on both sides too — the anchor through
         * `path_filter_to_glob`, the finding's file since 2026-09-25 — so the
         * panel sees a record as covering a finding exactly when the run does.
         * An empty path — a record that is scoped rather than anchored — stays
         * empty.
         *
         * @param file A record's anchor or a finding's file.
         * @return The form two spellings of one file agree on.
         */
        std::string Resolved(const std::string& file) const;

        /** @brief No record covers that finding. */
        static constexpr size_t kNotHeld = static_cast<size_t>(-1);

    private:                                // State
        std::filesystem::path root_path;    ///< What a record's file is relative to; absolute.
        std::string           root_text;    ///< The same, as UTF-8, for `Document`.
        std::filesystem::path file_path;    ///< Where the records are kept.
        std::string           path_text;    ///< The same, as UTF-8, for the interface.
        std::string           problem;      ///< Why the file could not be read.
        PlanFrame             frame;        ///< Everything in the file that is not a record.
        std::vector<Recategorized> moved;   ///< Its re-categorizations, carried untouched.
        std::vector<Record>        records; ///< What it holds.
    };
} // namespace envy_ast::ui
