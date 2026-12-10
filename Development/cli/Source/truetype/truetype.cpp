/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: truetype.cpp
* Description: The TrueType reader and the GID-preserving subsetter.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "truetype.hpp"

#include <cstddef>
#include <cstdint>

#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <digest/digest.hpp>

namespace envy_ast::truetype
{
    namespace
    {
        uint16_t u16(const std::string& data, std::size_t at)
        {
            if (at + 2U > data.size())
            {
                return 0U;
            }

            return static_cast<uint16_t>((static_cast<uint8_t>(data[at]) << 8U) |
                                         static_cast<uint8_t>(data[at + 1U]));
        }

        int16_t s16(const std::string& data, std::size_t at)
        {
            return static_cast<int16_t>(u16(data, at));
        }

        uint32_t u32(const std::string& data, std::size_t at)
        {
            return (static_cast<uint32_t>(u16(data, at)) << 16U) | u16(data, at + 2U);
        }

        void put16(std::string& data, std::size_t at, uint16_t value)
        {
            data[at]      = static_cast<char>((value >> 8U) & 0xFFU);
            data[at + 1U] = static_cast<char>(value & 0xFFU);
        }

        void put32(std::string& data, std::size_t at, uint32_t value)
        {
            put16(data, at, static_cast<uint16_t>(value >> 16U));
            put16(data, at + 2U, static_cast<uint16_t>(value & 0xFFFFU));
        }

        void append16(std::string& data, uint16_t value)
        {
            data.push_back(static_cast<char>((value >> 8U) & 0xFFU));
            data.push_back(static_cast<char>(value & 0xFFU));
        }

        void append32(std::string& data, uint32_t value)
        {
            append16(data, static_cast<uint16_t>(value >> 16U));
            append16(data, static_cast<uint16_t>(value & 0xFFFFU));
        }

        // The composite glyph flags a component record's length depends on.
        constexpr uint16_t arg_1_and_2_are_words    = 0x0001U;
        constexpr uint16_t we_have_a_scale          = 0x0008U;
        constexpr uint16_t more_components          = 0x0020U;
        constexpr uint16_t we_have_an_x_and_y_scale = 0x0040U;
        constexpr uint16_t we_have_a_two_by_two     = 0x0080U;

        // The tables a subset carries, verbatim, when the source has them. glyf
        // and loca are rebuilt; anything else -- the layout tables, gasp, DSIG --
        // is left out, because a PDF viewer draws a CIDFontType2 from its outlines
        // and its metrics alone.
        const char* const kept_tables[] = { "head", "hhea", "maxp", "hmtx", "cvt ", "fpgm",
                                            "prep", "OS/2", "name", "post", "cmap" };
    } // namespace

    uint32_t table_checksum(std::string_view data)
    {
        uint32_t    sum  = 0U;
        uint32_t    word = 0U;
        std::size_t i    = 0U;
        std::size_t k    = 0U;

        for (i = 0U; i < data.size(); i += 4U)
        {
            word = 0U;

            for (k = 0U; k < 4U; ++k)
            {
                word <<= 8U;

                if (i + k < data.size())
                {
                    word |= static_cast<uint8_t>(data[i + k]);
                }
            }

            sum += word;
        }

        return sum;
    }

    bool Face::load_file(const std::string& path, std::string& problem)
    {
        std::ifstream file(path, std::ios::binary);

        if (!file)
        {
            problem = "cannot open '" + path + "'";
            return false;
        }

        std::ostringstream buffer;
        buffer << file.rdbuf();

        if (!load(buffer.str(), problem))
        {
            problem = "'" + path + "': " + problem;
            return false;
        }

        return true;
    }

