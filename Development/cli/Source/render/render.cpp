/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: render.cpp
* Description: The evidence document: page 1 -- identification, the verdict band
*              and Statement 1 -- Statements 2 and 3, where each part is found
*              and the sign-off, Schedules A to E, an appendix per standard
*              read, and the furniture every page carries.
*
* ------------------------------------------------------------------------------
* Change history:
* Date        | Author             | Description            | Issue, PR |
* 29.11.2026    Iaroslav Zaikin      Draft
* 05.12.2026    Iaroslav Zaikin      State MISRA C:2025's
*                                    published size beside
*                                    the catalog's
* 05.12.2026    Iaroslav Zaikin      Product renamed to
*                                    envy-ast
********************************************************************************
*/

#include "render.hpp"

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <layout/layout.hpp>
#include <pdf/pdf.hpp>
#include <version/version.hpp>

namespace envy_ast
{
    namespace
    {
        using layout::Align;
        using layout::Box;
        using layout::ChipKind;
        using layout::FaceRole;
        using layout::Layout;
        using layout::Origin;
        using layout::Span;
        using layout::Style;
        using layout::Wrapped;
        using pdf::Unit;

        namespace palette = layout::palette;

        Style style(FaceRole face, Unit size, pdf::Colour colour = palette::ink,
                    int32_t tracking = 0)
        {
            Style out;

            out.face     = face;
            out.size     = size;
            out.colour   = colour;
            out.tracking = tracking;

            return out;
        }

        const Style title_style     = style(FaceRole::Title, 22000, palette::ink, -10);
        const Style section_style   = style(FaceRole::Title, 12000);
        const Style label_style     = style(FaceRole::BodySemiBold, 7000, palette::muted, 80);
        const Style value_style     = style(FaceRole::Body, 9000);
        const Style value_muted     = style(FaceRole::Body, 9000, palette::muted);
        const Style value_mono      = style(FaceRole::Mono, 9000);
        const Style subtitle_style  = style(FaceRole::Body, 9000, palette::muted);
        const Style body_semibold   = style(FaceRole::BodySemiBold, 9000);
        const Style body_bold       = style(FaceRole::BodyBold, 9000);
        const Style verdict_style   = style(FaceRole::BodySemiBold, 11000);
        const Style verdict_mono    = style(FaceRole::MonoSemiBold, 11000);
        const Style figure_style    = style(FaceRole::Mono, 9000);
        const Style figure_muted    = style(FaceRole::Mono, 9000, palette::muted);
        const Style figure_semibold = style(FaceRole::MonoSemiBold, 9000);
        const Style figure_bold     = style(FaceRole::MonoBold, 9000);
        const Style figure_paper    = style(FaceRole::MonoBold, 9000, palette::paper);
        const Style note_style      = style(FaceRole::Mono, 7500, palette::muted);
        const Style memo_style      = style(FaceRole::BodyItalic, 8500);
        const Style small_style     = style(FaceRole::Body, 7000, palette::muted);
        const Style disclaimer      = style(FaceRole::Body, 7500, palette::muted);
        const Style header_style    = style(FaceRole::Body, 7000, palette::muted);
        const Style footer_mono     = style(FaceRole::Mono, 6500, palette::muted);
        const Style footer_body     = style(FaceRole::Body, 6500, palette::muted);

        // The roles of the pages after the first.
        const Style token_style     = style(FaceRole::MonoBold, 11000);
        const Style reference_style = style(FaceRole::MonoSemiBold, 9000);
        const Style group_style     = style(FaceRole::BodySemiBold, 9000);
        const Style count_style     = style(FaceRole::Mono, 9000, palette::muted);
        const Style section_note    = style(FaceRole::Body, 8000, palette::muted);
        const Style inherited_style = style(FaceRole::Body, 7500, palette::muted);
        const Style location_style  = style(FaceRole::Mono, 7500);
        const Style location_bold   = style(FaceRole::MonoSemiBold, 7500);
        const Style location_muted  = style(FaceRole::Mono, 7500, palette::muted);
        const Style source_style    = style(FaceRole::Mono, 7000);
        const Style cell_style      = style(FaceRole::Body, 7500);
        const Style cell_muted      = style(FaceRole::Body, 7500, palette::muted);
        const Style cell_italic     = style(FaceRole::BodyItalic, 7500, palette::muted);
        const Style cell_semibold   = style(FaceRole::BodySemiBold, 7500);
        const Style plate_bold      = style(FaceRole::BodySemiBold, 8000);
        const Style plate_style     = style(FaceRole::Body, 8000);
        const Style digest_style    = style(FaceRole::Mono, 7000);
        const Style ref_style       = style(FaceRole::MonoSemiBold, 7000);
        const Style row_muted       = style(FaceRole::Body, 7000, palette::muted);
        const Style row_ink         = style(FaceRole::Body, 7000);
        const Style row_level       = style(FaceRole::BodySemiBold, 7000);
        const Style row_mono        = style(FaceRole::Mono, 7000);
        const Style row_mono_muted  = style(FaceRole::Mono, 7000, palette::muted);
        const Style row_mono_small  = style(FaceRole::Mono, 6500);
        const Style superscript     = style(FaceRole::BodyBold, 6500, palette::muted);

        // The separator between items: a no-break space before the middle dot, so
        // that a wrapped line never starts with one.
        const std::string separator = "\xC2\xA0\xC2\xB7 ";
        const std::string nbsp      = "\xC2\xA0";
        const std::string en_dash   = "\xE2\x80\x93";
        const std::string em_dash   = "\xE2\x80\x94";
        const std::string arrow     = "\xE2\x86\x92";
        const std::string ellipsis  = "\xE2\x80\xA6";
        const std::string middle    = "\xC2\xB7";

        // The guidelines a standard publishes that its catalog does not hold, said in a
        // sentence, or nothing when it holds them all (published_scope). Wherever the
        // document counts a standard's guidelines it counts the catalog's, and a reader
        // who took that count for the standard's would take 11 MISRA C:2025 directives
        // for checked, or for compliant.
        std::string uncatalogued_note(const StandardEvidence& standard)
        {
            if (standard.uncatalogued.empty())
            {
                return std::string();
            }

            std::string listed;

            for (const std::string& reference : standard.uncatalogued)
            {
                listed += (listed.empty() ? "" : ", ") + reference;
            }

            return " " + standard.name + " publishes " + layout::figure(standard.published) +
                   "; the other " +
                   layout::figure(static_cast<int64_t>(standard.uncatalogued.size())) + ", " +
                   listed + ", are not catalogued " + em_dash +
                   " process or documentation directives, or ones that need whole-program "
                   "value, taint or concurrency analysis " +
                   em_dash +
                   " and nothing here answers them: the project does, by its own "
                   "process.";
        }

        // The last baseline content may use. 58 stays blank; on page 1, 59 carries
        // the substitution note and 60-61 the disclaimer; on every other page 59-60
        // carry a legend where the page draws marks that need one, and 61 the note.
        constexpr uint32_t content_limit = 57U;

        // A record block taller than this splits across pages; one no taller moves
        // whole to the next page (the design's rule, Components 8).
        constexpr uint32_t half_page = 28U;

        // At most this many locations a proposal alone covers are printed per
        // record; the JSON lists every one (the user's decision 4).
        constexpr std::size_t proposal_cap = 50U;

        /*
         *   What a page's legend explains: nothing, the marks and glyphs of
         *   Schedule D, or those and the appendix's heading tally.
         */
        enum class Legend : uint8_t
        {
            None,
            Glyphs,
            Appendix
        };

        Span own(const Style& s, const std::string& text)
        {
            return Span{ s, text, Origin::Own };
        }

        Span customer(const Style& s, const std::string& text)
        {
            return Span{ s, text, Origin::Customer };
        }

        std::string plural(uint64_t count, const std::string& one, const std::string& many)
        {
            return layout::figure(static_cast<int64_t>(count)) + " " +
                   ((count == 1U) ? one : many);
        }

        // A category cell: nil as an en dash, a signed change with its sign.
        std::string cell_figure(int64_t value, bool sign)
        {
            return (value == 0) ? layout::utf8(0x2013U) : layout::figure(value, sign);
        }

        std::string ascii_upper(const std::string& text)
        {
            std::string out = text;

            for (char& c : out)
            {
                if ((c >= 'a') && (c <= 'z'))
                {
                    c = static_cast<char>(c - 'a' + 'A');
                }
            }

            return out;
        }

        const GuidelineStatus* find_guideline(const StandardEvidence& standard,
                                              const std::string&      rule_id)
        {
            for (const GuidelineStatus& status : standard.guidelines)
            {
                if (status.rule_id == rule_id)
                {
                    return &status;
                }
            }

            return nullptr;
        }

        // How a document is named on the page: a shipped plan by its file name.
        std::string document_name(const std::string& document)
        {
            if (!is_shipped_document(document))
            {
                return document;
            }

            const std::string name = document.substr(8U);

            if ((name.size() > 5U) && (name.compare(name.size() - 5U, 5U, ".json") == 0))
            {
                return name;
            }

            return name + ".json";
        }

        // A guideline's number without the word "Rule": "21.3", "Dir 4.6".
        std::string short_guideline(const std::string& guideline)
        {
            return (guideline.rfind("Rule ", 0U) == 0U) ? guideline.substr(5U) : guideline;
        }

        // A shipped plan's rationale begins by naming the standard it concerns
        // ("MISRA C. ..."), which the page says already. Applied to envy-ast's own
        // wording only: a project's rationale is printed exactly as it is recorded.
        std::string without_standard(const std::string& text)
        {
            for (const char* prefix : { "MISRA C++. ", "MISRA C. " })
            {
                if (text.rfind(prefix, 0U) == 0U)
                {
                    return text.substr(std::string(prefix).size());
                }
            }

            return text;
        }

        // Schedule D's seven groups, in the order an assessor acts on them.
        const std::vector<std::string>& exception_group(const ExceptionGroups& groups,
                                                        std::size_t            g)
        {
            switch (g)
            {
            case 0U:
                return groups.unchecked_mandatory_required;
            case 1U:
                return groups.mandatory_violations;
            case 2U:
                return groups.required_violations;
            case 3U:
                return groups.advisory_violations;
            case 4U:
                return groups.deviations;
            case 5U:
                return groups.disapplied;
            default:
                return groups.unchecked_advisory;
            }
        }

        std::string level_or_unchecked(GuidelineLevel level)
        {
            return (level == GuidelineLevel::NotChecked) ? std::string("not checked")
                                                         : std::string(level_word(level));
        }

        /*
         *   A row of a flowing block: how many baselines it takes, and what it draws
         *   given the first of them.
         */
        struct BlockRow
        {
            uint32_t                      height = 1U;
            std::function<bool(uint32_t)> draw;
        };

        /*
         *   A block that may run onto the next page.
         */
        struct Block
        {
            std::vector<BlockRow> rows;
            bool                  framed = false; // the record block's outline
            bool                  dashed = false; // not in force
            std::string           continued;      // said atop a continuation
            std::size_t           head = 1U;      // rows never left alone at a page's foot
            std::size_t           tail = 0U;      // rows at the end kept together
        };

        struct PendingLink
        {
            std::size_t page = 0U;
            Box         box;
            std::string destination;
            std::string field; // the field of the runs it covers, for the trace
        };

        /*
         *   A mark in a legend line.
         */
        enum class Key : uint8_t
        {
            Marks,    // the four category marks
            Disc,     // a method glyph
            Hatch,    // the hatch
            Reversed, // a reversed figure
            Dot,      // the not-permitted dot
            Solid,    // a solid outline
            Dashed,   // a dashed outline
            Text      // text alone
        };

        struct LegendItem
        {
            Key         key    = Key::Text;
            Method      method = Method::Full;
            std::string symbol; // the text a Reversed or Dot key draws
            std::string text;
        };

        /*
         *   The composition: one object, because every block reads the page it is
         *   on and the last baseline used, and writes both.
         */
        class Composer
        {
        public:
            Composer(const EvidencePdfInputs& inputs_in, Layout& layout_in,
                     pdf::Document& document_in, std::size_t expected_pages_in,
                     std::string& problem_in)
                : inputs(inputs_in), evidence(*inputs_in.evidence), lay(layout_in),
                  document(document_in), problem(problem_in), expected_pages(expected_pages_in)
            {
            }

            bool compose();

            /**
             * @brief  Every link the document carries, once compose() succeeded.
             * @return The links, each to a destination the document defines.
             */
            const std::vector<PendingLink>& links() const
            {
                return pending;
            }

        private:
            // ---- primitives ------------------------------------------------------
            Box  cell_for(Unit x0, Unit x1, uint32_t first, uint32_t lines, Unit size) const;
            bool text(const std::vector<Span>& spans, const std::string& field, Unit x0,
                      Unit x1, uint32_t first, uint32_t max_lines, Align align,
                      uint32_t& lines);
            bool text_in_columns(const std::vector<Span>& spans, const std::string& field,
                                 uint32_t column, uint32_t count, uint32_t first,
                                 uint32_t max_lines, Align align, uint32_t& lines);
            bool text_or_measure(bool measure, const std::vector<Span>& spans,
                                 const std::string& field, Unit x0, Unit x1, uint32_t first,
                                 uint32_t max_lines, Align align, uint32_t& lines);
            bool wrap(const std::vector<Span>& spans, const std::string& field, Unit width,
                      Wrapped& out);
            void line_of(const Wrapped& text, std::size_t index, const std::string& field,
                         Unit x0, Unit x1, uint32_t at, Align align);
            bool paragraph(const std::vector<Span>& spans, const std::string& field, Unit x0,
                           Unit x1, uint32_t first, uint32_t& lines);
            bool absent(const std::string& field, Unit x0, Unit x1, uint32_t at,
                        const std::string& label);
            void rule(uint32_t at, Unit weight, pdf::Colour colour);
            void rule_above(Unit x0, Unit x1, uint32_t at, Unit weight, pdf::Colour colour);
            void new_page(const std::string& section, Legend legend = Legend::None);
            void link_last(std::size_t runs, const std::string& destination);
            void glyph(Unit x, uint32_t at, Method method);
            bool mark(Unit x, uint32_t at, const std::string& category,
                      const std::string& published, const std::string& field);
            bool reversed_figure(const std::string& value, Unit x1, uint32_t at,
                                 const std::string& field);
            bool legend_line(const std::vector<LegendItem>& items, Unit x0, Unit x1,
                             uint32_t at, uint32_t max_lines, uint32_t& lines);
            bool signature(Unit x0, Unit x1, uint32_t at, const std::string& field);

            // ---- flow ------------------------------------------------------------
            bool        heading(const std::string& title, const std::string& destination,
                                const std::string& outline, uint32_t keep,
                                const std::string& section = std::string());
            bool        group_heading(const std::string& title, const std::string& count,
                                      const std::string& destination, uint32_t keep,
                                      const std::string& section = std::string());
            std::string continuation() const;
            bool place_block(const Block& block, const std::string& section, Legend legend);
            void frame(const Block& block, uint32_t first, uint32_t last, bool closed);
            bool table(const std::function<bool(uint32_t)>& header,
                       const std::vector<BlockRow>& rows, const std::string& section,
                       const std::string& continued, Legend legend);
            std::string position(const std::string& token) const;
            std::string token_text(const std::string& token) const;
            std::string note_destination(const std::string& note) const;

            // ---- page 1 ----------------------------------------------------------
            bool identification();
            bool grid_cell(uint32_t column, uint32_t top, const std::string& label,
                           uint32_t& lines);
            bool verdict();
            bool statement(const StandardEvidence& standard, const std::string& number);
            bool statement_head(const std::string& title, const std::string& destination);
            bool figure_head(uint32_t at, const char* const labels[4],
                             const pdf::Colour bars[4], const bool dashed[4]);
            bool statement_row(const std::string& field, const std::vector<Span>& label,
                               const std::string& note, const std::string figures[4],
                               const Style& figures_style, const std::string& before);

            // ---- page 2 ----------------------------------------------------------
            bool statement_two();
            bool statement_three(const StandardEvidence& standard, const std::string& number);
            bool where_found();
            bool sign_off();

            // ---- the schedules ---------------------------------------------------
            bool     schedule_a();
            bool     schedule_b();
            bool     record_block(const RecordEvidence& record);
            bool     record_header(const RecordEvidence& record, Unit x0, Unit x1, uint32_t at,
                                   const std::string& field);
            bool     unmatched_table(const std::vector<const RecordEvidence*>& records);
            bool     schedule_c();
            BlockRow traced_row(const TracedFinding& finding, const std::string& ref,
                                bool mandatory);
            bool     schedule_d();
            BlockRow exception_row(const StandardEvidence& standard,
                                   const GuidelineStatus&  status);
            std::vector<std::string> references(const StandardEvidence& standard,
                                                const GuidelineStatus&  status) const;
            bool     tokens(const std::vector<std::string>& refs, Unit x0, Unit x1, uint32_t at,
                            const Style& s, const std::string& field, uint32_t& lines);
            uint32_t token_lines(const std::vector<std::string>& refs, Unit width,
                                 const Style& s);
            bool     schedule_e();
            bool     tool_and_digests();
            bool     scope_part(Unit x0, Unit x1, uint32_t at, uint32_t& used, bool measure);
            bool     method_part(Unit x0, Unit x1, uint32_t at, uint32_t& used, bool measure);
            bool     validation_part(Unit x0, Unit x1, uint32_t at, uint32_t& used);
            bool     absence_part(Unit x0, Unit x1, uint32_t at, uint32_t& used);
            bool     appendix(const StandardEvidence& standard, uint32_t number);
            bool appendix_row(const StandardEvidence& standard, const GuidelineStatus& status,
                              Unit x0, uint32_t at, uint32_t index);
            bool furniture();
            std::vector<LegendItem> legend_items(Legend legend) const;

        private:
            const EvidencePdfInputs&                     inputs;
            const ComplianceEvidence&                    evidence;
            Layout&                                      lay;
            pdf::Document&                               document;
            std::string&                                 problem;
            std::size_t                                  expected_pages = 0U;
            std::size_t                                  page           = 0U;
            uint32_t                                     line = 0U; // the last baseline used
            std::vector<std::string>                     sections;
            std::vector<Legend>                          legends;
            std::vector<PendingLink>                     pending;
            std::vector<std::size_t>                     order; // records, in Schedule B order
            std::map<std::string, std::size_t>           positions; // a record's B.n, by token
            std::map<std::string, const RecordEvidence*> by_token;
            std::set<std::size_t>                        c2_printed; // traced, printed in C.2

            // Whether E.4 ran onto a page after the one it began on, and the last baseline
            // it used there (scope_part).
            bool     scope_continued = false;
            uint32_t scope_end       = 0U;
        };

        // ================================================================== primitives

        Box Composer::cell_for(Unit x0, Unit x1, uint32_t first, uint32_t lines,
                               Unit size) const
        {
            return Box{ x0, Layout::baseline(first + lines - 1U) - ((size * 32) / 100), x1,
                        Layout::baseline(first) + ((size * 105) / 100) };
        }

        bool Composer::text(const std::vector<Span>& spans, const std::string& field, Unit x0,
                            Unit x1, uint32_t first, uint32_t max_lines, Align align,
                            uint32_t& lines)
        {
            Unit size = 0;

            for (const Span& span : spans)
            {
                size = std::max(size, span.style.size);
            }

            // The cell: the width given, and the height of the lines reserved.
            return lay.place(page, spans, field, cell_for(x0, x1, first, max_lines, size),
                             Layout::baseline(first), Layout::line_pitch, max_lines, align,
                             lines, problem);
        }

        bool Composer::text_in_columns(const std::vector<Span>& spans, const std::string& field,
                                       uint32_t column, uint32_t count, uint32_t first,
                                       uint32_t max_lines, Align align, uint32_t& lines)
        {
            const Unit x0 = Layout::column_x(column);

            return text(spans, field, x0, x0 + Layout::columns_width(count), first, max_lines,
                        align, lines);
        }

        // A cell placed, or only measured: the lines it takes, as placing it would lay
        // them out -- wrapped at the cell's width, and at most max_lines -- with nothing
        // drawn and nothing registered. A block taller than the space a page has left is
        // moved to the next page before any of it is placed, which needs its height first.
        bool Composer::text_or_measure(bool measure, const std::vector<Span>& spans,
                                       const std::string& field, Unit x0, Unit x1,
                                       uint32_t first, uint32_t max_lines, Align align,
                                       uint32_t& lines)
        {
            Wrapped wrapped;

            if (!measure)
            {
                return text(spans, field, x0, x1, first, max_lines, align, lines);
            }

            if (!wrap(spans, field, x1 - x0, wrapped))
            {
                return false;
            }

            lines =
                std::min(std::max(max_lines, 1U), static_cast<uint32_t>(wrapped.lines.size()));

            return true;
        }

        bool Composer::wrap(const std::vector<Span>& spans, const std::string& field,
                            Unit width, Wrapped& out)
        {
            return lay.wrap(spans, field, width, out, problem);
        }

        void Composer::line_of(const Wrapped& wrapped, std::size_t index,
                               const std::string& field, Unit x0, Unit x1, uint32_t at,
                               Align align)
        {
            Unit size = 1000;

            for (const layout::Glyph& glyph : wrapped.lines[index])
            {
                size = std::max(size, glyph.size);
            }

            lay.place_line(page, wrapped, index, field, cell_for(x0, x1, at, 1U, size),
                           Layout::baseline(at), align);
        }

        bool Composer::paragraph(const std::vector<Span>& spans, const std::string& field,
                                 Unit x0, Unit x1, uint32_t first, uint32_t& lines)
        {
            Wrapped     wrapped;
            std::size_t i = 0U;

            lines = 0U;

            if (!wrap(spans, field, x1 - x0, wrapped))
            {
                return false;
            }

            for (i = 0U; i < wrapped.lines.size(); ++i)
            {
                line_of(wrapped, i, field, x0, x1, first + static_cast<uint32_t>(i),
                        Align::Left);
            }

            lines = static_cast<uint32_t>(wrapped.lines.size());

            return true;
        }

        bool Composer::absent(const std::string& field, Unit x0, Unit x1, uint32_t at,
                              const std::string& label)
        {
            const Box cell = { x0, Layout::baseline(at) - 3000, x1,
                               Layout::baseline(at) + 9000 };

            return lay.hatch_field(page, cell, label, field, problem);
        }

        void Composer::rule(uint32_t at, Unit weight, pdf::Colour colour)
        {
            lay.canvas(page).line(Layout::text_left(), Layout::baseline(at) + 3000,
                                  Layout::text_right(), Layout::baseline(at) + 3000, weight,
                                  colour);
        }

        void Composer::rule_above(Unit x0, Unit x1, uint32_t at, Unit weight,
                                  pdf::Colour colour)
        {
            // Between a line's ascent and the descent of the line above it: 8.4 pt
            // above the baseline clears both at every size up to 9 pt.
            lay.canvas(page).line(x0, Layout::baseline(at) + 8400, x1,
                                  Layout::baseline(at) + 8400, weight, colour);
        }

        void Composer::new_page(const std::string& section, Legend legend)
        {
            page = lay.add_page();
            line = 0U;
            sections.push_back(section);
            legends.push_back(legend);
        }

        void Composer::link_last(std::size_t runs, const std::string& destination)
        {
            const std::vector<layout::PlacedRun>& all = lay.runs();
            std::size_t                           i   = 0U;
            Box                                   box;

            if ((runs == 0U) || destination.empty() || (runs > all.size()))
            {
                return;
            }

            box = all[all.size() - runs].box;

            for (i = all.size() - runs; i < all.size(); ++i)
            {
                box.x0 = std::min(box.x0, all[i].box.x0);
                box.y0 = std::min(box.y0, all[i].box.y0);
                box.x1 = std::max(box.x1, all[i].box.x1);
                box.y1 = std::max(box.y1, all[i].box.y1);
            }

            pending.push_back(
                PendingLink{ all.back().page, box, destination, all.back().field });
        }

