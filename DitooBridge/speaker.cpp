#include "paired.h"
#include "bridge.h"
#include <BLEDevice.h>
#include <esp32-hal-bt.h>
#include <time.h>

namespace {
auto &speaker = pairedText;
constexpr char service[] = "49535343-fe7d-4ae5-8fa9-9fafd205e455";
constexpr char txId[] = "49535343-8841-43f4-a8d4-ecbe34729bb3";
constexpr char rxId[] = "49535343-1e4d-4bd9-ba61-23c647249616";
BLEClient *client;
BLERemoteCharacteristic *dotTx=nullptr;
QueueHandle_t incoming;

struct Chunk { uint8_t bytes[96]; uint8_t n; };
struct Reply { uint8_t data[96]; size_t size; };

void onData(BLERemoteCharacteristic *, uint8_t *data, size_t n, bool) {
  Chunk c;
  if (!n || n > sizeof(c.bytes)) return;
  memcpy(c.bytes, data, n);
  c.n = n;
  xQueueSend(incoming, &c, 0);
}

uint16_t sum16(const uint8_t *p, size_t n) {
  uint16_t s = 0;
  while (n--) s += *p++;
  return s;
}
uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t(p[1]) << 8); }
uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t(le16(p+2)) << 16); }

// DitooPro-Light sends a separate transport receipt (0x33). Accept only
// the matching application reply and verify the checksum across BLE fragments.
bool waitFor(uint8_t op, Reply &reply, uint32_t timeoutMs) {
  uint8_t frame[sizeof(reply.data)+9];
  size_t used = 0, need = 0;
  const uint32_t start = millis();
  while (client->isConnected() && millis()-start < timeoutMs) {
    Chunk chunk;
    if (xQueueReceive(incoming, &chunk, pdMS_TO_TICKS(100)) != pdTRUE) continue;
    for (size_t i = 0; i < chunk.n; ++i) {
      if (!used && chunk.bytes[i] != 1) continue;
      frame[used++] = chunk.bytes[i];
      if (used == 3) {
        need = size_t(le16(frame+1)) + 4;
        if (need < 9 || need > sizeof(frame)) return false;
      }
      if (used != need) continue;
      used = 0;
      const size_t n = need;
      need = 0;
      if (frame[n-1] != 2 || sum16(frame+1, n-4) != le16(frame+n-3)) continue;
      if (frame[3] != 4 || frame[4] != op) continue;
      if (frame[5] != 0x55) return false;
      reply.size = n-9;
      memcpy(reply.data, frame+6, reply.size);
      return true;
    }
  }
  return false;
}

enum class Response { Application, Receipt, Menu };
bool query(BLERemoteCharacteristic *tx, const uint8_t *payload, size_t n, Reply &reply,
           Response response=Response::Application) {
  static uint16_t seq = 0x5200;
  if (!n || n > 96 || !client->isConnected()) return false;
  uint8_t wire[109] = {0xfe, 0xef, 0xaa, 0x55};
  if (++seq < 0x100) seq = 0x100;
  wire[4] = n+7;
  wire[6] = seq >> 8;
  wire[7] = seq & 0xff;
  memcpy(wire+11, payload, n);
  const uint16_t sum = sum16(wire+4, n+7);
  wire[11+n] = sum & 0xff;
  wire[12+n] = sum >> 8;
  xQueueReset(incoming);
  for (size_t pos = 0; pos < n+13; pos += 20) {
    const size_t len = n+13-pos > 20 ? 20 : n+13-pos;
    if (!tx->writeValue(wire+pos, len, true)) return false;
    // Menu polls have their own pacing. Keep the inter-fragment pause,
    // but accept the final notification immediately with the same deadline.
    if (response!=Response::Menu || pos+len<n+13) delay(40);
  }
  return waitFor(response==Response::Receipt ? 0x33 : payload[0], reply,
                 response==Response::Menu ? 4040 : 4000);
}

