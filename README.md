# Spotify keyboard firmware

A fork of [KnedlOF/Spotify-keyboard-arduino](https://github.com/KnedlOF/Spotify-keyboard-arduino) with new firmware.

| Path | What it is |
|---|---|
| [SpotifyKeyboard.ino](SpotifyKeyboard.ino) | The original firmware, unchanged |
| [SpotifyKeyboardV2/](SpotifyKeyboardV2/) | The new firmware (v7) |
| [led_probe/](led_probe/) | A test sketch that finds the LED pin and order |
| [PROTOCOL.md](PROTOCOL.md) | The USB messages between the PC and the keyboard |

## New in v7
- A colour for each key, saved light settings, and dimming while resting
- Song progress bar in several styles, hours for long podcasts, scrolling titles
- Cyrillic and accented letters
- Debounced keys and knob calibration
- A clock while nothing plays, and an "App not running" screen
- Lights and screen off when the PC sleeps, and a watchdog that restarts a stuck keyboard

## Hardware
Seeed XIAO RP2040, 6 keys, a potentiometer, an SSD1306 128x32 OLED and 6 WS2812-type LEDs on D7.

## Build and flash
Needs the `rp2040` core by Earle Philhower and the libraries Adafruit TinyUSB, Adafruit NeoPixel and U8g2.

```
arduino-cli compile --fqbn rp2040:rp2040:seeed_xiao_rp2040:usbstack=tinyusb --output-dir build SpotifyKeyboardV2
```

Hold **B**, tap **R** and release **B** on the board, then copy `build/SpotifyKeyboardV2.ino.uf2` to the **RPI-RP2** drive.
**Back up your current firmware first**, for example with `picotool save -a backup.bin`.

The matching PC app is in the [FlowPlaylist-driverCode fork](https://github.com/timipiksna2/FlowPlaylist-driverCode).

MIT licence, see [LICENSE](LICENSE).
