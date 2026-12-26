// Spotify Keyboard firmware v2
// Board: Seeed XIAO RP2040  (FQBN rp2040:rp2040:seeed_xiao_rp2040, option usbstack=tinyusb)
//
// Compatible with the protocol of the original firmware (see PROTOCOL.md), plus:
//   '8'  per-key colours: "#RRGGBB,#RRGGBB,..." in key order (like, multi, playlist, prev, pause, next)
//   'C'  knob calibration (v3): "lo,mid,hi" raw 12-bit readings at fully down / middle / fully up
//        ("0,0,0" = default, linear)
//   'P'  song progress (v4): "pos_ms,len_ms,playing"; the keyboard keeps counting between updates
//   'S'  progress bar style (v4): "style,flags"  style 0 off, 1 hairline, 2 framed, 3 times + bar, 4 dotted.
//        flags bit0 alternate with artist, v5: bit1 hide elapsed, bit2 hide remaining,
//        bit3 whole duration instead of remaining
//   v7: 'T' clock "seconds since midnight,24h (1/0)", also the app's heartbeat (every 10 s)
//       'D' screen "0" song, "1" clock (resting), "2" off (pop-ups still show)
//       'L' light level "0..100" % on top of the brightness; not saved, faded in ~1 s
//       'Q' the app is closing
//       No command for 25 s (app closed or stuck): clock or "App not running", lights dimmed;
//       after 30 min of that, screen and lights off. Hardware watchdog restarts a stuck keyboard;
//       input report byte 25 = 1 when the last restart came from the watchdog.
//   input report byte 6 = volume 0..100 (calibrated), byte 8 = firmware version (4),
//   byte 9 = number of key LEDs, bytes 10-11 = raw knob reading 0..4095 (little endian)
// Other improvements: debounced buttons that never lose a quick press, filtered knob,
// Cyrillic + Latin Extended text, smooth marquee scrolling, proper two-line notifications,
// lights and screen switch off when the PC suspends USB (sleep/shutdown), light settings
// survive a power cycle.

#include <Adafruit_TinyUSB.h>
#include <Adafruit_NeoPixel.h>
#include <EEPROM.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <hardware/watchdog.h>

#include "types.h"

#define FW_VERSION 7
#define NUM_KEYS 6
#define LED_PIN D7
#define POT_PIN A0
#define REPORT_SIZE 64
#define TEXT_MAX 64

// Key order = protocol order.
enum { K_LIKE, K_MULTI, K_PLAYLIST, K_PREV, K_PAUSE, K_NEXT };
const uint8_t KEY_PINS[NUM_KEYS] = {D1, D2, D3, D10, D9, D8};
// Position of each key's LED in the chain, measured with firmware/led_probe:
// LED 0 like, 1 multi, 2 playlist, 3 prev, 4 pause, 5 next (same as the key order).
const uint8_t KEY_LED[NUM_KEYS] = {0, 1, 2, 3, 4, 5};

// ---------------------------------------------------------------------------------------------
// USB HID (generic 64-byte in/out, same as the original firmware)

uint8_t const desc_hid_report[] = {TUD_HID_REPORT_DESC_GENERIC_INOUT(REPORT_SIZE)};
Adafruit_USBD_HID usb_hid;

// Host commands arrive in a TinyUSB callback; queue them and handle them in loop().
#define QSIZE 16
Cmd cmdQueue[QSIZE];
volatile uint8_t qHead = 0, qTail = 0;

uint16_t get_report_cb(uint8_t, hid_report_type_t, uint8_t*, uint16_t) { return 0; }

void set_report_cb(uint8_t, hid_report_type_t, uint8_t const* buf, uint16_t len) {
  uint8_t next = (qHead + 1) % QSIZE;
  if (next == qTail || len == 0) return;  // queue full: drop (the app re-sends state anyway)
  Cmd& c = cmdQueue[qHead];
  c.len = len > REPORT_SIZE ? REPORT_SIZE : len;
  memcpy(c.data, buf, c.len);
  qHead = next;
}

// ---------------------------------------------------------------------------------------------
// Display

U8G2_SSD1306_128X32_UNIVISION_F_HW_I2C u8g2(U8G2_R0);

