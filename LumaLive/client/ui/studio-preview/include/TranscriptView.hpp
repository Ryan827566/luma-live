#pragma once
#include <windows.h>
#include <algorithm>
#include <climits>
#include <string>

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
inline bool FindTranscript(HWND edit, const std::wstring& query, bool backwards) {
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
    if (needle.size() > size_t(count)) return false;
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const int width = int(needle.size());
    auto find = [&](int from, int to) {
        if (to - from < width) return -1;
        const int offset = FindStringOrdinal(backwards ? FIND_FROMEND : FIND_FROMSTART,
                                            text.data() + from, to - from, needle.data(), width, TRUE);
        return offset < 0 ? -1 : from + offset;
    };
    int hit = backwards ? find(0, int(start)) : find(int(end), count);
    // A wrapped match can straddle the original caret, or be the only hit.
    if (hit < 0) hit = find(0, count);
    if (hit < 0) return false;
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
