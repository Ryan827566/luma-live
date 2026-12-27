#include "UiTheme.hpp"
#include "WindowChrome.hpp"
#include "CallMessages.hpp"
#include "CaptionOverlay.hpp"
#include "StudioPreview.hpp"
#include "PreviewMedia.hpp"
#include "AudioOutput.hpp"
#include "PreviewCall.hpp"
#include "CallNetworkLabel.hpp"
#include "AiPanel.hpp"
#include "AccountPanel.hpp"
#include "NetworkSettingsDialog.hpp"
#include "DeviceCaptureFactory.hpp"
#include "ScreenCaptureService.hpp"
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <mfplay.h>
#include <mfapi.h>
#include <wrl/client.h>
#include <atomic>
#include <array>
#include <filesystem>
#include <fstream>
#include <cwctype>
#include <vector>
#include <string>
#include <thread>

namespace luma::client::ui::preview {
namespace {
using Microsoft::WRL::ComPtr;
constexpr COLORREF Bg=UiTheme::Background, Panel=UiTheme::Surface, Border=UiTheme::Border, Ink=UiTheme::Text, Muted=UiTheme::Muted, Mint=UiTheme::Accent;
enum Id {Open=100,Camera,Microphone,Monitor,Volume,TestSound,Refresh,CameraList,MicList,Pause,Stop,FileMode,CameraMode,FullScreen,Join,Host,Room,RemoteMode,Identity,Peers,Dial,AcceptCall,RejectCall,EndCall,ShareScreen,Reconnect,Meeting,Ai,Advanced,Account,NetworkSettings,CallNetwork=131};
std::wstring Wide(const std::string& s){int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);std::wstring out(n,L' ');MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n);return out;}
std::wstring CallMessage(const std::string& value){return LocalizedCallMessage(value);}

void Fill(HDC dc,RECT r,COLORREF c){auto b=CreateSolidBrush(c);FillRect(dc,&r,b);DeleteObject(b);}
void Text(HDC dc,const std::wstring& s,RECT r,HFONT font,COLORREF color=Ink,UINT flags=DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS){auto old=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);DrawTextW(dc,s.c_str(),-1,&r,flags|DT_NOPREFIX);SelectObject(dc,old);}
std::wstring Hr(HRESULT hr){wchar_t b[24];swprintf_s(b,L"0x%08X",static_cast<unsigned>(hr));return b;}

struct PlaybackState {std::atomic<bool> closing{false},ready{false},ended{false};std::atomic<HRESULT> error{S_OK};};
class PlayerEvents final:public IMFPMediaPlayerCallback {
    std::atomic<ULONG> refs_{1};std::shared_ptr<PlaybackState> state_;
public:
    explicit PlayerEvents(std::shared_ptr<PlaybackState> s):state_(std::move(s)){}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {if(!out)return E_POINTER;*out=nullptr;if(id==__uuidof(IUnknown)||id==__uuidof(IMFPMediaPlayerCallback)){*out=static_cast<IMFPMediaPlayerCallback*>(this);AddRef();return S_OK;}return E_NOINTERFACE;}
    ULONG STDMETHODCALLTYPE AddRef() override{return ++refs_;}
    ULONG STDMETHODCALLTYPE Release() override{auto n=--refs_;if(!n)delete this;return n;}
    void STDMETHODCALLTYPE OnMediaPlayerEvent(MFP_EVENT_HEADER* event) override {
        if(state_->closing)return;
        if(FAILED(event->hrEvent)){state_->error=event->hrEvent;return;}
        if(event->eEventType==MFP_EVENT_TYPE_MEDIAITEM_CREATED){auto* created=MFP_GET_MEDIAITEM_CREATED_EVENT(event);state_->error=event->pMediaPlayer->SetMediaItem(created->pMediaItem);}
        if(event->eEventType==MFP_EVENT_TYPE_MEDIAITEM_SET){state_->error=event->pMediaPlayer->Play();state_->ready=true;}
        if(event->eEventType==MFP_EVENT_TYPE_PLAYBACK_ENDED)state_->ended=true;
    }
};

class StudioWindow {
    HWND window_{},surface_{},remoteSurface_{};HINSTANCE instance_{};
    HICON brandIcon_{},smallIcon_{},largeIcon_{};
    HFONT body_{},small_{},title_{},brand_{};HBRUSH panelBrush_{CreateSolidBrush(Panel)};
    std::array<HWND,33> controls_{};
    static constexpr int NetworkWidth=250;
    std::wstring shownNetwork_;
    ULONGLONG networkTick_{};
    bool shownRecovery_{};
    std::unique_ptr<media::IDeviceCaptureService> capture_;
    media::CaptureDeviceList cameras_,microphones_;
    media::ScreenCaptureService screen_;
    VideoMailbox video_;AudioOutput audio_;
    VideoMailbox remoteVideo_;AudioOutput remoteAudio_;PreviewCall call_;AiPanel ai_;std::atomic<bool> aiCallActive_{false};
    std::vector<std::string> shownPeers_;
    std::string contactPeer_;
    std::wstring previousRoom_,previousIdentity_;
    ULONGLONG preparedTick_{};
    CallState shownCallState_{CallState::Offline};
    enum class EndAction { Disabled, ClearSetup, CancelCall, Hangup };
    EndAction shownEndAction_{EndAction::Disabled};
    std::string reportedScreenError_;
    bool expectCamera_{false},expectMicrophone_{false};
    std::atomic<uint64_t> remoteVideos_{0},remoteAudios_{0};
    std::atomic<float> remotePeak_{0};
    std::atomic<float> peak_{0};std::atomic<bool> monitor_{false};std::atomic<uint64_t> videoCount_{0},audioCount_{0};
    std::atomic<bool> audioFailed_{false};
    std::shared_ptr<PlaybackState> playback_;
    ComPtr<IMFPMediaPlayer> player_;
    bool connectionSettings_{false};
    bool aiView_{false},meetingView_{false},meetingAiContext_{false},accountView_{false};
    AccountPanel account_;
    NetworkSettingsDialog networkSettings_;
    WindowChrome chrome_;
    bool customChrome_=false;
    bool workspaceReady_{false},uiReady_{false},devicesReady_{false};
    std::wstring accountLabel_,accountEmail_;
    std::unique_ptr<HostedMeeting> meetingPage_;
    bool cameraView_{true},paused_{false},fullscreen_{false},closing_{false};
    RECT preview_{},remotePreview_{},savedWindow_{};DWORD savedStyle_{};
    RECT entranceWindow_{};
    UINT entranceDpi_{96};
    std::wstring status_{UiLabel(L"选择摄像头，或打开一个视频 / 音频文件",L"Choose a camera or open a media file")},fileName_{UiLabel(L"尚未打开媒体",L"No media selected")};
    int width_{1440},height_{900},left_{176},right_{280},lower_{420},volume_{65};
    UINT dpi_{96};
    HWND Control(int id)const{return controls_[id-100];}
    int S(int n)const{return MulDiv(n,dpi_,96);}
    bool CompactHeight()const{return height_<740;}
    int ConnectY()const{return CompactHeight()?(connectionSettings_?328:272):(connectionSettings_?402:342);}

