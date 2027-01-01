#include <mark2haru/table_layout.h>

#include <mark2haru/text_layout.h>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace mark2haru
{
namespace {

using text_layout::font_for;
using text_layout::total_height;

// Builds a measurer callable that the wrap engine in text_layout.h can use,
// bridging the Measurement_context member function into the generic
// `(font, text, size_pt) -> width_pt` interface.
auto metrics_measurer(const Measurement_context& metrics)
{
    return [&metrics](Pdf_font font, const std::string& text, double size_pt) {
        return metrics.measure_text_width(font, text, size_pt);
    };
}

// Returns the smallest value in [lo, hi] for which `fits(value)` is true,
// approximated by 18 steps of midpoint refinement (~3.8e-6 of the initial
// range). `fits` is assumed monotone: false below the threshold, true at
// or above it; `fits(hi)` must already be true at the initial `hi`.
template <class Predicate>
double bisect(double lo, double hi, Predicate fits)
{
    for (int step = 0; step < 18; ++step) {
        const double mid = (lo + hi) * 0.5;
        if (fits(mid)) {
            hi = mid;
        }
        else {
            lo = mid;
        }
    }
    return hi;
}

std::vector<Inline_run> table_cell_runs(
    const Table_row&   row,
    int                col,
    bool               is_header)
{
    std::vector<Inline_run> runs;
    if (col < static_cast<int>(row.cells.size())) {
        runs = row.cells[col].runs;
    }

    if (!is_header) {
        return runs;
    }

    for (auto& run : runs) {
        if (run.style == Inline_style::NORMAL) {
            run.style = Inline_style::BOLD;
        }
        else
        if (run.style == Inline_style::ITALIC) {
            run.style = Inline_style::BOLD_ITALIC;
        }
    }
    return runs;
}

double cell_min_width(
    const std::vector<Inline_run>& runs,
    double                         size_pt,
    const Measurement_context&     metrics)
{
    // The narrowest column is the widest word, and a word that changes style
    // inside it is still one word: wrap_tokens will not break it there.
    const auto tokens   = text_layout::tokenize_runs(runs);
    double     max_word = 0.0;
    for (std::size_t i = 0; i < tokens.size();) {
        if (!text_layout::is_word_token(tokens[i])) {
            ++i;
            continue;
        }
        const std::size_t end        = text_layout::word_end(tokens, i);
        double            word_width = 0.0;
        for (; i < end; ++i) {
            word_width += metrics.measure_text_width(
                font_for(tokens[i].style), tokens[i].text, size_pt);
        }
        max_word = std::max(max_word, word_width);
    }
    return max_word;
}

double cell_preferred_width(
    const std::vector<Inline_run>& runs,
    double                         size_pt,
    const Measurement_context&     metrics)
{
    double total = 0.0;
    for (const auto& run : runs) {
        total += metrics.measure_text_width(font_for(run.style), run.text, size_pt);
    }
    return total;
}

double width_sum(const std::vector<double>& widths_pt)
{
    double total = 0.0;
    for (double width_pt : widths_pt) {
        total += width_pt;
    }
    return total;
}

double cell_padding_for_width(double width_pt, const table_style_t& style)
{
    if (width_pt <= 0.0) {
        return 0.0;
    }
    return std::min(style.cell_padding_pt, width_pt * 0.25);
}

// Both row measurement and rendering must use the same padding, header
// styles and wrapping. Visit each cell's wrapped lines before discarding
// them so rendering need not wrap the entire row a second time.
template <class Visitor>
double visit_wrapped_row(
    const Table_block&         table,
    int                        row_index,
    const Table_columns&       columns,
    const table_style_t&       style,
    const Measurement_context& metrics,
    Visitor                    visit)
{
    double      row_height = style.text_leading_pt;
    const bool  is_header  = table.has_header && row_index == 0;
    const auto& row        = table.rows[row_index];
    const auto  measure    = metrics_measurer(metrics);
    for (int col = 0; col < columns.column_count; ++col) {
        const double cell_padding  = cell_padding_for_width(columns.widths_pt[col], style);
        const double content_width = columns.widths_pt[col] - 2.0 * cell_padding;
        const auto   runs          = table_cell_runs(row, col, is_header);
        const auto   lines         = text_layout::wrap_runs(
            runs,
            content_width,
            style.text_size_pt,
            style.text_leading_pt,
            measure);
        row_height = std::max(
            row_height, total_height(lines) + 2.0 * cell_padding);
        visit(col, cell_padding, lines);
    }
    return row_height;
}

double table_row_height(
    const Table_block&         table,
    int                        row_index,
    const Table_columns&       columns,
    const table_style_t&       style,
    const Measurement_context& metrics)
{
    return visit_wrapped_row(
        table, row_index, columns, style, metrics,
        [](int, double, const auto&) {});
}

double table_total_height(
    const Table_block&             table,
    const Table_columns&           columns,
    const table_style_t&           style,
    const Measurement_context&     metrics)
{
    double height = 0.0;
    for (int row = 0; row < static_cast<int>(table.rows.size()); ++row) {
        height += table_row_height(table, row, columns, style, metrics);
    }
    return height;
}

int cell_line_count(
    const std::vector<Inline_run>& runs,
    double                         content_width_pt,
    const table_style_t&           style,
    const Measurement_context&     metrics)
{
    return
        static_cast<int>(
            text_layout::wrap_runs(
                runs,
                content_width_pt,
                style.text_size_pt,
                style.text_leading_pt,
                metrics_measurer(metrics)).size()
        );
}

double min_content_width_for_line_count(
    const std::vector<Inline_run>& runs,
    double                         current_width_pt,
    double                         max_width_pt,
    int                            target_lines,
    const table_style_t&           style,
    const Measurement_context&     metrics)
{
    if (cell_line_count(runs, max_width_pt, style, metrics) > target_lines) {
        return -1.0;
    }

    return bisect(current_width_pt, max_width_pt, [&](double width) {
        return cell_line_count(runs, width, style, metrics) <= target_lines;
    });
}

// Water-fill the room above min_widths. Every column gets at least its
// min_width. The remaining budget is then distributed so each column fills
// its own room (pref - min) up to a common water level L; columns with less
// room than L fill completely, columns with more room than L stop at L.
//
// This replaces the proportional shrink, which scaled each column's
// reduction by its room. A column with little room (e.g. 5 pt between min
// and pref) still lost a slice large enough to dip below the no-wrap pref,
// causing avoidable wraps in narrow columns while fat columns kept most of
// their slack.
std::vector<double> waterfill_widths(
    const std::vector<double>& min_widths,
    const std::vector<double>& pref_widths,
    double                     available_width_pt)
{
    const size_t n = min_widths.size();
    std::vector<double> rooms(n, 0.0);
    double sum_min   = 0.0;
    double sum_rooms = 0.0;
    for (size_t i = 0; i < n; ++i) {
        rooms[i] = std::max(0.0, pref_widths[i] - min_widths[i]);
        sum_min += min_widths[i];
        sum_rooms += rooms[i];
    }
    const double budget = available_width_pt - sum_min;
    if (budget >= sum_rooms) { return pref_widths; }
    if (budget <= 0.0)       { return min_widths;  }

    double lo = 0.0;
    double hi = 0.0;
    for (double r : rooms) {
        if (r > hi) {
            hi = r;
        }
    }
    for (int step = 0; step < 50; ++step) {
        const double level  = 0.5 * (lo + hi);
        double       served = 0.0;
        for (double r : rooms) {
            served += std::min(r, level);
        }
        if (served < budget) {
            lo = level;
        }
        else {
            hi = level;
        }
    }
    const double level = lo;

    std::vector<double> result(n, 0.0);
    for (size_t i = 0; i < n; ++i) {
        result[i] = min_widths[i] + std::min(rooms[i], level);
    }
    return result;
}

std::vector<double> shrink_widths_to_fit(
    const std::vector<double>& widths_pt,
    double                     available_width_pt)
{
    std::vector<double> result(widths_pt.size(), 0.0);
    const double        total = width_sum(widths_pt);
    if (widths_pt.empty() || available_width_pt <= 0.0 || total <= 0.0) {
        return result;
    }

    const double scale = available_width_pt / total;
    for (std::size_t i = 0; i < widths_pt.size(); ++i) {
        result[i] = widths_pt[i] * scale;
    }
    return result;
}

bool candidate_is_better(
    const Table_columns&   candidate,
    double                 candidate_height,
    const Table_columns&   best,
    double                 best_height)
{
    static constexpr double k_height_epsilon_pt = 0.03;
    static constexpr double k_width_epsilon_pt  = 0.03;

    if (candidate_height + k_height_epsilon_pt < best_height) { return true;  }
    if (candidate_height > best_height + k_height_epsilon_pt) { return false; }
    return width_sum(candidate.widths_pt) + k_width_epsilon_pt < width_sum(best.widths_pt);
}

// Shrink each column to the smallest width that keeps its per-row line counts
// unchanged. The freed width becomes slack that the surrounding optimizer can
// give to columns that wrap, without ever increasing any column's wrap count.
//
// Without this pass `optimize_columns` cannot move width between columns: it
// only ever consumes slack, so an initial allocation that over-feeds a wide
// column while squeezing narrow ones below their no-wrap width is permanent.
void tighten_columns(
    const Table_block&         table,
    Table_columns&             columns,
    const std::vector<double>& min_widths,
    const table_style_t&       style,
    const Measurement_context& metrics)
{
    const int    header_rows = table.has_header ? 1 : 0;
    const double pad         = 2.0 * style.cell_padding_pt;

    for (int col = 0; col < columns.column_count; ++col) {
        const double current_content_width = columns.widths_pt[col] - pad;
        if (current_content_width <= 0.0) {
            continue;
        }
        const double lower_bound_content = std::max(0.0, min_widths[col] - pad);

        double needed_content_width = lower_bound_content;
        for (int row_index = 0; row_index < static_cast<int>(table.rows.size()); ++row_index) {
            const auto runs = table_cell_runs(
                table.rows[row_index], col, row_index < header_rows);
            const int current_lines = cell_line_count(
                runs, current_content_width, style, metrics);
            if (current_lines <= 0)                                                          { continue; }
            if (cell_line_count(runs, lower_bound_content, style, metrics) <= current_lines) { continue; }
            const double tightened = bisect(
                lower_bound_content, current_content_width,
                [&](double width) {
                    return cell_line_count(runs, width, style, metrics) <= current_lines;
                });
            if (tightened > needed_content_width) {
                needed_content_width = tightened;
            }
        }

        const double new_width = needed_content_width + pad;
        if (new_width + 0.001 < columns.widths_pt[col]) {
            columns.widths_pt[col] = new_width;
        }
    }
}

Table_columns optimize_columns(
    const Table_block&         table,
    Table_columns              columns,
    const std::vector<double>& min_widths,
    double                     available_width_pt,
    const table_style_t&       style,
    const Measurement_context& metrics)
{
    static constexpr double k_height_epsilon_pt = 0.03;
    static constexpr double k_width_epsilon_pt  = 0.03;

    for (int iteration = 0; iteration < 64; ++iteration) {
        tighten_columns(table, columns, min_widths, style, metrics);

        const double current_height = table_total_height(table, columns, style, metrics);
        const double slack          = available_width_pt - width_sum(columns.widths_pt);
        if (slack <= k_width_epsilon_pt) {
            break;
        }

        Table_columns best        = columns;
        double        best_height = current_height;

        for (int col = 0; col < columns.column_count; ++col) {
            Table_columns full = columns;
            full.widths_pt[col] += slack;
            if (table_total_height(table, full, style, metrics) + k_height_epsilon_pt
                >= current_height)
            {
                continue;
            }

            const double extra = bisect(0.0, slack, [&](double delta) {
                Table_columns probe = columns;
                probe.widths_pt[col] += delta;
                return table_total_height(table, probe, style, metrics) + k_height_epsilon_pt
                    < current_height;
            });

            Table_columns candidate = columns;
            candidate.widths_pt[col] += extra;
            const double candidate_height = table_total_height(table, candidate, style, metrics);
            if (candidate_is_better(candidate, candidate_height, best, best_height)) {
                best = std::move(candidate);
                best_height = candidate_height;
            }
        }

        const int header_rows = table.has_header ? 1 : 0;
        for (int row_index = 0; row_index < static_cast<int>(table.rows.size()); ++row_index) {
            std::vector<int> line_counts(columns.column_count, 0);
            int max_lines = 0;
            for (int col = 0; col < columns.column_count; ++col) {
                const auto runs = table_cell_runs(
                    table.rows[row_index],
                    col,
                    row_index < header_rows);
                const double content_width = columns.widths_pt[col] - 2.0 * style.cell_padding_pt;
                line_counts[col] = cell_line_count(runs, content_width, style, metrics);
                max_lines = std::max(max_lines, line_counts[col]);
            }

            for (int target_lines = max_lines - 1; target_lines >= 1; --target_lines) {
                Table_columns candidate = columns;
                bool          possible  = true;
                for (int col = 0; col < columns.column_count; ++col) {
                    if (line_counts[col] <= target_lines) {
                        continue;
                    }

                    const auto runs = table_cell_runs(
                        table.rows[row_index],
                        col,
                        row_index < header_rows);
                    const double current_content_width =
                        candidate.widths_pt[col] - 2.0 * style.cell_padding_pt;
                    const double required_content_width = min_content_width_for_line_count(
                        runs,
                        current_content_width,
                        current_content_width + slack,
                        target_lines,
                        style,
                        metrics);
                    if (required_content_width < 0.0) {
                        possible = false;
                        break;
                    }
                    candidate.widths_pt[col] = std::max(
                        candidate.widths_pt[col],
                        required_content_width + 2.0 * style.cell_padding_pt);
                }

                if (!possible || width_sum(candidate.widths_pt) > available_width_pt) {
                    continue;
                }

                const double candidate_height = table_total_height(
                    table,
                    candidate,
                    style,
                    metrics);
                if (candidate_is_better(candidate, candidate_height, best, best_height)) {
                    best = std::move(candidate);
                    best_height = candidate_height;
                }
            }
        }

        if (best_height + k_height_epsilon_pt >= current_height) {
            break;
        }
        columns = std::move(best);
    }
    return columns;
}

} // namespace

Table_columns compute_table_columns(
    const Table_block&         table,
    double                     available_width_pt,
    const table_style_t&       style,
    const Measurement_context& metrics)
{
    Table_columns columns;
    if (table.rows.empty()) {
        return columns;
    }

    for (const auto& row : table.rows) {
        columns.column_count = std::max(columns.column_count, static_cast<int>(row.cells.size()));
    }
    if (columns.column_count == 0) {
        return columns;
    }

    const int    header_rows = table.has_header ? 1 : 0;
    const double pad         = 2.0 * style.cell_padding_pt;
    std::vector<double> min_widths(columns.column_count, 0.0);
    std::vector<double> pref_widths(columns.column_count, 0.0);

    for (int row_index = 0; row_index < static_cast<int>(table.rows.size()); ++row_index) {
        const auto& row = table.rows[row_index];
        for (int col = 0; col < static_cast<int>(row.cells.size()); ++col) {
            const auto runs = table_cell_runs(row, col, row_index < header_rows);
            min_widths[col] = std::max(
                min_widths[col],
                cell_min_width(runs, style.text_size_pt, metrics) + pad);
            pref_widths[col] = std::max(
                pref_widths[col],
                cell_preferred_width(runs, style.text_size_pt, metrics) + pad);
        }
    }

    if (available_width_pt <= 0.0) {
        return columns;
    }

    columns.valid = true;
    if (width_sum(min_widths) > available_width_pt) {
        columns.widths_pt = shrink_widths_to_fit(min_widths, available_width_pt);
        return columns;
    }

    columns.widths_pt = waterfill_widths(min_widths, pref_widths, available_width_pt);

    return optimize_columns(
        table, std::move(columns), min_widths, available_width_pt, style, metrics);
}

double measure_table_row_height(
    const Table_block&         table,
    int                        row_index,
    const Table_columns&       columns,
    const table_style_t&       style,
    const Measurement_context& metrics)
{
    if (!columns.valid || row_index < 0 || row_index >= static_cast<int>(table.rows.size())) {
        return 0.0;
    }
    return table_row_height(table, row_index, columns, style, metrics);
}

Table_row_layout layout_table_row(
    const Table_block&         table,
    int                        row_index,
    const Table_columns&       columns,
    double                     left_pt,
    double                     top_pt,
    const table_style_t&       style,
    const Measurement_context& metrics)
{
    Table_row_layout result;
    if (!columns.valid || row_index < 0 || row_index >= static_cast<int>(table.rows.size())) {
        return result;
    }

    const double table_width = width_sum(columns.widths_pt);
    const bool   is_header   = table.has_header && row_index == 0;
    if (is_header) {
        result.elements.push_back(table_fill_rect_t{
            left_pt,
            top_pt,
            table_width,
            0.0, // filled in after measuring the row
            style.header_fill
        });
    }

    double x = left_pt;
    result.height_pt = visit_wrapped_row(
        table, row_index, columns, style, metrics,
        [&](int col, double cell_padding, const auto& lines) {
            const double cell_x = x + cell_padding;
            double       cell_y = top_pt + cell_padding;
            for (const auto& line : lines) {
                for (const auto& span : line.spans) {
                    result.elements.push_back(Table_text_span{
                        cell_x + span.x_offset_pt,
                        cell_y,
                        span.text,
                        font_for(span.style),
                        style.text_size_pt,
                        style.text_color
                    });
                }
                cell_y += line.height_pt;
            }
            x += columns.widths_pt[col];
        });
    if (is_header) {
        std::get<table_fill_rect_t>(result.elements.front()).height_pt = result.height_pt;
    }

    result.elements.push_back(table_line_t{
        left_pt, top_pt, left_pt + table_width, top_pt,
        style.border_width_pt, style.border_color
    });
    result.elements.push_back(table_line_t{
        left_pt, top_pt + result.height_pt, left_pt + table_width, top_pt + result.height_pt,
        style.border_width_pt, style.border_color
    });

    x = left_pt;
    for (int col = 0; col <= columns.column_count; ++col) {
        result.elements.push_back(table_line_t{
            x, top_pt, x, top_pt + result.height_pt,
            style.border_width_pt, style.border_color
        });
        if (col < columns.column_count) {
            x += columns.widths_pt[col];
        }
    }

    return result;
}

} // namespace mark2haru