    bool Face::load(std::string bytes, std::string& problem)
    {
        // A Face may be loaded more than once; nothing of the last font survives.
        *this = Face();
        data  = std::move(bytes);

        if (data.size() < 12U)
        {
            problem = "too short to be a font";
            return false;
        }

        const uint32_t version = u32(data, 0U);

        if (version != 0x00010000U)
        {
            problem =
                "not a TrueType-outline font (sfnt version " + std::to_string(version) + ")";
            return false;
        }

        const uint16_t count = u16(data, 4U);
        std::size_t    i     = 0U;
        std::string    tag;
        TableRecord    record;

        if (12U + (static_cast<std::size_t>(count) * 16U) > data.size())
        {
            problem = "the table directory runs past the end of the file";
            return false;
        }

        for (i = 0U; i < count; ++i)
        {
            tag             = data.substr(12U + (i * 16U), 4U);
            record.checksum = u32(data, 16U + (i * 16U));
            record.offset   = u32(data, 20U + (i * 16U));
            record.length   = u32(data, 24U + (i * 16U));

            if ((static_cast<uint64_t>(record.offset) + record.length) > data.size())
            {
                problem = "table '" + tag + "' runs past the end of the file";
                return false;
            }

            directory[tag] = record;
        }

        for (const char* required :
             { "head", "hhea", "maxp", "hmtx", "loca", "glyf", "cmap", "OS/2", "post", "name" })
        {
            if (directory.count(required) == 0U)
            {
                problem = std::string("no '") + required + "' table";
                return false;
            }
        }

        const TableRecord& head = directory["head"];
        const TableRecord& hhea = directory["hhea"];
        const TableRecord& maxp = directory["maxp"];
        const TableRecord& os2  = directory["OS/2"];
        const TableRecord& post = directory["post"];

        if ((head.length < 54U) || (hhea.length < 36U) || (maxp.length < 6U) ||
            (os2.length < 10U) || (post.length < 8U))
        {
            problem = "a header table is shorter than its fixed part";
            return false;
        }

        upem         = u16(data, head.offset + 18U);
        box[0]       = s16(data, head.offset + 36U);
        box[1]       = s16(data, head.offset + 38U);
        box[2]       = s16(data, head.offset + 40U);
        box[3]       = s16(data, head.offset + 42U);
        loca_is_long = s16(data, head.offset + 50U) == 1;
        ascent       = s16(data, hhea.offset + 4U);
        descent      = s16(data, hhea.offset + 6U);
        metrics      = u16(data, hhea.offset + 34U);
        glyphs       = u16(data, maxp.offset + 4U);
        weight_class = u16(data, os2.offset + 4U);
        embedding    = u16(data, os2.offset + 8U);
        italic       = static_cast<int32_t>(u32(data, post.offset + 4U));
        cap          = ascent;

        if ((u16(data, os2.offset) >= 2U) && (os2.length >= 90U))
        {
            cap = s16(data, os2.offset + 88U);
        }

        if ((upem == 0U) || (glyphs == 0U) || (metrics == 0U) || (metrics > glyphs))
        {
            problem = "the header tables disagree about the glyph count or the em";
            return false;
        }

        if (directory["hmtx"].length < ((static_cast<uint32_t>(metrics) * 4U) +
                                        (static_cast<uint32_t>(glyphs - metrics) * 2U)))
        {
            problem = "hmtx is shorter than numberOfHMetrics and numGlyphs say";
            return false;
        }

        const uint32_t loca_entries = static_cast<uint32_t>(glyphs) + 1U;

        if (directory["loca"].length < (loca_entries * (loca_is_long ? 4U : 2U)))
        {
            problem = "loca is shorter than numGlyphs says";
            return false;
        }

        uint32_t begin = 0U;
        uint32_t end   = 0U;

        for (i = 0U; i < glyphs; ++i)
        {
            if (!glyph_range(static_cast<uint16_t>(i), begin, end) || (begin > end) ||
                (end > directory["glyf"].length))
            {
                problem = "glyph " + std::to_string(i) + " lies outside the glyf table";
                return false;
            }
        }

        // The PostScript name, name ID 6, which the PDF names the font by. Read in
        // either of the two encodings a font may carry it in; both are ASCII here.
        const TableRecord& name     = directory["name"];
        const uint16_t     names    = u16(data, name.offset + 2U);
        const uint16_t     store    = u16(data, name.offset + 4U);
        std::size_t        at       = 0U;
        uint16_t           platform = 0U;
        uint16_t           length   = 0U;
        uint16_t           offset   = 0U;
        std::size_t        c        = 0U;
        std::size_t        where    = 0U;
        char               ch       = 0;

        for (i = 0U; (i < names) && ps_name.empty(); ++i)
        {
            at       = name.offset + 6U + (i * 12U);
            platform = u16(data, at);

            if ((u16(data, at + 6U) != 6U) || ((platform != 1U) && (platform != 3U)))
            {
                continue;
            }

            length = u16(data, at + 8U);
            offset = u16(data, at + 10U);

            for (c = 0U; c < length; c += (platform == 3U) ? 2U : 1U)
            {
                where = static_cast<std::size_t>(name.offset) + store + offset + c;
                ch    = static_cast<char>((platform == 3U) ? u16(data, where)
                                                           : (u16(data, where) >> 8U));

                if ((ch > ' ') && (ch < 127) && (ch != '[') && (ch != ']') && (ch != '(') &&
                    (ch != ')') && (ch != '{') && (ch != '}') && (ch != '<') && (ch != '>') &&
                    (ch != '/') && (ch != '%'))
                {
                    ps_name.push_back(ch);
                }
            }
        }

        if (ps_name.empty())
        {
            problem = "no PostScript name (name ID 6)";
            return false;
        }

        return read_character_map(problem);
    }