bool diagnostic(BLERemoteCharacteristic *tx, uint8_t id, Reply &r) {
  const uint8_t msg[] = {0x37,'D','2','4','R',1,id,0};
  return query(tx, msg, sizeof(msg), r) && r.size == 56 &&
    !memcmp(r.data,"D24R",4) && le32(r.data+4) == 1 && le32(r.data+8) == id &&
    le32(r.data+12) == 0 && le32(r.data+16) == 24020;
}

// A transient preview, not a saved gallery slot. Leave other screen modes alone.
bool showPage(BLERemoteCharacteristic *tx,const Reading &r) {
  const uint8_t view[] = {0x46};
  Reply before, receipt, after;
  if(!query(tx,view,sizeof(view),before) || before.size<11 || before.data[0]!=0) {
    Serial.println("PAGE skipped outside clock");
    return false;
  }
  static const char *rows[] = {
    "................",
    "................",
    "....+......xxx..",
    "...++.+...x...x.",
    ".++++..+..xxxxx.",
    ".++++..+..xxxxx.",
    ".++++..+..xxxxx.",
    ".++++..+..x...x.",
    "...++.+....xxx..",
    "....+.......x...",
    "..........xxxxx.",
    "................"
  };
  // Two-bit, four-colour palette. Speaker and native HFP capability (not a live mic indicator).
  uint8_t frame[88]={0x44,0,10,10,4,0xaa,83,0,0,0,0,4,
                     0,0,0, 0,218,191, 136,226,255, 255,168,28};
  for (int y=0;y<16;y++) for (int x=0;x<16;x++) {
    int idx=0;
    if (y<12) idx=rows[y][x]=='+' ? 1 : (rows[y][x]=='x' ? 2 : 0);
    if ((y==13 || y==14) && (x&1) && x<15 && r.maxLevel>0 &&
        r.level>=0 && r.level<=r.maxLevel && x/2<r.level*7/r.maxLevel) idx=3;
    frame[24+y*4+x/4] |= idx<<((x%4)*2);
  }
  bool sent=query(tx,frame,sizeof(frame),receipt,Response::Receipt);
  if (sent) delay(3400);
  const uint8_t clock[]={0x45,0};
  bool returned=query(tx,clock,sizeof(clock),receipt,Response::Receipt);
  delay(300);
  bool read=query(tx,view,sizeof(view),after);
  // On 24020 the final two bytes of a 22-byte read vary even on an idle clock.
  const size_t stable = before.size == 22 ? 20 : before.size;
  bool same=read && after.size==before.size && !memcmp(before.data,after.data,stable);
  Serial.printf("PAGE delivered=%d restore=%d mode=%d unchanged=%d\n",sent,returned,
                (read && after.size)?after.data[0]:-1,same);
  return sent && returned && same;
}

BLERemoteCharacteristic *bindSpeaker(bool refresh) {
  // Reuse discovered handles for the same firmware in between full readings.
  // Notifications must be registered again on every physical connection.
  if (refresh && !client->getServices()) return nullptr;
  auto *svc = client->getService(service);
  if (!svc) { Serial.println("BLE missing service"); return nullptr; }
  auto *tx = svc->getCharacteristic(txId);
  auto *rx = svc->getCharacteristic(rxId);
  if (!tx || !rx || !tx->canWrite() || !rx->canNotify()) return nullptr;
  rx->registerForNotify(onData);
  delay(150);
  return tx;
}