        void Composer::glyph(Unit x, uint32_t at, Method method)
        {
            // 2.2 mm across, centred on the x-height of the line it sits on.
            const Unit    radius = 2800;
            pdf::DiscFill fill   = pdf::DiscFill::Full;

            switch (method)
            {
            case Method::DecidablePart:
                fill = pdf::DiscFill::LeftHalf;
                break;
            case Method::NotStated:
                fill = pdf::DiscFill::Centre;
                break;
            case Method::NotChecked:
                fill = pdf::DiscFill::Open;
                break;
            case Method::Full:
            default:
                fill = pdf::DiscFill::Full;
                break;
            }

            lay.canvas(page).disc(x + radius + 300, Layout::baseline(at) + 2600, radius, 600,
                                  palette::ink, fill);
        }

        bool Composer::mark(Unit x, uint32_t at, const std::string& category,
                            const std::string& published, const std::string& field)
        {
            uint32_t lines = 0U;

            if (category.empty())
            {
                return true;
            }

            if (!lay.category_mark(page, x, Layout::baseline(at), category, field, problem))
            {
                return false;
            }

            // The category the standard publishes, where the plan moved it: a small
            // letter beside the mark (the design's Component 1).
            if (published.empty() || (published == category))
            {
                return true;
            }

            return lay.place(page, { own(superscript, published.substr(0U, 1U)) },
                             field + " published",
                             Box{ x + 10000, Layout::baseline(at) - 800, x + 16000,
                                  Layout::baseline(at) + 9400 },
                             Layout::baseline(at) + 2600, Layout::line_pitch, 1U, Align::Left,
                             lines, problem);
        }

        bool Composer::reversed_figure(const std::string& value, Unit x1, uint32_t at,
                                       const std::string& field)
        {
            Unit     width = 0;
            uint32_t lines = 0U;

            if (!lay.measure({ own(figure_paper, value) }, field, width, problem))
            {
                return false;
            }

            lay.canvas(page).fill_rect(x1 - width - 4000, Layout::baseline(at) - 3000,
                                       width + 4000, 12000, palette::ink);

            return text({ own(figure_paper, value) }, field, x1 - width - 2000, x1 - 2000, at,
                        1U, Align::Right, lines);
        }

        bool Composer::signature(Unit x0, Unit x1, uint32_t at, const std::string& field)
        {
            uint32_t lines = 0U;

            // The raised tint means one thing: write here by hand. A line to sign on,
            // two baselines tall, and what it is for under it.
            lay.canvas(page).fill_rect(x0, Layout::baseline(at + 1U) - 3000, x1 - x0, 24000,
                                       palette::raised);
            lay.canvas(page).line(x0, Layout::baseline(at + 1U) - 3000, x1,
                                  Layout::baseline(at + 1U) - 3000, 500, palette::ink);

            return text({ own(label_style, "COUNTERSIGNED") }, field, x0, x1, at + 2U, 1U,
                        Align::Left, lines);
        }

        bool Composer::legend_line(const std::vector<LegendItem>& items, Unit x0, Unit x1,
                                   uint32_t at, uint32_t max_lines, uint32_t& lines)
        {
            Unit              x             = x0;
            Unit              symbol        = 0;
            Unit              width         = 0;
            uint32_t          row           = 0U;
            uint32_t          used          = 0U;
            uint32_t          line_at       = 0U;
            Unit              base          = 0;
            std::size_t       k             = 0U;
            const std::string categories[4] = { "Mandatory", "Required", "Advisory",
                                                "Disapplied" };

            lines = 1U;

            for (const LegendItem& item : items)
            {
                switch (item.key)
                {
                case Key::Marks:
                    symbol = 4 * 11000;
                    break;
                case Key::Disc:
                    symbol = 7000;
                    break;
                case Key::Hatch:
                case Key::Solid:
                case Key::Dashed:
                    symbol = 14000;
                    break;
                case Key::Reversed:
                case Key::Dot:
                    if (!lay.measure({ own(figure_style, item.symbol) }, "a legend", symbol,
                                     problem))
                    {
                        return false;
                    }

                    symbol += 4000;
                    break;
                case Key::Text:
                default:
                    symbol = 0;
                    break;
                }

                if (!lay.measure({ own(small_style, item.text) }, "a legend", width, problem))
                {
                    return false;
                }

                if ((x > x0) && ((x + symbol + 3000 + width) > x1))
                {
                    ++row;
                    x = x0;

                    if (row >= max_lines)
                    {
                        problem = "the legend does not fit its " + std::to_string(max_lines) +
                                  " line(s)";
                        return false;
                    }
                }

                base    = Layout::baseline(at + row);
                line_at = at + row;

                switch (item.key)
                {
                case Key::Marks:
                    for (k = 0U; k < 4U; ++k)
                    {
                        if (!lay.category_mark(page, x + (static_cast<Unit>(k) * 11000), base,
                                               categories[k], "a legend", problem))
                        {
                            return false;
                        }
                    }
                    break;
                case Key::Disc:
                    glyph(x, line_at, item.method);
                    break;
                case Key::Hatch:
                    lay.hatch(page, Box{ x, base - 1500, x + 12000, base + 7000 });
                    break;
                case Key::Solid:
                case Key::Dashed:
                    lay.canvas(page).stroke_rect(
                        x, base - 1500, 12000, 8500, Layout::rule, palette::ink,
                        (item.key == Key::Dashed) ? Layout::dash_on : 0,
                        (item.key == Key::Dashed) ? Layout::dash_off : 0);
                    break;
                case Key::Reversed:
                    if (!reversed_figure(item.symbol, x + symbol, line_at, "a legend"))
                    {
                        return false;
                    }
                    break;
                case Key::Dot:
                    if (!text({ own(figure_muted, item.symbol) }, "a legend", x, x + symbol,
                              line_at, 1U, Align::Left, used))
                    {
                        return false;
                    }
                    break;
                case Key::Text:
                default:
                    break;
                }

                x += symbol + ((symbol > 0) ? 3000 : 0);

                if (!text({ own(small_style, item.text) }, "a legend", x, x + width + 500,
                          line_at, 1U, Align::Left, used))
                {
                    return false;
                }

                x += width + 10000;
            }

            lines = row + 1U;

            return true;
        }

        // ================================================================== flow

        // What the page header says on a page a section continues onto.
        std::string Composer::continuation() const
        {
            const std::string  more = " (continued)";
            const std::string& now  = sections.back();

            if ((now.size() >= more.size()) &&
                (now.compare(now.size() - more.size(), more.size(), more) == 0))
            {
                return now;
            }

            return now + more;
        }

        // A heading that starts a page names its own section there; one that
        // names none continues the section it is in.
        bool Composer::heading(const std::string& title, const std::string& destination,
                               const std::string& outline, uint32_t keep,
                               const std::string& section)
        {
            uint32_t lines = 0U;
            uint32_t at    = (line == 0U) ? 2U : line + 3U;

            if ((line != 0U) && ((at + keep) > content_limit))
            {
                new_page(section.empty() ? continuation() : section, legends.back());
                at = 2U;
            }

            if (!destination.empty())
            {
                document.add_destination(destination, page, Layout::baseline(at) + 16000);

                if (!outline.empty())
                {
                    document.add_outline(outline, destination);
                }
            }

            if (!text_in_columns({ own(section_style, title) }, "a section title", 1U, 12U, at,
                                 1U, Align::Left, lines))
            {
                return false;
            }

            line = at;

            return true;
        }

        bool Composer::group_heading(const std::string& title, const std::string& count,
                                     const std::string& destination, uint32_t keep,
                                     const std::string& section)
        {
            uint32_t lines = 0U;
            uint32_t at    = (line == 0U) ? 2U : line + 2U;

            if ((line != 0U) && ((at + keep) > content_limit))
            {
                new_page(section.empty() ? continuation() : section, legends.back());
                at = 2U;
            }

            if (!destination.empty())
            {
                document.add_destination(destination, page, Layout::baseline(at) + 14000);
                document.add_outline(title, destination, 1U);
            }

            if (!text_in_columns({ own(group_style, title) }, "a group heading", 1U, 10U, at,
                                 1U, Align::Left, lines) ||
                (!count.empty() &&
                 !text_in_columns({ own(count_style, count) }, "a group heading's count", 11U,
                                  2U, at, 1U, Align::Right, lines)))
            {
                return false;
            }

            lay.canvas(page).line(Layout::text_left(), Layout::baseline(at) - 3600,
                                  Layout::text_right(), Layout::baseline(at) - 3600,
                                  Layout::rule, palette::ink);

            line = at;

            return true;
        }

        void Composer::frame(const Block& block, uint32_t first, uint32_t last, bool closed)
        {
            const Unit top = Layout::baseline(first) + 4000;
            const Unit bottom =
                closed ? (Layout::baseline(last) + 4000) : (Layout::baseline(last) - 4000);
            const Unit dash   = block.dashed ? Layout::dash_on : 0;
            const Unit gap    = block.dashed ? Layout::dash_off : 0;
            const Unit x0     = Layout::text_left();
            const Unit x1     = Layout::text_right();
            pdf::Page& canvas = lay.canvas(page);

            if (!block.framed)
            {
                return;
            }

            canvas.line(x0, top, x1, top, Layout::rule, palette::ink, dash, gap);
            canvas.line(x0, top, x0, bottom, Layout::rule, palette::ink, dash, gap);
            canvas.line(x1, top, x1, bottom, Layout::rule, palette::ink, dash, gap);

            if (closed)
            {
                canvas.line(x0, bottom, x1, bottom, Layout::rule, palette::ink, dash, gap);
            }
        }

        bool Composer::place_block(const Block& block, const std::string& section,
                                   Legend legend)
        {
            const std::size_t rows  = block.rows.size();
            uint32_t          total = 0U;
            uint32_t          head  = 0U;
            uint32_t          tail  = 0U;
            uint32_t          need  = 0U;
            uint32_t          first = 0U;
            uint32_t          lines = 0U;
            std::size_t       i     = 0U;

            for (i = 0U; i < rows; ++i)
            {
                total += block.rows[i].height;

                // The head, and the first row of the body with it: a head is never
                // left alone at the foot of a page.
                if (i <= block.head)
                {
                    head += block.rows[i].height;
                }

                if ((i + block.tail) >= rows)
                {
                    tail += block.rows[i].height;
                }
            }

            // Whole on this page; else whole on the next, unless it is taller than
            // half a page, which splits -- but never with only its head here.
            if ((line > 0U) && ((line + total) > content_limit) &&
                ((total <= half_page) || ((line + head) > content_limit)))
            {
                new_page(section, legend);
            }

            first = line + 1U;

            for (i = 0U; i < rows; ++i)
            {
                // The tail goes whole, and takes the last row of the body with it, so
                // that it never stands alone under a continuation caption.
                if ((block.tail > 0U) && ((i + block.tail + 1U) == rows) && (i > block.head))
                {
                    need = block.rows[i].height + tail;
                }
                else if ((block.tail > 0U) && ((i + block.tail) == rows))
                {
                    need = tail;
                }
                else
                {
                    need = block.rows[i].height;
                }

                if (((line + need) > content_limit) && (line >= first))
                {
                    frame(block, first, line, false);
                    new_page(section, legend);
                    first = line + 1U;

                    if (block.framed)
                    {
                        // A continuation opens with its own top edge and says whose
                        // block it is.
                        line += 1U;

                        if (!text({ own(inherited_style, block.continued) }, "a continuation",
                                  Layout::text_left() + Layout::mm10(40),
                                  Layout::text_right() - Layout::mm10(40), line + 1U, 1U,
                                  Align::Left, lines))
                        {
                            return false;
                        }

                        line += 1U;
                    }
                }

                if (!block.rows[i].draw(line + 1U))
                {
                    return false;
                }

                line += block.rows[i].height;
            }

            frame(block, first, line, true);

            return true;
        }

        bool Composer::table(const std::function<bool(uint32_t)>& header,
                             const std::vector<BlockRow>& rows, const std::string& section,
                             const std::string& continued, Legend legend)
        {
            bool        headed = false;
            uint32_t    need   = 0U;
            uint32_t    lines  = 0U;
            std::size_t i      = 0U;

            for (i = 0U; i < rows.size(); ++i)
            {
                need = rows[i].height + (headed ? 0U : 1U);

                if ((line + need) > content_limit)
                {
                    new_page(section, legend);
                    headed = false;

                    if (!continued.empty())
                    {
                        if (!text_in_columns({ own(group_style, continued) }, "a continuation",
                                             1U, 12U, 2U, 1U, Align::Left, lines))
                        {
                            return false;
                        }

                        line = 2U;
                    }
                }

                if (!headed)
                {
                    if (!header(line + 1U))
                    {
                        return false;
                    }

                    lay.canvas(page).line(
                        Layout::text_left(), Layout::baseline(line + 1U) - 3600,
                        Layout::text_right(), Layout::baseline(line + 1U) - 3600, Layout::rule,
                        palette::ink);
                    line += 1U;
                    headed = true;
                }

                if (!rows[i].draw(line + 1U))
                {
                    return false;
                }

                line += rows[i].height;
            }

            return true;
        }

        std::string Composer::position(const std::string& token) const
        {
            const std::map<std::string, std::size_t>::const_iterator found =
                positions.find(token);

            return (found == positions.end()) ? token : "B." + std::to_string(found->second);
        }

        // A record token as every cross-reference prints it: B.2 for an approved
        // record, (B.4) for a proposal, which excuses nothing.
        std::string Composer::token_text(const std::string& token) const
        {
            const std::map<std::string, const RecordEvidence*>::const_iterator found =
                by_token.find(token);

            if ((found != by_token.end()) && found->second->approved)
            {
                return position(token);
            }

            return "(" + position(token) + ")";
        }

        // Where a Note goes: a range "B.3-B.7" to its first record, a schedule
        // reference to the part it names.
        std::string Composer::note_destination(const std::string& note) const
        {
            const std::size_t dash = note.find(en_dash);
            std::string       out  = (dash == std::string::npos) ? note : note.substr(0U, dash);

            while (!out.empty() && ((out.front() == '(') || (out.front() == ' ')))
            {
                out.erase(0U, 1U);
            }

            while (!out.empty() && ((out.back() == ')') || (out.back() == ' ')))
            {
                out.pop_back();
            }

            return out;
        }

        bool Composer::grid_cell(uint32_t column, uint32_t top, const std::string& label,
                                 uint32_t& lines)
        {
            const Unit x0   = Layout::column_x(column);
            const Unit x1   = x0 + Layout::columns_width(3U) - 2000;
            uint32_t   used = 0U;
            Unit       chip = 0;

            lines = 1U;

            if (!text({ own(label_style, label) }, "identification: " + label, x0, x1, top, 1U,
                      Align::Left, used))
            {
                return false;
            }

            const std::string field = "identification: " + label;

            if (label == "PROJECT")
            {
                if (evidence.project_name.empty())
                {
                    return absent(field, x0, x1, top + 1U, "not stated");
                }

                return text({ customer(value_style, evidence.project_name) }, field, x0, x1,
                            top + 1U, 3U, Align::Left, lines);
            }

            if (label == "STANDARDS")
            {
                std::string names;

                for (const StandardEvidence& standard : evidence.standards)
                {
                    names += (names.empty() ? std::string() : separator) + standard.name;
                }

                return text({ own(value_style, names.empty() ? "none read" : names) }, field,
                            x0, x1, top + 1U, 3U, Align::Left, lines);
            }

            if (label == "PLAN CHAIN")
            {
                // One element a line (or two, when a name is long), each after the
                // first opened by an arrow: base plan, the project's plan, the
                // deviations file -- the order the analyser merges them in.
                const std::string nbsp = layout::utf8(0xA0U);
                std::vector<Span> spans;
                uint32_t          at = top + 1U;

                lines = 0U;

                if (evidence.plan_chain.empty())
                {
                    return text({ own(value_style, "no plan: the categories as published") },
                                field, x0, x1, at, 2U, Align::Left, lines);
                }

                for (const std::string& link : evidence.plan_chain)
                {
                    spans.clear();

                    if (at > top + 1U)
                    {
                        // Bound to the name it opens, so it never stands alone.
                        spans.push_back(own(value_style, layout::utf8(0x2192U) + nbsp));
                    }

                    if (link.rfind("shipped:", 0U) == 0U)
                    {
                        spans.push_back(
                            own(value_style, link.substr(8U) + ".json" + nbsp + "(shipped)"));
                    }
                    else
                    {
                        spans.push_back(customer(value_style, link));
                        spans.push_back(own(value_style, nbsp + "(project)"));
                    }

                    if (!text(spans, field, x0, x1, at, 2U, Align::Left, used))
                    {
                        return false;
                    }

                    at += used;
                    lines += used;
                }

                return true;
            }

            if (label == "ISSUE DATE")
            {
                return text({ own(value_style, format_dmy(inputs.issue_date)) }, field, x0, x1,
                            top + 1U, 1U, Align::Left, lines);
            }

            if (label == "REVISION")
            {
                if (evidence.revision.empty())
                {
                    return absent(field, x0, x1, top + 1U, "not stated");
                }

                return text({ customer(value_style, evidence.revision) }, field, x0, x1,
                            top + 1U, 2U, Align::Left, lines);
            }

            if (label == "TOOL")
            {
                // The version from the one place it is stated, the tool on one
                // line and its parser on the next.
                if (!text({ own(value_style, version::product() + " " + version::tool()) },
                          field, x0, x1, top + 1U, 1U, Align::Left, used) ||
                    !text({ own(value_style, "Clang/LLVM " + version::clang()) }, field, x0, x1,
                          top + 2U, 1U, Align::Left, used))
                {
                    return false;
                }

                lines = 2U;

                return true;
            }

            if (label == "SCOPE")
            {
                std::string scope = plural(evidence.scope.c_units, "C unit", "C units");

                if (evidence.scope.cpp_units > 0U)
                {
                    scope +=
                        separator + plural(evidence.scope.cpp_units, "C++ unit", "C++ units");
                }

                scope += separator + plural(evidence.scope.parse_failures, "parse failure",
                                            "parse failures");

                if (!evidence.scope.faulted_units.empty())
                {
                    scope += separator + plural(evidence.scope.faulted_units.size(),
                                                "faulted unit", "faulted units");
                }

                scope += separator +
                         layout::figure(static_cast<int64_t>(evidence.scope.excludes.size())) +
                         " excluded";

                return text({ own(value_style, scope) }, field, x0, x1, top + 1U, 3U,
                            Align::Left, lines);
            }

            // DOCUMENT: the ID, and the issue under it.
            if (!text({ own(value_mono, evidence.document_id) }, field, x0, x1, top + 1U, 1U,
                      Align::Left, used))
            {
                return false;
            }

            lines = 2U;

            if (inputs.issue == 0U)
            {
                return absent(field + " issue", x0, x1, top + 2U, "issue not stated");
            }

            return text({ own(value_style, "Issue " + std::to_string(inputs.issue)) }, field,
                        x0, x1, top + 2U, 1U, Align::Left, used);
        }

        bool Composer::identification()
        {
            uint32_t          lines = 0U;
            std::vector<Span> subtitle;
            std::string       names;

            document.add_destination("identification", page, Layout::baseline(0U));
            document.add_outline("Identification and verdict", "identification");

            if (!text_in_columns({ own(title_style, "Guideline compliance evidence") },
                                 "the title", 1U, 12U, 2U, 1U, Align::Left, lines))
            {
                return false;
            }

            // The subtitle: project, standards, plan. A customer's string is set in
            // the body face here, never in the title face, which has no Cyrillic.
            if (!evidence.project_name.empty())
            {
                subtitle.push_back(customer(subtitle_style, evidence.project_name));
                subtitle.push_back(own(subtitle_style, separator));
            }

            for (const StandardEvidence& standard : evidence.standards)
            {
                names += (names.empty() ? std::string() : separator) + standard.name;
            }

            subtitle.push_back(
                own(subtitle_style, (names.empty() ? "no standard read" : names) + separator));

            if (evidence.plan.empty())
            {
                subtitle.push_back(own(subtitle_style, "no plan"));
            }
            else
            {
                subtitle.push_back(own(subtitle_style, "plan "));
                subtitle.push_back(customer(subtitle_style, evidence.plan));
            }

            if (!text_in_columns(subtitle, "the subtitle", 1U, 12U, 4U, 2U, Align::Left, lines))
            {
                return false;
            }

            line = 3U + lines;

            // The identification grid: two rows of four cells, a label over a value.
            const char* const rows[2][4] = { { "PROJECT", "STANDARDS", "PLAN CHAIN",
                                               "ISSUE DATE" },
                                             { "REVISION", "TOOL", "SCOPE", "DOCUMENT" } };
            uint32_t          top        = line + 3U;
            uint32_t          tallest    = 0U;
            uint32_t          row        = 0U;
            uint32_t          cell       = 0U;

            for (row = 0U; row < 2U; ++row)
            {
                tallest = 1U;

                for (cell = 0U; cell < 4U; ++cell)
                {
                    if (!grid_cell(1U + (cell * 3U), top, rows[row][cell], lines))
                    {
                        return false;
                    }

                    tallest = std::max(tallest, lines);
                }

                top += 1U + tallest;
            }

            line = top - 1U;

            return true;
        }