    bool Face::read_character_map(std::string& problem)
    {
        const TableRecord& table    = directory["cmap"];
        const uint16_t     count    = u16(data, table.offset + 2U);
        std::size_t        chosen   = 0U;
        uint16_t           format   = 0U;
        std::size_t        i        = 0U;
        std::size_t        at       = 0U;
        uint16_t           platform = 0U;
        uint16_t           encoding = 0U;
        uint16_t           kind     = 0U;

        // A full-repertoire subtable (format 12) wins over a BMP one (format 4).
        for (i = 0U; i < count; ++i)
        {
            at       = table.offset + 4U + (i * 8U);
            platform = u16(data, at);
            encoding = u16(data, at + 2U);
            kind     = u16(data, table.offset + u32(data, at + 4U));

            if ((kind == 12U) && (((platform == 3U) && (encoding == 10U)) ||
                                  ((platform == 0U) && ((encoding == 4U) || (encoding == 6U)))))
            {
                chosen = table.offset + u32(data, at + 4U);
                format = 12U;
            }
            else if ((format == 0U) && (kind == 4U) &&
                     (((platform == 3U) && (encoding == 1U)) ||
                      ((platform == 0U) && (encoding == 3U))))
            {
                chosen = table.offset + u32(data, at + 4U);
                format = 4U;
            }
        }

        if (format == 12U)
        {
            const uint32_t groups = u32(data, chosen + 12U);
            uint32_t       first  = 0U;
            uint32_t       last   = 0U;
            uint32_t       start  = 0U;
            uint32_t       code   = 0U;

            for (i = 0U; i < groups; ++i)
            {
                first = u32(data, chosen + 16U + (i * 12U));
                last  = u32(data, chosen + 20U + (i * 12U));
                start = u32(data, chosen + 24U + (i * 12U));

                for (code = first; (code <= last) && (code <= 0x10FFFFU); ++code)
                {
                    if ((start + (code - first)) < glyphs)
                    {
                        cmap[code] = static_cast<uint16_t>(start + (code - first));
                    }
                }
            }
        }
        else if (format == 4U)
        {
            const std::size_t segments = u16(data, chosen + 6U) / 2U;
            const std::size_t ends     = chosen + 14U;
            const std::size_t starts   = ends + (segments * 2U) + 2U;
            const std::size_t deltas   = starts + (segments * 2U);
            const std::size_t ranges   = deltas + (segments * 2U);
            uint32_t          code     = 0U;
            uint16_t          start    = 0U;
            uint16_t          end      = 0U;
            uint16_t          delta    = 0U;
            uint16_t          range    = 0U;
            uint16_t          glyph    = 0U;

            for (i = 0U; i < segments; ++i)
            {
                end   = u16(data, ends + (i * 2U));
                start = u16(data, starts + (i * 2U));
                delta = u16(data, deltas + (i * 2U));
                range = u16(data, ranges + (i * 2U));

                for (code = start; (code <= end) && (code != 0xFFFFU); ++code)
                {
                    if (range == 0U)
                    {
                        glyph = static_cast<uint16_t>(code + delta);
                    }
                    else
                    {
                        glyph = u16(data, ranges + (i * 2U) + range + ((code - start) * 2U));
                        glyph = (glyph == 0U) ? 0U : static_cast<uint16_t>(glyph + delta);
                    }

                    if ((glyph != 0U) && (glyph < glyphs))
                    {
                        cmap[code] = glyph;
                    }
                }
            }
        }
        else
        {
            problem = "no Unicode character map (format 4 or 12)";
            return false;
        }

        return true;
    }

    uint16_t Face::glyph_for(uint32_t code_point) const
    {
        const auto found = cmap.find(code_point);

        return (found == cmap.end()) ? 0U : found->second;
    }