bool transact(Reading &r, bool setTime, bool page) {
  auto *tx = bindSpeaker(true);
  if (!tx) return false;

  Reply a;
  const uint8_t version[] = {0x97,0};
  if (!query(tx,version,sizeof(version),a) || a.size != 4 || a.data[0]) {
    Serial.println("BLE version missing");
    return false;
  }
  r.base = le32(a.data) >> 8;
  if (r.base != 24020 || !diagnostic(tx, 0, a)) {
    Serial.printf("BLE base=%lu missing D24R, skipped\n", (unsigned long)r.base);
    return false;
  }
  r.build = le32(a.data+24);
  if (!diagnostic(tx, 3, a)) { Serial.println("BLE power missing"); return false; }
  r.level = le32(a.data+24);
  r.maxLevel = le32(a.data+52);
  r.external = le32(a.data+28);
  Serial.printf("DITOO base=%lu build=%lu.%lu.%lu battery=%d/%d external=%d\n",
    (unsigned long)r.base, (unsigned long)(r.build >> 16),
    (unsigned long)((r.build >> 8) & 255), (unsigned long)(r.build & 255),
    r.level, r.maxLevel, r.external);
  if (page) return showPage(tx,r);
  if (!setTime) return true;

  // Firmware 24020 uses the low and high decimal pairs of the year.
  time_t now = time(nullptr);
  struct tm t;
  if (!localtime_r(&now, &t) || t.tm_year < 126 || t.tm_year > 199) return false;
  int year = t.tm_year + 1900;
  uint8_t clock[] = {0x18, uint8_t(year%100), uint8_t(year/100), uint8_t(t.tm_mon+1),
    uint8_t(t.tm_mday),uint8_t(t.tm_hour),uint8_t(t.tm_min),uint8_t(t.tm_sec),uint8_t(t.tm_wday)};
  r.clockAck = query(tx, clock, sizeof(clock), a);
  char local[24];
  strftime(local, sizeof(local), "%Y-%m-%d %H:%M:%S", &t);
  Serial.printf("CLOCK %s MSK op=18 ack=%d\n",local,r.clockAck);
  return r.clockAck;
}
}  // namespace

bool speakerBegin() {
  incoming = xQueueCreate(12, sizeof(Chunk));
  if (!incoming || !BLEDevice::init("DitooBridge")) return false;
  client = BLEDevice::createClient();
  return client != nullptr;
}

bool speakerPoll(Reading &r, bool setTime, bool page) {
  if (!client->connect(BLEAddress(speaker), BLE_ADDR_TYPE_PUBLIC, 10000)) {
    Serial.println("BLE speaker unavailable");
    return false;
  }
  const bool ok = transact(r, setTime, page);
  if (client->isConnected()) client->disconnect();
  return ok;
}

bool dotLinked() {
  return client && dotTx && client->isConnected();
}
void releaseDot() {
  dotTx=nullptr;
  if (client && client->isConnected()) client->disconnect();
}
bool releaseMenuBluetooth(){
  if(!client)return false;
  // pollDot(..., keep=false) already requested disconnect on a call.
  // The USB simulation may still have the open idle link.
  if(dotLinked())releaseDot();
  uint32_t t=millis();
  while(client->isConnected() || client->getGattcIf()!=ESP_GATT_IF_NONE){
    if(millis()-t>=450)return false;
    delay(5);
  }
  // The disconnect callback clears the connection flag before unregistering
  // GATT. Let it return on the BT task before deinit destroys its client.
  delay(25);
  dotTx=nullptr;
  BLEDevice::deinit(true);
  client=nullptr;
  if(btStarted() || !btMemReleased(BT_MODE_BLE))return false;
  if(incoming){vQueueDelete(incoming);incoming=nullptr;}
  return true;
}
bool pollDot(uint8_t network, uint16_t finished, uint8_t result, uint8_t &view, uint16_t &ticket, bool keep) {
  if (!client) return false;
  if (!client->isConnected()) {
    dotTx=nullptr;
    if (!client->connect(BLEAddress(speaker), BLE_ADDR_TYPE_PUBLIC, 3500)) return false;
  }
  if (!dotTx) dotTx=bindSpeaker(false);
  auto *tx=dotTx;
  const uint8_t msg[]={0x37,'D','2','B','R',1,network,result,uint8_t(finished),uint8_t(finished>>8)};
  Reply reply;
  bool ok=tx && query(tx,msg,sizeof(msg),reply,Response::Menu) && reply.size==12 &&
          !memcmp(reply.data,"D2BR",4) && le32(reply.data+4)==0x10300 &&
          reply.data[8]<=10 && reply.data[9]==0;
  if (ok) {
    view=reply.data[8];
    ticket=le16(reply.data+10);
  }
  if (!ok || !keep) releaseDot();
  return ok;
}
