# Annie Audio

Battery-powered MP3 audiobook player built on a Waveshare ESP32-C6-LCD-1.47, with a PCM5102 I2S DAC, an LM386 speaker amplifier, four buttons, a volume knob and books loaded from a TF card or over Wi-Fi.

TODO: photo, `![Annie Audio](docs/photo.jpg)`

## How it works

```
TF card (/books/<book>/*.mp3) --SPI--> ESP32-C6 (libhelix MP3 decode, volume, limiter)
    --I2S--> PCM5102 DAC --L+R mixed via R3/R4--> LM386 --> speaker
```

- The LCD and the TF card share one SPI bus on the module (MOSI 6, SCLK 7, MISO 5).
- MP3 frames are decoded with libhelix. Each frame gets the knob volume and a peak limiter, then goes to I2S at the file's own sample rate. Mono files are duplicated to both channels.
- The playback position is saved to the card, so each book resumes where it stopped.
- Books are added by copying folders to the card, or through a web page served by the player.

| Path | Purpose |
|---|---|
| `AnnieAudio.ino` | Main sketch: pins, settings, buttons, ADC, I2S, display helpers, mode dispatch |
| `audiobook.ino` | Book list, MP3 player, resume files |
| `hardware_test.ino` | Hidden hardware test: buttons, knob, battery, sine tone |
| `wifi_transfer.ino` | Wi-Fi mode: web server for uploading and deleting books |
| `wifi_page.h` | The upload web page (HTML/JS, served from flash) |
| `arduino_secrets.example.h` | Template for `arduino_secrets.h` (Wi-Fi names and passwords, not committed) |

The `.ino` files are one sketch. The Arduino IDE opens them as tabs of `AnnieAudio.ino`. The folder must be named `AnnieAudio`, case included (the Arduino IDE requires the folder to match the main `.ino`), so clone with `git clone <repo-url> AnnieAudio`.

## Hardware

### Parts list

| Ref | Part | Qty | Notes |
|---|---|---|---|
| U1 | Waveshare ESP32-C6-LCD-1.47 | 1 | ST7789 172 x 320 LCD and TF slot on board. 4 MB flash. |
| U2 | PCM5102A I2S DAC | 1 | TODO: breakout module or bare chip |
| | LM386 amplifier | 1 | Gain set with R5 = 470 ohm |
| R1, R2 | 200 kohm, 100 kohm | 1 each | Battery divider to IO2 (ratio 3.0) |
| R3, R4 | TODO: value | 1 each | Mix DAC L and R into the mono amplifier input |
| R5 | 470 ohm | 1 | LM386 gain |
| J1 | Potentiometer | 1 | Volume. Wiper to IO1, ends to 3.3 V and GND. TODO: value, taper. |
| SW2-SW5 | Momentary push button | 4 | Active low, internal pull-ups |
| | Speaker | 1 | TODO: impedance, power |
| | 4 x AA NiMH holder | 1 | 4.0 V counts as empty (`VBAT_LOW`) |
| | microSD card, 32 GB or smaller | 1 | FAT32. See TF card notes below. |

TODO: PCB files, netlist (`annie-audio-netlist.md`) and enclosure files are not in this repository yet.

### Wiring

| Function | ESP32-C6 pin | Connects to |
|---|---|---|
| PLAY button | GPIO17 (RXD) | SW2 to GND |
| NEXT button | GPIO3 | SW3 to GND |
| PREV button | GPIO0 | SW4 to GND |
| MENU button | GPIO23 | SW5 to GND |
| Volume | GPIO1 | J1 wiper (0-3.3 V) |
| Battery sense | GPIO2 | R1/R2 divider midpoint |
| I2S BCK | GPIO18 | U2 BCK |
| I2S WS | GPIO19 | U2 LRCK / WSEL |
| I2S data | GPIO20 | U2 DIN |

