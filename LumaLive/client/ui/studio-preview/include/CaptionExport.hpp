#pragma once
#include "CaptionFile.hpp"
#include "SessionArchive.hpp"
#include <cstdio>

namespace luma::client::ui::preview {
namespace caption_file {
inline std::string Timestamp(std::int64_t ms) {
    char text[40]{};
    std::snprintf(text, sizeof(text), "%02lld:%02d:%02d.%03d",
        static_cast<long long>(ms / 3600000), int(ms / 60000 % 60),
        int(ms / 1000 % 60), int(ms % 1000));
    return text;
}

// Each untrusted field occupies one payload line. This prevents embedded blank
// lines, cue separators and tags from changing the structure of the file.
inline bool Payload(const std::string& value, std::string& out) {
    if (!SessionArchive::detail::Utf8(value)) return false;
    bool visible = false;
    bool newline = false;
    for (unsigned char ch : value) {
        if (ch <= 0x1f || ch == 0x7f) {
            newline = true;
            continue;
        }
        if (newline && visible) out += ' ';
        newline = false;
        if (ch == '&') out += "&amp;";
        else if (ch == '<') out += "&lt;";
        else if (ch == '>') out += "&gt;";
        else out += static_cast<char>(ch);
        visible |= ch != ' ';
        if (out.size() > SessionArchive::MaxBytes) return false;
    }
    return visible;
}

inline bool Render(const std::vector<SessionCue>& cues, std::string& text) {
    if (cues.empty()) return false;
    std::vector<const SessionCue*> ordered;
    ordered.reserve(cues.size());
    for (const auto& cue : cues) {
        if (cue.startMs < 0 || cue.endMs <= cue.startMs) return false;
        ordered.push_back(&cue);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
        [](const SessionCue* a, const SessionCue* b) { return a->startMs < b->startMs; });
    text = "WEBVTT\r\n\r\n";
    for (const auto* cue : ordered) {
        text += Timestamp(cue->startMs) + " --> " + Timestamp(cue->endMs) + "\r\n";
        if (!cue->speaker.empty()) {
            text += '[';
            if (!Payload(cue->speaker, text)) return false;
            text += "] ";
        }
        if (!Payload(cue->original, text)) return false;
        if (!cue->translated.empty()) {
            text += "\r\n";
            if (!Payload(cue->translated, text)) return false;
        }
        text += "\r\n\r\n";
        if (text.size() > SessionArchive::MaxBytes) return false;
    }
    return true;
}
}

inline bool ExportWebVtt(const std::string& context, const std::vector<SessionCue>& cues,
                         const std::filesystem::path& destinationRoot,
                         std::filesystem::path& exportedPath, std::wstring& error) {
    namespace archive = SessionArchive;
    exportedPath.clear();
    error.clear();
    if (cues.empty())
        return archive::detail::Fail(error, L"没有可导出的字幕。", L"No captions to export.");
    const auto& path = destinationRoot.native();
    if (!destinationRoot.is_absolute() || destinationRoot.root_name().native().size() != 2 ||
        path.find(L'\0') != std::wstring::npos || path.find(L':', 2) != std::wstring::npos ||
        std::find(destinationRoot.begin(), destinationRoot.end(), L"..") != destinationRoot.end())
        return archive::detail::Fail(error, L"请填写本地文件夹的完整路径。", L"Choose an absolute local folder.");
    std::string content;
    if (!caption_file::Render(cues, content))
        return archive::detail::Fail(error, L"字幕内容无效或超过 1 MiB。", L"Invalid captions or file over 1 MiB.");
    GUID id{};
    wchar_t guid[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, guid, 40))
        return archive::detail::Fail(error, L"无法生成字幕文件名。", L"Cannot create a caption filename.");
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t filename[96]{};
    swprintf_s(filename, L"LumaLive-%04u%02u%02u-%02u%02u%02u-%.36s.vtt",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, guid + 1);
    return archive::detail::PublishText(context, destinationRoot, filename, content, exportedPath, error);
}
}