const FontPair FONT_TITLE = {u8g2_font_helvB14_te, u8g2_font_9x15_t_cyrillic};
const FontPair FONT_ARTIST = {u8g2_font_helvB10_te, u8g2_font_6x13B_t_cyrillic};
// Smaller fonts for layouts with a progress bar: title 16 rows + artist 10 rows incl. descenders (g, y, j)
const FontPair FONT_TITLE_S = {u8g2_font_helvB12_te, u8g2_font_9x15_t_cyrillic};
const FontPair FONT_ARTIST_S = {u8g2_font_helvB08_te, u8g2_font_6x12_t_cyrillic};
// Short notifications ("Paused", "Next", "Liked") use the biggest font that fits on one line
const FontPair FONT_NOTE_XL = {u8g2_font_helvB18_te, u8g2_font_9x15_t_cyrillic};  // 24 rows incl. tails
const FontPair FONT_NOTE_L = {u8g2_font_helvB14_te, u8g2_font_9x15_t_cyrillic};   // 18 rows incl. tails
const FontPair FONT_NOTE = {u8g2_font_helvB12_te, u8g2_font_9x15_t_cyrillic};

char artist[TEXT_MAX] = "";
char title[TEXT_MAX] = "";
char note[TEXT_MAX] = "";
// Pop-ups remember when they started (not when they end): "millis() - at < duration" stays right
// when millis() wraps around after 49.7 days of power; "millis() < until" would show them again.
unsigned long noteAt = 0, volumeAt = 0;
bool noteOn = false, volumeOn = false;
#define NOTE_MS 2500
#define VOLUME_MS 1000

Marquee mqTitle, mqArtist;

// ---- v7: clock, resting screen, watching the app ----------------------------------------------
#define HOST_LOST_MS 25000UL          // the app sends a heartbeat every 10 s
#define HOST_GONE_MS (30UL * 60 * 1000)  // lost this long: screen and lights off
uint32_t clockSecs = 0;     // seconds since midnight at clockAt
unsigned long clockAt = 0;
bool clockKnown = false, clock24 = true;
uint8_t screenMode = 0;     // 0 song, 1 clock, 2 off
uint8_t lightScale = 100;   // % of the light level (resting / night), from the app
float scaleNow = 100;       // what the lights show now, faded towards the target
unsigned long hostAt = 0;   // millis() of the last command from the app
bool appQuit = false;       // the app said goodbye ('Q')
bool resetByWatchdog = false;

bool hostLost() { return appQuit || millis() - hostAt > HOST_LOST_MS; }
bool hostGone() { return hostLost() && millis() - hostAt > HOST_GONE_MS; }

uint16_t nextCodepoint(const char*& p) {
  uint8_t c = *p++;
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0 && (*p & 0xC0) == 0x80) return ((c & 0x1F) << 6) | (*p++ & 0x3F);
  if ((c & 0xF0) == 0xE0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
    uint16_t cp = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F);
    p += 2;
    return cp;
  }
  while ((*p & 0xC0) == 0x80) p++;  // skip anything longer / invalid
  return '?';
}

// Select the font that has this glyph; returns false if neither has it.
bool pickFont(uint16_t cp, const FontPair& f) {
  u8g2.setFont(f.main);
  if (u8g2_IsGlyph(u8g2.getU8g2(), cp)) return true;
  u8g2.setFont(f.fallback);
  return u8g2_IsGlyph(u8g2.getU8g2(), cp);
}

int16_t textWidth(const char* s, const FontPair& f) {
  int16_t w = 0;
  const char* p = s;
  while (*p) {
    uint16_t cp = nextCodepoint(p);
    if (!pickFont(cp, f)) { pickFont('?', f); cp = '?'; }
    w += u8g2_GetGlyphWidth(u8g2.getU8g2(), cp);
  }
  return w;
}

void drawText(int16_t x, int16_t y, const char* s, const FontPair& f) {
  const char* p = s;
  while (*p && x < 128) {
    uint16_t cp = nextCodepoint(p);
    if (!pickFont(cp, f)) { pickFont('?', f); cp = '?'; }
    int8_t adv = u8g2_GetGlyphWidth(u8g2.getU8g2(), cp);
    if (x + adv > 0) u8g2.drawGlyph(x, y, cp);  // partly visible glyphs are clipped by u8g2
    x += adv;
  }
}

// One line that scrolls (marquee) when it is wider than the screen.
void drawLine(int16_t y, const char* s, const FontPair& f, Marquee& m) {
  int16_t w = textWidth(s, f);
  if (w <= 128) {
    drawText(0, y, s, f);
    return;
  }
  const int16_t gap = 40;
  unsigned long now = millis();
  if (now - m.holdAt >= 1500 && now - m.lastStep >= 25) {
    m.lastStep = now;
    if (++m.offset >= w + gap) {
      m.offset = 0;
      m.holdAt = now;
    }
  }
  drawText(-m.offset, y, s, f);
  drawText(-m.offset + w + gap, y, s, f);
}