        bool Composer::verdict()
        {
            const uint32_t band  = line + 2U; // the blank baseline the rule above is on
            uint32_t       left  = band + 1U;
            uint32_t       right = band + 1U;
            uint32_t       lines = 0U;
            Unit           width = 0;
            uint64_t       failing_mandatory = 0U;
            uint64_t       failing_required  = 0U;
            uint64_t       unchecked_mr      = 0U;
            uint64_t       unchecked_a       = 0U;
            bool           claimed           = !evidence.standards.empty();
            std::string    mandatory_names;
            std::size_t    named = 0U;
            std::size_t    more  = 0U;

            for (const StandardEvidence& standard : evidence.standards)
            {
                failing_mandatory += standard.statement.failing_mandatory;
                failing_required += standard.statement.failing_required;
                unchecked_mr += standard.exceptions.unchecked_mandatory_required.size();
                unchecked_a += standard.exceptions.unchecked_advisory.size();
                claimed = claimed && standard.claimed;

                for (const std::string& rule_id : standard.exceptions.mandatory_violations)
                {
                    if (named < 3U)
                    {
                        const GuidelineStatus* status = find_guideline(standard, rule_id);

                        mandatory_names += (named == 0U ? "" : ", ") +
                                           ((status != nullptr) ? status->guideline : rule_id);
                        ++named;
                    }
                    else
                    {
                        ++more;
                    }
                }
            }

            if (more > 0U)
            {
                mandatory_names += " and " + std::to_string(more) + " more";
            }

            rule(band, Layout::rule, palette::ink);

            // ---- the left: the tag, and one sentence with the exit code ----------
            //
            // Columns 1-6 and 7-12, where the design split the band 7 and 5: at the
            // specimen's 9 pt the design's own heading, "No compliance claim is
            // available from this run:", is two points wider than five columns, and
            // the blocker lines each took a line more than they need. The sentence
            // on the left fits six columns in two lines.
            const Unit        left_x0 = Layout::column_x(1U);
            const Unit        left_x1 = left_x0 + Layout::columns_width(6U);
            const std::string plan    = evidence.plan.empty()
                                            ? "THE PUBLISHED CATEGORIES"
                                            : "PLAN " + ascii_upper(evidence.plan);
            std::string       tag;
            ChipKind          kind   = ChipKind::Reversed;
            pdf::Colour       stroke = palette::ink;
            std::string       sentence;

            if (!evidence.complete)
            {
                tag = "RUN INCOMPLETE \xE2\x80\x94 NO VERDICT";
                sentence =
                    plural(evidence.scope.parse_failures, "unit", "units") +
                    " failed to parse" +
                    (evidence.scope.faulted_units.empty()
                         ? std::string()
                         : " and " +
                               plural(evidence.scope.faulted_units.size(), "unit", "units") +
                               " faulted") +
                    "; the figures are what was read, and give no verdict.";
            }
            else if (evidence.satisfies_plan)
            {
                tag      = "SATISFIES " + plan;
                kind     = ChipKind::Outlined;
                stroke   = palette::ok;
                sentence = "No finding fails the plan.";
            }
            else
            {
                tag      = "DOES NOT SATISFY " + plan;
                sentence = plural(failing_mandatory + failing_required, "finding", "findings") +
                           " must be fixed or covered by an approved record.";
            }

            if (!lay.chip(page, left_x0, Layout::baseline(left), left_x1 - left_x0, tag,
                          Origin::Customer, kind, stroke, "the verdict tag", width, problem))
            {
                return false;
            }

            const std::vector<Span> spans = {
                // No-break spaces hold "Analyser exit code N." together, so that the
                // code is never a line of its own.
                own(verdict_style, sentence + " Analyser" + layout::utf8(0xA0U) + "exit" +
                                       layout::utf8(0xA0U) + "code" + layout::utf8(0xA0U)),
                own(verdict_mono, std::to_string(evidence.exit_code)), own(verdict_style, ".")
            };
            const Box cell = { left_x0, Layout::baseline(left + 6U) - 4000, left_x1,
                               Layout::baseline(left + 2U) + 12000 };

            // 11 pt on 18: the one block set off the 12 pt pitch, inside the band.
            if (!lay.place(page, spans, "the verdict sentence", cell,
                           Layout::baseline(left + 2U), 18000, 3U, Align::Left, lines, problem))
            {
                return false;
            }

            left += 2U + (((lines - 1U) * 3U) + 1U) / 2U;

            // ---- the right: what stands between this run and a claim -------------
            const Unit  right_x0 = Layout::column_x(7U);
            const Unit  right_x1 = Layout::text_right();
            const Unit  indent   = 2 * 9000 + 2000 + 4000; // two marks, the gap, the space
            std::string heading;

            if (!evidence.complete)
            {
                heading = "No compliance claim is available from an incomplete run:";
            }
            else if (claimed)
            {
                heading = "A compliance claim is available from this run.";
            }
            else
            {
                heading = "No compliance claim is available from this run:";
            }

            struct Blocker
            {
                std::vector<std::string> marks;
                std::string              text;
            };

            std::vector<Blocker> blockers;

            if (failing_mandatory > 0U)
            {
                blockers.push_back(
                    { { "Mandatory" },
                      plural(failing_mandatory, "Mandatory finding", "Mandatory findings") +
                          (mandatory_names.empty() ? std::string()
                                                   : " (" + mandatory_names + ")") });
            }

            if (failing_required > 0U)
            {
                blockers.push_back(
                    { { "Required" },
                      plural(failing_required, "Required finding", "Required findings") +
                          " with no approved record" });
            }

            if (unchecked_mr > 0U)
            {
                blockers.push_back({ { "Mandatory", "Required" },
                                     plural(unchecked_mr, "Mandatory or Required guideline",
                                            "Mandatory or Required guidelines") +
                                         " not checked by " + version::product() +
                                         ", no procedure recorded" });
            }

            if (unchecked_a > 0U)
            {
                blockers.push_back(
                    { { "Advisory" },
                      plural(unchecked_a, "Advisory guideline", "Advisory guidelines") +
                          " not checked by " + version::product() +
                          ", no procedure recorded" });
            }

            std::size_t b = 0U;
            std::size_t m = 0U;

            // A list follows the heading's colon; with nothing to list it is a sentence.
            if (blockers.empty() && (heading.back() == ':'))
            {
                heading.back() = '.';
            }

            if (!text({ own(body_semibold, heading) }, "the claim heading", right_x0, right_x1,
                      right, 2U, Align::Left, lines))
            {
                return false;
            }

            right += lines;

            for (b = 0U; b < blockers.size(); ++b)
            {
                for (m = 0U; m < blockers[b].marks.size(); ++m)
                {
                    if (!lay.category_mark(page, right_x0 + (static_cast<Unit>(m) * 11000),
                                           Layout::baseline(right), blockers[b].marks[m],
                                           "a claim blocker's mark", problem))
                    {
                        return false;
                    }
                }

                if (!text({ own(value_style, blockers[b].text) }, "a claim blocker",
                          right_x0 + indent, right_x1, right, 3U, Align::Left, lines))
                {
                    return false;
                }

                right += lines;
            }

            line = std::max({ left, right, band + 5U });
            rule(line + 1U, Layout::rule, palette::ink);
            line += 1U;

            return true;
        }

        bool Composer::statement(const StandardEvidence& standard, const std::string& number)
        {
            const FindingsStatement& s    = standard.statement;
            const std::string        dash = layout::utf8(0x2013U);
            const std::string        title =
                "Statement " + number + separator + "Findings" +
                ((number == "1") ? std::string() : " \xE2\x80\x94 " + standard.name);
            const std::string destination = "statement-" + number;
            int64_t           moved       = 0;
            CategoryCounts    reached     = s.published;
            std::string       figures[4];
            uint32_t          lines = 0U;

            // Rows are placed one at a time; one that would pass the content limit
            // starts a new page with the headings again.
            const auto room = [this, &title, &number](uint32_t rows)
            {
                if ((line + (3U * rows)) > content_limit)
                {
                    new_page("Statement " + number + " (continued)");
                    return statement_head(title + " (continued)", std::string());
                }

                return true;
            };

            if (((line + 3U + 2U + 2U) > content_limit) && !(page == 0U && line == 0U))
            {
                new_page("Statement " + number);
            }

            if (!statement_head(title, destination))
            {
                return false;
            }

            document.add_outline(title, destination);

            figures[0] = cell_figure(s.published.mandatory, false);
            figures[1] = cell_figure(s.published.required, false);
            figures[2] = cell_figure(s.published.advisory, false);
            figures[3] = layout::figure(s.published.total());

            if (!room(1U) ||
                !statement_row("Statement 1: published",
                               { own(value_style, "Reported under published categories") },
                               "E.4", figures, figure_style, "hairline"))
            {
                return false;
            }

            for (const MoveLine& move : s.moves)
            {
                const std::string verb  = (move.to == "Disapplied")     ? " disapplied"
                                          : (move.from == "Disapplied") ? " re-applied"
                                                                        : " raised";
                const Unit        marks = 9000 + 4000 + 6000 + 4000 + 9000 + 4000;

                moved += move.change.total();
                reached.mandatory += move.change.mandatory;
                reached.required += move.change.required;
                reached.advisory += move.change.advisory;
                figures[0] = cell_figure(move.change.mandatory, true);
                figures[1] = cell_figure(move.change.required, true);
                figures[2] = cell_figure(move.change.advisory, true);
                figures[3] = (move.change.total() == 0)
                                 ? "0"
                                 : layout::figure(move.change.total(), true);

                if (!room(1U) || !statement_row("Statement 1: a move", {},
                                                "A." + std::to_string(move.entry + 1U), figures,
                                                figure_style, "hairline"))
                {
                    return false;
                }

                // The label, then from-mark, an arrow, to-mark -- drawn as vectors,
                // so a substituted font can never change what they mean.
                const Unit x0   = Layout::column_x(1U);
                const Unit x1   = Layout::column_x(6U) - 2000;
                Unit       used = 0;

                if (!text({ own(value_style, move.guideline + verb) }, "Statement 1: a move",
                          x0, x1 - marks, line, 1U, Align::Left, lines) ||
                    !lay.measure({ own(value_style, move.guideline + verb) }, "a move", used,
                                 problem))
                {
                    return false;
                }

                used = std::min(used, x1 - marks - x0) + 4000;

                if (!lay.category_mark(page, x0 + used, Layout::baseline(line), move.from,
                                       "a move's mark", problem) ||
                    !text({ own(value_style, layout::utf8(0x2192U)) }, "a move's arrow",
                          x0 + used + 13000, x0 + used + 13000 + 7000, line, 1U, Align::Left,
                          lines) ||
                    !lay.category_mark(page, x0 + used + 13000 + 7000 + 4000,
                                       Layout::baseline(line), move.to, "a move's mark",
                                       problem))
                {
                    return false;
                }
            }

            // The arithmetic the page states is checked before the page is kept,
            // column by column: the check line below says "agrees", and it is the
            // renderer's own sum that entitles it to, whoever built the model.
            if ((reached.mandatory != s.plan.mandatory) ||
                (reached.required != s.plan.required) || (reached.advisory != s.plan.advisory))
            {
                problem = "Statement " + number +
                          " does not add up: " + std::to_string(s.published.total()) +
                          " published and " + std::to_string(moved) + " moved make " +
                          std::to_string(s.plan.total()) + " under the plan";
                return false;
            }

            figures[0] = cell_figure(s.plan.mandatory, false);
            figures[1] = cell_figure(s.plan.required, false);
            figures[2] = cell_figure(s.plan.advisory, false);
            figures[3] = layout::figure(s.plan.total());

            if (!room(1U) || !statement_row("Statement 1: under the plan",
                                            { own(body_semibold, "Reported under the plan") },
                                            "", figures, figure_semibold, "subtotal"))
            {
                return false;
            }

            // Notes that cite Schedule B, by the positions records take there: the
            // lowest and the highest of the records each line counts.
            std::size_t excused_first  = 0U;
            std::size_t excused_last   = 0U;
            std::size_t proposed_first = 0U;
            std::size_t proposed_last  = 0U;
            std::size_t at             = 0U;
            uint32_t    memo[3]        = { 0U, 0U, 0U };

            for (const RecordEvidence& record : evidence.records)
            {
                at = positions[record.token];

                if ((find_guideline(standard, record.rule_id) == nullptr) ||
                    (record.status == RecordStatus::Unmatched))
                {
                    continue;
                }

                if (record_in_force(record))
                {
                    excused_first = (excused_first == 0U) ? at : std::min(excused_first, at);
                    excused_last  = std::max(excused_last, at);
                }
                else if (!record.approved && (record.status == RecordStatus::Matched))
                {
                    proposed_first = (proposed_first == 0U) ? at : std::min(proposed_first, at);
                    proposed_last  = std::max(proposed_last, at);
                }
            }

            const auto range = [&dash](std::size_t first, std::size_t last)
            {
                if (first == 0U)
                {
                    return std::string();
                }

                return "B." + std::to_string(first) +
                       ((first == last) ? std::string() : dash + "B." + std::to_string(last));
            };

            figures[0] = cell_figure(-s.excused.mandatory, false);
            figures[1] = cell_figure(-s.excused.required, false);
            figures[2] = cell_figure(-s.excused.advisory, false);
            figures[3] = cell_figure(-s.excused.total(), false);

            if (!room(1U) || !statement_row("Statement 1: excused",
                                            { own(value_style, "Excused by approved records") },
                                            range(excused_first, excused_last), figures,
                                            figure_style, "hairline"))
            {
                return false;
            }

            figures[0] = dash;
            figures[1] = dash;
            figures[2] = cell_figure(-static_cast<int64_t>(s.advisory), false);
            figures[3] = cell_figure(-static_cast<int64_t>(s.advisory), false);

            if (!room(1U) ||
                !statement_row(
                    "Statement 1: advisory",
                    { own(value_style, "Advisory: identified, does not fail the plan") }, "D.4",
                    figures, figure_style, "hairline"))
            {
                return false;
            }

            // What fails is the plan less what is excused, category by category,
            // and those two figures are the analyser's own count (the compliance
            // summary the exit code is decided from) -- so this is the second
            // "agrees" on the check line, computed here rather than taken on trust.
            if (((s.plan.mandatory - s.excused.mandatory) !=
                 static_cast<int64_t>(s.failing_mandatory)) ||
                ((s.plan.required - s.excused.required) !=
                 static_cast<int64_t>(s.failing_required)) ||
                ((s.plan.advisory - s.excused.advisory) != static_cast<int64_t>(s.advisory)))
            {
                problem = "Statement " + number + " does not add up: the plan's " +
                          std::to_string(s.plan.total()) +
                          " less what is excused and Advisory "
                          "is not the " +
                          std::to_string(s.failing_mandatory + s.failing_required) + " failing";
                return false;
            }

            figures[0] = cell_figure(s.failing_mandatory, false);
            figures[1] = cell_figure(s.failing_required, false);
            figures[2] = dash;
            figures[3] = layout::figure(s.failing_mandatory + s.failing_required);

            if (!room(1U) ||
                !statement_row("Statement 1: failing", { own(body_bold, "Failing the plan") },
                               "", figures, figure_bold, "double"))
            {
                return false;
            }

            // The memo lines, outside the sum, in parentheses.
            for (const TracedFinding& traced : evidence.traced)
            {
                const GuidelineStatus* status = find_guideline(standard, traced.rule_id);

                if ((status == nullptr) || (traced.state != "proposed") ||
                    (status->plan_category == "Mandatory"))
                {
                    continue;
                }

                ++memo[(status->plan_category == "Advisory") ? 2U : 1U];
            }

            if ((memo[1] + memo[2]) != s.memo_proposed)
            {
                problem = "Statement " + number + "'s memo counts " +
                          std::to_string(memo[1] + memo[2]) +
                          " proposal-covered findings where "
                          "the model counts " +
                          std::to_string(s.memo_proposed);
                return false;
            }

            const auto memo_figure = [](uint64_t value)
            { return (value == 0U) ? std::string() : "(" + layout::figure(value) + ")"; };

            figures[0] = std::string();
            figures[1] = memo_figure(memo[1]);
            figures[2] = memo_figure(memo[2]);
            figures[3] = memo_figure(s.memo_proposed);

            if (!room(1U) ||
                !statement_row(
                    "Statement 1: memo, proposals",
                    { own(memo_style, "Memo: carrying a proposed record, excuses nothing") },
                    range(proposed_first, proposed_last), figures, figure_style, ""))
            {
                return false;
            }

            figures[0] = memo_figure(s.memo_mandatory);
            figures[1] = std::string();
            figures[2] = std::string();
            figures[3] = memo_figure(s.memo_mandatory);

            if (!room(1U) ||
                !statement_row("Statement 1: memo, Mandatory",
                               { own(memo_style, "Memo: Mandatory, no record can excuse") },
                               "C.1", figures, figure_style, ""))
            {
                return false;
            }

            // The check line: the sum the reader can do, done.
            std::string check = layout::figure(s.published.total());

            if (moved != 0)
            {
                check += (moved > 0) ? " + " : " " + layout::utf8(0x2212U) + " ";
                check += layout::figure((moved > 0) ? moved : -moved);
            }

            check += " = " + layout::figure(s.plan.total()) + separator + "agrees. " +
                     layout::figure(s.failing_mandatory + s.failing_required) +
                     " agrees with the analyser's own count.";

            if (((line + 2U) > content_limit) && !room(1U))
            {
                return false;
            }

            if (!text_in_columns({ own(small_style, check) }, "Statement 1: the check line", 1U,
                                 12U, line + 1U, 1U, Align::Left, lines))
            {
                return false;
            }

            line += 1U;

            return true;
        }

        // Four figure columns across columns 7 to 12, each with a 2 pt bar in its
        // hue above its label; the word says the same fact, so black and white
        // loses nothing. An empty label leaves its column out.
        bool Composer::figure_head(uint32_t at, const char* const labels[4],
                                   const pdf::Colour bars[4], const bool dashed[4])
        {
            const Unit  figures = Layout::column_x(7U);
            const Unit  column  = Layout::columns_width(6U) / 4;
            uint32_t    lines   = 0U;
            std::size_t i       = 0U;

            for (i = 0U; i < 4U; ++i)
            {
                if (std::string(labels[i]).empty())
                {
                    continue;
                }

                lay.canvas(page).line(
                    figures + (static_cast<Unit>(i) * column) + 2000,
                    Layout::baseline(at) + 9500, figures + (static_cast<Unit>(i + 1U) * column),
                    Layout::baseline(at) + 9500, 2000, bars[i], dashed[i] ? Layout::dash_on : 0,
                    dashed[i] ? Layout::dash_off : 0);

                if (!text({ own(label_style, labels[i]) }, "a column label",
                          figures + (static_cast<Unit>(i) * column) + 2000,
                          figures + (static_cast<Unit>(i + 1U) * column), at, 1U, Align::Right,
                          lines))
                {
                    return false;
                }
            }

            return true;
        }

        bool Composer::statement_head(const std::string& title, const std::string& destination)
        {
            uint32_t          lines     = 0U;
            const char* const heads[4]  = { "MANDATORY", "REQUIRED", "ADVISORY", "TOTAL" };
            const pdf::Colour bars[4]   = { palette::mandatory, palette::required,
                                            palette::advisory, palette::ink };
            const bool        dashed[4] = { false, false, false, false };
            const uint32_t    at        = line + 3U;

            if (!destination.empty())
            {
                document.add_destination(destination, page, Layout::baseline(at) + 14000);
            }

            if (!text_in_columns({ own(section_style, title) }, "a statement title", 1U, 12U,
                                 at, 1U, Align::Left, lines) ||
                !text_in_columns({ own(label_style, "LINE") }, "a column label", 1U, 5U,
                                 at + 2U, 1U, Align::Left, lines) ||
                !text_in_columns({ own(label_style, "NOTE") }, "a column label", 6U, 1U,
                                 at + 2U, 1U, Align::Left, lines) ||
                !figure_head(at + 2U, heads, bars, dashed))
            {
                return false;
            }

            line = at + 2U;

            return true;
        }

        bool Composer::statement_row(const std::string& field, const std::vector<Span>& label,
                                     const std::string& note, const std::string figures[4],
                                     const Style& figures_style, const std::string& before)
        {
            const Unit  first  = Layout::column_x(7U);
            const Unit  column = Layout::columns_width(6U) / 4;
            uint32_t    lines  = 0U;
            std::size_t i      = 0U;

            // A row is two baselines: the first carries the rule above it, the
            // second the text.
            const uint32_t at = line + 1U;

            if (before == "subtotal")
            {
                rule(at, Layout::rule, palette::ink);
            }
            else if (before == "double")
            {
                lay.canvas(page).line(Layout::text_left(), Layout::baseline(at) + 2000,
                                      Layout::text_right(), Layout::baseline(at) + 2000, 500,
                                      palette::ink);
                lay.canvas(page).line(Layout::text_left(), Layout::baseline(at) + 4000,
                                      Layout::text_right(), Layout::baseline(at) + 4000, 500,
                                      palette::ink);
            }
            else if (before == "hairline")
            {
                rule(at, Layout::hairline, palette::line);
            }

            // The label runs to the Note column, over the gutter between them, and
            // the note to the first figure column; either may take a second line,
            // and the row grows with it.
            uint32_t used = 1U;

            if (!label.empty() &&
                !text(label, field, Layout::column_x(1U), Layout::column_x(6U) - 2000, at + 1U,
                      2U, Align::Left, lines))
            {
                return false;
            }

            used = std::max(used, lines);

            if (!note.empty())
            {
                if (!text({ own(note_style, note) }, field + " note", Layout::column_x(6U),
                          Layout::column_x(7U) - 2000, at + 1U, 2U, Align::Left, lines))
                {
                    return false;
                }

                // A Note is a link to the part it cites (the design's Component 14).
                link_last(lines, note_destination(note));
                used = std::max(used, lines);
            }

            for (i = 0U; i < 4U; ++i)
            {
                if (!figures[i].empty() &&
                    !text({ own(figures_style, figures[i]) }, field + " figure",
                          first + (static_cast<Unit>(i) * column) + 2000,
                          first + (static_cast<Unit>(i + 1U) * column), at + 1U, 1U,
                          Align::Right, lines))
                {
                    return false;
                }
            }

            line = at + used;

            return true;
        }

        // ================================================================== page 2

        bool Composer::statement_two()
        {
            const RecordStatement& s         = evidence.records_statement;
            const char* const      heads[4]  = { "", "APPROVED", "PROPOSED", "TOTAL" };
            const pdf::Colour      bars[4]   = { palette::ink, palette::ok, palette::muted,
                                                 palette::ink };
            const bool             dashed[4] = { false, false, true, false };
            std::string            figures[4];
            uint32_t               lines    = 0U;
            std::size_t            first[3] = { 0U, 0U, 0U };
            std::size_t            last[3]  = { 0U, 0U, 0U };
            std::size_t            at       = 0U;
            std::size_t            group    = 0U;
            uint32_t               no_c     = 0U;
            uint32_t               no_cpp   = 0U;

            // Each column must add up before it is printed: the rows to the total,
            // and the total to the records the model holds.
            if ((s.matched.approved + s.stale.approved + s.unmatched.approved !=
                 s.total.approved) ||
                (s.matched.proposed + s.stale.proposed + s.unmatched.proposed !=
                 s.total.proposed) ||
                (s.total.total() != evidence.records.size()) ||
                ((s.excused + s.not_excused) != s.findings_with_record) ||
                (s.findings_with_record != evidence.traced.size()))
            {
                problem = "Statement 2 does not add up";
                return false;
            }

            for (const RecordEvidence& record : evidence.records)
            {
                at    = positions[record.token];
                group = (record.status == RecordStatus::Matched) ? 0U
                        : (record.status == RecordStatus::Stale) ? 1U
                                                                 : 2U;

                first[group] = (first[group] == 0U) ? at : std::min(first[group], at);
                last[group]  = std::max(last[group], at);

                if (record.reason == UnmatchedReason::NoUnitOfLanguage)
                {
                    ++(is_cpp_rule_id(record.rule_id) ? no_cpp : no_c);
                }
            }

            const auto range = [](std::size_t from, std::size_t to)
            {
                if (from == 0U)
                {
                    return std::string();
                }

                return "B." + std::to_string(from) +
                       ((from == to) ? std::string() : en_dash + "B." + std::to_string(to));
            };

            const auto row = [&figures](const RecordRow& counts)
            {
                figures[0] = std::string();
                figures[1] = cell_figure(counts.approved, false);
                figures[2] = cell_figure(counts.proposed, false);
                figures[3] = cell_figure(counts.total(), false);
            };

            // Statement 2 starts page 2, or follows Statement 1b on the page it took.
            if (page == 0U)
            {
                new_page("Statements 2" + en_dash + "3" + separator + "Sign-off");
            }

            const uint32_t title_at = (line == 0U) ? 2U : line + 3U;

            document.add_destination("statement-2", page, Layout::baseline(title_at) + 16000);
            document.add_outline("Statement 2" + separator + "Records", "statement-2");

            if (!text_in_columns({ own(section_style, "Statement 2" + separator + "Records") },
                                 "a statement title", 1U, 12U, title_at, 1U, Align::Left,
                                 lines) ||
                !text_in_columns({ own(label_style, "RECORDS") }, "a column label", 1U, 5U,
                                 title_at + 2U, 1U, Align::Left, lines) ||
                !text_in_columns({ own(label_style, "NOTE") }, "a column label", 6U, 1U,
                                 title_at + 2U, 1U, Align::Left, lines) ||
                !figure_head(title_at + 2U, heads, bars, dashed))
            {
                return false;
            }

            line = title_at + 2U;

            row(s.matched);

            if (!statement_row("Statement 2: matched",
                               { own(value_style, "Matched at least one finding") },
                               range(first[0], last[0]), figures, figure_style, "hairline"))
            {
                return false;
            }

            row(s.stale);

            if (!statement_row(
                    "Statement 2: stale",
                    { own(value_style, "Stale: the line changed since it was recorded") },
                    range(first[1], last[1]), figures, figure_style, "hairline"))
            {
                return false;
            }

            // Why the records that matched nothing did not, folded into the line.
            std::vector<std::string> why;

            if (no_cpp > 0U)
            {
                why.push_back(layout::figure(no_cpp) + " with no C++ unit in this run");
            }

            if (no_c > 0U)
            {
                why.push_back(layout::figure(no_c) + " with no C unit in this run");
            }

            if (s.unmatched_no_finding > 0U)
            {
                why.push_back(layout::figure(s.unmatched_no_finding) +
                              " with no finding of the guideline");
            }

            if (s.unmatched_anchor_absent > 0U)
            {
                why.push_back(layout::figure(s.unmatched_anchor_absent) +
                              " whose anchor's file is not there");
            }

            if (s.unmatched_not_where_points > 0U)
            {
                why.push_back(layout::figure(s.unmatched_not_where_points) +
                              " with no finding where it points");
            }

            std::string reasons;

            for (const std::string& reason : why)
            {
                reasons += (reasons.empty() ? " " + em_dash + " " : std::string(", ")) + reason;
            }

            row(s.unmatched);

            if (!statement_row(
                    "Statement 2: unmatched",
                    { own(value_style, "Matched nothing"), own(value_muted, reasons) },
                    range(first[2], last[2]), figures, figure_style, "hairline"))
            {
                return false;
            }

            row(s.total);

            for (std::string& figure : figures)
            {
                figure = (figure == en_dash) ? layout::figure(0) : figure;
            }

            if (!statement_row("Statement 2: total", { own(body_semibold, "Total") }, "",
                               figures, figure_semibold, "subtotal"))
            {
                return false;
            }

            // The check lines: by source, and the tie to Statement 1 and Schedule C.
            std::vector<Span> source = { own(small_style, "By source: ") };
            bool              next   = false;

            for (const RecordSourceCount& counted : s.by_source)
            {
                if (next)
                {
                    source.push_back(own(small_style, separator));
                }

                next = true;

                if (is_shipped_document(counted.document))
                {
                    source.push_back(
                        own(small_style, "inherited from " + document_name(counted.document)));
                }
                else
                {
                    source.push_back(own(small_style, "project, "));
                    source.push_back(customer(small_style, counted.document));
                }

                source.push_back(own(
                    small_style, " " + layout::figure(counted.total) + ", " +
                                     ((counted.approved == 0U)
                                          ? std::string("none approved")
                                          : layout::figure(counted.approved) + " approved")));
            }

            if (s.by_source.empty())
            {
                source.push_back(own(small_style, "no record took part in this run"));
            }

            if (!text_in_columns(source, "Statement 2: by source", 1U, 12U, line + 1U, 2U,
                                 Align::Left, lines))
            {
                return false;
            }

            line += lines;

            if (!text_in_columns(
                    { own(small_style,
                          "Findings carrying a record: " + layout::figure(s.excused) +
                              " excused (Statement 1) + " + layout::figure(s.not_excused) +
                              " not excused = " + layout::figure(s.findings_with_record) +
                              " = Schedule C.2" + separator + "agrees.") },
                    "Statement 2: the check line", 1U, 12U, line + 1U, 1U, Align::Left, lines))
            {
                return false;
            }

            link_last(lines, "C.2");
            line += 1U;

            return true;
        }

