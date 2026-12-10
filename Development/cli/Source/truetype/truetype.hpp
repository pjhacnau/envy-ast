/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: truetype.hpp
* Description: Reading a TrueType font, and cutting a GID-preserving subset of
*              it for embedding in the evidence PDF.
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

#include <cstdint>

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace envy_ast::truetype
{
    /*
     *   Where one table sits in the file.
     */
    struct TableRecord
    {
        uint32_t checksum = 0U;
        uint32_t offset   = 0U;
        uint32_t length   = 0U;
    };

    /*
     *   One font file, read and indexed. Every accessor answers from the bytes it
     *   holds; nothing is decoded that the evidence does not use.
     */
    class Face
    {
    public:
        /**
         * @brief  Read a font from its bytes.
         * @param  bytes   The whole file.
         * @param  problem Says what is wrong with it when the answer is false.
         * @return true when every table the evidence needs is present and sound.
         */
        bool load(std::string bytes, std::string& problem);

        /**
         * @brief  Read a font from a file.
         * @param  path    The file.
         * @param  problem Says what is wrong when the answer is false.
         * @return true on success.
         */
        bool load_file(const std::string& path, std::string& problem);

        /**
         * @brief  The glyph a code point is drawn with.
         * @param  code_point A Unicode scalar value.
         * @return The glyph id, or 0 (.notdef) when the face does not map it.
         */
        uint16_t glyph_for(uint32_t code_point) const;

        /**
         * @brief  A glyph's advance width in font units -- the ONE accessor.
         * @param  glyph A glyph id.
         * @return Its advance; past numberOfHMetrics, the last long metric's.
         */
        uint16_t advance(uint16_t glyph) const;

        /**
         * @brief  Where a glyph's outline lies inside the glyf table.
         * @param  glyph A glyph id.
         * @param  begin Receives its first byte, relative to the table.
         * @param  end   Receives one past its last byte.
         * @return false for an id past the end of the font.
         */
        bool glyph_range(uint16_t glyph, uint32_t& begin, uint32_t& end) const;

        /**
         * @brief  The glyphs a composite glyph is built from, one level deep.
         * @param  glyph A glyph id.
         * @return Its component ids; empty for a simple or empty glyph.
         */
        std::vector<uint16_t> components(uint16_t glyph) const;

        /**
         * @brief  A table by its tag.
         * @param  tag Four characters, e.g. "glyf".
         * @return The record, or nullptr when the font has no such table.
         */
        const TableRecord* table(const std::string& tag) const;

        /**
         * @brief  The whole file.
         * @return Its bytes, as loaded.
         */
        const std::string& bytes() const;

        /**
         * @brief  Every table, by tag.
         * @return The table directory.
         */
        const std::map<std::string, TableRecord>& tables() const;

        /**
         * @brief  The character map the face was read with.
         * @return Code point to glyph id, for every mapped code point.
         */
        const std::map<uint32_t, uint16_t>& character_map() const;

        /**
         * @brief  The design grid the outlines are drawn on.
         * @return head.unitsPerEm.
         */
        uint16_t units_per_em() const;

        /**
         * @brief  How many glyphs the face holds.
         * @return maxp.numGlyphs.
         */
        uint16_t glyph_count() const;

        /**
         * @brief  How many glyphs carry an advance of their own.
         * @return hhea.numberOfHMetrics; every glyph after these repeats the last advance.
         */
        uint16_t metrics_count() const;

        /**
         * @brief  How the glyph locations are stored.
         * @return true when head.indexToLocFormat is 1 (32-bit offsets).
         */
        bool long_loca() const;

        /**
         * @brief  The height above the baseline the face reserves.
         * @return hhea.ascender, in font units.
         */
        int16_t ascender() const;

        /**
         * @brief  The depth below the baseline the face reserves.
         * @return hhea.descender, in font units, negative below the baseline.
         */
        int16_t descender() const;

        /**
         * @brief  The height of a capital letter.
         * @return OS/2.sCapHeight from version 2 on; the ascender for an older table.
         */
        int16_t cap_height() const;

        /**
         * @brief  The left edge of the box enclosing every glyph.
         * @return head.xMin, in font units.
         */
        int16_t x_min() const;

        /**
         * @brief  The bottom edge of the box enclosing every glyph.
         * @return head.yMin, in font units.
         */
        int16_t y_min() const;

        /**
         * @brief  The right edge of the box enclosing every glyph.
         * @return head.xMax, in font units.
         */
        int16_t x_max() const;

        /**
         * @brief  The top edge of the box enclosing every glyph.
         * @return head.yMax, in font units.
         */
        int16_t y_max() const;

        /**
         * @brief  The slant of the face.
         * @return post.italicAngle, as 16.16 fixed point degrees.
         */
        int32_t italic_angle() const;

        /**
         * @brief  How heavy the face is.
         * @return OS/2.usWeightClass (400 regular, 700 bold).
         */
        uint16_t weight() const;

        /**
         * @brief  What the face's licence permits an embedder to do.
         * @return OS/2.fsType, the embedding permission bits.
         */
        uint16_t fs_type() const;

        /**
         * @brief  Whether the face is a variable font.
         * @return true when an fvar table is present.
         */
        bool variable() const;

        /**
         * @brief  The name a PDF gives the embedded face.
         * @return The PostScript name from the name table (name ID 6).
         */
        std::string postscript_name() const;

    private:
        bool read_character_map(std::string& problem);

    private:
        std::string                        data;
        std::map<std::string, TableRecord> directory;
        std::map<uint32_t, uint16_t>       cmap;

    private:
        uint16_t    upem         = 0U;
        uint16_t    glyphs       = 0U;
        uint16_t    metrics      = 0U;
        bool        loca_is_long = false;
        int16_t     ascent       = 0;
        int16_t     descent      = 0;
        int16_t     cap          = 0;
        int16_t     box[4]       = { 0, 0, 0, 0 };
        int32_t     italic       = 0;
        uint16_t    weight_class = 0U;
        uint16_t    embedding    = 0U;
        std::string ps_name;
    };

    /*
     *   A subset ready to embed: the font program, and the six-letter tag its
     *   PDF name carries.
     */
    struct Subset
    {
        std::string        bytes;  // empty when the subset could not be made
        std::string        tag;    // six upper-case letters
        std::set<uint16_t> glyphs; // what it holds: the request, .notdef and every component
    };

    /**
     * @brief  The glyphs a set of glyphs needs: itself, .notdef, and every
     *         component of every composite among them, to any depth.
     * @param  face   The font.
     * @param  glyphs The glyphs a document draws.
     * @return The closed set.
     */
    std::set<uint16_t> glyph_closure(const Face& face, const std::set<uint16_t>& glyphs);

    /**
     * @brief  Cut a GID-preserving subset.
     * @param  face   The font.
     * @param  glyphs The glyphs a document draws.
     * @return The subset; `bytes` is empty when the face could not be subset.
     *
     * glyf and loca are rebuilt in the source's loca format, every glyph outside
     * the closure left empty; head, hhea, maxp, hmtx, cvt, fpgm, prep, OS/2,
     * name, post and cmap are copied verbatim when present, and nothing else --
     * DSIG in particular, which a changed font would falsify. Every table
     * checksum and head.checkSumAdjustment are recomputed.
     */
    Subset subset_font(const Face& face, const std::set<uint16_t>& glyphs);

    /**
     * @brief  The TrueType checksum of a block: the sum of its big-endian 32-bit
     *         words, the last one zero-padded.
     * @param  data The block.
     * @return The checksum.
     */
    uint32_t table_checksum(std::string_view data);
} // namespace envy_ast::truetype
