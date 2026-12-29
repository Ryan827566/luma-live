// Standalone, offline visual fixture for the production caption renderer.
#include "CaptionOverlay.hpp"

namespace {
using luma::client::ui::preview::DrawCaptionOverlay;

constexpr wchar_t WindowClass[] = L"LumaCaptionPreview";
constexpr UINT_PTR CloseTimer = 1;
constexpr COLORREF White = RGB(243, 247, 255);
constexpr COLORREF Muted = RGB(193, 205, 224);
constexpr COLORREF Mint = RGB(106, 235, 197);

struct Participant {
    const wchar_t *name, *source, *translation;
    COLORREF background, accent;
};

constexpr Participant People[] = {
    {L"林夏", L"我们周五下午去河边拍日落，大家记得带上三脚架，提前半小时到码头集合。",
     L"Let's film the sunset by the river on Friday. Bring a tripod and meet at the pier 30 minutes early.",
     RGB(24, 62, 65), Mint},
    {L"陈屿", L"我会带两支镜头和备用电池。如果下雨，我们就去桥下拍水面的倒影。",
     L"I'll bring two lenses and spare batteries. If it rains, we can film the reflections under the bridge.",
     RGB(44, 49, 85), RGB(182, 185, 255)},
    {L"周晴", L"我来确认集合地点，稍后把路线图发给大家。",
     L"I'll check the meeting point and send everyone a map.",
     RGB(72, 46, 62), RGB(252, 182, 209)},
    {L"许安", L"最后一班渡轮几点出发？", L"When does the last ferry leave?",
     RGB(34, 57, 83), RGB(137, 206, 255)},
    {L"何川", L"末班船七点开。", L"The last boat leaves at seven.",
     RGB(75, 56, 40), RGB(255, 201, 138)},
    {L"顾言", L"我会提前买好船票。", L"I'll buy the tickets in advance.",
     RGB(47, 65, 56), RGB(163, 224, 170)},
    {L"叶青", L"码头边有家咖啡馆。", L"There's a café by the pier.",
     RGB(61, 46, 82), RGB(210, 181, 255)},
    {L"宋遥", L"我来拍沿岸的灯光。", L"I'll film the lights on the shore.",
     RGB(32, 63, 79), RGB(145, 218, 238)},
    {L"陆宁", L"好，周五见！", L"Great, see you on Friday!",
     RGB(77, 47, 47), RGB(255, 178, 155)}
};

struct Preview {
    int count = 2;
    bool bilingual = true;
};

HFONT MakeFont(int height, int weight = FW_NORMAL) {
    return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                       DEFAULT_PITCH, L"Microsoft YaHei UI");
}

void Label(HDC dc, RECT box, const wchar_t* text, HFONT font, COLORREF ink, UINT align = DT_LEFT) {
    auto previous = SelectObject(dc, font);
    SetTextColor(dc, ink);
    DrawTextW(dc, text, -1, &box, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | align);
    SelectObject(dc, previous);
}

void Panel(HDC dc, RECT box, COLORREF color, int radius) {
    SetDCBrushColor(dc, color);
    RoundRect(dc, box.left, box.top, box.right, box.bottom, 2 * radius, 2 * radius);
}

