#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <WiFi.h>
#include <WebServer.h>
#include "secrets.h"
#include "qr_badge.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <time.h>
extern "C" {
#include "qrcodegen.h"
}

#define SDA_PIN 4
#define SCL_PIN 5
U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE, SCL_PIN, SDA_PIN);
WebServer server(80);

enum Mood { CHILL, BALL, CODE, STUDY, EXIST, GITHUB, LYRICS, LINK, MOODS };
enum Phase { IDLE, FOCUS, BREAK };
Mood mood = CHILL;
Phase phase = IDLE;
unsigned long phaseStart = 0, phaseLength = 0, breakLength = 0;
unsigned long ipUntil = 0, lastFrame = 0, lastRequest = 0;
bool serverUp = false;
uint8_t linkQr[qrcodegen_BUFFER_LEN_FOR_VERSION(3)];

// ---------- State shared between the network task and the drawing loop ----------
struct Track {
  char title[96];
  char artist[64];
  uint32_t progressMs, durationMs, fetchedAt, seed;
  bool playing;
  char album[64];
};
Track shared = {"Connecting...", "", 0, 0, 0, 0, false};
SemaphoreHandle_t lock;

const int MAX_LINES = 120;
struct Line { uint32_t ms; char text[64]; };
Line lines[MAX_LINES];
int lineCount = 0;
uint32_t lyricsFor = 0;                 // seed of the song the lines belong to

String encode(const char *s) {
  String out;
  for (; *s; s++) {
    if (isalnum((uint8_t)*s)) out += *s;
    else { char b[4]; snprintf(b, sizeof(b), "%%%02X", (uint8_t)*s); out += b; }
  }
  return out;
}

// synced lyrics look like "[01:23.45] words", one per row
void parseLrc(const char *p) {
  xSemaphoreTake(lock, portMAX_DELAY);
  lineCount = 0;
  while (p && *p && lineCount < MAX_LINES) {
    int m; float s;
    const char *end = strchr(p, '\n');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    const char *text = (const char *)memchr(p, ']', len);
    if (text && sscanf(p, "[%d:%f", &m, &s) == 2) {
      text++;
      while (*text == ' ') text++;
size_t n = min<size_t>(len - (size_t)(text - p), sizeof(lines[0].text) - 1);      memcpy(lines[lineCount].text, text, n);
      lines[lineCount].text[n] = 0;
      lines[lineCount++].ms = m * 60000UL + (uint32_t)(s * 1000);
    }
    p = end ? end + 1 : nullptr;
  }
  xSemaphoreGive(lock);
}

void fetchLyrics(const Track &t) {
  parseLrc("");                          // clear the previous song
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.begin(client, "https://lrclib.net/api/get?track_name=" + encode(t.title) +
             "&artist_name=" + encode(t.artist) + "&album_name=" + encode(t.album) +
             "&duration=" + String((t.durationMs + 500) / 1000));
  http.setUserAgent("pocket-pet/1.0");
  http.setTimeout(10000);
  int code = http.GET();
  if (code == 200) {
    JsonDocument filter, doc;
    filter["syncedLyrics"] = true;
    deserializeJson(doc, http.getString(), DeserializationOption::Filter(filter));
    parseLrc(doc["syncedLyrics"] | "");
  }
  if (code == 200 || code == 404) lyricsFor = t.seed;   // otherwise retry next poll
  http.end();
}

void publish(const Track &t) {
  xSemaphoreTake(lock, portMAX_DELAY);
  shared = t;
  xSemaphoreGive(lock);
}

void showMessage(const char *title, const char *detail) {
  Track t = {};
  strlcpy(t.title, title, sizeof(t.title));
  strlcpy(t.artist, detail, sizeof(t.artist));
  publish(t);
}

// FNV-1a: turns a track ID into a number, so each song keeps its own dance
uint32_t hashText(const char *s) {
  uint32_t h = 2166136261u;
  while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
  return h;
}

// ---------- Network ----------
String accessToken;
uint32_t tokenExpiresAt = 0;
bool loginDead = false;

bool refreshAccessToken() {
  WiFiClientSecure client;
  client.setInsecure();  // no certificate check: see the README note
  HTTPClient http;
  http.begin(client, "https://accounts.spotify.com/api/token");
  http.setAuthorization(CLIENT_ID, CLIENT_SECRET);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST(String("grant_type=refresh_token&refresh_token=") + REFRESH_TOKEN);
  String body = http.getString();
  http.end();

  JsonDocument doc;
  deserializeJson(doc, body);
  if (code == 200) {
    accessToken = doc["access_token"].as<String>();
    uint32_t lifetime = doc["expires_in"] | 3600;
    tokenExpiresAt = millis() + (lifetime - 60) * 1000;  // renew a minute early
    return true;
  }
  if (doc["error"] == "invalid_grant") loginDead = true;  // 6 months are up
  Serial.printf("Token error %d\n", code);
  return false;
}

