#pragma once
#include "CaptionFile.hpp"
#include "SessionArchive.hpp"
#include <cstdio>

namespace luma::client::ui::preview {
enum class CaptionFormat { WebVtt, Srt };

namespace caption_file {
inline std::string Timestamp(CaptionFormat format, std::int64_t ms) {
    char text[40]{};
    std::snprintf(text, sizeof(text), "%02lld:%02d:%02d%c%03d",
        static_cast<long long>(ms / 3600000), int(ms / 60000 % 60),
        int(ms / 1000 % 60), format == CaptionFormat::Srt ? ',' : '.', int(ms % 1000));
    return text;
}

// Each untrusted field occupies one payload line. This prevents embedded blank
// lines, cue separators and tags from changing the structure of the file.
inline bool Payload(CaptionFormat format, const std::string& value, std::string& out) {
    if (!SessionArchive::detail::Utf8(value)) return false;
    bool visible = false;
    bool newline = false;
    for (size_t i = 0; i < value.size(); ++i) {
        const unsigned char ch = value[i];
        if ((ch == 0xc2 && value.compare(i, 2, "\xc2\x85") == 0) ||
            (ch == 0xe2 && (value.compare(i, 3, "\xe2\x80\xa8") == 0 ||
                            value.compare(i, 3, "\xe2\x80\xa9") == 0))) {
            i += ch == 0xc2 ? 1 : 2;
            newline = true;
            continue;
        }
        if (ch <= 0x1f || ch == 0x7f) {
            newline = true;
            continue;
        }
        if (newline && visible) out += ' ';
        newline = false;
        if (format == CaptionFormat::Srt) {
            // SRT players disagree on HTML entity decoding and ASS overrides.
            // Use visible fullwidth punctuation instead of player-specific escaping.
            if (ch == '&') out += "＆";
            else if (ch == '<') out += "＜";
            else if (ch == '>') out += "＞";
            else if (ch == '{') out += "｛";
            else if (ch == '}') out += "｝";
            else if (ch == '\\' && i + 1 < value.size() &&
                     (value[i + 1] == 'N' || value[i + 1] == 'n')) out += "＼";
            else out += static_cast<char>(ch);
        } else if (ch == '&') out += "&amp;";
        else if (ch == '<') out += "&lt;";
        else if (ch == '>') out += "&gt;";
        else out += static_cast<char>(ch);
        visible |= ch != ' ';
        if (out.size() > SessionArchive::MaxBytes) return false;
    }
    return visible;
}

inline bool Render(CaptionFormat format, const std::vector<SessionCue>& cues, std::string& text) {
    if (cues.empty() || (format != CaptionFormat::WebVtt && format != CaptionFormat::Srt)) return false;
    std::vector<const SessionCue*> ordered;
    ordered.reserve(cues.size());
    for (const auto& cue : cues) {
        if (cue.startMs < 0 || cue.endMs <= cue.startMs) return false;
        ordered.push_back(&cue);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
        [](const SessionCue* a, const SessionCue* b) { return a->startMs < b->startMs; });
    text = format == CaptionFormat::WebVtt ? "WEBVTT\r\n\r\n" : "";
    size_t number = 0;
    for (const auto* cue : ordered) {
        if (format == CaptionFormat::Srt) text += std::to_string(++number) + "\r\n";
        text += Timestamp(format, cue->startMs) + " --> " + Timestamp(format, cue->endMs) + "\r\n";
        if (!cue->speaker.empty()) {
            text += '[';
            if (!Payload(format, cue->speaker, text)) return false;
            text += "] ";
        }
        if (!Payload(format, cue->original, text)) return false;
        if (!cue->translated.empty()) {
            text += "\r\n";
            if (!Payload(format, cue->translated, text)) return false;
        }
        text += "\r\n\r\n";
        if (text.size() > SessionArchive::MaxBytes) return false;
    }
    return true;
}
}

inline bool ExportCaptions(CaptionFormat format, const std::string& context, const std::vector<SessionCue>& cues,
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
    if (!caption_file::Render(format, cues, content))
        return archive::detail::Fail(error, L"字幕内容无效或超过 1 MiB。", L"Invalid captions or file over 1 MiB.");
    GUID id{};
    wchar_t guid[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, guid, 40))
        return archive::detail::Fail(error, L"无法生成字幕文件名。", L"Cannot create a caption filename.");
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t filename[96]{};
    swprintf_s(filename, L"LumaLive-%04u%02u%02u-%02u%02u%02u-%.36s.%ls",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, guid + 1,
        format == CaptionFormat::Srt ? L"srt" : L"vtt");
    return archive::detail::PublishText(context, destinationRoot, filename, content, exportedPath, error);
}

inline bool ExportWebVtt(const std::string& context, const std::vector<SessionCue>& cues,
                         const std::filesystem::path& destinationRoot,
                         std::filesystem::path& exportedPath, std::wstring& error) {
    return ExportCaptions(CaptionFormat::WebVtt, context, cues, destinationRoot, exportedPath, error);
}
}