        bool Composer::statement_three(const StandardEvidence& standard,
                                       const std::string&      number)
        {
            const StatusMatrix& m        = standard.matrix;
            const Unit          fx       = Layout::column_x(5U);
            const Unit          slot     = (Layout::text_right() - fx) / 6;
            const char* const   heads[6] = { "COMPLIANT",  "DEVIATIONS",  "VIOLATIONS",
                                             "DISAPPLIED", "NOT CHECKED", "TOTAL" };
            const char* const   rows[4] = { "Mandatory", "Required", "Advisory", "Disapplied" };
            const char* const   names[4]  = { "Mandatory", "Required", "Advisory",
                                              "Disapplied by the plan" };
            const std::string   field     = "Statement " + number;
            uint32_t            lines     = 0U;
            uint32_t            totals[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
            uint32_t            count     = 0U;
            uint32_t            sum       = 0U;
            std::size_t         r         = 0U;
            std::size_t         c         = 0U;
            bool                blocking  = false;
            bool                tot       = false;
            bool                not_level = false;
            uint32_t            at        = 0U;
            std::size_t         k         = 0U;
            Unit                x1        = 0;
            Unit                width     = 0;
            const Style*        s         = nullptr;
            Wrapped             label;
            std::string         value;

            const std::string title =
                "Statement " + number + separator +
                (standard.claimed ? "Compliance by guideline"
                                  : "Guideline status observed in this run") +
                ((evidence.standards.size() > 1U) ? " " + em_dash + " " + standard.name
                                                  : std::string());
            const std::string destination = "statement-" + number;

            const std::string section =
                (number == "3a") ? "Statements 3a" + en_dash + "3b" : "Statement " + number;

            if (!heading(title, destination, title, 20U, section))
            {
                return false;
            }

            std::string note = standard.name + ", " + layout::figure(standard.catalogued) +
                               " catalogued guidelines, counted by the category each holds "
                               "under the plan. ";

            if (standard.claimed)
            {
                note += "The table reads claimed: no cell blocks a claim, and every guideline "
                        "has a level.";
            }
            else if (!evidence.complete)
            {
                note += "The run did not complete, so the table reads observed and makes no "
                        "claim.";
            }
            else
            {
                note += "The table reads observed, not claimed: a claim needs no dark cell and "
                        "a level for every guideline.";
            }

            note += uncatalogued_note(standard);

            if (!paragraph({ own(section_note, note) }, field + ": note", Layout::text_left(),
                           Layout::text_right(), line + 1U, lines))
            {
                return false;
            }

            const uint32_t head = line + lines + 2U;
            const uint32_t last = head + 10U; // four rows and the total, two baselines each

            // The Not checked column is not a level: hatched down its full height,
            // behind a rule of its own.
            lay.hatch(page, Box{ fx + (4 * slot), Layout::baseline(last) - 4000,
                                 fx + (5 * slot), Layout::baseline(head) - 3500 });
            lay.canvas(page).line(fx + (4 * slot), Layout::baseline(last) - 4000,
                                  fx + (4 * slot), Layout::baseline(head) + 9000, Layout::rule,
                                  palette::ink);

            if (!text_in_columns({ own(label_style, "CATEGORY UNDER THE PLAN") },
                                 "a column label", 1U, 4U, head, 1U, Align::Left, lines))
            {
                return false;
            }

            // A label wider than its column takes two lines, the last on the header's
            // baseline, so that every column's label ends on one line.
            for (c = 0U; c < 6U; ++c)
            {
                if (!wrap({ own(label_style, heads[c]) }, "a column label", slot - 3000, label))
                {
                    return false;
                }

                for (k = 0U; k < label.lines.size(); ++k)
                {
                    line_of(label, k, "a column label", fx + (static_cast<Unit>(c) * slot),
                            fx + (static_cast<Unit>(c + 1U) * slot) - 3000,
                            head + 1U + static_cast<uint32_t>(k) -
                                static_cast<uint32_t>(label.lines.size()),
                            Align::Right);
                }
            }

            line = head;

            for (r = 0U; r <= StatusMatrix::rows; ++r)
            {
                at  = line + 2U;
                tot = (r == StatusMatrix::rows);

                rule(line + 1U, tot ? Layout::rule : Layout::hairline,
                     tot ? palette::ink : palette::line);

                if (tot)
                {
                    if (!text_in_columns({ own(body_semibold, "Total") }, field + ": total", 1U,
                                         4U, at, 1U, Align::Left, lines))
                    {
                        return false;
                    }
                }
                else if (!mark(Layout::column_x(1U), at, rows[r], "", field + ": a mark") ||
                         !text({ own(value_style, names[r]) }, field + ": a category",
                               Layout::column_x(1U) + 13000, fx - 2000, at, 1U, Align::Left,
                               lines))
                {
                    return false;
                }

                sum = 0U;

                for (c = 0U; c <= StatusMatrix::columns; ++c)
                {
                    x1 = fx + (static_cast<Unit>(c + 1U) * slot) - 3000;

                    if (c == StatusMatrix::columns)
                    {
                        count =
                            tot ? (totals[0] + totals[1] + totals[2] + totals[3] + totals[4])
                                : sum;
                    }
                    else
                    {
                        count = tot ? totals[c] : m.cells[r][c];
                    }

                    if (!tot && (c < StatusMatrix::columns))
                    {
                        totals[c] += count;
                        sum += count;
                    }

                    blocking = !tot && (count > 0U) && (c < StatusMatrix::columns) &&
                               ((c == 4U) ? (r <= 1U) : !StatusMatrix::permitted(r, c));

                    if (blocking)
                    {
                        if (!reversed_figure(layout::figure(count), x1 + 2000, at,
                                             field + ": a blocking count"))
                        {
                            return false;
                        }

                        continue;
                    }

                    not_level = !tot && (c < 4U) && !StatusMatrix::permitted(r, c);

                    value = (count > 0U) ? layout::figure(count)
                            : not_level  ? middle
                            : tot        ? layout::figure(0)
                                         : en_dash;

                    s = not_level ? &figure_muted : tot ? &figure_semibold : &figure_style;

                    if (c == 4U)
                    {
                        // On paper, so the hatch does not cross the figure.
                        if (!lay.measure({ own(*s, value) }, field, width, problem))
                        {
                            return false;
                        }

                        lay.canvas(page).fill_rect(x1 - width - 2000,
                                                   Layout::baseline(at) - 2500, width + 4000,
                                                   10500, palette::paper);
                    }

                    if (!text({ own(*s, value) }, field + ": a count", x1 - slot + 6000, x1, at,
                              1U, Align::Right, lines))
                    {
                        return false;
                    }
                }

                line = at;
            }

            if ((totals[0] + totals[1] + totals[2] + totals[3] + totals[4]) !=
                standard.catalogued)
            {
                problem = field + " does not add up to the " +
                          std::to_string(standard.catalogued) + " guidelines catalogued";
                return false;
            }

            const std::vector<LegendItem> key = {
                { Key::Dot, Method::Full, middle, "not a level this category may take" },
                { Key::Reversed, Method::Full, "n",
                  "blocks a claim " + em_dash + " " + layout::figure(standard.claim_blockers) +
                      " here" },
                { Key::Hatch, Method::Full, "",
                  "not checked by " + version::product() + ": needs another procedure" }
            };

            if (!legend_line(key, Layout::text_left(), Layout::text_right(), line + 2U, 2U,
                             lines))
            {
                return false;
            }

            line += 1U + lines;

            return true;
        }

        bool Composer::where_found()
        {
            const std::string appendices  = (evidence.standards.size() > 1U)
                                                ? std::string("Appendices 1 and 2")
                                                : std::string("Appendix 1");
            const std::string parts[4][2] = {
                { "Enforcement plan", "Schedule E, and the method column of " + appendices },
                { "Re-categorization plan", "Schedule A" },
                { "Deviation records", "Schedule B" },
                { "Compliance by guideline", "Statement 3 and " + appendices }
            };
            const char* const targets[4] = { "schedule-E", "schedule-A", "schedule-B",
                                             "statement-3" };
            uint32_t          lines      = 0U;
            uint32_t          most       = 1U;
            std::size_t       i          = 0U;
            std::size_t       side       = 0U;
            Unit              x0         = 0;
            Unit              x1         = 0;

            // The design's four lines, two to a line: what the framework asks for,
            // and where in this document it is.
            if (!group_heading("Where each part of the compliance record is found", "", "", 3U,
                               "Where each part is found" + separator + "Sign-off"))
            {
                return false;
            }

            uint32_t rows[2] = { line + 1U, line + 1U };

            for (i = 0U; i < 4U; ++i)
            {
                side = i % 2U;
                x0   = Layout::column_x(1U + (6U * static_cast<uint32_t>(side)));
                x1   = x0 + Layout::columns_width(6U);

                if (!text({ own(cell_semibold, parts[i][0] + " " + arrow + " "),
                            own(cell_style, parts[i][1]) },
                          "where each part is", x0, x1, rows[side], 2U, Align::Left, lines))
                {
                    return false;
                }

                link_last(lines, (evidence.standards.size() > 1U && i == 3U)
                                     ? std::string("statement-3a")
                                     : std::string(targets[i]));
                rows[side] += lines;
                most = std::max(rows[0], rows[1]);
            }

            line = most - 1U;

            return true;
        }

        bool Composer::sign_off()
        {
            const Agreement&  agreed = evidence.agreed;
            const std::string doc    = evidence.document_id;
            uint32_t          lines  = 0U;
            uint32_t          most   = 1U;
            uint32_t          at     = 0U;
            std::size_t       i      = 0U;
            Unit              x0     = 0;
            Unit              x1     = 0;

            if (!heading("Sign-off", "sign-off", "Sign-off", 15U, "Sign-off"))
            {
                return false;
            }

            if (!text_in_columns({ own(group_style, "Plan agreement") }, "sign-off", 1U, 12U,
                                 line + 2U, 1U, Align::Left, lines))
            {
                return false;
            }

            line += 2U;

            // What the plan records of its own agreement, as written; a blank is a
            // hatch and gets no line to sign.
            const std::string values[3] = { agreed.supplier, agreed.acquirer, agreed.date };
            std::vector<Span> value;
            const char* const labels[3] = { "SUPPLIER", "ACQUIRER", "AGREED ON" };

            for (i = 0U; i < 3U; ++i)
            {
                x0 = Layout::column_x(1U + (4U * static_cast<uint32_t>(i)));
                x1 = x0 + Layout::columns_width(4U);

                if (!text({ own(label_style, labels[i]) }, "sign-off: plan agreement", x0, x1,
                          line + 1U, 1U, Align::Left, lines))
                {
                    return false;
                }

                if (values[i].empty())
                {
                    if (!absent("sign-off: plan agreement", x0, x1, line + 2U,
                                "not recorded in the plan"))
                    {
                        return false;
                    }

                    continue;
                }

                // The date as a record's approval date is printed: dd-mm-yyyy when it
                // reads as one, and as written, marked, when it does not.
                if (i < 2U)
                {
                    value = { customer(value_style, values[i]) };
                }
                else if (evidence.agreed_date_state == "valid")
                {
                    value = { own(value_mono, evidence.agreed_date) };
                }
                else
                {
                    value = { customer(value_style, values[i]),
                              own(value_muted, " (not read as a date)") };
                }

                if (!text(value, "sign-off: plan agreement", x0, x1, line + 2U, 1U, Align::Left,
                          lines))
                {
                    return false;
                }

                if ((i < 2U) &&
                    !signature(x0, x1, line + 3U, "sign-off: plan agreement countersignature"))
                {
                    return false;
                }

                most = 5U;
            }

            line += (most == 5U) ? 5U : 2U;

            if (!text_in_columns({ own(group_style, "This issue") }, "sign-off", 1U, 12U,
                                 line + 1U, 1U, Align::Left, lines))
            {
                return false;
            }

            line += 1U;

            const std::string scope =
                "Statements 1" + en_dash + "3, Schedules A" + en_dash + "E and " +
                ((evidence.standards.size() > 1U) ? std::string("Appendices 1 and 2")
                                                  : std::string("Appendix 1")) +
                ", pages 1" + en_dash + std::to_string(expected_pages) + " of document ";

            if (!paragraph(
                    { own(value_style, "The signatories accept " + scope),
                      own(reference_style, doc),
                      own(value_style,
                          ((inputs.issue == 0U) ? std::string()
                                                : ", issue " + std::to_string(inputs.issue)) +
                              ", as a true account of the evidence identified in "
                              "Schedule E.2.") },
                    "sign-off: this issue", Layout::text_left(), Layout::text_right(),
                    line + 1U, lines))
            {
                return false;
            }

            line += lines;

            const Unit        cells[5] = { Layout::column_x(4U), Layout::column_x(6U),
                                           Layout::column_x(8U), Layout::column_x(10U),
                                           Layout::text_right() + Layout::mm10(40) };
            const char* const heads[4] = { "NAME", "ROLE", "DATE", "SIGNATURE" };
            const char* const who[3]   = { "Prepared \xC2\xB7 supplier",
                                           "Reviewed \xC2\xB7 technical authority",
                                           "Accepted \xC2\xB7 acquirer" };
            std::size_t       c        = 0U;

            for (c = 0U; c < 4U; ++c)
            {
                if (!text({ own(label_style, heads[c]) }, "sign-off: this issue", cells[c],
                          cells[c + 1U] - Layout::mm10(40), line + 1U, 1U, Align::Left, lines))
                {
                    return false;
                }
            }

            line += 1U;

            for (i = 0U; i < 3U; ++i)
            {
                at = line + 1U;

                if (!text({ own(body_semibold, who[i]) }, "sign-off: this issue",
                          Layout::column_x(1U), cells[0] - Layout::mm10(40), at, 2U,
                          Align::Left, lines))
                {
                    return false;
                }

                for (c = 0U; c < 4U; ++c)
                {
                    x0 = cells[c];
                    x1 = cells[c + 1U] - Layout::mm10(40);

                    lay.canvas(page).fill_rect(x0, Layout::baseline(at + 1U) - 3000, x1 - x0,
                                               24000, palette::raised);
                    lay.canvas(page).line(x0, Layout::baseline(at + 1U) - 3000, x1,
                                          Layout::baseline(at + 1U) - 3000, 500, palette::ink);

                    if ((c == 2U) &&
                        !text({ own(location_muted, "__-__-____") }, "sign-off: this issue",
                              x0 + 2000, x1, at + 1U, 1U, Align::Left, lines))
                    {
                        return false;
                    }
                }

                line = at + 2U;
            }

            return true;
        }

        // ================================================================== Schedule A

        bool Composer::schedule_a()
        {
            const Unit  left_x0     = Layout::column_x(2U);
            const Unit  left_x1     = Layout::column_x(5U) - Layout::mm10(40);
            const Unit  right_x0    = Layout::column_x(5U);
            const Unit  right_x1    = Layout::text_right();
            uint32_t    lines       = 0U;
            uint32_t    changed     = 0U;
            uint32_t    unread      = 0U;
            bool        all_shipped = !evidence.moves.empty();
            bool        shipped     = false;
            int64_t     change      = 0;
            uint32_t    lines_n     = 0U;
            uint32_t    height      = 0U;
            std::size_t i           = 0U;
            Unit        width       = 0;
            std::string ref;
            std::string findings;
            std::string source;

            std::vector<Span>     rationale;
            std::set<std::string> moved;
            const Wrapped*        wrapped = nullptr;

            new_page("Schedule A");

            if (!heading("Schedule A" + separator + "Plan movements", "schedule-A",
                         "Schedule A" + separator + "Plan movements", 8U))
            {
                return false;
            }

            if (evidence.moves.empty())
            {
                if (!paragraph({ own(value_style,
                                     "No plan re-categorizes any guideline: every guideline "
                                     "keeps the category its standard publishes.") },
                               "Schedule A", Layout::text_left(), Layout::text_right(),
                               line + 2U, lines))
                {
                    return false;
                }

                line += 1U + lines;

                return true;
            }

            for (const MoveEntry& move : evidence.moves)
            {
                all_shipped = all_shipped && is_shipped_document(move.document);

                if (!move.standard_read)
                {
                    ++unread;
                }
            }

            // An entry changes a count when Statement 1 prints a move line for it --
            // the same lines, counted, so that the two parts cannot disagree.
            std::set<std::size_t> printed;

            for (const StandardEvidence& standard : evidence.standards)
            {
                for (const MoveLine& move : standard.statement.moves)
                {
                    printed.insert(move.entry);
                }
            }

            changed = static_cast<uint32_t>(printed.size());

            if (all_shipped)
            {
                if (!lay.chip(page, Layout::text_left(), Layout::baseline(line + 2U),
                              Layout::columns_width(6U),
                              "INHERITED " + middle + " " +
                                  ascii_upper(document_name(evidence.moves.front().document)) +
                                  ", READ-ONLY",
                              Origin::Customer, ChipKind::Provenance, palette::muted,
                              "Schedule A: provenance", width, problem) ||
                    !text({ own(section_note, "every entry below, and every rationale, is " +
                                                  version::product() + "'s own wording") },
                          "Schedule A: provenance", Layout::text_left() + width + 8000,
                          Layout::text_right(), line + 2U, 1U, Align::Left, lines))
                {
                    return false;
                }

                line += 2U;
            }

            std::string intro = "Every re-categorization the plan chain makes: " +
                                plural(evidence.moves.size(), "entry", "entries") +
                                ", of which " + layout::figure(changed) +
                                ((changed == 1U) ? " changes" : " change") +
                                " a count in Statement 1";

            if (unread > 0U)
            {
                intro += ", and " + layout::figure(unread) +
                         " name a standard this run did not read and have nothing to act on";
            }

            intro += ". A move the standard does not permit cannot appear here: the analyser "
                     "refuses such a plan with exit code 2 before any source is read.";

            if (!paragraph({ own(section_note, intro) }, "Schedule A: note",
                           Layout::text_left(), Layout::text_right(), line + 2U, lines))
            {
                return false;
            }

            line += 1U + lines;

            const auto header = [this, left_x0, left_x1, right_x0, right_x1](uint32_t at)
            {
                uint32_t used = 0U;

                return text_in_columns({ own(label_style, "REF") }, "Schedule A", 1U, 1U, at,
                                       1U, Align::Left, used) &&
                       text({ own(label_style, "GUIDELINE AND MOVE") }, "Schedule A", left_x0,
                            left_x1, at, 1U, Align::Left, used) &&
                       text({ own(label_style, "RATIONALE") }, "Schedule A", right_x0, right_x1,
                            at, 1U, Align::Left, used);
            };

            std::deque<Wrapped>                texts;
            std::vector<BlockRow>              rows;
            std::map<std::string, std::size_t> effective;

            for (i = 0U; i < evidence.moves.size(); ++i)
            {
                if (evidence.moves[i].effective)
                {
                    effective[evidence.moves[i].rule_id] = i;
                }
            }

            for (i = 0U; i < evidence.moves.size(); ++i)
            {
                const MoveEntry& move = evidence.moves[i];

                shipped = is_shipped_document(move.document);
                ref     = "A." + std::to_string(i + 1U);

                if (!move.standard_read)
                {
                    findings  = std::string("no ") +
                                (is_cpp_rule_id(move.rule_id) ? "C++" : "C") + " unit " +
                                em_dash + " no effect";
                    rationale = { own(inherited_style, "As recorded in "),
                                  customer(inherited_style, document_name(move.document)),
                                  own(inherited_style,
                                      ", identified by its digest in E.2; not reprinted, "
                                      "because the move changes no finding in this run.") };
                }
                else
                {
                    change = static_cast<int64_t>(move.plan_findings) -
                             static_cast<int64_t>(move.published_findings);

                    findings =
                        move.effective
                            ? layout::figure(move.published_findings) + " " + arrow + " " +
                                  layout::figure(move.plan_findings) + " (" +
                                  ((change == 0) ? std::string("0")
                                                 : layout::figure(change, true)) +
                                  ")"
                            : "replaced by A." + std::to_string(effective[move.rule_id] + 1U);

                    if (move.rationale.empty())
                    {
                        rationale = { own(inherited_style,
                                          (move.to == "Disapplied")
                                              ? std::string("none recorded")
                                              : "none recorded (not required for an upward "
                                                "move)") };
                    }
                    else
                    {
                        rationale = { customer(shipped ? inherited_style : value_style,
                                               shipped ? without_standard(move.rationale)
                                                       : move.rationale) };
                    }
                }

                if (!all_shipped && shipped)
                {
                    rationale.insert(
                        rationale.begin(),
                        own(inherited_style,
                            "inherited " + middle + " " + version::product() + " wording: "));
                }

                texts.emplace_back();

                if (!wrap(rationale, "Schedule A: " + ref, right_x1 - right_x0, texts.back()))
                {
                    return false;
                }

                // The rationale is set 7.5 on 10, as the design sets inherited text:
                // its lines run off the 12 pt grid inside the row, and the row takes
                // the baselines they reach.
                wrapped = &texts.back();
                lines_n = static_cast<uint32_t>(wrapped->lines.size());
                height  = std::max<uint32_t>(
                    4U, ((((lines_n > 0U) ? (lines_n - 1U) : 0U) * 10U) + 11U) / 12U + 1U);
                source = document_name(move.document) + " " + middle + " " +
                         (shipped ? std::string("inherited") : std::string("project"));

                rows.push_back(BlockRow{
                    height + 1U,
                    [this, &move, ref, findings, source, wrapped, shipped, left_x0, left_x1,
                     right_x0, right_x1](uint32_t at) -> bool
                    {
                        uint32_t    used = 0U;
                        Unit        w    = 0;
                        Unit        y    = 0;
                        Unit        size = 0;
                        std::size_t k    = 0U;

                        rule_above(Layout::text_left(), Layout::text_right(), at,
                                   Layout::hairline, palette::line);
                        document.add_destination(ref, page, Layout::baseline(at) + 14000);

                        if (!text_in_columns({ own(reference_style, ref) }, "Schedule A: ref",
                                             1U, 1U, at, 1U, Align::Left, used) ||
                            !text({ own(reference_style, move.guideline) },
                                  "Schedule A: guideline", left_x0, left_x1, at, 1U,
                                  Align::Left, used) ||
                            !mark(left_x0, at + 1U, move.from, "", "Schedule A: a mark") ||
                            !lay.measure({ own(value_style, arrow) }, "an arrow", w, problem) ||
                            !text({ own(value_style, arrow) }, "Schedule A: an arrow",
                                  left_x0 + 13000, left_x0 + 13000 + w + 500, at + 1U, 1U,
                                  Align::Left, used) ||
                            !mark(left_x0 + 13000 + w + 4000, at + 1U, move.to, "",
                                  "Schedule A: a mark") ||
                            !text({ customer(location_style, findings) },
                                  "Schedule A: findings", left_x0, left_x1, at + 2U, 1U,
                                  Align::Left, used) ||
                            !text({ customer(cell_muted, source) }, "Schedule A: source",
                                  left_x0, left_x1, at + 3U, 1U, Align::Left, used))
                        {
                            return false;
                        }

                        for (k = 0U; k < wrapped->lines.size(); ++k)
                        {
                            y    = Layout::baseline(at) - (static_cast<Unit>(k) * 10000);
                            size = 1000;

                            for (const layout::Glyph& g : wrapped->lines[k])
                            {
                                size = std::max(size, g.size);
                            }

                            if (shipped)
                            {
                                lay.canvas(page).line(right_x0 - 5000, y - 3000,
                                                      right_x0 - 5000, y + 7000, 2000,
                                                      palette::line);
                            }

                            lay.place_line(page, *wrapped, k, "Schedule A: rationale",
                                           Box{ right_x0, y - ((size * 32) / 100), right_x1,
                                                y + ((size * 105) / 100) },
                                           y, Align::Left);
                        }

                        return true;
                    } });
            }

            if (!table(header, rows, "Schedule A (continued)",
                       "Schedule A" + separator + "Plan movements (continued)", Legend::None))
            {
                return false;
            }

            // What the plan leaves alone, per standard read.
            for (const StandardEvidence& standard : evidence.standards)
            {
                moved.clear();

                for (const MoveEntry& move : evidence.moves)
                {
                    if (find_guideline(standard, move.rule_id) != nullptr)
                    {
                        moved.insert(move.rule_id);
                    }
                }

                if (!text_in_columns(
                        { own(section_note,
                              "Every other guideline of " + standard.name + " " + em_dash +
                                  " " + layout::figure(standard.catalogued - moved.size()) +
                                  " of " + layout::figure(standard.catalogued) + " " + em_dash +
                                  " keeps its published category.") },
                        "Schedule A: the rest", 1U, 12U, line + 2U, 1U, Align::Left, lines))
                {
                    return false;
                }

                line += 2U;
            }

            return true;
        }

        // ================================================================== Schedule B

        bool Composer::schedule_b()
        {
            const RecordStatement& s     = evidence.records_statement;
            uint32_t               lines = 0U;
            std::size_t            g     = 0U;
            std::size_t            group = 0U;
            std::string            title;

            std::vector<const RecordEvidence*> members;
            std::vector<const RecordEvidence*> shipped;

            new_page("Schedule B");

            if (!heading("Schedule B" + separator + "Deviation register", "schedule-B",
                         "Schedule B" + separator + "Deviation register", 8U))
            {
                return false;
            }

            const std::string note =
                (evidence.records.empty())
                    ? std::string("No deviation record took part in this run.")
                    : plural(evidence.records.size(), "record", "records") +
                          " took part in this run: " + layout::figure(s.total.approved) +
                          " approved, " + layout::figure(s.total.proposed) +
                          " proposed, grouped by effect. A record's reference is its "
                          "position in this issue; it becomes a stable identifier once the "
                          "record schema carries one.";

            if (!paragraph({ own(section_note, note) }, "Schedule B: note", Layout::text_left(),
                           Layout::text_right(), line + 1U, lines))
            {
                return false;
            }

            line += lines;

            const char* const titles[4] = { "Approved \xE2\x80\x94 in force",
                                            "Proposed \xE2\x80\x94 excuses nothing",
                                            "Stale \xE2\x80\x94 the line changed",
                                            "Matched nothing" };

            for (g = 0U; g < 4U; ++g)
            {
                members.clear();
                shipped.clear();

                for (const std::size_t index : order)
                {
                    const RecordEvidence& record = evidence.records[index];

                    group = (record.status == RecordStatus::Unmatched) ? 3U
                            : (record.status == RecordStatus::Stale)   ? 2U
                            : record_in_force(record)                  ? 0U
                                                                       : 1U;

                    if (group == g)
                    {
                        members.push_back(&record);
                    }
                }

                if (members.empty())
                {
                    continue;
                }

                // An approved record every one of whose matches a later record took
                // excuses nothing, and sits with the proposals: the group is then
                // named for what its members share.
                title = titles[g];

                for (const RecordEvidence* member : members)
                {
                    if ((g == 1U) && member->approved)
                    {
                        title = "Matched " + em_dash + " excuses nothing";
                    }
                }

                if (!group_heading(title, layout::figure(members.size()), "", 12U))
                {
                    return false;
                }

                for (const RecordEvidence* record : members)
                {
                    // The project's own record that matched nothing gets a full block:
                    // it is a finding against the process. A shipped one shares a table.
                    if ((g == 3U) && is_shipped_document(record->document))
                    {
                        shipped.push_back(record);
                        continue;
                    }

                    if (!record_block(*record))
                    {
                        return false;
                    }
                }

                if (!shipped.empty() && !unmatched_table(shipped))
                {
                    return false;
                }
            }

            return true;
        }

        bool Composer::record_header(const RecordEvidence& record, Unit x0, Unit x1,
                                     uint32_t at, const std::string& field)
        {
            const std::string ref     = position(record.token);
            const bool        shipped = is_shipped_document(record.document);
            Unit              width   = 0;
            Unit              x       = x0;
            uint32_t          lines   = 0U;
            std::string       status;
            ChipKind          kind   = ChipKind::Dashed;
            pdf::Colour       stroke = palette::ink;

            document.add_destination(ref, page, Layout::baseline(at) + 20000);
            document.add_outline(ref + separator + record.guideline, ref, 1U);

            if (!lay.measure({ own(token_style, ref) }, field, width, problem) ||
                !text({ own(token_style, ref) }, field + ": token", x, x + width + 500, at, 1U,
                      Align::Left, lines))
            {
                return false;
            }

            x += width + 8000;

            if (!record.category.empty())
            {
                if (!mark(x, at, record.category, "", field + ": mark"))
                {
                    return false;
                }

                x += 13000;
            }

            if (!lay.measure({ own(reference_style, record.guideline) }, field, width,
                             problem) ||
                !text({ own(reference_style, record.guideline) }, field + ": guideline", x,
                      x + width + 500, at, 1U, Align::Left, lines))
            {
                return false;
            }

            x += width + 8000;

            if (record.status == RecordStatus::Stale)
            {
                status = "STALE " + em_dash + " LINE CHANGED";
                kind   = ChipKind::Reversed;
            }
            else if (record.status == RecordStatus::Unmatched)
            {
                status = "UNMATCHED " + em_dash + " COVERS NOTHING";
            }
            else if (record_in_force(record))
            {
                status = "APPROVED";
                kind   = ChipKind::Outlined;
                stroke = palette::ok;
            }
            else if (record.approved)
            {
                status = "APPROVED " + em_dash + " EXCUSES NOTHING";
            }
            else
            {
                status = "PROPOSED " + em_dash + " EXCUSES NOTHING";
            }

            if (!lay.chip(page, x, Layout::baseline(at), x1 - x, status, Origin::Own, kind,
                          stroke, field + ": status", width, problem))
            {
                return false;
            }

            x += width + 6000;

            if ((x1 - x) < 30000)
            {
                return true;
            }

            return lay.chip(page, x, Layout::baseline(at), x1 - x,
                            shipped ? "INHERITED " + middle + " " +
                                          ascii_upper(document_name(record.document)) +
                                          ", READ-ONLY"
                                    : "PROJECT " + middle + " " + ascii_upper(record.document),
                            Origin::Customer, ChipKind::Provenance, palette::muted,
                            field + ": source", width, problem);
        }

        bool Composer::record_block(const RecordEvidence& record)
        {
            const std::string ref      = position(record.token);
            const bool        shipped  = is_shipped_document(record.document);
            const bool        in_force = record_in_force(record);
            const std::string field    = "record " + record.token;
            const Unit        x0       = Layout::text_left() + Layout::mm10(40);
            const Unit        x1       = Layout::text_right() - Layout::mm10(40);
            const Unit        left_x1  = Layout::column_x(5U) - Layout::mm10(20);
            const Unit        right_x0 = Layout::column_x(5U) + Layout::mm10(20);

            std::deque<Wrapped>                        texts;
            std::vector<std::function<bool(uint32_t)>> left;
            std::vector<std::function<bool(uint32_t)>> right;
            Block                                      block;
            std::size_t                                i = 0U;
            std::size_t                                k = 0U;

            block.framed    = true;
            block.dashed    = !in_force;
            block.continued = ref + separator + record.guideline + ", continued";
            block.head      = 4U;

            // ---- text, wrapped once, and its lines as items of a column ----------
            const auto wrapped = [this, &texts, &field](const std::vector<Span>& spans,
                                                        Unit width) -> const Wrapped*
            {
                texts.emplace_back();

                if (!wrap(spans, field, width, texts.back()))
                {
                    return nullptr;
                }

                return &texts.back();
            };

            // decoration: 0 none, 1 the raised tint of recorded text, 2 the muted
            // rule beside envy-ast's own wording.
            const auto add_lines = [this](std::vector<std::function<bool(uint32_t)>>& column,
                                          const Wrapped* w, Unit cx0, Unit cx1,
                                          const std::string& what, int32_t decoration)
            {
                std::size_t k = 0U;

                for (k = 0U; k < w->lines.size(); ++k)
                {
                    column.push_back(
                        [this, w, k, cx0, cx1, what, decoration](uint32_t at) -> bool
                        {
                            if (decoration == 1)
                            {
                                lay.canvas(page).fill_rect(cx0, Layout::baseline(at) - 3000,
                                                           cx1 - cx0, 12000, palette::raised);
                                line_of(*w, k, what, cx0 + 2000, cx1 - 2000, at, Align::Left);
                                return true;
                            }

                            if (decoration == 2)
                            {
                                lay.canvas(page).line(cx0 - 5000, Layout::baseline(at) - 3000,
                                                      cx0 - 5000, Layout::baseline(at) + 9000,
                                                      2000, palette::line);
                            }

                            line_of(*w, k, what, cx0, cx1, at, Align::Left);
                            return true;
                        });
                }
            };

            const auto add_label = [this](std::vector<std::function<bool(uint32_t)>>& column,
                                          const std::string& label, Unit cx0, Unit cx1,
                                          const std::string& what)
            {
                column.push_back(
                    [this, label, cx0, cx1, what](uint32_t at) -> bool
                    {
                        uint32_t used = 0U;
                        return text({ own(label_style, label) }, what, cx0, cx1, at, 1U,
                                    Align::Left, used);
                    });
            };

            const auto blank = [](uint32_t) -> bool { return true; };

            // ---- the coverage sentence ---------------------------------------------
            const std::string of =
                (record.guideline_findings == 1U) ? " finding of " : " findings of ";
            std::string coverage;

            if (record.status == RecordStatus::Unmatched)
            {
                coverage = "Covers no finding in this run: ";

                switch (record.reason)
                {
                case UnmatchedReason::NoUnitOfLanguage:
                    coverage += std::string("no ") +
                                (is_cpp_rule_id(record.rule_id) ? "C++" : "C") +
                                " unit was analysed.";
                    break;
                case UnmatchedReason::AnchorFileAbsent:
                    coverage += "the file its anchor names is not there.";
                    break;
                case UnmatchedReason::NotWhereItPoints:
                    coverage += "the guideline has findings, and none where it points.";
                    break;
                case UnmatchedReason::NoFindingOfGuideline:
                case UnmatchedReason::None:
                default:
                    coverage += "the guideline has no finding.";
                    break;
                }
            }
            else if (record.status == RecordStatus::Stale)
            {
                coverage = "The line it was recorded against no longer holds the recorded "
                           "text, so it is not applied and excuses nothing.";
            }
            else if (record.approved && (record.excused > 0U))
            {
                coverage =
                    "Excuses " + layout::figure(record.excused) + " of " +
                    layout::figure(record.guideline_findings) + of + record.guideline +
                    " in this run; the guideline " +
                    ((record.guideline_level == GuidelineLevel::Deviations)
                         ? std::string("is at Deviations.")
                         : "stays at " + level_or_unchecked(record.guideline_level) + ".");
            }
            else
            {
                coverage = "Carries " + layout::figure(record.findings.size()) + " of " +
                           layout::figure(record.guideline_findings) + of + record.guideline +
                           " and excuses none of them" +
                           ((record.category == "Mandatory")
                                ? std::string(": no record can excuse a Mandatory guideline.")
                                : "; the guideline stays at " +
                                      level_or_unchecked(record.guideline_level) + ".");
            }

            if (!record.overridden.empty())
            {
                coverage += " " + plural(record.overridden.size(), "finding", "findings") +
                            " it matched " + ((record.overridden.size() == 1U) ? "is" : "are") +
                            " governed by a later record for the same guideline.";
            }

            const Wrapped* sentence = wrapped({ own(body_semibold, coverage) }, x1 - x0);

            if (sentence == nullptr)
            {
                return false;
            }

            // ---- the left column: kind, anchor or scope, what it covers --------------
            const Unit lx0 = x0;
            const Unit lx1 = left_x1;

            add_label(left, "KIND", lx0, lx1, field + ": kind");

            const Wrapped* kind = wrapped(
                { own(value_style, (record.kind == "anchored") ? "anchored to one line"
                                   : (record.kind == "scoped") ? "scoped to part of the project"
                                                               : "whole project") },
                lx1 - lx0);

            if (kind == nullptr)
            {
                return false;
            }

            add_lines(left, kind, lx0, lx1, field + ": kind", 0);
            left.push_back(blank);

            if (record.kind == "anchored")
            {
                add_label(left, "ANCHOR", lx0, lx1, field + ": anchor");

                const Wrapped* anchor =
                    wrapped({ customer(location_bold, record.anchor_file + ":" +
                                                          std::to_string(record.anchor_line)) },
                            lx1 - lx0);
                const Wrapped* recorded =
                    wrapped({ record.recorded_text.empty()
                                  ? own(location_muted, "no text recorded")
                                  : customer(location_style, record.recorded_text) },
                            lx1 - lx0 - 4000);

                if ((anchor == nullptr) || (recorded == nullptr))
                {
                    return false;
                }

                add_lines(left, anchor, lx0, lx1, field + ": anchor", 0);
                add_lines(left, recorded, lx0, lx1, field + ": recorded text", 1);

                if (record.status == RecordStatus::Stale)
                {
                    const Wrapped* now =
                        wrapped({ own(cell_muted, "the line now reads:") }, lx1 - lx0);
                    const Wrapped* current = wrapped(
                        { customer(location_style, record.current_text) }, lx1 - lx0 - 4000);

                    if ((now == nullptr) || (current == nullptr))
                    {
                        return false;
                    }

                    add_lines(left, now, lx0, lx1, field + ": match", 0);
                    add_lines(left, current, lx0, lx1, field + ": current text", 1);
                }
                else
                {
                    const Wrapped* state =
                        wrapped({ own(cell_muted, (record.status == RecordStatus::Matched)
                                                      ? "matches the recorded text"
                                                      : "matches no finding") },
                                lx1 - lx0);

                    if (state == nullptr)
                    {
                        return false;
                    }

                    add_lines(left, state, lx0, lx1, field + ": match", 0);
                }
            }
            else
            {
                add_label(left, "SCOPE", lx0, lx1, field + ": scope");

                const Wrapped* scope =
                    wrapped({ (record.kind == "scoped")
                                  ? customer(location_style, record.scope)
                                  : own(cell_muted, "every file of the program") },
                            lx1 - lx0);

                if (scope == nullptr)
                {
                    return false;
                }

                add_lines(left, scope, lx0, lx1, field + ": scope", 0);
            }

            left.push_back(blank);
            add_label(left, "FINDINGS IT COVERS", lx0, lx1, field + ": covers");

            std::size_t       shown   = 0U;
            const Wrapped*    covered = nullptr;
            std::string       where;
            std::vector<Span> spans;

            for (const std::size_t index : record.findings)
            {
                if (c2_printed.count(index) == 0U)
                {
                    continue;
                }

                const TracedFinding& finding = evidence.traced[index];

                where = finding.file + ":" + std::to_string(finding.line) + ":" +
                        std::to_string(finding.column);
                spans = { customer(location_style, where),
                          own(location_muted,
                              nbsp + nbsp + "C.2." + std::to_string(index + 1U)) };

                if (finding.in_macro_definition)
                {
                    spans.push_back(own(cell_muted, " " + middle + " in macro definition"));
                }

                covered = wrapped(spans, lx1 - lx0);

                if (covered == nullptr)
                {
                    return false;
                }

                // Each line is a link to the row of C.2 it cites.
                for (k = 0U; k < covered->lines.size(); ++k)
                {
                    left.push_back(
                        [this, covered, k, lx0, lx1, field, index](uint32_t at) -> bool
                        {
                            line_of(*covered, k, field + ": covered finding", lx0, lx1, at,
                                    Align::Left);
                            link_last(1U, "C.2." + std::to_string(index + 1U));
                            return true;
                        });
                }

                ++shown;
            }

            if (record.findings.empty())
            {
                const Wrapped* none = wrapped({ own(cell_muted, "none") }, lx1 - lx0);

                if (none == nullptr)
                {
                    return false;
                }

                add_lines(left, none, lx0, lx1, field + ": covers", 0);
            }
            else if (shown < record.findings.size())
            {
                const Wrapped* more = wrapped(
                    { own(cell_muted, ellipsis + "and " +
                                          layout::figure(record.findings.size() - shown) +
                                          " more, listed in envy-ast-evidence.json") },
                    lx1 - lx0);

                if (more == nullptr)
                {
                    return false;
                }

                add_lines(left, more, lx0, lx1, field + ": covers", 0);
            }

            // ---- the right column: rationale and precautions -------------------------
            const Unit rx0 = right_x0;
            const Unit rx1 = x1;

            add_label(right,
                      shipped ? "RATIONALE " + middle + " " + ascii_upper(version::product()) +
                                    " WORDING"
                              : std::string("RATIONALE"),
                      rx0, rx1, field + ": rationale");

            const Style&   prose = shipped ? inherited_style : value_style;
            const Wrapped* rationale =
                wrapped({ record.rationale.empty()
                              ? own(cell_muted, "none recorded")
                              : customer(prose, shipped ? without_standard(record.rationale)
                                                        : record.rationale) },
                        rx1 - rx0);

            if (rationale == nullptr)
            {
                return false;
            }

            add_lines(right, rationale, rx0, rx1, field + ": rationale", shipped ? 2 : 0);
            right.push_back(blank);
            add_label(right, "PRECAUTIONS", rx0, rx1, field + ": precautions");

            const Wrapped* precautions =
                wrapped({ record.precautions.empty() ? own(cell_muted, "none recorded")
                                                     : customer(prose, record.precautions) },
                        rx1 - rx0);

            if (precautions == nullptr)
            {
                return false;
            }

            add_lines(right, precautions, rx0, rx1, field + ": precautions", shipped ? 2 : 0);

            // ---- the rows ------------------------------------------------------------
            block.rows.push_back(BlockRow{ 1U, blank });
            block.rows.push_back(
                BlockRow{ 2U, [this, &record, x0, x1, field](uint32_t at) -> bool
                          { return record_header(record, x0, x1, at + 1U, field); } });

            for (i = 0U; i < sentence->lines.size(); ++i)
            {
                block.rows.push_back(BlockRow{
                    1U, [this, sentence, i, x0, x1, field](uint32_t at) -> bool
                    {
                        line_of(*sentence, i, field + ": coverage", x0, x1, at, Align::Left);
                        return true;
                    } });
            }

            block.rows.push_back(BlockRow{ 1U, blank });

            for (i = 0U; i < std::max(left.size(), right.size()); ++i)
            {
                block.rows.push_back(BlockRow{ 1U, [&left, &right, i](uint32_t at) -> bool
                                               {
                                                   return ((i >= left.size()) || left[i](at)) &&
                                                          ((i >= right.size()) || right[i](at));
                                               } });
            }

            const std::size_t body_end = block.rows.size();

            block.rows.push_back(BlockRow{ 1U, blank });
            block.rows.push_back(BlockRow{
                1U, [this, x0, x1, field](uint32_t at) -> bool
                {
                    uint32_t used = 0U;

                    rule_above(x0, x1, at, Layout::hairline, palette::line);

                    return text({ own(small_style,
                                      "Not carried by this record: reason class " + middle +
                                          " use case " + middle + " raised by " + middle +
                                          " approver's role " + middle + " permit reference") },
                                field + ": not carried", x0, x1, at, 1U, Align::Left, used);
                } });

            // ---- the foot: the approval as recorded, or the plate ---------------------
            if (record.approved)
            {
                block.rows.push_back(BlockRow{
                    3U, [this, &record, in_force, x0, x1, field](uint32_t at) -> bool
                    {
                        const Unit        sign_x0 = x1 - Layout::mm10(600);
                        uint32_t          used    = 0U;
                        std::vector<Span> date;

                        if (record.approval_date_state == "valid")
                        {
                            date = { own(location_muted, record.approval_date) };
                        }
                        else if (record.approval_date_state == "unreadable")
                        {
                            date = { customer(location_muted, record.approval_date_as_written),
                                     own(cell_muted, " (not read as a date)") };
                        }
                        else
                        {
                            date = { own(cell_muted, "no date recorded") };
                        }

                        if (!text({ own(label_style, "APPROVAL AS RECORDED") },
                                  field + ": approval", x0, sign_x0 - 6000, at, 1U, Align::Left,
                                  used) ||
                            !text({ customer(body_semibold, record.approved_by) },
                                  field + ": approval", x0, sign_x0 - 6000, at + 1U, 1U,
                                  Align::Left, used) ||
                            !text(date, field + ": approval", x0, sign_x0 - 6000, at + 2U, 1U,
                                  Align::Left, used))
                        {
                            return false;
                        }

                        // A line to countersign only beside an approval that is in force:
                        // the paper says nothing the repository does not.
                        return !in_force ||
                               signature(sign_x0, x1, at, field + ": countersignature");
                    } });
            }

            if (!in_force)
            {
                std::vector<Span> plate = { own(
                    plate_bold, record.approved ? "This record excuses nothing. "
                                                : "No approval is recorded. This "
                                                  "record excuses nothing. ") };

                if (record.status == RecordStatus::Stale)
                {
                    plate.push_back(own(plate_style, "The approval is recorded and the line it "
                                                     "names has changed: anchor the record to "
                                                     "the line as it stands in "));
                    plate.push_back(customer(plate_style, document_name(record.document)));
                    plate.push_back(own(plate_style, " and issue this document again."));
                }
                else if (record.approved && (record.status == RecordStatus::Matched))
                {
                    plate.push_back(own(plate_style,
                                        record.findings.empty()
                                            ? "The approval is recorded, and every finding the "
                                              "record matched is governed by a later record "
                                              "for the same guideline."
                                            : "The approval is recorded, and the record "
                                              "excuses none of the findings it carries."));
                }
                else if (record.approved)
                {
                    plate.push_back(own(plate_style, "The approval is recorded, and the record "
                                                     "matches no finding in this run."));
                }
                else if (shipped)
                {
                    plate.push_back(own(plate_style, "It is inherited from "));
                    plate.push_back(customer(plate_style, document_name(record.document)));
                    plate.push_back(own(plate_style,
                                        " and read-only: to approve it, add a record of the "
                                        "project's own for the same guideline and issue this "
                                        "document again."));
                }
                else
                {
                    plate.push_back(own(plate_style, "Record the approver and the date in "));
                    plate.push_back(customer(plate_style, document_name(record.document)));
                    plate.push_back(own(plate_style, " and issue this document again."));
                }

                const Unit     inset = Layout::mm10(30);
                const Wrapped* words = wrapped(plate, x1 - x0 - (2 * inset));

                if (words == nullptr)
                {
                    return false;
                }

                block.rows.push_back(BlockRow{ 1U, blank });
                block.rows.push_back(BlockRow{
                    static_cast<uint32_t>(words->lines.size()),
                    [this, words, x0, x1, inset, field](uint32_t at) -> bool
                    {
                        const uint32_t n = static_cast<uint32_t>(words->lines.size());
                        std::size_t    k = 0U;

                        lay.canvas(page).stroke_rect(
                            x0, Layout::baseline(at + n - 1U) - 4000, x1 - x0,
                            (Layout::baseline(at) + 10000) -
                                (Layout::baseline(at + n - 1U) - 4000),
                            Layout::rule, palette::ink, Layout::dash_on, Layout::dash_off);

                        for (k = 0U; k < words->lines.size(); ++k)
                        {
                            line_of(*words, k, field + ": plate", x0 + inset, x1 - inset,
                                    at + static_cast<uint32_t>(k), Align::Left);
                        }

                        return true;
                    } });
            }

            block.rows.push_back(BlockRow{ 1U, blank });
            block.tail = block.rows.size() - body_end;

            return place_block(block, "Schedule B (continued)", Legend::None);
        }

        bool Composer::unmatched_table(const std::vector<const RecordEvidence*>& records)
        {
            uint32_t              lines = 0U;
            std::vector<BlockRow> rows;

            if (!paragraph(
                    { own(section_note,
                          "Rationale and precautions are not reprinted: the plan's digest "
                          "in E.2 identifies them. A record of the project's own that "
                          "matched nothing gets a full block, because it is a finding "
                          "against the process.") },
                    "Schedule B: note", Layout::text_left(), Layout::text_right(), line + 1U,
                    lines))
            {
                return false;
            }

            line += lines;

            const auto header = [this](uint32_t at)
            {
                uint32_t used = 0U;

                return text_in_columns({ own(label_style, "REF") }, "Schedule B", 1U, 1U, at,
                                       1U, Align::Left, used) &&
                       text_in_columns({ own(label_style, "GUIDELINE") }, "Schedule B", 2U, 2U,
                                       at, 1U, Align::Left, used) &&
                       text_in_columns({ own(label_style, "SOURCE") }, "Schedule B", 4U, 3U, at,
                                       1U, Align::Left, used) &&
                       text_in_columns({ own(label_style, "WHY IT COVERS NOTHING") },
                                       "Schedule B", 7U, 6U, at, 1U, Align::Left, used);
            };

            for (const RecordEvidence* record : records)
            {
                rows.push_back(BlockRow{
                    1U, [this, record](uint32_t at) -> bool
                    {
                        const std::string ref  = position(record->token);
                        uint32_t          used = 0U;
                        std::string       why;

                        switch (record->reason)
                        {
                        case UnmatchedReason::NoUnitOfLanguage:
                            why = std::string("no ") +
                                  (is_cpp_rule_id(record->rule_id) ? "C++" : "C") +
                                  " unit in this run";
                            break;
                        case UnmatchedReason::AnchorFileAbsent:
                            why = "the file its anchor names is not there";
                            break;
                        case UnmatchedReason::NotWhereItPoints:
                            why = "no finding where it points";
                            break;
                        case UnmatchedReason::NoFindingOfGuideline:
                        case UnmatchedReason::None:
                        default:
                            why = "no finding of this guideline";
                            break;
                        }

                        rule_above(Layout::text_left(), Layout::text_right(), at,
                                   Layout::hairline, palette::line);
                        document.add_destination(ref, page, Layout::baseline(at) + 14000);
                        document.add_outline(ref + separator + record->guideline, ref, 1U);

                        return text_in_columns({ own(location_bold, ref) }, "Schedule B: ref",
                                               1U, 1U, at, 1U, Align::Left, used) &&
                               text_in_columns({ own(location_style, record->guideline) },
                                               "Schedule B: guideline", 2U, 2U, at, 1U,
                                               Align::Left, used) &&
                               text_in_columns(
                                   { own(cell_muted, "inherited, "),
                                     customer(cell_muted, document_name(record->document)) },
                                   "Schedule B: source", 4U, 3U, at, 1U, Align::Left, used) &&
                               text_in_columns({ own(cell_style, why) }, "Schedule B: why", 7U,
                                               6U, at, 1U, Align::Left, used);
                    } });
            }

            return table(header, rows, "Schedule B (continued)", "Matched nothing (continued)",
                         Legend::None);
        }

        // ================================================================== Schedule C

        // The columns of a traced finding: Ref, Location, Guideline, Source line,
        // Record, Approval -- or, for a Mandatory finding, a tag spanning the last two.
        namespace trace_columns
        {
            Unit ref_x0()
            {
                return Layout::column_x(1U);
            }

            Unit location_x0()
            {
                return Layout::column_x(2U);
            }

            Unit guideline_x0()
            {
                return Layout::column_x(5U);
            }

            Unit source_x0()
            {
                return Layout::column_x(7U);
            }

            Unit record_x0()
            {
                return Layout::column_x(10U);
            }

            Unit approval_x0()
            {
                return Layout::column_x(11U);
            }
        } // namespace trace_columns

        BlockRow Composer::traced_row(const TracedFinding& finding, const std::string& ref,
                                      bool mandatory)
        {
            using namespace trace_columns;

            const std::string where = finding.file + ":" + std::to_string(finding.line) + ":" +
                                      std::to_string(finding.column);
            Wrapped           measured;
            uint32_t          height = finding.in_macro_definition ? 2U : 1U;

            if (wrap({ customer(location_style, where) }, "Schedule C",
                     guideline_x0() - location_x0() - 2000, measured))
            {
                height = std::max<uint32_t>(
                    height,
                    std::min<uint32_t>(2U, static_cast<uint32_t>(measured.lines.size())));
            }

            const RecordEvidence* record = nullptr;

            if (!finding.record.empty() && (by_token.count(finding.record) != 0U))
            {
                record = by_token.at(finding.record);
            }

            std::vector<Span> approval;

            std::string date;

            if (finding.state == "excused" && (record != nullptr))
            {
                // The approver on one line and the date under it: a name cut short
                // is the customer's text and may be; the date is never lost to it.
                approval = { customer(cell_style, record->approved_by) };
                date     = (record->approval_date_state == "valid") ? record->approval_date
                                                                    : std::string();
                height   = std::max(height, date.empty() ? 1U : 2U);
            }
            else if (finding.state == "proposed")
            {
                approval = { own(cell_italic, "nobody " + em_dash + " excuses nothing") };
            }
            else
            {
                approval = { own(cell_italic, "no record can excuse it") };
            }

            Wrapped approved;

            if (!mandatory && date.empty() &&
                wrap(approval, "Schedule C", Layout::text_right() - approval_x0(), approved))
            {
                height = std::max<uint32_t>(
                    height,
                    std::min<uint32_t>(2U, static_cast<uint32_t>(approved.lines.size())));
            }

            return BlockRow{
                height,
                [this, finding, ref, where, mandatory, approval, date,
                 height](uint32_t at) -> bool
                {
                    uint32_t used  = 0U;
                    Unit     width = 0;

                    rule_above(Layout::text_left(), Layout::text_right(), at, Layout::hairline,
                               palette::line);
                    document.add_destination(ref, page, Layout::baseline(at) + 14000);

                    if (!text({ own(location_bold, ref) }, "Schedule C: ref", ref_x0(),
                              location_x0() - 1500, at, 1U, Align::Left, used) ||
                        !text({ customer(location_style, where) }, "Schedule C: location",
                              location_x0(), guideline_x0() - 2000, at, height, Align::Left,
                              used) ||
                        !text({ own(location_style, finding.guideline) },
                              "Schedule C: guideline", guideline_x0(), source_x0() - 2000, at,
                              1U, Align::Left, used) ||
                        !text({ customer(source_style, finding.text) }, "Schedule C: source",
                              source_x0(), record_x0() - 2000, at, 1U, Align::Left, used))
                    {
                        return false;
                    }

                    if (finding.in_macro_definition &&
                        !text({ own(cell_muted, "in macro definition") }, "Schedule C: source",
                              source_x0(), record_x0() - 2000, at + 1U, 1U, Align::Left, used))
                    {
                        return false;
                    }

                    if (mandatory)
                    {
                        return lay.chip(page, record_x0(), Layout::baseline(at),
                                        Layout::text_right() - record_x0(),
                                        "CANNOT BE DEVIATED", Origin::Own, ChipKind::Reversed,
                                        palette::ink, "Schedule C: instrument", width, problem);
                    }

                    if (!text({ own(location_bold, token_text(finding.record)) },
                              "Schedule C: record", record_x0(), approval_x0() - 1000, at, 1U,
                              Align::Left, used))
                    {
                        return false;
                    }

                    link_last(used, position(finding.record));

                    if (!date.empty())
                    {
                        return text(approval, "Schedule C: approval", approval_x0(),
                                    Layout::text_right(), at, 1U, Align::Left, used) &&
                               text({ own(location_muted, date) }, "Schedule C: approval",
                                    approval_x0(), Layout::text_right(), at + 1U, 1U,
                                    Align::Left, used);
                    }

                    return text(approval, "Schedule C: approval", approval_x0(),
                                Layout::text_right(), at, height, Align::Left, used);
                }
            };
        }

        bool Composer::schedule_c()
        {
            using namespace trace_columns;

            const RecordStatement& s     = evidence.records_statement;
            uint32_t               lines = 0U;
            std::size_t            i     = 0U;
            std::vector<BlockRow>  rows;

            new_page("Schedule C");

            if (!heading("Schedule C" + separator + "Traced findings", "schedule-C",
                         "Schedule C" + separator + "Traced findings", 8U))
            {
                return false;
            }

            const auto header = [this](bool mandatory)
            {
                return [this, mandatory](uint32_t at) -> bool
                {
                    uint32_t used = 0U;

                    return text({ own(label_style, "REF") }, "Schedule C", ref_x0(),
                                location_x0() - 1500, at, 1U, Align::Left, used) &&
                           text({ own(label_style, "LOCATION") }, "Schedule C", location_x0(),
                                guideline_x0() - 2000, at, 1U, Align::Left, used) &&
                           text({ own(label_style, "GUIDELINE") }, "Schedule C", guideline_x0(),
                                source_x0() - 2000, at, 1U, Align::Left, used) &&
                           text({ own(label_style, "SOURCE LINE") }, "Schedule C", source_x0(),
                                record_x0() - 2000, at, 1U, Align::Left, used) &&
                           (mandatory ? text({ own(label_style, "INSTRUMENT") }, "Schedule C",
                                             record_x0(), Layout::text_right(), at, 1U,
                                             Align::Left, used)
                                      : (text({ own(label_style, "RECORD") }, "Schedule C",
                                              record_x0(), approval_x0() - 1000, at, 1U,
                                              Align::Left, used) &&
                                         text({ own(label_style, "APPROVAL") }, "Schedule C",
                                              approval_x0(), Layout::text_right(), at, 1U,
                                              Align::Left, used)));
                };
            };

            // ---- C.1 -----------------------------------------------------------------
            if (!group_heading("C.1" + separator + "Mandatory findings",
                               layout::figure(evidence.mandatory.size()), "C.1", 4U))
            {
                return false;
            }

            if (evidence.mandatory.empty())
            {
                if (!text_in_columns(
                        { own(value_muted, "None: no Mandatory finding in this run.") },
                        "Schedule C", 1U, 12U, line + 1U, 1U, Align::Left, lines))
                {
                    return false;
                }

                line += 1U;
            }
            else
            {
                for (i = 0U; i < evidence.mandatory.size(); ++i)
                {
                    rows.push_back(traced_row(evidence.mandatory[i],
                                              "C.1." + std::to_string(i + 1U), true));
                }

                if (!table(header(true), rows, "Schedule C (continued)",
                           "C.1" + separator + "Mandatory findings (continued)", Legend::None))
                {
                    return false;
                }
            }

            // ---- C.2 -----------------------------------------------------------------
            rows.clear();

            if (!group_heading("C.2" + separator + "Every finding that carries a record",
                               layout::figure(evidence.traced.size()), "C.2", 4U))
            {
                return false;
            }

            // Every finding an approved record excuses is printed; of those a proposal
            // alone carries, at most fifty a record, and the JSON lists the rest.
            std::map<std::string, std::size_t> left_out;

            for (i = 0U; i < evidence.traced.size(); ++i)
            {
                if (c2_printed.count(i) == 0U)
                {
                    ++left_out[evidence.traced[i].record];
                    continue;
                }

                rows.push_back(
                    traced_row(evidence.traced[i], "C.2." + std::to_string(i + 1U), false));
            }

            if (rows.empty())
            {
                if (!text_in_columns({ own(value_muted, "None: no finding carries a record.") },
                                     "Schedule C", 1U, 12U, line + 1U, 1U, Align::Left, lines))
                {
                    return false;
                }

                line += 1U;
            }
            else if (!table(header(false), rows, "Schedule C (continued)",
                            "C.2" + separator +
                                "Every finding that carries a record (continued)",
                            Legend::None))
            {
                return false;
            }

            for (const auto& [token, count] : left_out)
            {
                if ((line + 1U) > content_limit)
                {
                    new_page("Schedule C (continued)");
                }

                if (!text_in_columns(
                        { own(cell_muted, ellipsis + "and " + layout::figure(count) +
                                              " more carrying " + token_text(token) +
                                              ", listed in envy-ast-evidence.json") },
                        "Schedule C: left out", 1U, 12U, line + 1U, 1U, Align::Left, lines))
                {
                    return false;
                }

                line += 1U;
            }

            // The tie to Statement 2, against counts rather than printed rows.
            uint32_t required = 0U;
            uint32_t advisory = 0U;

            for (const StandardEvidence& standard : evidence.standards)
            {
                for (const GuidelineStatus& status : standard.guidelines)
                {
                    if (status.plan_category == "Advisory")
                    {
                        advisory += status.uncovered;
                    }
                    else if (status.plan_category == "Required")
                    {
                        required += status.uncovered;
                    }
                }
            }

            if ((line + 4U) > content_limit)
            {
                new_page("Schedule C (continued)");
            }

            if (!text_in_columns(
                    { own(small_style, layout::figure(s.excused) + " excused + " +
                                           layout::figure(s.not_excused) + " not excused = " +
                                           layout::figure(s.findings_with_record) + separator +
                                           "agrees with Statement 2.") },
                    "Schedule C: the check line", 1U, 12U, line + 2U, 1U, Align::Left, lines) ||
                !paragraph({ own(section_note,
                                 layout::figure(required) + " Required and " +
                                     layout::figure(advisory) +
                                     " Advisory findings carry no record. They are counted per "
                                     "guideline in Schedule D and listed in envy-ast.sarif, "
                                     "identified in E.2.") },
                           "Schedule C: the rest", Layout::text_left(), Layout::text_right(),
                           line + 3U, lines))
            {
                return false;
            }

            line += 2U + lines;

            return true;
        }

        // ================================================================== Schedule D

        std::vector<std::string> Composer::references(const StandardEvidence& standard,
                                                      const GuidelineStatus&  status) const
        {
            std::vector<std::pair<std::size_t, std::string>>   records;
            std::vector<std::string>                           out;
            std::map<std::string, std::size_t>::const_iterator found;
            std::size_t                                        i = 0U;

            (void)standard;

            for (const std::string& token : status.records)
            {
                found = positions.find(token);

                records.emplace_back((found == positions.end()) ? 0U : found->second, token);
            }

            std::sort(records.begin(), records.end());

            for (const auto& [at, token] : records)
            {
                out.push_back(token_text(token));
            }

            for (i = evidence.moves.size(); i > 0U; --i)
            {
                if ((evidence.moves[i - 1U].rule_id == status.rule_id) &&
                    evidence.moves[i - 1U].effective)
                {
                    out.push_back("A." + std::to_string(i));
                    break;
                }
            }

            // A guideline checked only in part points at E.4, which says which part its
            // level is about.
            if (status.checked_in_part)
            {
                out.push_back("E.4");
            }

            if ((status.plan_category == "Mandatory") && (status.findings > 0U))
            {
                out.push_back("C.1");
            }

            return out;
        }

        uint32_t Composer::token_lines(const std::vector<std::string>& refs, Unit width,
                                       const Style& s)
        {
            Unit     x     = 0;
            Unit     w     = 0;
            uint32_t lines = 1U;

            for (const std::string& ref : refs)
            {
                if (!lay.measure({ own(s, ref) }, "a reference", w, problem))
                {
                    return lines;
                }

                if ((x > 0) && ((x + w) > width))
                {
                    ++lines;
                    x = 0;
                }

                x += w + 4000;
            }

            return lines;
        }

        bool Composer::tokens(const std::vector<std::string>& refs, Unit x0, Unit x1,
                              uint32_t at, const Style& s, const std::string& field,
                              uint32_t& lines)
        {
            Unit     x    = x0;
            Unit     w    = 0;
            uint32_t used = 0U;

            lines = 1U;

            for (const std::string& ref : refs)
            {
                if (!lay.measure({ own(s, ref) }, field, w, problem))
                {
                    return false;
                }

                if ((x > x0) && ((x + w) > x1))
                {
                    ++lines;
                    x = x0;
                }

                if (!text({ own(s, ref) }, field, x, std::min(x1, x + w + 500), at + lines - 1U,
                          1U, Align::Left, used))
                {
                    return false;
                }

                link_last(used, note_destination(ref));
                x += w + 4000;
            }

            return true;
        }

        // The columns of an exception row. The design puts the four counts in
        // columns 4-8 and the level in 9-10, and its word for the last count,
        // UNCOVERED, is 50.1 pt at the label style where a fifth of columns 4-8
        // leaves 45.5: the counts take 24 pt more out of the level's cells, whose
        // widest word, Deviations, is 38.2 pt of the 49.9 left to it.
        namespace exception_columns
        {
            constexpr Unit widen = 24000;

            Unit slot()
            {
                return (Layout::columns_width(5U) + widen) / 4;
            }

            Unit level_x0()
            {
                return Layout::column_x(9U) + widen - 3000;
            }

            Unit level_x1()
            {
                return Layout::column_x(9U) + Layout::columns_width(2U);
            }
        } // namespace exception_columns

        BlockRow Composer::exception_row(const StandardEvidence& standard,
                                         const GuidelineStatus&  status)
        {
            const Unit  slot   = exception_columns::slot();
            const Unit  fx     = Layout::column_x(4U);
            const bool  gap    = (status.level == GuidelineLevel::NotChecked);
            uint32_t    height = 1U;
            std::string reason;
            Wrapped     measured;

            if (gap)
            {
                // A guideline withheld whole on one unit carries no reason of its own; one
                // withheld whole where a unit was not analysed carries its own.
                reason = ((status.not_checked == NotCheckedCause::Withheld) &&
                          !status.withheld_in_part && status.reason.empty())
                             ? std::string("withheld: on a single unit this guideline answers "
                                           "from the absence of a reference, which one unit "
                                           "cannot show")
                             : status.reason;

                if (wrap({ own(cell_muted, reason) }, "Schedule D",
                         Layout::column_x(9U) - fx - 3000, measured))
                {
                    height =
                        std::max<uint32_t>(1U, static_cast<uint32_t>(measured.lines.size()));
                }
            }

            const std::vector<std::string> refs = references(standard, status);

            if (!gap)
            {
                height = std::max(
                    height,
                    token_lines(refs, Layout::text_right() - Layout::column_x(11U) - 10000,
                                row_mono));
            }

            return BlockRow{
                height,
                [this, &status, gap, reason, refs, slot, fx](uint32_t at) -> bool
                {
                    const std::string field = "exception " + status.rule_id;
                    uint32_t          used  = 0U;
                    Unit              width = 0;
                    std::size_t       k     = 0U;
                    Style             counted;

                    rule_above(Layout::text_left(), Layout::text_right(), at, Layout::hairline,
                               palette::line);

                    if (!text_in_columns({ own(location_bold, status.guideline) },
                                         field + ": guideline", 1U, 2U, at, 1U, Align::Left,
                                         used) ||
                        !mark(Layout::column_x(3U), at, status.plan_category,
                              status.published_category, field + ": mark"))
                    {
                        return false;
                    }

                    glyph(Layout::column_x((gap ? 10U : 11U)), at, status.method);

                    if (gap)
                    {
                        Wrapped words;

                        if (!wrap({ own(cell_muted, reason) }, field + ": reason",
                                  Layout::column_x(9U) - fx - 3000, words))
                        {
                            return false;
                        }

                        for (k = 0U; k < words.lines.size(); ++k)
                        {
                            line_of(words, k, "guideline " + status.rule_id + ": reason", fx,
                                    Layout::column_x(9U) - 3000, at + static_cast<uint32_t>(k),
                                    Align::Left);
                        }

                        lay.hatch(page, Box{ exception_columns::level_x0(),
                                             Layout::baseline(at) - 2500,
                                             Layout::column_x(10U) - 2000,
                                             Layout::baseline(at) + 7500 });

                        // No procedure is recorded for any guideline (the design's open
                        // decision 1): reversed where it blocks a claim, hatched where it
                        // does not.
                        if (status.plan_category == "Advisory")
                        {
                            return absent(field + ": procedure", Layout::column_x(10U) + 10000,
                                          Layout::text_right(), at, "none recorded");
                        }

                        return lay.chip(page, Layout::column_x(10U) + 10000,
                                        Layout::baseline(at),
                                        Layout::text_right() - Layout::column_x(10U) - 10000,
                                        "NO PROCEDURE", Origin::Own, ChipKind::Reversed,
                                        palette::ink, field + ": procedure", width, problem);
                    }

                    const bool        withdrawn = (status.level == GuidelineLevel::Disapplied);
                    const bool        blocks = (status.level == GuidelineLevel::Violations) &&
                                               (status.plan_category != "Advisory");
                    const std::string values[4] = {
                        withdrawn ? en_dash : layout::figure(status.findings),
                        withdrawn ? en_dash : cell_figure(status.excused, false),
                        withdrawn ? en_dash : cell_figure(status.proposed_only, false),
                        withdrawn ? en_dash : cell_figure(status.uncovered, false)
                    };

                    // A count at 7.5 pt, or at the minimum 6.5 pt when it has more figures
                    // than its slot holds at 7.5: no count the model can hold is refused.
                    for (k = 0U; k < 4U; ++k)
                    {
                        counted = withdrawn ? location_muted
                                  : ((k == 3U) && blocks && (status.uncovered > 0U))
                                      ? location_bold
                                      : location_style;

                        if (!lay.measure({ own(counted, values[k]) }, field, width, problem))
                        {
                            return false;
                        }

                        if (width > (slot - 3000))
                        {
                            counted.size = 6500;
                        }

                        if (!text({ own(counted, values[k]) }, field + ": a count",
                                  fx + (static_cast<Unit>(k) * slot),
                                  fx + (static_cast<Unit>(k + 1U) * slot) - 3000, at, 1U,
                                  Align::Right, used))
                        {
                            return false;
                        }
                    }

                    return text({ own(cell_semibold, level_word(status.level)) },
                                field + ": level", exception_columns::level_x0(),
                                exception_columns::level_x1(), at, 1U, Align::Left, used) &&
                           tokens(refs, Layout::column_x(11U) + 10000, Layout::text_right(), at,
                                  row_mono, field + ": refs", used);
                }
            };
        }

        bool Composer::schedule_d()
        {
            const Unit  slot      = exception_columns::slot();
            const Unit  fx        = Layout::column_x(4U);
            uint32_t    lines     = 0U;
            std::size_t g         = 0U;
            std::size_t total     = 0U;
            uint32_t    compliant = 0U;
            std::string appendix;

            const GuidelineStatus*              found = nullptr;
            std::vector<const GuidelineStatus*> statuses;
            std::vector<BlockRow>               rows;

            new_page("Schedule D", Legend::Glyphs);

            for (const StandardEvidence& standard : evidence.standards)
            {
                compliant += standard.compliant;
            }

            if (!heading("Schedule D" + separator + "Guideline exceptions", "schedule-D",
                         "Schedule D" + separator + "Guideline exceptions", 8U) ||
                !paragraph(
                    { own(section_note,
                          "Every guideline that is not plainly Compliant, in the order an "
                          "assessor acts on them. The other " +
                              layout::figure(compliant) + " are Compliant and listed in " +
                              ((evidence.standards.size() > 1U)
                                   ? std::string("Appendices 1 and 2.")
                                   : std::string("Appendix 1."))) },
                    "Schedule D: note", Layout::text_left(), Layout::text_right(), line + 1U,
                    lines))
            {
                return false;
            }

            line += lines;

            const std::string titles[7] = {
                "D.1" + separator + "Mandatory or Required, not checked by " +
                    version::product(),
                "D.2" + separator + "Mandatory, with violations",
                "D.3" + separator + "Required, with violations",
                "D.4" + separator + "Advisory, with violations",
                "D.5" + separator + "Deviations",
                "D.6" + separator + "Disapplied by the plan",
                "D.7" + separator + "Advisory, not checked by " + version::product()
            };

            const auto header = [this, slot, fx](uint32_t at) -> bool
            {
                const char* const counts[4] = { "FOUND", "EXCUSED", "PROPOSED", "UNCOVERED" };
                uint32_t          used      = 0U;
                std::size_t       k         = 0U;

                if (!text_in_columns({ own(label_style, "GUIDELINE") }, "Schedule D", 1U, 2U,
                                     at, 1U, Align::Left, used) ||
                    !text_in_columns({ own(label_style, "CAT.") }, "Schedule D", 3U, 1U, at, 1U,
                                     Align::Left, used) ||
                    !text({ own(label_style, "LEVEL") }, "Schedule D",
                          exception_columns::level_x0(), exception_columns::level_x1(), at, 1U,
                          Align::Left, used) ||
                    !text_in_columns({ own(label_style, "METHOD " + middle + " REFS") },
                                     "Schedule D", 11U, 2U, at, 1U, Align::Left, used))
                {
                    return false;
                }

                for (k = 0U; k < 4U; ++k)
                {
                    if (!text({ own(label_style, counts[k]) }, "Schedule D",
                              fx + (static_cast<Unit>(k) * slot),
                              fx + (static_cast<Unit>(k + 1U) * slot) - 3000, at, 1U,
                              Align::Right, used))
                    {
                        return false;
                    }
                }

                return true;
            };

            for (g = 0U; g < 7U; ++g)
            {
                total = 0U;

                for (const StandardEvidence& standard : evidence.standards)
                {
                    total += exception_group(standard.exceptions, g).size();
                }

                if (!group_heading(titles[g], layout::figure(total),
                                   "D." + std::to_string(g + 1U), 4U))
                {
                    return false;
                }

                if (total == 0U)
                {
                    if (!text_in_columns({ own(value_muted, "none") }, "Schedule D", 1U, 12U,
                                         line + 1U, 1U, Align::Left, lines))
                    {
                        return false;
                    }

                    line += 1U;
                    continue;
                }

                for (const StandardEvidence& standard : evidence.standards)
                {
                    statuses.clear();
                    rows.clear();

                    for (const std::string& rule_id : exception_group(standard.exceptions, g))
                    {
                        found = find_guideline(standard, rule_id);

                        if (found != nullptr)
                        {
                            statuses.push_back(found);
                        }
                    }

                    if (statuses.empty())
                    {
                        continue;
                    }

                    std::stable_sort(statuses.begin(), statuses.end(),
                                     [](const GuidelineStatus* lhs, const GuidelineStatus* rhs)
                                     {
                                         return guideline_sort_key(lhs->guideline) <
                                                guideline_sort_key(rhs->guideline);
                                     });

                    if (evidence.standards.size() > 1U)
                    {
                        if ((line + 3U) > content_limit)
                        {
                            new_page("Schedule D (continued)", Legend::Glyphs);
                        }

                        if (!text_in_columns(
                                { own(value_muted, standard.name + separator +
                                                       layout::figure(statuses.size())) },
                                "Schedule D", 1U, 12U, line + 1U, 1U, Align::Left, lines))
                        {
                            return false;
                        }

                        line += 1U;
                    }

                    for (const GuidelineStatus* status : statuses)
                    {
                        rows.push_back(exception_row(standard, *status));
                    }

                    if (!table(header, rows, "Schedule D (continued)",
                               titles[g] + " (continued)", Legend::Glyphs))
                    {
                        return false;
                    }
                }
            }

            for (const StandardEvidence& standard : evidence.standards)
            {
                if ((line + 2U) > content_limit)
                {
                    new_page("Schedule D (continued)", Legend::Glyphs);
                }

                appendix = (&standard == &evidence.standards.front()) ? "1" : "2";

                if (!text_in_columns(
                        { own(section_note, layout::figure(standard.compliant) +
                                                " guidelines of " + standard.name +
                                                " are Compliant: Appendix " + appendix + ".") },
                        "Schedule D: the rest", 1U, 12U, line + 2U, 1U, Align::Left, lines))
                {
                    return false;
                }

                link_last(lines, "appendix-" + appendix);
                line += 2U;
            }

            return true;
        }

        // ================================================================== Schedule E

        bool Composer::tool_and_digests()
        {
            const Unit label_x1 = Layout::column_x(4U) - 2000;
            const Unit value_x0 = Layout::column_x(4U);
            const Unit value_x1 = Layout::column_x(8U) - 2000;
            const Unit note_x0  = Layout::column_x(8U);
            const Unit note_x1  = Layout::text_right();
            uint32_t   lines    = 0U;
            Unit       width    = 0;

            // ---- E.1 -------------------------------------------------------------------
            if (!group_heading("E.1" + separator + "Tool", "", "E.1", 6U))
            {
                return false;
            }

            const auto row = [this, label_x1, value_x0, value_x1, note_x0,
                              note_x1](const std::string& label, const std::vector<Span>& value,
                                       const std::vector<Span>& note) -> bool
            {
                uint32_t       used = 0U;
                uint32_t       most = 1U;
                const uint32_t at   = line + 1U;

                rule_above(Layout::text_left(), Layout::text_right(), at, Layout::hairline,
                           palette::line);

                if (!text({ own(label_style, label) }, "Schedule E", Layout::text_left(),
                          label_x1, at, 1U, Align::Left, used) ||
                    !text(value, "Schedule E", value_x0, value_x1, at, 2U, Align::Left, used))
                {
                    return false;
                }

                most = std::max(most, used);

                if (!note.empty())
                {
                    if (!text(note, "Schedule E", note_x0, note_x1, at, 2U, Align::Left, used))
                    {
                        return false;
                    }

                    most = std::max(most, used);
                }

                line = at + most - 1U;

                return true;
            };

            if (!row("ANALYSER",
                     { own(value_style, version::product() + " "),
                       own(value_mono, version::tool()) },
                     std::vector<Span>()))
            {
                return false;
            }

            if (!row("PARSER", { own(value_style, "Clang/LLVM " + version::clang()) },
                     { own(cell_muted, "statically linked") }))
            {
                return false;
            }

            for (const StandardEvidence& standard : evidence.standards)
            {
                if (!row("CATALOG",
                         { own(value_style, standard.name + ", " +
                                                layout::figure(standard.catalogued) + " of " +
                                                layout::figure(standard.published)) },
                         { own(cell_muted,
                               layout::figure(standard.detected) + " checked by " +
                                   version::product() + ", " +
                                   layout::figure(standard.catalogued - standard.detected) +
                                   " not checked" +
                                   (standard.uncatalogued.empty()
                                        ? std::string()
                                        : ", " +
                                              layout::figure(static_cast<int64_t>(
                                                  standard.uncatalogued.size())) +
                                              " not catalogued")) }))
                {
                    return false;
                }
            }

            // ---- E.2 -------------------------------------------------------------------
            if (!group_heading("E.2" + separator + "Inputs and outputs", "", "E.2", 8U))
            {
                return false;
            }

            const auto role_name = [](const DigestRow& digest)
            {
                if (digest.role == "compilation-database")
                {
                    return std::string("COMPILATION DATABASE");
                }

                if (digest.role == "configuration")
                {
                    return std::string("ANALYSER CONFIGURATION");
                }

                if (digest.role == "plan")
                {
                    return is_shipped_document(digest.name) ? std::string("PLAN, SHIPPED")
                                                            : std::string("PLAN, PROJECT");
                }

                if (digest.role == "deviations")
                {
                    return std::string("DEVIATIONS FILE");
                }

                if (digest.role == "catalog")
                {
                    return std::string("CATALOG, SHIPPED");
                }

                if (digest.role == "sarif")
                {
                    return std::string("FINDINGS");
                }

                return ascii_upper(digest.role);
            };

            const auto digest_row = [this, label_x1, value_x0, value_x1, note_x0,
                                     note_x1](const std::string& role, const std::string& name,
                                              const std::string& sha256,
                                              const std::string& remark) -> bool
            {
                uint32_t    used = 0U;
                uint32_t    most = 2U;
                std::string first;
                std::string second;
                std::size_t k = 0U;

                for (k = 0U; k < sha256.size(); k += 4U)
                {
                    ((k < 32U) ? first : second) +=
                        ((k % 32U) == 0U ? std::string() : std::string(" ")) +
                        sha256.substr(k, 4U);
                }

                const uint32_t need = remark.empty() ? 2U : 3U;

                if ((line + need) > content_limit)
                {
                    new_page("Schedule E (continued)");
                }

                const uint32_t at = line + 1U;

                rule_above(Layout::text_left(), Layout::text_right(), at, Layout::hairline,
                           palette::line);

                if (!text({ own(label_style, role) }, "Schedule E: digest", Layout::text_left(),
                          label_x1, at, 2U, Align::Left, used) ||
                    !text({ is_shipped_document(name)
                                ? own(location_style, document_name(name) + " (shipped)")
                                : customer(location_style, name) },
                          "Schedule E: digest", value_x0, value_x1, at, 2U, Align::Left,
                          used) ||
                    !text({ own(digest_style, first) }, "Schedule E: digest", note_x0, note_x1,
                          at, 1U, Align::Left, used) ||
                    !text({ own(digest_style, second) }, "Schedule E: digest", note_x0, note_x1,
                          at + 1U, 1U, Align::Left, used))
                {
                    return false;
                }

                if (!remark.empty())
                {
                    if (!text({ own(cell_muted, remark) }, "Schedule E: digest", note_x0,
                              note_x1, at + 2U, 1U, Align::Left, used))
                    {
                        return false;
                    }

                    most = 3U;
                }

                line = at + most - 1U;

                return true;
            };

            for (const DigestRow& digest : evidence.digests)
            {
                if (!digest_row(role_name(digest), digest.name, digest.sha256, ""))
                {
                    return false;
                }
            }

            if (!digest_row("EVIDENCE, FOR MACHINES", "envy-ast-evidence.json",
                            inputs.json_sha256,
                            "not part of the document ID: this file carries it"))
            {
                return false;
            }

            if (!paragraph({ own(small_style, "Document "),
                             own(note_style, evidence.document_id),
                             own(small_style,
                                 " = the first 12 hexadecimal digits of SHA-256 over the role, "
                                 "name and digest of every row above but the last. The "
                                 "database and envy-ast.sarif name files by absolute path, so "
                                 "the same inputs give the same ID in the same place, and not "
                                 "in another checkout.") },
                           "Schedule E: the ID", Layout::text_left(), Layout::text_right(),
                           line + 1U, lines))
            {
                return false;
            }

            line += lines;

            // ---- E.3 -------------------------------------------------------------------
            std::string command;

            for (const std::string& argument : evidence.invocation)
            {
                command += (command.empty() ? std::string() : std::string(" ")) + argument;
            }

            Wrapped invocation;

            if (!wrap({ customer(location_style, command) }, "Schedule E: invocation",
                      Layout::text_right() - Layout::text_left() - Layout::mm10(60),
                      invocation) ||
                !group_heading("E.3" + separator + "Invocation", "", "E.3",
                               1U + static_cast<uint32_t>(invocation.lines.size())))
            {
                return false;
            }

            std::size_t k  = 0U;
            uint32_t    at = 0U;

            for (k = 0U; k < invocation.lines.size(); ++k)
            {
                if ((line + 1U) > content_limit)
                {
                    new_page("Schedule E (continued)");
                }

                at = line + 1U;

                lay.canvas(page).fill_rect(Layout::text_left(), Layout::baseline(at) - 3500,
                                           Layout::text_right() - Layout::text_left(), 12000,
                                           palette::raised);
                line_of(invocation, k, "Schedule E: invocation",
                        Layout::text_left() + Layout::mm10(30),
                        Layout::text_right() - Layout::mm10(30), at, Align::Left);
                line = at;
            }

            return true;
        }

        bool Composer::scope_part(Unit x0, Unit x1, uint32_t at, uint32_t& used, bool measure)
        {
            const Unit           value_x0 = x0 + Layout::mm10(250);
            const EvidenceScope& scope    = evidence.scope;
            uint32_t             lines    = 0U;
            uint32_t             row      = at;
            std::vector<std::pair<std::string, std::vector<Span>>> rows;

            std::string units =
                plural(scope.c_units, "C unit", "C units") + separator +
                ((scope.cpp_units == 0U) ? std::string("no C++")
                                         : plural(scope.cpp_units, "C++ unit", "C++ units")) +
                separator + plural(scope.parse_failures, "parse failure", "parse failures") +
                separator + layout::figure(scope.faulted_units.size()) + " faulted";

            if (scope.skipped_units > 0U)
            {
                units += separator + layout::figure(scope.skipped_units) +
                         " in neither language, skipped";
            }

            rows.push_back({ "UNITS", { own(cell_style, units) } });

            if (scope.excludes.empty() && scope.no_report.empty())
            {
                rows.push_back(
                    { "LEFT OUT",
                      { own(cell_style, "nothing: no --exclude, no --no-report") } });
            }
            else
            {
                std::vector<Span> left_out;

                for (const std::string& filter : scope.excludes)
                {
                    left_out.push_back(own(cell_style, left_out.empty() ? "" : "; "));
                    left_out.push_back(own(cell_style, "excluded "));
                    left_out.push_back(customer(location_style, filter));
                }

                for (const std::string& filter : scope.no_report)
                {
                    left_out.push_back(own(cell_style, left_out.empty() ? "" : "; "));
                    left_out.push_back(own(cell_style, "not reported "));
                    left_out.push_back(customer(location_style, filter));
                }

                left_out.push_back(own(cell_muted, " " + em_dash + " outside this evidence"));
                rows.push_back({ "LEFT OUT", left_out });
            }

            rows.push_back({ "NOT JUDGED",
                             { own(cell_style, "system headers; findings are reported in "
                                               "every other file") } });

            // How a guideline is named in E.4: by its reference, found in whichever
            // standard holds it.
            const auto guideline_name = [this](const std::string& rule_id)
            {
                std::string            name   = rule_id;
                const GuidelineStatus* status = nullptr;

                for (const StandardEvidence& standard : evidence.standards)
                {
                    status = find_guideline(standard, rule_id);

                    if (status != nullptr)
                    {
                        name = status->guideline;
                    }
                }

                return name;
            };

            std::string withheld;

            if (!scope.withheld_rules.empty())
            {
                std::string names;
                std::string parts;
                std::string name;
                std::string answered;

                for (const std::string& rule_id : scope.withheld_rules)
                {
                    name = guideline_name(rule_id);

                    // A rule withheld only in part is named with the part it
                    // checked.
                    answered.clear();
                    for (const PartlyAnsweredRule& part : scope.withheld_in_part)
                    {
                        if (part.rule_id == rule_id)
                        {
                            answered = part.answered;
                        }
                    }

                    if (answered.empty())
                    {
                        names += (names.empty() ? std::string() : std::string(", ")) + name;
                    }
                    else
                    {
                        parts += (parts.empty() ? std::string() : std::string("; ")) + name +
                                 " only for " + answered;
                    }
                }

                if (!names.empty())
                {
                    withheld = "a single-unit run cannot check " + names;
                }

                if (!parts.empty())
                {
                    withheld +=
                        withheld.empty() ? "a single-unit run checks " : ", and checks ";
                    withheld += parts;
                }
            }

            if (!withheld.empty())
            {
                rows.push_back({ "WITHHELD", { own(cell_style, withheld) } });
            }

            // And what a run holding a unit the compiler could not build whole withheld
            // -- said of the run, an object of external linkage being withheld in every
            // unit of it: a row for each standard and part, the guidelines that share
            // one named together, so that every row fits its three lines. A RECOVERED
            // parse, because that is the run the row is printed for: a run whose parse
            // failed with no tree to recover -- a source missing from disk -- withholds
            // what a unit not analysed withholds, said in rows of its own the same way,
            // a guideline it answers nothing of named as one such a run cannot check.
            const std::pair<const std::vector<PartlyAnsweredRule>*, const char*>
                withheld_runs[] = {
                    { &scope.withheld_in_recovered, "a run with a recovered parse" },
                    { &scope.withheld_not_analysed, "a run with a unit not analysed" }
                };

            for (const auto& run : withheld_runs)
            {
                if (run.first->empty())
                {
                    continue;
                }

                std::vector<std::tuple<std::size_t, std::string, std::vector<std::string>>>
                                       groups;
                std::string            recovered;
                std::size_t            index    = 0U;
                std::size_t            standard = 0U;
                const GuidelineStatus* status   = nullptr;

                for (const PartlyAnsweredRule& part : *run.first)
                {
                    standard = 0U;
                    for (index = 0U; index < evidence.standards.size(); ++index)
                    {
                        status = find_guideline(evidence.standards[index], part.rule_id);
                        if (status != nullptr)
                        {
                            standard = index;
                        }
                    }

                    for (index = 0U; index < groups.size(); ++index)
                    {
                        if ((std::get<0>(groups[index]) == standard) &&
                            (std::get<1>(groups[index]) == part.answered))
                        {
                            break;
                        }
                    }

                    if (index == groups.size())
                    {
                        groups.emplace_back(standard, part.answered,
                                            std::vector<std::string>());
                    }

                    std::get<2>(groups[index]).push_back(guideline_name(part.rule_id));
                }

                for (const auto& group : groups)
                {
                    const std::vector<std::string>& names = std::get<2>(group);

                    recovered = std::string(run.second) +
                                (std::get<1>(group).empty() ? " cannot check " : " checks ");
                    for (index = 0U; index < names.size(); ++index)
                    {
                        recovered += (index == 0U)                  ? std::string()
                                     : (index + 1U == names.size()) ? std::string(" and ")
                                                                    : std::string(", ");
                        recovered += names[index];
                    }

                    if (!std::get<1>(group).empty())
                    {
                        recovered += " only for " + std::get<1>(group);
                    }

                    rows.push_back({ "WITHHELD", { own(cell_style, recovered) } });
                }
            }

            // A guideline checked, and given its level, over part of what it covers -- Rule
            // 2.5 without --unused-header-macros, and MISRA C++ Rules 6.4.3, 7.0.5, 7.0.6 and
            // 28.6.2 on a run holding C++ (75.3).
            std::string            in_part;
            const GuidelineStatus* in_part_status = nullptr;

            for (const CheckedInPart& part : scope.checked_in_part)
            {
                in_part = part.rule_id;

                for (const StandardEvidence& standard : evidence.standards)
                {
                    in_part_status = find_guideline(standard, part.rule_id);

                    if (in_part_status != nullptr)
                    {
                        in_part = in_part_status->guideline;
                    }
                }

                rows.push_back({ "IN PART",
                                 { own(cell_style, in_part + " checks " + part.checked +
                                                       ", not " + part.not_checked) } });
            }

            if (scope.direct_sources)
            {
                rows.push_back({ "SOURCES",
                                 { own(cell_style, "named on the command line, with no "
                                                   "compilation database") } });
            }

            rows.push_back(
                { "BOOLEAN",
                  scope.boolean_type.empty()
                      ? std::vector<Span>{ own(cell_style, "no project Boolean type declared") }
                      : std::vector<Span>{
                            customer(location_style, scope.boolean_type),
                            own(cell_style, ", treated as essentially Boolean") } });
            rows.push_back({ "COUNTS",
                             { own(cell_style, "the published-category counts of Statement 1 "
                                               "are computed in the same run") } });

            // A row holds three lines. A statement of what a guideline checks in part names
            // what it leaves out, and is envy-ast's own wording, which may not be cut, so it
            // is given eight: Rule 6.4.3's needs seven.
            uint32_t most = 0U;

            scope_continued = false;

            for (const auto& [label, value] : rows)
            {
                most = (label == "IN PART") ? 8U : 3U;

                // **A row that would run past the last baseline content may use goes on
                // the next page**, and the rest of E.4 with it. The table grows with the
                // run -- a row for each part of a guideline a run withheld or checked in
                // part, of either standard -- and E.4 beside E.5 moves whole to a page
                // of its own, which a table taller than that page overran: the worst run
                // of both standards measured, a recovered and an unanalysed unit of
                // each, came within a line of the page's last, and a document that
                // overruns it is refused.
                if (!measure)
                {
                    if (!text_or_measure(true, value, "Schedule E: scope", value_x0, x1, row,
                                         most, Align::Left, lines))
                    {
                        return false;
                    }

                    if ((row + lines) > (content_limit + 1U))
                    {
                        new_page("Schedule E (continued)");
                        row             = 1U;
                        scope_continued = true;
                    }
                }

                if (!text_or_measure(measure, { own(label_style, label) }, "Schedule E: scope",
                                     x0, value_x0 - 2000, row, 1U, Align::Left, lines) ||
                    !text_or_measure(measure, value, "Schedule E: scope", value_x0, x1, row,
                                     most, Align::Left, lines))
                {
                    return false;
                }

                row += lines;
            }

            used      = row - at;
            scope_end = row - 1U;

            return true;
        }

        bool Composer::method_part(Unit x0, Unit x1, uint32_t at, uint32_t& used, bool measure)
        {
            const Method methods[4] = { Method::Full, Method::DecidablePart, Method::NotStated,
                                        Method::NotChecked };
            const std::string words[4] = {
                "checked in full by " + version::product(),
                "decidable part only: silence proves nothing, and the project reviews the rest",
                "checked; how completely is not stated",
                "not checked; each is listed with its reason in D.1 and D.7"
            };
            const std::string left_words[2] = {
                "of those checked, withheld on this run and not checked: D.1 and D.7",
                "of those checked, checked only in part on this run: E.4 says which part"
            };
            const char* const left_links[2] = { "D.1", "E.4" };
            uint32_t          left_out[2]   = { 0U, 0U };
            uint32_t          counts[4]     = { 0U, 0U, 0U, 0U };
            uint32_t          row           = at;
            uint32_t          lines         = 0U;
            std::size_t       k             = 0U;

            for (const StandardEvidence& standard : evidence.standards)
            {
                counts[0] = standard.methods.full;
                counts[1] = standard.methods.decidable_part;
                counts[2] = standard.methods.not_stated;
                counts[3] = standard.methods.not_checked;

                left_out[0] = standard.methods.withheld;
                left_out[1] = standard.methods.in_part;

                if (evidence.standards.size() > 1U)
                {
                    if (!text_or_measure(measure, { own(cell_semibold, standard.name) },
                                         "Schedule E: methods", x0, x1, row, 1U, Align::Left,
                                         lines))
                    {
                        return false;
                    }

                    ++row;
                }

                for (k = 0U; k < 4U; ++k)
                {
                    if (!measure)
                    {
                        glyph(x0, row, methods[k]);
                    }

                    if (!text_or_measure(measure,
                                         { own(figure_semibold, layout::figure(counts[k])) },
                                         "Schedule E: methods", x0 + 10000, x0 + 32000, row, 1U,
                                         Align::Right, lines) ||
                        !text_or_measure(measure, { own(cell_style, words[k]) },
                                         "Schedule E: methods", x0 + 36000, x1, row, 2U,
                                         Align::Left, lines))
                    {
                        return false;
                    }

                    if (!measure && (methods[k] == Method::NotChecked))
                    {
                        link_last(lines, "D.1");
                    }

                    row += lines;
                }

                // What this run left out of the three rows that say a guideline is
                // checked: the guidelines it withheld, and those it checked only in
                // part. Without these lines the first row would call such a guideline
                // checked in full while D or E.4 says otherwise.
                for (k = 0U; k < 2U; ++k)
                {
                    if (left_out[k] == 0U)
                    {
                        continue;
                    }

                    if (!text_or_measure(measure,
                                         { own(figure_semibold, layout::figure(left_out[k])) },
                                         "Schedule E: methods", x0 + 10000, x0 + 32000, row, 1U,
                                         Align::Right, lines) ||
                        !text_or_measure(measure, { own(cell_muted, left_words[k]) },
                                         "Schedule E: methods", x0 + 36000, x1, row, 2U,
                                         Align::Left, lines))
                    {
                        return false;
                    }

                    if (!measure)
                    {
                        link_last(lines, left_links[k]);
                    }

                    row += lines;
                }
            }

            used = row - at;

            return true;
        }

        bool Composer::validation_part(Unit x0, Unit x1, uint32_t at, uint32_t& used)
        {
            Wrapped     words;
            std::size_t k = 0U;

            // The design asks for the name and the version, and nothing else: a claim
            // about what the suite holds would be one no test keeps true.
            if (!wrap({ own(cell_style, version::product() +
                                            "'s own validation suite, at "
                                            "version " +
                                            version::tool() +
                                            ", the version that produced this document.") },
                      "Schedule E: validation", x1 - x0, words))
            {
                return false;
            }

            for (k = 0U; k < words.lines.size(); ++k)
            {
                line_of(words, k, "Schedule E: validation", x0, x1,
                        at + static_cast<uint32_t>(k), Align::Left);
            }

            used = static_cast<uint32_t>(words.lines.size());

            return true;
        }

        bool Composer::absence_part(Unit x0, Unit x1, uint32_t at, uint32_t& used)
        {
            const char* const lines_of[4] = {
                "No guideline wording: guidelines are cited by number only.",
                "No list of the findings that carry no record: they are in envy-ast.sarif.",
                "No investigation records, permits or staff-competence records: the project "
                "keeps them.",
                "No run timing and no host data."
            };
            uint32_t row   = at;
            uint32_t lines = 0U;

            for (const char* const words : lines_of)
            {
                if (!text({ own(cell_style, words) }, "Schedule E: absent", x0, x1, row, 2U,
                          Align::Left, lines))
                {
                    return false;
                }

                row += lines;
            }

            const std::vector<LegendItem> marks = {
                { Key::Solid, Method::Full, "", "in force" },
                { Key::Dashed, Method::Full, "", "not in force" },
                { Key::Reversed, Method::Full, "n", "blocks a claim" },
                { Key::Hatch, Method::Full, "", "no evidence" }
            };

            if (!text({ own(cell_semibold, "The four marks") }, "Schedule E: absent", x0, x1,
                      row + 1U, 1U, Align::Left, lines) ||
                !legend_line(marks, x0, x1, row + 2U, 2U, lines))
            {
                return false;
            }

            used = row + 2U + lines - at;

            return true;
        }

        bool Composer::schedule_e()
        {
            const Unit left_x0  = Layout::text_left();
            const Unit left_x1  = Layout::column_x(7U) - Layout::mm10(60);
            const Unit right_x0 = Layout::column_x(7U);
            const Unit right_x1 = Layout::text_right();
            uint32_t   lines    = 0U;
            uint32_t   used_l   = 0U;
            uint32_t   used_r   = 0U;

            new_page("Schedule E");

            if (!heading("Schedule E" + separator + "Enforcement and evidence", "schedule-E",
                         "Schedule E" + separator + "Enforcement and evidence", 8U) ||
                !tool_and_digests())
            {
                return false;
            }

            // Two pairs side by side: scope beside method, validation beside what
            // the document leaves out. The first pair grows with the run -- a row of E.4
            // for each guideline withheld or checked in part, and E.5's counts for each
            // standard -- so it is measured before it is placed, and moved whole to the
            // next page when the rest of this one cannot hold it.
            const auto pair = [&](const std::string& left_title, const std::string& left_id,
                                  const std::string& right_title, const std::string& right_id,
                                  uint32_t need, bool first) -> bool
            {
                if (first)
                {
                    if (!scope_part(left_x0, left_x1, 0U, used_l, true) ||
                        !method_part(right_x0, right_x1, 0U, used_r, true))
                    {
                        return false;
                    }

                    need = std::max(need, 2U + std::max(used_l, used_r));
                }

                if ((line + need) > content_limit)
                {
                    new_page("Schedule E (continued)");
                }

                const uint32_t at = (line == 0U) ? 2U : line + 2U;

                document.add_destination(left_id, page, Layout::baseline(at) + 14000);
                document.add_outline(left_title, left_id, 1U);
                document.add_destination(right_id, page, Layout::baseline(at) + 14000);
                document.add_outline(right_title, right_id, 1U);

                if (!text({ own(group_style, left_title) }, "Schedule E", left_x0, left_x1, at,
                          1U, Align::Left, lines) ||
                    !text({ own(group_style, right_title) }, "Schedule E", right_x0, right_x1,
                          at, 1U, Align::Left, lines))
                {
                    return false;
                }

                lay.canvas(page).line(left_x0, Layout::baseline(at) - 3600, left_x1,
                                      Layout::baseline(at) - 3600, Layout::rule, palette::ink);
                lay.canvas(page).line(right_x0, Layout::baseline(at) - 3600, right_x1,
                                      Layout::baseline(at) - 3600, Layout::rule, palette::ink);

                if (first)
                {
                    // E.4 may go on onto a page of its own (scope_part). E.5 is drawn beside
                    // where E.4 began, on that page, and what follows them follows where
                    // E.4 ended.
                    const std::size_t start_page = page;

                    if (!scope_part(left_x0, left_x1, at + 1U, used_l, false))
                    {
                        return false;
                    }

                    const std::size_t end_page = page;

                    page = start_page;

                    const bool drawn = method_part(right_x0, right_x1, at + 1U, used_r, false);

                    page = end_page;

                    if (!drawn)
                    {
                        return false;
                    }

                    if (scope_continued)
                    {
                        line = scope_end;

                        return true;
                    }
                }
                else if (!validation_part(left_x0, left_x1, at + 1U, used_l) ||
                         !absence_part(right_x0, right_x1, at + 1U, used_r))
                {
                    return false;
                }

                line = at + std::max(used_l, used_r);

                return true;
            };

            return pair("E.4" + separator + "Scope", "E.4",
                        "E.5" + separator + "How each guideline is checked", "E.5", 12U,
                        true) &&
                   pair("E.6" + separator + "Detection evidence", "E.6",
                        "E.7" + separator + "What this document does not contain", "E.7", 12U,
                        false);
        }

        // ================================================================== appendices

        bool Composer::appendix_row(const StandardEvidence& standard,
                                    const GuidelineStatus& status, Unit x0, uint32_t at,
                                    uint32_t index)
        {
            const bool        compliant = (status.level == GuidelineLevel::Compliant);
            const std::string field     = "guideline " + status.rule_id;
            const std::string number    = short_guideline(status.guideline);
            uint32_t          lines     = 0U;
            Unit              width     = 0;

            // The cells of one row, in thousandths of a point from the set's left.
            const Unit no_x1    = x0 + 40000;
            const Unit mark_x0  = x0 + 40500;
            const Unit level_x0 = x0 + 56500;
            const Unit level_x1 = x0 + 93500;
            const Unit glyph_x0 = x0 + 93500;
            const Unit n_x0     = x0 + 101000;
            const Unit ref_x1   = x0 + Layout::columns_width(4U);
            Unit       n_x1     = x0 + 125000;
            Unit       ref_x0   = x0 + 127000;

            if ((index % 5U) == 4U)
            {
                lay.canvas(page).line(x0, Layout::baseline(at) - 3500, ref_x1,
                                      Layout::baseline(at) - 3500, Layout::hairline,
                                      palette::line);
            }

            // The number at 7 pt, or at the minimum 6.5 pt when a long one needs it.
            const Style& number_style = compliant ? row_mono_muted : row_mono;

            if (!lay.measure({ own(number_style, number) }, field, width, problem))
            {
                return false;
            }

            if (!text({ own((width > (no_x1 - x0)) ? row_mono_small : number_style, number) },
                      field + ": number", x0, no_x1, at, 1U, Align::Left, lines) ||
                !mark(mark_x0, at, status.plan_category, status.published_category,
                      field + ": mark"))
            {
                return false;
            }

            if (status.level == GuidelineLevel::NotChecked)
            {
                lay.hatch(page, Box{ level_x0, Layout::baseline(at) - 2000, level_x1,
                                     Layout::baseline(at) + 6500 });
            }
            else if (!text({ own(compliant ? row_muted : row_level, level_word(status.level)) },
                           field + ": level", level_x0, level_x1, at, 1U, Align::Left, lines))
            {
                return false;
            }

            glyph(glyph_x0, at, status.method);

            // The count at 7 pt, or at 6.5 pt when it has six figures; one wider
            // still -- seven figures and up -- takes the width it needs out of the
            // reference cell beside it, which then names fewer records or none. No
            // count a run can produce is refused (the widest, 4 294 967 295 at 6.5 pt,
            // is 50.7 pt, and the cell and the reference cell together are 52 pt).
            if (!compliant && (status.level != GuidelineLevel::NotChecked) &&
                (status.level != GuidelineLevel::Disapplied))
            {
                const std::string findings = cell_figure(status.findings, false);
                const Style*      count    = &row_mono;

                if (!lay.measure({ own(row_mono, findings) }, field, width, problem))
                {
                    return false;
                }

                if (width > (n_x1 - n_x0))
                {
                    count = &row_mono_small;

                    if (!lay.measure({ own(row_mono_small, findings) }, field, width, problem))
                    {
                        return false;
                    }

                    n_x1   = std::max(n_x1, n_x0 + width + 200);
                    ref_x0 = n_x1 + 2000;
                }

                if (!text({ own(*count, findings) }, field + ": findings", n_x0, n_x1, at, 1U,
                          Align::Right, lines))
                {
                    return false;
                }
            }

            std::vector<std::string> refs = references(standard, status);
            std::string              ref;

            refs.erase(std::remove(refs.begin(), refs.end(), std::string("C.1")), refs.end());

            if (refs.empty())
            {
                return true;
            }

            ref = refs.front() + ((refs.size() > 1U) ? "+" : "");

            if ((ref_x1 - ref_x0) < 5000)
            {
                // A count that took the whole row: Schedule D names the records.
                return true;
            }

            for (const Style* s : { &row_mono, &row_mono_small })
            {
                if (!lay.measure({ own(*s, ref) }, field, width, problem))
                {
                    return false;
                }

                if (width <= (ref_x1 - ref_x0))
                {
                    if (!text({ own(*s, ref) }, field + ": ref", ref_x0, ref_x1, at, 1U,
                              Align::Left, lines))
                    {
                        return false;
                    }

                    link_last(lines, note_destination(refs.front()));
                    return true;
                }
            }

            // Too many records to name here: Schedule D names them all.
            if (!text({ own(row_mono_small, "D") }, field + ": ref", ref_x0, ref_x1, at, 1U,
                      Align::Left, lines))
            {
                return false;
            }

            link_last(lines, "schedule-D");

            return true;
        }

        bool Composer::appendix(const StandardEvidence& standard, uint32_t number)
        {
            const std::string name        = "Appendix " + std::to_string(number);
            const std::string destination = "appendix-" + std::to_string(number);
            uint32_t          lines       = 0U;
            uint32_t          start       = 0U;
            uint32_t          row         = 0U;
            uint32_t          set         = 0U;
            uint32_t          index       = 0U;
            uint32_t          exceptions  = 0U;
            std::size_t       i           = 0U;
            std::size_t       k           = 0U;
            std::size_t       r           = 0U;
            Unit              x0          = 0;
            Unit              x1          = 0;
            std::string       title;

            new_page(name, Legend::Appendix);

            if (!heading(name + separator + "Every catalogued guideline of " + standard.name,
                         destination, name + separator + standard.name, 8U) ||
                !paragraph({ own(section_note,
                                 layout::figure(standard.catalogued) +
                                     " guidelines, directives first, then chapters in order. "
                                     "Compliant rows are set quietly; every other row is in "
                                     "full ink. No guideline wording is reproduced." +
                                     uncatalogued_note(standard)) },
                           name + ": note", Layout::text_left(), Layout::text_right(),
                           line + 1U, lines))
            {
                return false;
            }

            std::vector<const GuidelineStatus*> rows;

            for (const GuidelineStatus& status : standard.guidelines)
            {
                rows.push_back(&status);
            }

            std::stable_sort(rows.begin(), rows.end(),
                             [](const GuidelineStatus* lhs, const GuidelineStatus* rhs)
                             {
                                 return std::make_tuple(lhs->chapter.directive_group ? 0 : 1,
                                                        lhs->chapter.number,
                                                        guideline_sort_key(lhs->guideline)) <
                                        std::make_tuple(rhs->chapter.directive_group ? 0 : 1,
                                                        rhs->chapter.number,
                                                        guideline_sort_key(rhs->guideline));
                             });

            start = line + lines + 1U;
            row   = start;

            const auto next_set = [&]()
            {
                ++set;

                if (set == 3U)
                {
                    new_page(name + " (continued)", Legend::Appendix);
                    set   = 0U;
                    start = 2U;
                }

                row = start;
            };

            for (i = 0U; i < rows.size(); i = k)
            {
                const GuidelineStatus& head = *rows[i];

                exceptions = 0U;

                for (k = i;
                     (k < rows.size()) &&
                     (rows[k]->chapter.directive_group == head.chapter.directive_group) &&
                     (rows[k]->chapter.number == head.chapter.number);
                     ++k)
                {
                    if (rows[k]->level != GuidelineLevel::Compliant)
                    {
                        ++exceptions;
                    }
                }

                // A heading never ends a set: it goes with at least one row.
                if ((row + 1U) > content_limit)
                {
                    next_set();
                }

                x0    = Layout::column_x(1U + (4U * set));
                x1    = x0 + Layout::columns_width(4U);
                title = (head.chapter.directive_group ? "Dir " : "") +
                        std::to_string(head.chapter.number) + " " + middle + " " +
                        head.chapter_label;

                lay.canvas(page).line(x0, Layout::baseline(row) + 9000, x1,
                                      Layout::baseline(row) + 9000, Layout::rule, palette::ink);

                if (!text({ own(row_level, title) }, name + ": a chapter", x0, x1 - 33000, row,
                          1U, Align::Left, lines) ||
                    !text({ own((exceptions > 0U) ? style(FaceRole::MonoBold, 7000)
                                                  : row_mono_muted,
                                layout::figure(exceptions)),
                            own(row_mono_muted, " / " + layout::figure(k - i)) },
                          name + ": a chapter's tally", x1 - 32000, x1, row, 1U, Align::Right,
                          lines))
                {
                    return false;
                }

                ++row;
                index = 0U;

                for (r = i; r < k; ++r)
                {
                    if (row > content_limit)
                    {
                        next_set();
                    }

                    if (!appendix_row(standard, *rows[r], Layout::column_x(1U + (4U * set)),
                                      row, index))
                    {
                        return false;
                    }

                    ++row;
                    ++index;
                }
            }

            line = content_limit;

            return true;
        }

        // ================================================================== furniture

        std::vector<LegendItem> Composer::legend_items(Legend legend) const
        {
            std::vector<LegendItem> items = {
                { Key::Marks, Method::Full, "",
                  "category under the plan; a small letter, the published one" },
                { Key::Disc, Method::Full, "", "checked" },
                { Key::Disc, Method::DecidablePart, "", "decidable part only" },
                { Key::Disc, Method::NotStated, "", "coverage not stated" },
                { Key::Disc, Method::NotChecked, "", "not checked" },
                { Key::Hatch, Method::Full, "", "no level from " + version::product() },
                { Key::Text, Method::Full, "", "B.1 approved record, (B.3) proposed" }
            };

            if (legend == Legend::Appendix)
            {
                items.push_back({ Key::Text, Method::Full, "",
                                  "+ more records; tally: exceptions / guidelines" });
            }

            return items;
        }

        bool Composer::furniture()
        {
            const std::size_t count       = document.page_count();
            const Unit        head        = pdf::Document::page_height - Layout::mm10(110);
            const Unit        foot        = Layout::mm10(100);
            std::size_t       i           = 0U;
            uint32_t          lines       = 0U;
            const std::string left_header = "Guideline compliance evidence";
            const std::string dot         = separator;

            const std::string footer_left =
                evidence.document_id + dot +
                ((inputs.issue == 0U) ? std::string("Issue not stated")
                                      : "Issue " + std::to_string(inputs.issue)) +
                dot + "rev ";

            std::vector<Span> header = { own(header_style, left_header) };

            if (!evidence.project_name.empty())
            {
                header.push_back(own(header_style, dot));
                header.push_back(customer(header_style, evidence.project_name));
            }

            const Box header_left  = { Layout::column_x(1U), head - 3000,
                                       Layout::column_x(1U) + Layout::columns_width(8U),
                                       head + 8000 };
            const Box header_right = { Layout::column_x(9U), head - 3000, Layout::text_right(),
                                       head + 8000 };
            const Box footer_l     = { Layout::column_x(1U), foot - 3000,
                                       Layout::column_x(1U) + Layout::columns_width(9U),
                                       foot + 8000 };
            const Box footer_r     = { Layout::column_x(10U), foot - 3000, Layout::text_right(),
                                       foot + 8000 };

            for (i = 0U; i < count; ++i)
            {
                page = i;

                if (!lay.place(page, header, "the page header", header_left, head,
                               Layout::line_pitch, 1U, Align::Left, lines, problem) ||
                    !lay.place(page, { own(header_style, sections[i]) }, "the page header",
                               header_right, head, Layout::line_pitch, 1U, Align::Right, lines,
                               problem))
                {
                    return false;
                }

                lay.canvas(page).line(Layout::text_left(), foot + 9000, Layout::text_right(),
                                      foot + 9000, Layout::hairline, palette::muted);

                if (!lay.place(page,
                               { own(footer_mono, footer_left),
                                 evidence.revision.empty()
                                     ? own(footer_mono, "not stated")
                                     : customer(footer_mono, evidence.revision) },
                               "the page footer", footer_l, foot, Layout::line_pitch, 1U,
                               Align::Left, lines, problem) ||
                    !lay.place(page,
                               { own(footer_body, "Page " + std::to_string(i + 1U) + " of " +
                                                      std::to_string(count)) },
                               "the page footer", footer_r, foot, Layout::line_pitch, 1U,
                               Align::Right, lines, problem))
                {
                    return false;
                }

                if ((legends[i] != Legend::None) &&
                    !legend_line(legend_items(legends[i]), Layout::text_left(),
                                 Layout::text_right(), 59U, 2U, lines))
                {
                    return false;
                }

                if (i == 0U &&
                    !text_in_columns(
                        { own(
                            disclaimer,
                            "A compliance claim is made by the project, for this project, and "
                            "rests on its process; this document records the analysis "
                            "evidence " +
                                version::product() +
                                " produced for it and certifies neither the code, the "
                                "project, the organisation nor the tool.") },
                        "the disclaimer", 1U, 12U, 60U, 2U, Align::Left, lines))
                {
                    return false;
                }

                if (lay.substituted(i) &&
                    !text_in_columns(
                        { own(
                            small_style,
                            "Text no font of this document can draw is shown as <U+XXXX>, and "
                            "bytes that are not UTF-8 as \\xNN; envy-ast-evidence.json keeps the "
                            "original.") },
                        "the substitution note", 1U, 12U, (i == 0U) ? 59U : 61U, 1U,
                        Align::Left, lines))
                {
                    return false;
                }
            }

            return true;
        }

        bool Composer::compose()
        {
            std::size_t i = 0U;

            order = register_order(evidence.records);

            for (i = 0U; i < order.size(); ++i)
            {
                positions[evidence.records[order[i]].token] = i + 1U;
            }

            for (const RecordEvidence& record : evidence.records)
            {
                by_token[record.token] = &record;
            }

            // Which findings C.2 prints: every one but those a proposal alone carries
            // past the first fifty of it (the user's decision 4). A record block lists
            // the same ones, so that every C.2.n it cites is a row that exists.
            std::map<std::string, std::size_t> carried;

            for (i = 0U; i < evidence.traced.size(); ++i)
            {
                if ((evidence.traced[i].state == "proposed") &&
                    (carried[evidence.traced[i].record] >= proposal_cap))
                {
                    continue;
                }

                ++carried[evidence.traced[i].record];
                c2_printed.insert(i);
            }

            new_page("Identification" + separator + "Statement 1");

            if (!identification() || !verdict())
            {
                return false;
            }

            for (i = 0U; i < evidence.standards.size(); ++i)
            {
                // With both standards read, Statement 1 splits into 1a and 1b, and
                // 1b starts the next page (the design, page 1).
                if (i > 0U)
                {
                    new_page("Statement 1b" + separator + "Statements 2" + en_dash + "3");
                }

                if (!statement(evidence.standards[i], (evidence.standards.size() == 1U)
                                                          ? "1"
                                                          : ((i == 0U) ? "1a" : "1b")))
                {
                    return false;
                }
            }

            if (!statement_two())
            {
                return false;
            }

            for (i = 0U; i < evidence.standards.size(); ++i)
            {
                if (!statement_three(evidence.standards[i], (evidence.standards.size() == 1U)
                                                                ? "3"
                                                                : ((i == 0U) ? "3a" : "3b")))
                {
                    return false;
                }
            }

            if (!where_found() || !sign_off() || !schedule_a() || !schedule_b() ||
                !schedule_c() || !schedule_d() || !schedule_e())
            {
                return false;
            }

            for (i = 0U; i < evidence.standards.size(); ++i)
            {
                if (!appendix(evidence.standards[i], static_cast<uint32_t>(i + 1U)))
                {
                    return false;
                }
            }

            // Every Note and token is a link, to a place the document defines. One
            // that cites a place nothing defined is a defect in the composition, and
            // is refused rather than dropped: a link lost quietly is a check gone
            // inert.
            for (const PendingLink& link : pending)
            {
                if (!document.has_destination(link.destination))
                {
                    problem = "'" + link.field + "' on page " + std::to_string(link.page + 1U) +
                              " cites '" + link.destination +
                              "', which the document does not define";
                    return false;
                }

                document.add_link(link.page, link.box.x0, link.box.y0, link.box.x1, link.box.y1,
                                  link.destination);
            }

            return furniture();
        }
    } // namespace