void networkTask(void *) {
  WiFiClientSecure client;   // kept open, to avoid a TLS handshake on every poll
  client.setInsecure();
  HTTPClient http;
  http.setReuse(true);
  const char *wanted[] = {"Retry-After"};

  for (;;) {
    uint32_t waitMs = 2000;
    if (loginDead) {
      showMessage("Log in again", "run get_token.py");
      waitMs = 60000;
    } else if (WiFi.status() != WL_CONNECTED) {
      showMessage("No Wi-Fi", "check hotspot");
    } else if ((accessToken.isEmpty() || (int32_t)(millis() - tokenExpiresAt) >= 0)
               && !refreshAccessToken()) {
      waitMs = 10000;
    } else {
      http.begin(client, "https://api.spotify.com/v1/me/player/currently-playing");
      http.collectHeaders(wanted, 1);
      http.addHeader("Authorization", "Bearer " + accessToken);
      uint32_t asked = millis();
      int code = http.GET();

      if (code == 200) {
        String body = http.getString();
        JsonDocument filter;  // keep only the fields we draw
        filter["is_playing"] = true;
        filter["progress_ms"] = true;
        filter["item"]["id"] = true;
        filter["item"]["name"] = true;
        filter["item"]["duration_ms"] = true;
        filter["item"]["artists"][0]["name"] = true;
        filter["item"]["album"]["name"] = true;
        JsonDocument doc;
        if (!deserializeJson(doc, body, DeserializationOption::Filter(filter))
            && !doc["item"].isNull()) {
          Track t = {};
          strlcpy(t.title, doc["item"]["name"] | "?", sizeof(t.title));
          strlcpy(t.artist, doc["item"]["artists"][0]["name"] | "", sizeof(t.artist));
          t.progressMs = doc["progress_ms"] | 0;
          t.durationMs = doc["item"]["duration_ms"] | 0;
          t.playing = doc["is_playing"] | false;
          t.seed = hashText(doc["item"]["id"] | "local");
          strlcpy(t.album, doc["item"]["album"]["name"] | "", sizeof(t.album));
          t.fetchedAt = asked + (millis() - asked) / 2;  // offset network delay
          publish(t);
          if (t.seed != lyricsFor) fetchLyrics(t);
        }
      } else if (code == 204) {
        showMessage("Nothing playing", "zzz");
      } else if (code == 401) {
        accessToken = "";                      // fetch a new one next round
      } else if (code == 429) {
        long retry = http.header("Retry-After").toInt();
        waitMs = max(retry, 5L) * 1000;        // respect the rate limit
      } else {
        Serial.printf("API error %d\n", code);
        client.stop();
      }
      http.end();
    }
    vTaskDelay(pdMS_TO_TICKS(waitMs));
  }
}

#include "pet_art.h"

void drawQr() {
  u8g2.drawBox(32, 0, 64, 64);                    // lit background
  u8g2.setDrawColor(0);
  for (int y = 0; y < QR_SIZE; y++)
    for (int x = 0; x < QR_SIZE; x++) {
      uint8_t b = pgm_read_byte(&QR_BADGE_BITS[y * QR_BYTES_PER_ROW + x / 8]);
      if (b & (0x80 >> (x % 8))) u8g2.drawBox(35 + x * 2, 3 + y * 2, 2, 2);
    }
  u8g2.setDrawColor(1);
}

void drawLink() {
  int n = qrcodegen_getSize(linkQr), edge = n * 2, x0 = 64 - n, y0 = 32 - n;
  u8g2.drawBox(32, 0, 64, 64);
  for (int y = 0; y < edge; y++)
    for (int x = 0; x < edge; x++)
      if (qrcodegen_getModule(linkQr, x / 2, y / 2)) box(x0 + x, y0 + y, 1, 1, 0);
}

