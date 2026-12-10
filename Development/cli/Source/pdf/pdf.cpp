/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: pdf.cpp
* Description: The PDF object model, content streams, font embedding and the
*              PDF/A-2b furniture, serialized.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "pdf.hpp"

#include <cstddef>
#include <cstdint>

#include <charconv>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <zlib.h>

#include <digest/digest.hpp>
#include <install/install.hpp>

namespace envy_ast::pdf
{
    namespace
    {
        // The sRGB profile, compiled in from third_party/compact-icc at configure
        // time (srgb_icc.inc is generated in the build tree; see CMakeLists.txt).
        const unsigned char srgb_icc[] = {
#include "srgb_icc.inc"
        };

        std::string integer(int64_t value)
        {
            char                       buffer[24];
            const std::to_chars_result result =
                std::to_chars(buffer, buffer + sizeof(buffer), value);

            return std::string(buffer, result.ptr);
        }

        std::string padded(uint64_t value, std::size_t width)
        {
            std::string text = integer(static_cast<int64_t>(value));

            return std::string((text.size() < width) ? (width - text.size()) : 0U, '0') + text;
        }

        std::string colour_operands(Colour colour)
        {
            // Each channel as a fraction of 255, to three places, rounded once.
            return number(((static_cast<int64_t>(colour.red) * 1000) + 127) / 255) + " " +
                   number(((static_cast<int64_t>(colour.green) * 1000) + 127) / 255) + " " +
                   number(((static_cast<int64_t>(colour.blue) * 1000) + 127) / 255);
        }

        std::string reference(std::size_t object)
        {
            return integer(static_cast<int64_t>(object)) + " 0 R";
        }

        std::string hex16(uint32_t value)
        {
            static const char digits[] = "0123456789ABCDEF";
            std::string       out(4U, '0');
            std::size_t       i = 0U;

            for (i = 0U; i < 4U; ++i)
            {
                out[3U - i] = digits[(value >> (i * 4U)) & 0x0FU];
            }

            return out;
        }

        // A code point as UTF-16BE, in hexadecimal: one unit, or a surrogate pair.
        std::string utf16_hex(uint32_t code_point)
        {
            if (code_point < 0x10000U)
            {
                return hex16(code_point);
            }

            const uint32_t v = code_point - 0x10000U;

            return hex16(0xD800U + (v >> 10U)) + hex16(0xDC00U + (v & 0x3FFU));
        }

        // UTF-8 to code points. A byte that does not begin or continue a sequence
        // becomes U+FFFD; only ASCII reaches here in practice (titles are
        // envy-ast's own), and a malformed title must still be a well-formed string.
        std::vector<uint32_t> code_points_of(const std::string& text)
        {
            std::vector<uint32_t> out;
            std::size_t           i     = 0U;
            std::size_t           more  = 0U;
            uint32_t              value = 0U;
            uint8_t               byte  = 0U;

            for (i = 0U; i < text.size(); ++i)
            {
                byte = static_cast<uint8_t>(text[i]);

                if ((more > 0U) && ((byte & 0xC0U) == 0x80U))
                {
                    value = (value << 6U) | (byte & 0x3FU);
                    --more;

                    if (more == 0U)
                    {
                        out.push_back(value);
                    }

                    continue;
                }

                if (more > 0U)
                {
                    out.push_back(0xFFFDU);
                    more = 0U;
                }

                if (byte < 0x80U)
                {
                    out.push_back(byte);
                }
                else if ((byte & 0xE0U) == 0xC0U)
                {
                    value = byte & 0x1FU;
                    more  = 1U;
                }
                else if ((byte & 0xF0U) == 0xE0U)
                {
                    value = byte & 0x0FU;
                    more  = 2U;
                }
                else if ((byte & 0xF8U) == 0xF0U)
                {
                    value = byte & 0x07U;
                    more  = 3U;
                }
                else
                {
                    out.push_back(0xFFFDU);
                }
            }

            if (more > 0U)
            {
                out.push_back(0xFFFDU);
            }

            return out;
        }

