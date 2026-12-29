#include "SessionAi.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
using namespace luma::client::ui::preview;
using namespace std::chrono_literals;
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class F> bool Wait(F test){auto until=std::chrono::steady_clock::now()+2s;while(!test()&&std::chrono::steady_clock::now()<until)std::this_thread::sleep_for(5ms);return test();}
using AudioFrame=luma::client::media::pipeline::AudioFrame;

void CheckCueTiming(const AudioFrame& audio){
 using Clock=std::chrono::steady_clock;
 auto now=Clock::time_point{};
 SessionAi session([](const auto&,const auto&,const auto&){return SessionAi::Reply{true,"spoken"};},[&]{return now;});
 const auto id=session.CaptionSessionId();
 session.Submit("alex",audio);
 session.Enable(true);now+=10s;
 for(int i=0;i<3;++i)session.Submit("alex",audio);
 Check(Wait([&]{return session.CaptionCues().size()==3;}),"rapid PCM submissions did not produce three cues");
 auto rows=session.CaptionCues();
 for(int i=0;i<3;++i){
  const auto& row=rows[i];
  Check(row.startMs==5000*i&&row.endMs==5000*(i+1),"cue time came from worker or wall clock");
  Check(row.speaker=="alex"&&row.original=="spoken"&&row.translated.empty(),"cue mixed text with status or speaker");
 }
 rows[0].original.clear();
 session.Enable(false);session.Submit("alex",audio);now+=2s;
 Check(session.CaptionSessionId()==id&&session.CaptionCues().front().original=="spoken","stop lost snapshot");
 session.Enable(true);session.Submit("alex",audio);
 Check(Wait([&]{return session.CaptionCues().size()==4;}),"resume lost caption");
 const auto resumed=session.CaptionCues().back();
 Check(resumed.startMs==17000&&resumed.endMs==22000&&session.CaptionSessionId()==id,"resume lost pause or changed session");
 session.Reset();
 const auto nextId=session.CaptionSessionId();
 Check(nextId!=id&&session.CaptionCues().empty(),"reset retained caption id or prior cues");

 auto half=audio;half.data.resize(240000);
 session.Enable(true);now+=60s;session.Submit("alex",half);
 Check(session.CaptionCues().empty(),"partial audio produced a cue");
 now+=1250ms;session.Submit("sam",audio);
 now+=1250ms;session.Submit("alex",half);
 Check(Wait([&]{return session.CaptionCues().size()==2;}),"overlapping speakers missing");
 rows=session.CaptionCues();
 Check(rows[0].speaker=="alex"&&rows[0].startMs==0&&rows[0].endMs==5000&&
       rows[1].speaker=="sam"&&rows[1].startMs==1250&&rows[1].endMs==6250,
       "speaker timeline lost overlap, capture order or new session origin");
 now+=2500ms;session.Submit("alex",half);
 now+=8s;session.Submit("alex",half);
 now+=2500ms;session.Submit("alex",half);
 Check(Wait([&]{return session.CaptionCues().size()==3;}),"speech after pause missing");
 Check(session.CaptionCues().back().startMs==13000&&session.CaptionSessionId()==nextId,
       "partial speech was joined across a microphone gap");
}