    void Place(int id,int x,int y,int w,int h){MoveWindow(Control(id),S(x),S(y),S(w),S(h),TRUE);}
    HWND Make(int id,const wchar_t* cls,const wchar_t* label,DWORD style){if(lstrcmpW(cls,L"COMBOBOX")==0)style|=CBS_OWNERDRAWFIXED|CBS_HASSTRINGS;auto h=CreateWindowExW(0,cls,label,WS_CHILD|(id==CallNetwork?0:WS_VISIBLE|WS_TABSTOP)|style,0,0,1,1,window_,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance_,nullptr);controls_[id-100]=h;if(lstrcmpW(cls,L"EDIT")==0)UiTheme::InstallEdit(h);SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(id==CallNetwork?small_:body_),TRUE);return h;}
    void Button(int id,const wchar_t* label){UiTheme::InstallHover(Make(id,L"BUTTON",label,BS_OWNERDRAW));}
    void UpdateIcons(){
        auto load=[&](int px){return static_cast<HICON>(LoadImageW(instance_,MAKEINTRESOURCEW(101),IMAGE_ICON,px,px,LR_DEFAULTCOLOR));};
        auto brand=load(S(20)),smallHandle=load(GetSystemMetricsForDpi(SM_CXSMICON,dpi_)),largeHandle=load(GetSystemMetricsForDpi(SM_CXICON,dpi_));
        if(window_){SendMessageW(window_,WM_SETICON,ICON_SMALL,reinterpret_cast<LPARAM>(smallHandle));SendMessageW(window_,WM_SETICON,ICON_BIG,reinterpret_cast<LPARAM>(largeHandle));}
        for(auto icon:{brandIcon_,smallIcon_,largeIcon_})if(icon)DestroyIcon(icon);brandIcon_=brand;smallIcon_=smallHandle;largeIcon_=largeHandle;
    }
    void Fonts(){UpdateIcons();for(auto f:{body_,small_,title_,brand_})if(f)DeleteObject(f);auto make=[&](int size,int weight){return CreateFontW(-S(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,ChineseUi()?L"Microsoft YaHei UI":L"Segoe UI");};body_=make(14,400);small_=make(12,400);title_=make(22,600);brand_=make(23,700);for(auto c:controls_)if(c)SendMessageW(c,WM_SETFONT,reinterpret_cast<WPARAM>(c==Control(CallNetwork)?small_:body_),TRUE);}
    RECT R(int x,int y,int w,int h)const{return {S(x),S(y),S(x+w),S(y+h)};}
    void Label(HDC dc,const std::wstring& s,int x,int y,int w,int h,HFONT f,COLORREF c=Ink,UINT flags=DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS){Text(dc,s,R(x,y,w,h),f,c,flags);}
    void CloseFile(){if(playback_)playback_->closing=true;if(player_){player_->Shutdown();player_.Reset();}playback_.reset();paused_=false;}
    void Enumerate(){
        cameras_=capture_->EnumerateDevices(media::CaptureDeviceType::Camera);microphones_=capture_->EnumerateDevices(media::CaptureDeviceType::Microphone);
        auto fill=[&](int id,const auto& list,const wchar_t* empty){SendMessageW(Control(id),CB_RESETCONTENT,0,0);for(auto& d:list.devices)SendMessageW(Control(id),CB_ADDSTRING,0,reinterpret_cast<LPARAM>(Wide(d.name).c_str()));if(list.devices.empty())SendMessageW(Control(id),CB_ADDSTRING,0,reinterpret_cast<LPARAM>(empty));SendMessageW(Control(id),CB_SETCURSEL,0,0);EnableWindow(Control(id),!list.devices.empty());};
        fill(CameraList,cameras_,UiLabel(L"未检测到摄像头",L"No camera found"));fill(MicList,microphones_,UiLabel(L"未检测到麦克风",L"No microphone found"));
        EnableWindow(Control(Camera),!cameras_.devices.empty());EnableWindow(Control(Microphone),!microphones_.devices.empty());
    }
    void ToggleCamera(){
        expectCamera_=false;
        if(screen_.IsCapturing()){screen_.Stop();call_.SetVideoSource("off");SetWindowTextW(Control(ShareScreen),UiLabel(L"共享主屏幕",L"Share screen"));}
        if(capture_->IsCameraCapturing()){capture_->StopCamera();call_.SetVideoSource("off");video_.Clear();SetWindowTextW(Control(Camera),UiLabel(L"开启摄像头",L"Start camera"));status_=UiLabel(L"摄像头已关闭",L"Camera off");}
        else {
            auto index=SendMessageW(Control(CameraList),CB_GETCURSEL,0,0);if(index<0||size_t(index)>=cameras_.devices.size())return;
            cameraView_=true;CloseFile();videoCount_=0;media::CameraCaptureConfig config;config.device_id=cameras_.devices[index].id;
            auto callback=[this](VideoFrame frame){video_.Put(frame);call_.Video(frame);++videoCount_;};
            auto result=capture_->StartCamera(config,callback);
            if(!result.IsOk()){config.width=640;config.height=480;result=capture_->StartCamera(config,callback);}
            if(result.IsOk()){expectCamera_=true;call_.SetVideoSource("camera");SetWindowTextW(Control(Camera),UiLabel(L"关闭摄像头",L"Stop camera"));status_=UiLabel(L"摄像头已开启 · 等待第一帧",L"Camera started. Waiting for video.");}
            else{OutputDebugStringW((L"LumaLive camera capture: "+Wide(result.Message())+L"\n").c_str());status_=UiLabel(L"无法开启摄像头。请刷新设备列表，或关闭占用摄像头的程序后重试。",L"Unable to start camera. Refresh devices or close another app using the camera, then try again.");}
        }
        EnableWindow(Control(CameraList),!capture_->IsCameraCapturing()&&!cameras_.devices.empty());
        InvalidateRect(surface_,nullptr,FALSE);InvalidateRect(window_,nullptr,FALSE);
    }
    void ToggleMicrophone(){
        expectMicrophone_=false;
        if(capture_->IsMicrophoneCapturing()){monitor_=false;capture_->StopMicrophone();audio_.Close();peak_=0;SetWindowTextW(Control(Microphone),UiLabel(L"开启麦克风",L"Start microphone"));SetWindowTextW(Control(Monitor),UiLabel(L"监听：关闭",L"Monitoring off"));status_=UiLabel(L"麦克风已关闭",L"Microphone off");}
        else {
            auto index=SendMessageW(Control(MicList),CB_GETCURSEL,0,0);if(index<0||size_t(index)>=microphones_.devices.size())return;
            media::AudioCaptureConfig config;config.device_id=microphones_.devices[index].id;config.channels=1;audioCount_=0;audioFailed_=false;
            auto result=capture_->StartMicrophone(config,[this](AudioFrame f){peak_=Peak(f);call_.Audio(f);if(aiCallActive_)ai_.session.Submit("local",f);++audioCount_;if(monitor_&&!audio_.Push(f))audioFailed_=true;});
            if(result.IsOk()){expectMicrophone_=true;SetWindowTextW(Control(Microphone),UiLabel(L"关闭麦克风",L"Stop microphone"));status_=UiLabel(L"麦克风已开启 · 戴上耳机后可开启监听",L"Microphone started. Use headphones for monitoring.");}else{OutputDebugStringW((L"LumaLive microphone capture: "+Wide(result.Message())+L"\n").c_str());status_=UiLabel(L"无法开启麦克风。请刷新设备列表，或关闭占用麦克风的程序后重试。",L"Unable to start microphone. Refresh devices or close another app using the microphone, then try again.");}
        }
        EnableWindow(Control(MicList),!capture_->IsMicrophoneCapturing()&&!microphones_.devices.empty());EnableWindow(Control(Monitor),capture_->IsMicrophoneCapturing());InvalidateRect(window_,nullptr,FALSE);
    }
    void OpenFile(){
        if(!workspaceReady_||!account_.IsAuthenticated())return;
        if(aiView_||meetingView_||accountView_)return;
        wchar_t path[32768]{};OPENFILENAMEW ofn{sizeof(ofn)};ofn.hwndOwner=window_;std::wstring filter=UiLabel(L"视频与音频",L"Video and audio");filter.push_back(L'\0');filter+=L"*.mp4;*.mov;*.wmv;*.avi;*.m4v;*.mp3;*.wav;*.m4a;*.wma";filter.push_back(L'\0');filter+=UiLabel(L"所有文件",L"All files");filter.push_back(L'\0');filter+=L"*.*";filter.push_back(L'\0');ofn.lpstrFilter=filter.c_str();ofn.lpstrFile=path;ofn.nMaxFile=32768;ofn.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
        if(!GetOpenFileNameW(&ofn))return;
        OpenMedia(path);
    }
    void OpenMedia(const wchar_t* path){
        screen_.Stop();call_.SetVideoSource("off");SetWindowTextW(Control(ShareScreen),UiLabel(L"共享主屏幕",L"Share screen"));
        expectCamera_=false;capture_->StopCamera();SetWindowTextW(Control(Camera),UiLabel(L"开启摄像头",L"Start camera"));
        EnableWindow(Control(CameraList),!cameras_.devices.empty());video_.Clear();
        CloseFile();cameraView_=false;fileName_=std::filesystem::path(path).filename().wstring();playback_=std::make_shared<PlaybackState>();
        auto* cb=new PlayerEvents(playback_);auto hr=MFPCreateMediaPlayer(nullptr,FALSE,0,cb,surface_,&player_);cb->Release();
        if(SUCCEEDED(hr)){player_->SetVolume(volume_/100.f);hr=player_->CreateMediaItemFromURL(path,FALSE,0,nullptr);}
        status_=SUCCEEDED(hr)?UiLabel(L"正在打开：",L"Opening: ")+fileName_:UiLabel(L"媒体无法打开：",L"Unable to open media: ")+Hr(hr);
        if(FAILED(hr))CloseFile();SetWindowTextW(Control(Pause),UiLabel(L"暂停",L"Pause"));InvalidateRect(surface_,nullptr,FALSE);InvalidateRect(window_,nullptr,FALSE);
    }
    void TestAudio(){
        if(monitor_){status_=UiLabel(L"请先关闭麦克风监听，再测试扬声器",L"Stop monitoring before testing speakers");return;}
        AudioFrame f;f.format=AudioSampleFormat::S16;f.sample_rate=48000;f.channels=1;f.data.resize(4800*2);
        for(int i=0;i<4800;++i){double envelope=std::min({1.,i/240.,(4799-i)/240.});auto sample=static_cast<int16_t>(std::sin(i*440.*6.283185307179586/48000.)*10000.*envelope);std::memcpy(f.data.data()+i*2,&sample,2);}
        audio_.Close();status_=audio_.Push(f)?UiLabel(L"已播放 440 Hz 测试音 · 请确认当前系统输出设备",L"Test tone played. Check your selected speakers."):UiLabel(L"音频输出失败 · 请检查 Windows 声音设置",L"Audio output failed. Check sound settings.");InvalidateRect(window_,nullptr,FALSE);
    }
    AiPanel& ActiveAssistant(){return meetingAiContext_&&meetingPage_?meetingPage_->Assistant():ai_;}
    void SyncCallNetwork(){
        const bool canReconnect=call_.CanReconnect();
        if(bool(IsWindowEnabled(Control(Reconnect)))!=canReconnect)
            EnableWindow(Control(Reconnect),canReconnect);

        const bool recovering=call_.Recovering();
        const bool show=workspaceReady_&&!fullscreen_&&!accountView_&&!aiView_&&!meetingView_&&
            (call_.State()==CallState::Connected||recovering);
        const bool visible=!shownNetwork_.empty();
        if(!show&&!visible)return;
        std::wstring next;
        if(show){
            // Match the stats polling interval, but reflect state changes synchronously.
            const auto now=GetTickCount64();
            if(visible&&recovering==shownRecovery_&&(recovering||now-networkTick_<1000))return;
            networkTick_=now;
            shownRecovery_=recovering;
            next=recovering?UiLabel(L"正在恢复连接",L"Reconnecting"):CallNetworkLabel(call_.NetworkStats(),ChineseUi());
        }
        if(next==shownNetwork_)return;
        shownNetwork_=next;
        const auto label=Control(CallNetwork);
        SetWindowTextW(label,next.c_str());
        const std::wstring name=show&&!recovering?
            std::wstring(UiLabel(L"往返延迟和累计丢包率，",L"Round-trip time and cumulative packet loss rate, "))+next:next;
        SetAccessibleName(label,name.c_str());
        if(show!=visible){
            ShowWindow(label,show?SW_SHOWNA:SW_HIDE);
            RECT bar=R(left_,height_-38,width_-left_,38);
            InvalidateRect(window_,&bar,FALSE);
        }
    }
    void Layout(){
        if(!uiReady_)return;
        if(customChrome_)chrome_.Layout(dpi_,fullscreen_);
        RECT rc;GetClientRect(window_,&rc);width_=MulDiv(rc.right,96,dpi_);height_=MulDiv(rc.bottom,96,dpi_);left_=width_<1280?176:224;right_=width_<1280?248:280;
        Place(CallNetwork,width_-16-NetworkWidth,height_-36,NetworkWidth,32);
        SyncCallNetwork();
        if(!workspaceReady_){
            for(auto h:controls_)if(h)ShowWindow(h,SW_HIDE);
            ShowWindow(surface_,SW_HIDE);ShowWindow(remoteSurface_,SW_HIDE);
            if(meetingPage_)ShowWindow(meetingPage_->Handle(),SW_HIDE);
            ai_.Hide();account_.Open(window_);account_.Place(R(0,40,width_,height_-40),dpi_);
            InvalidateRect(window_,nullptr,FALSE);return;
        }
        // Hide clears private search text. Preserve the active panel during resize.
        const bool meetingAssistant = aiView_ && meetingAiContext_ && meetingPage_;
        if(meetingPage_){
            meetingPage_->SetDpi(dpi_);
            ShowWindow(meetingPage_->Handle(),meetingView_?SW_SHOW:SW_HIDE);
            if(!meetingAssistant)meetingPage_->Assistant().Hide();
        }
        if(!aiView_ || meetingAssistant)ai_.Hide();
        // Hiding invalidates user lookups. Keep the active account page visible during layout.
        if(!accountView_)account_.Hide();
        if(fullscreen_&&meetingView_&&meetingPage_){MoveWindow(meetingPage_->Handle(),0,0,rc.right,rc.bottom,TRUE);ShowWindow(surface_,SW_HIDE);ShowWindow(remoteSurface_,SW_HIDE);for(auto c:controls_)if(c)ShowWindow(c,SW_HIDE);return;}
        if(fullscreen_&&!aiView_&&!accountView_){MoveWindow(surface_,0,0,rc.right,rc.bottom,TRUE);ShowWindow(remoteSurface_,SW_HIDE);for(auto c:controls_)if(c)ShowWindow(c,SW_HIDE);return;}
        ShowWindow(remoteSurface_,SW_SHOW);for(auto c:controls_)if(c&&c!=Control(CallNetwork))ShowWindow(c,SW_SHOW);ShowWindow(Control(RemoteMode),SW_SHOW);
        Place(RemoteMode,8,96,left_-16,38);Place(Meeting,8,138,left_-16,38);Place(Ai,8,180,left_-16,38);Place(Account,8,height_-72,left_-16,38);
        if(aiView_||meetingView_||accountView_){
            for(int id=Open;id<=NetworkSettings;++id)if(id!=RemoteMode&&id!=Meeting&&id!=Ai&&id!=Account)ShowWindow(Control(id),SW_HIDE);
            ShowWindow(surface_,SW_HIDE);ShowWindow(remoteSurface_,SW_HIDE);
            if(meetingView_&&meetingPage_){auto r=R(left_,40,width_-left_,height_-40);MoveWindow(meetingPage_->Handle(),r.left,r.top,r.right-r.left,r.bottom-r.top,TRUE);}
            else if(accountView_){account_.Open(window_);account_.Place(R(left_,40,width_-left_,height_-40),dpi_);}
            else{auto& assistant=ActiveAssistant();assistant.Open(window_,true);assistant.Place(R(left_,40,width_-left_,height_-40));}
            InvalidateRect(window_,nullptr,FALSE);return;
        }
        ShowWindow(surface_,SW_SHOW);
        const int x=left_+24, end=width_-right_-24, total=end-x, deck=(total-16)/2;
        const int deckHeight=std::clamp(deck*9/16,96,std::max(96,height_-546));
        preview_=R(x,130,deck,deckHeight);remotePreview_=R(x+deck+16,130,deck,deckHeight);
        MoveWindow(surface_,preview_.left,preview_.top,preview_.right-preview_.left,preview_.bottom-preview_.top,TRUE);
        MoveWindow(remoteSurface_,remotePreview_.left,remotePreview_.top,remotePreview_.right-remotePreview_.left,remotePreview_.bottom-remotePreview_.top,TRUE);
        lower_=130+deckHeight+66;
        const int sourceWidth=(total-16)/2,mx=x+sourceWidth+16,rx=width_-right_+16;
        Place(Open,end-158,52,158,32);Place(CameraMode,x,130+deckHeight+10,94,32);Place(FileMode,x+102,130+deckHeight+10,94,32);
        Place(Pause,x+206,130+deckHeight+10,74,32);Place(Stop,x+288,130+deckHeight+10,74,32);Place(FullScreen,end-112,130+deckHeight+10,112,32);
        Place(CameraList,x+12,lower_+66,sourceWidth-24,160);Place(Camera,x+12,lower_+114,sourceWidth-128,34);Place(Refresh,x+sourceWidth-108,lower_+114,96,34);
        Place(MicList,x+12,lower_+182,sourceWidth-24,160);Place(Microphone,x+12,lower_+230,sourceWidth-24,34);Place(ShareScreen,x+12,lower_+272,sourceWidth-24,28);
        Place(Monitor,mx+12,lower_+118,sourceWidth-24,34);Place(Volume,mx+12,lower_+204,sourceWidth-24,30);Place(TestSound,mx+12,lower_+250,sourceWidth-24,34);
        Place(Identity,rx,CompactHeight()?118:174,right_-32,34);Place(Room,rx,CompactHeight()?186:250,right_-32,34);Place(Advanced,rx,CompactHeight()?228:298,right_-32,28);
        ShowWindow(Control(Host),connectionSettings_?SW_SHOW:SW_HIDE);Place(Host,rx,CompactHeight()?288:356,right_-32,30);
        ShowWindow(Control(NetworkSettings),connectionSettings_?SW_SHOW:SW_HIDE);Place(NetworkSettings,rx+right_-152,CompactHeight()?260:328,120,24);
        const int connectY=ConnectY();Place(Join,rx,connectY,right_-32,38);
        Place(Peers,rx,connectY+(CompactHeight()?72:82),right_-32,140);Place(Dial,rx,connectY+(CompactHeight()?120:130),right_-32,34);
        Place(AcceptCall,rx,connectY+(CompactHeight()?162:172),(right_-40)/2,34);Place(RejectCall,rx+(right_-40)/2+8,connectY+(CompactHeight()?162:172),(right_-40)/2,34);
        Place(EndCall,rx,connectY+(CompactHeight()?204:216),(right_-40)/2,34);Place(Reconnect,rx+(right_-40)/2+8,connectY+(CompactHeight()?204:216),(right_-40)/2,34);
        ShowWindow(Control(Pause),!cameraView_?SW_SHOW:SW_HIDE);ShowWindow(Control(Stop),!cameraView_?SW_SHOW:SW_HIDE);
        if(player_&&!cameraView_)player_->UpdateVideo();InvalidateRect(window_,nullptr,FALSE);
    }
    const wchar_t* CallStateLabel()const{
        if(call_.Recovering())return UiLabel(L"正在恢复连接",L"Reconnecting");
        switch(call_.State()){
        case CallState::Joining:return UiLabel(L"正在加入",L"Joining room");
        case CallState::Ready:
            if(contactPeer_.empty())return UiLabel(L"就绪 · 请选择通话对象",L"Ready. Choose a participant.");
            return call_.Participants().empty()?UiLabel(L"等待好友加入房间",L"Waiting for your contact"):
                UiLabel(L"好友已加入，可以发起通话",L"Your contact has joined");
        case CallState::Outgoing:return UiLabel(L"呼叫中 · 等待对方接听",L"Calling. Waiting for an answer.");
        case CallState::Incoming:return UiLabel(L"收到来电 · 请接听或拒绝",L"Incoming call. Accept or decline.");
        case CallState::Connecting:return UiLabel(L"正在连接音视频",L"Connecting audio and video");
        case CallState::Connected:return UiLabel(L"通话已连接",L"Call connected");
        default:return contactPeer_.empty()?UiLabel(L"未加入房间",L"Join a room to start"):
            UiLabel(L"好友通话已准备，尚未加入",L"Join the room to call");
        }
    }
    void PaintSurface(HWND target,HDC dc){
        RECT r;GetClientRect(target,&r);Fill(dc,r,RGB(5,7,10));const bool remote=target==remoteSurface_;
        if(!remote&&!cameraView_&&player_&&playback_&&playback_->ready){player_->UpdateVideo();return;}
        auto frame=remote?remoteVideo_.Get():(cameraView_?video_.Get():nullptr);
        if(frame){double ratio=std::min(double(r.right)/frame->width,double(r.bottom)/frame->height);int w=int(frame->width*ratio),h=int(frame->height*ratio);BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=frame->width;info.bmiHeader.biHeight=-static_cast<LONG>(frame->height);info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;SetStretchBltMode(dc,COLORONCOLOR);StretchDIBits(dc,(r.right-w)/2,(r.bottom-h)/2,w,h,0,0,frame->width,frame->height,frame->data.data(),&info,DIB_RGB_COLORS,SRCCOPY);}
        else {
            const wchar_t *title,*hint;
            if(!remote){
                title=cameraView_?UiLabel(L"摄像头尚未开启",L"Your camera is off"):UiLabel(L"本地媒体预览",L"Local media preview");
                hint=cameraView_?UiLabel(L"选择下方设备，开启视频输入",L"Select a device below to start video"):UiLabel(L"打开视频或音频文件开始播放",L"Open a video or audio file to play");
            }else if(!contactPeer_.empty()&&(call_.State()==CallState::Offline||call_.State()==CallState::Ready)){
                title=CallStateLabel();
                hint=call_.Participants().empty()?UiLabel(L"请和好友使用同一信令服务器",L"Use the same signaling server."):
                    UiLabel(L"点击“发起视频通话”或等待来电",L"Select Start call or wait for a call.");
            }else{
                title=call_.State()==CallState::Connected&&call_.RemoteVideoSource()=="off"?UiLabel(L"对方已关闭视频",L"Remote camera is off"):UiLabel(L"等待远端画面",L"Waiting for the other participant");
                hint=contactPeer_.empty()?UiLabel(L"选择房间内的对象，接听后开始通话",L"Choose someone in your room to call"):CallStateLabel();
            }
            RECT t{S(20),r.bottom/2-S(28),r.right-S(20),r.bottom/2};
            Text(dc,title,t,body_,Ink,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
            t.top+=S(34);t.bottom+=S(34);
            Text(dc,hint,t,small_,Muted,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        }
        if(call_.State()==CallState::Connected){auto caption=ai_.session.CaptionFor(remote?"remote":"local");DrawCaptionOverlay(dc,r,Wide(caption.original),Wide(caption.translated),body_);}
    }
    void Paint(HDC dc){
        RECT all;GetClientRect(window_,&all);Fill(dc,all,Bg);if(fullscreen_)return;
        if(!workspaceReady_){DrawIconEx(dc,S(18),S(10),brandIcon_,S(20),S(20),0,nullptr,DI_NORMAL);Label(dc,L"LumaLive",50,7,150,28,body_);return;}
        const int x=left_+24,end=width_-right_-24,total=end-x,deck=(total-16)/2,sourceWidth=(total-16)/2,mx=x+sourceWidth+16,rx=width_-right_+16;
        Fill(dc,R(0,0,left_,height_),UiTheme::Sidebar);Fill(dc,R(left_,40,width_-left_,56),Bg);Fill(dc,R(width_-right_,40,right_,height_-40),Panel);
        Fill(dc,R(width_-right_,40,1,height_),Border);Fill(dc,R(left_,95,width_-left_-right_,1),Border);
        DrawIconEx(dc,S(18),S(15),brandIcon_,S(20),S(20),0,nullptr,DI_NORMAL);Label(dc,L"LumaLive",50,12,left_-60,28,body_);
        Label(dc,UiLabel(L"工作空间",L"Workspace"),20,60,left_-40,24,small_,Muted);
        Fill(dc,R(16,height_-86,left_-32,1),Border);
        Label(dc,accountEmail_,48,height_-33,left_-60,20,small_,Muted);
        if(meetingView_){Fill(dc,R(left_,40,width_-left_,height_-40),Bg);return;}
        if(aiView_||accountView_){Fill(dc,R(left_,40,width_-left_,height_-40),Bg);return;}
        Label(dc,UiLabel(L"视频通话",L"Video calls"),x,50,total-174,36,title_);
        const bool localVideo=(cameraView_&&(capture_->IsCameraCapturing()||screen_.IsCapturing()))||(!cameraView_&&player_&&playback_&&playback_->ready);
        Label(dc,UiLabel(L"我的画面",L"Your preview"),x,100,deck,28,small_,localVideo?Mint:Muted);Label(dc,UiLabel(L"对方画面",L"Other participant"),x+deck+16,100,deck,28,small_,call_.Active()?Mint:Muted);
        RECT border=preview_;InflateRect(&border,1,1);Fill(dc,border,localVideo?Mint:Border);border=remotePreview_;InflateRect(&border,1,1);Fill(dc,border,call_.Active()?Mint:Border);
        Fill(dc,R(x,lower_,total,1),Border);
        Label(dc,UiLabel(L"输入设备",L"Input devices"),x+12,lower_+8,sourceWidth-24,28,body_);
        Label(dc,UiLabel(L"摄像头",L"Camera"),x+12,lower_+40,sourceWidth-24,22,small_);Label(dc,UiLabel(L"麦克风",L"Microphone"),x+12,lower_+154,sourceWidth-24,24,small_);
        Label(dc,UiLabel(L"音频",L"Audio"),mx+12,lower_+8,sourceWidth-24,28,body_);
        Label(dc,UiLabel(L"我的麦克风",L"Your microphone"),mx+12,lower_+42,sourceWidth/2,22,small_);Label(dc,UiLabel(L"对方声音",L"Other participant"),mx+sourceWidth/2+6,lower_+42,sourceWidth/2-18,22,small_);
        const int meterWidth=(sourceWidth-36)/2;const float localPeak=std::clamp(peak_.load(),0.f,1.f),remotePeak=std::clamp(remotePeak_.load(),0.f,1.f);
        Fill(dc,R(mx+12,lower_+76,meterWidth,8),Border);Fill(dc,R(mx+12,lower_+76,int(meterWidth*localPeak),8),RGB(47,207,127));Fill(dc,R(mx+sourceWidth/2+6,lower_+76,meterWidth,8),Border);Fill(dc,R(mx+sourceWidth/2+6,lower_+76,int(meterWidth*remotePeak),8),RGB(47,207,127));
        Label(dc,capture_&&capture_->IsMicrophoneCapturing()?UiLabel(L"正在采集",L"Capturing"):UiLabel(L"输入关闭",L"Input off"),mx+12,lower_+90,meterWidth,20,small_,Muted);Label(dc,remoteAudios_>0?UiLabel(L"已收到音频",L"Receiving audio"):UiLabel(L"等待音频",L"Waiting for audio"),mx+sourceWidth/2+6,lower_+90,meterWidth,20,small_,Muted);
        Label(dc,UiLabel(L"输出音量  ",L"Output volume  ")+std::to_wstring(volume_)+L"%",mx+12,lower_+172,sourceWidth-24,24,body_);
        Label(dc,UiLabel(L"通话连接",L"Call connection"),rx,54,right_-32,30,body_,Ink);
        if(!CompactHeight())Label(dc,contactPeer_.empty()?UiLabel(L"与房间内的成员发起一对一通话",L"Call someone in your room"):
            UiLabel(L"仅与邀请中的好友通话",L"Only this contact can be called"),rx,104,right_-32,28,small_,Muted);
        Label(dc,UiLabel(L"显示名称",L"Display name"),rx,CompactHeight()?92:146,right_-32,22,small_,Muted);
        Label(dc,UiLabel(L"房间号码",L"Room"),rx,CompactHeight()?160:222,right_-32,22,small_,Muted);
        if(connectionSettings_)Label(dc,UiLabel(L"服务器地址",L"Server address"),rx,CompactHeight()?262:330,right_-160,22,small_,Muted);
        const int connectY=ConnectY();
        Label(dc,contactPeer_.empty()?UiLabel(L"选择通话对象",L"Choose a participant"):UiLabel(L"通话好友",L"Contact"),rx,connectY+(CompactHeight()?46:54),right_-32,22,small_,Muted);
        const auto state=CallStateLabel();
        Label(dc,state,rx,CompactHeight()?connectY+244:(connectionSettings_?672:620),right_-32,CompactHeight()?20:26,body_,call_.State()==CallState::Incoming?RGB(255,187,80):(call_.State()==CallState::Offline||call_.State()==CallState::Ready?Muted:Mint));
        if(!call_.Remote().empty())Label(dc,Wide(call_.Remote())+L"   "+std::to_wstring(call_.DurationSeconds())+UiLabel(L" 秒",L" s"),rx,CompactHeight()?connectY+266:(connectionSettings_?704:650),right_-32,24,small_,Muted);
        Fill(dc,R(left_,height_-38,width_-left_,38),Bg);Fill(dc,R(left_,height_-39,width_-left_,1),Border);
        const int reserve=shownNetwork_.empty()?0:NetworkWidth+12;
        Label(dc,status_,x,height_-36,width_-x-16-reserve,32,small_,Muted);
    }
    // Render only this application's own drawing and controls, without capturing the desktop.
    bool RenderCheck(const std::filesystem::path& path){
        if(!path.is_absolute())return false;
        RECT bounds{};GetClientRect(window_,&bounds);const int w=bounds.right,h=bounds.bottom;
        auto reference=GetDC(window_);auto dc=CreateCompatibleDC(reference);auto bitmap=CreateCompatibleBitmap(reference,w,h);ReleaseDC(window_,reference);
        if(!dc||!bitmap){if(dc)DeleteDC(dc);if(bitmap)DeleteObject(bitmap);return false;}
        const auto previous=SelectObject(dc,bitmap);Paint(dc);
        for(auto target:{surface_,remoteSurface_}){RECT r;GetWindowRect(target,&r);MapWindowPoints(nullptr,window_,reinterpret_cast<POINT*>(&r),2);auto saved=SaveDC(dc);IntersectClipRect(dc,r.left,r.top,r.right,r.bottom);SetViewportOrgEx(dc,r.left,r.top,nullptr);PaintSurface(target,dc);RestoreDC(dc,saved);}
        for(auto control:controls_){if(!control||(GetWindowLongPtrW(control,GWL_STYLE)&WS_VISIBLE)==0)continue;RECT r;GetWindowRect(control,&r);MapWindowPoints(nullptr,window_,reinterpret_cast<POINT*>(&r),2);auto saved=SaveDC(dc);IntersectClipRect(dc,r.left,r.top,r.right,r.bottom);SetViewportOrgEx(dc,r.left,r.top,nullptr);SendMessageW(control,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_NONCLIENT|PRF_ERASEBKGND);RestoreDC(dc,saved);}
        SelectObject(dc,previous);
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=w;info.bmiHeader.biHeight=-h;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4);const bool copied=GetDIBits(dc,bitmap,0,h,pixels.data(),&info,DIB_RGB_COLORS)==h;DeleteObject(bitmap);DeleteDC(dc);if(!copied)return false;
        BITMAPFILEHEADER header{};header.bfType=0x4d42;header.bfOffBits=sizeof(header)+sizeof(BITMAPINFOHEADER);header.bfSize=header.bfOffBits+static_cast<DWORD>(pixels.size());std::ofstream output(path,std::ios::binary);output.write(reinterpret_cast<const char*>(&header),sizeof(header));output.write(reinterpret_cast<const char*>(&info.bmiHeader),sizeof(BITMAPINFOHEADER));output.write(reinterpret_cast<const char*>(pixels.data()),static_cast<std::streamsize>(pixels.size()));return output.good();
    }
    static std::wstring Option(const wchar_t* name){
        // The two diagnostic options accept a Windows path, optionally enclosed in quotes.
        const std::wstring command=GetCommandLineW();size_t at=0;
        auto token=[&](){while(at<command.size()&&iswspace(command[at]))++at;std::wstring value;bool quoted=false;while(at<command.size()){const auto c=command[at++];if(c==L'"'){quoted=!quoted;continue;}if(!quoted&&iswspace(c))break;value+=c;}return value;};
        while(at<command.size()){if(token()==name)return token();}return {};
    }
    void DrawButton(const DRAWITEMSTRUCT& d){
        if(d.CtlType==ODT_COMBOBOX){UiTheme::DrawComboItem(d,body_);return;}
        bool primary=d.CtlID==Join||d.CtlID==Dial||d.CtlID==AcceptCall,selected=(d.CtlID==Ai&&aiView_)||(d.CtlID==Account&&accountView_)||(d.CtlID==RemoteMode&&!aiView_&&!meetingView_&&!accountView_)||(d.CtlID==Meeting&&meetingView_)||(d.CtlID==CameraMode&&cameraView_)||(d.CtlID==FileMode&&!cameraView_);bool disabled=(d.itemState&ODS_DISABLED)!=0;
        if(d.CtlID==RemoteMode||d.CtlID==Meeting||d.CtlID==Ai||d.CtlID==Account){const auto icon=d.CtlID==RemoteMode?UiTheme::NavIcon::Call:d.CtlID==Meeting?UiTheme::NavIcon::Meeting:d.CtlID==Ai?UiTheme::NavIcon::Assistant:UiTheme::NavIcon::Account;UiTheme::DrawNavigation(d,body_,selected,icon);return;}
        if(d.CtlID==CameraMode||d.CtlID==FileMode){UiTheme::DrawTab(d,body_,selected);return;}
        const bool onCanvas=d.CtlID==Open||d.CtlID==Pause||d.CtlID==Stop||d.CtlID==FullScreen||d.CtlID==Camera||d.CtlID==Refresh||d.CtlID==Microphone||d.CtlID==ShareScreen||d.CtlID==Monitor||d.CtlID==TestSound;
        UiTheme::DrawButton(d,body_,primary,selected,(d.CtlID==EndCall&&shownEndAction_!=EndAction::ClearSetup)||d.CtlID==RejectCall,onCanvas?Bg:Panel);
    }
    void Fullscreen(){
        if(!workspaceReady_||!account_.IsAuthenticated())return;
        if((aiView_||accountView_)&&!fullscreen_)return;
        fullscreen_=!fullscreen_;if(fullscreen_){GetWindowRect(window_,&savedWindow_);savedStyle_=static_cast<DWORD>(GetWindowLongPtrW(window_,GWL_STYLE));SetWindowLongPtrW(window_,GWL_STYLE,savedStyle_&~WS_OVERLAPPEDWINDOW);MONITORINFO mi{sizeof(mi)};GetMonitorInfoW(MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST),&mi);SetWindowPos(window_,HWND_TOP,mi.rcMonitor.left,mi.rcMonitor.top,mi.rcMonitor.right-mi.rcMonitor.left,mi.rcMonitor.bottom-mi.rcMonitor.top,SWP_FRAMECHANGED);}else{SetWindowLongPtrW(window_,GWL_STYLE,savedStyle_);SetWindowPos(window_,nullptr,savedWindow_.left,savedWindow_.top,savedWindow_.right-savedWindow_.left,savedWindow_.bottom-savedWindow_.top,SWP_FRAMECHANGED|SWP_NOZORDER);}Layout();
    }
    bool CanPrepareCall()const{
        return !closing_&&workspaceReady_&&accountView_&&account_.IsAuthenticated()&&
            !call_.Active()&&!(meetingPage_&&meetingPage_->Active());
    }
    std::wstring InputText(int id)const{
        std::wstring value(GetWindowTextLengthW(Control(id))+1,L'\0');
        value.resize(GetWindowTextW(Control(id),value.data(),static_cast<int>(value.size())));
        return value;
    }
    EndAction CurrentEndAction()const{
        if(!call_.Active())
            return !contactPeer_.empty()&&call_.State()==CallState::Offline?EndAction::ClearSetup:EndAction::Disabled;
        switch(call_.State()){
        case CallState::Outgoing:return EndAction::CancelCall;
        case CallState::Connecting:
        case CallState::Connected:return EndAction::Hangup;
        default:return EndAction::Disabled;
        }
    }
    void SyncEndButton(){
        const auto action=CurrentEndAction();
        if(action==shownEndAction_)return;
        shownEndAction_=action;
        SetWindowTextW(Control(EndCall),action==EndAction::ClearSetup?UiLabel(L"取消准备",L"Clear setup"):
            action==EndAction::CancelCall?UiLabel(L"取消呼叫",L"Cancel call"):UiLabel(L"结束通话",L"End call"));
        EnableWindow(Control(EndCall),action!=EndAction::Disabled);
    }
    void ResetContactRoom(int keepEdit=0){
        if(contactPeer_.empty())return;
        contactPeer_.clear();
        if(keepEdit!=Room)SetWindowTextW(Control(Room),previousRoom_.c_str());
        if(keepEdit!=Identity)SetWindowTextW(Control(Identity),previousIdentity_.c_str());
        previousRoom_.clear();previousIdentity_.clear();
        SyncEndButton();
        if(keepEdit)status_=UiLabel(L"已切换到手动设置，通话邀请仍可从联系人中打开。",L"Manual setup. You can reopen the invite from Contacts.");
        InvalidateRect(window_,nullptr,FALSE);
    }
    bool PrepareContactRoom(const std::string& room,const std::string& own,const std::string& other){
        if(room.empty()){
            if(!call_.Active()&&!contactPeer_.empty()){
                ResetContactRoom();
                status_=UiLabel(L"联系人已变更，已取消通话准备。",L"Contacts changed. Call setup cleared.");
            }
            return true;
        }
        if(!CanPrepareCall()||other.empty()||own.empty()||own==other)return false;
        ResetContactRoom();
        previousRoom_=InputText(Room);
        previousIdentity_=InputText(Identity);
        SetWindowTextW(Control(Room),Wide(room).c_str());
        SetWindowTextW(Control(Identity),Wide(own).c_str());
        contactPeer_=other;
        preparedTick_=GetTickCount64();
        SyncEndButton();
        connectionSettings_=true;
        Command(RemoteMode);
        status_=UiLabel(L"与好友核对信令服务器后加入房间。取消准备只恢复本地设置，不会撤回邀请。",
                        L"Check the signaling server with your contact, then join. Clear setup restores local settings and keeps the invite.");
        SetFocus(Control(Join));
        return true;
    }
    void Command(int id){
        if(!workspaceReady_||!account_.IsAuthenticated())return;
        if(id==Advanced){connectionSettings_=!connectionSettings_;Layout();return;}
        if(id==NetworkSettings){networkSettings_.Open(window_,[this]{return !closing_&&workspaceReady_&&account_.IsAuthenticated();});return;}
        if(meetingPage_&&meetingPage_->Active()&&(id==Camera||id==Microphone||id==ShareScreen||id==Join)){status_=UiLabel(L"请先离开会议，再开始通话或本地采集",L"Leave the meeting before starting a call or local capture.");InvalidateRect(window_,nullptr,FALSE);return;}
        switch(id){
        case Account:if(fullscreen_)Fullscreen();accountView_=true;aiView_=false;meetingView_=false;Layout();break;
        case Ai:if(fullscreen_)Fullscreen();accountView_=false;aiView_=true;meetingView_=false;Layout();break;
        case Meeting:{if(fullscreen_)Fullscreen();if(!meetingPage_)meetingPage_=CreateHostedMeeting(instance_,window_);if(meetingPage_){meetingView_=true;aiView_=false;accountView_=false;meetingAiContext_=true;Layout();}break;}
        case Open:OpenFile();break;
        case Camera:ToggleCamera();break;
        case ShareScreen:if(screen_.IsCapturing()){screen_.Stop();call_.SetVideoSource("off");video_.Clear();SetWindowTextW(Control(ShareScreen),UiLabel(L"共享主屏幕",L"Share screen"));status_=UiLabel(L"屏幕共享已停止",L"Screen sharing stopped");}else{expectCamera_=false;capture_->StopCamera();SetWindowTextW(Control(Camera),UiLabel(L"开启摄像头",L"Start camera"));EnableWindow(Control(CameraList),!cameras_.devices.empty());CloseFile();cameraView_=true;videoCount_=0;reportedScreenError_.clear();call_.SetVideoSource("off");if(screen_.Start([this](VideoFrame f){video_.Put(f);call_.Video(f);++videoCount_;})){call_.SetVideoSource("screen");SetWindowTextW(Control(ShareScreen),UiLabel(L"停止共享主屏幕",L"Stop sharing"));status_=UiLabel(L"正在共享主屏幕 · 通话接通后对方可见",L"Sharing your screen with the connected participant");}else{reportedScreenError_=screen_.LastError();OutputDebugStringW((L"LumaLive screen capture: "+Wide(reportedScreenError_)+L"\n").c_str());status_=UiLabel(L"无法启动屏幕共享，请检查显示器连接后重试",L"Cannot start screen sharing. Check the display connection and try again.");}}break;
        case Microphone:ToggleMicrophone();break;
        case Monitor:monitor_=!monitor_;if(!monitor_)audio_.Close();SetWindowTextW(Control(Monitor),monitor_?UiLabel(L"监听：开启",L"Monitoring on"):UiLabel(L"监听：关闭",L"Monitoring off"));break;
        case TestSound:TestAudio();break;
        case Refresh:if(capture_->IsCameraCapturing()||capture_->IsMicrophoneCapturing())status_=UiLabel(L"请先关闭采集，再刷新设备列表",L"Stop capture before refreshing devices");else{Enumerate();status_=UiLabel(L"设备列表已刷新",L"Devices refreshed");}break;
        case CameraMode:cameraView_=true;if(player_)player_->Pause();paused_=true;break;
        case FileMode:cameraView_=false;if(!player_)OpenFile();else{auto hr=player_->Play();if(FAILED(hr))status_=UiLabel(L"播放失败：",L"Playback failed: ")+Hr(hr);else{paused_=false;SetWindowTextW(Control(Pause),UiLabel(L"暂停",L"Pause"));}}break;
        case RemoteMode:if(fullscreen_)Fullscreen();aiView_=false;meetingView_=false;accountView_=false;meetingAiContext_=false;Layout();break;
        case Join:{
            if(call_.Active()){call_.Stop();ResetContactRoom();remoteVideo_.Clear();remoteAudio_.Close();remotePeak_=0;remoteVideos_=0;remoteAudios_=0;SetWindowTextW(Control(Join),UiLabel(L"加入房间",L"Join room"));status_=UiLabel(L"已离开房间",L"Left the room");EnableWindow(Control(Host),TRUE);EnableWindow(Control(Room),TRUE);EnableWindow(Control(Identity),TRUE);break;}
            wchar_t host[256]{},room[128]{};GetWindowTextW(Control(Host),host,256);GetWindowTextW(Control(Room),room,128);
            auto utf8=[](const std::wstring& s){int n=WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0,nullptr,nullptr);std::string out(n,' ');WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n,nullptr,nullptr);return out;};
            auto endpoint=utf8(host);auto pos=endpoint.rfind(':');int port=9000;
            if(pos!=std::string::npos){try{size_t consumed=0;auto portText=endpoint.substr(pos+1);port=std::stoi(portText,&consumed);if(consumed!=portText.size())port=0;}catch(...){port=0;}endpoint.resize(pos);}
            if(endpoint.empty()||port<1||port>65535||!*room){status_=UiLabel(L"请填写有效服务器地址、端口和房间",L"Enter a valid server, port and room");break;}
            webrtc::WebRtcCallbacks cb;remoteVideos_=0;remoteAudios_=0;
            cb.on_remote_video=[this](VideoFrame f){remoteVideo_.Put(f);++remoteVideos_;};
            cb.on_remote_audio=[this](AudioFrame f){remotePeak_=Peak(f);if(aiCallActive_)ai_.session.Submit("remote",f);if(!remoteAudio_.Push(f))audioFailed_=true;++remoteAudios_;};
            wchar_t identity[128]{};GetWindowTextW(Control(Identity),identity,128);const auto peer=utf8(identity);if(peer.empty()){status_=UiLabel(L"请输入参与者编号",L"Enter your display name");break;}
            const auto started=contactPeer_.empty()
                ?call_.Start(endpoint,static_cast<uint16_t>(port),utf8(room),peer,std::move(cb))
                :call_.StartForContact(endpoint,static_cast<uint16_t>(port),utf8(room),peer,contactPeer_,std::move(cb),LoadPreviewRtcConfig());
            if(started){
                SetWindowTextW(Control(Join),UiLabel(L"离开房间",L"Leave room"));
                for(int field:{Host,Room,Identity})EnableWindow(Control(field),FALSE);
                status_=contactPeer_.empty()?UiLabel(L"正在加入房间，成功后选择对象发起通话",L"Joining room. Choose a participant once connected."):
                    UiLabel(L"正在加入好友通话房间。",L"Joining the room for your contact call.");
            }else status_=UiLabel(L"无法加入房间 · 请先启动信令服务器，并检查地址及端口",L"Unable to join. Check that the server is running and the address is correct.");
            break;
        }
        case Reconnect:
            if(call_.CanReconnect()){
                call_.Reconnect();
                status_=CallMessage(call_.LastStatus());
            }
            break;
        case Dial:{auto index=SendMessageW(Control(Peers),CB_GETCURSEL,0,0);if(index>=0&&size_t(index)<shownPeers_.size())call_.Call(shownPeers_[index]);status_=CallMessage(call_.LastStatus());break;}
        case AcceptCall:call_.Accept();status_=CallMessage(call_.LastStatus());break;
        case RejectCall:call_.Reject();status_=CallMessage(call_.LastStatus());break;
        case EndCall:
            // A stale click must never turn a local reset into a hangup or decline.
            if(shownEndAction_!=CurrentEndAction())break;
            if(shownEndAction_==EndAction::ClearSetup){
                ResetContactRoom();
                status_=UiLabel(L"已恢复原房间号和显示名称。邀请未撤回，可从联系人中重新打开。",
                    L"Room and display name restored. You can reopen the invite from Contacts.");
                SetFocus(Control(Room));
            }else if(shownEndAction_==EndAction::CancelCall||shownEndAction_==EndAction::Hangup){
                call_.Hangup();status_=CallMessage(call_.LastStatus());
            }
            break;
        case Pause:if(player_&&!cameraView_){MFP_MEDIAPLAYER_STATE s;player_->GetState(&s);auto hr=s==MFP_MEDIAPLAYER_STATE_PLAYING?player_->Pause():player_->Play();if(FAILED(hr))status_=UiLabel(L"播放控制失败：",L"Playback failed: ")+Hr(hr);paused_=s==MFP_MEDIAPLAYER_STATE_PLAYING;SetWindowTextW(Control(Pause),paused_?UiLabel(L"继续",L"Resume"):UiLabel(L"暂停",L"Pause"));}break;
        case Stop:CloseFile();fileName_=UiLabel(L"尚未打开媒体",L"No media selected");status_=UiLabel(L"媒体播放已停止",L"Playback stopped");break;
        case FullScreen:Fullscreen();break;
        }
        SyncEndButton();
        SyncCallNetwork();
        InvalidateRect(window_,nullptr,FALSE);InvalidateRect(surface_,nullptr,FALSE);for(int i:{CameraMode,FileMode,RemoteMode})InvalidateRect(Control(i),nullptr,TRUE);
    }
    RECT WorkArea()const{MONITORINFO info{sizeof(info)};GetMonitorInfoW(MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST),&info);return info.rcWork;}
    void PlaceEntrance(){
        const auto area=WorkArea();const int aw=area.right-area.left,ah=area.bottom-area.top;
        const int w=std::min(aw,std::clamp(entranceWindow_.right>entranceWindow_.left?MulDiv(entranceWindow_.right-entranceWindow_.left,dpi_,entranceDpi_):S(560),S(480),S(960)));
        const int h=std::min(ah,std::clamp(entranceWindow_.bottom>entranceWindow_.top?MulDiv(entranceWindow_.bottom-entranceWindow_.top,dpi_,entranceDpi_):S(560),S(560),S(800)));
        const int x=entranceWindow_.right>entranceWindow_.left?std::clamp(int(entranceWindow_.left),int(area.left),int(area.right)-w):area.left+(aw-w)/2;
        const int y=entranceWindow_.bottom>entranceWindow_.top?std::clamp(int(entranceWindow_.top),int(area.top),int(area.bottom)-h):area.top+(ah-h)/2;
        SetWindowPos(window_,nullptr,x,y,w,h,SWP_NOZORDER|SWP_NOACTIVATE);
    }
    void SyncAccount(){
        const bool authenticated=account_.IsAuthenticated();
        if(authenticated!=workspaceReady_){
            if(authenticated){
                entranceDpi_=dpi_;
                if(!IsZoomed(window_))GetWindowRect(window_,&entranceWindow_);
                else {WINDOWPLACEMENT placement{sizeof(placement)};if(GetWindowPlacement(window_,&placement)){entranceWindow_=placement.rcNormalPosition;MONITORINFO info{sizeof(info)};GetMonitorInfoW(MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST),&info);OffsetRect(&entranceWindow_,info.rcWork.left-info.rcMonitor.left,info.rcWork.top-info.rcMonitor.top);}}
            }
            if(!authenticated){
                networkSettings_.Close();
                // Restore geometry before locking commands; account loss always ends media.
                if(fullscreen_){fullscreen_=false;SetWindowLongPtrW(window_,GWL_STYLE,savedStyle_);SetWindowPos(window_,nullptr,savedWindow_.left,savedWindow_.top,savedWindow_.right-savedWindow_.left,savedWindow_.bottom-savedWindow_.top,SWP_FRAMECHANGED|SWP_NOZORDER);}
                aiCallActive_=false;ai_.session.Enable(false);
                monitor_=false;expectCamera_=false;expectMicrophone_=false;screen_.Stop();
                if(capture_){capture_->StopCamera();capture_->StopMicrophone();}
                call_.Stop();remoteAudio_.Close();audio_.Close();CloseFile();video_.Clear();remoteVideo_.Clear();
                // Stop active media before joining any pending AI HTTP worker.
                ai_.Close();LocalAiService::Instance().Stop();meetingPage_.reset();ai_.session.Reset();
                peak_=0;remotePeak_=0;shownPeers_.clear();SendMessageW(Control(Peers),CB_RESETCONTENT,0,0);
                SetWindowTextW(Control(Camera),UiLabel(L"开启摄像头",L"Start camera"));SetWindowTextW(Control(Microphone),UiLabel(L"开启麦克风",L"Start microphone"));SetWindowTextW(Control(ShareScreen),UiLabel(L"共享主屏幕",L"Share screen"));SetWindowTextW(Control(Monitor),UiLabel(L"监听：关闭",L"Monitoring off"));
                EnableWindow(Control(Monitor),FALSE);EnableWindow(Control(CameraList),!cameras_.devices.empty());EnableWindow(Control(MicList),!microphones_.devices.empty());
                for(int id:{Host,Room,Identity})EnableWindow(Control(id),TRUE);
                SetWindowTextW(Control(Join),UiLabel(L"加入房间",L"Join room"));
                status_.clear(); // Never show the previous session status after a new login.
                ResetContactRoom();
                SyncEndButton();
                // Do not carry an edited participant ID into the next account.
                const auto anonymousIdentity=L"studio-"+std::to_wstring(GetCurrentProcessId());
                SetWindowTextW(Control(Identity),anonymousIdentity.c_str());
            }
            workspaceReady_=authenticated;accountView_=!authenticated;aiView_=false;meetingView_=false;meetingAiContext_=false;
            if(authenticated){const auto area=WorkArea();RECT bounds{};GetWindowRect(window_,&bounds);const int w=std::min(int(area.right-area.left),std::max(int(bounds.right-bounds.left),S(1200))),h=std::min(int(area.bottom-area.top),std::max(int(bounds.bottom-bounds.top),S(780)));SetWindowPos(window_,nullptr,area.left+(area.right-area.left-w)/2,area.top+(area.bottom-area.top-h)/2,w,h,SWP_NOZORDER|SWP_NOACTIVATE);}
            else {if(IsZoomed(window_))ShowWindow(window_,SW_RESTORE);PlaceEntrance();}
            if(authenticated&&!devicesReady_){auto result=capture_->Start();devicesReady_=result.IsOk();if(!result.IsOk())status_=UiLabel(L"设备初始化失败，请检查设备后重新登录。",L"Device initialization failed. Check your devices and sign in again.");Enumerate();}
            Layout();
            if(authenticated)SetFocus(Control(RemoteMode));
        }
        const auto name=authenticated?account_.DisplayName():std::wstring();const auto email=authenticated?account_.Email():std::wstring();
        if(name!=accountLabel_||email!=accountEmail_){accountLabel_=name;accountEmail_=email;SetWindowTextW(Control(Account),name.empty()?UiLabel(L"账户",L"Account"):name.c_str());SetAccessibleName(Control(Account),(std::wstring(UiLabel(L"账户：",L"Account: "))+name+L" "+email).c_str());InvalidateRect(window_,nullptr,FALSE);}
    }
    void Shutdown(){if(closing_)return;closing_=true;networkSettings_.Close();aiCallActive_=false;account_.Close();meetingPage_.reset();ai_.Close();KillTimer(window_,1);monitor_=false;screen_.Stop();if(capture_){capture_->StopCamera();capture_->StopMicrophone();capture_->Stop();}call_.Stop();remoteAudio_.Close();CloseFile();audio_.Close();}
    LRESULT Handle(UINT message,WPARAM wp,LPARAM lp){
        switch(message){
        case RequestMeetingMedia:
            if(!workspaceReady_||!account_.IsAuthenticated())return FALSE;
            if(call_.Active())return FALSE;
            if(capture_&&capture_->IsCameraCapturing())ToggleCamera();
            if(capture_&&capture_->IsMicrophoneCapturing())ToggleMicrophone();
            if(screen_.IsCapturing())Command(ShareScreen);
            CloseFile();audio_.Close();return TRUE;
        case OpenMeetingAssistant:meetingAiContext_=true;Command(Ai);return 0;
        case ToggleWorkspaceFullscreen:Fullscreen();return 0;
        case WM_NCCALCSIZE:if(customChrome_&&wp)return 0;break;
        case WM_NCPAINT:if(customChrome_)return 0;break;
        case WM_NCACTIVATE:if(customChrome_)return TRUE;break;
        case WM_NCHITTEST:if(customChrome_)return chrome_.HitTest(lp);break;
        case WM_SIZE:Layout();return 0;
        case WM_GETMINMAXINFO:{auto m=reinterpret_cast<MINMAXINFO*>(lp);m->ptMinTrackSize=workspaceReady_?POINT{S(1024),S(700)}:POINT{S(480),S(560)};
            if(!workspaceReady_){const auto area=WorkArea();MONITORINFO info{sizeof(info)};GetMonitorInfoW(MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST),&info);const int w=std::min(S(960),int(area.right-area.left)),h=std::min(S(800),int(area.bottom-area.top));m->ptMaxTrackSize={w,h};m->ptMaxSize={w,h};m->ptMaxPosition={area.left-info.rcMonitor.left+(area.right-area.left-w)/2,area.top-info.rcMonitor.top+(area.bottom-area.top-h)/2};m->ptMinTrackSize.x=std::min(m->ptMinTrackSize.x,LONG(w));m->ptMinTrackSize.y=std::min(m->ptMinTrackSize.y,LONG(h));}
            else if(customChrome_){MONITORINFO info{sizeof(info)};GetMonitorInfoW(MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST),&info);m->ptMaxPosition={info.rcWork.left-info.rcMonitor.left,info.rcWork.top-info.rcMonitor.top};m->ptMaxSize={info.rcWork.right-info.rcWork.left,info.rcWork.bottom-info.rcWork.top};}return 0;}
        case WM_DPICHANGED:{dpi_=HIWORD(wp);Fonts();auto r=reinterpret_cast<RECT*>(lp);SetWindowPos(window_,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);Layout();return 0;}
        case WM_PRINTCLIENT:Paint(reinterpret_cast<HDC>(wp));return 0;
        case WM_ERASEBKGND:return 1;
        case WM_PAINT:{PAINTSTRUCT ps;auto dc=BeginPaint(window_,&ps);RECT r;GetClientRect(window_,&r);auto mem=CreateCompatibleDC(dc);auto bmp=CreateCompatibleBitmap(dc,std::max(1L,r.right),std::max(1L,r.bottom));auto old=SelectObject(mem,bmp);Paint(mem);BitBlt(dc,0,0,r.right,r.bottom,mem,0,0,SRCCOPY);SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);EndPaint(window_,&ps);return 0;}
        case WM_MEASUREITEM:{auto d=reinterpret_cast<MEASUREITEMSTRUCT*>(lp);if(d->CtlType==ODT_COMBOBOX){d->itemHeight=S(30);return TRUE;}break;}
        case WM_DRAWITEM:if(!customChrome_||!chrome_.Draw(*reinterpret_cast<DRAWITEMSTRUCT*>(lp)))DrawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));return TRUE;
        case WM_CTLCOLORSTATIC:
            if(reinterpret_cast<HWND>(lp)==Control(CallNetwork)){
                const auto dc=reinterpret_cast<HDC>(wp);
                SetTextColor(dc,Muted);SetBkColor(dc,Bg);SetDCBrushColor(dc,Bg);
                return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
            }
            [[fallthrough]];
        case WM_CTLCOLORLISTBOX:case WM_CTLCOLOREDIT:SetTextColor(reinterpret_cast<HDC>(wp),Ink);SetBkColor(reinterpret_cast<HDC>(wp),Panel);return reinterpret_cast<LRESULT>(panelBrush_);
        case WM_NOTIFY:{auto n=reinterpret_cast<NMHDR*>(lp);if(n->hwndFrom==Control(Volume)&&n->code==NM_CUSTOMDRAW)return UiTheme::DrawTrackbar(*reinterpret_cast<NMCUSTOMDRAW*>(lp));break;}
        case WM_COMMAND:
            if(HIWORD(wp)==EN_CHANGE&&!call_.Active()&&(LOWORD(wp)==Room||LOWORD(wp)==Identity))
                ResetContactRoom(LOWORD(wp));
            if(HIWORD(wp)==BN_CLICKED&&(!customChrome_||!chrome_.Command(LOWORD(wp))))Command(LOWORD(wp));return 0;
        case WM_HSCROLL:if(reinterpret_cast<HWND>(lp)==Control(Volume)){volume_=static_cast<int>(SendMessageW(Control(Volume),TBM_GETPOS,0,0));audio_.SetVolume(volume_/100.f);remoteAudio_.SetVolume(volume_/100.f);if(player_)player_->SetVolume(volume_/100.f);InvalidateRect(window_,nullptr,FALSE);}return 0;
        case WM_TIMER:{
            SyncAccount();if(!workspaceReady_)return 0;
            if(expectCamera_&&!capture_->IsCameraCapturing()){expectCamera_=false;capture_->StopCamera();call_.SetVideoSource("off");video_.Clear();SetWindowTextW(Control(Camera),UiLabel(L"开启摄像头",L"Start camera"));EnableWindow(Control(CameraList),!cameras_.devices.empty());status_=UiLabel(L"摄像头采集意外停止，请检查设备后重新开启",L"Camera disconnected. Check the device and restart it.");}
            if(expectMicrophone_&&!capture_->IsMicrophoneCapturing()){expectMicrophone_=false;capture_->StopMicrophone();monitor_=false;audio_.Close();peak_=0;SetWindowTextW(Control(Microphone),UiLabel(L"开启麦克风",L"Start microphone"));SetWindowTextW(Control(Monitor),UiLabel(L"监听：关闭",L"Monitoring off"));EnableWindow(Control(Monitor),FALSE);EnableWindow(Control(MicList),!microphones_.devices.empty());status_=UiLabel(L"麦克风采集意外停止，请检查设备后重新开启",L"Microphone disconnected. Check the device and restart it.");}
            remotePeak_.store(remotePeak_.load()*0.9f);
            if(call_.Active()){
                const auto before=call_.State();
                const auto state=call_.Poll();
                if(!contactPeer_.empty()&&call_.State()==CallState::Ready&&
                    (before==CallState::Joining||(state.empty()&&shownPeers_!=call_.Participants())))
                    status_=CallStateLabel();
                else if(!state.empty())status_=CallMessage(state);
                if(!contactPeer_.empty()&&shownPeers_!=call_.Participants())InvalidateRect(window_,nullptr,FALSE);
                if(!call_.Active())ResetContactRoom();
            }else if(!contactPeer_.empty()&&GetTickCount64()-preparedTick_>=600000){
                ResetContactRoom();
                status_=UiLabel(L"\u8bf7\u5728\u8054\u7cfb\u4eba\u4e2d\u91cd\u65b0\u6253\u5f00\u901a\u8bdd\u9080\u8bf7\u3002",L"Reopen the invitation from Contacts.");
            }
            if(shownPeers_!=call_.Participants()){std::wstring selected;wchar_t name[256]{};GetWindowTextW(Control(Peers),name,256);selected=name;shownPeers_=call_.Participants();SendMessageW(Control(Peers),CB_RESETCONTENT,0,0);int selectedIndex=0;for(size_t i=0;i<shownPeers_.size();++i){auto name=Wide(shownPeers_[i]);SendMessageW(Control(Peers),CB_ADDSTRING,0,reinterpret_cast<LPARAM>(name.c_str()));if(name==selected)selectedIndex=static_cast<int>(i);}SendMessageW(Control(Peers),CB_SETCURSEL,selectedIndex,0);}
            const auto cs=call_.State();aiCallActive_=cs==CallState::Connected;if(cs!=shownCallState_){if((cs==CallState::Outgoing||cs==CallState::Incoming))ai_.session.Reset();if(cs==CallState::Ready||cs==CallState::Offline)ai_.session.Enable(false);if(cs==CallState::Ready||cs==CallState::Offline){remoteVideo_.Clear();remoteAudio_.Close();remotePeak_=0;remoteVideos_=0;remoteAudios_=0;}shownCallState_=cs;SetWindowTextW(Control(RemoteMode),cs==CallState::Incoming?UiLabel(L"\u6765\u7535\u5f85\u63a5\u542c",L"Incoming call"):UiLabel(L"\u89c6\u9891\u901a\u8bdd",L"Video calls"));InvalidateRect(window_,nullptr,FALSE);}
            EnableWindow(Control(Dial),cs==CallState::Ready&&!shownPeers_.empty());
            EnableWindow(Control(Peers),cs==CallState::Ready&&contactPeer_.empty());
            EnableWindow(Control(AcceptCall),cs==CallState::Incoming);
            EnableWindow(Control(RejectCall),cs==CallState::Incoming);
            SyncEndButton();
            SyncCallNetwork();
            if(call_.RemoteVideoSource()=="off")remoteVideo_.Clear();
            const auto screenError=screen_.LastError();if(!screen_.IsCapturing()&&!screenError.empty()&&screenError!=reportedScreenError_){reportedScreenError_=screenError;call_.SetVideoSource("off");video_.Clear();SetWindowTextW(Control(ShareScreen),UiLabel(L"共享主屏幕",L"Share screen"));OutputDebugStringW((L"LumaLive screen capture: "+Wide(screenError)+L"\n").c_str());status_=UiLabel(L"屏幕共享已中断，请检查显示器连接后重新开启",L"Screen sharing stopped. Check the display connection and start sharing again.");}
            EnableWindow(Control(Identity),!call_.Active());EnableWindow(Control(Host),!call_.Active());EnableWindow(Control(Room),!call_.Active());SetWindowTextW(Control(Join),call_.Active()?UiLabel(L"离开房间",L"Leave room"):UiLabel(L"加入 / 重新连接",L"Join room"));
            if(playback_){auto error=playback_->error.exchange(S_OK);if(FAILED(error))status_=UiLabel(L"播放失败：",L"Playback failed: ")+Hr(error)+UiLabel(L"。请检查文件或 Windows 媒体解码支持。",L". Check the file and media support.");else if(playback_->ended.exchange(false)){status_=UiLabel(L"播放结束：",L"Playback ended: ")+fileName_;SetWindowTextW(Control(Pause),UiLabel(L"重新播放",L"Replay"));}}
            if(audioFailed_.exchange(false))status_=UiLabel(L"音频输出暂不可用或过载 · 请检查输出设备",L"Audio output unavailable. Check your speakers.");
            EnableWindow(Control(Pause),player_&&!cameraView_);EnableWindow(Control(Stop),bool(player_));
            if(cameraView_||!player_||!playback_||!playback_->ready)InvalidateRect(surface_,nullptr,FALSE);InvalidateRect(remoteSurface_,nullptr,FALSE);
            RECT detail=R(left_+16,lower_,width_-left_-right_-32,130);InvalidateRect(window_,&detail,FALSE);
            RECT r=R(width_-right_+16,180,right_-32,56);InvalidateRect(window_,&r,FALSE);r=R(width_-right_+16,600,right_-32,90);InvalidateRect(window_,&r,FALSE);r=R(0,height_-39,width_,39);InvalidateRect(window_,&r,FALSE);return 0;}
        case WM_CLOSE:if(meetingPage_&&!meetingPage_->CanClose()){Command(Meeting);return 0;}Shutdown();DestroyWindow(window_);return 0;
        case WM_DESTROY:PostQuitMessage(0);return 0;
        }
        return DefWindowProcW(window_,message,wp,lp);
    }
    static LRESULT CALLBACK Proc(HWND h,UINT m,WPARAM w,LPARAM l){auto self=reinterpret_cast<StudioWindow*>(GetWindowLongPtrW(h,GWLP_USERDATA));if(m==WM_NCCREATE){self=static_cast<StudioWindow*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);self->window_=h;SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}return self?self->Handle(m,w,l):DefWindowProcW(h,m,w,l);}
    static LRESULT CALLBACK SurfaceProc(HWND h,UINT m,WPARAM w,LPARAM l){auto self=reinterpret_cast<StudioWindow*>(GetWindowLongPtrW(h,GWLP_USERDATA));if(m==WM_NCCREATE){self=static_cast<StudioWindow*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}if(self){if(m==WM_PRINTCLIENT){self->PaintSurface(h,reinterpret_cast<HDC>(w));return 0;}if(m==WM_ERASEBKGND)return 1;if(m==WM_PAINT){PAINTSTRUCT ps;auto dc=BeginPaint(h,&ps);self->PaintSurface(h,dc);EndPaint(h,&ps);return 0;}if(m==WM_SIZE&&h==self->surface_&&self->player_&&!self->cameraView_)self->player_->UpdateVideo();}return DefWindowProcW(h,m,w,l);}
