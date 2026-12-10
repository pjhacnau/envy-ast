/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: layout.cpp
* Description: Shaping, line breaking, the marks and the box registry.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "layout.hpp"

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace envy_ast::layout
{
    namespace
    {
        // The W entry of a glyph: its advance in thousandths of an em.
        int64_t width_per_mille(const truetype::Face& face, uint16_t glyph)
        {
            const int64_t units = static_cast<int64_t>(face.advance(glyph)) * 1000;
            const int64_t em    = face.units_per_em();

            return (units + (em / 2)) / em;
        }

        // A font-unit distance at a size, in layout units.
        Unit scaled(int64_t font_units, const truetype::Face& face, Unit size)
        {
            return (font_units * size) / static_cast<int64_t>(face.units_per_em());
        }

        // One UTF-8 sequence, read strictly: no overlong form, no surrogate, nothing
        // past U+10FFFF. `length` is how many bytes it took, or 1 for a bad byte.
        bool decode(const std::string& text, std::size_t at, uint32_t& code_point,
                    std::size_t& length)
        {
            const uint8_t lead = static_cast<uint8_t>(text[at]);
            std::size_t   k    = 0U;
            uint8_t       next = 0U;

            length = 1U;

            if (lead < 0x80U)
            {
                code_point = lead;
                return true;
            }

            if ((lead >= 0xC2U) && (lead <= 0xDFU))
            {
                length     = 2U;
                code_point = lead & 0x1FU;
            }
            else if ((lead >= 0xE0U) && (lead <= 0xEFU))
            {
                length     = 3U;
                code_point = lead & 0x0FU;
            }
            else if ((lead >= 0xF0U) && (lead <= 0xF4U))
            {
                length     = 4U;
                code_point = lead & 0x07U;
            }
            else
            {
                return false;
            }

            if (at + length > text.size())
            {
                length = 1U;
                return false;
            }

            for (k = 1U; k < length; ++k)
            {
                next = static_cast<uint8_t>(text[at + k]);

                if ((next & 0xC0U) != 0x80U)
                {
                    length = 1U;
                    return false;
                }

                code_point = (code_point << 6U) | (next & 0x3FU);
            }

            if (((length == 3U) && (code_point < 0x800U)) ||
                ((length == 4U) && ((code_point < 0x10000U) || (code_point > 0x10FFFFU))) ||
                ((code_point >= 0xD800U) && (code_point <= 0xDFFFU)))
            {
                length = 1U;
                return false;
            }

            return true;
        }

        std::string hex_digits(uint32_t value, std::size_t digits)
        {
            static const char alphabet[] = "0123456789ABCDEF";
            std::string       out(digits, '0');
            std::size_t       i = 0U;

            for (i = 0U; i < digits; ++i)
            {
                out[digits - 1U - i] = alphabet[(value >> (i * 4U)) & 0x0FU];
            }

            return out;
        }

        // The mono face of a style's weight: where substituted text is drawn.
        FaceRole mono_of(FaceRole role)
        {
            if ((role == FaceRole::BodySemiBold) || (role == FaceRole::MonoSemiBold))
            {
                return FaceRole::MonoSemiBold;
            }

            if ((role == FaceRole::BodyBold) || (role == FaceRole::MonoBold))
            {
                return FaceRole::MonoBold;
            }

            return FaceRole::Mono;
        }

        Colour category_colour(const std::string& category)
        {
            if (category == "Mandatory")
            {
                return palette::mandatory;
            }

            if (category == "Required")
            {
                return palette::required;
            }

            if (category == "Advisory")
            {
                return palette::advisory;
            }

            return palette::muted;
        }
    } // namespace

    std::string utf8(uint32_t code_point)
    {
        std::string out;

        if (code_point < 0x80U)
        {
            out.push_back(static_cast<char>(code_point));
        }
        else if (code_point < 0x800U)
        {
            out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
            out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
        }
        else if (code_point < 0x10000U)
        {
            out.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
        }
        else
        {
            out.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
            out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
        }

        return out;
    }

    std::string figure(int64_t value, bool sign)
    {
        const uint64_t magnitude =
            (value < 0) ? static_cast<uint64_t>(-value) : static_cast<uint64_t>(value);
        const std::string digits = std::to_string(magnitude);
        std::string       out;
        std::size_t       i = 0U;

        if (value < 0)
        {
            out = utf8(0x2212U);
        }
        else if (sign && (value > 0))
        {
            out = "+";
        }

        for (i = 0U; i < digits.size(); ++i)
        {
            if ((i > 0U) && (((digits.size() - i) % 3U) == 0U))
            {
                out += utf8(0x2009U);
            }

            out.push_back(digits[i]);
        }

        return out;
    }

    bool FontSet::load(const std::string& directory, std::string& problem)
    {
        const std::vector<std::string>& files = pdf::shipped_font_files();
        std::size_t                     i     = 0U;

        loaded.assign(files.size(), truetype::Face());

        for (i = 0U; i < files.size(); ++i)
        {
            if (!loaded[i].load_file((fs::path(directory) / files[i]).string(), problem))
            {
                return false;
            }

            if (loaded[i].variable())
            {
                problem =
                    "'" + files[i] + "' is a variable font; the document embeds static faces";
                return false;
            }
        }

        return true;
    }

    const truetype::Face& FontSet::face(FaceRole role) const
    {
        return loaded.at(static_cast<std::size_t>(role));
    }

    std::vector<const truetype::Face*> FontSet::faces() const
    {
        std::vector<const truetype::Face*> out;

        for (const truetype::Face& face : loaded)
        {
            out.push_back(&face);
        }

        return out;
    }

    std::vector<FaceRole> FontSet::chain(FaceRole role)
    {
        switch (role)
        {
        case FaceRole::Title:
            // Bricolage has no Cyrillic and fills no gap: it sets envy-ast's own
            // English titles and nothing else.
            return { FaceRole::Title };
        case FaceRole::Body:
            return { FaceRole::Body, FaceRole::Mono };
        case FaceRole::BodySemiBold:
            return { FaceRole::BodySemiBold, FaceRole::MonoSemiBold };
        case FaceRole::BodyBold:
            return { FaceRole::BodyBold, FaceRole::MonoBold };
        case FaceRole::BodyItalic:
            return { FaceRole::BodyItalic, FaceRole::Mono };
        case FaceRole::Mono:
            return { FaceRole::Mono, FaceRole::Body };
        case FaceRole::MonoSemiBold:
            return { FaceRole::MonoSemiBold, FaceRole::BodySemiBold };
        case FaceRole::MonoBold:
            return { FaceRole::MonoBold, FaceRole::BodyBold };
        }

        return { role };
    }

    Layout::Layout(const FontSet& fonts_in, pdf::Document& document_in)
        : fonts(fonts_in), document(document_in)
    {
    }

    Unit Layout::mm10(int64_t tenths)
    {
        // 1 mm = 72 / 25.4 pt; a tenth of it is 283.46456693 thousandths.
        return ((tenths * 28346457) + 50000) / 100000;
    }

    Unit Layout::column_x(uint32_t column)
    {
        return mm10(240 + (static_cast<int64_t>(column) - 1) * 145);
    }

    Unit Layout::columns_width(uint32_t count)
    {
        return mm10((static_cast<int64_t>(count) * 105) +
                    ((static_cast<int64_t>(count) - 1) * 40));
    }

    Unit Layout::baseline(uint32_t n)
    {
        return pdf::Document::page_height - mm10(180) - (static_cast<Unit>(n) * line_pitch);
    }

    Unit Layout::text_left()
    {
        return mm10(240);
    }

    Unit Layout::text_right()
    {
        return pdf::Document::page_width - mm10(160);
    }

    std::size_t Layout::add_page()
    {
        substitutions.push_back(false);

        return document.add_page();
    }

    pdf::Page& Layout::canvas(std::size_t page)
    {
        return document.page(page);
    }

    bool FontSet::draws(FaceRole role, uint32_t code_point, FaceRole* face,
                        uint16_t* glyph) const
    {
        const std::vector<FaceRole> faces = chain(role);
        const bool  borrowed = (code_point < 0x0250U) ||
                               ((code_point >= 0x0400U) && (code_point <= 0x052FU)) ||
                               ((code_point >= 0x2000U) && (code_point <= 0x2BFFU));
        std::size_t i        = 0U;
        uint16_t    id       = 0U;

        for (i = 0U; i < faces.size(); ++i)
        {
            if ((i > 0U) && !borrowed)
            {
                break;
            }

            id = this->face(faces[i]).glyph_for(code_point);

            if (id != 0U)
            {
                if (face != nullptr)
                {
                    *face = faces[i];
                }

                if (glyph != nullptr)
                {
                    *glyph = id;
                }

                return true;
            }
        }

        return false;
    }

    bool Layout::glyph_for(FaceRole role, uint32_t code_point, Glyph& glyph) const
    {
        return fonts.draws(role, code_point, &glyph.face, &glyph.glyph);
    }

    void Layout::substitute(const std::string& text, const Style& style, Break after,
                            std::vector<Glyph>& out)
    {
        Glyph       glyph;
        std::size_t i = 0U;

        substituted_now = true;

        for (i = 0U; i < text.size(); ++i)
        {
            glyph            = Glyph();
            glyph.face       = mono_of(style.face);
            glyph.glyph      = fonts.face(glyph.face).glyph_for(static_cast<uint8_t>(text[i]));
            glyph.code_point = static_cast<uint8_t>(text[i]);
            glyph.size       = style.size;
            glyph.colour     = style.colour;
            glyph.spacing    = (style.size * style.tracking) / 1000;
            glyph.advance =
                ((width_per_mille(fonts.face(glyph.face), glyph.glyph) * style.size) + 500) /
                    1000 +
                glyph.spacing;
            glyph.after       = (i + 1U == text.size()) ? after : Break::None;
            glyph.substituted = true;
            out.push_back(glyph);
        }
    }

    bool Layout::shape(const std::vector<Span>& spans, const std::string& field,
                       std::vector<Glyph>& glyphs, std::string& problem)
    {
        std::size_t at         = 0U;
        std::size_t length     = 0U;
        uint32_t    code_point = 0U;
        Glyph       glyph;

        glyphs.clear();

        for (const Span& span : spans)
        {
            for (at = 0U; at < span.text.size(); at += length)
            {
                if (!decode(span.text, at, code_point, length))
                {
                    if (span.origin == Origin::Own)
                    {
                        problem = "envy-ast's own text for " + field + " is not UTF-8";
                        return false;
                    }

                    substitute("\\x" + hex_digits(static_cast<uint8_t>(span.text[at]), 2U),
                               span.style, Break::Soft, glyphs);
                    continue;
                }

                // White space a customer's text may carry is one space here; a line
                // is broken by the layout, not by the text.
                if ((code_point == 0x09U) || (code_point == 0x0AU) || (code_point == 0x0DU))
                {
                    code_point = 0x20U;
                }

                glyph = Glyph();

                if ((code_point < 0x20U) || ((code_point >= 0x7FU) && (code_point < 0xA0U)) ||
                    !glyph_for(span.style.face, code_point, glyph))
                {
                    if (span.origin == Origin::Own)
                    {
                        problem = "envy-ast's own text for " + field + " needs U+" +
                                  hex_digits(code_point, (code_point > 0xFFFFU) ? 6U : 4U) +
                                  ", which no font of its role carries";
                        return false;
                    }

                    substitute(
                        "<U+" + hex_digits(code_point, (code_point > 0xFFFFU) ? 6U : 4U) + ">",
                        span.style, Break::Soft, glyphs);
                    continue;
                }

                glyph.code_point = code_point;
                glyph.size       = span.style.size;
                glyph.colour     = span.style.colour;
                glyph.spacing    = (span.style.size * span.style.tracking) / 1000;
                glyph.advance =
                    ((width_per_mille(fonts.face(glyph.face), glyph.glyph) * span.style.size) +
                     500) /
                        1000 +
                    glyph.spacing;
                // A no-break space binds what is either side of it, unless nothing
                // else on the line will break -- then it is the best of the soft
                // breaks, being a space; like a space it is not carried to either end
                // of a line.
                glyph.space = (code_point == 0x20U) || (code_point == 0xA0U);

                // After an en dash is as good a place as after a space -- it joins
                // the two ends of a range, "B.3–B.7" -- and is not trimmed, being ink.
                if ((code_point == 0x20U) || (code_point == 0x2013U))
                {
                    glyph.after = Break::Space;
                }
                else if ((code_point == 0xA0U) || (code_point == '/') || (code_point == '\\') ||
                         (code_point == '-') || (code_point == '_') || (code_point == '.'))
                {
                    glyph.after = Break::Soft;
                }

                glyphs.push_back(glyph);
            }
        }

        return true;
    }

    bool Layout::measure(const std::vector<Span>& spans, const std::string& field, Unit& width,
                         std::string& problem)
    {
        std::vector<Glyph> glyphs;
        const bool         before = substituted_now;

        if (!shape(spans, field, glyphs, problem))
        {
            return false;
        }

        // Measuring draws nothing, so it must not mark a page as substituted.
        substituted_now = before;
        width           = line_width(glyphs);

        return true;
    }

    Unit Layout::line_width(const std::vector<Glyph>& line) const
    {
        Unit width = 0;

        for (const Glyph& glyph : line)
        {
            width += glyph.advance;
        }

        // The spacing after the last glyph is not ink.
        return line.empty() ? 0 : (width - line.back().spacing);
    }

    Box Layout::line_box(const std::vector<Glyph>& line, Unit x, Unit y) const
    {
        Box                   box;
        Unit                  up   = 0;
        Unit                  down = 0;
        const truetype::Face* face = nullptr;

        box.x0 = x;
        box.x1 = x + line_width(line);

        for (const Glyph& glyph : line)
        {
            face = &fonts.face(glyph.face);
            up   = std::max(up, scaled(face->ascender(), *face, glyph.size));
            down = std::min(down, scaled(face->descender(), *face, glyph.size));
        }

        box.y0 = y + down;
        box.y1 = y + up;

        return box;
    }

    bool Layout::lay_lines(const std::vector<Glyph>& glyphs, Unit width, uint32_t max_lines,
                           const Style& ellipsis_style, std::vector<std::vector<Glyph>>& lines,
                           bool& truncated, std::string& problem)
    {
        std::vector<Glyph> current;
        std::vector<Glyph> rest;
        std::size_t        cut  = 0U;
        std::size_t        k    = 0U;
        bool               soft = false;

        const auto trim = [](std::vector<Glyph>& line)
        {
            while (!line.empty() && line.back().space)
            {
                line.pop_back();
            }
        };

        lines.clear();
        truncated = false;

        for (const Glyph& glyph : glyphs)
        {
            if (current.empty() && glyph.space && !lines.empty())
            {
                continue;
            }

            current.push_back(glyph);

            while ((current.size() > 1U) && (line_width(current) > width))
            {
                // The last space before the glyph that did not fit; failing that,
                // the last soft break; failing that, just before that glyph.
                cut  = current.size() - 1U;
                soft = false;

                for (k = current.size() - 1U; k > 0U; --k)
                {
                    if (current[k - 1U].after == Break::Space)
                    {
                        cut  = k;
                        soft = false;
                        break;
                    }

                    if (!soft && (current[k - 1U].after == Break::Soft))
                    {
                        cut  = k;
                        soft = true;
                    }
                }

                rest.assign(current.begin() + static_cast<std::ptrdiff_t>(cut), current.end());
                current.resize(cut);
                trim(current);

                if (!current.empty())
                {
                    lines.push_back(current);
                }

                current.clear();

                for (const Glyph& moved : rest)
                {
                    if (!(current.empty() && moved.space))
                    {
                        current.push_back(moved);
                    }
                }
            }
        }

        trim(current);

        if (!current.empty() || lines.empty())
        {
            lines.push_back(current);
        }

        if (lines.size() <= max_lines)
        {
            return true;
        }

        // More text than lines: the last line kept ends in an ellipsis, cut back
        // until it fits. The full text is in the JSON.
        std::vector<Glyph> ellipsis;

        if (!shape({ Span{ ellipsis_style, utf8(0x2026U), Origin::Own } }, "an ellipsis",
                   ellipsis, problem))
        {
            return false;
        }

        lines.resize(max_lines);
        truncated = true;

        std::vector<Glyph>& last = lines.back();

        while (!last.empty() && ((line_width(last) + line_width(ellipsis)) > width))
        {
            last.pop_back();
        }

        trim(last);
        last.insert(last.end(), ellipsis.begin(), ellipsis.end());

        return true;
    }

    void Layout::draw_line(std::size_t page, const std::vector<Glyph>& line, Unit x, Unit y)
    {
        std::vector<uint16_t> ids;
        std::vector<uint32_t> points;
        Unit                  start = x;
        Unit                  pen   = x;
        std::size_t           i     = 0U;
        std::size_t           first = 0U;

        for (i = 0U; i <= line.size(); ++i)
        {
            // A run ends where the face, size, colour or spacing changes.
            if ((i == line.size()) ||
                ((i > first) &&
                 ((line[i].face != line[first].face) || (line[i].size != line[first].size) ||
                  (line[i].spacing != line[first].spacing) ||
                  (line[i].colour.red != line[first].colour.red) ||
                  (line[i].colour.green != line[first].colour.green) ||
                  (line[i].colour.blue != line[first].colour.blue))))
            {
                if (!ids.empty())
                {
                    document.page(page).text(static_cast<std::size_t>(line[first].face),
                                             line[first].size, start, y, line[first].spacing,
                                             line[first].colour, ids, points);
                }

                ids.clear();
                points.clear();
                start = pen;
                first = i;
            }

            if (i < line.size())
            {
                ids.push_back(line[i].glyph);
                points.push_back(line[i].code_point);
                pen += line[i].advance;
            }
        }
    }

    bool Layout::place(std::size_t page, const std::vector<Span>& spans,
                       const std::string& field, const Box& cell, Unit first_baseline,
                       Unit leading, uint32_t max_lines, Align align, uint32_t& lines_used,
                       std::string& problem)
    {
        std::vector<Glyph>              glyphs;
        std::vector<std::vector<Glyph>> lines;
        PlacedRun                       run;
        Unit                            x         = 0;
        std::size_t                     i         = 0U;
        bool                            truncated = false;
        bool                            own       = true;

        substituted_now = false;
        lines_used      = 0U;

        if (spans.empty())
        {
            return true;
        }

        if (!shape(spans, field, glyphs, problem) ||
            !lay_lines(glyphs, cell.x1 - cell.x0, std::max(max_lines, 1U), spans.front().style,
                       lines, truncated, problem))
        {
            return false;
        }

        for (const Span& span : spans)
        {
            own = own && (span.origin == Origin::Own);
        }

        for (i = 0U; i < lines.size(); ++i)
        {
            x = cell.x0;

            if (align == Align::Right)
            {
                x = cell.x1 - line_width(lines[i]);
            }
            else if (align == Align::Centre)
            {
                x = cell.x0 + ((cell.x1 - cell.x0 - line_width(lines[i])) / 2);
            }

            draw_line(page, lines[i], x, first_baseline - (static_cast<Unit>(i) * leading));

            run      = PlacedRun();
            run.page = page;
            run.box  = line_box(lines[i], x, first_baseline - (static_cast<Unit>(i) * leading));
            run.cell = cell;
            run.field     = field;
            run.own       = own;
            run.truncated = truncated && (i + 1U == lines.size());

            for (const Glyph& glyph : lines[i])
            {
                run.text += utf8(glyph.code_point);
            }

            registry.push_back(run);
        }

        lines_used = static_cast<uint32_t>(lines.size());

        if (substituted_now && (page < substitutions.size()))
        {
            substitutions[page] = true;
        }

        return true;
    }

    bool Layout::wrap(const std::vector<Span>& spans, const std::string& field, Unit width,
                      Wrapped& out, std::string& problem)
    {
        std::vector<Glyph> glyphs;
        bool               truncated = false;
        const bool         before    = substituted_now;

        out = Wrapped();

        for (const Span& span : spans)
        {
            out.own = out.own && (span.origin == Origin::Own);
        }

        if (spans.empty())
        {
            return true;
        }

        // As many lines as the text takes: the limit is never reached, so nothing
        // is cut and no ellipsis is added.
        if (!shape(spans, field, glyphs, problem) ||
            !lay_lines(glyphs, width, static_cast<uint32_t>(glyphs.size() + 1U),
                       spans.front().style, out.lines, truncated, problem))
        {
            return false;
        }

        // Shaping draws nothing; a page is marked when a substituted line is placed.
        substituted_now = before;

        return true;
    }

    void Layout::place_line(std::size_t page, const Wrapped& text, std::size_t index,
                            const std::string& field, const Box& cell, Unit baseline_y,
                            Align align)
    {
        const std::vector<Glyph>& line = text.lines.at(index);
        PlacedRun                 run;
        Unit                      x = cell.x0;

        if (align == Align::Right)
        {
            x = cell.x1 - line_width(line);
        }
        else if (align == Align::Centre)
        {
            x = cell.x0 + ((cell.x1 - cell.x0 - line_width(line)) / 2);
        }

        draw_line(page, line, x, baseline_y);

        run.page  = page;
        run.box   = line_box(line, x, baseline_y);
        run.cell  = cell;
        run.field = field;
        run.own   = text.own;

        for (const Glyph& glyph : line)
        {
            run.text += utf8(glyph.code_point);

            if (glyph.substituted && (page < substitutions.size()))
            {
                substitutions[page] = true;
            }
        }

        registry.push_back(run);
    }

    void Layout::hatch(std::size_t page, const Box& cell)
    {
        document.page(page).hatch(cell.x0, cell.y0, cell.x1 - cell.x0, cell.y1 - cell.y0,
                                  (mm10(14) * 14142) / 10000, hatch_width, palette::muted);
    }

    bool Layout::chip(std::size_t page, Unit x, Unit baseline_y, Unit max_width,
                      const std::string& text, Origin origin, ChipKind kind, Colour stroke,
                      const std::string& field, Unit& width, std::string& problem)
    {
        const Unit padding = mm10(20);
        Style      style;
        Unit       text_width = 0;
        uint32_t   lines      = 0U;

        style.face     = FaceRole::BodyBold;
        style.size     = 6500;
        style.tracking = 60;
        style.colour   = (kind == ChipKind::Reversed)     ? palette::paper
                         : (kind == ChipKind::Provenance) ? palette::muted
                                                          : palette::ink;

        if (kind == ChipKind::Provenance)
        {
            style.face = FaceRole::BodySemiBold;
        }

        const std::vector<Span> spans = { Span{ style, text, origin } };

        if (!measure(spans, field, text_width, problem))
        {
            return false;
        }

        width = std::min(text_width + (2 * padding), max_width);

        const Box rect = { x, baseline_y - 3500, x + width, baseline_y + 8500 };

        if (kind == ChipKind::Reversed)
        {
            document.page(page).fill_rect(rect.x0, rect.y0, width, rect.y1 - rect.y0,
                                          palette::ink);
        }
        else
        {
            document.page(page).stroke_rect(rect.x0, rect.y0, width, rect.y1 - rect.y0, rule,
                                            (kind == ChipKind::Dashed)       ? palette::ink
                                            : (kind == ChipKind::Provenance) ? palette::muted
                                                                             : stroke,
                                            (kind == ChipKind::Dashed) ? dash_on : 0,
                                            (kind == ChipKind::Dashed) ? dash_off : 0);
        }

        return place(page, spans, field,
                     Box{ rect.x0 + padding, rect.y0, rect.x1 - padding, rect.y1 }, baseline_y,
                     line_pitch, 1U, Align::Left, lines, problem);
    }

    bool Layout::category_mark(std::size_t page, Unit x, Unit baseline_y,
                               const std::string& category, const std::string& field,
                               std::string& problem)
    {
        const Unit   side   = 9 * pdf::point;
        const Box    square = { x, baseline_y - 1200, x + side, baseline_y - 1200 + side };
        const Colour hue    = category_colour(category);
        Style        style;
        uint32_t     lines = 0U;

        style.face   = FaceRole::BodyBold;
        style.size   = 6500;
        style.colour = hue;

        document.page(page).stroke_rect(square.x0, square.y0, side, side, rule, hue,
                                        (category == "Disapplied") ? 1500 : 0,
                                        (category == "Disapplied") ? 1000 : 0);

        return place(page, { Span{ style, category.substr(0U, 1U), Origin::Own } }, field,
                     square, baseline_y + 900, line_pitch, 1U, Align::Centre, lines, problem);
    }

    bool Layout::hatch_field(std::size_t page, const Box& cell, const std::string& label,
                             const std::string& field, std::string& problem)
    {
        Style    style;
        Unit     width = 0;
        uint32_t lines = 0U;

        style.size   = 7 * pdf::point;
        style.colour = palette::muted;

        const std::vector<Span> spans = { Span{ style, label, Origin::Own } };

        if (!measure(spans, field, width, problem))
        {
            return false;
        }

        // 45 degrees, 0.3 pt, 1.4 mm apart measured across the lines -- which is
        // 1.4 mm times the square root of two along the x axis.
        document.page(page).hatch(cell.x0, cell.y0, cell.x1 - cell.x0, cell.y1 - cell.y0,
                                  (mm10(14) * 14142) / 10000, hatch_width, palette::muted);

        const Unit label_x  = cell.x0 + 1500;
        const Unit label_y  = cell.y0 + ((cell.y1 - cell.y0) / 2) - 2000;
        const Unit label_x1 = std::min(label_x + width + 1500, cell.x1);

        // The label sits on paper, so that the hatch does not cross the words.
        document.page(page).fill_rect(label_x - 1000, label_y - 2200, label_x1 - label_x + 1000,
                                      8600, palette::paper);

        return place(page, spans, field, cell, label_y, line_pitch, 1U, Align::Left, lines,
                     problem);
    }

    void Layout::register_run(const PlacedRun& run)
    {
        registry.push_back(run);
    }

    const std::vector<PlacedRun>& Layout::runs() const
    {
        return registry;
    }

    bool Layout::substituted(std::size_t page) const
    {
        return (page < substitutions.size()) && substitutions[page];
    }

    bool Layout::check_layout(std::string& problem) const
    {
        std::size_t      i     = 0U;
        std::size_t      k     = 0U;
        const PlacedRun* run   = nullptr;
        const PlacedRun* other = nullptr;

        // Runs meet only on one page, so each run is compared with the runs placed
        // on its own page and no others: a document of a few thousand runs is
        // checked in the time one page used to take.
        std::vector<std::vector<std::size_t>> by_page;

        for (i = 0U; i < registry.size(); ++i)
        {
            if (registry[i].page >= by_page.size())
            {
                by_page.resize(registry[i].page + 1U);
            }

            by_page[registry[i].page].push_back(i);
        }

        for (i = 0U; i < registry.size(); ++i)
        {
            run = &registry[i];

            /* ENVY_AST'S OWN WORDING IS NEVER CUT SHORT. place() ends any run that
               does not fit in an ellipsis, which is right for a customer's text
               and a defect in ours: the verdict sentence carries the exit code
               last, so an incomplete run with a long list of reasons would lose
               exactly the clause the document exists to state. This rule holds
               over every real model, so a run that breaks it is exit 3 and not a page. */
            if (run->own && run->truncated)
            {
                problem = "on page " + std::to_string(run->page + 1U) + ", the text of " +
                          run->field + " is envy-ast's own wording and does not fit: '" +
                          run->text + "'";
                return false;
            }

            if ((run->box.x0 < run->cell.x0) || (run->box.x1 > run->cell.x1) ||
                (run->box.y0 < run->cell.y0) || (run->box.y1 > run->cell.y1))
            {
                problem = "on page " + std::to_string(run->page + 1U) + ", the text of " +
                          run->field + " runs outside its cell: '" + run->text + "'";
                return false;
            }
        }

        for (const std::vector<std::size_t>& page_runs : by_page)
        {
            for (i = 0U; i < page_runs.size(); ++i)
            {
                run = &registry[page_runs[i]];

                for (k = i + 1U; k < page_runs.size(); ++k)
                {
                    other = &registry[page_runs[k]];

                    if ((run->box.x0 < other->box.x1) && (other->box.x0 < run->box.x1) &&
                        (run->box.y0 < other->box.y1) && (other->box.y0 < run->box.y1))
                    {
                        problem = "on page " + std::to_string(run->page + 1U) +
                                  ", the text of " + run->field + " ('" + run->text +
                                  "') overlaps the text of " + other->field + " ('" +
                                  other->text + "')";
                        return false;
                    }
                }
            }
        }

        return true;
    }

} // namespace envy_ast::layout
