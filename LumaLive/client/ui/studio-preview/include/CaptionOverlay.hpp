#pragma once

#include <windows.h>
#include <algorithm>
#include <string>
#include <vector>

namespace luma::client::ui::preview {

// Bounds and font use the caller's coordinate system (logical or device pixels).
// Reserve participant labels before passing video bounds to this helper.
inline void DrawCaptionOverlay(HDC dc, RECT bounds, const std::wstring& original,
                               const std::wstring& translated, HFONT font) {
    if (!dc || (original.empty() && translated.empty())) return;
    const int saved = SaveDC(dc);
    if (!saved) return;
    SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    TEXTMETRICW metrics{};
    if (!GetTextMetricsW(dc, &metrics)) { RestoreDC(dc, saved); return; }
    const int line = (std::max)(1, int(metrics.tmHeight + metrics.tmExternalLeading));
    const int padding = (std::max)(4, line / 3);
    const int margin = (std::max)(4, line / 2);
    RECT area{bounds.left + margin, bounds.top + margin,
              bounds.right - margin, bounds.bottom - margin};
    const int contentWidth = int(area.right - area.left) - 2 * padding;
    const int available = int(area.bottom - area.top) / 2 - 2 * padding;
    if (contentWidth < 4 * line || available < line) { RestoreDC(dc, saved); return; }

    // Bound layout work and collapse blank lines before reserving space for either language.
    auto prepare = [](const std::wstring& value) {
        const bool shortened = value.size() > 512;
        size_t length = shortened ? 511 : value.size();
        if (length && value[length - 1] >= 0xd800 && value[length - 1] <= 0xdbff) --length;
        std::wstring result;
        result.reserve(length + 1);
        wchar_t separator = 0;
        for (size_t i = 0; i < length; ++i) {
            const wchar_t c = value[i];
            if (c == L'\r' || c == L'\n' || c == L'\u2028' || c == L'\u2029') {
                separator = L'\n';
            } else if (c <= L' ' || c == L'\u00a0' || c == L'\u3000' ||
                       (c >= 0x2000 && c <= 0x200a)) {
                if (!separator) separator = L' ';
            } else {
                if (separator && !result.empty()) result += separator;
                separator = 0;
                result += c;
            }
        }
        if (shortened && !result.empty()) result += L'\u2026';
        return result;
    };
    auto source = prepare(original);
    auto translation = prepare(translated);
    if (source.empty() && translation.empty()) { RestoreDC(dc, saved); return; }

    // A gap must never displace the second language when two lines fit exactly.
    const bool bilingual = !source.empty() && !translation.empty() && available >= 2 * line;
    const int gap = bilingual ? (std::min)((std::max)(2, line / 5), available - 2 * line) : 0;
    const int lineBudget = (std::min)(4, (available - gap) / line);
    auto wrap = [&](const std::wstring& value) {
        std::vector<size_t> starts;
        size_t start = 0;
        while (start < value.size()) {
            starts.push_back(start);
            if (int(starts.size()) == lineBudget) break;
            const auto newline = value.find(L'\n', start);
            const size_t end = newline == std::wstring::npos ? value.size() : newline;
            int fit = 0;
            SIZE measured{};
            if (!GetTextExtentExPointW(dc, value.data() + start, int(end - start),
                                       contentWidth, &fit, nullptr, &measured) || fit <= 0) break;
            size_t next = start + size_t(fit);
            if (next < end && value[next] != L' ') {
                // Prefer whole words. For CJK and long unbroken words, keep UTF-16 pairs intact.
                if (value[next - 1] >= 0xd800 && value[next - 1] <= 0xdbff) --next;
                const auto space = value.rfind(L' ', next);
                if (space != std::wstring::npos && space > start) next = space;
                if (next == start) break;
            }
            start = next;
            if (start < value.size() && (value[start] == L'\n' || value[start] == L' ')) ++start;
        }
        return starts;
    };
    const auto sourceRows = wrap(source);
    const auto translatedRows = wrap(translation);
    int sourceLines = int(sourceRows.size()), translatedLines = int(translatedRows.size());
    // Trim the longer group first. The original keeps the extra line on ties.
    while (sourceLines + translatedLines > lineBudget) {
        if (sourceLines > translatedLines) --sourceLines;
        else --translatedLines;
    }
    const int height = (sourceLines + translatedLines) * line + gap + 2 * padding;
    area.top = area.bottom - height;
    IntersectClipRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
    auto background = CreateSolidBrush(RGB(6, 10, 16));
    FillRect(dc, &area, background);
    DeleteObject(background);
    SetBkMode(dc, TRANSPARENT);
    RECT text{area.left + padding, area.top + padding, area.right - padding, 0};
    auto draw = [&](std::wstring& value, const std::vector<size_t>& starts, int count, COLORREF color) {
        SetTextColor(dc, color);
        for (int i = 0; i < count; ++i) {
            const size_t start = starts[i];
            const bool last = i + 1 == count;
            size_t end = last ? value.size() : starts[i + 1];
            if (last) {
                // The final visible line owns all remaining text, including any omitted rows.
                std::replace(value.begin() + start, value.end(), L'\n', L' ');
            } else if (value[end - 1] == L' ' || value[end - 1] == L'\n') {
                --end;
            }
            text.bottom = text.top + line;
            DrawTextW(dc, value.data() + start, int(end - start), &text,
                      DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | (last ? DT_END_ELLIPSIS : 0));
            text.top = text.bottom;
        }
    };
    draw(source, sourceRows, sourceLines, RGB(248,250,252));
    text.top += gap;
    draw(translation, translatedRows, translatedLines, RGB(170,218,255));
    RestoreDC(dc, saved);
}

} // namespace luma::client::ui::preview
