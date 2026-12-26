// LED probe for the Spotify Keyboard (Seeed XIAO RP2040).
// Temporary firmware: finds the LED data pin, the chain order and the colour order.
// Board: rp2040:rp2040:seeed_xiao_rp2040
//
// Part A: all LEDs white, first driven from D6, then from D7 ("PIN D6" / "PIN D7" on screen).
//         -> tells which pin the LEDs are on.
// Part B: one LED at a time (index 0..7), each shown RED, then GREEN, then BLUE.
//         Both pins get the same data, so it works whichever pin is right.
//         -> tells which key is LED 0, 1, 2... and whether the colours match.
// The bottom line of the screen shows the last button pressed (D1, D2, ...), as a wiring check.

#include <Adafruit_NeoPixel.h>
#include <U8g2lib.h>
#include <Wire.h>

#define MAX_LEDS 8          // more than the 5 we can see, to catch a hidden one
#define BRIGHT 60           // 0..255, keep it gentle

Adafruit_NeoPixel stripD6(MAX_LEDS, D6, NEO_GRB + NEO_KHZ800);
Adafruit_NeoPixel stripD7(MAX_LEDS, D7, NEO_GRB + NEO_KHZ800);
U8G2_SSD1306_128X32_UNIVISION_F_HW_I2C u8g2(U8G2_R0);

const uint8_t buttonPins[6] = {D1, D2, D3, D10, D9, D8};
const char* buttonNames[6] = {"D1 like", "D2 multi", "D3 playlist", "D10 prev", "D9 pause", "D8 next"};
const char* lastButton = "-";

void show(const char* line1, const char* line2) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_helvB12_te);
  u8g2.drawStr(0, 14, line1);
  u8g2.setFont(u8g2_font_6x10_tf);
  u8g2.drawStr(0, 31, line2);
  u8g2.sendBuffer();
}

// Wait ms milliseconds while watching the buttons.
void waitWatching(unsigned long ms, const char* line1) {
  unsigned long start = millis();
  while (millis() - start < ms) {
    for (int i = 0; i < 6; i++) {
      if (digitalRead(buttonPins[i]) == HIGH) lastButton = buttonNames[i];
    }
    char line2[32];
    snprintf(line2, sizeof line2, "btn: %s", lastButton);
    show(line1, line2);
    delay(30);
  }
}

void fill(Adafruit_NeoPixel& s, uint32_t c) {
  for (int i = 0; i < MAX_LEDS; i++) s.setPixelColor(i, c);
  s.show();
}

void allOff() {
  fill(stripD6, 0);
  fill(stripD7, 0);
}

void setup() {
  for (int i = 0; i < 6; i++) pinMode(buttonPins[i], INPUT_PULLDOWN);
  u8g2.begin();
  stripD6.begin();
  stripD7.begin();
  stripD6.setBrightness(BRIGHT);
  stripD7.setBrightness(BRIGHT);
  allOff();
}

void loop() {
  char line[32];

  // Part A: which pin?
  allOff();
  fill(stripD6, stripD6.Color(255, 255, 255));
  waitWatching(4000, "PIN D6 (white)");
  allOff();
  fill(stripD7, stripD7.Color(255, 255, 255));
  waitWatching(4000, "PIN D7 (white)");
  allOff();
  waitWatching(1000, "next: one by one");

  // Part B: which LED is which key, and are the colours right?
  const uint32_t colors[3] = {Adafruit_NeoPixel::Color(255, 0, 0), Adafruit_NeoPixel::Color(0, 255, 0),
                              Adafruit_NeoPixel::Color(0, 0, 255)};
  const char* colorNames[3] = {"RED", "GREEN", "BLUE"};
  for (int led = 0; led < MAX_LEDS; led++) {
    for (int c = 0; c < 3; c++) {
      allOff();
      stripD6.setPixelColor(led, colors[c]);
      stripD7.setPixelColor(led, colors[c]);
      stripD6.show();
      stripD7.show();
      snprintf(line, sizeof line, "LED %d  %s", led, colorNames[c]);
      waitWatching(1200, line);
    }
  }
  allOff();
  waitWatching(2000, "again from start");
}
