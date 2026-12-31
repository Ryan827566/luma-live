#pragma once
#include <windows.h>
#include <algorithm>
#include <climits>
#include <string>
#include <vector>

namespace luma::client::ui::preview {
inline int TranscriptVisibleLines(HWND edit) {
    auto dc = GetDC(edit);
    if (!dc) return 1;
    auto font = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
    auto old = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    if (old) SelectObject(dc, old);
    ReleaseDC(edit, dc);
    RECT format{};
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&format));
    return std::max(1, int(format.bottom - format.top) / std::max(1, int(metrics.tmHeight)));
}
inline void UpdateTranscriptScrollbar(HWND edit) {
    const auto lines = int(SendMessageW(edit, EM_GETLINECOUNT, 0, 0));
    ShowScrollBar(edit, SB_VERT, lines > TranscriptVisibleLines(edit));
}
struct TranscriptMatch {
    int index{};
    int total{};
};

inline bool FindTranscript(HWND edit, const std::wstring& query, bool backwards,
                           TranscriptMatch* progress = nullptr) {
    if (progress) *progress = {};
    if (!edit || query.empty()) return false;
    const int length = GetWindowTextLengthW(edit);
    if (length <= 0 || length == INT_MAX || query.size() > size_t(length)) return false;
    // EDIT selections count UTF-16 code units, including both halves of a
    // surrogate pair and both characters in each displayed CRLF.
    std::wstring needle;
    needle.reserve(query.size());
    for (size_t i = 0; i < query.size(); ++i) {
        if (query[i] == L'\r' || query[i] == L'\n') {
            needle += L"\r\n";
            if (query[i] == L'\r' && i + 1 < query.size() && query[i + 1] == L'\n') ++i;
        } else {
            needle += query[i];
        }
    }
    std::wstring text(size_t(length) + 1, L'\0');
    const int count = GetWindowTextW(edit, text.data(), length + 1);
    if (count <= 0 || needle.size() > size_t(count)) return false;
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const int width = int(needle.size());
    // KMP keeps repeated prefixes linear. Its only table is for the query.
    std::vector<int> prefix(needle.size());
    auto equal = [](wchar_t a, wchar_t b) {
        if (a == b) return true;
        if (a < 128 && b < 128) {
            auto upper = [](wchar_t c) { return c >= L'a' && c <= L'z' ? c - (L'a' - L'A') : int(c); };
            return upper(a) == upper(b);
        }
        return CompareStringOrdinal(&a, 1, &b, 1, TRUE) == CSTR_EQUAL;
    };
    auto advance = [&](int matched, wchar_t ch) {
        for (;;) {
            if (equal(ch, needle[matched])) return matched + 1;
            if (!matched) return 0;
            matched = prefix[matched - 1];
        }
    };
    for (int i = 1; i < width; ++i)
        prefix[i] = advance(prefix[i - 1], needle[i]);

    // Both directions use the same left-to-right, non-overlapping matches.
    // Keep the first (next) or last (previous) as the wrap destination.
    int hit = -1, wrap = -1, matched = 0;
    TranscriptMatch result{};
    for (int i = 0; i < count; ++i) {
        matched = advance(matched, text[i]);
        if (matched != width) continue;
        matched = 0;
        const int offset = i + 1 - width;
        if (backwards || !result.total) wrap = offset;
        ++result.total;
        if (backwards ? DWORD(i + 1) <= start : hit < 0 && DWORD(offset) >= end) {
            hit = offset;
            result.index = result.total;
        }
    }
    if (!result.total) return false;
    if (hit < 0) {
        hit = wrap;
        result.index = backwards ? result.total : 1;
    }
    if (progress) *progress = result;
    SendMessageW(edit, EM_SETSEL, hit, hit + width);
    SendMessageW(edit, EM_SCROLLCARET, 0, 0);
    // The search field can own focus, or the transcript can be hidden.
    const int line = int(SendMessageW(edit, EM_LINEFROMCHAR, hit, 0));
    const int first = int(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    if (line < first || line >= first + TranscriptVisibleLines(edit))
        SendMessageW(edit, EM_LINESCROLL, 0, line - first);
    return true;
}
inline void FollowTranscript(HWND edit) {
    const int length = GetWindowTextLengthW(edit);
    SendMessageW(edit, EM_SETSEL, length, length);
    // EM_SCROLLCARET is a no-op while the workspace is hidden.
    SendMessageW(edit, EM_LINESCROLL, 0, SendMessageW(edit, EM_GETLINECOUNT, 0, 0));
}
inline void ReplaceTranscriptText(HWND edit, const wchar_t* text) {
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const int first = int(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    const int lines = int(SendMessageW(edit, EM_GETLINECOUNT, 0, 0));
    // Wheel/scrollbar navigation leaves the caret at EOF. It must also be in view
    // before incoming captions can follow the tail, otherwise reading jumps.
    const bool follow = start == end && end == DWORD(GetWindowTextLengthW(edit)) &&
                        first + TranscriptVisibleLines(edit) >= lines;
    SetWindowTextW(edit, text);
    UpdateTranscriptScrollbar(edit);
    if (follow) {
        FollowTranscript(edit);
    } else {
        SendMessageW(edit, EM_SETSEL, start, end);
        // Restoring selection may scroll the control; restore by a delta from
        // its actual position, not by adding the previous first line twice.
        const int current = int(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
        SendMessageW(edit, EM_LINESCROLL, 0, first - current);
    }
}
}
