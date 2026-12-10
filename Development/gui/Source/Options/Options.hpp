/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Options.hpp
* Description: What the analyser must be told to read raw sources.
*
* Comment:
*   A folder with no compile_commands.json, no .sln and no .vcxproj carries none
*   of the facts a C or C++ parser needs.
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

#include <Window.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace envy_ast::ui
{
    /*
     *   The full set of flags a raw-source run needs.
     *
     *   A standard left empty means "do not say", and the compiler's own default
     *   for that language is used — which is right for it by construction, and
     *   which the analyser warns about so that a report never quietly rests on a
     *   standard nobody chose.
     */
    struct RawSourceOptions
    {
        std::string std_c   = "c11";   ///< e.g. "c11"; empty for the compiler default.
        std::string std_cxx = "c++17"; ///< e.g. "c++17"; empty for the compiler default.
        std::string target;            ///< Triple; empty for this machine.

        std::vector<std::string> defines;  ///< NAME or NAME=VALUE, one per entry.
        std::vector<std::string> includes; ///< Directories, one per entry.
    };

    /*
     *   The modal that collects them.
     *
     *   Owns the text being typed, so that a half-finished include path survives
     *   a frame in which the reader looked at something else.
     */
    class Options
    {
    public: // Opening
        /**
         * @brief Open the dialog for one folder.
         *
         * The folder itself is offered as the first include path, because a
         * project whose headers sit beside its sources is the common case and
         * having to add it by hand every time is the kind of friction that makes
         * a tool feel unfinished. It can be removed like any other.
         *
         * @param folder The folder about to be analysed.
         */
        void Open(const std::filesystem::path& folder);

        /** @brief Whether the dialog is up. */
        bool IsOpen() const
        {
            return open;
        }

        /** @brief What the reader chose. Read after Draw returns true. */
        const RawSourceOptions& Chosen() const
        {
            return chosen;
        }

    public: // Frame
        /**
         * @brief Draw the modal.
         * @param dark   Whether the dark theme is active.
         * @param window Host window, for the fonts and the folder dialog.
         * @return true on the single frame the reader accepted.
         */
        bool Draw(bool dark, Window* window);

    private: // Sections
        /**
         * @brief One labelled row of the form.
         * @param label What it is.
         * @param hint  What it is for, drawn under the control.
         */
        void DrawLabel(const char* label, const char* hint);

        /**
         * @brief A language-standard chooser.
         * @param id      Unique control id.
         * @param values  The values offered, first entry meaning "do not say".
         * @param count   How many.
         * @param chosen_value The standard being edited.
         */
        void DrawStandard(const char* id, const char* const* values, int count,
                          std::string& chosen_value);

        /**
         * @brief An editable list of one-line entries with add and remove.
         * @param id      Unique control id.
         * @param hint    Placeholder text for the entry field.
         * @param entries The list being edited.
         * @param typed   The field being typed into.
         * @param browse  Whether to offer a folder-picker button.
         * @param window  Host window, for the folder dialog.
         */
        void DrawList(const char* id, const char* hint, std::vector<std::string>& entries,
                      std::string& typed, bool browse, Window* window);

    private:                                // State
        bool                  open = false; ///< Whether the modal is up.
        std::filesystem::path folder;       ///< What is about to be analysed.
        RawSourceOptions      chosen;       ///< The form's contents.

        std::string typed_define;  ///< The define being typed.
        std::string typed_include; ///< The include path being typed.
        std::string typed_target;  ///< A triple typed rather than picked.
    };
} // namespace envy_ast::ui
