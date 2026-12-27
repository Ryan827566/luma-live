#include "PreviewCall.hpp"
#include "PreviewMedia.hpp"
#include "TcpSignalingServer.hpp"
#include "IAccountService.hpp"
#include "IAuthService.hpp"
#include "IAuthStore.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <thread>
#include <windows.h>
#include <objbase.h>

using namespace luma::client::ui::preview;
using namespace std::chrono_literals;
namespace {
using Clock=std::chrono::steady_clock;
using luma::client::webrtc::WebRtcCallbacks;

// Only fixture messages are safe to print. Signaling and service diagnostics may contain identifiers.
struct TestFailure final:std::runtime_error { using std::runtime_error::runtime_error; };
void Check(bool ok,const char* message) {
    if(!ok)throw TestFailure(message);
}
template<class Start> unsigned short LocalPort(Start start) {
    std::uniform_int_distribution<int> port(20000,49000);
    std::mt19937 rng(std::random_device{}());
    for(int i=0;i<16;++i){
        auto value=static_cast<unsigned short>(port(rng));
        if(start(value))return value;
    }
    throw TestFailure("local test server did not start");
}

struct Received {
    std::atomic<int> matchingVideo{0},wrongVideo{0},audible{0};
    bool Enough() const { return matchingVideo>=16&&audible>=26; }
};

bool EmptyStats(const PreviewCall& call) {
    const auto& s=call.NetworkStats();
    return !s.report_ready&&!s.inbound_ready&&!s.rtt_ready&&!s.jitter_ready&&
           s.packets_received==0&&s.packets_lost==0&&s.packet_loss_percent==0&&
           s.jitter_ms==0&&s.round_trip_time_ms==0&&s.selected_candidate_pair_id.empty();
}

bool HasInbound(const PreviewCall& call) {
    const auto& s=call.NetworkStats();
    return s.report_ready&&s.inbound_ready&&s.packets_received>0;
}

WebRtcCallbacks Receive(std::shared_ptr<Received> received,bool expectBrightTop) {
    WebRtcCallbacks cb;
    cb.on_remote_video=[received,expectBrightTop](const VideoFrame& frame){
        const auto image=ToBgra(frame);
        if(!image)return;
        // Opposite light/dark halves distinguish remote video from a local loopback.
        const auto green=[&](std::size_t row){
            return image->data[4*(row*image->width+image->width/2)+1];
        };
        const int contrast=green(image->height/4)-green(3*image->height/4);
        if(std::abs(contrast)<100)return;
        if((contrast>0)==expectBrightTop)++received->matchingVideo;
        else ++received->wrongVideo;
    };
    cb.on_remote_audio=[received](const AudioFrame& frame){
        if(Peak(frame)>.02f)++received->audible;
    };
    return cb;
}

struct TestSource {
    VideoFrame video;
    AudioFrame audio;
    bool brightTop;
    double frequency;

    TestSource(bool bright,double hz):brightTop(bright),frequency(hz) {
        video.width=320;video.height=240;video.format=PixelFormat::I420;
        video.data.resize(video.width*video.height*3/2,128);
        audio.channels=1;audio.sample_rate=48000;audio.format=AudioSampleFormat::S16;
        audio.data.resize(480*sizeof(std::int16_t));
    }