        // A text string: literal when it is printable ASCII, UTF-16BE with a byte
        // order mark otherwise, which is what the standard provides for text.
        std::string text_string(const std::string& text)
        {
            bool        ascii = true;
            std::string out;

            for (const char c : text)
            {
                if ((static_cast<uint8_t>(c) < 0x20U) || (static_cast<uint8_t>(c) > 0x7EU))
                {
                    ascii = false;
                }
            }

            if (!ascii)
            {
                out = "<FEFF";

                for (const uint32_t code_point : code_points_of(text))
                {
                    out += utf16_hex(code_point);
                }

                return out + ">";
            }

            out = "(";

            for (const char c : text)
            {
                if ((c == '(') || (c == ')') || (c == '\\'))
                {
                    out.push_back('\\');
                }

                out.push_back(c);
            }

            return out + ")";
        }

        std::string xml_escaped(const std::string& text)
        {
            std::string out;

            for (const char c : text)
            {
                if (c == '&')
                {
                    out += "&amp;";
                }
                else if (c == '<')
                {
                    out += "&lt;";
                }
                else if (c == '>')
                {
                    out += "&gt;";
                }
                else
                {
                    out.push_back(c);
                }
            }

            return out;
        }

        std::string stream_object(const std::string& dictionary, const std::string& data)
        {
            return "<< " + dictionary + " /Length " +
                   integer(static_cast<int64_t>(data.size())) + " >>\nstream\n" + data +
                   "\nendstream";
        }

        // Font units to the thousandths of an em the PDF's glyph space counts in,
        // rounded once.
        int64_t per_mille(int64_t font_units, uint16_t units_per_em)
        {
            const int64_t scaled = font_units * 1000;
            const int64_t half   = static_cast<int64_t>(units_per_em) / 2;

            return (scaled >= 0) ? ((scaled + half) / units_per_em)
                                 : -(((-scaled) + half) / units_per_em);
        }

        std::string to_unicode_cmap(const FontUse& use)
        {
            std::string out =
                "/CIDInit /ProcSet findresource begin\n"
                "12 dict begin\n"
                "begincmap\n"
                "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
                "/CMapName /Adobe-Identity-UCS def\n"
                "/CMapType 2 def\n"
                "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n";

            std::vector<std::pair<uint16_t, uint32_t>> entries(use.unicode.begin(),
                                                               use.unicode.end());
            std::size_t                                i     = 0U;
            std::size_t                                k     = 0U;
            std::size_t                                block = 0U;

            // At most a hundred entries a block, as the CMap format asks.
            for (i = 0U; i < entries.size(); i += 100U)
            {
                block = ((entries.size() - i) < 100U) ? (entries.size() - i) : 100U;
                out += integer(static_cast<int64_t>(block)) + " beginbfchar\n";

                for (k = i; k < i + block; ++k)
                {
                    out += "<" + hex16(entries[k].first) + "> <" +
                           utf16_hex(entries[k].second) + ">\n";
                }

                out += "endbfchar\n";
            }

            return out + "endcmap\n"
                         "CMapName currentdict /CMap defineresource pop\n"
                         "end\n"
                         "end\n";
        }

        std::string date_pdf(const Date& date)
        {
            return "D:" + padded(date.year, 4U) + padded(date.month, 2U) + padded(date.day, 2U);
        }

        std::string date_xmp(const Date& date)
        {
            return padded(date.year, 4U) + "-" + padded(date.month, 2U) + "-" +
                   padded(date.day, 2U);
        }