These pins are fixed on the module and need no wiring: LCD CS 14, DC 15, RST 21, BL 22, TF card CS 4, SPI MOSI 6, SCLK 7, MISO 5.

PCM5102A: with no master clock, tie SCK to GND so the DAC uses its internal PLL. XSMT goes high (unmuted), FMT low (I2S). TODO: confirm against the netlist.

Because GPIO17 (RXD) is a button, Serial must run over native USB (`USB CDC On Boot: Enabled`).

## Software setup

On your computer, in Arduino IDE 2.x:

1. Install the board package: Boards Manager > `esp32` by Espressif Systems, 3.0.0 or newer.
2. Install `Adafruit ST7735 and ST7789 Library` 1.10.0 or newer from the Library Manager (it also installs Adafruit GFX and BusIO). Older versions use the wrong column offset for 172 x 320.
3. Install `arduino-libhelix`. It is not in the Library Manager: download the ZIP from https://github.com/pschatzmann/arduino-libhelix and add it with Sketch > Include Library > Add .ZIP Library.
4. Copy `arduino_secrets.example.h` to `arduino_secrets.h` and set at least `SECRET_AP_PASSWORD` (see Configuration). Without it the build uses the template's values and prints a warning.
5. Open `AnnieAudio.ino` and set the Tools menu:

   | Setting | Value |
   |---|---|
   | Board | `ESP32C6 Dev Module` |
   | USB CDC On Boot | `Enabled` (required, compile fails otherwise) |
   | Partition Scheme | `Huge APP (3MB No OTA/1MB SPIFFS)` (the default 1.2 MB app space is too small with Wi-Fi) |

6. Upload. The Serial Monitor runs at 115200 baud. With a working card, opening the book list prints `TF card: SDHC/SDXC, <size> MB, SPI 20000000 Hz`.

## TF card

- Format: FAT32. exFAT is not supported. Cards over 32 GB come as exFAT; reformat them with `format <X>: /FS:FAT32` or guiformat.
- SPI mode: the board only talks to the card over SPI. Some cards, notably one 128 GB SDXC card during development, never answer in SPI mode. Check the Serial output when trying a new card.
- Capacity: 64 kbps MP3 takes about 30 MB per hour, so 32 GB holds about 1,000 hours.

Layout:

```
/wifi.txt                         optional, see Configuration
/books/<Book name>/<files>.mp3    one folder per book
/books/<Book name>/_resume.txt    written by the player
/books/_last.txt                  written by the player
```

- Files in a book play in natural name order (`2` before `10`). Hidden `._*` files are ignored.
- The folder name is shown as the title. The screen fits 25 characters, ASCII only.
- Supported format: MP3 only. To convert other formats, such as `.m4b`, for speech:

```
ffmpeg -i "<book>.m4b" -vn -ac 1 -b:a 64k "<book>.mp3"
```

## Configuration

### `arduino_secrets.h` (sketch folder, built into the firmware)

Arduino convention for credentials. Listed in `.gitignore`; copy it from `arduino_secrets.example.h`.

| Setting | Required | What it is | Example |
|---|---|---|---|
| `SECRET_HOME_SSID` | No | Home network, used when the card has no `wifi.txt`. `""` = none. | `"MyNetwork"` |
| `SECRET_HOME_PASSWORD` | No | Its password | `"<password>"` |
| `SECRET_AP_SSID` | Yes | Name of the player's own network | `"AnnieAudio"` |
| `SECRET_AP_PASSWORD` | Yes | Its password, 8 characters or more (checked at compile time) | `"<password>"` |
| `SECRET_MDNS_NAME` | Yes | Host name on the home network: `http://<name>.local` | `"annie"` |

### `wifi.txt` (TF card root, optional)

Overrides `SECRET_HOME_SSID` / `SECRET_HOME_PASSWORD`, so the home network can change without re-flashing.

```
<network name>
<password>
```

