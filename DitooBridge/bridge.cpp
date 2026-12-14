#include "paired.h"
#include "bridge.h"
#include <Preferences.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <atomic>
#include <time.h>

namespace {
constexpr char version[] = "0.6.3";
constexpr uint32_t minute = 60000UL, hour = 60*minute;
struct Credentials { char ssid[33], key[65]; };
Preferences store;
bool configured = false, radio = false, online = false, paused = false;
bool autoClock = true, readOnce = false, awaitingTime = false;
std::atomic<bool> newTime{false};
bool haveTime = false;
uint32_t lastNtp = 0, lastWifiTry = 0, nextPoll = 0, failures = 0;
uint32_t lastContact = 0, lastAck = 0;
Reading last;
uint32_t nextDot=0;
uint16_t finished=0, retryTicket=0, micTicket=0;
uint32_t micPass=0,micFail=0,micRetries=0, retryUntil=0;
uint16_t checkAgain=0;
bool repeated=false;
MicResult lastMic=MicResult::Idle;
uint32_t audioRetries=0;
uint8_t result=0, lastView=255, missed=0;
uint32_t dotOk=0, dotRetries=0, dotPlayed=0, dotFailed=0;

void gotTime(struct timeval *) { newTime.store(true); }
bool fresh() { return haveTime && (millis() - lastNtp < 3*hour); }
bool due(uint32_t t) { return (int32_t)(millis()-t) >= 0; }

// The original record stays in slot 1, including on firmware rollback.
// Only a single selected credential is needed in RAM during connection.
constexpr const char *profiles[]={"station","station2","station3","station4","station5","station6"};
constexpr uint8_t slots=sizeof(profiles)/sizeof(profiles[0]);
uint8_t known=0, selected=0, preferred=0, attempted=0;
uint32_t waitWifi=11000;
bool retrySame=false;
void wipe(void *data,size_t len) {
  volatile uint8_t *p=static_cast<volatile uint8_t *>(data);
  while (len--) *p++=0;
}
bool loadProfile(uint8_t idx,Credentials &c) {
  return idx<slots && store.isKey(profiles[idx]) &&
    store.getBytesLength(profiles[idx])==sizeof(c) &&
    store.getBytes(profiles[idx],&c,sizeof(c))==sizeof(c) &&
    c.ssid[0] && !c.ssid[32] && !c.key[64] && strlen(c.key)>=8;
}
uint8_t profileCount() { return __builtin_popcount(known); }
bool saveProfile(const Credentials &c) {
  Credentials prev={};
  uint8_t dst=slots;
  for(uint8_t i=0;i<slots;i++) {
    if(loadProfile(i,prev)) {
      if(!strcmp(prev.ssid,c.ssid)) {dst=i;break;}
    } else if(dst==slots && !store.isKey(profiles[i])) dst=i;
  }
  bool ok=false;
  if(dst<slots) {
    ok=(loadProfile(dst,prev) && !memcmp(&prev,&c,sizeof(c))) ||
       (store.putBytes(profiles[dst],&c,sizeof(c))==sizeof(c) &&
        loadProfile(dst,prev) && !memcmp(&prev,&c,sizeof(c)));
    if(ok) known|=1U<<dst;
  }
  wipe(&prev,sizeof(prev));
  return ok;
}
void listProfiles() {
  Credentials c={};
  for(uint8_t i=0;i<slots;i++) if(loadProfile(i,c)) {
    for(char &v:c.ssid) if (v && uint8_t(v)<32) v='?';
    Serial.printf("PROFILE slot=%u active=%u preferred=%u ssid=%s\n",i+1,online && selected==i,preferred==i,c.ssid);
  }
  wipe(&c,sizeof(c));
  Serial.printf("PROFILES count=%u\n",profileCount());
}
bool connectProfile(uint8_t start) {
  Credentials c={};
  for(uint8_t j=0;j<slots;j++) {
    uint8_t i=(start+j)%slots;
    if(!(known & (1U<<i)) || !loadProfile(i,c)) continue;
    selected=i;
    attempted|=1U<<i;
    lastWifiTry=millis();
    waitWifi=(attempted==known) ? 25000 : 11000;
    if(attempted==known) attempted=0;
    Serial.printf("WIFI retry slot=%u total=%u\n",i+1,profileCount());
    WiFi.begin(c.ssid,c.key);
    wipe(&c,sizeof(c));
    return true;
  }
  wipe(&c,sizeof(c));
  return false;
}
bool startWifi() {
  Credentials c={};
  for(uint8_t i=0;i<slots;i++) if(loadProfile(i,c)) known|=1U<<i;
  wipe(&c,sizeof(c));
  preferred=store.getUChar("lastnet",0);
  if(preferred>=slots || !(known & (1U<<preferred))) preferred=0;
  return connectProfile(preferred);
}
void nextNetwork(bool repeat) {
  WiFi.disconnect(false,false,150);
  online=false;
  retrySame=false;
  connectProfile(repeat ? selected : selected+1);
}

void status() {
  Serial.printf("STATUS v=%s configured=%d wifi=%d ntp=%d radio=%d auto=%d paused=%d "
                "base=%lu build=%lu battery=%d/%d contact_ms=%lu clock_ack_ms=%lu uptime_ms=%lu heap=%lu "
                "dot_ok=%lu dot_retry=%lu view=%u played=%lu audio_errors=%lu min_heap=%lu audio_retry=%lu profiles=%u slot=%u mic_ok=%lu mic_fail=%lu mic_retry=%lu mic_code=%u\n",
                version, configured, online, fresh(), radio, autoClock, paused,
                (unsigned long)last.base, (unsigned long)last.build, last.level, last.maxLevel,
                (unsigned long)lastContact, (unsigned long)lastAck, (unsigned long)millis(),
                (unsigned long)ESP.getFreeHeap(), (unsigned long)dotOk, (unsigned long)dotRetries,
                lastView, (unsigned long)dotPlayed, (unsigned long)dotFailed,
                (unsigned long)ESP.getMinFreeHeap(), (unsigned long)audioRetries, profileCount(),configured?selected+1:0, (unsigned long)micPass, (unsigned long)micFail,
                (unsigned long)micRetries, unsigned(lastMic));
}

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c-'0';
  if (c >= 'a' && c <= 'f') return c-'a'+10;
  if (c >= 'A' && c <= 'F') return c-'A'+10;
  return -1;
}

