/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: layout.hpp
* Description: The evidence document's fixed grid: its fonts and their roles,
*              text shaped and broken into lines, the four marks, and the box
*              registry that refuses a page on which text overflows or overlaps.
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
#include <cstdint>

#include <string>
#include <vector>

#include <pdf/pdf.hpp>
#include <truetype/truetype.hpp>

namespace envy_ast::layout
{
    using pdf::Colour;
    using pdf::Unit;

    /*
     *   The eight faces, by role. The number is the font's number in the PDF and
     *   its position in pdf::shipped_font_files().
     */
    enum class FaceRole : uint8_t
    {
        Title, // Bricolage Grotesque SemiBold -- envy-ast's fixed English titles only
        Body,
        BodySemiBold,
        BodyBold,
        BodyItalic,
        Mono,
        MonoSemiBold,
        MonoBold
    };

    constexpr std::size_t face_count = 8U;

    /*
     *   The design's colour tokens (*Colour*).
     */
    namespace palette
    {
        constexpr Colour ink       = { 0x0FU, 0x12U, 0x19U };
        constexpr Colour muted     = { 0x5DU, 0x65U, 0x75U };
        constexpr Colour line      = { 0xE2U, 0xE6U, 0xEEU };
        constexpr Colour raised    = { 0xF4U, 0xF6U, 0xFAU };
        constexpr Colour mandatory = { 0xA6U, 0x2EU, 0x2AU };
        constexpr Colour required  = { 0x92U, 0x68U, 0x18U };
        constexpr Colour advisory  = { 0x2EU, 0x5EU, 0x8CU };
        constexpr Colour ok        = { 0x2EU, 0x76U, 0x48U };
        constexpr Colour paper     = { 0xFFU, 0xFFU, 0xFFU };
    } // namespace palette

    /*
     *   The eight faces, loaded.
     */
    class FontSet
    {
    public:
        /**
         * @brief  Load the shipped faces from a directory.
         * @param  directory Where the eight files are (pdf::fonts_directory()).
         * @param  problem   Names the file that could not be read.
         * @return true when all eight loaded.
         */
        bool load(const std::string& directory, std::string& problem);

        /**
         * @brief  A face, by role.
         * @param  role The role.
         * @return The face.
         */
        const truetype::Face& face(FaceRole role) const;

        /**
         * @brief  The faces in font-number order, for pdf::Document.
         * @return Eight pointers into this set.
         */
        std::vector<const truetype::Face*> faces() const;

        /**
         * @brief  The faces a role draws with, first choice first.
         * @param  role The role.
         * @return Its chain: the role's face, then the face that fills its gaps.
         */
        static std::vector<FaceRole> chain(FaceRole role);

        /**
         * @brief  Which face of a role's chain draws a code point, if any does.
         * @param  role       The role.
         * @param  code_point The code point.
         * @param  face       Receives the face that draws it, when not null.
         * @param  glyph      Receives its glyph id, when not null.
         * @return false when the role cannot draw it, and customer text must be
         *         substituted.
         *
         * The role's own face is asked first, for anything. The faces after it
         * fill gaps only in what the document is set in -- Latin, Cyrillic, and
         * the punctuation, arrows and symbols of U+2000-U+2BFF -- and are never
         * asked for the letters of another script. So a Greek name in body text is
         * shown as <U+0391>, and not set in
         * the mono face's Greek halfway through a proportional line; while the
         * body face borrows the one arrow it lacks, and the mono face the thin
         * space and the four Cyrillic letters it lacks.
         */
        bool draws(FaceRole role, uint32_t code_point, FaceRole* face = nullptr,
                   uint16_t* glyph = nullptr) const;

    private:
        std::vector<truetype::Face> loaded;
    };

    /*
     *   Whose text it is -- the question how a missing glyph is shown turns on.
     */
    enum class Origin : uint8_t
    {
        Own,     // envy-ast's fixed wording: every code point must be drawable
        Customer // the project's: what cannot be drawn is substituted, never refused
    };