void CheckCueGaps(const AudioFrame& audio){
 std::atomic<int> requests{0};
 SessionAi gaps([&](const auto&,const auto&,const auto&){
  const auto n=++requests;
  if(n==1)return SessionAi::Reply{true," \t\n"};
  if(n==2)return SessionAi::Reply{false,"fixture error"};
  return SessionAi::Reply{true,"valid words"};
 });
 gaps.Enable(true);
 for(int i=0;i<3;++i)gaps.Submit("alex",audio);
 Check(Wait([&]{return gaps.CaptionCues().size()==1&&requests==3;}),"unexpected silent or failed cue");
 auto row=gaps.CaptionCues().front();
 Check(row.original=="valid words"&&row.startMs==10000&&row.endMs==15000,"silence or request failure compressed timeline");

 std::atomic<bool> entered{false},release{false};
 SessionAi busy([&](const auto&,const auto&,const auto&){
  entered=true;Wait([&]{return release.load();});
  return SessionAi::Reply{true,"queued"};
 });
 busy.Enable(true);busy.Submit("alex",audio);
 Check(Wait([&]{return entered.load();}),"queue blocker did not start");
 for(int i=0;i<9;++i)busy.Submit("alex",audio);
 const bool dropped=busy.Status()==AiMessage::Dropped;
 release=true;
 Check(dropped&&Wait([&]{return busy.CaptionCues().size()==9;}),"full recognition queue did not drop one block");
 busy.Submit("alex",audio);
 Check(Wait([&]{return busy.CaptionCues().size()==10;}),"recognition failed to recover from queue saturation");
 row=busy.CaptionCues().back();
 Check(row.startMs==50000&&row.endMs==55000,"dropped block did not advance capture time");
}

void CheckMeetingRoster(const AudioFrame& audio){
 auto now=std::chrono::steady_clock::time_point{};
 auto half=audio;half.data.resize(240000);
 auto oldHalf=half;std::fill(oldHalf.data.begin(),oldHalf.data.end(),1);
 SessionAi meeting([](const auto&,const std::string& wav,const auto&){
  return SessionAi::Reply{true,wav.find_first_not_of('\0',44)==std::string::npos?"clean":"old PCM"};
 },[&]{return now;});
 const auto sessionId=meeting.CaptionSessionId();
 meeting.Enable(true);
 meeting.Submit("remote",audio,2); // An instance requires a roster.
 now+=1s;meeting.SetMeetingRoster({});meeting.Submit("self",audio);
 now+=1s;
 std::map<std::string,std::uint64_t> members{{"self",1},{"alex",2},{"bo",3},{"cam",4},{"dee",5},{"eli",6}};
 meeting.SetMeetingRoster(members);
 meeting.Submit("self",audio);meeting.Submit("alex",audio,2);meeting.Submit("bo",audio,3);
 Check(Wait([&]{return meeting.CaptionFor("bo").original=="clean";}),"initial meeting captions missing");
 auto rows=meeting.CaptionCues();
 Check(rows.size()==3&&rows[0].speaker=="self"&&rows[0].startMs==0,"unregistered audio entered the meeting timeline");

 now+=5s;
 for(const auto& [id,instance]:members)meeting.Submit(id,id=="alex"||id=="bo"?oldHalf:half,instance);
 members.emplace("fin",7);meeting.SetMeetingRoster(members);
 meeting.Submit("fin",audio,7); // Six active buffers must still be the maximum.
 members.erase("bo");meeting.SetMeetingRoster(members);
 Check(meeting.CaptionFor("bo").original.empty()&&meeting.CaptionFor("alex").original=="clean",
       "departure retained old subtitles or erased another speaker");
 meeting.Submit("bo",audio);meeting.Submit("bo",audio,3);
 meeting.Submit("fin",audio,7);
 Check(Wait([&]{return meeting.CaptionFor("fin").original=="clean";}),"seventh speaker never obtained a freed slot");

 now+=2500ms;members["alex"]=8;meeting.SetMeetingRoster(members);
 Check(meeting.CaptionFor("alex").original.empty()&&meeting.CaptionFor("self").original=="clean",
       "same-ID replacement inherited a live subtitle or cleared another speaker");
 meeting.Submit("alex",oldHalf,2); // Late frame from the retired connection.
 meeting.Submit("alex",half,8);
 meeting.Submit("self",half);
 now+=2500ms;meeting.Submit("alex",half,8);
 Check(Wait([&]{return meeting.CaptionFor("alex").original=="clean";}),"old and new PCM mixed across instances");
 rows=meeting.CaptionCues();
 Check(rows.size()==6&&rows[2].speaker=="bo"&&rows[3].speaker=="fin"&&rows[3].startMs==5000&&
       rows[4].speaker=="self"&&rows[4].startMs==5000&&rows[5].speaker=="alex"&&rows[5].startMs==7500&&
       meeting.CaptionSessionId()==sessionId,"roster change lost history, continuous PCM, six-speaker cap or capture time");

 meeting.SetMeetingRoster({});
 Check(meeting.CaptionFor("alex").original.empty(),"empty roster left live captions");
 meeting.Enable(false);meeting.Enable(true);meeting.Submit("alex",audio);
 meeting.SetMeetingRoster({{"self",1}});meeting.Submit("self",audio);
 Check(Wait([&]{return meeting.CaptionFor("self").original=="clean";})&&meeting.CaptionCues().size()==7,
       "capture restart bypassed empty roster or lost history");
 meeting.Reset();meeting.Enable(true);meeting.Submit("ordinary",audio);
 Check(Wait([&]{return meeting.CaptionFor("ordinary").original=="clean";})&&meeting.CaptionCues().size()==1,
       "reset leaked meeting restrictions into an ordinary call");
}

