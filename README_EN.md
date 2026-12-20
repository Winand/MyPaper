# MyPaperS31

[简体中文](README.md) · English · [MyPaperP4 guide](README_P4.md)

MyPaperS31 is an ESP32-S31 firmware for the **Metalio-E-INK4-Plus**, a 4.7-inch e-paper reader by Wuming Technology (无名科技). It combines an offline library with audio, news, maps, weather, and optional cellular services. An independent Game Boy emulator runs in a separate firmware slot.

## Install the prebuilt firmware

[Download the offline flashing kit](https://github.com/mzhBIT/MyPaperS31/releases/latest/download/MyPaperS31-offline.zip) · [System BIN](https://github.com/mzhBIT/MyPaperS31/releases/latest/download/MyPaperS31.bin) · [SHA-256 checksums](https://github.com/mzhBIT/MyPaperS31/releases/latest/download/SHA256SUMS.txt)

Legacy build 2026.12.19 · [MyPaperS31-offline.zip](https://github.com/mzhBIT/MyPaperS31/raw/811d56bd3caea4a63b5a43d8ae5bc02fca94b526/firmware-release/MyPaperS31-offline.zip) · [MyPaperS31-sdcard.zip](https://github.com/mzhBIT/MyPaperS31/raw/811d56bd3caea4a63b5a43d8ae5bc02fca94b526/firmware-release/MyPaperS31-sdcard.zip)

1. Back up important data. Confirm the device is an S31 with 16 MiB of flash.
2. Extract the complete ZIP. Open `Firmware Flasher - 刷机工具.html` in desktop Chrome or Edge. The tool works offline without ESP-IDF.
3. Connect the reader with a USB data cable, close any serial monitor and select the device port in the browser.
4. Choose first installation for a new device. With the matching dual-firmware partition table, choose the main system update to keep the emulator, or the emulator update to replace only that slot.

[Download the SD card starter kit](https://github.com/mzhBIT/MyPaperS31/releases/latest/download/MyPaperS31-sdcard.zip) · [Browse the included files](sdcard/)

Extract the starter kit to the root of the SD card. The hidden `.reader` folder and `fonts` should sit side by side. The kit includes the Pinyin dictionary, Chinese conversion tables, extended calendar, font and Bluetooth module firmware. Back up an existing card before merging files. Use `BH1098-dongle-ota.bin` only for the Bluetooth module. Never flash it as the S31 system image.
5. After the device restarts, select English under **设置 → 系统与更新 → 语言**. The interface supports Simplified Chinese, Traditional Chinese, English and Russian. You can choose which Chinese, English and Russian keyboards to enable and set a default input language.

The main BIN alone is insufficient for a first installation. See the [release guide](docs/FIRMWARE_RELEASE.md) for package contents and rebuild instructions.

## Set up the SD card

FAT32 is recommended. These paths start at the card root. The firmware adds the `/sdcard` prefix in logs.

| Path | Contents |
| --- | --- |
| `/books/` | Books, documents and comics |
| `/fonts/` | TTF, OTF or EDCBook BIN fonts |
| `/images/` | JPG, PNG or BMP images and wallpapers |
| `/music/` | Music and optional matching LRC files |
| `/map/` | Offline map packs and `catalog.mpc` |
| `/roms/` | Game Boy ROMs and saves |
| `/rss.txt` | Optional local feeds, one `Name|URL` pair per line |
| `/.reader/` | Reading progress, covers and application caches |
| `/.reader/calendar/calendar.bin` | Optional [calendar data for 1900–2100](sdcard/.reader/calendar/calendar.bin) |

Open a book in Files to start reading. Use the bookshelf or recent books to resume. The bundled UI font covers interface labels. Install a font with the characters needed for your books, file names and lyrics. System and reading font sizes are independent.

## Reading and library

- Read TXT, Markdown, EPUB, FB2, DOCX and DRM-free MOBI, PRC, AZW and AZW3 books. DOCX content reflows to fit the display. ZIP and CBZ comics support nested folders and natural filename ordering, with one JPG, PNG or BMP image per page.
- Adjust margins, spacing, indentation, page headers, backgrounds and illustrations. Horizontal and vertical layouts, ruby, footnotes, alignment, bold and italic depend on the source markup. [Chinese script conversion](docs/CHINESE_SCRIPT_CONVERSION_DESIGN.md) requires additional dictionary files.
- FB2 indexing scans the file in chunks. The reader splits long chapters internally while retaining the original table of contents. A saved position inside a long chapter may shift slightly on first use after upgrading.
- Horizontal text supports automatic hyphenation in English, Russian, German, French, Spanish, Italian, Portuguese, Ukrainian, Polish, Swedish and Finnish. All 11 dictionaries reside in flash. No separate download is needed.
- EPUB, FB2, MOBI/AZW and DOCX can supply a language tag. Without a supported tag, Latin text defaults to English patterns. Cyrillic text uses Russian or Ukrainian patterns based on the paragraph. Mixed or untagged text can produce incorrect breaks.
- Select text to copy or translate. The news reader also supports full-article translation with translated-only and stacked bilingual views.
- The book menu includes Contents, Layout, Appearance and More. Under Appearance, choose a background or cover, customize the header and underline style, shade and width, or use Key remapping to assign page and chapter actions to the touch and volume keys.
- Drag the progress bar under Contents and release it to select a position. Close the menu to jump there. Vertical pagination releases processed paragraphs as it goes, and Chinese script conversion stores only changes in byte offsets to reduce peak memory use in long chapters.
- Auto page turning supports intervals of 5–300 seconds. The reader preloads layout, glyphs and images for the next page. Progress and reading time are saved when leaving a book.
- The bookshelf uses cached 4-bit grayscale covers. It uses `epd_hd` for display, `epd_quality` for the first page opened from the shelf and `epd_text` by default for reading.

## File browser

The card root shows used and total space above a usage bar. Long paths fit on one line by shortening the middle folders. The switch to the left of the sort button reveals hidden files and resets to off each time you open the file browser.

Long-press a regular file to rename or delete it, or choose an image as a reading background or standby wallpaper. System folders such as `.reader` and their contents are browse-only and have no action menu.

## Standby and controls

Double-tap an empty area of the home screen grid to enter standby. The front light switch in Control Center preserves your brightness setting when you turn the light off. Choose separate standby and shutdown wallpapers under **Settings → Display & brightness**.

Press the power key briefly to sleep or wake the reader. Hold it to shut down. The front light turns off during standby. Swiping down from the top opens [Control Center](docs/CONTROL_CENTER.md) with WLAN and Bluetooth connections, airplane mode, mobile data, screen lock, shutdown, brightness, color temperature, volume, charging status and free PSRAM/SRAM.

Under **Display & brightness → Standby style**, configure wallpaper, time and date separately for **General standby** and **Reading standby**. Both inherit the previous settings on upgrade. Reading standby applies to local books and RSS articles. Chinese interfaces include the lunar date. Other languages show the Gregorian date and weekday.

When the book's embedded cover is selected, the reader scales the complete image proportionally and centers it on white below the clock and date. Turn both off to use the entire display. Missing covers fall back to a custom reading image, then the system wallpaper. These custom images use a centered crop. With all three switches off, the current page stays visible unless notifications or media controls need to appear.

When waking from general or reading standby with a saved screen image, the device completes a white `epd_quality` refresh before restoring the previous page with a second quality refresh. Without a snapshot it skips both.

## Apps and connectivity

| App | Features and setup |
| --- | --- |
| Files and Transfer | Manage SD files, rename items and set wallpapers. Use the browser address shown on screen over WLAN or the device hotspot. USB mass storage gives the computer exclusive access to the card. Eject it safely before leaving USB mode. |
| Music and Radio | MP3, FLAC, WAV, M4A, AAC, Ogg Vorbis, Opus, embedded artwork and lyrics, external LRC, HLS and MP3 radio. The apps remember the last track or station when available. |
| Audio and Recorder | Built-in speaker, BH1098G Bluetooth audio and UAC 1.0/2.0 digital USB-C headphones. Record, play, pause, seek, skip three seconds and save transcripts using a configured speech model. |
| News | Local RSS subscriptions or a self-hosted NAS service. Browse categories, filter sources and cache images. Tap + to add a feed or hold a local feed to edit or delete it. See [feed management](docs/RSS_FEED_MANAGEMENT.md). |
| Bing Pics | Browse wallpapers in portrait or landscape and save images to `/images/`. |
| RedNote | Two-column feed, articles and full-screen galleries. Configure the HTTPS address and device token for your [self-hosted reader service](docs/XHS_READER_SERVER_DESIGN.md) under Apps. |
| AI | Configure DeepSeek, Tencent Cloud or Alibaba Cloud credentials and models in AI settings. Translation and speech recognition have separate model choices. |
| Weather | Select [QWeather](docs/QWEATHER.md) or Amap and configure the corresponding credentials. Forecast coverage varies by provider. Cached forecasts survive restarts. |
| Maps | Amap search and routing require network access and an API key. Hybrid maps use [offline packs](docs/OFFLINE_MAP_PACK.md) through zoom 16 and online maps at zoom 17–19. |
| Clock and Calendar | Alarms with selectable sounds, countdown timer and Pomodoro sessions. Calendar includes holidays, Chinese lunar and almanac information, available forecasts and built-in data for 2020–2040. |
| Phone and SMS | On equipped devices, use a compatible SIM for calls, contacts, call history, hands-free recording and messaging. SMS sending depends on modem firmware. |
| Camera | Detected GC2145 modules enable a low-rate preview and JPEG capture to `/images/camera/`. |
| Calculator | Standard and scientific modes, degree/radian selection and history. |

WLAN and mobile data are mutually exclusive. On devices with an NT26 modem, switching to Wi-Fi keeps cellular voice and SMS available when supported by the SIM and carrier. See [cellular configuration](docs/S31_CELLULAR_DATA.md) and [optional hardware](docs/S31_CAMERA.md). USB-C audio requires a digital DAC. USB mass storage and headphones share the port with USB Serial/JTAG, so serial logs are unavailable while either function owns the port.

## Hardware

| Component | S31 configuration |
| --- | --- |
| Processor and SDK | ESP32-S31 with native Wi-Fi, ESP-IDF 6.1, target `esp32s31` |
| Memory | 16 MiB DIO flash at 80 MHz and 16 MiB octal PSRAM configured at 250 MHz |
| Display and touch | 1216 × 684 e-paper panel, normally 684 × 1216 in portrait, FT6336U touch |
| Storage | 4-bit SDMMC |
| Audio and lighting | BH1098G over UART and I²S, dual-channel adjustable front light |
| Power and clock | PCF8563 RTC, BQ27220 battery gauge, CX25601N charger |
| Optional modules | NT26 UART Ethernet modem with internal or external SIM, GC2145 camera |

Check [board pin assignments](main/boards/MyPaperS31/Pins.h), power control and memory timing before using another hardware revision. The display driver uses a customized M5GFX implementation.

## Build from source

Install and activate ESP-IDF 6.1. On Windows, run these commands in PowerShell. Replace COM5 with the actual serial port.

```powershell
git clone https://github.com/mzhBIT/MyPaperS31.git
cd MyPaperS31
python scripts/prepare-s31-deps.py
./scripts/build-board.ps1 -Board MyPaperS31 -Action build
./scripts/build-board.ps1 -Board MyPaperS31 -Action flash -Port COM5
./scripts/build-board.ps1 -Board MyPaperS31 -Action monitor -Port COM5
```

The default build writes `build-s31/MyPaperS31.bin`. Use `-Profile Debug` or `-Profile Release` for separate build directories. Flashing defaults to 921600 baud. Add `-Baud 460800` if the connection is unstable. The monitor uses 115200 baud. Press Ctrl+] to exit.

On Linux or macOS run `bash scripts/build-s31.sh`. It prepares dependencies automatically and uses the active IDF environment or `~/.espressif/tools/activate_idf_v6.1.sh`. Set `IDF_S31_ACTIVATE` for another location. Existing sdkconfig values take precedence over modified defaults.

### Optional Game Boy firmware

Flash the main system with its dual-firmware partition table first. Then build and install the emulator.

```powershell
./scripts/build-emulator.ps1 -Action build
./scripts/build-emulator.ps1 -Action flash -Port COM5
```

The installer checks the board partition table and writes only the emulator slot. Launch it under **Settings → Lab → Emulator**. The S31 reboots into a dedicated display and audio implementation. Use the pause menu to save and restart into the main system. Standard GB and DMG-compatible GBC games are supported. Color-only GBC and GBA games are unsupported. See the [emulator guide](docs/DUAL_FIRMWARE_EMULATOR.md) and [vendor notices](firmware/emulator/vendor/NOTICE.md).

### Flash layout

| Partition | Offset | Capacity |
| --- | --- | --- |
| NVS | `0x9000` | 24 KiB |
| PHY | `0xF000` | 4 KiB |
| Main system | `0x10000` | 8 MiB |
| Emulator | `0x810000` | 4 MiB |
| Boot selection | `0xC10000` | 8 KiB |

The two application slots hold different images. Check each image against its own [partition](configs/mypapers31/partitions.csv). The main image can exceed 4 MiB while still fitting the factory slot.

## Development and limitations

- See the [application overview](docs/S31_FULL_APPLICATION.md), [source guide](main/README.md), [display pipeline](docs/EPD_2D_WAVEFORM_ENGINE.md), [USB audio](docs/S31_USB_AUDIO.md) and [system font guide](docs/SYSTEM_FONT.md). Most project documents are in Chinese.
- After adding UI strings, run `python tools/subset_system_font.py --check`. Regenerate the font subset if glyphs are missing. Keep third-party notices with redistributed assets.
- DRM, KFX, Print Replica, legacy DOC, CBR, encrypted ZIP and ZIP64 are unsupported. Large documents or images may exhaust memory. Fast refresh modes can leave ghosting. External services and radio streams may change or go offline.
- For bug reports include the commit, board revision, IDF version, logs and reproduction steps. Remove credentials and personal data from logs before sharing.