// ---- song progress (v4) ----------------------------------------------------------------------
uint32_t progPos = 0, progLen = 0;  // ms, as last sent by the app
unsigned long progAt = 0;           // millis() when it was sent
bool progPlaying = false;

uint32_t progNow() {
  uint32_t p = progPos + (progPlaying ? millis() - progAt : 0);
  return p > progLen ? progLen : p;
}

// m:ss, or h:mm:ss when the song (podcast, audiobook) is an hour or longer, so both sides match
void fmtTime(char* out, uint32_t s, bool minus, bool hours) {
  if (hours)
    sprintf(out, "%s%lu:%02lu:%02lu", minus ? "-" : "", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60),
            (unsigned long)(s % 60));
  else
    sprintf(out, "%s%lu:%02lu", minus ? "-" : "", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

// Helvetica digits all have the same advance, so a narrow '1' leaves a hole ("1 :21 :08").
// Draw the times by ink width instead: 2 px between digits, 1 px either side of a colon.
static int tightGap(char a, char b) { return (a == ':' || b == ':') ? 1 : 2; }
int tightStr(int x, int y, const char* s, bool draw) {
  u8g2_t* g = u8g2.getU8g2();
  int start = x;
  for (const char* c = s; *c; c++) {
    u8g2_GetGlyphWidth(g, (uint8_t)*c);  // fills glyph_x_offset and the ink width
    int off = g->glyph_x_offset, w = g->font_decode.glyph_width;
    if (draw) u8g2.drawGlyph(x - off, y, (uint8_t)*c);
    x += w;
    if (c[1]) x += tightGap(c[0], c[1]);
  }
  return x - start;
}

// Draws title + artist + the chosen progress layout (see the mockups in progress_bar_options.png).
void drawTrack() {
  uint8_t st = progLen ? cfg.progStyle : 0;
  float p = progLen ? (float)progNow() / progLen : 0;
  switch (st) {
    // Rows used (u8g2 baseline y: capitals y-ascent..y-1, descenders y..): no line may touch the next.
    case 1:  // hairline along the bottom edge: title 0-17, artist 19-28, line 31
      if (title[0]) drawLine(14, title, FONT_TITLE, mqTitle);
      if (artist[0]) drawLine(27, artist, FONT_ARTIST_S, mqArtist);
      u8g2.drawHLine(0, 31, (int)(p * 128));
      break;
    case 2:  // framed 4 px bar: title 0-15, artist 17-26, frame 28-31
      if (title[0]) drawLine(12, title, FONT_TITLE_S, mqTitle);
      if (artist[0]) drawLine(25, artist, FONT_ARTIST_S, mqArtist);
      u8g2.drawFrame(0, 28, 128, 4);
      u8g2.drawBox(1, 29, (int)(p * 126), 2);
      break;
    case 3: {  // elapsed / remaining time + seek bar (optionally alternating with the artist)
      if (title[0]) drawLine(14, title, FONT_TITLE, mqTitle);
      if ((cfg.progAlt & 1) && artist[0] && (millis() / 4000) % 3 == 0) {  // artist 1/3 of the time
        drawLine(29, artist, FONT_ARTIST, mqArtist);
        break;
      }
      bool showA = !(cfg.progAlt & 2), showB = !(cfg.progAlt & 4), whole = cfg.progAlt & 8;
      char a[14] = "", b[14] = "";
      uint32_t nowS = progNow() / 1000, lenS = (progLen + 500) / 1000;  // remaining = length - elapsed,
      bool hours = lenS >= 3600;                                         // so both tick at the same moment
      if (showA) fmtTime(a, nowS, false, hours);
      if (showB) fmtTime(b, whole ? lenS : (lenS > nowS ? lenS - nowS : 0), !whole, hours);
      u8g2.setFont(u8g2_font_helvB10_tn);  // digits 11 px tall: rows 21-31 (baseline 32 = bottom edge)
      int aw = showA ? tightStr(0, 32, a, false) : 0, bw = showB ? tightStr(0, 32, b, false) : 0;
      if (showA) tightStr(0, 32, a, true);
      if (showB) tightStr(128 - bw, 32, b, true);
      int x0 = showA ? aw + 4 : 1, x1 = showB ? 128 - bw - 4 : 126;
      int xp = x0 + (int)(p * (x1 - x0));
      u8g2.drawHLine(x0, 26, x1 - x0);
      u8g2.drawBox(x0, 25, xp - x0 + 1, 3);
      u8g2.drawBox(xp - 1, 23, 3, 7);
      break;
    }
    case 4:  // dotted track with a solid played part: title 0-17, artist 19-28, track 30-31
      if (title[0]) drawLine(14, title, FONT_TITLE, mqTitle);
      if (artist[0]) drawLine(27, artist, FONT_ARTIST_S, mqArtist);
      for (int x = 0; x < 128; x += 2) u8g2.drawPixel(x, 31);
      u8g2.drawBox(0, 30, (int)(p * 128), 2);
      break;
    default:
      if (title[0]) drawLine(14, title, FONT_TITLE, mqTitle);
      if (artist[0]) drawLine(29, artist, FONT_ARTIST, mqArtist);  // rows 18-31 incl. descenders
  }
}

// The clock moves a few pixels every minute, so no pixel stays lit for hours (OLED burn-in).
void clockShift(int& dx, int& dy) {
  uint32_t mins = (millis() / 60000UL);
  dx = (int)(mins % 7) - 3;
  dy = (int)((mins / 7) % 3) - 1;
}

void fmtClock(char* buf) {
  uint32_t s = (clockSecs + (millis() - clockAt) / 1000) % 86400UL;
  unsigned h = s / 3600, m = (s / 60) % 60;
  if (!clock24) {
    h %= 12;
    if (!h) h = 12;
  }
  sprintf(buf, clock24 ? "%02u:%02u" : "%u:%02u", h, m);
}

void drawCentered(int y, const char* s, int dx) {
  u8g2.drawStr((128 - u8g2.getStrWidth(s)) / 2 + dx, y, s);
}

// Resting: a big clock.
void drawClock() {
  int dx, dy;
  clockShift(dx, dy);
  char buf[8];
  fmtClock(buf);
  u8g2.setFont(u8g2_font_helvB18_tn);  // digits 18 rows: 7-24 with baseline 25
  drawCentered(25 + dy, buf, dx);
}

// The app isn't running: the time (if the app ever sent it) and a short line saying so.
void drawLost() {
  int dx, dy;
  clockShift(dx, dy);
  if (clockKnown) {
    char buf[8];
    fmtClock(buf);
    u8g2.setFont(u8g2_font_helvB14_tn);  // rows 1-14
    drawCentered(15 + dy, buf, dx);
  } else {
    u8g2.setFont(u8g2_font_helvB10_tr);
    drawCentered(13 + dy, "Spotify Keyboard", dx);
  }
  u8g2.setFont(u8g2_font_helvB08_tr);
  drawCentered(28 + dy, "App not running", dx);
}

// Split a notification over up to two centred lines at word boundaries.
void drawNote() {
  const FontPair* const big[] = {&FONT_NOTE_XL, &FONT_NOTE_L};
  for (const FontPair* f : big) {
    int16_t w = textWidth(note, *f);
    if (w <= 128) {  // one big line, centred; letters with tails (g, y, p...) shift it up a little
      u8g2.setFont(f->main);
      int asc = u8g2.getAscent(), dsc = -u8g2.getDescent();
      bool tails = strpbrk(note, "gjpqy,;") != nullptr;
      int y = tails ? (32 - asc - dsc) / 2 + asc : (32 + asc) / 2;
      drawText((128 - w) / 2, y, note, *f);
      return;
    }
  }
  char line1[TEXT_MAX] = "", line2[TEXT_MAX] = "";
  if (textWidth(note, FONT_NOTE) <= 128) {
    strcpy(line1, note);
  } else {
    // longest word-prefix that fits on line 1
    const char* p = note;
    const char* lastBreak = nullptr;
    while (*p) {
      const char* sp = strchr(p, ' ');
      size_t len = sp ? (size_t)(sp - note) : strlen(note);
      char tmp[TEXT_MAX];
      memcpy(tmp, note, len);
      tmp[len] = 0;
      if (textWidth(tmp, FONT_NOTE) > 128) break;
      lastBreak = sp ? sp : note + len;
      if (!sp) break;
      p = sp + 1;
    }
    if (!lastBreak) lastBreak = note + strlen(note) / 2;  // one huge word: cut in the middle
    size_t n1 = lastBreak - note;
    memcpy(line1, note, n1);
    line1[n1] = 0;
    const char* rest = lastBreak;
    while (*rest == ' ') rest++;
    strncpy(line2, rest, TEXT_MAX - 1);
    // shorten line 2 with "..." if it is still too wide
    while (textWidth(line2, FONT_NOTE) > 128 && strlen(line2) > 3) {
      size_t l = strlen(line2);
      do { l--; } while (l > 0 && (line2[l] & 0xC0) == 0x80);  // back up one UTF-8 character
      line2[l] = 0;
      if (l > 3) strcpy(line2 + l - 3, "...");
    }
  }
  if (line2[0]) {
    drawText((128 - textWidth(line1, FONT_NOTE)) / 2, 12, line1, FONT_NOTE);  // rows 0-15
    drawText((128 - textWidth(line2, FONT_NOTE)) / 2, 28, line2, FONT_NOTE);  // rows 16-31
  } else {
    drawText((128 - textWidth(line1, FONT_NOTE)) / 2, 22, line1, FONT_NOTE);
  }
}

// ---------------------------------------------------------------------------------------------
// Inputs

uint8_t stableKeys = 0;      // debounced state, bit per key
uint8_t latchedKeys = 0;     // pressed since last report (so short taps are never lost)
uint8_t rawPrev = 0;
unsigned long rawSince = 0;
float potFiltered = -1;
uint16_t potRaw = 0;
uint8_t volume = 0;

void readKeys() {
  uint8_t raw = 0;
  for (int i = 0; i < NUM_KEYS; i++)
    if (digitalRead(KEY_PINS[i]) == HIGH) raw |= 1 << i;
  if (raw != rawPrev) {
    rawPrev = raw;
    rawSince = millis();
  } else if (raw != stableKeys && millis() - rawSince >= 8) {
    latchedKeys |= raw & ~stableKeys;  // new presses
    stableKeys = raw;
  }
}

// Raw knob reading -> 0..100 %. The pot is an "audio taper" type, which is built as two
// straight sections (first half of the rotation covers only ~15 % of the range). So the
// calibration (readings at fully down / middle / fully up) is applied as two straight lines:
// down..middle -> 0..50 %, middle..up -> 50..100 %. A 1 % dead zone at each end makes sure
// fully down / up always give exactly 0 / 100 despite noise. Works in either turning direction.
float knobPercent(float raw) {
  float lo = cfg.knobLo, mid = cfg.knobMid, hi = cfg.knobHi;
  if (fabsf(hi - lo) < 200) {  // not calibrated: same linear mapping as the original firmware
    lo = 4092;
    hi = 4;
    mid = (lo + hi) / 2;
  }
  float dead = 0.01f * (hi - lo);
  lo += dead;
  hi -= dead;
  float t = (raw - lo) / (mid - lo);  // 0..1 on the first section
  float pct = t <= 1.0f ? 50.0f * t : 50.0f + 50.0f * (raw - mid) / (hi - mid);
  return pct < 0 ? 0 : pct > 100 ? 100 : pct;
}

void readPot() {
  static unsigned long last = 0;
  if (millis() - last < 5) return;
  last = millis();
  int raw = analogRead(POT_PIN);  // 0..4095
  bool first = potFiltered < 0;
  potFiltered = first ? raw : potFiltered * 0.85f + raw * 0.15f;
  potRaw = (uint16_t)(potFiltered + 0.5f);
  float v = knobPercent(potFiltered);
  if (first) {  // power-on: just learn the position, no volume pop-up
    volume = (uint8_t)(v + 0.5f);
    return;
  }
  if (fabsf(v - volume) > 0.7f) {  // hysteresis: no flicker between two values
    uint8_t nv = (uint8_t)(v + 0.5f);
    if (nv != volume) {
      volume = nv;
      volumeAt = millis();
      volumeOn = true;
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Reports to the host (one report, then wait for the '7' acknowledgement, max 300 ms)

uint8_t sentKeys = 0, sentVolume = 255;

// Usage statistics (firmware v6), measured over one-second windows. "Busy" is the time spent on
// real work (commands, lights, drawing the screen); the rest of the loop is just polling.
uint32_t busyUs = 0, loops = 0;
uint8_t statBusy = 0;           // % of the last second
uint16_t statLoopsK = 0;        // loop iterations per second / 1000
int8_t statTemp = 0;            // chip temperature, °C
unsigned long statAt = 0;

void updateStats() {
  loops++;
  unsigned long now = millis();
  if (now - statAt < 1000) return;
  uint32_t span = (now - statAt) * 1000UL;
  statBusy = busyUs >= span ? 100 : (uint8_t)(busyUs * 100UL / span);
  statLoopsK = (uint16_t)(loops * 1000UL / (now - statAt) / 1000UL);
  statTemp = (int8_t)(analogReadTemp() + 0.5f);
  busyUs = 0;
  loops = 0;
  statAt = now;
}
bool awaitingAck = false, forceReport = false;
unsigned long sentAt = 0;

void maybeSendReport() {
  if (!TinyUSBDevice.mounted() || !usb_hid.ready()) return;
  uint8_t keys = stableKeys | latchedKeys;
  bool changed = keys != sentKeys || volume != sentVolume;
  if (!changed && !forceReport) return;
  if (awaitingAck && millis() - sentAt < 300) return;

  uint8_t rep[REPORT_SIZE] = {0};
  for (int i = 0; i < NUM_KEYS; i++) rep[i] = (keys >> i) & 1;
  rep[6] = volume;
  rep[7] = volume != sentVolume && sentVolume != 255;
  rep[8] = FW_VERSION;
  rep[9] = NUM_KEYS;
  rep[10] = potRaw & 0xFF;
  rep[11] = potRaw >> 8;
  // v6: usage statistics
  uint16_t freeK = rp2040.getFreeHeap() / 1024, totalK = rp2040.getTotalHeap() / 1024;
  uint32_t up = millis() / 1000;
  rep[12] = statBusy;
  rep[13] = freeK & 0xFF;
  rep[14] = freeK >> 8;
  rep[15] = totalK & 0xFF;
  rep[16] = totalK >> 8;
  rep[17] = (uint8_t)statTemp;
  rep[18] = up & 0xFF;
  rep[19] = (up >> 8) & 0xFF;
  rep[20] = (up >> 16) & 0xFF;
  rep[21] = up >> 24;
  rep[22] = statLoopsK & 0xFF;
  rep[23] = statLoopsK >> 8;
  rep[24] = (uint8_t)(rp2040.f_cpu() / 1000000UL);
  rep[25] = resetByWatchdog;  // v7
  if (usb_hid.sendReport(0, rep, REPORT_SIZE)) {
    sentKeys = keys;
    sentVolume = volume;
    latchedKeys = 0;
    forceReport = false;
    awaitingAck = true;
    sentAt = millis();
  }
}

// ---------------------------------------------------------------------------------------------
// Lights

Adafruit_NeoPixel strip(NUM_KEYS, LED_PIN, NEO_GRB + NEO_KHZ800);
enum LightMode : uint8_t { L_RAINBOW = 0, L_STATIC = 1, L_PERKEY = 2 };

const uint32_t MAGIC = 0x534B5634;     // "SKV4"
const uint32_t MAGIC_V3 = 0x534B5633;  // "SKV3": same layout without the progress fields
const uint32_t MAGIC_V2 = 0x534B5632;  // "SKV2": ... and without the knob fields
Settings cfg = {MAGIC, L_RAINBOW, 50, 0x1DB954, {0x1DB954, 0x1DB954, 0x1DB954, 0x1DB954, 0x1DB954, 0x1DB954},
                0, 0, 0, 2, 1};
Settings saved;  // what is in flash right now
unsigned long saveAt = 0;

void loadSettings() {
  Settings s;
  EEPROM.get(0, s);
  bool v4 = s.magic == MAGIC, v3 = s.magic == MAGIC_V3, v2 = s.magic == MAGIC_V2;
  if ((v4 || v3 || v2) && s.mode <= L_PERKEY && s.brightness <= 100) {
    cfg = s;
    cfg.magic = MAGIC;
    if (v2) cfg.knobLo = cfg.knobMid = cfg.knobHi = 0;  // keep the lights, no knob calibration yet
    if (v2 || v3) {                                      // fields that didn't exist yet
      cfg.progStyle = 2;
      cfg.progAlt = 1;
    }
    if (cfg.progStyle > 4) cfg.progStyle = 2;
  }
  saved = v4 ? cfg : s;  // after an upgrade the first save writes the new format
}

unsigned long changedAt = 0;
void saveSoon() {  // wait until changes stop for 3 s (brightness slider)
  saveAt = 1;
  changedAt = millis();
}

// Write to flash only when the settings really differ from what is stored. Temporary changes
// (the app's light effects) end with the normal settings restored, so they cost no flash write.
void maybeSave() {
  if (saveAt && millis() - changedAt >= 3000) {
    saveAt = 0;
    if (memcmp(&cfg, &saved, sizeof cfg) != 0) {
      EEPROM.put(0, cfg);
      EEPROM.commit();
      saved = cfg;
    }
  }
}

uint32_t scaleColor(uint32_t c, uint16_t level) {  // level 0..255
  uint8_t r = ((c >> 16) & 0xFF) * level / 255, g = ((c >> 8) & 0xFF) * level / 255, b = (c & 0xFF) * level / 255;
  return Adafruit_NeoPixel::Color(r, g, b);
}

void updateLights(bool dark) {
  static unsigned long last = 0;
  static uint16_t hue = 0;
  if (millis() - last < 20) return;
  last = millis();
  uint16_t level = dark ? 0 : (uint16_t)cfg.brightness * cfg.brightness * 255 / 10000;  // perceptual
  if (cfg.brightness > 0 && level == 0 && !dark) level = 1;
  // v7: resting / night level from the app; dimmed while the app isn't running. Fades in ~1 s.
  float target = lightScale;
  if (hostLost()) target = hostGone() ? 0 : (target < 25 ? target : 25);
  if (scaleNow < target) scaleNow = scaleNow + 2 > target ? target : scaleNow + 2;
  else if (scaleNow > target) scaleNow = scaleNow - 2 < target ? target : scaleNow - 2;
  if (scaleNow < 100) {
    uint16_t l = (uint16_t)(level * scaleNow / 100 + 0.5f);
    level = l == 0 && level > 0 && scaleNow > 0 ? 1 : l;
  }
  hue += 220;  // full cycle in ~6 s
  for (int k = 0; k < NUM_KEYS; k++) {
    uint32_t c;
    if (cfg.mode == L_RAINBOW)
      c = Adafruit_NeoPixel::gamma32(Adafruit_NeoPixel::ColorHSV(hue + k * (65536 / NUM_KEYS)));
    else if (cfg.mode == L_STATIC)
      c = cfg.color;
    else
      c = cfg.keyColor[k];
    strip.setPixelColor(KEY_LED[k], scaleColor(c, level));
  }
  strip.show();
}

bool parseHex(const char* s, uint32_t& out) {
  if (s[0] != '#') return false;
  char* end;
  uint32_t v = strtoul(s + 1, &end, 16);
  if (end - (s + 1) != 6) return false;
  out = v;
  return true;
}

// ---------------------------------------------------------------------------------------------
// Commands from the host

void copyText(char* dst, const Cmd& c) {
  size_t n = 0;
  while (n + 1 < c.len && n < TEXT_MAX - 1 && c.data[n + 1]) {
    dst[n] = c.data[n + 1];
    n++;
  }
  dst[n] = 0;
  // the app clears a line with a single space
  if (n == 1 && dst[0] == ' ') dst[0] = 0;
}

void handleCommands() {
  while (qTail != qHead) {
    Cmd& c = cmdQueue[qTail];
    char text[TEXT_MAX];
    copyText(text, c);
    hostAt = millis();  // any command means the app is alive
    appQuit = c.data[0] == 'Q';
    switch (c.data[0]) {
      case 'T': {  // clock: seconds since midnight, 24-hour flag
        char* p = text;
        uint32_t secs = strtoul(p, &p, 10);
        if (secs < 86400UL) {
          clockSecs = secs;
          clockAt = millis();
          clockKnown = true;
        }
        if (*p == ',') clock24 = p[1] != '0';
        break;
      }
      case 'D': {
        int m = atoi(text);
        screenMode = m < 0 || m > 2 ? 0 : m;
        break;
      }
      case 'L': {
        int l = atoi(text);
        lightScale = l < 0 ? 0 : l > 100 ? 100 : l;
        break;
      }
      case '1':  // send the current state
        forceReport = true;
        awaitingAck = false;
        break;
      case '2':
        if (strcmp(artist, text)) { strcpy(artist, text); mqArtist.reset(); }
        break;
      case '3':
        if (strcmp(title, text)) { strcpy(title, text); mqTitle.reset(); }
        break;
      case '4':
        strcpy(note, text);
        noteAt = millis();
        noteOn = true;
        break;
      case '5': {
        uint32_t col;
        if (parseHex(text, col)) { cfg.mode = L_STATIC; cfg.color = col; saveSoon(); }
        else if (!strcasecmp(text, "Rainbow")) { cfg.mode = L_RAINBOW; saveSoon(); }
        break;
      }
      case '6': {
        int b = atoi(text);
        cfg.brightness = b < 0 ? 0 : b > 100 ? 100 : b;
        saveSoon();
        break;
      }
      case '7':  // acknowledgement: the host handled our last report
        awaitingAck = false;
        break;
      case 'P': {  // song progress
        char* p = text;
        uint32_t pos = strtoul(p, &p, 10);
        if (*p == ',') p++;
        uint32_t len = strtoul(p, &p, 10);
        if (*p == ',') p++;
        bool playing = *p == '1';
        uint32_t cur = progNow();
        long diff = (long)pos - (long)cur;
        if (playing && progPlaying && len == progLen && diff > -1500 && diff < 1500) {
          // same song, still playing, only network jitter: nudge by at most 40 ms per update
          progPos = cur + (diff > 40 ? 40 : diff < -40 ? -40 : diff);
        } else {  // seek, new song, play/pause: take it as is
          progPos = pos;
          progLen = len;
          progPlaying = playing;
        }
        progAt = millis();
        break;
      }
      case 'S': {  // progress bar style
        int st = atoi(text);
        const char* c = strchr(text, ',');
        cfg.progStyle = st < 0 || st > 4 ? 2 : st;
        if (c) cfg.progAlt = atoi(c + 1) & 0x0F;
        saveSoon();
        break;
      }
      case 'C': {  // knob calibration
        char* p = text;
        long lo = strtol(p, &p, 10);
        if (*p == ',') p++;
        long mid = strtol(p, &p, 10);
        if (*p == ',') p++;
        long hi = strtol(p, &p, 10);
        bool ok = labs(hi - lo) >= 200 && ((lo < mid && mid < hi) || (hi < mid && mid < lo)) &&
                  lo >= 0 && lo <= 4095 && hi >= 0 && hi <= 4095;
        cfg.knobLo = ok ? lo : 0;
        cfg.knobMid = ok ? mid : 0;
        cfg.knobHi = ok ? hi : 0;
        saveSoon();
        forceReport = true;  // send the newly calibrated volume
        break;
      }
      case '8': {  // per-key colours
        const char* p = text;
        for (int k = 0; k < NUM_KEYS && *p; k++) {
          uint32_t col;
          if (parseHex(p, col)) cfg.keyColor[k] = col;
          p = strchr(p, ',');
          if (!p) break;
          p++;
        }
        cfg.mode = L_PERKEY;
        saveSoon();
        break;
      }
    }
    qTail = (qTail + 1) % QSIZE;
  }
}

// ---------------------------------------------------------------------------------------------

void setup() {
  if (!TinyUSBDevice.isInitialized()) TinyUSBDevice.begin(0);
  usb_hid.enableOutEndpoint(true);
  usb_hid.setPollInterval(2);
  usb_hid.setReportDescriptor(desc_hid_report, sizeof(desc_hid_report));
  usb_hid.setStringDescriptor("Spotify Keyboard");
  usb_hid.setReportCallback(get_report_cb, set_report_cb);
  usb_hid.begin();
  if (TinyUSBDevice.mounted()) {
    TinyUSBDevice.detach();
    delay(10);
    TinyUSBDevice.attach();
  }

  for (int i = 0; i < NUM_KEYS; i++) pinMode(KEY_PINS[i], INPUT_PULLDOWN);
  analogReadResolution(12);

  EEPROM.begin(256);
  loadSettings();

  strip.begin();
  strip.show();
  u8g2.setBusClock(400000);
  u8g2.begin();

  // Restart the keyboard by itself if the loop ever stops for 8 s (e.g. a stuck display bus).
  resetByWatchdog = watchdog_enable_caused_reboot();
  rp2040.wdt_begin(8000);
}

void loop() {
#ifdef TINYUSB_NEED_POLLING_TASK
  TinyUSBDevice.task();
#endif
  rp2040.wdt_reset();
  // PC asleep / shut down (USB suspended or no host): lights and screen off.
  // v7: also once the app has been gone for 30 min.
  bool dark = TinyUSBDevice.suspended() || !TinyUSBDevice.mounted() || hostGone();
  static bool wasDark = false;
  if (dark != wasDark) {
    wasDark = dark;
    u8g2.setPowerSave(dark);
  }

  unsigned long t0 = micros();
  handleCommands();
  readKeys();
  readPot();
  maybeSendReport();
  updateLights(dark);
  maybeSave();
  unsigned long t1 = micros();
  if (t1 - t0 > 150) busyUs += t1 - t0;  // a pass that did real work (LED update, command), not just polling
  updateStats();

  static unsigned long lastFrame = 0;
  if (!dark && millis() - lastFrame >= 25) {
    unsigned long f0 = micros();
    lastFrame = millis();
    u8g2.clearBuffer();
    unsigned long now = millis();
    if (noteOn && now - noteAt >= NOTE_MS) noteOn = false;
    if (volumeOn && now - volumeAt >= VOLUME_MS) volumeOn = false;
    if (noteOn && note[0]) {
      drawNote();
    } else if (volumeOn) {
      u8g2.drawRFrame(4, 4, 84, 24, 4);
      u8g2.drawBox(5, 5, 82 * volume / 100, 22);
      char pct[5];
      itoa(volume, pct, 10);
      u8g2.setFont(u8g2_font_helvB18_te);
      u8g2.drawStr(volume == 100 ? 90 : 98, 25, pct);
    } else if (hostLost()) {
      drawLost();
    } else if (screenMode == 1 && clockKnown) {
      drawClock();
    } else if (screenMode != 2) {
      drawTrack();
    }
    u8g2.sendBuffer();
    busyUs += micros() - f0;
  }
}
