// Offline exercise of the actual session controls. No account, recording or model.
#include "UiTheme.hpp"
#include "AiPanel.hpp"
#include <iostream>
#include <stdexcept>

using namespace luma::client::ui::preview;
namespace {
void Require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

LRESULT CALLBACK Host(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_SIZE && w != SIZE_MINIMIZED) {
        auto* panel = reinterpret_cast<AiPanel*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        RECT client{};
        GetClientRect(window, &client);
        if (panel) panel->Place(client);
    }
    if (message == WM_GETMINMAXINFO) {
        auto& size = reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize;
        size = {MulDiv(720, GetDpiForWindow(window), 96), MulDiv(640, GetDpiForWindow(window), 96)};
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

// Dispatch only to controls on this test's own GUI thread. Never send global keystrokes.
void Key(HWND root, HWND edit, BYTE key, BYTE modifier = 0) {
    BYTE original[256]{}, state[256]{};
    Require(GetKeyboardState(original), "Cannot read test keyboard state");
    if (modifier) state[modifier] = 0x80;
    state[key] = 0x80;
    Require(SetKeyboardState(state), "Cannot set test keyboard state");
    MSG msg{edit, WM_KEYDOWN, key, 1};
    if (!IsDialogMessageW(root, &msg)) DispatchMessageW(&msg);
    Require(SetKeyboardState(original), "Cannot restore test keyboard state");
}

void CheckKeys(HWND root, HWND panel, HWND text, const std::wstring& sample) {
    const auto query = GetDlgItem(panel, 51);
    const auto first = sample.find(L"Launch");
    const auto last = sample.rfind(L"Launch");
    auto selected = [&](size_t index, size_t count) {
        DWORD start{}, end{};
        SendMessageW(text, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
        return start == index && end == index + count;
    };
    SetFocus(text);
    Key(root, text, 'F', VK_CONTROL);
    Require(query && GetFocus() == query, "Ctrl+F did not focus the session search box");
    SetWindowTextW(query, L"laUNch");
    Key(root, query, VK_RETURN);
    Require(selected(first, 6), "Enter did not find the first match");
    Key(root, query, VK_RETURN, VK_SHIFT);
    Require(selected(last, 6), "Shift+Enter did not wrap to the last match");
    const auto updated = sample + L"\r\nNew line";
    ReplaceTranscriptText(text, updated.c_str());
    Require(selected(last, 6), "Search selection changed on update");
    SendDlgItemMessageW(panel, 54, BM_CLICK, 0, 0);
    Require(selected(updated.size(), 0), "Latest did not resume at the end");
    SetWindowTextW(query, L"temporary search");
}

// The demonstration uses the production audio queue, cue timing and file writer.
// Only the recognition/translation provider is replaced in this test executable.
SessionAi::Transport OfflineProvider() {
    return [block = size_t{}, translation = size_t{}](
        const std::wstring& path, const std::string& body, const std::wstring&) mutable {
        static const std::array<std::string, 3> originals{
            "发布计划 <A> & B", "检查双向字幕", "明天见"};
        static const std::array<std::string, 3> translations{
            "Launch plan", "Check both directions", "See you tomorrow"};
        if (path == L"/transcribe" && body.size() == 480044 && block < originals.size())
            return SessionAi::Reply{true, originals[block++]};
        if (path == L"/translate?en" && translation < translations.size() &&
            body == "[小林] " + originals[translation])
            return SessionAi::Reply{true, translations[translation++]};
        return SessionAi::Reply{false, "Unexpected offline request"};
    };
}

void PrepareCaptions(SessionAi& session) {
    luma::client::media::pipeline::AudioFrame audio;
    audio.sample_rate = 48000;
    audio.channels = 1;
    audio.format = luma::client::media::pipeline::AudioSampleFormat::S16;
    audio.data.resize(480000, 0);
    session.Enable(true);
    Require(session.AutoTranslate("en"), "Offline translation unavailable");
    for (int i = 0; i < 3; ++i) session.Submit("小林", audio);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < until) {
        auto cues = session.CaptionCues();
        if (cues.size() == 3 && !cues.back().translated.empty()) {
            session.Enable(false);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("Offline caption processing timed out");
}

void Run(AiPanel::Context context, bool interactive, bool captions = false) {
    AiPanel assistant(context, OfflineProvider());
    if (captions) PrepareCaptions(assistant.session);
    const auto window = CreateWindowExW(0, L"LumaTranscriptHost",
        L"LumaLive  |  离线示例 · Offline sample", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 960, 740, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Require(window != nullptr, "Missing test window");
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&assistant));
    assistant.Open(window, true);
    RECT area{};
    GetClientRect(window, &area);
    assistant.Place(area);
    const auto panel = FindWindowExW(window, nullptr, L"LumaSessionAi", nullptr);
    Require(panel != nullptr, "Missing assistant panel");
    const auto text = GetDlgItem(panel, 4);
    Require(text && GetDlgItem(panel, 54), "Missing transcript or navigation controls");

    // Keep the panel timer for asynchronous export completion in the caption demo.
    if (!captions) {
        KillTimer(panel, 1);
        EnableWindow(GetDlgItem(panel, 56), FALSE);
    }
    for (int id = 2; id < 51; ++id)
        if (auto item = GetDlgItem(panel, id); item && id != 4) EnableWindow(item, FALSE);
    SetDlgItemTextW(panel, 1, UiLabel(
        L"离线示例 · 查找「发布」或 Launch。按 Enter 查找下一处，Shift+Enter 查找上一处。未启用录音或 AI 服务。",
        L"Offline sample. Find Launch or 发布. Use Enter for next and Shift+Enter for previous. No recording or AI service."));
    std::wstring sample =
        L"09:00   小林    明天发布桌面版。Launch checklist\r\n"
        L"09:01   Alex    We will verify both sides of the call.\r\n"
        L"09:02   小林    会前先检查摄像头和麦克风。\r\n"
        L"09:03   Alex    Check that the captions are readable.\r\n"
        L"09:04   小林    字幕可以搜索，也可以回到最新一行。\r\n"
        L"09:05   Alex    Keep the first results for comparison.\r\n"
        L"09:06   小林    请测试中英文切换和窗口缩放。\r\n"
        L"09:07   Alex    Launch review starts in ten minutes.\r\n"
        L"09:08   小林    发布前再确认两端的通话质量。\r\n"
        L"09:09   Alex    The call stayed connected after a restart.\r\n"
        L"09:10   小林    好，剩下的是双机网络测试。\r\n"
        L"09:11   Alex    Let's record the results separately.\r\n"
        L"09:12   小林    明天上午同步进展。\r\n"
        L"09:13   Alex    Launch notes will include setup steps.\r\n"
        L"09:14   小林    今天的发布讨论到这里结束。";
    if (captions) {
        SetDlgItemTextW(panel, 1, UiLabel(
            L"离线示例 · 三段合成字幕，未录音或联网。选“导出字幕”，确认保存位置后生成明文 WebVTT 文件。",
            L"Offline sample with synthetic captions. No recording or network. Choose Export VTT to save a plain text file."));
    } else {
        ReplaceTranscriptText(text, sample.c_str());
    }
    FollowTranscript(text);
    ShowWindow(window, interactive ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (interactive) {
        SetFocus(GetDlgItem(panel, captions ? 56 : 51));
        Require(SetTimer(window, 1, 900000, nullptr) != 0, "Cannot set sample time limit");
        MSG msg{};
        while (IsWindow(window) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.hwnd == window && msg.message == WM_TIMER && msg.wParam == 1) break;
            if (!IsDialogMessageW(window, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    } else {
        CheckKeys(window, panel, text, sample);
        assistant.Hide();
        Require(GetWindowTextLengthW(GetDlgItem(panel, 51)) == 0, "Search survived leaving the workspace");
    }
    Require(!assistant.session.Enabled(), "Captions must stay off");
    assistant.Close();
    if (IsWindow(window)) DestroyWindow(window);
}
}

int wmain(int argc, wchar_t** argv) {
    const bool captions = argc == 2 && std::wstring(argv[1]) == L"--captions";
    const bool demo = captions || (argc == 2 && std::wstring(argv[1]) == L"--sample");
    if (!demo && argc != 1) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // EDIT and BUTTON are built into USER32. Register the common controls
    // without requiring a v6 activation context in the console test host.
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    if (!InitCommonControlsEx(&controls)) {
        std::cerr << "Common control initialization failed: " << GetLastError() << '\n';
        return 1;
    }
    WNDCLASSW cls{};
    cls.lpszClassName = L"LumaTranscriptHost";
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = Host;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&cls)) {
        std::cerr << "Window registration failed: " << GetLastError() << '\n';
        return 1;
    }
    try {
        Run(AiPanel::Context::Call, demo, captions);
        if (!demo) {
            Run(AiPanel::Context::Meeting, false);
            std::cout << "PASS: call and meeting search keys, wrap, append, latest, hide, captions off\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