    uint16_t Face::advance(uint16_t glyph) const
    {
        const TableRecord& hmtx = directory.at("hmtx");

        // Past numberOfHMetrics a glyph carries only its left side bearing, and
        // its advance is the LAST long metric's (OpenType, hmtx). Layout and the
        // PDF's W array both read it here, and nowhere else.
        const uint16_t index = (glyph < metrics) ? glyph : static_cast<uint16_t>(metrics - 1U);

        return u16(data, hmtx.offset + (static_cast<std::size_t>(index) * 4U));
    }

    bool Face::glyph_range(uint16_t glyph, uint32_t& begin, uint32_t& end) const
    {
        if (glyph >= glyphs)
        {
            return false;
        }

        const TableRecord& loca = directory.at("loca");

        if (loca_is_long)
        {
            begin = u32(data, loca.offset + (static_cast<std::size_t>(glyph) * 4U));
            end   = u32(data, loca.offset + (static_cast<std::size_t>(glyph) * 4U) + 4U);
        }
        else
        {
            begin = 2U * u16(data, loca.offset + (static_cast<std::size_t>(glyph) * 2U));
            end   = 2U * u16(data, loca.offset + (static_cast<std::size_t>(glyph) * 2U) + 2U);
        }

        return true;
    }

    std::vector<uint16_t> Face::components(uint16_t glyph) const
    {
        std::vector<uint16_t> out;
        uint32_t              begin = 0U;
        uint32_t              end   = 0U;

        if (!glyph_range(glyph, begin, end) || ((end - begin) < 10U))
        {
            return out;
        }

        const std::size_t base = directory.at("glyf").offset;

        if (s16(data, base + begin) >= 0)
        {
            return out;
        }

        std::size_t at    = base + begin + 10U;
        uint16_t    flags = more_components;

        while (((flags & more_components) != 0U) && ((at + 4U) <= (base + end)))
        {
            flags = u16(data, at);
            out.push_back(u16(data, at + 2U));
            at += 4U;
            at += ((flags & arg_1_and_2_are_words) != 0U) ? 4U : 2U;

            if ((flags & we_have_a_scale) != 0U)
            {
                at += 2U;
            }
            else if ((flags & we_have_an_x_and_y_scale) != 0U)
            {
                at += 4U;
            }
            else if ((flags & we_have_a_two_by_two) != 0U)
            {
                at += 8U;
            }
        }

        return out;
    }

    const TableRecord* Face::table(const std::string& tag) const
    {
        const auto found = directory.find(tag);

        return (found == directory.end()) ? nullptr : &found->second;
    }

    const std::string& Face::bytes() const
    {
        return data;
    }

    const std::map<std::string, TableRecord>& Face::tables() const
    {
        return directory;
    }

    const std::map<uint32_t, uint16_t>& Face::character_map() const
    {
        return cmap;
    }

    uint16_t Face::units_per_em() const
    {
        return upem;
    }

    uint16_t Face::glyph_count() const
    {
        return glyphs;
    }

    uint16_t Face::metrics_count() const
    {
        return metrics;
    }

    bool Face::long_loca() const
    {
        return loca_is_long;
    }

    int16_t Face::ascender() const
    {
        return ascent;
    }

    int16_t Face::descender() const
    {
        return descent;
    }

    int16_t Face::cap_height() const
    {
        return cap;
    }

    int16_t Face::x_min() const
    {
        return box[0];
    }

    int16_t Face::y_min() const
    {
        return box[1];
    }

    int16_t Face::x_max() const
    {
        return box[2];
    }

    int16_t Face::y_max() const
    {
        return box[3];
    }

    int32_t Face::italic_angle() const
    {
        return italic;
    }

    uint16_t Face::weight() const
    {
        return weight_class;
    }

    uint16_t Face::fs_type() const
    {
        return embedding;
    }

    bool Face::variable() const
    {
        return directory.count("fvar") != 0U;
    }

    std::string Face::postscript_name() const
    {
        return ps_name;
    }

    std::set<uint16_t> glyph_closure(const Face& face, const std::set<uint16_t>& glyphs)
    {
        std::set<uint16_t>    closed;
        std::vector<uint16_t> pending(glyphs.begin(), glyphs.end());
        uint16_t              glyph = 0U;

        pending.push_back(0U);

        while (!pending.empty())
        {
            glyph = pending.back();
            pending.pop_back();

            if ((glyph >= face.glyph_count()) || !closed.insert(glyph).second)
            {
                continue;
            }

            for (const uint16_t component : face.components(glyph))
            {
                pending.push_back(component);
            }
        }

        return closed;
    }