        // The first sixteen bytes of a SHA-256, in hexadecimal: one half of /ID.
        std::string id_half(const std::string& text)
        {
            return sha256_hex_of_text(text).substr(0U, 32U);
        }
        bool make_stream(const std::string& dictionary, const std::string& data, bool deflated,
                         std::string& body, std::string& problem)
        {
            std::string compressed;

            if (!deflated)
            {
                body = stream_object(dictionary, data);
                return true;
            }

            if (!deflate_bytes(data, compressed))
            {
                problem = "zlib could not compress a stream";
                return false;
            }

            body = stream_object("/Filter /FlateDecode" +
                                     (dictionary.empty() ? std::string() : " " + dictionary),
                                 compressed);

            return true;
        }

        /*
         *   The five objects one font is embedded as, from `object` on: Type0,
         *   CIDFontType2, descriptor, program, ToUnicode.
         */
        bool font_bodies(const truetype::Face& face, const FontUse& use, std::size_t object,
                         std::vector<std::string>& bodies, std::string& problem)
        {
            const truetype::Subset subset = truetype::subset_font(face, use.glyphs);
            const uint16_t         em     = face.units_per_em();
            std::string            widths;
            uint16_t               previous = 0U;
            bool                   open     = false;

            if (subset.bytes.empty())
            {
                problem = "the font '" + face.postscript_name() + "' could not be subset";
                return false;
            }

            const std::string base = subset.tag + "+" + face.postscript_name();

            // W, from the one advance accessor, runs of consecutive glyphs merged.
            for (const uint16_t glyph : use.glyphs)
            {
                if (!open || (glyph != previous + 1U))
                {
                    widths += open ? "] " : "";
                    widths += integer(glyph) + " [";
                    open = true;
                }
                else
                {
                    widths += " ";
                }

                widths += integer(per_mille(face.advance(glyph), em));
                previous = glyph;
            }

            widths += open ? "]" : "";

            bodies[object - 1U] = "<< /Type /Font /Subtype /Type0 /BaseFont /" + base +
                                  " /Encoding /Identity-H /DescendantFonts [" +
                                  reference(object + 1U) + "] /ToUnicode " +
                                  reference(object + 4U) + " >>";

            bodies[object] = "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /" + base +
                             " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity)"
                             " /Supplement 0 >> /FontDescriptor " +
                             reference(object + 2U) + " /CIDToGIDMap /Identity /W [" + widths +
                             "] >>";

            // StemV is an estimate from the weight class: a viewer uses it only to
            // pick a substitute, and an embedded font is never substituted.
            bodies[object + 1U] =
                "<< /Type /FontDescriptor /FontName /" + base + " /Flags " +
                integer((face.italic_angle() != 0) ? 68 : 4) + " /FontBBox [" +
                integer(per_mille(face.x_min(), em)) + " " +
                integer(per_mille(face.y_min(), em)) + " " +
                integer(per_mille(face.x_max(), em)) + " " +
                integer(per_mille(face.y_max(), em)) + "] /ItalicAngle " +
                number((static_cast<int64_t>(face.italic_angle()) * 1000) / 65536) +
                " /Ascent " + integer(per_mille(face.ascender(), em)) + " /Descent " +
                integer(per_mille(face.descender(), em)) + " /CapHeight " +
                integer(per_mille(face.cap_height(), em)) + " /StemV " +
                integer(face.weight() / 5) + " /FontFile2 " + reference(object + 3U) + " >>";

            return make_stream("/Length1 " + integer(static_cast<int64_t>(subset.bytes.size())),
                               subset.bytes, true, bodies[object + 2U], problem) &&
                   make_stream("", to_unicode_cmap(use), true, bodies[object + 3U], problem);
        }
    } // namespace

    std::string number(int64_t thousandths)
    {
        const bool     negative = thousandths < 0;
        const uint64_t absolute =
            negative ? static_cast<uint64_t>(-thousandths) : static_cast<uint64_t>(thousandths);
        const uint64_t whole    = absolute / 1000U;
        uint64_t       fraction = absolute % 1000U;
        std::string    out      = (negative && (absolute != 0U)) ? "-" : "";

        out += integer(static_cast<int64_t>(whole));

        if (fraction != 0U)
        {
            std::string digits = padded(fraction, 3U);

            while (!digits.empty() && (digits.back() == '0'))
            {
                digits.pop_back();
            }

            out += "." + digits;
        }

        return out;
    }

