# Spotify Keyboard: hardware and USB HID protocol

Source: `Spotify-keyboard-arduino-main/SpotifyKeyboard.ino`. Checked against the real device on 2026-11-28 with `tools/kbd-test.ps1`.

## Hardware
- MCU: Seeed XIAO RP2040 (pin names D1…D10, A0), Adafruit TinyUSB stack.
- USB: VID `0x239A`, PID `0xCAFE`, composite: CDC serial (COM port, unused) + vendor HID on interface `MI_02`, product string "Spotify Keyboard".
- Display: SSD1306 128×32 over I²C (U8g2).
- Inputs: 6 buttons (active high, `INPUT_PULLDOWN`, read via `CHANGE` interrupts) and 1 potentiometer for volume.
- **No LED code in this firmware.** The PC app's LED commands (`'5'` mode/colour, `'6'` brightness) are ignored.

| Pin | Function | Input report byte |
|---|---|---|
| D1 | Like | 0 |
| D2 | Recommend / multifunction | 1 |
| D3 | Playlist | 2 |
| D10 | Previous | 3 |
| D9 | Pause | 4 |
| D8 | Next | 5 |
| A0 | Volume pot | 6 |

## Host → keyboard (output report, 64 bytes + report ID 0)
First payload byte is an ASCII command, the rest is a UTF-8 string (zero padded).

| Cmd | Action |
|---|---|
| `'1'` | Request: keyboard replies at once with an input report (used on connect to get the volume) |
| `'2'` | Set artist line (font helvB10, scrolls if wider than 128 px) |
| `'3'` | Set song title line (font helvB14, scrolls) |
| `'4'` | Notification: centred, word-wrapped over 2 lines, shown for 2.5 s |
| `'5'` | Lights: `Rainbow` or a colour like `#1DB954` (newer firmware only) |
| `'6'` | Light brightness `0`–`100` as text (newer firmware only) |
| `'7'` | **Acknowledgement** `request finnished` (sic). Send it after every input report. The keyboard's actual firmware sends one report and then waits for this before it sends the next. Without it, the buttons go dead after the first press. |

| `'8'` | **Firmware v2 only:** per-key colours, `#RRGGBB,#RRGGBB,…` in key order (like, multi, playlist, prev, pause, next) |

| `'P'` | **Firmware v4:** song progress `pos_ms,len_ms,playing` (1/0). The keyboard keeps counting while playing; the app corrects it on every poll. |
| `'S'` | **Firmware v4:** progress bar style `style,flags`: 0 off, 1 hairline, 2 framed bar, 3 times + bar, 4 dotted track. Flags: bit0 = times layout alternates with the artist; v5: bit1 hide elapsed, bit2 hide right-hand time, bit3 right-hand time = whole length instead of -remaining. Stored on the keyboard. |
| `'C'` | **Firmware v3:** knob calibration `lo,mid,hi`, raw 12-bit readings at fully down / middle / fully up (`0,0,0` = default). Stored on the keyboard. |

Firmware v7: `'T'` clock `secs,h24` (seconds since local midnight, 1 = 24-hour), also the app's heartbeat (sent every 10 s); `'D'` screen `0` song / `1` clock / `2` off (pop-ups still show); `'L'` light level `0`–`100` % on top of the brightness, not saved, faded in ~1 s; `'Q'` the app is closing. With no command for 25 s the keyboard shows the clock (or "Spotify Keyboard") + "App not running" and dims the lights to 25 %; after 30 min it switches screen and lights off. Hardware watchdog (8 s). Input byte 25 = 1 when the last restart came from the watchdog.

Firmware v6: input bytes 12–24 carry **usage statistics**: 12 = busy % of the last second (time spent on commands, lights and drawing), 13–14 = free heap KB, 15–16 = total heap KB, 17 = chip temperature °C (signed), 18–21 = uptime in seconds, 22–23 = main-loop passes per second / 1000, 24 = CPU clock MHz (all little endian). Send `'1'` to get a fresh report.

Firmware v3: input byte 6 is the *calibrated* volume, and **bytes 10–11 = raw 12-bit knob reading** (little endian). Settings are written to flash only when they differ from what is stored.

Firmware v2 (`firmware/SpotifyKeyboardV2`) also fills **input report byte 8 = firmware version** (0 on the original firmware) and **byte 9 = number of key LEDs**. The app uses byte 8 to decide whether to send `'8'` and whether Cyrillic can go to the display unconverted. LEDs: 6 × WS2812-type (GRB) on **D7**.

> The firmware on the keyboard is **newer than `SpotifyKeyboard.ino` in this folder**: it supports `'5'`/`'6'`/`'7'`. The protocol details above come from the original app's source, `FlowPlaylist-driverCode-master/hid_control.py`.

## Keyboard → host (input report, 64 bytes)
| Byte | Meaning |
|---|---|
| 0–5 | Button levels (1 = held, 0 = released) in the order above. A report is sent on every press **and** release. |
| 6 | Volume 0–100 (pot inverted, low-pass filtered, sampled every 20 ms) |
| 7 | 1 = volume changed since the last sample, else 0 |
| 8–63 | Unused (0) |

When the volume changes, the display shows a volume bar for 1 s instead of the song.

## Firmware bugs and quirks
- `pinMode(volume, INPUT)` uses the variable `volume` (0) rather than `volume_pot`, so it configures pin 0 instead of A0. It's harmless because `analogRead` works anyway.
- In the send condition (line ~291), operator precedence means the 50 ms cooldown only applies to the Like button. The other buttons and the volume flag skip it. There is no real debouncing, so presses can bounce.
- `states[]` is written from interrupts but isn't declared `volatile`.
- The volume flag (byte 7) toggles, so a report is also sent when the knob *stops* moving.
- The millis-overflow "fix" (resetting timers when `millis() <= 300`) does nothing useful; plain unsigned subtraction already handles wraparound.
- The notification word-wrap is broken. When the text is wider than the screen, line 1 gets only the first word and line 2 gets all the rest, which can overflow. Keep notifications to about 14 characters, or one short word followed by about 14 characters.
- 64-byte `char` buffers plus `strcpy` are fine for 63-byte payloads but have no bounds check.