    void Send(PreviewCall& call,int tick) {
        audio.timestamp_us=static_cast<std::uint64_t>(tick)*10000;
        if(tick%3==0){
            const auto half=video.width*video.height/2;
            const auto bright=static_cast<std::uint8_t>(190+tick%32);
            const auto dark=static_cast<std::uint8_t>(40+tick%32);
            std::fill_n(video.data.begin(),half,brightTop?bright:dark);
            std::fill_n(video.data.begin()+half,half,brightTop?dark:bright);
            video.timestamp_us=audio.timestamp_us;
            call.Video(video);
        }
        for(int i=0;i<480;++i){
            const auto sample=static_cast<std::int16_t>(
                std::sin((tick*480+i)*frequency*6.283185307/audio.sample_rate)*10000);
            std::memcpy(audio.data.data()+i*sizeof(sample),&sample,sizeof(sample));
        }
        call.Audio(audio);
    }
};

void Run() {
    using namespace luma::server::auth;
    const auto runDeadline=Clock::now()+36s;
    auto auth=CreateAuthService(CreateInMemoryAuthStore());
    const auto authPort=LocalPort([&](auto port){return auth->StartOnPort(port).IsOk();});
    auto login=[&](std::string name){
        auto client=luma::client::account::CreateAccountService();
        Check(client->Connect("127.0.0.1",authPort).success,"connect");
        Check(client->Register(name,name+"@example.invalid","Same Name","local fixture password").success,"register");
        Check(client->Login(name,"local fixture password").success,"login");
        return client;
    };
    auto first=login("contact.first"),second=login("contact.second");
    const auto aid=first->Session().user.user_id,bid=second->Session().user.user_id;
    Check(!aid.empty()&&!bid.empty()&&aid!=bid&&first->Session().user.display_name=="Same Name"&&
          second->Session().user.display_name=="Same Name","same-name account identities");
    Check(first->SendFriendRequest(bid).result.success,"send");
    const auto inbox=second->ListPendingFriendRequests();
    Check(inbox.result.success&&inbox.requests.size()==1,"inbox");
    const auto key=inbox.requests.front().request_id;
    Check(second->DecideFriendRequest(aid,key,true).success,"accept friendship");
    auto x=first->OpenContactCall(bid,key);
    Check(x.result.success,"open");
    const auto page=second->ListCallContacts();
    Check(page.result.success&&page.call_directions==std::vector<std::string>{"incoming"},"incoming marker");
    auto y=second->OpenContactCall(aid,key);
    Check(y.result.success&&x.room==y.room&&x.own_alias==y.other_alias&&y.own_alias==x.other_alias,"pairing");
    luma::server::signaling::TcpSignalingServer server;
    const auto port=server.StartLoopback();
    Check(port!=0,"signaling start");
    const auto atA=std::make_shared<Received>(),atB=std::make_shared<Received>();
    const auto leaks=std::make_shared<std::atomic<int>>(0);
    WebRtcCallbacks observer;
    observer.on_remote_video_frame=observer.on_remote_audio_frame=[leaks]{++*leaks;};
    observer.on_remote_video=[leaks](const VideoFrame&){++*leaks;};
    observer.on_remote_audio=[leaks](const AudioFrame&){++*leaks;};
    PreviewCall a,b,other;
    auto until=[&](auto predicate,const char* failure,std::chrono::seconds timeout=4s){
        const auto deadline=(std::min)(runDeadline,Clock::now()+timeout);
        while(Clock::now()<deadline){
            a.Poll();b.Poll();other.Poll();
            if(predicate())return;
            std::this_thread::sleep_for(10ms);
        }
        throw TestFailure(failure);
    };
    Check(a.StartForContact("127.0.0.1",port,x.room,x.own_alias,x.other_alias,Receive(atA,false),{}),"A join");
    Check(b.StartForContact("127.0.0.1",port,y.room,y.own_alias,y.other_alias,Receive(atB,true),{}),"B join");
    Check(other.Start("127.0.0.1",port,x.room,"observer",observer,{}),"third participant");
    auto paired=[&]{
        return a.Participants().size()==1&&a.Participants().front()==x.other_alias&&
               b.Participants().size()==1&&b.Participants().front()==y.other_alias;
    };
    auto ready=[&]{return a.State()==CallState::Ready&&b.State()==CallState::Ready;};
    auto identified=[&]{return a.Remote()==x.other_alias&&b.Remote()==y.other_alias;};
    auto reconnectBlocked=[&]{
        return !a.CanReconnect()&&!b.CanReconnect()&&!a.Reconnect()&&!b.Reconnect();
    };
    until([&]{return ready()&&paired()&&other.State()==CallState::Ready&&other.Participants().size()==2;},
          "contact discovery timeout");
    Check(reconnectBlocked(),"reconnect enabled before dialing");
    Check(!a.Call("observer")&&other.Call(x.own_alias),"unexpected target selectable");
    Check(b.Call(y.other_alias),"contact dial");
    until([&]{return a.State()==CallState::Incoming;},"first invitation timeout");
    Check(reconnectBlocked(),"reconnect enabled for a pending invite");
    Check(identified()&&a.Reject(),"incoming call from wrong participant");
    until(ready,"rejection timeout");
    Check(paired()&&a.Remote().empty()&&b.Remote().empty(),"contact state after rejection");
    Check(other.State()==CallState::Outgoing&&other.Hangup(),"third-party invite was not ignored");

    Check(a.SetVideoSource("camera")&&b.SetVideoSource("camera"),"enable video");
    Check(a.Call(x.other_alias),"reverse dial");
    until([&]{return b.State()==CallState::Incoming;},"reverse invitation timeout");
    Check(a.State()==CallState::Outgoing&&identified(),"reverse invitation identity");
    Check(reconnectBlocked(),"reconnect enabled before consent");
    Check(b.Accept(),"reverse answer");
    Check(b.State()==CallState::Connecting&&reconnectBlocked(),"reconnect enabled before first connection");
    // Independent tones avoid treating the remote source as local echo.
    TestSource fromA(true,440.),fromB(false,733.);
    int tick=0;
    std::int64_t durationA=0,durationB=0;
    auto pump=[&]{
        Check(identified()&&paired(),"contact identity changed during call");
        Check(other.State()==CallState::Ready&&other.Remote().empty()&&
              other.Participants().size()==2&&!other.CanReconnect()&&EmptyStats(other)&&*leaks==0,
              "observer joined or received media");
        Check(a.DurationSeconds()>=durationA&&b.DurationSeconds()>=durationB,"call duration reset");
        durationA=a.DurationSeconds();durationB=b.DurationSeconds();
        fromA.Send(a,tick);fromB.Send(b,tick);++tick;
    };
    auto connected=[&]{return a.State()==CallState::Connected&&b.State()==CallState::Connected;};
    until([&]{
        pump();
        return connected()&&durationA>=1&&durationB>=1&&atA->Enough()&&atB->Enough()&&
               HasInbound(a)&&HasInbound(b);
    },"bidirectional decoded media or inbound stats timeout",15s);
    Check(a.RemoteVideoSource()=="camera"&&b.RemoteVideoSource()=="camera","remote sources missing");
    for(auto* initiator:{&a,&b}){
        Check(a.CanReconnect()&&b.CanReconnect(),"connected contact cannot restart ICE");
        Check(initiator->Reconnect(),"contact ICE restart failed");
        Check(initiator->State()==CallState::Connecting&&!initiator->CanReconnect()&&
              !initiator->Reconnect(),"duplicate ICE restart accepted");
        auto& peer=initiator==&a?b:a;
        bool peerNegotiated=false;
        until([&]{
            pump();
            if(peer.State()==CallState::Connecting&&!peer.CanReconnect())peerNegotiated=true;
            return peerNegotiated&&connected();
        },"contact ICE negotiation timeout",8s);
        Check(a.CanReconnect()&&b.CanReconnect(),"restart did not restore reconnect controls");

        // Snapshot only after both controllers reconnect. Frames received during
        // negotiation cannot satisfy the subsequent media and packet checks.
        const int videoA=atA->matchingVideo.load(),videoB=atB->matchingVideo.load();
        const int audioA=atA->audible.load(),audioB=atB->audible.load();
        const auto packetsA=a.NetworkStats().packets_received,packetsB=b.NetworkStats().packets_received;
        until([&]{
            pump();
            return connected()&&atA->matchingVideo>=videoA+8&&atB->matchingVideo>=videoB+8&&
                   atA->audible>=audioA+12&&atB->audible>=audioB+12&&HasInbound(a)&&HasInbound(b)&&
                   a.NetworkStats().packets_received>packetsA&&b.NetworkStats().packets_received>packetsB;
        },"media or received packet counts stalled after ICE restart",5s);
        Check(a.RemoteVideoSource()=="camera"&&b.RemoteVideoSource()=="camera","restart lost video source");
        std::cout<<"ICE restart by "<<(initiator==&a?"caller":"callee")
                 <<", new matched video A/B="<<atA->matchingVideo-videoA<<'/'<<atB->matchingVideo-videoB
                 <<", non-silent audio A/B="<<atA->audible-audioA<<'/'<<atB->audible-audioB
                 <<", received packets A/B="<<a.NetworkStats().packets_received-packetsA<<'/'
                 <<b.NetworkStats().packets_received-packetsB<<'\n';
    }
    Check(a.Hangup(),"hangup");
    until(ready,"hangup timeout");
    Check(reconnectBlocked()&&EmptyStats(a)&&EmptyStats(b),"hangup retained reconnect or network stats");
    Check(paired()&&a.Remote().empty()&&b.Remote().empty()&&a.DurationSeconds()==0&&b.DurationSeconds()==0&&
          a.RemoteVideoSource()=="off"&&b.RemoteVideoSource()=="off","contact state after hangup");
    Check(other.State()==CallState::Ready&&other.Remote().empty()&&EmptyStats(other),"observer state after hangup");
    a.Stop();b.Stop();other.Stop();
    Check(*leaks==0,"media reached third participant");
    Check(atA->wrongVideo==0&&atB->wrongVideo==0,"unexpected video source");
    std::cout<<"Matched video A/B="<<atA->matchingVideo<<'/'<<atB->matchingVideo
             <<", non-silent audio A/B="<<atA->audible<<'/'<<atB->audible<<'\n';
    server.Stop();
    first->Stop();second->Stop();
    Check(auth->Stop().IsOk(),"account stop");
}
}
int main() {
    _putenv_s("LUMALIVE_AUTH_ENV","test");
    _putenv_s("LUMALIVE_AUTH_BIND_ADDRESS","127.0.0.1");
    _putenv_s("LUMALIVE_AUTH_TLS_CA_FILE","");
    _putenv_s("LUMALIVE_AUTH_TLS_CERT_FILE","");
    _putenv_s("LUMALIVE_AUTH_TLS_KEY_FILE","");
    _putenv_s("LUMALIVE_EMAIL_PROVIDER","development");
    _putenv_s("LUMALIVE_SMS_PROVIDER","development");
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)))return 1;
    int result=0;
    try {Run();std::cout<<"PASS: same-name contacts, rejection, reverse call, bidirectional media, both ICE restarts, inbound stats, observer isolation and hangup\n";}
    catch(const TestFailure& e){std::cerr<<"FAIL: "<<e.what()<<'\n';result=1;}
    catch(...){std::cerr<<"FAIL: unexpected contact call exception\n";result=1;}
    CoUninitialize();
    return result;
}