    bool compose_evidence_pdf(const EvidencePdfInputs& inputs, EvidencePdf& out,
                              std::string& problem)
    {
        layout::FontSet fonts;
        std::size_t     expected = 0U;
        std::size_t     pass     = 0U;

        if (inputs.evidence == nullptr)
        {
            problem = "no evidence to render";
            return false;
        }

        if (!fonts.load(inputs.fonts_directory, problem))
        {
            problem = "the evidence PDF's fonts could not be read: " + problem;
            return false;
        }

        // The sign-off names the pages it covers, which are known once the document
        // is composed: compose until the count it names is the count it has.
        for (pass = 0U; pass < 4U; ++pass)
        {
            pdf::Document document(fonts.faces());
            Layout        lay(fonts, document);
            Composer      composer(inputs, lay, document, expected, problem);

            if (!composer.compose())
            {
                return false;
            }

            if (document.page_count() != expected)
            {
                expected = document.page_count();
                continue;
            }

            // Space, checked before a byte is written: a run outside its cell or over
            // another is exit 3, never a printed page.
            if (!lay.check_layout(problem))
            {
                problem = "the evidence PDF does not fit its grid: " + problem;
                return false;
            }

            out.trace = "pages\t" + std::to_string(document.page_count()) + "\n";

            for (const layout::PlacedRun& run : lay.runs())
            {
                out.trace += "run\t" + std::to_string(run.page + 1U) + "\t" + run.field + "\t" +
                             std::to_string(run.box.x0) + " " + std::to_string(run.box.y0) +
                             " " + std::to_string(run.box.x1) + " " +
                             std::to_string(run.box.y1) + "\t" +
                             (run.own ? "own" : "customer") + (run.truncated ? " cut" : "") +
                             "\t" + run.text + "\n";
            }

            for (const PendingLink& link : composer.links())
            {
                out.trace += "link\t" + std::to_string(link.page + 1U) + "\t" + link.field +
                             "\t" + link.destination + "\n";
            }

            pdf::Info info;

            info.title       = "Guideline compliance evidence " + inputs.evidence->document_id;
            info.producer    = version::product() + " " + version::tool();
            info.document_id = inputs.evidence->document_id;
            info.issue = (inputs.issue == 0U) ? std::string() : std::to_string(inputs.issue);
            info.date  = inputs.issue_date;

            out.pages = document.page_count();

            return document.write(info, out.bytes, problem);
        }

        problem = "the evidence PDF's page count did not settle";
        return false;
    }
} // namespace envy_ast