    /*
     *   How a run is set.
     */
    struct Style
    {
        FaceRole face     = FaceRole::Body;
        Unit     size     = 9 * pdf::point;
        Colour   colour   = palette::ink;
        int32_t  tracking = 0; // thousandths of an em after every glyph
    };

    /*
     *   A piece of text in one style.
     */
    struct Span
    {
        Style       style;
        std::string text;
        Origin      origin = Origin::Own;
    };

    /*
     *   Where a line may break after a glyph.
     */
    enum class Break : uint8_t
    {
        None,
        Space, // after a space: the ordinary place
        Soft   // after / \ - _.: used only when a word is wider than its cell
    };

    /*
     *   One shaped glyph, ready to measure and to draw.
     */
    struct Glyph
    {
        FaceRole face        = FaceRole::Body;
        Unit     size        = 0;
        Colour   colour      = palette::ink;
        Unit     spacing     = 0; // the Tc after it
        uint16_t glyph       = 0U;
        uint32_t code_point  = 0U;
        Unit     advance     = 0; // its width plus the spacing after it
        bool     space       = false;
        Break    after       = Break::None;
        bool     substituted = false; // drawn in place of what a customer's text held
    };

    /*
     *   Text shaped and broken into lines, not yet placed: what a block that may
     *   run onto the next page is made of, one line at a time.
     */
    struct Wrapped
    {
        std::vector<std::vector<Glyph>> lines;
        bool                            own = true; // every span was envy-ast's own wording
    };

    /*
     *   A rectangle in page coordinates, the origin at the bottom left.
     */
    struct Box
    {
        Unit x0 = 0;
        Unit y0 = 0;
        Unit x1 = 0;
        Unit y1 = 0;
    };

    /*
     *   A placed line of text, as the registry holds it.
     */
    struct PlacedRun
    {
        std::size_t page = 0U;
        Box         box;  // what the glyphs occupy
        Box         cell; // what they were given
        std::string field;
        std::string text;              // as drawn, after substitution, UTF-8
        bool        own       = false; // every span of it was envy-ast's own wording
        bool        truncated = false; // it ends in the ellipsis the rule adds
    };

    enum class Align : uint8_t
    {
        Left,
        Right,
        Centre
    };

    /*
     *   Chips: the status and verdict tags. Each is one of the design's marks.
     */
    enum class ChipKind : uint8_t
    {
        Reversed,  // ink fill, paper text: this blocks a claim
        Outlined,  // a solid stroke in the given colour: in force
        Dashed,    // a dashed ink stroke: not in force
        Provenance // a muted solid stroke and muted text: where a record comes from
    };

    /*
     *   The page, its grid and its registry.
     */
    class Layout
    {
    public:
        Layout(const FontSet& fonts, pdf::Document& document);

    public:
        /**
         * @brief  Add an A4 page.
         * @return Its index.
         */
        std::size_t add_page();

        /**
         * @brief  A page's drawing surface, for what is not text.
         * @param  page The page.
         * @return Its content.
         */
        pdf::Page& canvas(std::size_t page);

        /**
         * @brief  Shape text: pick each code point's face from its role's chain,
         *         substitute what a customer's text cannot draw, refuse what
         *         envy-ast's own cannot.
         * @param  spans   The text.
         * @param  field   What it is, for the refusal and the registry.
         * @param  glyphs  Receives the glyphs.
         * @param  problem Names the code point and the field when refused.
         * @return false when envy-ast's own text needs a glyph no face carries.
         */
        bool shape(const std::vector<Span>& spans, const std::string& field,
                   std::vector<Glyph>& glyphs, std::string& problem);