// draw text on up to three centred rows, breaking at spaces
void drawWrapped(const char *s, int y) {
  for (int row = 0; row < 3 && *s; row++) {
    int n = strlen(s);
    if (n > 21) {
      n = 21;
      while (n > 0 && s[n] != ' ') n--;
      if (n == 0) n = 21;
    }
    char part[24];
    strlcpy(part, s, n + 1);
    int w = u8g2.getUTF8Width(part);
    int x = max(0, (128 - w) / 2);
    box(x - 2, y + row * 12 - 9, w + 4, 12, 0);   // clear behind the text
    u8g2.drawUTF8(x, y + row * 12, part);
    s += n;
    while (*s == ' ') s++;
  }
}
void drawSky(unsigned long now, uint32_t seed) {
  for (int i = 0; i < 7; i++) {
    int x = (i * 37 + seed % 29) % 116 + 4;
    int y = 58 - (now / (90 + i * 13) + i * 17) % 42;   // drift upward
    int kind = (seed + i) % 3;
    if (kind == 0) sparkle(x, y, (now / 200 + i) % 3);
    else if (kind == 1) heart(x, y);
    else note(x, y);
  }
}
void drawLyrics(unsigned long now) {
  xSemaphoreTake(lock, portMAX_DELAY);
  Track t = shared;
  uint32_t pos = t.progressMs + (t.playing ? now - t.fetchedAt : 0);
  char line[64] = "";
  bool have = lineCount > 0 && lyricsFor == t.seed;
  for (int i = 0; have && i < lineCount && lines[i].ms <= pos; i++)
    strlcpy(line, lines[i].text, sizeof(line));
  xSemaphoreGive(lock);

  if (t.playing) drawSky(now, t.seed);
  u8g2.drawUTF8(0, 9, t.title);
  u8g2.drawHLine(0, 13, 128);
  if (!t.playing) drawWrapped(t.durationMs ? "paused" : t.title, 36);
  else if (!have) drawWrapped("no synced lyrics yet", 36);
  else drawWrapped(line[0] ? line : "~ ~ ~", 30);
  if (t.durationMs) u8g2.drawBox(0, 62, min(pos, t.durationMs) * 128ULL / t.durationMs, 2);
}

void draw(unsigned long now) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tf);
  if (now < ipUntil) {
    u8g2.drawStr(0, 24, "Open on your phone:");
    u8g2.drawStr(0, 44, WiFi.localIP().toString().c_str());
  } else if (mood == GITHUB) drawQr();
  else if (mood == LINK) drawLink();
  else if (phase != IDLE) {
    unsigned long spent = min(now - phaseStart, phaseLength);
    drawPomodoro(now, phase == BREAK, (phaseLength - spent + 999) / 1000,
                 spent * 124ULL / phaseLength);
  } else if (mood == LYRICS) drawLyrics(now);
  else {
    drawScene(mood, now);
    struct tm tm;
    if (getLocalTime(&tm, 0)) {          // clock, once the time has synced
      char hm[6];
      strftime(hm, sizeof(hm), "%H:%M", &tm);
      u8g2.drawStr(96, 9, hm);
    }
  }
  u8g2.sendBuffer();
}

