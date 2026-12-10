/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Palette.cpp
* Description: The semantic colour table.
*
* Comment:
*   Values are packed with IM_COL32, so this is the only file outside the
*   screens that needs Dear ImGui.
*
* ----------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
* ****************************************************************************
*/

#include "Palette.hpp"

#include <imgui.h>

namespace envy_ast::ui
{
    unsigned int Palette::Color(Accent accent, bool dark)
    {
        switch (accent)
        {
        case Accent::Mandatory:
            return dark ? IM_COL32(206, 100, 94, 255) : IM_COL32(166, 46, 42, 255);

        case Accent::Required:
            return dark ? IM_COL32(202, 168, 100, 255) : IM_COL32(146, 104, 24, 255);

        case Accent::Advisory:
            return dark ? IM_COL32(120, 156, 190, 255) : IM_COL32(46, 94, 140, 255);

        case Accent::Ok:
            return dark ? IM_COL32(104, 164, 118, 255) : IM_COL32(46, 118, 72, 255);

        /* Emphasis, not a hue: the surface is inverted rather than tinted. */
        case Accent::Active:
            return dark ? IM_COL32(216, 222, 232, 255) : IM_COL32(38, 44, 54, 255);

        case Accent::Line:
            return dark ? IM_COL32(62, 67, 78, 255) : IM_COL32(214, 220, 230, 255);

        case Accent::Idle:
            break;
        }

        /* Idle is what a whole panel is drawn in while nothing has been chosen
           yet, so it has to stay readable rather than merely present. */
        return dark ? IM_COL32(126, 134, 148, 255) : IM_COL32(99, 108, 124, 255);
    }

    unsigned int Palette::OnActive(bool dark)
    {
        return dark ? IM_COL32(20, 23, 28, 255) : IM_COL32(246, 248, 251, 255);
    }

    unsigned int Palette::Syntax(Token token, bool dark)
    {
        /* Visual Studio's own defaults, dark and light — the user's decision of
           2026-09-10, and the reasoning is that a reviewer reading a C extract
           has read a thousand of them in that editor. A palette they already
           know costs them nothing to read; one chosen here, however carefully,
           has to be learned.

           **What it costs is worth writing down.** The extract is to use no
           colour carrying a category meaning elsewhere, and two
           of these come close to one: a comment's green sits about 29° from
           Accent::Ok, and a string's warm tone about 15° from Accent::Mandatory.
           Neither is the same colour and neither appears where a category is
           being stated — the categories are drawn as dots and pills outside the
           block, never inside it — but the distance is smaller than a palette
           picked for this window alone would have left. Nudging those two is a
           one-line change if the requirement is ever read the stricter way.

           A number and a string are separate entries because Visual Studio
           colours them separately; collapsing them into one "literal" is what
           the first cut did, and it is not what the editor does. */
        switch (token)
        {
        case Token::Keyword:
            return dark ? IM_COL32(86, 156, 214, 255) : IM_COL32(0, 0, 255, 255);

        case Token::Function:
            return dark ? IM_COL32(220, 220, 170, 255) : IM_COL32(121, 94, 38, 255);

        case Token::Number:
            return dark ? IM_COL32(181, 206, 168, 255) : IM_COL32(9, 134, 88, 255);

        case Token::Text:
            return dark ? IM_COL32(214, 157, 133, 255) : IM_COL32(163, 21, 21, 255);

        case Token::Preprocessor:
            return dark ? IM_COL32(155, 155, 155, 255) : IM_COL32(128, 128, 128, 255);

        case Token::Punctuation:
            return dark ? IM_COL32(180, 180, 180, 255) : IM_COL32(60, 60, 60, 255);

        case Token::Comment:
            return dark ? IM_COL32(87, 166, 74, 255) : IM_COL32(0, 128, 0, 255);

        /* An identifier is plain text in Visual Studio too, so it takes the
           window's own — which keeps it agreeing with every other word on the
           page rather than with a foreign background this block does not have. */
        case Token::Plain:
            break;
        }

        return ImGui::GetColorU32(ImGuiCol_Text);
    }

    unsigned int Palette::Tint(Accent accent, bool dark, float alpha)
    {
        const ImU32 base = Color(accent, dark);

        ImVec4 parts = ImGui::ColorConvertU32ToFloat4(base);
        parts.w      = alpha;

        return ImGui::ColorConvertFloat4ToU32(parts);
    }
} // namespace envy_ast::ui
