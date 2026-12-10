/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Plan.hpp
* Description: The project's own guideline re-categorization plan.
*
* Comment:
*   MISRA gives a project two instruments and the guideline's own category says
*   which one applies: an Advisory guideline is Disapplied, a Required one is
*   deviated from.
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

#pragma once

#include <Deviations.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   One guideline the plan judges at a category other than the standard's.
     *
     *   `to` is the standard's own word — "Mandatory", "Required", "Advisory" or
     *   "Disapplied" — and is kept as text rather than as an enumeration because
     *   it is what the file says and what the analyser reads. A value this
     *   window does not recognise is still carried back out unchanged.
     */
    struct Moved
    {
        std::string guideline; ///< As the plan spells it: "R207", "Rule 11.4", "Dir 4.6".
        std::string to;        ///< The category it is judged at.
        std::string rationale; ///< Why. The analyser requires one for a Disapply.
    };

    /*
     *   One plan a reader may choose, and what can be said about it.
     *
     *   Everything here is read out of the file itself. There is no description
     *   field in the schema — the analyser refuses a plan carrying a key its own
     *   structure has no member for, so one could not be added without breaking
     *   every version of the tool that already ships — so what a plan *does* is
     *   stated as counts of what it holds. A count is a fact about the document;
     *   a sentence about it would be this window's opinion of somebody else's
     *   compliance decision.
     */
    struct PlanChoice
    {
        std::string           name;                  ///< What the plan calls itself.
        std::filesystem::path path;                  ///< Where it is.
        bool                  project       = false; ///< The project's own, from its root.
        bool                  exists        = true; ///< False for the project's own, unwritten.
        bool                  readable      = true; ///< Whether it could be read at all.
        uint32_t              recategorized = 0U;   ///< Guidelines it moves.
        uint32_t              disapplied    = 0U;   ///< Of those, how many it withdraws.
        uint32_t              deviations    = 0U;   ///< Records it carries.
        uint32_t              approved      = 0U;   ///< Of those, how many are agreed.
    };

    /*
     *   The project's plan.
     *
     *   Open() is total, and a project with no plan is the ordinary case rather
     *   than a fault: most have none until somebody makes a decision. Every
     *   method that changes the file writes the whole of it and says whether it
     *   could.
     */
    class Plan
    {
    public: // Opening
        /**
         * @brief Read the project's plan, if it has one.
         * @param project_root The project root, as UTF-8.
         */
        void Open(const std::string& project_root);

        /**
         * @brief Read a plan this project does not own.
         *
         * The plan a run was judged against, when that is one this installation
         * ships rather than the project's own. It is read exactly as a project's
         * plan is read and is **never writable**: a window that wrote into a
         * shipped document would change what every other project on the machine
         * is judged by.
         *
         * @param file The plan file.
         */
        void OpenElsewhere(const std::filesystem::path& file);

        /** @brief Forget the project. */
        void Clear();

    public: // What is there
        /** @brief Where the plan is kept, as UTF-8; empty when no project is open. */
        const std::string& Path() const
        {
            return path_text;
        }

        /** @brief Why the plan could not be read; empty when it could, or is absent. */
        const std::string& Problem() const
        {
            return problem;
        }

        /** @brief Whether the project already has a plan of its own. */
        bool Exists() const
        {
            return present;
        }

        /** @brief Whether this is the project's own plan rather than a borrowed one. */
        bool Ours() const
        {
            return ours;
        }

        /** @brief Whether a decision may be written. */
        bool Writable() const
        {
            return ours && !path_text.empty() && problem.empty();
        }

        /** @brief What the plan calls itself. */
        const std::string& Name() const
        {
            return name;
        }

        /** @brief The built-in plan it starts from; empty when it starts from none. */
        const std::string& Extends() const
        {
            return extends;
        }

        /**
         * @brief Every deviation record the plan itself carries.
         *
         * A plan may hold records as well as moves — the shipped `embedded` one
         * holds twelve — and they are the project's records exactly as the ones
         * in `envy-ast-deviations.json` are. They are kept here so that writing
         * the plan does not lose them; this is how a page that reads them all
         * gets at them.
         */
        const std::vector<Record>& Carried() const
        {
            return carried;
        }

        /** @brief Every guideline it moves. */
        const std::vector<Moved>& Moves() const
        {
            return moves;
        }

        /**
         * @brief Who wrote the plan, as the file states it.
         *
         * The three below are documentation and the analyser reads none of
         * them -- but a plan is a document agreed between two parties, and an
         * auditor reads the parties before they read a single entry. They are
         * carried through every write and shown on the editor's own page, which
         * is the only way a project ever learns they are blank.
         */
        const std::string& Supplier() const
        {
            return supplier;
        }

        /** @brief Who the plan was agreed with. */
        const std::string& Acquirer() const
        {
            return acquirer;
        }

        /** @brief When it was agreed. */
        const std::string& AgreedOn() const
        {
            return agreed_on;
        }

        /**
         * @brief What this plan says about one guideline, if it says anything.
         *
         * Both spellings are accepted — the identifier this window uses and the
         * number a compliance document uses — for the reason Deviations::Find
         * gives: a plan written by hand names guidelines the auditor's way.
         *
         * @param guideline The rule identifier, e.g. "R207".
         * @param reference The guideline in full, e.g. "MISRA C:2025 Dir 4.6".
         * @return The entry, or null when the plan leaves it where the standard put it.
         */
        const Moved* Find(const std::string& guideline, const std::string& reference) const;

    public: // Deciding
        /**
         * @brief Record that the project does not answer for a guideline.
         *
         * Writes a re-categorization to "Disapplied". **Project-wide**: it is
         * not about the finding the reader was looking at, and a screen offering
         * it has to say so.
         *
         * @param guideline The rule identifier to write, e.g. "R207".
         * @param reference The guideline in full, e.g. "MISRA C:2025 Dir 4.6",
         *                  so that an entry the file spells the auditor's way is
         *                  found and replaced rather than written twice.
         * @param rationale Why. Refused when it holds nothing but whitespace.
         * @param starts_from A built-in plan a newly created file should extend,
         *                    so that the project's decisions read as a diff
         *                    against it rather than replacing it. Ignored when
         *                    the project already has a plan.
         * @param failure   Why it could not be written, when it could not.
         * @return true when the plan was written.
         */
        bool Disapply(const std::string& guideline, const std::string& reference,
                      const std::string& rationale, const std::string& starts_from,
                      std::string& failure);

        /**
         * @brief Judge a guideline at another category, project-wide.
         *
         * The general form of the above, and the editor's one way in. Whether
         * the move is one the standard permits is **not** decided here: the
         * control that offered it decides that before it is pressed, and the
         * analyser refuses a plan it does not permit before a line of source is
         * read. What is enforced here is the other requirement, which no other
         * layer can check in time: a move without a rationale is not written.
         *
         * @param guideline   The rule identifier to write, e.g. "R133".
         * @param reference   The guideline in full, e.g. "MISRA C:2025 Rule 19.2".
         *                    **Load-bearing.** A plan is a document people write
         *                    by hand, and one that names its guidelines the
         *                    auditor's way -- "Dir 4.6" rather than "R207" -- is
         *                    the ordinary case. Without the reference an entry
         *                    that already exists is not found, and the same
         *                    guideline is written a second time under the other
         *                    spelling.
         * @param to          The category it is to be judged at.
         * @param rationale   Why. Refused when it holds nothing but whitespace.
         * @param starts_from A built-in plan a newly created file should extend.
         * @param failure     Why it could not be written, when it could not.
         * @return true when the plan was written.
         */
        bool Move(const std::string& guideline, const std::string& reference,
                  const std::string& to, const std::string& rationale,
                  const std::string& starts_from, std::string& failure);

        /**
         * @brief Take a guideline's entry out and write the plan again.
         * @param guideline The rule identifier.
         * @param reference The guideline in full.
         * @param failure   Why it could not be written, when it could not.
         * @return true when the plan was written.
         */
        bool Restore(const std::string& guideline, const std::string& reference,
                     std::string& failure);

        /**
         * @brief Give the project's plan a name, creating it if it has none.
         *
         * **A compliance document with no name is a defect**, and until this
         * existed every plan this window wrote was called "project" — which
         * says nothing to the auditor who reads the name first. Creating the
         * file from here is deliberate: a plan carrying a name, the parties and
         * no moves at all is a legal document and a reasonable place to start.
         *
         * @param to          What to call it. Refused when it is only whitespace.
         * @param starts_from A built-in plan a newly created file should extend.
         * @param failure     Why it could not be written, when it could not.
         * @return true when the plan was written.
         */
        bool Rename(const std::string& to, const std::string& starts_from,
                    std::string& failure);

    public: // What this installation offers
        /**
         * @brief Every plan a reader may choose: the project's own, then the shipped ones.
         *
         * The project's own is offered whenever there is a root to look in,
         * written or not: it is what the analyser loads with no plan named, so
         * choosing it is choosing to name none — and before it exists that is
         * the standard as written. The shipped plans are discovered rather
         * than listed: whatever is in the `profiles` directory this
         * installation carries, so a fourth one appears here the day it ships
         * and this window needs no edit. Where that directory cannot be found
         * none are offered rather than invented, and the caller says so.
         *
         * @param analyser_dir Where `envy-ast.exe` is; its `profiles` directory is
         *                     tried first, exactly as the analyser tries it.
         * @param project_root The project root, whose own plan is offered first.
         * @return The plans; empty only with no root and no shipped plans.
         */
        static std::vector<PlanChoice> Offered(const std::filesystem::path& analyser_dir,
                                               const std::string&           project_root);

        /**
         * @brief Where this installation keeps the plans it ships.
         * @param analyser_dir Where `envy-ast.exe` is.
         * @return The directory, or empty when there is none to be found.
         */
        static std::filesystem::path
        ShippedDirectory(const std::filesystem::path& analyser_dir);

        /**
         * @brief Whether a `--profile=` value is a path rather than a plan's name.
         *
         * The analyser's own test, restated: a value carrying a separator or
         * ending in `.json` is a path, and anything else names a plan this
         * installation ships. It lives here because the module that owns plan
         * files is the right place for it and two screens already need it.
         *
         * @param argument What `--profile=` was given.
         * @return true when it names a path.
         */
        static bool NamesPath(const std::string& argument);

        /**
         * @brief The file a `--profile=` value names.
         *
         * **Not the report's own plan line.** That is what the plan calls
         * itself, and reads "embedded (extends x)" where it extends one — a
         * label for a reader rather than something that resolves to a file.
         *
         * @param analyser_dir Where `envy-ast.exe` is.
         * @param argument     What `--profile=` was given; may be empty.
         * @return The file, or empty when nothing was named or this
         *         installation has no shipped plans to look in.
         */
        static std::filesystem::path Resolve(const std::filesystem::path& analyser_dir,
                                             const std::string&           argument);

    public: // The name a project's plan carries
        /**
         * @brief Where a project keeps its plan.
         * @param project_root The project root.
         * @return The path, whether or not anything is there.
         */
        static std::filesystem::path FileIn(const std::filesystem::path& project_root);

        /** @brief The file name the analyser auto-loads from a project root. */
        static constexpr const char* kFileName = "envy-ast-profile.json";

        /** @brief The word the standard uses for a guideline a project withdraws. */
        static constexpr const char* kDisapplied = "Disapplied";

    private: // Reading
        /**
         * @brief Read one plan file into this object.
         * @param file      What to read.
         * @param is_ours   Whether the project owns it, and may therefore write it.
         */
        void Read(const std::filesystem::path& file, bool is_ours);

        /**
         * @brief Read one plan file and say what it holds.
         * @param file What to read.
         * @param into Where to put the counts; its `name` is replaced when the
         *             file calls itself something.
         * @return true when the file was read and understood.
         */
        static bool Describe(const std::filesystem::path& file, PlanChoice& into);

    private: // Writing
        /**
         * @brief Write a set of moves out, and keep it only if the file took it.
         * @param wanted  What the plan should hold.
         * @param failure Why it could not be written, when it could not.
         * @return true when the file was written.
         */
        bool Save(const std::vector<Moved>& wanted, std::string& failure);

        /**
         * @brief Where a guideline's entry sits in the list.
         * @param guideline The rule identifier.
         * @param reference The guideline in full.
         * @return The index, or `kNotHeld`.
         */
        size_t IndexOf(const std::string& guideline, const std::string& reference) const;

        /** @brief The plan says nothing about that guideline. */
        static constexpr size_t kNotHeld = static_cast<size_t>(-1);

    private:                                   // State
        std::filesystem::path file_path;       ///< Where the plan is kept.
        std::string           path_text;       ///< The same, as UTF-8, for the interface.
        std::string           problem;         ///< Why the plan could not be read.
        std::string           name;            ///< What it calls itself.
        std::string           extends;         ///< The built-in it starts from.
        std::string           standard;        ///< Documentation the file carried.
        std::string           supplier;        ///< The parties to it, carried untouched.
        std::string           acquirer;        ///< …
        std::string           agreed_on;       ///< …
        std::string           schema;          ///< The `$schema` it declared.
        bool                  present = false; ///< Whether the file was there.

        /* Whether this is the project's own plan. False for one read only to be
           shown, and it is what makes Writable() answer no — rather than every
           future caller having to remember which instance it is holding. */
        bool ours = true;

        std::vector<Moved> moves; ///< Every guideline it re-categorizes.

        /* The deviation records the plan itself carries. Never shown and never
           changed here — the detail pane writes its records to the *other* file
           — but a plan may hold them, and they have to survive this window
           writing a decision into the same document. Borrowed from Deviations
           rather than declared again: it is the same half of the same schema,
           and a second flattening of it is a second thing to keep in step. */
        std::vector<Record> carried; ///< Its deviation records, kept untouched.
    };
} // namespace envy_ast::ui