bool decode(const char *hex, char *out, size_t capacity) {
  size_t len = strlen(hex);
  if (!len || (len&1) || len/2 >= capacity) return false;
  for (size_t i = 0; i < len; i+=2) {
    int a = hexDigit(hex[i]), b = hexDigit(hex[i+1]);
    if (a < 0 || b < 0 || !(a | b)) return false;
    out[i/2] = char((a<<4) | b);
  }
  out[len/2] = 0;
  return true;
}

void endMic(uint16_t ticket) {
  checkAgain=0;
  result=lastMic==MicResult::Signal ? 1:2;
  if(result==1) ++micPass; else ++micFail;
  Serial.printf("DOT mic=%u ticket=%u code=%u\n",result,ticket,unsigned(lastMic));
  nextDot=millis()+500;
}
void command(char *s) {
  if (!strcmp(s,"BTADDR")) { printBridgeAddress();return; }
  if (!strcmp(s,"STATUS")) { status(); return; }
  if (!strcmp(s,"PAGE")) { showStatusPage(); return; }
  if (!strcmp(s,"AUDIO")) { audioCheck(); return; }
  if (!strcmp(s,"PLAY")) { playCheck(); return; }
  if (!strcmp(s,"DUPLEX")) { audioCheck(true); return; }
  if (!strcmp(s,"STOP")) {
    if(checkAgain) { lastMic=MicResult::Cancelled; endMic(checkAgain); }
    audioStop();
    Serial.println("STOPPED");
    return;
  }
  if (!strcmp(s,"NETWORKS")) { listProfiles(); return; }
  if (!strcmp(s,"ROAM")) {
    if (!configured || profileCount()<2 || audioBusy()) { Serial.println("ERROR ROAM"); return; }
    attempted=0;
    nextNetwork(false);
    return;
  }
  if (!strncmp(s,"WIFI ",5)) {
    if (audioBusy()) { Serial.println("ERROR BUSY"); return; }
    Credentials c = {};
    char *key = strchr(s+5,' ');
    if (key) *key++ = 0;
    bool ok = key && decode(s+5,c.ssid,sizeof(c.ssid)) &&
        decode(key,c.key,sizeof(c.key)) && strlen(c.key) >= 8 &&
        saveProfile(c);
    wipe(&c,sizeof(c));
    wipe(s,strlen(s));
    if(key) wipe(key,strlen(key));
    Serial.println(ok ? "SAVED" : "ERROR WIFI");
    if (ok && !configured) { Serial.flush(); delay(250); ESP.restart(); }
    return;
  }
  if (!strcmp(s,"PAUSE")) { paused = true; Serial.println("PAUSED"); return; }
  if (!strcmp(s,"READ") || !strcmp(s,"SYNC") || !strcmp(s,"RESUME")) {
    if (!strcmp(s,"SYNC") && (!autoClock || !fresh())) { Serial.println("ERROR CLOCK NOT READY"); return; }
    paused = false;
    readOnce = !strcmp(s,"READ");
    nextPoll = millis();
    Serial.println("QUEUED");
    return;
  }
  if (!strcmp(s,"CLOCK ON") || !strcmp(s,"CLOCK OFF")) {
    bool enable = !strcmp(s,"CLOCK ON");
    if (!store.putBool("clock",enable)) { Serial.println("ERROR STORE"); return; }
    autoClock = enable;
    if (autoClock) nextPoll = millis();
    status();
    return;
  }
  Serial.println("ERROR COMMAND");
}