        /**
         * @brief  The width text would take on one line.
         * @param  spans   The text.
         * @param  field   What it is.
         * @param  width   Receives the width.
         * @param  problem As shape().
         * @return false as shape().
         */
        bool measure(const std::vector<Span>& spans, const std::string& field, Unit& width,
                     std::string& problem);

        /**
         * @brief  Place text in a cell, breaking it into lines.
         * @param  page           The page.
         * @param  spans          The text.
         * @param  field          What it is.
         * @param  cell           The rectangle it is given; every line must stay in it.
         * @param  first_baseline The first line's baseline.
         * @param  leading        The distance between baselines.
         * @param  max_lines      At most this many lines; text left over ends the
         *                        last line in an ellipsis, by rule.
         * @param  align          Within the cell's width.
         * @param  lines          Receives how many lines were used.
         * @param  problem        As shape().
         * @return false as shape().
         */
        bool place(std::size_t page, const std::vector<Span>& spans, const std::string& field,
                   const Box& cell, Unit first_baseline, Unit leading, uint32_t max_lines,
                   Align align, uint32_t& lines, std::string& problem);

        /**
         * @brief  Shape text and break it into lines of a width, as many as it takes.
         * @param  spans   The text.
         * @param  field   What it is.
         * @param  width   The width of every line.
         * @param  out     Receives the lines.
         * @param  problem As shape().
         * @return false as shape().
         *
         * Nothing is cut: the caller reserves as many lines as the text needs, or
         * places a line at a time across a page break (place_line).
         */
        bool wrap(const std::vector<Span>& spans, const std::string& field, Unit width,
                  Wrapped& out, std::string& problem);

        /**
         * @brief  Draw one line of wrapped text and register it.
         * @param  page     The page.
         * @param  text     The wrapped text.
         * @param  index    Which of its lines.
         * @param  field    What it is.
         * @param  cell     The rectangle the line is given.
         * @param  baseline Its baseline.
         * @param  align    Within the cell's width.
         */
        void place_line(std::size_t page, const Wrapped& text, std::size_t index,
                        const std::string& field, const Box& cell, Unit baseline, Align align);

        /**
         * @brief  Hatch a rectangle with no label: the absence of a level in a cell
         *         too small to say so, the legend saying what it means.
         * @param  page The page.
         * @param  cell The rectangle.
         */
        void hatch(std::size_t page, const Box& cell);

        /**
         * @brief  Draw a status or verdict tag: 12 pt tall, square corners, the
         *         text in caps at 6.5 pt, 700.
         * @param  page     The page.
         * @param  x        Its left edge.
         * @param  baseline The baseline of the line it sits on.
         * @param  max_width The most it may take; longer text wraps or is cut by rule.
         * @param  text     What it says, already in capitals.
         * @param  origin   Whose text it is (a plan's label is the customer's).
         * @param  kind     Which mark.
         * @param  stroke   The outline colour, for ChipKind::Outlined.
         * @param  field    What it is.
         * @param  width    Receives its width.
         * @param  problem  As shape().
         * @return false as shape().
         */
        bool chip(std::size_t page, Unit x, Unit baseline, Unit max_width,
                  const std::string& text, Origin origin, ChipKind kind, Colour stroke,
                  const std::string& field, Unit& width, std::string& problem);

        /**
         * @brief  Draw a category mark: a 9 pt square in the category's hue with
         *         its letter; Disapplied is a D in a dashed muted square.
         * @param  page     The page.
         * @param  x        Its left edge.
         * @param  baseline The baseline of the line it sits on.
         * @param  category "Mandatory", "Required", "Advisory" or "Disapplied".
         * @param  field    What it is.
         * @param  problem  As shape().
         * @return false as shape().
         */
        bool category_mark(std::size_t page, Unit x, Unit baseline, const std::string& category,
                           const std::string& field, std::string& problem);