    Subset subset_font(const Face& face, const std::set<uint16_t>& glyphs)
    {
        Subset subset;

        subset.glyphs = glyph_closure(face, glyphs);

        // The tag: six letters from a hash of the glyph set the document draws,
        // so it is the same on every run that draws the same glyphs.
        std::string serialized;

        for (const uint16_t glyph : glyphs)
        {
            append16(serialized, glyph);
        }

        const std::string digest = sha256_hex_of_text(serialized);
        std::size_t       i      = 0U;

        for (i = 0U; i < 6U; ++i)
        {
            subset.tag.push_back(static_cast<char>(
                'A' + (std::stoul(digest.substr(i * 2U, 2U), nullptr, 16) % 26U)));
        }

        // glyf and loca, rebuilt in the source's format.
        const std::string& source = face.bytes();
        const TableRecord& glyf   = *face.table("glyf");
        std::string        new_glyf;
        std::string        new_loca;
        uint32_t           begin = 0U;
        uint32_t           end   = 0U;

        for (i = 0U; i <= face.glyph_count(); ++i)
        {
            if (face.long_loca())
            {
                append32(new_loca, static_cast<uint32_t>(new_glyf.size()));
            }
            else
            {
                if (((new_glyf.size() / 2U) > 0xFFFFU) || ((new_glyf.size() % 2U) != 0U))
                {
                    return Subset();
                }

                append16(new_loca, static_cast<uint16_t>(new_glyf.size() / 2U));
            }

            if ((i == face.glyph_count()) ||
                (subset.glyphs.count(static_cast<uint16_t>(i)) == 0U))
            {
                continue;
            }

            if (!face.glyph_range(static_cast<uint16_t>(i), begin, end))
            {
                return Subset();
            }

            new_glyf.append(source, glyf.offset + begin, end - begin);

            // A short loca stores offsets halved, so every glyph must end on an
            // even offset. A source in that format already does; this is the
            // guard, not the rule.
            if (!face.long_loca() && ((new_glyf.size() % 2U) != 0U))
            {
                new_glyf.push_back('\0');
            }
        }

        std::map<std::string, std::string> tables;

        for (const char* tag : kept_tables)
        {
            const TableRecord* record = face.table(tag);

            if (record != nullptr)
            {
                tables[tag] = source.substr(record->offset, record->length);
            }
        }

        tables["glyf"] = new_glyf;
        tables["loca"] = new_loca;

        // head.checkSumAdjustment is zero while the checksums are taken.
        put32(tables["head"], 8U, 0U);

        // The directory: sorted by tag (std::map's order is the byte order the
        // format asks for), with the binary-search fields computed from the count.
        const uint16_t count          = static_cast<uint16_t>(tables.size());
        uint16_t       entry_selector = 0U;
        uint16_t       search_range   = 1U;

        while ((search_range * 2U) <= count)
        {
            search_range = static_cast<uint16_t>(search_range * 2U);
            ++entry_selector;
        }

        search_range = static_cast<uint16_t>(search_range * 16U);

        std::string out;
        append32(out, 0x00010000U);
        append16(out, count);
        append16(out, search_range);
        append16(out, entry_selector);
        append16(out, static_cast<uint16_t>((count * 16U) - search_range));

        uint32_t    offset      = 12U + (static_cast<uint32_t>(count) * 16U);
        std::size_t head_offset = 0U;

        for (const auto& [tag, body] : tables)
        {
            out.append(tag);
            append32(out, table_checksum(body));
            append32(out, offset);
            append32(out, static_cast<uint32_t>(body.size()));

            if (tag == "head")
            {
                head_offset = offset;
            }

            offset += static_cast<uint32_t>((body.size() + 3U) & ~static_cast<std::size_t>(3U));
        }

        for (const auto& [tag, body] : tables)
        {
            out.append(body);
            out.append((4U - (body.size() % 4U)) % 4U, '\0');
        }

        put32(out, head_offset + 8U, 0xB1B0AFBAU - table_checksum(out));

        subset.bytes = std::move(out);

        return subset;
    }
} // namespace envy_ast::truetype