void serialStep() {
  static char line[204];
  static size_t n = 0;
  static bool skip = false;
  while (Serial.available()) {
    int c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      line[n] = 0;
      if (n && !skip) command(line);
      wipe(line, sizeof(line));
      n = 0;
      skip = false;
    } else if (c > 0 && n < sizeof(line)-1) line[n++] = char(c);
    else skip = true;
  }
}

void dotStep() {
  if ((last.build!=0x10300 && last.build!=0x10400 && last.build!=0x10500 && last.build!=0x10600) || !due(nextDot)) return;
  uint8_t view=0;
  uint16_t ticket=0;
  if (!pollDot((online?1:0)|(fresh()?2:0),finished,result,view,ticket)) {
    ++dotRetries;
    if (++missed>=3) {
      // Re-read the base and build before resuming after a restart or rollback.
      missed=0;
      last.build=0;
      nextPoll=millis()+7000;
    }
    Serial.println("DOT link retry");
    nextDot=millis()+4500;
    return;
  }
  lastContact=millis();
  ++dotOk;
  missed=0;
  if (lastView!=view) {
    Serial.printf("DOT view=%u ticket=%u wifi=%d heap=%lu\n",view,ticket,online,(unsigned long)ESP.getFreeHeap());
    lastView=view;
  }
  // Page 6 only shows the icon. Only a new, explicit MIC lever action
  // on the paired speaker may start the short local headset test.
  // One bounded retry only if no voice stream ever opened. Re-read the
  // same live ticket over BLE before starting any new connection.
  if(checkAgain && (ticket!=checkAgain || view!=7 || due(retryUntil))) {
    endMic(checkAgain);
    if(ticket==finished && view==7) return;
  }
  if (last.build==0x10600 && view==7 && ticket && (ticket!=finished || ticket==checkAgain)) {
    repeated=checkAgain!=0;
    checkAgain=0;
    if(repeated) ++micRetries;
    micTicket=ticket;
    finished=ticket;
    result=0;
    delay(300);
    audioCheck();
    return;
  }
  if (view==4 && ticket!=0 && ticket!=finished) {
    // The Ditoo UI is the only source of a ticket. Close BLE before A2DP.
    // Never replay a started stream. Re-read the live request between
    // attempts so leaving the test cancels an unstarted retry.
    bool mayRetry=false;
    // Allow the BLE controller to complete disconnect before A2DP SDP.
    // The Ditoo reconnects classic profiles while this menu is open.
    delay(1500);
    const bool success=playCheck(&mayRetry);
    if (!success && mayRetry && retryTicket!=ticket) {
      retryTicket=ticket;
      ++audioRetries;
      finished=0; result=0;
      Serial.printf("DOT retrying unopened link ticket=%u\n",ticket);
      nextDot=millis()+700;
      return;
    }
    finished=ticket;
    retryTicket=0;
    result=success?1:2;
    if (result==1) ++dotPlayed; else ++dotFailed;
    Serial.printf("DOT sound=%u ticket=%u\n",result,ticket);
    nextDot=millis()+450;
    return;
  }
  // Acknowledge only while the result is visible. A new menu visit
  // (including after a Ditoo reboot) must never inherit an old result.
  if (view<4 || view==6) { finished=0; result=0; retryTicket=0; }
  nextDot=millis()+(view ? 1200U : 6200U);
}

