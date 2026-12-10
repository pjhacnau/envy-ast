/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: pdf.hpp
* Description: envy-ast's own PDF writer: pages of drawing operators, embedded
*              subset fonts, outlines and internal links, written as PDF/A-2b.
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

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <date/date.hpp>
#include <truetype/truetype.hpp>

namespace envy_ast::pdf
{
    /*
     *   A length in thousandths of a point. Integer on purpose: see the banner.
     */
    using Unit = int64_t;

    constexpr Unit point = 1000;

    /*
     *   An sRGB colour, eight bits a channel.
     */
    struct Colour
    {
        uint8_t red   = 0U;
        uint8_t green = 0U;
        uint8_t blue  = 0U;
    };

    /**
     * @brief  The directory the shipped faces are in: `fonts/` beside the
     *         executable, and nowhere else.
     * @return The directory, or an empty string when it does not exist.
     */
    std::string fonts_directory();

    /**
     * @brief  The eight faces the evidence PDF is set in, by file name, in the
     *         order the renderer's font numbers follow.
     * @return The file names, as they are shipped in `fonts/`.
     */
    const std::vector<std::string>& shipped_font_files();

    /*
     *   What a document draws with one font: the glyphs, and the code point each
     *   stands for. The first code point drawn with a glyph is the one ToUnicode
     *   maps it to, because a PDF maps glyphs and not characters -- two code
     *   points a face draws alike read back as the first.
     */
    struct FontUse
    {
        std::set<uint16_t>           glyphs;
        std::map<uint16_t, uint32_t> unicode;
    };

    /*
     *   How a disc is drawn: the method glyphs of the evidence document.
     */
    enum class DiscFill : uint8_t
    {
        Full,     // a filled circle
        LeftHalf, // the left half filled
        Open,     // the outline only
        Centre    // the outline, and a small filled disc at its centre
    };

    /*
     *   One page's content stream, built operator by operator.
     */
    class Page
    {
    public:
        explicit Page(std::vector<FontUse>* uses);

    public:
        /**
         * @brief  Draw glyphs as one run of text.
         * @param  font        The font's number, an index into the document's faces.
         * @param  size        The size, in thousandths of a point.
         * @param  x           The run's origin.
         * @param  y           Its baseline.
         * @param  spacing     Extra space after every glyph (the Tc operator).
         * @param  colour      The fill colour.
         * @param  glyphs      The glyph ids, in order.
         * @param  code_points The code point each glyph stands for.
         */
        void text(std::size_t font, Unit size, Unit x, Unit y, Unit spacing, Colour colour,
                  const std::vector<uint16_t>& glyphs,
                  const std::vector<uint32_t>& code_points);

        /**
         * @brief  Stroke a straight line.
         * @param  x0     Start.
         * @param  y0     Start.
         * @param  x1     End.
         * @param  y1     End.
         * @param  width  The stroke width.
         * @param  colour The stroke colour.
         * @param  dash   The dash length, or 0 for a solid line.
         * @param  gap    The gap between dashes.
         */
        void line(Unit x0, Unit y0, Unit x1, Unit y1, Unit width, Colour colour, Unit dash = 0,
                  Unit gap = 0);

        /**
         * @brief  Fill a rectangle.
         * @param  x      Left.
         * @param  y      Bottom.
         * @param  w      Width.
         * @param  h      Height.
         * @param  colour The fill colour.
         */
        void fill_rect(Unit x, Unit y, Unit w, Unit h, Colour colour);

        /**
         * @brief  Stroke a rectangle's outline.
         * @param  x      Left.
         * @param  y      Bottom.
         * @param  w      Width.
         * @param  h      Height.
         * @param  width  The stroke width.
         * @param  colour The stroke colour.
         * @param  dash   The dash length, or 0 for a solid outline.
         * @param  gap    The gap between dashes.
         */
        void stroke_rect(Unit x, Unit y, Unit w, Unit h, Unit width, Colour colour,
                         Unit dash = 0, Unit gap = 0);

        /**
         * @brief  Hatch a rectangle: 45-degree lines at a fixed pitch, clipped to it.
         * @param  x      Left.
         * @param  y      Bottom.
         * @param  w      Width.
         * @param  h      Height.
         * @param  pitch  The distance between lines, measured along the x axis.
         * @param  width  The stroke width.
         * @param  colour The stroke colour.
         */
        void hatch(Unit x, Unit y, Unit w, Unit h, Unit pitch, Unit width, Colour colour);