// ---------- Phone page ----------
const char PAGE[] = R"HTML(<!doctype html><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>pocket pet</title>
<style>
:root{color-scheme:dark}
body{margin:0 auto;max-width:420px;padding:28px 22px;background:#121211;color:#e8e4da;font:16px ui-monospace,Menlo,Consolas,monospace}
header{display:flex;justify-content:space-between;align-items:baseline;border-bottom:2px solid #e8e4da;padding-bottom:10px}
h1{font-size:20px;margin:0}
small,h2{color:#8d897f;font-size:12px;font-weight:400}
h2{margin:28px 0 4px}
button{font:inherit;color:inherit;background:none;border:0;border-radius:0;cursor:pointer}
.m{display:flex;justify-content:space-between;align-items:center;width:100%;padding:14px 0;border-bottom:1px solid #2c2b28;text-align:left}
.m i{width:10px;height:10px;border:2px solid #55524b}
.m.on{color:#f2b64c}
.m.on i{background:#f2b64c;border-color:#f2b64c}
#clock{font-size:56px;text-align:center;margin:8px 0;font-variant-numeric:tabular-nums}
.row{display:flex;justify-content:space-between;align-items:center;padding:6px 0}
.row button{width:44px;height:40px;border:1px solid #45433d}
.row b{display:inline-block;width:44px;text-align:center}
#u{box-sizing:border-box;width:100%;padding:12px;background:none;border:1px solid #45433d;color:inherit;font:inherit}#make{width:100%;padding:13px;margin-top:8px;border:1px solid #45433d}
#go{width:100%;padding:15px;margin-top:14px;background:#f2b64c;color:#121211;font-weight:700}
#stop{width:100%;padding:13px;margin-top:8px;border:1px solid #45433d}
</style>
<header><h1>pocket pet</h1><small id="s">ready</small></header>
<h2>mood</h2>
<div id="moods"></div>
<h2>qr for any link</h2>
<input id="u" type="url" maxlength="53" placeholder="https://">
<button id="make">show qr</button>
<h2>pomodoro</h2>
<div id="clock">25:00</div>
<div class="row">focus<span><button data-k="f" data-d="-5">-</button><b id="f">25</b><button data-k="f" data-d="5">+</button></span></div>
<div class="row">break<span><button data-k="r" data-d="-1">-</button><b id="r">5</b><button data-k="r" data-d="1">+</button></span></div>
<button id="go">start</button>
<button id="stop">stop</button>
<script>
const $=i=>document.getElementById(i);
const v={f:25,r:5};
let timer;
async function send(u,msg){
  try{const x=await fetch(u);if(!x.ok)throw 0;$('s').textContent=msg;return true}
  catch(e){$('s').textContent='unreachable, press RST';return false}
}
['chilling','basketball','coding','studying','existing','github qr','spotify lyrics'].forEach((n,i)=>{
  const b=document.createElement('button');
  b.className='m';b.innerHTML=n+'<i></i>';
  b.onclick=async()=>{
    if(!await send('/mood?m='+i,n))return;
    document.querySelectorAll('.m').forEach(x=>x.classList.toggle('on',x==b));
  };
  $('moods').append(b);
});
$('make').onclick=()=>send('/qr?u='+encodeURIComponent($('u').value),'qr on screen');
function show(sec){$('clock').textContent=String(Math.floor(sec/60)).padStart(2,'0')+':'+String(sec%60).padStart(2,'0')}
document.querySelectorAll('[data-k]').forEach(b=>b.onclick=()=>{
  const k=b.dataset.k;
  v[k]=Math.min(k=='f'?180:60,Math.max(1,v[k]+ +b.dataset.d));
  $(k).textContent=v[k];
  if(k=='f'&&!timer)show(v.f*60);
});
function run(min,next){
  clearInterval(timer);
  const end=Date.now()+min*60000;
  timer=setInterval(()=>{
    const left=Math.max(0,Math.ceil((end-Date.now())/1000));
    show(left);
    if(!left){clearInterval(timer);timer=0;if(next)run(next)}
  },250);
}
$('go').onclick=async()=>{
  const f=v.f,r=v.r;
  if(await send('/start?focus='+f+'&rest='+r,'timer running'))run(f,r);
};
$('stop').onclick=async()=>{
  if(!await send('/stop','stopped'))return;
  clearInterval(timer);timer=0;show(v.f*60);
};
</script>
)HTML";

void ok() {
  ipUntil = 0;
  server.send(200, "text/plain", "ok");
}

void startTimer() {
  long focus = constrain(server.arg("focus").toInt(), 1L, 180L);
  long rest = constrain(server.arg("rest").toInt(), 1L, 60L);
  phaseLength = focus * 60000UL;
  breakLength = rest * 60000UL;
  phaseStart = millis();
  phase = FOCUS;
  if (mood == GITHUB || mood == LINK) mood = CHILL;               // let the timer show
  ok();
}

void makeQr() {
  String url = server.arg("u");
  uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(3)];
  if (url.length() == 0 || !qrcodegen_encodeText(url.c_str(), temp, linkQr,
        qrcodegen_Ecc_LOW, 1, 3, qrcodegen_Mask_AUTO, true)) {
    server.send(400, "text/plain", "too long");
    return;
  }
  mood = LINK;
  ok();
}

void setup() {
  Serial.begin(115200);
  u8g2.setBusClock(400000);
  u8g2.begin();
  lock = xSemaphoreCreateMutex();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  configTime(19800, 0, "pool.ntp.org");  // India, UTC+5:30

  server.on("/", []() { server.send(200, "text/html", PAGE); });
  server.on("/mood", []() {
    mood = (Mood)constrain(server.arg("m").toInt(), 0L, (long)LYRICS);
    ok();
  });
  server.on("/qr", makeQr);
  server.on("/start", startTimer);
  server.on("/stop", []() { phase = IDLE; ok(); });
  xTaskCreate(networkTask, "net", 16384, nullptr, 1, nullptr);
}

void loop() {
  if (!serverUp && WiFi.status() == WL_CONNECTED) {  // no blocking wait
    server.begin();
    serverUp = true;
    ipUntil = millis() + 8000;
  }
  if (serverUp) server.handleClient();

  unsigned long now = millis();
  if (phase != IDLE && now - phaseStart >= phaseLength) {
    if (phase == FOCUS) {
      phase = BREAK;
      phaseStart = now;
      phaseLength = breakLength;
    } else {
      phase = IDLE;
      mood = CHILL;
    }
  }
  if (now - lastFrame >= 50) {        // 20 frames a second
    lastFrame = now;
    draw(millis());
  }
  delay(2);
}