public:
    ~StudioWindow(){Shutdown();for(auto icon:{brandIcon_,smallIcon_,largeIcon_})if(icon)DestroyIcon(icon);for(auto f:{body_,small_,title_,brand_})if(f)DeleteObject(f);DeleteObject(panelBrush_);}
    int Run(HINSTANCE instance,int show){
        instance_=instance;WNDCLASSW wc{};wc.hInstance=instance;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.lpfnWndProc=Proc;wc.lpszClassName=L"LumaStudioPreview";wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(101));RegisterClassW(&wc);wc.lpfnWndProc=SurfaceProc;wc.lpszClassName=L"LumaVideoSurface";RegisterClassW(&wc);
        window_=CreateWindowExW(0,L"LumaStudioPreview",L"LumaLive Studio",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,560,560,nullptr,nullptr,instance,this);if(!window_)return 1;
        dpi_=GetDpiForWindow(window_);PlaceEntrance();Fonts();BOOL dark=TRUE;DwmSetWindowAttribute(window_,20,&dark,sizeof(dark));
        // Windows 11 supports explicit native-caption colors. Keep system resize
        // and caption controls while matching the client surface, including inactive windows.
        const COLORREF caption=Bg,captionText=Ink;const DWORD noBackdrop=1;
        const auto captionResult=DwmSetWindowAttribute(window_,35,&caption,sizeof(caption));
        DwmSetWindowAttribute(window_,36,&captionText,sizeof(captionText));
        DwmSetWindowAttribute(window_,34,&caption,sizeof(caption));
        DwmSetWindowAttribute(window_,38,&noBackdrop,sizeof(noBackdrop));
        if(FAILED(captionResult)){
            customChrome_=true;chrome_.Open(window_);
            SetWindowPos(window_,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
        }
        surface_=CreateWindowExW(0,L"LumaVideoSurface",UiLabel(L"视频预览",L"Video preview"),WS_CHILD|WS_VISIBLE,0,0,1,1,window_,nullptr,instance,this);
        remoteSurface_=CreateWindowExW(0,L"LumaVideoSurface",UiLabel(L"远端视频",L"Remote video"),WS_CHILD|WS_VISIBLE,0,0,1,1,window_,nullptr,instance,this);
        Button(NetworkSettings,L"STUN / TURN");SetAccessibleName(Control(NetworkSettings),UiLabel(L"通话与会议网络设置",L"Call and meeting network settings"));Button(Account,UiLabel(L"账户",L"Account"));Button(Advanced,UiLabel(L"连接设置",L"Connection settings"));Button(Ai,UiLabel(L"AI \u52a9\u624b",L"AI assistant"));Button(Meeting,UiLabel(L"\u89c6\u9891\u4f1a\u8bae",L"Meetings"));Button(Open,UiLabel(L"打开媒体文件",L"Open media"));Button(CameraMode,UiLabel(L"摄像头",L"Camera"));Button(FileMode,UiLabel(L"媒体文件",L"Media"));Button(Camera,UiLabel(L"开启摄像头",L"Start camera"));Button(Refresh,UiLabel(L"刷新设备",L"Refresh"));Button(Microphone,UiLabel(L"开启麦克风",L"Start microphone"));Button(Monitor,UiLabel(L"监听：关闭",L"Monitoring off"));Button(TestSound,UiLabel(L"测试扬声器",L"Test speakers"));Button(Pause,UiLabel(L"暂停",L"Pause"));Button(Stop,UiLabel(L"停止播放",L"Stop playback"));Button(FullScreen,UiLabel(L"全屏预览",L"Fullscreen"));
        Button(RemoteMode,UiLabel(L"\u5b9e\u65f6\u8fde\u7ebf",L"Video calls"));Button(Join,UiLabel(L"加入房间",L"Join room"));Make(Host,L"EDIT",L"127.0.0.1:9000",WS_BORDER|ES_AUTOHSCROLL);Make(Room,L"EDIT",L"luma-demo",WS_BORDER|ES_AUTOHSCROLL);
        Make(Identity,L"EDIT",(L"studio-"+std::to_wstring(GetCurrentProcessId())).c_str(),WS_BORDER|ES_AUTOHSCROLL);Make(Peers,L"COMBOBOX",UiLabel(L"通话对象",L"Participant"),CBS_DROPDOWNLIST|WS_VSCROLL);Button(ShareScreen,UiLabel(L"共享主屏幕",L"Share screen"));Button(Dial,UiLabel(L"发起视频通话",L"Start call"));Button(AcceptCall,UiLabel(L"接听",L"Accept"));Button(RejectCall,UiLabel(L"拒绝",L"Decline"));Button(EndCall,UiLabel(L"结束通话",L"End call"));Button(Reconnect,UiLabel(L"重新连接",L"Reconnect"));for(int id:{Dial,AcceptCall,RejectCall,EndCall,Reconnect})EnableWindow(Control(id),FALSE);
        Make(CallNetwork,L"STATIC",L"",SS_RIGHT|SS_CENTERIMAGE|SS_NOPREFIX|SS_ENDELLIPSIS);
        Make(CameraList,L"COMBOBOX",UiLabel(L"摄像头",L"Camera"),CBS_DROPDOWNLIST|WS_VSCROLL);Make(MicList,L"COMBOBOX",UiLabel(L"麦克风",L"Microphone"),CBS_DROPDOWNLIST|WS_VSCROLL);for(int id:{Peers,CameraList,MicList})UiTheme::InstallCombo(Control(id));Make(Volume,TRACKBAR_CLASSW,UiLabel(L"输出音量",L"Output volume"),TBS_HORZ|TBS_NOTICKS);SendMessageW(Control(Volume),TBM_SETRANGE,TRUE,MAKELPARAM(0,100));SendMessageW(Control(Volume),TBM_SETPOS,TRUE,volume_);EnableWindow(Control(Monitor),FALSE);
        // Native dialog traversal follows child Z order: sidebar, media, devices, then connection.
        for(int id:{RemoteMode,Meeting,Ai,Account,Open,CameraMode,FileMode,Pause,Stop,FullScreen,CameraList,Camera,Refresh,MicList,Microphone,ShareScreen,Monitor,Volume,TestSound,Identity,Room,Advanced,NetworkSettings,Host,Join,Peers,Dial,AcceptCall,RejectCall,EndCall,Reconnect})SetWindowPos(Control(id),HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        audio_.SetVolume(volume_/100.f);remoteAudio_.SetVolume(volume_/100.f);
        for(auto [id,label]:{std::pair<int,const wchar_t*>{Host,UiLabel(L"信令服务器",L"Signaling server")},{Room,UiLabel(L"房间号",L"Room ID")},{Identity,UiLabel(L"显示名称",L"Display name")},{Peers,UiLabel(L"通话对象",L"Participant")},{CameraList,UiLabel(L"摄像头",L"Camera")},{MicList,UiLabel(L"麦克风",L"Microphone")},{Volume,UiLabel(L"输出音量",L"Output volume")}})SetAccessibleName(Control(id),label);
        capture_=media::CreateDeviceCaptureService();uiReady_=true;accountView_=true;Layout();
        const auto renderPath=Option(L"--render-check");if(!renderPath.empty()){const bool rendered=RenderCheck(renderPath);Shutdown();DestroyWindow(window_);return rendered?0:2;}
        // Media can be opened from the workspace after authentication.
        if(std::wstring(GetCommandLineW()).find(L"--account")!=std::wstring::npos)Command(Account);
        account_.SetContactCallHandler([this]{return CanPrepareCall();},
            [this](const auto& room,const auto& own,const auto& other){return PrepareContactRoom(room,own,other);});
        SetTimer(window_,1,33,nullptr);ShowWindow(window_,show);UpdateWindow(window_);account_.FocusEntry();
        MSG msg{};while(GetMessageW(&msg,nullptr,0,0)>0){if(networkSettings_.Owns(msg.hwnd)){if(!networkSettings_.ProcessMessage(msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}continue;}if(msg.message==WM_KEYDOWN){if(msg.wParam==VK_F11){if(!(msg.lParam&(LPARAM(1)<<30)))Fullscreen();continue;}if(msg.wParam==VK_ESCAPE){if(msg.lParam&(LPARAM(1)<<30))continue;if(accountView_&&account_.CancelPendingAction())continue;if(meetingView_&&meetingPage_&&meetingPage_->CancelPendingAction())continue;if(fullscreen_){Fullscreen();continue;}}if(msg.wParam=='O'&&(GetKeyState(VK_CONTROL)&0x8000)){if(!(msg.lParam&(LPARAM(1)<<30)))OpenFile();continue;}if(msg.wParam==VK_SPACE&&msg.hwnd==window_){Command(Pause);continue;}}if(!IsDialogMessageW(window_,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
        return static_cast<int>(msg.wParam);
    }
};
}
int RunStudioPreview(HINSTANCE instance,int show){
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);if(FAILED(com))return 1;
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_BAR_CLASSES|ICC_STANDARD_CLASSES};InitCommonControlsEx(&controls);
    int result;{StudioWindow window;result=window.Run(instance,show);}CoUninitialize();return result;
}
}