void CheckLateMeetingCaptions(const AudioFrame& audio){
 auto now=std::chrono::steady_clock::time_point{};
 std::atomic<int> asr{0};
 std::atomic<bool> releaseOld{false},releaseNew{false},translatingNew{false},finish{false};
 SessionAi meeting([&](const std::wstring& route,const std::string& text,const auto&){
  if(route==L"/transcribe"){
   if(++asr==1){Wait([&]{return releaseOld.load();});return SessionAi::Reply{true,"old"};}
   Wait([&]{return releaseNew.load();});return SessionAi::Reply{true,"new"};
  }
  if(text=="[alex] old")return SessionAi::Reply{true,"old translation"};
  translatingNew=true;Wait([&]{return finish.load();});return SessionAi::Reply{true,"new translation"};
 },[&]{return now;});
 meeting.SetMeetingRoster({{"alex",1}});meeting.Enable(true);meeting.AutoTranslate("en");
 meeting.Submit("alex",audio,1);
 Check(Wait([&]{return asr.load()==1;}),"old recognition did not start");
 now+=6s;meeting.SetMeetingRoster({{"alex",2}});meeting.Submit("alex",audio,2);
 releaseOld=true;
 Check(Wait([&]{return asr.load()==2;}),"replacement recognition did not start");
 Check(meeting.CaptionFor("alex").original.empty()&&meeting.ArchiveText().find("[alex] old")!=std::string::npos,
       "late recognition leaked onto replacement tile or disappeared from history");
 releaseNew=true;
 Check(Wait([&]{return translatingNew.load();}),"replacement translation did not start");
 const auto during=meeting.CaptionFor("alex");
 finish=true;
 Check(during.original=="new"&&during.translated.empty(),"departed speaker's translation overwrote replacement");
 Check(Wait([&]{return meeting.CaptionFor("alex").translated=="new translation";}),"replacement translation missing");
 const auto rows=meeting.CaptionCues();
 Check(rows.size()==2&&rows[0].startMs==0&&rows[0].translated=="old translation"&&
       rows[1].startMs==6000&&rows[1].translated=="new translation","late translation changed the wrong history cue");
}

void CheckTranslationBudget(const AudioFrame& audio){
 SessionAi bounded([](const std::wstring& path,const auto&,const auto&){
  return SessionAi::Reply{true,path==L"/transcribe"?std::string("words"):std::string(40000,'t')};
 });
 auto translated=[&]{
  auto rows=bounded.CaptionCues();
  return rows.size()==1&&rows.front().translated.size()==40000;
 };
 bounded.Enable(true);bounded.AutoTranslate("en");bounded.Submit("alex",audio);
 Check(Wait(translated),"initial cue translation missing");
 bounded.AutoTranslate("ja");bounded.Submit("alex",audio);
 Check(Wait([&]{return bounded.Status()==AiMessage::Dropped;}),"changing languages bypassed translation memory cap");
 const auto rows=bounded.CaptionCues();
 Check(rows.size()==2&&rows[0].translated.size()==40000&&rows[1].translated.empty(),
       "translation cap lost source or previously accepted translation");
 bounded.Reset();bounded.Enable(true);bounded.AutoTranslate("en");bounded.Submit("alex",audio);
 Check(Wait(translated),"reset did not restore translation budget");
}

