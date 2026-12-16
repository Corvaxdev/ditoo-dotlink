#pragma once
#include <cstdint>

namespace route {
// The strict whole-utterance rule can act alone. A second, narrower set of
// caller cues requires an independent, complete reply on the same timeline.
// Store only positions, masks and timestamps. Never log or retain captions.
class Farewell {
  // These forms tolerate missing spaces between caption deltas. Only whole
  // phrases can match, never a keyword embedded in arbitrary text.
  static constexpr const char *cues[]={
    "пока","досвидания","досвиданья","довстречи","досвязи","доскорого",
    "наэтомвсе","наэтомвсепока","наэтомвседосвидания","наэтомвсеспасибо",
    "насегоднявсе","насегоднявсепока","всепока","вседавайпока","всемпока",
    "данаэтомвсепока","давсепока","агапока","ладнопока","мнепора",
    "мнеужепора","мнепорапока","всемнепора","спасибопока","всеспасибопока",
    "нувсепока","нунаэтомвсепока","вседавай","увидимся","япобежал","япобежала"
  };
  static constexpr const char *reply[]={"довстречи"};
  struct Compact {
    uint32_t mask=UINT32_MAX;
    unsigned pos=0;
    template<unsigned N> void add(const char *const (&choices)[N],unsigned char byte){
      static_assert(N<=32);
      if(!mask)return;
      mask&=UINT32_MAX>>(32-N);
      for(unsigned i=0;i<N;++i)
        if((mask&(1u<<i)) && static_cast<unsigned char>(choices[i][pos])!=byte)
          mask&=~(1u<<i);
      ++pos;
    }
    template<unsigned N> bool complete(const char *const (&choices)[N])const{
      for(unsigned i=0;i<N;++i)
        if((mask&(1u<<i)) && !choices[i][pos])return true;
      return false;
    }
  } cue,answer;
  uint32_t replyStart=0;
  bool haveReply=false,direct=false;
  enum Part { Partial, Polite, End, Leave, Later };
  struct Entry {const char *text;Part part;};
  static constexpr Entry parts[]={
    {"все",Polite},{"спасибо",Polite},{"большое",Polite},{"тебе",Polite},
    {"пожалуйста",Polite},{"ладно",Polite},{"ну",Polite},{"хорошо",Polite},
    {"благодарю",Polite},{"давай",Polite},{"тогда",Polite},{"на этом",Polite},
    {"за беседу",Polite},{"за помощь",Polite},{"за разговор",Polite},
    {"заверши разговор",End},{"заверши звонок",End},{"заверши вызов",End},
    {"закрой сессию",End},{"закончи разговор",End},{"закончи звонок",End},
    {"положи трубку",End},{"повесь трубку",End},{"отбой",End},
    {"до свидания",End},{"до свиданья",End},{"досвидания",End},{"всего доброго",End},
    {"до встречи",End},{"до связи",End},{"пока",End},{"до скорого",End},
    {"всего хорошего",End},{"до завтра",End},{"до новых встреч",End},
    {"завершай разговор",End},{"завершай звонок",End},{"завершим разговор",End},
    {"заканчивай разговор",End},{"заканчиваем разговор",End},{"закончим разговор",End},
    {"заканчивай звонок",End},{"закрой звонок",End},{"заверши сессию",End},
    {"завершаем разговор",End},{"отключайся",End},{"попрощаемся",End},
    {"я пошел",Leave},{"я пошла",Leave},{"я ухожу",Leave},{"поговорим позже",Later}
  };
  static constexpr unsigned count=sizeof(parts)/sizeof(*parts);
  static_assert(count<=64);
  static constexpr uint64_t all=UINT64_MAX>>(64-count);
  uint64_t mask=all;
  uint32_t last=0,replyEnd=0;
  unsigned offset=0;
  bool seen=false,space=false,polite=false,ending=false;
  void add(unsigned char b){
    if(!mask)return;
    for(unsigned i=0;i<count;++i)
      if((mask&(1ull<<i)) && static_cast<unsigned char>(parts[i].text[offset])!=b)mask&=~(1ull<<i);
    ++offset;
  }
  Part complete() const {
    for(unsigned i=0;i<count;++i)
      if((mask&(1ull<<i)) && !parts[i].text[offset])return parts[i].part;
    return Partial;
  }
  bool accepted(Part part) const {
    return part==End || (part==Leave && polite) ||
           (ending && (part==Polite || part==Later));
  }
  void boundary(){
    auto part=complete();
    if(part==Partial){add(' ');return;}
    if(part!=Polite && !accepted(part)){mask=0;return;}
    ending=accepted(part);polite|=part==Polite;
    mask=all;offset=0;
  }
public:
  enum Result { Ignore, More, Exact };
  uint32_t delegatedAt=0;
  bool paired() const {
    // Audio and text use separate channels. A trailing caller caption can
    // arrive after the reply. Compare server time, not callback order.
    return seen && haveReply && replyEnd>last && replyEnd-last<=5000 &&
      (replyStart>=last || last-replyStart<=300) &&
      (direct || cue.complete(cues)) && answer.complete(reply);
  }
  void output(const char *text,uint32_t start,uint32_t end){
    if(!text || !*text || !end || end<start){answer.mask=0;return;}
    if(!haveReply || (start>=replyEnd && (start-replyEnd>=1500 || last>replyEnd))){
      answer={};replyStart=start;haveReply=true;
    }
    if(end>replyEnd)replyEnd=end;
    scan(text,[&](unsigned char b){
      if(!b)answer.mask=0;
      else if(b!=' ')answer.add(reply,b);
    });
  }
  bool answered() const {return seen && replyEnd>last && replyEnd-last<=10000;}
  bool beforeDelegation() const {return seen && delegatedAt && last<=delegatedAt;}
private:
  template<typename Consume> static void scan(const char *text,Consume consume){
    for(auto *p=reinterpret_cast<const unsigned char *>(text);*p;){
      unsigned c=*p++;
      if(c<=32 || c==',' || c=='.' || c=='!' || c=='-' || c==':' ||
         (c==0xc2 && *p==0xa0) ||
         (c==0xe2 && *p==0x80 && (p[1]==0x93 || p[1]==0x94 || p[1]==0xa6))){
        if(c==0xc2)++p;
        if(c==0xe2)p+=2;
        consume(' ');
        continue;
      }
      if((c!=0xd0 && c!=0xd1) || (*p&0xc0)!=0x80){consume(0);continue;}
      unsigned cp=((c&31)<<6)|(*p++&63);
      if(cp>=0x410 && cp<=0x42f)cp+=32;
      if(cp==0x401 || cp==0x451)cp=0x435;
      consume(0xc0|(cp>>6));consume(0x80|(cp&63));
    }
  }
public:
  Result feed(const char *text,uint32_t start,uint32_t end){
    if(!text || !*text || end<start)return Ignore;
    const bool reset=!seen || (start>last && start-last>=(answered()?600u:1500u));
    if(reset || (answered() && start>=replyEnd))cue={};
    if(reset){
      mask=all;offset=0;space=polite=ending=direct=false;seen=true;
    }
    if(end>last)last=end;
    bool changed=false;
    scan(text,[&](unsigned char b){
      if(b==' '){if(offset)space=true;return;}
      changed=true;
      if(!b){mask=cue.mask=0;return;}
      cue.add(cues,b);
      if(space){space=false;boundary();}
      add(b);
    });
    if(!changed)return Ignore;
    direct=accepted(complete());
    return direct?Exact:More;
  }
};
}
