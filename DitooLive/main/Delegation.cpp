#include "Delegation.h"
#include "EndCall.h"
#include "Silence.h"
#include "Route.h"
#include "Pair.h"
#include <atomic>
#include <live.h>
#include <memory>

namespace delegation {
namespace {
using pairlink::Serial;
using route::Event;
EndCall hangup;
route::Farewell phrase;
std::atomic<bool> backendActive{false};
struct Counters {
  std::atomic<uint32_t> offered{0},started{0},delegated{0},answers{0},searched{0};
  std::atomic<uint32_t> rejected{0},errors{0},speech{0},input{0},matched{0};
  std::atomic<uint32_t> requests{0},pairs{0};
} stats;
bool paired=false; // SDK event thread, reset before the next SDK start

bool inspect(const char *body,size_t capacity){
  // Read only. No replacement of delegation, custom request or network retry.
  bool ok=route::validOffer(body,capacity);
  stats.offered=ok;
  return ok;
}
bool caption(EndCall &call,const route::Farewell &words,Event event){
  if(event==Event::Input)call.interrupt(words.beforeDelegation());
  if(event==Event::Goodbye)call.match();
  call.replied=words.answered();
  const bool both=words.paired();
  call.agree(both);
  return both;
}
void observe(const char *type,const char *json,size_t length){
  const auto event=route::classify(type,json,length,&phrase);
  switch(event){
    case Event::Started:stats.started=1;break;
    case Event::Delegated:backendActive=true;hangup.delegate();++stats.delegated;break;
    case Event::Working:backendActive=true;break;
    case Event::Cancelled:backendActive=false;break;
    case Event::EndOffered:++stats.requests;break;
    case Event::Input:++stats.input;break;
    case Event::Goodbye:++stats.matched;++stats.input;break;
    case Event::SearchDone:++stats.searched;break;
    case Event::Answer:backendActive=false;++stats.answers;break;
    case Event::InvalidConfig:backendActive=false;++stats.rejected;break;
    case Event::Failed:backendActive=false;++stats.errors;break;
    case Event::Output:++stats.speech;break;
    default:break;
  }
  if(event==Event::Input || event==Event::Goodbye || event==Event::Output){
    const bool now=caption(hangup,phrase,event);
    if(now && !paired)++stats.pairs;
    paired=now;
  }
}
}

void configure(live_esp32_config_t &cfg){
  route::configure(cfg);
  cfg.context=&hangup;
  cfg.execute_tool=EndCall::execute;
  cfg.route_offer=inspect;
  cfg.route_event=observe;
}
void begin(){
  phrase={};paired=false;backendActive=false;stats.input=stats.matched=stats.pairs=0;
  hangup.begin();
  stats.offered=stats.started=stats.delegated=stats.answers=stats.searched=0;
  stats.rejected=stats.errors=stats.speech=stats.requests=0;
}
void stop(){hangup.stop();}
bool working(){return backendActive.load();}
bool ending(uint32_t now,const uint8_t *frame){return hangup.poll(now,frame,working());}
// UART owner only, after the SDK releases a session. Retain four numeric
// receipts in volatile memory. No transcript, user or network identifiers.
struct Receipt {
  unsigned attempt,delegated,requests,accepted,matched,cancelled,reason;
  unsigned wait,tail,tool,close,confirmed,idle,pairs,via;
};
static Receipt recent[4]{};
void record(unsigned attempt,unsigned close,bool confirmed,bool idle){
  recent[(attempt-1)%4]={attempt,stats.delegated.load(),stats.requests.load(),hangup.accepted.load(),
    stats.matched.load(),hangup.cancelled.load(),hangup.reason,hangup.waitMs,hangup.tailMs,hangup.toolMs,
    close,unsigned(confirmed),unsigned(idle),stats.pairs.load(),hangup.via};
}
void history(){
  for(const auto &r:recent)if(r.attempt)
    Serial.printf("PAIR HISTORY n=%u delegated=%u requests=%u accepted=%u matched=%u cancelled=%u reason=%u wait_ms=%u tail_ms=%u tool_ms=%u close_ms=%u confirmed=%u idle=%u pairs=%u via=%u\n",
      r.attempt,r.delegated,r.requests,r.accepted,r.matched,r.cancelled,r.reason,r.wait,r.tail,r.tool,r.close,r.confirmed,r.idle,r.pairs,r.via);
}
void info(const live_usage_t &usage){
  Serial.printf("PAIR END accepted=%u cancelled=%u reason=%u input=%u matched=%u requests=%u wait_ms=%u tail_ms=%u tool_ms=%u pairs=%u via=%u\n",
    hangup.accepted.load(),hangup.cancelled.load(),hangup.reason,
    unsigned(stats.input.load()),unsigned(stats.matched.load()),unsigned(stats.requests.load()),
    hangup.waitMs,hangup.tailMs,hangup.toolMs,unsigned(stats.pairs.load()),hangup.via);
  Serial.printf("PAIR MODELS voice=%s backend=%s managed_responses=%u\n",
    route::voice,route::backend,unsigned(usage.responses));
  Serial.printf("PAIR ROUTE mode=responses web=auto offered=%u started=%u delegated=%u searched=%u answers=%u validation_failed=%u errors=%u output_deltas=%u\n",
    unsigned(stats.offered.load()),unsigned(stats.started.load()),unsigned(stats.delegated.load()),
    unsigned(stats.searched.load()),unsigned(stats.answers.load()),unsigned(stats.rejected.load()),
    unsigned(stats.errors.load()),unsigned(stats.speech.load()));
  Serial.printf("PAIR COST input=%llu output=%llu cached=%llu partial=%d\n",
    (unsigned long long)usage.input_tokens,(unsigned long long)usage.output_tokens,
    (unsigned long long)usage.cached_tokens,int(usage.tokens_partial));
}

// Exercise the real callback against a private instance and synthetic PCMU.
// No ticket, microphone or session can be reached from this check.
static bool testEnd(const live_esp32_config_t &board){
  EndCall test;
  char out[96]{};
  auto invoke=[&](const char *name="end_call",const char *args="{}",bool abort=false){
    return board.execute_tool(&test,name,args,out,sizeof(out),
      [](void *p){return *static_cast<bool *>(p);},&abort)==ESP_OK;
  };
  if(!board.execute_tool || invoke())return false;
  test.begin();
  if(invoke())return false;
  test.delegate();
  if(invoke("other") || invoke("end_call","{\"ok\":1}") || invoke("end_call","{}",true) ||
     !invoke("end_call"," { } ") || invoke())return false;
  uint8_t audio[160]{};
  for(unsigned ms=0;ms<80;ms+=20)if(test.poll(ms,audio))return false;
  memset(audio,255,sizeof(audio));
  for(unsigned ms=80;ms<560;ms+=20)if(test.poll(ms,audio))return false;
  if(test.poll(600) || !test.poll(620,audio,true) || test.reason!=1 || test.tailMs!=560)return false;
  test.stop();test.begin();test.delegate();
  if(test.poll(930) || !invoke())return false;
  test.interrupt();
  if(test.poll(20000) || test.cancelled!=1 || invoke())return false;
  test.delegate();
  test.match();
  if(test.poll(21000) || !invoke() || invoke() || test.poll(21020) ||
     test.poll(24199) || !test.poll(24200,nullptr,true) || test.reason!=2)return false;
  test.stop();test.begin();test.delegate();
  memset(audio,0,sizeof(audio));
  if(!invoke() || test.poll(28000,audio) || test.poll(35999,audio) ||
     !test.poll(36000,audio) || test.reason!=3)return false;
  test.stop();
  if(test.poll(44000) || invoke())return false;
  // Replay the observed event order. The reply finished before the last
  // caption. A partial "до" by itself must never disconnect the caller.
  test.begin();test.match();test.poll(13600);
  for(unsigned ms=13620;ms<=15000;ms+=20)if(test.poll(ms,audio))return false;
  test.interrupt();
  for(unsigned ms=15020;ms<=15460;ms+=20)if(test.poll(ms,audio))return false;
  memset(audio,255,sizeof(audio));
  for(unsigned ms=15480;ms<=16000;ms+=20)if(test.poll(ms,audio))return false;
  test.match();
  for(unsigned ms=16020;ms<17120;ms+=20)if(test.poll(ms,audio))return false;
  if(!test.poll(17120,audio) || test.reason!=1)return false;
  // An informal goodbye: the assistant spoke before the validated tool.
  // A delayed caption is not a new request. No additional reply is due.
  test.stop();test.begin();test.delegate();test.interrupt(true);
  memset(audio,0,sizeof(audio));
  for(unsigned ms=0;ms<300;ms+=20)if(test.poll(ms,audio))return false;
  memset(audio,255,sizeof(audio));
  for(unsigned ms=300;ms<=900;ms+=20)if(test.poll(ms,audio))return false;
  test.replied=true;
  if(!invoke() || test.poll(920,nullptr,true))return false;
  test.interrupt(true);
  if(test.poll(1079) || !test.poll(1080,nullptr,true) || test.reason!=1 ||
     test.cancelled!=0 || test.toolMs!=160)return false;
  // A single click is neither a farewell nor an excuse to wait for 15 s.
  test.stop();test.begin();test.match();memset(audio,0,sizeof(audio));
  return !test.poll(100,audio) && !test.poll(3299) && test.poll(3300) && test.reason==2;
}

static bool testPhrase(){
  route::Farewell f;
  auto spoken=[&](const char *delta,unsigned at){
    return f.feed(delta,at,at+200)==route::Farewell::Exact;
  };
  if(spoken("Завер",0) || !spoken("ши разговор",200) ||
     !spoken(", пожалуйста.",400) || spoken(" не сейчас",650))return false;
  if(!spoken("Пока",2400) || spoken(" расскажи",2700))return false;
  if(spoken("Спасибо!",5000) || spoken("Не заверши разговор",7100) ||
     spoken("Скажи «пока»",9500) || spoken("А пока расскажи",12000))return false;
  if(!spoken("Всё, спасибо, я пошёл.",14500))return false;
  if(!spoken("Всё. Спасибо, я пошла. До свидания!",16700) ||
     !spoken("Ну, всё — спасибо тебе… до свиданья!",18800) ||
     spoken("Пока?",21000) || spoken("Скажи пока по-английски",23000) ||
     !spoken("Пока, поговорим позже.",25100) ||
     !spoken("Ну всё, давай, пока!",27300) || !spoken("Завершай звонок.",29500) ||
     spoken("Давай пока не будем.",31800) || spoken("Он сказал: до встречи.",34100))return false;
  constexpr char offer[]=R"({"offset_ms":37000})",reply[]=R"({"delta":"До встречи!","end_ms":38000})";
  constexpr char fn[]=R"({"event":{"type":"response.output_item.done","item":{"type":"function_call","name":"end_call"}}})";
  if(route::classify("session.delegation.created",offer,sizeof(offer)-1,&f)!=Event::Delegated ||
     route::classify("session.output_transcript.delta",reply,sizeof(reply)-1,&f)!=Event::Output ||
     route::classify("response.event",fn,sizeof(fn)-1,&f)!=Event::EndOffered ||
     spoken("Мне пора бежать.",36600) || !f.beforeDelegation() || !f.answered() ||
     spoken("Ещё один вопрос",38700) || f.beforeDelegation() || f.answered())return false;
  EndCall test;
  test.begin();test.match();test.interrupt();
  if(test.poll(0) || test.poll(18000) || test.cancelled!=1)return false;
  test.match();test.delegate();
  return !test.poll(19000) && test.poll(25500) && test.reason==2;
}

// Replay the two voices independently of the active call. No tool and no
// direct local match are available in the first case.
static bool testMutual(){
  route::Farewell f;
  EndCall test;
  test.begin();
  auto hear=[&](bool assistant,const char *json){
    auto event=route::classify(assistant?"session.output_transcript.delta":
      "session.input_transcript.delta",json,strlen(json),&f);
    if(event==Event::Input || event==Event::Goodbye || event==Event::Output)caption(test,f,event);
    return event;
  };
  constexpr char cue[]=R"({"delta":"Да, на этом всё, пока.","start_ms":100,"end_ms":1100})";
  constexpr char bye[]=R"({"delta":"До встречи!","start_ms":1200,"end_ms":1850})";
  if(hear(false,cue)!=Event::Input || f.paired())return false;
  hear(true,R"({"delta":"До","start_ms":1200,"end_ms":1350})");
  if(f.paired() || test.poll(10))return false;
  hear(true,R"({"delta":" встречи!","start_ms":1350,"end_ms":1850})");
  if(!f.paired())return false;
  uint8_t block[160]{};
  for(unsigned ms=20;ms<=100;ms+=20)if(test.poll(ms,block))return false;
  memset(block,255,sizeof(block));
  for(unsigned ms=120;ms<620;ms+=20)if(test.poll(ms,block))return false;
  if(!test.poll(620,block) || test.via!=3 || test.reason!=1)return false;
  test.stop();test.begin();f={};
  hear(true,bye);
  if(f.paired() || test.poll(10000))return false;
  hear(false,cue); // out-of-order captions
  if(!f.paired() || test.poll(10010))return false;
  hear(true,R"({"delta":" осталось пять минут.","start_ms":1850,"end_ms":2550})");
  if(f.paired() || test.poll(21000))return false;
  test.stop();test.begin();f={};
  hear(false,cue);hear(true,bye);
  hear(false,R"({"delta":"Подожди","start_ms":1900,"end_ms":2400})");
  if(f.paired() || test.poll(22000) || test.cancelled!=1)return false;
  for(auto text:{"А пока расскажи","Повтори «До встречи!»","Пока?","Не надо прощаться","Спасибо"}){
    f={};f.feed(text,0,1100);f.output("До встречи!",1300,1800);
    if(f.paired())return false;
  }
  f={};f.feed("На этом всё",100,500);f.feed("пока",500,1100);
  f.output("До встречи!",1300,1700);
  if(!f.paired())return false;
  f={};f.feed("Мне пора",100,500);f.output("До встречи!",6500,6900);
  return !f.paired();
}

static bool testIdle(){
  livecall::Silence idle;
  uint8_t block[160];memset(block,255,sizeof(block));
  // Elapsed time spans the 32-bit millisecond wrap. No real wait.
  constexpr uint32_t t=0xffff0000u,limit=livecall::Silence::timeout;
  if(idle.tick(t,1,false,false,block) || idle.tick(t+limit-1,1,false,false,block) ||
     idle.tick(t+limit,1,false,false,nullptr) || !idle.tick(t+limit+20,1,false,false,block))return false;
  if(idle.tick(t+2*limit,2,false,false,block) || idle.tick(t+3*limit,2,true,false,block) ||
     idle.tick(t+4*limit,2,false,true,block))return false;
  memset(block,0,sizeof(block));
  return livecall::Silence::input(block) && !idle.tick(t+5*limit,2,false,false,block);
}

// Existing USB diagnostic. Run the SDK serializer with no key, transport or
// audio callbacks. Synthetic events do not change the last call's counters.
void diagnostic(){
  live_esp32_config_t board{};
  configure(board);
  live_config_t cfg{};
  cfg.model=board.model;cfg.instructions=board.instructions;
  cfg.responses_model=board.responses_model;
  cfg.responses_instructions=board.responses_instructions;
  cfg.responses_web_search=board.responses_web_search;
  cfg.responses_tools_json=board.tools_json;
  cfg.send=[](void*,const char*,size_t){return -1;};
  live_session_t *session=nullptr;
  constexpr size_t capacity=8192;
  std::unique_ptr<char[]> body(new(std::nothrow) char[capacity]);
  if(!body || live_session_create(&cfg,&session)!=LIVE_OK){
    Serial.println("PAIR ROUTE_TEST pass=0 allocation=0");return;
  }
  bool native=cfg.responses_web_search &&
    live_session_offer(session,"local",body.get(),capacity)==LIVE_OK &&
    route::validOffer(body.get(),capacity);
  live_session_destroy(session);
  constexpr char done[]=R"({"event":{"type":"response.output_item.done","item":{"type":"web_search_call","status":"completed"}}})";
  constexpr char fail[]=R"({"error":{"code":"responses_validation_failed"}})";
  constexpr char progress[]=R"({"event":{"type":"response.output_item.added","item":{"type":"web_search_call","status":"in_progress"}}})";
  bool events=route::classify("response.event",done,sizeof(done)-1)==Event::SearchDone &&
    route::classify("response.event",progress,sizeof(progress)-1)==Event::Other &&
    route::classify("error",fail,sizeof(fail)-1)==Event::InvalidConfig;
  constexpr char word[]=R"({"delta":" ещё"})",punct[]=R"({"delta":"."})";
  bool end=testEnd(board) && testPhrase() &&
    route::classify("session.input_transcript.delta",word,sizeof(word)-1)==Event::Input &&
    route::classify("session.input_transcript.delta",punct,sizeof(punct)-1)==Event::Other;
  const bool idle=testIdle(),mutual=testMutual();
  Serial.printf("PAIR ROUTE_TEST pass=%d native=%d events=%d voice=%s backend=%s web=%d hangup=%d idle=%d mutual=%d\n",
    native && events && end && idle && mutual,native,events,board.model,board.responses_model,board.responses_web_search,end,idle,mutual);
}
}
