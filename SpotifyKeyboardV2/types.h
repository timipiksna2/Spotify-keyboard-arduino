// Types used by function signatures in SpotifyKeyboardV2.ino. They live in a header because the
// Arduino builder generates function prototypes above everything declared in the .ino itself.
#pragma once
#include <Arduino.h>

struct FontPair {
  const uint8_t* main;      // Latin-1 + Latin Extended-A (č š ž ć đ ...)
  const uint8_t* fallback;  // ASCII + Cyrillic
};

struct Marquee {
  int16_t offset = 0;
  unsigned long holdAt = 0;  // pause at the start for 1.5 s from here (elapsed time: safe when millis() wraps)
  unsigned long lastStep = 0;
  void reset() {
    offset = 0;
    holdAt = millis();
  }
};

// Saved in flash (EEPROM emulation). New fields go at the END so older saved data still loads.
struct Settings {
  uint32_t magic;
  uint8_t mode;
  uint8_t brightness;  // 0..100
  uint32_t color;
  uint32_t keyColor[6];
  int16_t knobLo, knobMid, knobHi;  // raw 12-bit knob readings: fully down, middle, fully up (0,0,0 = default)
  uint8_t progStyle;  // v4: 0 off, 1 hairline, 2 framed bar, 3 times + bar, 4 dotted track
  uint8_t progAlt;    // bit0 alternate with artist; v5: bit1 hide elapsed, bit2 hide remaining, bit3 whole duration
};
extern Settings cfg;

#define CMD_SIZE 64
struct Cmd {
  uint8_t len;
  uint8_t data[CMD_SIZE];
};