void wifiStep() {
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != online) {
    online = connected;
    if (online) {
      attempted=0;
      retrySame=false;
      Serial.printf("WIFI connected slot=%u rssi=%d\n",selected+1,(int)WiFi.RSSI());
      configTzTime("MSK-3", "time.cloudflare.com", "time.google.com", "pool.ntp.org");
      awaitingTime = autoClock;
      if (autoClock) nextPoll = millis()+15000;
    } else {
      Serial.println("WIFI lost");
      retrySame=true;
      waitWifi=1500;
      lastWifiTry = millis();
    }
  }
  // Don't scan or change networks during a short hands-free exchange.
  if (!online && configured && millis()-lastWifiTry>=waitWifi && !audioBusy())
    nextNetwork(retrySame);
  if (haveTime && !fresh()) haveTime = false;
  if (newTime.exchange(false)) {
    time_t now = time(nullptr);
    struct tm t;
    if (localtime_r(&now, &t) && t.tm_year >= 126 && t.tm_year <= 199) {
      if(online && preferred!=selected && store.putUChar("lastnet",selected)==1) preferred=selected;
      lastNtp = millis();
      haveTime = true;
      char stamp[24];
      strftime(stamp,sizeof(stamp),"%Y-%m-%d %H:%M:%S",&t);
      Serial.printf("NTP %s MSK\n",stamp);
      if (autoClock && awaitingTime) nextPoll = millis();
      awaitingTime = false;
    }
  }
}
} // namespace

void showStatusPage() {
  if (!radio || audioBusy()) { Serial.println("ERROR BUSY"); return; }
  Reading r;
  bool ok = speakerPoll(r,false,true);
  if (r.maxLevel>0) { last=r; lastContact=millis(); }
  Serial.println(ok ? "PAGE OK" : "PAGE INCOMPLETE");
}

void gatewayBegin() {
  Serial.setRxBufferSize(512);
  Serial.begin(115200);
  loadPairedSpeaker();
  delay(300);
  Serial.printf("DITOO-BRIDGE %s ESP-IDF %s\n",version,ESP.getSdkVersion());
  if (!store.begin("ditoobridge", false)) { Serial.println("ERROR NVS"); return; }
  autoClock = store.getBool("clock",true);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  esp_sntp_set_time_sync_notification_cb(gotTime);
  configured = startWifi();
  if (!configured) { Serial.println("WAIT USB WIFI"); return; }
  radio = speakerBegin();
  if (!radio) Serial.println("ERROR BLE INIT");
  if (radio && !audioBegin()) Serial.println("ERROR AUDIO INIT");
  awaitingTime = autoClock;
  nextPoll = millis()+15000;
}

void gatewayStep() {
  serialStep();
  if (configured) wifiStep();
  if (radio) audioStep();
  if (micTicket && !audioBusy()) {
    lastMic=audioOutcome();
    if (!repeated && (lastMic==MicResult::NoLink || lastMic==MicResult::NoStream)) {
      checkAgain=micTicket;
      retryUntil=millis()+5200;
      nextDot=millis()+950;
      Serial.printf("DOT mic pending retry ticket=%u code=%u\n",micTicket,unsigned(lastMic));
    } else endMic(micTicket);
    micTicket=0;
  }
  if (radio && !audioBusy() && !paused && due(nextPoll)) {
    bool sendClock = !readOnce && autoClock && fresh();
    readOnce = false;
    Reading reading;
    bool ok = speakerPoll(reading,sendClock);
    if (reading.maxLevel > 0) { last = reading; lastContact = millis(); }
    if (reading.clockAck) lastAck = millis();
    if (ok) {
      failures = 0;
      nextDot = millis()+1100;
      nextPoll = millis() + ((autoClock && !fresh()) ? 5*minute : hour);
      if (!fresh()) awaitingTime = true;
      Serial.println("SESSION OK");
    } else {
      ++failures;
      last.build=0;
      nextPoll = millis() + (failures < 3 ? 30000 : 5*minute);
      Serial.println("SESSION RETRY");
    }
  } else if (radio && !paused && !audioBusy() && failures==0) {
    dotStep();
  }
  delay(10);
}