void Render(HDC dc, RECT client, const Preview& view) {
    if (IsRectEmpty(&client)) return;
    const int saved = SaveDC(dc);
    if (!saved) return;
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(NULL_PEN));
    SetBkMode(dc, TRANSPARENT);
    SetDCBrushColor(dc, RGB(14, 20, 32));
    FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    const int w = client.right, h = client.bottom;
    const int unit = std::clamp(std::min(w / 62, h / 38), 13, 22);
    const int inset = unit, gutter = unit * 2 / 3;
    const int header = unit * 7 / 2, footer = unit * 7 / 2;
    const int columns = view.count == 9 ? 3 : 2, rows = view.count / columns;
    const int width = w - 2 * inset + gutter, height = h - header - footer + gutter;
    const int labelHeight = 2 * unit;
    const int videoHeight = height / rows - gutter - labelHeight;
    const int captionSize = std::clamp(videoHeight / 9, 12, unit + (rows == 1 ? 2 : 0));
    const int diameter = std::clamp(videoHeight / 3, 26, 7 * unit);

    HFONT body = MakeFont(unit);
    HFONT title = MakeFont(unit + 3, FW_SEMIBOLD);
    HFONT avatar = MakeFont(diameter * 2 / 5, FW_SEMIBOLD);
    HFONT caption = MakeFont(captionSize);
    const auto mode = std::to_wstring(view.count) + (view.bilingual ? L" 格布局演示   ·   中英双语" : L" 格布局演示   ·   中文单语");
    Label(dc, {inset, 0, w / 2, header}, mode.c_str(), title, White);
    Label(dc, {w / 2, 0, w - inset, header}, L"离线示例  ·  不录音  ·  15 分钟后关闭", body, Muted, DT_RIGHT);

    for (int i = 0; i < view.count; ++i) {
        const auto& person = People[i];
        const int x = i % columns, y = i / columns;
        RECT tile{inset + x * width / columns, header + y * height / rows,
                  inset + (x + 1) * width / columns - gutter, header + (y + 1) * height / rows - gutter};
        if (i == 0) {
            // The active border must not shrink the caption area in the tightest grid.
            RECT outline = tile;
            InflateRect(&outline, 2, 2);
            Panel(dc, outline, Mint, gutter + 2);
        }
        Panel(dc, tile, person.background, gutter);
        RECT video = tile;
        video.bottom -= labelHeight;
        // The caption renderer reserves the lower half. Keep the avatar above it.
        const int cx = (tile.left + tile.right) / 2;
        const int cy = video.top + (video.bottom - video.top) / 4;
        RECT icon{cx - diameter / 2, cy - diameter / 2, cx + diameter / 2, cy + diameter / 2};
        const wchar_t initial[] = {person.name[0], 0};
        Panel(dc, icon, person.accent, diameter);
        Label(dc, icon, initial, avatar, person.background, DT_CENTER);
        DrawCaptionOverlay(dc, video, person.source, view.bilingual ? person.translation : L"", caption);
        Label(dc, {tile.left + unit, video.bottom, cx, tile.bottom}, person.name, body, White);
        Label(dc, {cx, video.bottom, tile.right - unit, tile.bottom},
              i == 0 ? L"主持人 · 发言中" : L"在线", body, i == 0 ? Mint : Muted, DT_RIGHT);
    }

    const auto key = [&](int x, const wchar_t* shortcut, const wchar_t* action) {
        const int cy = h - footer / 2;
        RECT cap{x, cy - unit, x + unit * 3, cy + unit};
        Panel(dc, cap, RGB(44, 59, 82), 5);
        Label(dc, cap, shortcut, body, White, DT_CENTER);
        Label(dc, {cap.right + gutter, h - footer, w - inset, h}, action, body, White);
    };
    const int left = (w - 29 * unit) / 2;
    key(left, L"空格", L"切换人数");
    key(left + 11 * unit, L"B", L"单语 / 双语");
    key(left + 23 * unit, L"Esc", L"退出");

    RestoreDC(dc, saved);
    DeleteObject(caption);
    DeleteObject(avatar);
    DeleteObject(title);
    DeleteObject(body);
}

RECT WindowBounds(int w, int h) {
    RECT rect{0, 0, w, h};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return rect;
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM key, LPARAM data) {
    static Preview view;
    switch (message) {
    case WM_GETMINMAXINFO: {
        const RECT r = WindowBounds(720, 500);
        reinterpret_cast<MINMAXINFO*>(data)->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
        return 0;
    }
    case WM_CREATE:
        return SetTimer(window, CloseTimer, 15 * 60 * 1000, nullptr) ? 0 : -1;
    case WM_TIMER:
        if (key == CloseTimer) DestroyWindow(window);
        return 0;
    case WM_KEYDOWN:
        if (data & (1L << 30)) return 0; // Ignore held keys.
        if (key == VK_ESCAPE) { DestroyWindow(window); return 0; }
        if (key == VK_SPACE) view.count = view.count == 2 ? 4 : view.count == 4 ? 9 : 2;
        else if (key == 'B') view.bilingual = !view.bilingual;
        else break;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_PRINTCLIENT: {
        RECT client{};
        GetClientRect(window, &client);
        Render(reinterpret_cast<HDC>(key), client, view);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC screen = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        HDC buffer = CreateCompatibleDC(screen);
        HBITMAP bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
        if (buffer && bitmap) {
            auto old = SelectObject(buffer, bitmap);
            Render(buffer, client, view);
            BitBlt(screen, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, old);
        } else {
            Render(screen, client, view);
        }
        if (bitmap) DeleteObject(bitmap);
        if (buffer) DeleteDC(buffer);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(window, CloseTimer);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, key, data);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = WindowClass;
    if (!RegisterClassW(&wc)) return 1;

    RECT work{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) return 1;
    const RECT preferred = WindowBounds(1120, 680);
    const LONG w = std::min(work.right - work.left, preferred.right - preferred.left);
    const LONG h = std::min(work.bottom - work.top, preferred.bottom - preferred.top);
    HWND window = CreateWindowExW(0, WindowClass, L"LumaLive 字幕预览", WS_OVERLAPPEDWINDOW,
                                  work.left + (work.right - work.left - w) / 2,
                                  work.top + (work.bottom - work.top - h) / 2,
                                  w, h, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    ShowWindow(window, show);
    MSG message{};
    int result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return result < 0 ? 1 : 0;
}
