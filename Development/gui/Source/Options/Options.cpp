/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Options.cpp
* Description: The raw-source options dialog.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Options.hpp"
#include <Palette.hpp>
#include <Platform.hpp>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>

namespace envy_ast::ui
{
    namespace
    {
        /** @brief Width of the modal, in unscaled pixels. */
        constexpr float kDialogWidth = 620.0f;

        /** @brief Tallest the modal is drawn, in unscaled pixels. */
        constexpr float kDialogHeight = 520.0f;

        /** @brief What an empty standard is called in the dropdown. */
        constexpr const char* kCompilerDefault = "(compiler default)";

        /** @brief What an empty target is called in the dropdown. */
        constexpr const char* kThisMachine = "(this machine)";

        /*
         *   The C standards this Clang accepts, in the order a MISRA project is
         *   likely to want them. Read from the toolchain: `clang -std=zzz` lists
         *   c89 c90 gnu89 gnu90 c99 gnu99 c11 gnu11 c17 c18 gnu17 gnu18 c23 gnu23
         *   c2y gnu2y. The gnu variants are omitted from the list rather than
         *   forbidden — they can still be typed, and MISRA has nothing good to say
         *   about compiler extensions anyway.
         */
        const char* const kCStandards[] = {
            kCompilerDefault, "c99", "c11", "c17", "c23", "c90"
        };

        /*
         *   The C++ standards, likewise. MISRA C++:2023 is written against C++17,
         *   which is why that is the default rather than the newest.
         */
        const char* const kCppStandards[] = { kCompilerDefault, "c++17", "c++14", "c++11",
                                              "c++20",          "c++23", "c++03" };

        /*
         *   Target triples. The first three are what this repository's own
         *   reference builds use — arm-none-eabi across the embedded cuts,
         *   x86_64-pc-linux-gnu across musl's 1 315 units — and the rest are
         *   registered targets of this Clang. The list is a convenience, not a
         *   gate: anything Clang accepts can be typed.
         */
        const char* const kTargets[] = { kThisMachine,
                                         "arm-none-eabi",
                                         "thumbv7em-none-eabi",
                                         "aarch64-none-elf",
                                         "riscv32-unknown-elf",
                                         "x86_64-pc-linux-gnu",
                                         "x86_64-pc-windows-msvc" };

        /**
         * @brief Whether a value is one of the offered ones.
         * @param values The list.
         * @param count  How many.
         * @param value  What to look for.
         * @return true when it is in the list.
         */
        bool listed(const char* const* values, int count, const std::string& value)
        {
            for (int i = 1; i < count; ++i)
            {
                if (value == values[i])
                {
                    return true;
                }
            }

            return false;
        }
    } // namespace

    void Options::Open(const std::filesystem::path& project)
    {
        folder = project;
        open   = true;

        chosen.defines.clear();
        chosen.includes.clear();

        /* The folder itself, because a project whose headers sit beside its
           sources is the ordinary case. Removable like any other entry. */
        chosen.includes.push_back(Platform::ToUtf8(project));

        typed_define.clear();
        typed_include.clear();
        typed_target = chosen.target;
    }

    void Options::DrawLabel(const char* label, const char* hint)
    {
        ImGui::TextUnformatted(label);

        if (hint != nullptr)
        {
            ImGui::TextDisabled("%s", hint);
        }
    }

    void Options::DrawStandard(const char* id, const char* const* values, int count,
                               std::string& chosen_value)
    {
        const std::string shown = chosen_value.empty() ? kCompilerDefault : chosen_value;

        ImGui::SetNextItemWidth(220.0f);

        if (ImGui::BeginCombo(id, shown.c_str()))
        {
            for (int i = 0; i < count; ++i)
            {
                const bool picked =
                    (i == 0) ? chosen_value.empty() : (chosen_value == values[i]);

                if (ImGui::Selectable(values[i], picked))
                {
                    chosen_value = (i == 0) ? std::string() : std::string(values[i]);
                }
            }

            ImGui::EndCombo();
        }
    }

    void Options::DrawList(const char* id, const char* hint, std::vector<std::string>& entries,
                           std::string& typed, bool browse, Window* window)
    {
        std::size_t remove = entries.size();

        for (std::size_t i = 0U; i < entries.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));

            if (ImGui::SmallButton("x"))
            {
                remove = i;
            }

            ImGui::SameLine();

            if (window != nullptr)
            {
                ImGui::PushFont(window->FontMono(), Window::kMonoSize);
            }

            ImGui::TextUnformatted(entries[i].c_str());

            if (window != nullptr)
            {
                ImGui::PopFont();
            }