    bool deflate_bytes(const std::string& data, std::string& out)
    {
        z_stream stream{};

        // Fixed parameters: level 9, a 32 KB window, memory level 8, the default
        // strategy. Pinned zlib and pinned parameters give pinned bytes.
        if (deflateInit2(&stream, 9, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        {
            return false;
        }

        out.assign(deflateBound(&stream, static_cast<uLong>(data.size())), '\0');

        stream.next_in   = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
        stream.avail_in  = static_cast<uInt>(data.size());
        stream.next_out  = reinterpret_cast<Bytef*>(out.data());
        stream.avail_out = static_cast<uInt>(out.size());

        const int32_t result = deflate(&stream, Z_FINISH);

        out.resize(stream.total_out);
        deflateEnd(&stream);

        return result == Z_STREAM_END;
    }

    std::string fonts_directory()
    {
        // Beside the executable ONLY: no build-time fallback is passed, so a
        // package that lacks its fonts cannot quietly reach back to the tree it
        // was built from.
        return shipped_path("fonts", std::string());
    }

    const std::vector<std::string>& shipped_font_files()
    {
        static const std::vector<std::string> files = {
            "BricolageGrotesque-SemiBold.ttf", "LibreFranklin-Regular.ttf",
            "LibreFranklin-SemiBold.ttf",      "LibreFranklin-Bold.ttf",
            "LibreFranklin-Italic.ttf",        "JetBrainsMono-Regular.ttf",
            "JetBrainsMono-SemiBold.ttf",      "JetBrainsMono-Bold.ttf"
        };

        return files;
    }

    Page::Page(std::vector<FontUse>* uses) : fonts(uses)
    {
    }

    void Page::text(std::size_t font, Unit size, Unit x, Unit y, Unit spacing, Colour colour,
                    const std::vector<uint16_t>& glyphs,
                    const std::vector<uint32_t>& code_points)
    {
        std::string shown;
        std::size_t i = 0U;

        for (i = 0U; i < glyphs.size(); ++i)
        {
            shown += hex16(glyphs[i]);
            (*fonts)[font].glyphs.insert(glyphs[i]);
            (*fonts)[font].unicode.emplace(glyphs[i], code_points[i]);
        }

        stream += "BT\n/F" + integer(static_cast<int64_t>(font) + 1) + " " + number(size) +
                  " Tf\n" + number(spacing) + " Tc\n" + colour_operands(colour) +
                  " rg\n1 0 0 1 " + number(x) + " " + number(y) + " Tm\n<" + shown +
                  "> Tj\nET\n";
    }

    void Page::line(Unit x0, Unit y0, Unit x1, Unit y1, Unit width, Colour colour, Unit dash,
                    Unit gap)
    {
        stream += "q\n" + number(width) + " w\n" +
                  ((dash > 0) ? ("[" + number(dash) + " " + number(gap) + "] 0 d\n")
                              : std::string()) +
                  colour_operands(colour) + " RG\n" + number(x0) + " " + number(y0) + " m\n" +
                  number(x1) + " " + number(y1) + " l\nS\nQ\n";
    }

    void Page::fill_rect(Unit x, Unit y, Unit w, Unit h, Colour colour)
    {
        stream += "q\n" + colour_operands(colour) + " rg\n" + number(x) + " " + number(y) +
                  " " + number(w) + " " + number(h) + " re\nf\nQ\n";
    }

    void Page::stroke_rect(Unit x, Unit y, Unit w, Unit h, Unit width, Colour colour, Unit dash,
                           Unit gap)
    {
        stream += "q\n" + number(width) + " w\n" +
                  ((dash > 0) ? ("[" + number(dash) + " " + number(gap) + "] 0 d\n")
                              : std::string()) +
                  colour_operands(colour) + " RG\n" + number(x) + " " + number(y) + " " +
                  number(w) + " " + number(h) + " re\nS\nQ\n";
    }

    void Page::hatch(Unit x, Unit y, Unit w, Unit h, Unit pitch, Unit width, Colour colour)
    {
        Unit offset = 0;

        stream += "q\n" + number(x) + " " + number(y) + " " + number(w) + " " + number(h) +
                  " re\nW\nn\n" + number(width) + " w\n" + colour_operands(colour) + " RG\n";

        // Lines rising at 45 degrees, from below the left edge to past the right,
        // so that the clip -- not the arithmetic -- decides where each one ends.
        for (offset = -h; offset < w; offset += pitch)
        {
            stream += number(x + offset) + " " + number(y) + " m\n" + number(x + offset + h) +
                      " " + number(y + h) + " l\n";
        }

        stream += "S\nQ\n";
    }

    void Page::disc(Unit cx, Unit cy, Unit radius, Unit width, Colour colour, DiscFill fill)
    {
        // The usual four-arc circle: each control point a distance of the radius
        // times 0.5523 from its end, which keeps the curve within a tenth of a
        // percent of the circle.
        const auto circle = [](Unit x, Unit y, Unit r)
        {
            const Unit k     = (r * 5523) / 10000;
            const auto point = [](Unit px, Unit py)
            { return number(px) + " " + number(py) + " "; };

            return point(x + r, y) + "m\n" + point(x + r, y + k) + point(x + k, y + r) +
                   point(x, y + r) + "c\n" + point(x - k, y + r) + point(x - r, y + k) +
                   point(x - r, y) + "c\n" + point(x - r, y - k) + point(x - k, y - r) +
                   point(x, y - r) + "c\n" + point(x + k, y - r) + point(x + r, y - k) +
                   point(x + r, y) + "c\nh\n";
        };

        stream += "q\n" + number(width) + " w\n" + colour_operands(colour) + " RG\n" +
                  colour_operands(colour) + " rg\n";

        if (fill == DiscFill::Full)
        {
            stream += circle(cx, cy, radius) + "B\nQ\n";
            return;
        }

        stream += circle(cx, cy, radius) + "S\n";

        if (fill == DiscFill::LeftHalf)
        {
            const Unit k = (radius * 5523) / 10000;

            stream += number(cx) + " " + number(cy + radius) + " m\n" + number(cx - k) + " " +
                      number(cy + radius) + " " + number(cx - radius) + " " + number(cy + k) +
                      " " + number(cx - radius) + " " + number(cy) + " c\n" +
                      number(cx - radius) + " " + number(cy - k) + " " + number(cx - k) + " " +
                      number(cy - radius) + " " + number(cx) + " " + number(cy - radius) +
                      " c\nh\nf\n";
        }
        else if (fill == DiscFill::Centre)
        {
            stream += circle(cx, cy, radius / 3) + "f\n";
        }

        stream += "Q\n";
    }

    const std::string& Page::content() const
    {
        return stream;
    }

    Document::Document(std::vector<const truetype::Face*> faces_in)
        : faces(std::move(faces_in)), uses(std::make_unique<std::vector<FontUse>>())
    {
        uses->resize(faces.size());
    }

    std::size_t Document::add_page()
    {
        pages.push_back(std::make_unique<Page>(uses.get()));

        return pages.size() - 1U;
    }

    Page& Document::page(std::size_t index)
    {
        return *pages.at(index);
    }

    std::size_t Document::page_count() const
    {
        return pages.size();
    }

    void Document::add_destination(const std::string& name, std::size_t page_index, Unit top)
    {
        destinations[name] = Destination{ page_index, top };
    }

    void Document::add_outline(const std::string& title, const std::string& destination,
                               uint32_t level)
    {
        // A child needs a parent: the first entry is always top-level.
        outlines.push_back(Outline{ title, destination, outlines.empty() ? 0U : level });
    }

    bool Document::has_destination(const std::string& name) const
    {
        return destinations.count(name) != 0U;
    }

    void Document::add_link(std::size_t page_index, Unit x0, Unit y0, Unit x1, Unit y1,
                            const std::string& destination)
    {
        links.push_back(Link{ page_index, x0, y0, x1, y1, destination });
    }

    bool Document::write(const Info& info, std::string& out, std::string& problem) const
    {
        // ---- numbers, in the order the objects are written ---------------------
        const std::size_t catalog  = 1U;
        const std::size_t info_obj = 2U;
        const std::size_t metadata = 3U;
        const std::size_t profile  = 4U;
        const std::size_t tree     = 5U;
        std::size_t       next     = 6U;
        std::size_t       i        = 0U;
        std::size_t       k        = 0U;

        const std::size_t        outline_root = outlines.empty() ? 0U : next++;
        std::vector<std::size_t> outline_items;

        for (i = 0U; i < outlines.size(); ++i)
        {
            outline_items.push_back(next++);
        }

        std::vector<std::size_t>              page_objects;
        std::vector<std::size_t>              content_objects;
        std::vector<std::vector<std::size_t>> link_objects(pages.size());

        for (i = 0U; i < pages.size(); ++i)
        {
            page_objects.push_back(next++);
            content_objects.push_back(next++);

            for (k = 0U; k < links.size(); ++k)
            {
                if (links[k].page == i)
                {
                    link_objects[i].push_back(next++);
                }
            }
        }

        // Five objects a font: Type0, CIDFontType2, descriptor, program, ToUnicode.
        std::vector<std::size_t> font_objects(faces.size(), 0U);

        for (i = 0U; i < faces.size(); ++i)
        {
            if (!(*uses)[i].glyphs.empty())
            {
                font_objects[i] = next;
                next += 5U;
            }
        }

        for (const Link& link : links)
        {
            if ((destinations.count(link.destination) == 0U) || (link.page >= pages.size()))
            {
                problem = "a link names '" + link.destination + "', which no page defines";
                return false;
            }
        }

        for (const Outline& outline : outlines)
        {
            if (destinations.count(outline.destination) == 0U)
            {
                problem = "an outline entry names '" + outline.destination +
                          "', which no page defines";
                return false;
            }
        }

        std::vector<std::string> bodies(next - 1U);

        // ---- the catalog --------------------------------------------------------
        std::string dests;

        for (const auto& [name, destination] : destinations)
        {
            if (destination.page >= pages.size())
            {
                problem = "the destination '" + name + "' is on a page that does not exist";
                return false;
            }

            dests += " /" + name + " [" + reference(page_objects[destination.page]) +
                     " /XYZ 0 " + number(destination.top) + " null]";
        }

        bodies[catalog - 1U] =
            "<< /Type /Catalog /Pages " + reference(tree) + " /Metadata " +
            reference(metadata) +
            " /OutputIntents [<< /Type /OutputIntent /S /GTS_PDFA1"
            " /OutputConditionIdentifier (sRGB IEC61966-2.1) /RegistryName "
            "(http://www.color.org)"
            " /Info (sRGB IEC61966-2.1) /DestOutputProfile " +
            reference(profile) + " >>] /Lang (en)" +
            (outlines.empty()
                 ? std::string()
                 : " /Outlines " + reference(outline_root) + " /PageMode /UseOutlines") +
            (destinations.empty() ? std::string() : " /Dests <<" + dests + " >>") + " >>";

        // ---- the Info dictionary and the XMP packet: the same facts, twice ------
        bodies[info_obj - 1U] = "<< /Title " + text_string(info.title) + " /Producer " +
                                text_string(info.producer) + " /CreationDate (" +
                                date_pdf(info.date) + ") /ModDate (" + date_pdf(info.date) +
                                ") >>";

        const std::string xmp =
            "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "<rdf:Description rdf:about=\"\"\n"
            "  xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\"\n"
            "  xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "  xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"\n"
            "  xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\">\n"
            "<pdfaid:part>2</pdfaid:part>\n"
            "<pdfaid:conformance>B</pdfaid:conformance>\n"
            "<dc:format>application/pdf</dc:format>\n"
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">" +
            xml_escaped(info.title) +
            "</rdf:li></rdf:Alt></dc:title>\n"
            "<xmp:CreateDate>" +
            date_xmp(info.date) + "</xmp:CreateDate>\n<xmp:ModifyDate>" + date_xmp(info.date) +
            "</xmp:ModifyDate>\n<xmp:MetadataDate>" + date_xmp(info.date) +
            "</xmp:MetadataDate>\n<pdf:Producer>" + xml_escaped(info.producer) +
            "</pdf:Producer>\n"
            "</rdf:Description>\n"
            "</rdf:RDF>\n"
            "</x:xmpmeta>\n"
            "<?xpacket end=\"w\"?>";

        // PDF/A wants the packet readable without a filter, so it is not compressed.
        if (!make_stream("/Type /Metadata /Subtype /XML", xmp, false, bodies[metadata - 1U],
                         problem))
        {
            return false;
        }

        if (!make_stream("/N 3",
                         std::string(reinterpret_cast<const char*>(srgb_icc), sizeof(srgb_icc)),
                         true, bodies[profile - 1U], problem))
        {
            return false;
        }

        // ---- the page tree ------------------------------------------------------
        std::string kids;

        for (i = 0U; i < pages.size(); ++i)
        {
            kids += ((i == 0U) ? "" : " ") + reference(page_objects[i]);
        }

        bodies[tree - 1U] = "<< /Type /Pages /Kids [" + kids + "] /Count " +
                            integer(static_cast<int64_t>(pages.size())) + " >>";

        // ---- the outline --------------------------------------------------------
        //
        // Two levels. A top-level entry's parent is the outline itself; a child's
        // is the top-level entry before it. A parent with children is shown closed
        // (a negative /Count), so the outline opens as a table of contents.
        if (!outlines.empty())
        {
            const std::size_t                     root = outlines.size();
            std::vector<std::size_t>              parent(outlines.size(), root);
            std::vector<std::vector<std::size_t>> kids(outlines.size() + 1U);
            std::vector<std::size_t>              at(outlines.size(), 0U);
            std::size_t                           owner = 0U;

            for (i = 0U; i < outlines.size(); ++i)
            {
                if (outlines[i].level == 0U)
                {
                    owner = i;
                }
                else
                {
                    parent[i] = owner;
                }

                at[i] = kids[parent[i]].size();
                kids[parent[i]].push_back(i);
            }

            bodies[outline_root - 1U] =
                "<< /Type /Outlines /First " + reference(outline_items[kids[root].front()]) +
                " /Last " + reference(outline_items[kids[root].back()]) + " /Count " +
                integer(static_cast<int64_t>(kids[root].size())) + " >>";

            for (i = 0U; i < outlines.size(); ++i)
            {
                const std::vector<std::size_t>& siblings = kids[parent[i]];
                const std::vector<std::size_t>& own      = kids[i];

                bodies[outline_items[i] - 1U] =
                    "<< /Title " + text_string(outlines[i].title) + " /Parent " +
                    reference((parent[i] == root) ? outline_root : outline_items[parent[i]]) +
                    ((at[i] == 0U)
                         ? std::string()
                         : " /Prev " + reference(outline_items[siblings[at[i] - 1U]])) +
                    ((at[i] + 1U == siblings.size())
                         ? std::string()
                         : " /Next " + reference(outline_items[siblings[at[i] + 1U]])) +
                    (own.empty()
                         ? std::string()
                         : " /First " + reference(outline_items[own.front()]) + " /Last " +
                               reference(outline_items[own.back()]) + " /Count " +
                               integer(-static_cast<int64_t>(own.size()))) +
                    " /Dest /" + outlines[i].destination + " >>";
            }
        }

        // ---- the pages ----------------------------------------------------------
        std::string font_resources;

        for (i = 0U; i < faces.size(); ++i)
        {
            if (font_objects[i] != 0U)
            {
                font_resources += " /F" + integer(static_cast<int64_t>(i) + 1) + " " +
                                  reference(font_objects[i]);
            }
        }

        std::string annots;
        std::size_t link_index = 0U;

        for (i = 0U; i < pages.size(); ++i)
        {
            annots.clear();

            for (k = 0U; k < link_objects[i].size(); ++k)
            {
                annots += ((k == 0U) ? "" : " ") + reference(link_objects[i][k]);
            }

            bodies[page_objects[i] - 1U] =
                "<< /Type /Page /Parent " + reference(tree) + " /MediaBox [0 0 " +
                number(page_width) + " " + number(page_height) + "] /Resources << /Font <<" +
                font_resources + " >> >> /Contents " + reference(content_objects[i]) +
                (annots.empty() ? std::string() : " /Annots [" + annots + "]") + " >>";

            if (!make_stream("", pages[i]->content(), true, bodies[content_objects[i] - 1U],
                             problem))
            {
                return false;
            }
        }

        // The links, in the order they were added, each on its own page.
        for (i = 0U; i < pages.size(); ++i)
        {
            link_index = 0U;

            for (const Link& link : links)
            {
                if (link.page != i)
                {
                    continue;
                }

                bodies[link_objects[i][link_index] - 1U] =
                    "<< /Type /Annot /Subtype /Link /Rect [" + number(link.x0) + " " +
                    number(link.y0) + " " + number(link.x1) + " " + number(link.y1) +
                    "] /Border [0 0 0] /F 4 /Dest /" + link.destination + " >>";
                ++link_index;
            }
        }

        // ---- the fonts ----------------------------------------------------------
        for (i = 0U; i < faces.size(); ++i)
        {
            if ((font_objects[i] != 0U) &&
                !font_bodies(*faces[i], (*uses)[i], font_objects[i], bodies, problem))
            {
                return false;
            }
        }

        // ---- the file -----------------------------------------------------------
        std::vector<std::size_t> offsets(bodies.size(), 0U);

        out = "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n";

        for (i = 0U; i < bodies.size(); ++i)
        {
            offsets[i] = out.size();
            out += integer(static_cast<int64_t>(i) + 1) + " 0 obj\n" + bodies[i] + "\nendobj\n";
        }

        const std::size_t xref = out.size();

        out += "xref\n0 " + integer(static_cast<int64_t>(bodies.size()) + 1) +
               "\n0000000000 65535 f \n";

        for (i = 0U; i < offsets.size(); ++i)
        {
            out += padded(offsets[i], 10U) + " 00000 n \n";
        }

        // /ID: the first half names the document, the second this issue of it.
        const std::string prefix = "envy-ast-evidence-pdf/1\n";

        out += "trailer\n<< /Size " + integer(static_cast<int64_t>(bodies.size()) + 1) +
               " /Root " + reference(catalog) + " /Info " + reference(info_obj) + " /ID [<" +
               id_half(prefix + info.document_id) + "> <" +
               id_half(prefix + info.document_id + "\n" + info.issue + "\n" +
                       format_dmy(info.date)) +
               ">] >>\nstartxref\n" + integer(static_cast<int64_t>(xref)) + "\n%%EOF\n";

        return true;
    }
} // namespace envy_ast::pdf