| Case | Result |
|---|---|
| Home network known (`wifi.txt`, else `arduino_secrets.h`) and joined within 15 s | Page at `http://<SECRET_MDNS_NAME>.local`, with the IP address also shown on screen. |
| No home network, or the connection fails | Own access point `SECRET_AP_SSID`. Page at `http://192.168.4.1`. |

The upload page has no login of its own: it is reachable only while the player is on the Add Books screen.

### Constants

| Constant | File | Default | Effect |
|---|---|---|---|
| `BOOK_MAX_GAIN` | `audiobook.ino` | `2.0` | Digital gain at full knob. Higher is louder, with more limiting. |
| `BOOK_LIMIT` | `audiobook.ino` | `0.30` | Output ceiling as a fraction of DAC full scale. The LM386 (R5 = 470 ohm) clips above about 0.30. |
| `SKIP_SECONDS` | `audiobook.ino` | `30` | NEXT/PREV tap skip |
| `RESUME_REWIND_SECONDS` | `audiobook.ino` | `3` | Replay on resume |
| `SAVE_EVERY_MS` | `audiobook.ino` | `60000` | Position save interval while playing |
| `SCREEN_SLEEP_MS` | `AnnieAudio.ino` | `30000` | Backlight timeout. `0` = never. |
| `VOLUME_WAKE_STEP` | `AnnieAudio.ino` | `0.04` | Knob change that counts as activity. Raise it if the screen wakes by itself. |
| `SECRET_PRESSES`, `SECRET_WINDOW_MS` | `AnnieAudio.ino` | `5`, `15000` | Hidden hardware test entry |
| `TONE_MAX_VOLUME` | `hardware_test.ino` | `1.00` | Test tone ceiling. Full scale is for circuit testing only. |
| `VBAT_LOW` | `AnnieAudio.ino` | `4.0` | Battery voltage shown in red |

## Operation

| Screen | Control | Action |
|---|---|---|
| Book list (shown at power-on) | NEXT / PREV | Move the selection |
| | PLAY | Open the book |
| | hold MENU | Add books over Wi-Fi |
| Player | PLAY | Pause / resume |
| | NEXT / PREV | Skip +30 s / -30 s |
| | hold NEXT | Next chapter |
| | hold PREV | Restart the chapter, or the previous chapter if within the first 10 s |
| | MENU | Save the position and go back to the list |
| Wi-Fi | MENU | Stop Wi-Fi and go back to the list |
| Hardware test | PLAY | Test tone on / off |
| | NEXT / PREV | Tone pitch up / down (C4 to C6) |
| | MENU | Print a status report to Serial (pot mV, battery, button states) |
| | hold MENU | Leave the test (back to the list) |
| Any | Volume knob | Volume |

- The backlight turns off after 30 s idle, except on the Wi-Fi screen. Audio keeps playing. A button press or a knob change wakes it, and the press that wakes it is ignored.
- Hidden hardware test: press MENU 5 times within 15 s of power-on. It works with no card inserted.
- Upload page: give the book a name, choose MP3 files or a folder, then upload. The page can also add files to an existing book and delete books. Interrupted uploads are removed.

## Troubleshooting

| Symptom | Check |
|---|---|
| "No TF card found" | Serial shows `TF card: no response at <n> Hz` for 20, 10, 4 and 1 MHz: the card does not support SPI mode. Use another card, 32 GB or smaller. |
| "Can't read the card" | The card is not FAT32. |
| Compile error at `mp3DataCallback` | Older arduino-libhelix with no `void *ref` callback argument. Update the library, or remove that argument. |
| "Sketch too big" | Partition Scheme is not `Huge APP`. |
| Distortion at high volume | Lower `BOOK_LIMIT`. |
| Pumping or squashed sound | Lower `BOOK_MAX_GAIN`. |
| `annie.local` does not open | Use the IP address shown on the screen. Some Android versions do not resolve mDNS. |
