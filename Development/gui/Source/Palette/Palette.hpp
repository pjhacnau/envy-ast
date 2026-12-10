/*
******************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: Palette.hpp
* Description: The semantic colours, in one place.
*
* Comment:
*   Colour in this interface only ever means one of two things: what MISRA says
*   about a guideline, or what state something is in.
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

namespace envy_ast::ui
{
    /** @brief What a colour means. */
    enum class Accent
    {
        Mandatory, ///< MISRA Mandatory: no deviation is permitted against it.
        Required,  ///< MISRA Required: a deviation may cover it, with a rationale.
        Advisory,  ///< MISRA Advisory: reported, argued about, never fails a build.
        Ok,        ///< Something is there and usable.
        Idle,      ///< Absent, or nothing has happened yet.
        Active,    ///< Where the eye should go. Emphasis, not state — see above.
        Line       ///< Structural rule: separators, the frame of a card.
    };

    /*
     *   What a run of characters in a source extract is.
     *
     *   A second table, and deliberately not more members of Accent. The two have
     *   to stay checkable against each other, and a Token::Keyword sitting inside
     *   Accent would falsify Accent's own comment — which says every one of its
     *   members means a category or a state — and leave nothing to check.
     *
     *   The values behind these are **Visual Studio's**, the user's decision of
     *   2026-09-10: a reviewer reading an extract here has read a thousand in
     *   that editor, and a familiar palette is one they do not have to learn.
     */
    enum class Token
    {
        Plain,        ///< An identifier, or anything not told apart.
        Keyword,      ///< A keyword of the language.
        Function,     ///< An identifier a call is made on.
        Number,       ///< A numeric constant.
        Text,         ///< A string or character constant, and an included header's name.
        Preprocessor, ///< A directive.
        Punctuation,  ///< Operators, brackets and separators.
        Comment       ///< A comment.
    };

    /*
     *   The semantic colours of both themes.
     *
     *   Every member is static: there is one palette per process, and making it
     *   a class rather than a namespace keeps it consistent with the rest of the
     *   component. Everything structural — backgrounds, text, borders — comes
     *   from the style Window applies; only meaning lives here.
     */
    class Palette
    {
    public:
        /**
         * @brief Resolve a meaning to a colour.
         * @param accent What the colour means.
         * @param dark   Whether the dark theme is active.
         * @return Packed ImU32 colour.
         */
        static unsigned int Color(Accent accent, bool dark);

        /**
         * @brief Colour that text must take when it sits on Accent::Active.
         * @param dark Whether the dark theme is active.
         * @return Packed ImU32 colour.
         */
        static unsigned int OnActive(bool dark);

        /**
         * @brief The same colour at a different opacity, for fills behind text.
         * @param accent What the colour means.
         * @param dark   Whether the dark theme is active.
         * @param alpha  Opacity, 0..1.
         * @return Packed ImU32 colour.
         */
        static unsigned int Tint(Accent accent, bool dark, float alpha);

        /**
         * @brief Resolve a kind of source token to a colour.
         *
         * Never one of Color()'s: see the note on Token. Token::Plain answers
         * with the theme's own text colour, which carries no meaning at all.
         *
         * @param token What the run of characters is.
         * @param dark  Whether the dark theme is active.
         * @return Packed ImU32 colour.
         */
        static unsigned int Syntax(Token token, bool dark);
    };
} // namespace envy_ast::ui
