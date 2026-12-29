// Exercise the production helper directly on an offscreen, top-down 32-bit DIB.
#include "CaptionOverlay.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace luma::client::ui::preview;

namespace {
constexpr int width = 640, height = 360;
constexpr DWORD backdrop = 0x00334251, sourceInk = 0x00f8fafc, translatedInk = 0x00aadaff;

void Require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

struct Ink {
    int first = height, last = -1;
    void Add(int y) {
        first = (std::min)(first, y);
        last = (std::max)(last, y);
    }
    bool Rows(int count, int line) const {
        if (!count) return last == -1;
        return last - first >= (count - 1) * line && last - first < count * line;
    }
};
struct Result { Ink source, translation; };
} // namespace

int main(int argc, char** argv) {
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    auto& header = info.bmiHeader;
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = width;
    header.biHeight = -height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    void* memory = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, nullptr, 0);
    auto old = SelectObject(dc, bmp);
    HFONT font = CreateFontW(-20, 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                             ANTIALIASED_QUALITY, 0, L"Microsoft YaHei UI");
    auto pixels = static_cast<DWORD*>(memory);
    int result = 0;
    try {
        Require(dc && bmp && old && pixels && font, "GDI fixture setup failed");
        auto oldFont = SelectObject(dc, font);
        TEXTMETRICW metrics{};
        Require(GetTextMetricsW(dc, &metrics) != 0, "cannot measure fixture font");
        SelectObject(dc, oldFont);
        const int line = int(metrics.tmHeight + metrics.tmExternalLeading);
        const int padding = (std::max)(4, line / 3), margin = (std::max)(4, line / 2);
        const int minHeight = 2 * margin + 2 * (line + 2 * padding);
        SetTextColor(dc, RGB(88, 44, 22));
        SetBkMode(dc, OPAQUE);
        IntersectClipRect(dc, 1, 1, width - 1, height - 1);

        auto draw = [&](RECT box, const std::wstring& source, const std::wstring& translation,
                        bool expected = true) {
            std::fill_n(pixels, width * height, backdrop);
            RECT before{}, after{};
            GetClipBox(dc, &before);
            DrawCaptionOverlay(dc, box, source, translation, font);
            GdiFlush();
            GetClipBox(dc, &after);
            Require(EqualRect(&before, &after) && GetCurrentObject(dc, OBJ_FONT) == oldFont &&
                    GetTextColor(dc) == RGB(88, 44, 22) && GetBkMode(dc) == OPAQUE,
                    "caption leaked GDI state");
            Result ink;
            bool changed = false;
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const DWORD pixel = pixels[y * width + x];
                    if (pixel == backdrop) continue;
                    changed = true;
                    Require(x >= box.left && x < box.right && y >= box.top && y < box.bottom,
                            "caption painted outside bounds");
                    Require(y >= box.bottom - (box.bottom - box.top) / 2,
                            "caption covered more than half of a video tile");
                    if ((pixel & 0xffffff) == sourceInk) ink.source.Add(y);
                    if ((pixel & 0xffffff) == translatedInk) ink.translation.Add(y);
                }
            }
            Require(changed == expected, "unexpected caption visibility");
            return ink;
        };

        const RECT box{20, 24, 620, 310};
        draw(box, L"", L"", false);
        const auto sample = draw(box,
            L"\u4e0b\u5468\u53d1\u5e03\u65b0\u7248\u672c\uff0c\u8bf7\u786e\u8ba4\u89c6\u9891\u4f1a\u8bae\u548c\u5b57\u5e55\u6d4b\u8bd5\u5b8c\u6210\u3002",
            L"We release next week. Please confirm the meeting and caption tests are complete.");
        if (argc > 1) {
            BITMAPFILEHEADER file{};
            file.bfType = 0x4d42;
            file.bfOffBits = sizeof(file) + sizeof(header);
            file.bfSize = file.bfOffBits + width * height * sizeof(DWORD);
            std::ofstream out(argv[1], std::ios::binary);
            out.write(reinterpret_cast<const char*>(&file), sizeof(file));
            out.write(reinterpret_cast<const char*>(&header), sizeof(header));
            out.write(reinterpret_cast<const char*>(pixels), width * height * sizeof(DWORD));
            Require(bool(out.flush()), "failed to save sample bitmap");
        }
        Require(sample.source.last >= 0 && sample.source.last < sample.translation.first,
                "missing or overlapping bilingual colors");
        Require(sample.translation.last - sample.translation.first >= 24,
                "translation failed to wrap to two lines");

        const RECT one{30, 30, 500, 30 + minHeight + line};
        const auto compact = draw(one, L"Original", L"Translation");
        Require(compact.source.Rows(1, line) && compact.translation.Rows(0, line),
                "one-line tile must retain the original");
        const RECT two{30, 30, 500, 30 + minHeight + 2 * line};
        const auto pair = draw(two, L"Original", L"Translation");
        Require(pair.source.Rows(1, line) && pair.translation.Rows(1, line),
                "two lines fit if the bilingual gap is removed");

        const std::wstring blanks = L" \t\r\n  ";
        draw(box, blanks, blanks, false);
        draw(one, L"", L"Translation");
        const std::vector<DWORD> reference(pixels, pixels + width * height);
        const auto onlyTranslation = draw(one, blanks, L"Translation");
        Require(onlyTranslation.translation.Rows(1, line) &&
                std::equal(reference.begin(), reference.end(), pixels),
                "blank source displaced the translation");

        const RECT full{8, 8, 632, 352};
        const std::wstring longText(10000, L'W');
        const auto longSource = draw(full, longText, L"Brief");
        Require(longSource.source.Rows(3, line) && longSource.translation.Rows(1, line),
                "long original did not borrow the spare row");
        const auto longTranslation = draw(full, L"Brief", longText);
        Require(longTranslation.source.Rows(1, line) && longTranslation.translation.Rows(3, line),
                "long translation did not borrow the spare row");
        const auto both = draw(full, longText, longText);
        Require(both.source.Rows(2, line) && both.translation.Rows(2, line),
                "two long captions should share four rows");

        for (int columns : {2, 3}) {
            const int w = width / columns, h = (std::max)(height / columns, minHeight);
            for (int x : {0, width - w}) {
                const auto tile = draw({x, height - h, x + w, height}, longText, longText);
                Require(tile.source.last >= 0, "missing original in a grid tile");
            }
        }
        draw({30, 30, 70, 45}, std::wstring(10000, L'x'), L"", false);
        draw({30, 30, 70, 330}, longText, longText, false);
        draw({30, 30, 610, 45}, longText, longText, false);
        std::cout << "PASS: empty, bilingual, clipping and tiny caption bounds, compact fallback, "
                     "whitespace, shared rows, grid tiles and GDI state\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    SelectObject(dc, old);
    DeleteObject(font);
    DeleteObject(bmp);
    DeleteDC(dc);
    return result;
}