        /**
         * @brief  Draw the hatch -- the one form of absence -- with its label.
         * @param  page    The page.
         * @param  cell    The rectangle hatched.
         * @param  label   What is absent, e.g. "not stated".
         * @param  field   What it is.
         * @param  problem As shape().
         * @return false as shape().
         */
        bool hatch_field(std::size_t page, const Box& cell, const std::string& label,
                         const std::string& field, std::string& problem);

        /**
         * @brief  Check every placed run: inside its cell, clear of every other,
         *         and -- when it is envy-ast's own wording -- not cut short.
         * @param  problem Names the first run that is not.
         * @return true when the pages can be printed.
         */
        bool check_layout(std::string& problem) const;

        /**
         * @brief  Register a run by hand -- for a test of the check itself.
         * @param  run The run.
         */
        void register_run(const PlacedRun& run);

        /**
         * @brief  Every run placed, in the order it was placed.
         * @return The registry.
         */
        const std::vector<PlacedRun>& runs() const;

        /**
         * @brief  Whether any customer text on a page had to be substituted.
         * @param  page The page.
         * @return true when the page must carry the substitution note.
         */
        bool substituted(std::size_t page) const;

    public:
        /**
         * @brief  A length given in tenths of a millimetre, in layout units.
         * @param  tenths Tenths of a millimetre.
         * @return Thousandths of a point.
         */
        static Unit mm10(int64_t tenths);

        /**
         * @brief  The left edge of a grid column.
         * @param  column 1 to 12.
         * @return Its x.
         */
        static Unit column_x(uint32_t column);

        /**
         * @brief  The width of a run of grid columns and the gutters between them.
         * @param  count How many columns.
         * @return The width.
         */
        static Unit columns_width(uint32_t count);

        /**
         * @brief  A baseline of the text block.
         * @param  n 1 to 61, counted from the top.
         * @return Its y.
         */
        static Unit baseline(uint32_t n);

        static constexpr Unit     line_pitch  = 12 * pdf::point;
        static constexpr uint32_t baselines   = 61U;
        static constexpr Unit     hairline    = 400;  // 0.4 pt
        static constexpr Unit     rule        = 750;  // 0.75 pt
        static constexpr Unit     hatch_width = 300;  // 0.3 pt
        static constexpr Unit     dash_on     = 3000; // 3 pt
        static constexpr Unit     dash_off    = 2000; // 2 pt

        /**
         * @brief  The left edge of the text block.
         * @return 24 mm.
         */
        static Unit text_left();

        /**
         * @brief  The right edge of the text block.
         * @return 16 mm in from the page's right edge.
         */
        static Unit text_right();

    private:
        bool lay_lines(const std::vector<Glyph>& glyphs, Unit width, uint32_t max_lines,
                       const Style& ellipsis_style, std::vector<std::vector<Glyph>>& lines,
                       bool& truncated, std::string& problem);
        void draw_line(std::size_t page, const std::vector<Glyph>& line, Unit x, Unit y);
        Unit line_width(const std::vector<Glyph>& line) const;
        Box  line_box(const std::vector<Glyph>& line, Unit x, Unit y) const;
        bool glyph_for(FaceRole role, uint32_t code_point, Glyph& glyph) const;
        void substitute(const std::string& text, const Style& style, Break after,
                        std::vector<Glyph>& out);

    private:
        const FontSet&         fonts;
        pdf::Document&         document;
        std::vector<PlacedRun> registry;
        std::vector<bool>      substitutions;
        bool                   substituted_now = false;
    };

    /**
     * @brief  A whole number grouped by thousands with a thin space (U+2009), and
     *         a minus written U+2212 -- the design's rule for figures.
     * @param  value The number.
     * @param  sign  Whether to print a plus for a positive value.
     * @return Its spelling, UTF-8.
     */
    std::string figure(int64_t value, bool sign = false);

    /**
     * @brief  A code point as UTF-8.
     * @param  code_point A Unicode scalar value.
     * @return Its bytes.
     */
    std::string utf8(uint32_t code_point);
} // namespace envy_ast::layout