            ImGui::PopID();
        }

        if (remove < entries.size())
        {
            entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(remove));
        }

        ImGui::PushID(id);

        const float button = browse ? 168.0f : 76.0f;

        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button);

        const bool entered = ImGui::InputTextWithHint("##entry", hint, &typed,
                                                      ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::SameLine();

        bool add = ImGui::Button("Add");

        if (browse)
        {
            ImGui::SameLine();

            if (ImGui::Button("Browse..."))
            {
                const std::string picked = Platform::PickFolder("Choose an include directory",
                                                                Platform::ToUtf8(folder));

                if (!picked.empty())
                {
                    typed = picked;
                    add   = true;
                }
            }
        }

        ImGui::PopID();

        if ((entered || add) && !typed.empty())
        {
            if (std::find(entries.begin(), entries.end(), typed) == entries.end())
            {
                entries.push_back(typed);
            }

            typed.clear();
        }
    }

    bool Options::Draw(bool dark, Window* window)
    {
        if (!open)
        {
            return false;
        }

        bool accepted = false;

        ImGui::OpenPopup("Analyse raw sources");

        const ImGuiViewport* viewport = ImGui::GetMainViewport();

        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x * 0.5f),
                                       viewport->WorkPos.y + (viewport->WorkSize.y * 0.5f)),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        /* Sized to fit the window rather than to the form. The form is the part
           that scrolls; the buttons below it are not, because a dialog whose
           only way out has been pushed off the bottom edge is a dialog nobody
           can leave. */
        const float dialog_width  = std::min(kDialogWidth, viewport->WorkSize.x - 60.0f);
        const float dialog_height = std::min(kDialogHeight, viewport->WorkSize.y - 60.0f);

        ImGui::SetNextWindowSize(ImVec2(dialog_width, dialog_height), ImGuiCond_Always);

        if (!ImGui::BeginPopupModal("Analyse raw sources", nullptr,
                                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings))
        {
            return false;
        }

        /* The caveat first, and stated once. The analyser prints the same warning
           on every such run; repeating it here is not duplication but the only
           place a reader sees it BEFORE choosing. */
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dialog_width - 30.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, Palette::Color(Accent::Required, dark));
        ImGui::TextWrapped(
            "This folder has no compile_commands.json, .sln or .vcxproj, so the flags below "
            "are applied to every file in it. Where a project's files genuinely need "
            "different flags, the whole-program rules are answered wrongly rather than "
            "incompletely, and nothing can detect that. A compilation database is the "
            "stronger input whenever one exists.");
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(1.0f, 8.0f));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 8.0f));

        /* A negative height reserves that much for what comes after: the button
           row and its rule stay put while the form above them scrolls. */
        const float footer = ImGui::GetFrameHeightWithSpacing() + 18.0f;

        ImGui::BeginChild("##form", ImVec2(0.0f, -footer));

        DrawLabel("Language standards",
                  "One per language. Every file is parsed at the one for its own language.");

        ImGui::Text("C");
        ImGui::SameLine(140.0f);
        DrawStandard("##stdc", kCStandards, IM_ARRAYSIZE(kCStandards), chosen.std_c);

        ImGui::Text("C++");
        ImGui::SameLine(140.0f);
        DrawStandard("##stdcxx", kCppStandards, IM_ARRAYSIZE(kCppStandards), chosen.std_cxx);

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        DrawLabel("Target", "Decides type widths and which predefined macros exist.");

        {
            const std::string shown = chosen.target.empty() ? kThisMachine : chosen.target;

            ImGui::SetNextItemWidth(300.0f);

            if (ImGui::BeginCombo("##target", shown.c_str()))
            {
                for (int i = 0; i < IM_ARRAYSIZE(kTargets); ++i)
                {
                    const bool picked =
                        (i == 0) ? chosen.target.empty() : (chosen.target == kTargets[i]);

                    if (ImGui::Selectable(kTargets[i], picked))
                    {
                        chosen.target = (i == 0) ? std::string() : std::string(kTargets[i]);
                        typed_target  = chosen.target;
                    }
                }

                ImGui::EndCombo();
            }

            /* Anything Clang accepts, typed. The list above is a convenience and
               must not become a gate: every capability this interface
               offers is reachable from the CLI, and the CLI passes a
               triple straight through. */
            if (!chosen.target.empty() &&
                !listed(kTargets, IM_ARRAYSIZE(kTargets), chosen.target))
            {
                typed_target = chosen.target;
            }

            ImGui::SetNextItemWidth(300.0f);

            if (ImGui::InputTextWithHint("##targettext", "or type a triple", &typed_target))
            {
                chosen.target = typed_target;
            }
        }

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        DrawLabel("Defines", "NAME or NAME=VALUE, one per entry.");
        DrawList("defines", "e.g. STM32F407xx or CFG_LEVEL=2", chosen.defines, typed_define,
                 false, window);

        ImGui::Dummy(ImVec2(1.0f, 10.0f));

        DrawLabel("Include directories", "Searched in the order listed.");
        DrawList("includes", "a directory", chosen.includes, typed_include, true, window);

        ImGui::EndChild();

        ImGui::Separator();
        ImGui::Dummy(ImVec2(1.0f, 4.0f));

        if (ImGui::Button("Analyse", ImVec2(140.0f, 0.0f)))
        {
            accepted = true;
            open     = false;
            ImGui::CloseCurrentPopup();
        }

        ImGui::SameLine();

        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f)))
        {
            open = false;
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();

        return accepted;
    }
} // namespace envy_ast::ui