        /**
         * @brief  Draw a circle, stroked and filled as asked: four Bezier arcs, the
         *         control points rounded once to a thousandth of a point.
         * @param  cx     The centre.
         * @param  cy     The centre.
         * @param  radius The radius.
         * @param  width  The stroke width.
         * @param  colour The stroke and fill colour.
         * @param  fill   Which part is filled.
         */
        void disc(Unit cx, Unit cy, Unit radius, Unit width, Colour colour, DiscFill fill);

        /**
         * @brief  The content stream as written so far.
         * @return Its operators.
         */
        const std::string& content() const;

    private:
        std::string           stream;
        std::vector<FontUse>* fonts;
    };

    /*
     *   The document's identity and the date it is issued on. The date is the
     *   only one in the file, and the caller's: --report-date or the local date.
     */
    struct Info
    {
        std::string title;       // ASCII
        std::string producer;    // ASCII
        std::string document_id; // CE-XXXX-XXXX-XXXX
        std::string issue;       // the issue number, empty when not stated
        Date        date;
    };

    /*
     *   The document: its fonts, its pages, its outline and its links.
     */
    class Document
    {
    public:
        /**
         * @brief  Start a document drawn with these faces.
         * @param  faces The fonts; a font's number is its position here. A face is
         *               embedded only if something is drawn with it.
         */
        explicit Document(std::vector<const truetype::Face*> faces);

    public:
        /**
         * @brief  Add a page, A4 portrait.
         * @return Its index.
         */
        std::size_t add_page();

        /**
         * @brief  A page, to draw on.
         * @param  index Its index.
         * @return The page.
         */
        Page& page(std::size_t index);

        /**
         * @brief  How many pages there are.
         * @return The count.
         */
        std::size_t page_count() const;

        /**
         * @brief  Name a place, for links and the outline to go to.
         * @param  name A name of letters, digits, '.', '-' and '_'.
         * @param  page The page.
         * @param  top  The height on it that comes to the top of the window.
         */
        void add_destination(const std::string& name, std::size_t page, Unit top);

        /**
         * @brief  Add an entry to the outline (the bookmarks), in reading order.
         * @param  title       What it says; any UTF-8.
         * @param  destination A name given to add_destination.
         * @param  level       0 for a top-level entry; 1 for one under the last
         *                     top-level entry added before it, which is then shown
         *                     closed.
         */
        void add_outline(const std::string& title, const std::string& destination,
                         uint32_t level = 0U);

        /**
         * @brief  Whether a name has been given to add_destination.
         * @param  name The name.
         * @return true when a link or an outline entry may go to it.
         */
        bool has_destination(const std::string& name) const;

        /**
         * @brief  Make a rectangle on a page a link to a named destination.
         * @param  page        The page.
         * @param  x0          Left.
         * @param  y0          Bottom.
         * @param  x1          Right.
         * @param  y1          Top.
         * @param  destination A name given to add_destination.
         */
        void add_link(std::size_t page, Unit x0, Unit y0, Unit x1, Unit y1,
                      const std::string& destination);

        /**
         * @brief  Write the document.
         * @param  info    Its identity and date.
         * @param  out     Receives the file.
         * @param  problem Says what failed when the answer is false.
         * @return false when a font cannot be subset, a stream cannot be
         *         compressed, or a link names a destination nobody gave.
         */
        bool write(const Info& info, std::string& out, std::string& problem) const;

    public:
        static constexpr Unit page_width  = 595276; // 210 mm
        static constexpr Unit page_height = 841890; // 297 mm

    private:
        struct Destination
        {
            std::size_t page = 0U;
            Unit        top  = 0;
        };

        struct Outline
        {
            std::string title;
            std::string destination;
            uint32_t    level = 0U;
        };

        struct Link
        {
            std::size_t page = 0U;
            Unit        x0   = 0;
            Unit        y0   = 0;
            Unit        x1   = 0;
            Unit        y1   = 0;
            std::string destination;
        };

    private:
        std::vector<const truetype::Face*>    faces;
        std::unique_ptr<std::vector<FontUse>> uses;
        std::vector<std::unique_ptr<Page>>    pages;
        std::map<std::string, Destination>    destinations;
        std::vector<Outline>                  outlines;
        std::vector<Link>                     links;
    };

    /**
     * @brief  Compress with Flate, at fixed parameters.
     * @param  data The bytes.
     * @param  out  Receives the zlib stream.
     * @return false when zlib refuses.
     */
    bool deflate_bytes(const std::string& data, std::string& out);

    /**
     * @brief  A number of thousandths as a PDF number: "595.276", "-8", "0.059".
     * @param  thousandths The value times a thousand.
     * @return Its shortest exact decimal spelling.
     */
    std::string number(int64_t thousandths);
} // namespace envy_ast::pdf