int main(){try{
 std::atomic<int> calls{0};
 SessionAi ai([&](const std::wstring& path,const std::string& body,const std::wstring& type){
  ++calls;
  if(path==L"/transcribe"){Check(type==L"audio/wav"&&body.size()==480044&&body.substr(0,4)=="RIFF"&&body.substr(8,4)=="WAVE","invalid WAV request");return SessionAi::Reply{true,"Project update"};}
  if(path==L"/keywords"){Check(body.find("[alex] Project update")!=std::string::npos,"keywords missing transcript");return SessionAi::Reply{true,"Project, release"};}
  Check(path==L"/summary"&&body.find("[alex] Project update")!=std::string::npos,"summary missing attributed transcript");return SessionAi::Reply{true,"Action: review the release"};
 });
 luma::client::media::pipeline::AudioFrame audio;audio.sample_rate=48000;audio.channels=1;audio.format=luma::client::media::pipeline::AudioSampleFormat::S16;audio.data.resize(480000,0);
 CheckCueTiming(audio);
 CheckCueGaps(audio);
 CheckTranslationBudget(audio);
 CheckMeetingRoster(audio);
 CheckLateMeetingCaptions(audio);
 Check(ai.ArchiveText().empty(),"empty session produced an archive");
 ai.Submit("alex",audio);std::this_thread::sleep_for(20ms);Check(calls==0,"default-off uploaded audio");
 Check(!ai.Keywords()&&ai.Status()==AiMessage::NoTranscript,"empty keywords lacks guidance");
 Check(!ai.Speak()&&ai.Status()==AiMessage::NoSummary,"missing summary lacks guidance");
 Check(!ai.Summarize(),"empty summary accepted");ai.Enable(true);ai.Submit("alex",audio);
 Check(Wait([&]{return ai.Text().find("[alex] Project update")!=std::string::npos;}),"transcript missing");
 Check(ai.Summarize(),"summary rejected");Check(Wait([&]{return ai.Text().find("Action: review")!=std::string::npos;}),"summary missing");
 Check(ai.Keywords(),"keywords rejected");Check(Wait([&]{return ai.Text().find("Project, release")!=std::string::npos;}),"keywords missing");
 auto archive=ai.ArchiveText();Check(archive.find("[alex] Project update")!=std::string::npos&&archive.find("Action: review")!=std::string::npos&&archive.find("Project, release")!=std::string::npos,"archive omitted generated content");Check(archive.find(AiMessageText(ai.Status()))==std::string::npos,"archive retained transient UI status");
 ai.Enable(false);Check(ai.ArchiveText()==archive,"stopping captions changed archive content");int before=calls;ai.Submit("alex",audio);std::this_thread::sleep_for(20ms);Check(calls==before,"stop uploaded audio");
 ai.Reset();Check(ai.ArchiveText().empty(),"new session retained previous archive content");Check(ai.Text().find("Project update")==std::string::npos&&ai.Text().find("Project, release")==std::string::npos,"new call retained transcript");
 std::atomic<bool> entered{false},release{false};
 SessionAi stale([&](const std::wstring&,const std::string&,const std::wstring&){entered=true;while(!release)std::this_thread::sleep_for(1ms);return SessionAi::Reply{true,"OLD SESSION"};});
 stale.Enable(true);stale.Submit("old",audio);bool started=Wait([&]{return entered.load();});stale.Reset();release=true;Check(started,"worker did not start");
 std::this_thread::sleep_for(30ms);Check(stale.Text().find("OLD SESSION")==std::string::npos&&stale.CaptionCues().empty(),"late result contaminated new session");
 SessionAi failing([](const std::wstring&,const std::string&,const std::wstring&){return SessionAi::Reply{false,"provider not configured"};});
 failing.Enable(true);failing.Submit("alex",audio);Check(Wait([&]{return failing.LastError().find("provider not configured")!=std::string::npos;}),"provider error hidden");Check(failing.Status()==AiMessage::RequestFailed,"missing error state");Check(failing.Text().find("provider not configured")==std::string::npos,"provider diagnostics leaked into localized UI");

 SessionAi longSummary([](const std::wstring& route,const std::string&,const std::wstring&){return SessionAi::Reply{true,route==L"/summary"?std::string(4001,'s'):"speech"};});
 longSummary.Enable(true);longSummary.Submit("alex",audio);Check(Wait([&]{return longSummary.Status()==AiMessage::Transcribing;}),"long summary input missing");
 Check(longSummary.Summarize()&&Wait([&]{return longSummary.Status()==AiMessage::SummaryReady;}),"long summary missing");
 Check(!longSummary.Speak()&&longSummary.Status()==AiMessage::SpeechLimit&&longSummary.Enabled(),"speech limit confused with transcript limit");

 // A canceled in-flight voice response must not play or unlock a newer text job.
 std::atomic<bool> voiceEntered{false},voiceRelease{false},keywordEntered{false},keywordRelease{false};
 std::atomic<int> voiceCalls{0};
 auto gate=[](std::atomic<bool>& released){auto deadline=std::chrono::steady_clock::now()+5s;while(!released&&std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(1ms);};
 SessionAi cancelVoice([&](const std::wstring& route,const std::string&,const std::wstring&){
  if(route==L"/transcribe")return SessionAi::Reply{true,"spoken words"};
  if(route==L"/summary")return SessionAi::Reply{true,"voice summary"};
  if(route==L"/keywords"){keywordEntered=true;gate(keywordRelease);return SessionAi::Reply{true,"voice keyword"};}
  Check(route==L"/speech","unexpected voice-test route");
  if(++voiceCalls==1){voiceEntered=true;gate(voiceRelease);return SessionAi::Reply{true,"CANCELED VOICE"};}
  return SessionAi::Reply{true,"CURRENT VOICE"};
 });
 cancelVoice.Enable(true);cancelVoice.Submit("alex",audio);
 Check(Wait([&]{return cancelVoice.Status()==AiMessage::Transcribing;}),"voice test transcript missing");
 Check(cancelVoice.Summarize()&&Wait([&]{return cancelVoice.Status()==AiMessage::SummaryReady;}),"voice test summary missing");
 Check(cancelVoice.Speak()&&Wait([&]{return voiceEntered.load();}),"voice request did not start");
 cancelVoice.StopSpeech();Check(cancelVoice.Status()==AiMessage::VoiceStopped,"voice cancellation status missing");
 Check(cancelVoice.Keywords(),"canceling voice did not release text-action busy state");
 voiceRelease=true;Check(Wait([&]{return keywordEntered.load();}),"text job did not follow canceled voice");
 Check(cancelVoice.TakeSpeech().empty(),"canceled in-flight voice leaked audio");
 cancelVoice.StopSpeech();Check(cancelVoice.Status()==AiMessage::KeywordsPending,"stopping voice overwrote unrelated pending status");
 Check(!cancelVoice.Summarize(),"late voice response or repeated stop unlocked newer text job");
 keywordRelease=true;Check(Wait([&]{return cancelVoice.Status()==AiMessage::KeywordsReady;}),"newer text action failed");
 Check(cancelVoice.Speak()&&Wait([&]{return cancelVoice.Status()==AiMessage::VoiceReady;}),"new voice rejected after cancellation");
 cancelVoice.StopSpeech();Check(cancelVoice.TakeSpeech().empty()&&cancelVoice.Status()==AiMessage::VoiceStopped,"canceling ready voice retained audio");
 Check(cancelVoice.Speak()&&Wait([&]{return cancelVoice.Status()==AiMessage::VoiceReady;}),"second new voice failed");
 auto packet=cancelVoice.TakeSpeechPacket();Check(packet.audio=="CURRENT VOICE"&&voiceCalls==3,"new voice epoch failed");
 cancelVoice.Reset();auto resetPacket=cancelVoice.TakeSpeechPacket();Check(resetPacket.audio.empty()&&resetPacket.revision!=packet.revision,"session reset did not invalidate playing speech");
 auto revision=resetPacket.revision;cancelVoice.Enable(true);auto enabledPacket=cancelVoice.TakeSpeechPacket();Check(enabledPacket.audio.empty()&&enabledPacket.revision!=revision,"capture restart retained playback revision");

 // Queued voice jobs must be removed before the provider sees them.
 std::atomic<int> queuedAsrCalls{0},queuedVoiceCalls{0};std::atomic<bool> queuedAsrEntered{false},queuedAsrRelease{false};
 SessionAi queuedVoice([&](const std::wstring& route,const std::string&,const std::wstring&){
  if(route==L"/transcribe"){if(++queuedAsrCalls==2){queuedAsrEntered=true;gate(queuedAsrRelease);}return SessionAi::Reply{true,"queued voice words"};}
  if(route==L"/speech"){++queuedVoiceCalls;return SessionAi::Reply{true,"UNEXPECTED VOICE"};}
  return SessionAi::Reply{true,"queued voice summary"};
 });
 queuedVoice.Enable(true);queuedVoice.Submit("alex",audio);
 Check(Wait([&]{return queuedVoice.Status()==AiMessage::Transcribing;}),"queued voice transcript missing");
 Check(queuedVoice.Summarize()&&Wait([&]{return queuedVoice.Status()==AiMessage::SummaryReady;}),"queued voice summary missing");
 queuedVoice.Submit("alex",audio);Check(Wait([&]{return queuedAsrEntered.load();}),"queued voice blocker missing");
 Check(queuedVoice.Speak(),"voice job failed to queue");queuedVoice.StopSpeech();queuedAsrRelease=true;
 Check(queuedVoice.Summarize()&&Wait([&]{return queuedVoice.Status()==AiMessage::SummaryReady;}),"queued cancellation left actions busy");
 Check(queuedVoiceCalls==0&&queuedVoice.TakeSpeech().empty(),"canceled queued voice reached provider");
 std::atomic<int> chunks{0};std::atomic<bool> cappedEntered{false},cappedRelease{false};
 SessionAi capped([&](const std::wstring& route,const std::string&,const std::wstring&){
  if(route==L"/keywords")return SessionAi::Reply{true,"remaining keywords"};
  if(++chunks==1)return SessionAi::Reply{true,std::string(63000,'x')};
  cappedEntered=true;while(!cappedRelease)std::this_thread::sleep_for(1ms);return SessionAi::Reply{true,std::string(2000,'y')};
 });
 capped.Enable(true);capped.Submit("alex",audio);Check(Wait([&]{return capped.Text().size()>63000;}),"cap test initial transcript missing");
 capped.Submit("alex",audio);bool blocked=Wait([&]{return cappedEntered.load();});bool queued=capped.Keywords();cappedRelease=true;
 Check(blocked&&queued,"keyword not queued behind transcription");Check(Wait([&]{return !capped.Enabled();}),"transcript cap not reached");
 Check(capped.Keywords()&&Wait([&]{return capped.Text().find("remaining keywords")!=std::string::npos;}),"dropped keyword job left actions permanently busy");

 std::atomic<bool> autoEntered{false},autoRelease{false};
 SessionAi automatic([&](const std::wstring& route,const std::string& body,const std::wstring&){
  if(route==L"/transcribe")return SessionAi::Reply{true,"source words"};
  Check(body=="[alex] source words","automatic translation lost speaker");
  if(route==L"/translate?ja"){autoEntered=true;while(!autoRelease)std::this_thread::sleep_for(1ms);return SessionAi::Reply{true,"STALE AUTO"};}
  Check(route==L"/translate?es","automatic target incorrect");return SessionAi::Reply{true,"CURRENT AUTO"};
 });
 Check(!automatic.AutoTranslate("ja"),"automatic translation enabled without captions");
 automatic.Enable(true);Check(automatic.AutoTranslate("ja"),"automatic translation rejected");automatic.Submit("alex",audio);
 bool autoStarted=Wait([&]{return autoEntered.load();});
 Check(automatic.CaptionFor("alex").original=="source words"&&automatic.CaptionFor("other").original.empty(),"caption speaker attribution failed");
 Check(automatic.CaptionFor("alex",std::chrono::steady_clock::now()+11s).original.empty(),"caption failed to expire");automatic.AutoTranslate("");autoRelease=true;Check(autoStarted,"automatic translation not scheduled");
 std::this_thread::sleep_for(30ms);Check(automatic.Text().find("STALE AUTO")==std::string::npos,"disabled translation leaked late result");
 automatic.AutoTranslate("es");automatic.Submit("alex",audio);Check(Wait([&]{return automatic.Text().find("CURRENT AUTO")!=std::string::npos;}),"automatic translation missing");
 Check(automatic.CaptionFor("alex").translated=="CURRENT AUTO","translated caption missing");
 auto translated=automatic.CaptionCues();
 Check(translated.size()==2&&translated[0].translated.empty()&&translated[1].translated=="CURRENT AUTO",
       "canceled automatic translation reached exported cue");
 automatic.Enable(false);Check(automatic.CaptionFor("alex").original.empty(),"stop retained caption");Check(!automatic.AutoTranslating(),"stopping captions left automatic translation active");automatic.Reset();Check(automatic.Text().find("CURRENT AUTO")==std::string::npos,"automatic result leaked across sessions");
 std::atomic<bool> firstEntered{false},firstRelease{false},oldTranslated{false},newRelease{false};std::atomic<int> sequence{0};
 SessionAi overlap([&](const std::wstring& route,const std::string& body,const std::wstring&){
  if(route==L"/transcribe"){if(++sequence==1){firstEntered=true;while(!firstRelease)std::this_thread::sleep_for(1ms);return SessionAi::Reply{true,"first"};}return SessionAi::Reply{true,"second"};}
  if(body=="[alex] first"){oldTranslated=true;return SessionAi::Reply{true,"old translation"};}
  while(!newRelease)std::this_thread::sleep_for(1ms);return SessionAi::Reply{true,"new translation"};
 });
 overlap.Enable(true);overlap.AutoTranslate("en");overlap.Submit("alex",audio);bool firstReady=Wait([&]{return firstEntered.load();});overlap.Submit("alex",audio);firstRelease=true;
 bool oldReady=Wait([&]{return oldTranslated.load();});std::this_thread::sleep_for(20ms);auto during=overlap.CaptionFor("alex");newRelease=true;
 Check(firstReady&&oldReady&&during.original=="second"&&during.translated.empty(),"old translation attached to newer caption");Check(Wait([&]{return overlap.CaptionFor("alex").translated=="new translation";}),"latest translation missing");
 overlap.Enable(false);
 auto history=overlap.CaptionCues();
 Check(history.size()==2&&history[0].original=="first"&&history[0].translated=="old translation"&&
       history[1].original=="second"&&history[1].translated=="new translation",
       "delayed translations did not follow the source cue serial");
 SessionAi silence([](const std::wstring&,const std::string&,const std::wstring&){return SessionAi::Reply{true,"   \n"};});
 silence.Enable(true);silence.Submit("silent",audio);Check(Wait([&]{return silence.Status()==AiMessage::Transcribing;}),"silence not handled");Check(silence.CaptionFor("silent").original.empty()&&silence.Text().find("[silent]")==std::string::npos,"silence produced caption");
 Check(silence.CaptionCues().empty(),"silence produced an export cue");
 std::cout<<"PASS: meeting roster turnover, timed bilingual cues, overlap, gaps, bounded translation, WAV chunks, summaries, cancellation, session fencing and errors\n";return 0;
 }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
