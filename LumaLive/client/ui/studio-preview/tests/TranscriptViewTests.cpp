#include "TranscriptView.hpp"
#include "UiScrollBar.hpp"
#include <iostream>
#include <string>
#include <stdexcept>
using namespace luma::client::ui::preview;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
bool selected(HWND edit, size_t position, size_t width) {
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    return start == position && end == position + width;
}
void CheckTranscriptSearch(HWND edit) {
    auto first = [&] { return int(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0)); };
    auto visible = [&](size_t position) {
        const int line = int(SendMessageW(edit, EM_LINEFROMCHAR, position, 0));
        return line >= first() && line < first() + TranscriptVisibleLines(edit);
    };
    TranscriptMatch progress{4, 8};
    auto at = [&](int index, int total) { return progress.index == index && progress.total == total; };
    require(!FindTranscript(edit, L"missing", false, &progress) && at(0, 0),
            "Empty transcript retained search progress");
    const std::wstring token = L"\u4e2d\u6587\U0001F600 [a.*]";
    std::wstring text = L"\U0001F642 [abc]\r\n";
    const auto top = text.size();
    text += L"\u4e2d\u6587\U0001F600 [A.*]\r\n";
    for (int i = 0; i < 60; ++i) text += L"intervening line\r\n";
    const auto middle = text.size();
    text += token + L"\r\nNext line\r\n";
    for (int i = 0; i < 60; ++i) text += L"later line\r\n";
    ReplaceTranscriptText(edit, text.c_str());
    require(!visible(top) && !visible(middle), "Search setup did not start at tail");
    require(FindTranscript(edit, token, false, &progress) && at(1, 2) &&
            selected(edit, top, token.size()) && visible(top),
            "Forward wrap, literal punctuation, case or UTF-16 offsets failed");
    require(FindTranscript(edit, token, false, &progress) && at(2, 2) &&
            selected(edit, middle, token.size()) && visible(middle),
            "Next occurrence not selected and visible");
    require(FindTranscript(edit, token, true, &progress) && at(1, 2) &&
            selected(edit, top, token.size()) && visible(top),
            "Previous occurrence did not start before the selection");
    require(FindTranscript(edit, token, true, &progress) && at(2, 2) &&
            selected(edit, middle, token.size()) && visible(middle),
            "Previous occurrence did not wrap");
    const int reading = first();
    require(!FindTranscript(edit, L"", false, &progress) && at(0, 0) &&
            selected(edit, middle, token.size()) && first() == reading,
            "Empty search retained progress or moved the selection or viewport");
    progress = {2, 2};
    require(!FindTranscript(edit, L"[a.+]", true, &progress) && at(0, 0) &&
            selected(edit, middle, token.size()) && first() == reading,
            "Miss retained progress or moved the selection or viewport");
    text += L"Inbound caption\r\n";
    ReplaceTranscriptText(edit, text.c_str());
    require(selected(edit, middle, token.size()) && first() == reading,
            "Incoming caption interrupted search result");
    const std::wstring across = token + L"\r\nNext";
    require(FindTranscript(edit, token + L"\nNEXT", false, &progress) && at(1, 1) &&
            selected(edit, middle, across.size()),
            "LF query did not match a displayed CRLF with the correct width");
    SendMessageW(edit, EM_SETSEL, middle + 1, middle + 1);
    require(FindTranscript(edit, token + L"\rNext", true, &progress) && at(1, 1) &&
            selected(edit, middle, across.size()), "Caret inside a lone CRLF match did not wrap");
    require(FindTranscript(edit, across, true) && selected(edit, middle, across.size()),
            "Wrapped single CRLF match failed");
    FollowTranscript(edit);
    const int bottom = first();
    require(selected(edit, text.size(), 0) && bottom > reading, "Follow did not clear search and jump to tail");
    text += L"Following again\r\n";
    ReplaceTranscriptText(edit, text.c_str());
    require(selected(edit, text.size(), 0) && first() > bottom, "Append did not resume following");
    ReplaceTranscriptText(edit, L"");
}
void CheckTranscriptCounts(HWND edit) {
    TranscriptMatch progress{};
    auto expect = [&](bool backwards, int index, int offset) {
        require(FindTranscript(edit, L"aa", backwards, &progress) &&
                progress.index == index && progress.total == 2 && selected(edit, offset, 2),
                "Overlapping matches changed direction, count or selection");
    };
    ReplaceTranscriptText(edit, L"aAaAa");
    SendMessageW(edit, EM_SETSEL, 5, 5);
    expect(true, 2, 2);  // Greedy matches are [0,2) and [2,4), even from the end.
    expect(true, 1, 0);
    expect(false, 2, 2);
    expect(false, 1, 0);
    SendMessageW(edit, EM_SETSEL, 1, 1);
    expect(false, 2, 2);
    SendMessageW(edit, EM_SETSEL, 1, 3);
    expect(false, 1, 0);
    SendMessageW(edit, EM_SETSEL, 1, 3);
    expect(true, 2, 2);
    require(!FindTranscript(edit, L"longer", false, &progress) && !progress.index && !progress.total &&
            selected(edit, 2, 2), "Oversized query retained a count or changed selection");

    // Compare ordinal case handling and UTF-16 positions with the native search.
    const std::wstring text = L"\U00010400\U00010428 \u00c9\U0001F600 \u00e9\U0001F600";
    ReplaceTranscriptText(edit, text.c_str());
    for (const std::wstring query : {L"\U00010428", L"\u00e9\U0001F600"}) {
        int count = 0, last = -1;
        const int width = int(query.size());
        for (int from = 0; from + width <= int(text.size()); from = last + width) {
            const int found = FindStringOrdinal(FIND_FROMSTART, text.data() + from,
                                                int(text.size()) - from, query.data(), width, TRUE);
            if (found < 0) break;
            last = from + found;
            ++count;
        }
        SendMessageW(edit, EM_SETSEL, 0, 0);
        require(FindTranscript(edit, query, true, &progress) && progress.index == count &&
                progress.total == count && selected(edit, last, width),
                "Ordinal case matching or surrogate pair offsets differ from native search");
    }

    std::wstring repeated;
    for (int i = 0; i < 199; ++i) repeated += std::wstring(998, L'a') + L"\r\n";
    repeated += std::wstring(999, L'a') + L'b';
    ReplaceTranscriptText(edit, repeated.c_str());
    require(FindTranscript(edit, std::wstring(255, L'A') + L'B', false, &progress) &&
            progress.index == 1 && progress.total == 1 && selected(edit, repeated.size() - 256, 256),
            "Repeated prefixes skipped the last match");
    ReplaceTranscriptText(edit, L"");
}
LRESULT CALLBACK ClosingParent(HWND h,UINT m,WPARAM w,LPARAM l){
    if(m==WM_COMMAND&&HIWORD(w)==EN_VSCROLL&&GetPropW(h,L"CloseOnScroll")){
        RemovePropW(h,L"CloseOnScroll");DestroyWindow(reinterpret_cast<HWND>(l));return 0;
    }
    return DefWindowProcW(h,m,w,l);
}
int main() {
    auto parent = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 600, 400, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    auto edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY, 0, 0, 400, 180, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!parent || !edit) return 1;
    require(UiScrollBar::Install(edit,RGB(16,19,24),RGB(145,155,171),RGB(65,79,99),RGB(0,145,245)),"Scrollbar subclass failed");
    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    auto first = [&] { return int(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0)); };
    try {
        CheckTranscriptSearch(edit);
        CheckTranscriptCounts(edit);
        std::wstring text;
        for (int i = 0; i < 100; ++i) text += L"Transcript line " + std::to_wstring(i) + L"\r\n";
        ReplaceTranscriptText(edit, text.c_str());
        require(first() > 0, "Initial long transcript did not follow tail");
        require(GetWindowLongW(edit, GWL_STYLE) & WS_VSCROLL, "Overflow scrollbar hidden");
        const int bottom = first();
        SendMessageW(edit, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA * 4), 0);
        const int reading = first();
        require(reading < bottom, "Wheel did not leave tail");
        text += L"New incoming caption\r\n";
        ReplaceTranscriptText(edit, text.c_str());
        require(first() == reading, "Incoming caption interrupted wheel reading");
        // Selected text must survive a refresh, even with a nonzero scroll position.
        SendMessageW(edit, EM_SETSEL, 20, 40);
        SendMessageW(edit, EM_LINESCROLL, 0, 20 - first());
        const int selectedTop = first();
        text += L"Another caption\r\n";
        ReplaceTranscriptText(edit, text.c_str());
        DWORD start = 0, end = 0;
        SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
        require(start == 20 && end == 40, "Selection lost during refresh");
        require(first() == selectedTop, "Selection restore moved reading position");
        const int length = GetWindowTextLengthW(edit);
        SendMessageW(edit, EM_SETSEL, length, length);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
        const int resumed = first();
        text += L"Follow tail again\r\n";
        ReplaceTranscriptText(edit, text.c_str());
        require(first() > resumed, "Returning to tail did not resume following");
        ShowWindow(parent, SW_HIDE);
        for (int i = 0; i < 20; ++i) text += L"Caption while workspace is hidden\r\n";
        ReplaceTranscriptText(edit, text.c_str());
        require(first() > resumed + 15, "Hidden workspace stopped following incoming captions");
        ShowWindow(parent, SW_SHOWNOACTIVATE);
        require(first() > resumed + 15, "Revealing workspace lost the latest captions");
        // Pointer behavior uses the same native range and retains text selection.
        auto bar = [&] { SCROLLBARINFO b{sizeof(b)};require(GetScrollBarInfo(edit,OBJID_VSCROLL,&b),"Native scrollbar inaccessible");return b; };
        auto press = [&](POINT p) { SendMessageW(edit,WM_NCLBUTTONDOWN,HTVSCROLL,MAKELPARAM(p.x,p.y)); };
        auto release = [&] { SendMessageW(edit,WM_LBUTTONUP,0,0);require(GetCapture()!=edit,"Scrollbar retained capture after release"); };
        auto b=bar();const int beforeArrow=first();
        press({(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+b.dxyLineButton/2});
        require(first()==beforeArrow-1,"Scrollbar up arrow did not move one line");release();
        SendMessageW(edit,EM_LINESCROLL,0,-first());b=bar();
        press({(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.bottom-b.dxyLineButton-2});
        require(first()>1,"Scrollbar track did not page down");release();
        SendMessageW(edit,EM_SETSEL,20,40);b=bar();
        POINT thumb{(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+(b.xyThumbTop+b.xyThumbBottom)/2};
        press(thumb);
        POINT destination{thumb.x,b.rcScrollBar.bottom+80};ScreenToClient(edit,&destination);
        SendMessageW(edit,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(destination.x,destination.y));
        const int dragged=first();require(dragged>80,"Scrollbar thumb did not drag toward end");
        SendMessageW(edit,EM_GETSEL,reinterpret_cast<WPARAM>(&start),reinterpret_cast<LPARAM>(&end));
        require(start==20&&end==40,"Dragging scrollbar changed text selection");release();
        b=bar();press({(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+b.dxyLineButton/2});
        SendMessageW(edit,WM_CANCELMODE,0,0);require(GetCapture()!=edit,"Cancel did not release scrollbar capture");
        const int afterCancel=first();SendMessageW(edit,WM_TIMER,UiScrollBar::RepeatTimer,0);
        require(first()==afterCancel,"Canceled scrollbar continued to repeat");
        // System accessibility still sees the native scrollbar/range after custom drawing.
        SCROLLINFO native{sizeof(native),SIF_RANGE|SIF_PAGE|SIF_POS};
        require(GetScrollInfo(edit,SB_VERT,&native)&&native.nMax>100&&native.nPage>0,"Native scroll range lost");
        b=bar();require(!(b.rgstate[0]&STATE_SYSTEM_INVISIBLE),"Native scrollbar became inaccessible");
        ReplaceTranscriptText(edit, L"Short transcript");
        require(first() == 0, "Short transcript retained invalid viewport");
        require(!(GetWindowLongW(edit, GWL_STYLE) & WS_VSCROLL), "Short transcript retained scrollbar");
        std::wstring longRecord;longRecord.reserve(210000);
        for(int i=0;i<70000;++i)longRecord+=L"x\r\n";
        const auto lateHit = longRecord.size();
        longRecord += L"late hit\r\n";
        ReplaceTranscriptText(edit,longRecord.c_str());
        SendMessageW(edit, EM_SETSEL, 0, 0);
        SendMessageW(edit, EM_LINESCROLL, 0, -first());
        require(FindTranscript(edit, L"LATE HIT", false) && selected(edit, lateHit, 8) && first() > 65535,
                "Long transcript search truncated selection or scroll position");
        TranscriptMatch progress{};
        require(FindTranscript(edit, L"x", true, &progress) && selected(edit, lateHit - 3, 1) &&
                progress.index == 70000 && progress.total == 70000,
                "Previous search truncated the current selection or count to 16 bits");
        require(FindTranscript(edit, L"X", false, &progress) && selected(edit, 0, 1) &&
                progress.index == 1 && progress.total == 70000,
                "Forward wrap lost the long transcript count");
        FollowTranscript(edit);
        SendMessageW(edit,EM_LINESCROLL,0,-first());b=bar();
        thumb={(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+(b.xyThumbTop+b.xyThumbBottom)/2};
        press(thumb);destination={thumb.x,b.rcScrollBar.bottom+80};ScreenToClient(edit,&destination);
        SendMessageW(edit,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(destination.x,destination.y));
        require(first()>65535,"Long-record thumb position was truncated to 16 bits");
        // The range can grow or disappear while a user holds the thumb.
        for(int i=0;i<1000;++i)longRecord+=L"new\r\n";
        ReplaceTranscriptText(edit,longRecord.c_str());
        SendMessageW(edit,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(destination.x,destination.y));
        require(first()>70900,"Held thumb retained a stale range after incoming text");
        ReplaceTranscriptText(edit,L"Now short");
        SendMessageW(edit,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(destination.x,destination.y));
        require(GetCapture()!=edit,"Disappearing scrollbar did not cancel tracking");
        ReplaceTranscriptText(edit,longRecord.c_str());
        b=bar();press({(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+b.dxyLineButton/2});
        const int repeatStart=first();SendMessageW(edit,WM_TIMER,UiScrollBar::RepeatTimer,0);
        require(first()==repeatStart-1,"Held scrollbar arrow did not repeat");
        ShowWindow(edit,SW_HIDE);require(GetCapture()!=edit,"Hidden scrollbar retained capture");
        auto list=CreateWindowExW(0,L"LISTBOX",L"",WS_CHILD|WS_VISIBLE|WS_VSCROLL|LBS_NOTIFY,0,0,220,180,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
        require(list&&UiScrollBar::Install(list,RGB(16,19,24),RGB(145,155,171),RGB(65,79,99),RGB(0,145,245),true),"Participant scrollbar installation failed");
        for(int i=0;i<100;++i){auto name=L"Participant "+std::to_wstring(i);SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(name.c_str()));}
        SendMessageW(list,LB_SETCURSEL,42,0);SendMessageW(list,LB_SETTOPINDEX,30,0);
        b={sizeof(b)};require(GetScrollBarInfo(list,OBJID_VSCROLL,&b),"Participant scrollbar unavailable");
        SendMessageW(list,WM_NCLBUTTONDOWN,HTVSCROLL,MAKELPARAM((b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+b.dxyLineButton/2));
        SendMessageW(list,WM_LBUTTONUP,0,0);require(SendMessageW(list,LB_GETTOPINDEX,0,0)==29,"Participant arrow did not scroll one row");
        GetScrollBarInfo(list,OBJID_VSCROLL,&b);thumb={(b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+(b.xyThumbTop+b.xyThumbBottom)/2};
        SendMessageW(list,WM_NCLBUTTONDOWN,HTVSCROLL,MAKELPARAM(thumb.x,thumb.y));
        destination={thumb.x,b.rcScrollBar.bottom+80};ScreenToClient(list,&destination);
        SendMessageW(list,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(destination.x,destination.y));SendMessageW(list,WM_LBUTTONUP,0,0);
        require(SendMessageW(list,LB_GETTOPINDEX,0,0)>80,"Participant thumb did not scroll");
        require(SendMessageW(list,LB_GETCURSEL,0,0)==42,"Participant scroll changed selected member");
        SendMessageW(list,WM_KEYDOWN,VK_DOWN,0);require(SendMessageW(list,LB_GETCURSEL,0,0)==43,"Participant keyboard navigation changed");
        DestroyWindow(list);
        WNDCLASSW cls{};cls.lpfnWndProc=ClosingParent;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"LumaScrollbarDestroyTest";
        RegisterClassW(&cls);
        auto closing=CreateWindowExW(0,cls.lpszClassName,L"",WS_OVERLAPPEDWINDOW,0,0,400,300,nullptr,nullptr,cls.hInstance,nullptr);
        auto transient=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_VSCROLL|ES_MULTILINE|ES_READONLY,0,0,250,100,closing,nullptr,cls.hInstance,nullptr);
        require(transient&&UiScrollBar::Install(transient,RGB(16,19,24),RGB(145,155,171),RGB(65,79,99),RGB(0,145,245)),"Transient scrollbar setup failed");
        ReplaceTranscriptText(transient,longRecord.c_str());ShowWindow(closing,SW_SHOWNOACTIVATE);
        b={sizeof(b)};require(GetScrollBarInfo(transient,OBJID_VSCROLL,&b),"Transient scrollbar unavailable");
        SetPropW(closing,L"CloseOnScroll",HANDLE(1));
        SendMessageW(transient,WM_NCLBUTTONDOWN,HTVSCROLL,MAKELPARAM((b.rcScrollBar.left+b.rcScrollBar.right)/2,b.rcScrollBar.top+b.dxyLineButton/2));
        require(!IsWindow(transient),"Parent did not destroy the EDIT during its scroll notification");
        require(GetCapture()!=transient,"Destroyed scrollbar retained capture");DestroyWindow(closing);
        std::cout << "PASS: native UTF-16 transcript search, wheel/selection/following and dark scrollbar arrows/page/drag/cancel/range\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n"; DestroyWindow(parent); return 1;
    }
    DestroyWindow(parent); return 0;
}
