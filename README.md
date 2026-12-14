[README_ESP32_Audio_Player.md](https://github.com/user-attachments/files/36306873/README_ESP32_Audio_Player.2.md)
# ESP32-S3 Flash-Based WAV Audio Player

A standalone digital audio player built with the **ESP32-S3**, **ESP-IDF v6.1**, and **FreeRTOS**. It plays WAV audio files stored in the board's internal flash memory—no SD card, computer, or network connection is required during playback.

Audio is sent through the I2S peripheral to a **MAX98357A I2S amplifier** and speaker. A **128×64 SSD1306 OLED** displays the current track, playback status, elapsed time, total duration, and progress bar. Three push buttons control playback.

---

## Table of Contents

- [Project Overview](#project-overview)
- [Features](#features)
- [Learning Objectives](#learning-objectives)
- [System Architecture](#system-architecture)
- [Hardware Components](#hardware-components)
- [Pin Configuration](#pin-configuration)
- [FreeRTOS Architecture](#freertos-architecture)
- [Playback Workflow](#playback-workflow)
- [Repository Structure](#repository-structure)
- [Getting Started](#getting-started)
- [Preparing Audio Files](#preparing-audio-files)
- [Building and Flashing](#building-and-flashing)
- [Expected Serial Output](#expected-serial-output)
- [Wokwi Simulation](#wokwi-simulation)
- [Testing and Verification](#testing-and-verification)
- [Static Code Analysis](#static-code-analysis)
- [Engineering Decisions](#engineering-decisions)
- [Limitations](#limitations)
- [Future Improvements](#future-improvements)
- [References](#references)
- [Acknowledgments](#acknowledgments)
- [Authors](#authors)

---

## Project Overview

This project demonstrates how a microcontroller can function as a self-contained digital audio player using its internal flash storage.

Audio files are converted on a computer into **12 kHz, mono, 16-bit PCM WAV files** using FFmpeg. During the build process, the files in `flash_audio/` are packaged into a FAT file-system image. The image is then flashed into a dedicated storage partition alongside the firmware.

At startup, the firmware:

1. Initializes the ESP32-S3 peripherals.
2. Mounts the audio partition as a read-only file system at `/audio`.
3. Scans the directory and sorts available WAV files alphabetically.
4. Reads and validates each WAV file's RIFF header.
5. Configures the I2S clock according to the current track's sample rate.
6. Streams audio samples through I2S DMA to the MAX98357A amplifier.
7. Updates the OLED display and checks the control buttons during playback.

The storage approach changed during development. Embedded audio binaries and an SD-card solution were evaluated before the project adopted a dedicated FAT partition in the ESP32-S3's internal flash. The reasons for this decision are discussed in [Engineering Decisions](#engineering-decisions).

## Features

### Audio Playback
- Plays uncompressed 16-bit PCM WAV files.
- Supports mono and stereo WAV sources within the firmware's accepted sample-rate range of 8–48 kHz.
- Reads the sample rate from each file and reconfigures the I2S clock for each track.
- Converts mono samples into interleaved stereo output for I2S transmission.
- Streams audio using DMA to reduce CPU involvement during playback.

### Internal Flash Storage
- Stores songs in an approximately 15 MB FAT partition.
- Mounts the audio partition as read-only.
- Scans `/audio` at startup and sorts WAV files alphabetically.
- Uses 8.3 uppercase filenames because long-filename support is not enabled.

### Playback Controls
- **Play/Pause:** Starts, pauses, or resumes playback.
- **Next:** Skips to the next track.
- **Back:** Returns to the previous track when pressed within the first 3 seconds; otherwise, restarts the current track.
- **Volume Up / Volume Down:** Adjusts software volume across 11 levels, from 0 (silent) to 10 (full volume).
- **Mute:** Toggles mute on and off without stopping playback.
- Pressing either volume button automatically unmutes the player.
- Automatically advances to the next track when the current track finishes.
- Loops back to the first track after the last track.

### OLED Display
The SSD1306 OLED displays:
- Current track number and filename.
- Elapsed playback time.
- Total track duration.
- Playback progress bar.
- Sample rate.
- Current volume level (`VOL 0` to `VOL 10`) or `MUTE` status.
- `PLAYING` or `PAUSED` status.

### Error Handling
- Displays `NO AUDIO PARTITION` if the storage partition cannot be mounted.
- Displays `NO WAV FILES` if no supported audio files are found.
- Allows audio playback to continue if OLED initialization fails.

### Button Handling
- Uses internal GPIO pull-up resistors.
- Uses active-low button inputs.
- Implements software debouncing without requiring external pull-up resistors.

---

## Learning Objectives

This project provides practical experience with:

- Configuring the ESP32-S3 I2S peripheral and DMA for audio output.
- Understanding sample rates, bit depth, audio channels, and the Nyquist limit.
- Understanding the storage requirements of uncompressed audio.
- Parsing RIFF/WAVE binary file structures using C.
- Creating custom ESP32 flash partition tables.
- Using FATFS and VFS on an embedded device.
- Communicating with an SSD1306 OLED through I2C.
- Reading GPIO inputs and implementing software debouncing.
- Structuring firmware around FreeRTOS and blocking driver operations.
- Troubleshooting hardware problems, including I2C bus issues and SD-card initialization failures.
- Diagnosing build-environment issues, including antivirus interference with compiler processes.

---

## System Architecture

### Hardware and Software Overview

```mermaid
flowchart TB
    PC["Development PC"]
    FF["FFmpeg<br/>Convert audio to WAV"]
    SRC["flash_audio/*.WAV"]
    BUILD["ESP-IDF Build System<br/>Generate FAT image and firmware"]
    FLASH["ESP32-S3 Internal 16 MB Flash"]
    APP["Factory Application<br/>Firmware"]
    FAT["FAT Audio Partition"]
    FW["Player Firmware<br/>app_main task"]
    FS["FATFS / VFS<br/>/audio (read-only)"]
    I2S["I2S0 + DMA"]
    OLED["SSD1306 OLED<br/>128 × 64"]
    BTN["6 Push Buttons"]
    AMP["MAX98357A<br/>I2S Class-D Amplifier"]
    SPK["Speaker"]

    PC --> FF --> SRC --> BUILD
    BUILD --> FLASH
    FLASH --> APP
    FLASH --> FAT
    APP --> FW
    FW --> FS
    FAT --> FS
    FS --> FW
    FW --> I2S
    FW <--> OLED
    BTN --> FW
    I2S --> AMP --> SPK
```

### Audio Data Flow

1. WAV files are placed in the `flash_audio/` directory.
2. The ESP-IDF build system packages the files into a FAT image.
3. The FAT image is flashed into the dedicated storage partition.
4. At runtime, FATFS reads audio data from the mounted `/audio` directory.
5. The firmware reads up to 1,024 audio frames into a RAM buffer.
6. Mono samples are duplicated into stereo output samples.
7. `i2s_channel_write()` transfers the samples to the I2S DMA buffers.
8. The MAX98357A receives the digital audio signal and drives the speaker.

---

## Hardware Components

| Component | Description | Quantity |
|---|---|---:|
| ESP32-S3 DevKit (N16R8) | Dual-core 240 MHz MCU, 16 MB flash, 8 MB PSRAM | 1 |
| MAX98357A breakout | I2S DAC and 3 W Class-D mono amplifier | 1 |
| Speaker | 4 Ω or 8 Ω, rated at no more than 3 W | 1 |
| SSD1306 OLED | 0.96-inch, 128×64, I2C, address `0x3C` | 1 |
| Tactile push buttons | Momentary, normally open | 6 |
| Breadboard and jumper wires | Circuit connections | As needed |
| USB-C cable | Power, flashing, and serial monitoring | 1 |

**Note:** An SD-card module was evaluated during development but was not used in the final flash-based implementation. The earlier SD-card source is retained in `main/main_sd.c.txt` for reference only.

---

## Pin Configuration

| Function | ESP32-S3 GPIO | Connection |
|---|---:|---|
| I2S BCLK | GPIO 15 | MAX98357A BCLK |
| I2S WS / LRCLK | GPIO 16 | MAX98357A LRC |
| I2S DOUT | GPIO 17 | MAX98357A DIN |
| I2C SDA | GPIO 8 | OLED SDA |
| I2C SCL | GPIO 9 | OLED SCL |
| Play/Pause button | GPIO 4 | Button to GND |
| Back button | GPIO 5 | Button to GND |
| Next button | GPIO 6 | Button to GND |
| MAX98357A VIN | 5V | Board 5V supply |
| OLED VCC | 3.3V | Board 3.3V supply |
| Ground | GND | Common ground |

The six buttons use the ESP32-S3's internal pull-up configuration. Pressing a button connects its GPIO pin to GND. Button inputs are active-low and software-debounced.

### GPIO Pins Avoided

| GPIO | Reason |
|---|---|
| 0, 3, 45, 46 | Strapping pins associated with boot configuration |
| 19, 20 | Native USB D− and D+ |
| 26–37 | Used internally by octal flash and PSRAM on the N16R8 module |
| 43, 44 | UART0 console TX and RX |

---

## FreeRTOS Architecture

The firmware runs on the ESP-IDF FreeRTOS SMP implementation across the ESP32-S3's two Xtensa LX7 cores.

The application uses a **single main task** for initialization, playlist management, playback, OLED updates, and button polling.

| Layer / Component | Responsibility |
|---|---|
| `app_main` task | Hardware initialization, storage mounting, playlist scanning, playback, OLED updates, and button polling |
| I2S driver (`driver/i2s_std.h`) | Handles I2S communication and DMA buffer management |
| I2C master driver (`driver/i2c_master.h`) | Handles communication with the OLED |
| FATFS + VFS | Provides file-system access to the audio partition |
| FreeRTOS scheduler | Schedules tasks and manages processor time |
| I2S DMA interrupt | Signals completion of DMA transfers to the driver |

### Why Use a Single Application Task?

The project uses one application task to keep playback state management simple. The current track, playback position, buttons, and OLED display all depend on shared playback information.

Using one task avoids additional synchronization between separate application tasks. The blocking `i2s_channel_write()` operation also allows the I2S hardware to pace audio playback.

During playback, the task waits when DMA buffers are full instead of continuously sending data. When paused, it uses `vTaskDelay()` between button checks to yield CPU time.

### I2S DMA Configuration

| Setting | Value |
|---|---:|
| DMA descriptor count | 8 |
| DMA frames per descriptor | 511 |
| Approximate buffered frames | 4,088 |
| Approximate buffer duration at 12 kHz | 0.34 seconds |

The buffer provides time for OLED updates and file-system reads while helping prevent audio interruptions.

### Inter-Task and Driver Communication

There are no application-defined queues, semaphores, or event groups because the application uses one main task.

The ESP-IDF drivers still manage synchronization internally:

| Mechanism | Purpose |
|---|---|
| I2S driver synchronization | Coordinates DMA completion and blocking audio writes |
| I2C driver synchronization | Coordinates OLED transactions and timeouts |
| Task-local playback state | Maintains the play/pause flag, track index, and playback position |

---

## Playback Workflow

The player follows this general sequence:

```mermaid
flowchart TD
    A([Start]) --> B["Initialize peripherals"]
    B --> C["Mount audio partition"]
    C --> D{"Partition mounted?"}
    D -- No --> E["Display NO AUDIO PARTITION"]
    E --> Z([Stop])
    D -- Yes --> F["Scan /audio for WAV files"]
    F --> G{"WAV files found?"}
    G -- No --> H["Display NO WAV FILES"]
    H --> Z
    G -- Yes --> I["Sort playlist alphabetically"]
    I --> J["Open current track"]
    J --> K["Validate WAV header"]
    K --> L{"Valid WAV file?"}
    L -- No --> M["Skip to next track"]
    M --> J
    L -- Yes --> N["Configure I2S sample rate"]
    N --> O["Start playback"]
    O --> P["Read audio data and send through I2S"]
    P --> Q["Update OLED and check buttons"]
    Q --> R{"Playback action?"}
    R -- Pause --> S["Pause I2S"]
    S --> T["Wait for Play"]
    T --> O
    R -- Next --> J
    R -- Back --> U["Previous track or restart current"]
    U --> J
    R -- End of file --> V["Advance playlist index"]
    V --> J
```

### Playback Controls

| Button / Event | Behavior |
|---|---|
| Play/Pause | Pauses or resumes the current track |
| Next | Advances to the next track |
| Back within the first 3 seconds | Plays the previous track |
| Back after the first 3 seconds | Restarts the current track |
| End of file | Automatically advances to the next track |
| End of playlist | Returns to the first track |

---

## Repository Structure

```text
ESP32_Audio_Player/
│
├── .devcontainer/
├── .vscode/
├── .clangd
├── .gitignore
├── CMakeLists.txt
├── partitions.csv
├── README.md
│
├── flash_audio/
│   ├── ALABANG2.WAV
│   ├── BABY123.WAV
│   └── DEPENDS.WAV
│
└── main/
    ├── CMakeLists.txt
    ├── main.c
    └── main_sd.c.txt
```

| File / Directory | Description |
|---|---|
| `CMakeLists.txt` | Top-level ESP-IDF project configuration |
| `partitions.csv` | Custom flash partition table |
| `flash_audio/` | WAV files included in the FAT storage image |
| `main/main.c` | Main firmware for the flash-based player |
| `main/CMakeLists.txt` | Component registration and FAT image generation |
| `main/main_sd.c.txt` | Archived SD-card implementation; not compiled |
| `README.md` | Project documentation |

### Partition Table

The project uses a custom partition table for the ESP32-S3's 16 MB flash.

| Name | Type | Subtype | Offset | Size | Purpose |
|---|---|---|---:|---:|---|
| `nvs` | data | nvs | `0x9000` | 24 KB | Non-volatile storage |
| `phy_init` | data | phy | `0xF000` | 4 KB | RF calibration data |
| `factory` | app | factory | `0x10000` | 1 MB | Firmware |
| `storage` | data | fat | `0x110000` | 15,296 KB | Audio file system |

---

## Getting Started

### Prerequisites

Before building the project, prepare the following:

- ESP32-S3 DevKit with 16 MB flash (N16R8).
- ESP-IDF v6.1.
- Git.
- FFmpeg.
- Required hardware components listed in [Hardware Components](#hardware-components).
- USB-C cable for programming and serial monitoring.

### 1. Clone the Repository

Open an ESP-IDF terminal or command prompt and run:

```bash
git clone https://github.com/jpxfrdish/ESP32_Audio_Player.git
cd ESP32_Audio_Player
```

### 2. Prepare the Audio Files

Place your converted WAV files inside the `flash_audio/` directory.

Use uppercase 8.3 filenames, such as:

```text
SONGNAME.WAV
```

See [Preparing Audio Files](#preparing-audio-files) for the conversion command.

---

## Preparing Audio Files

The recommended audio format for this project is:

| Property | Recommended Format |
|---|---|
| File format | WAV |
| Encoding | Uncompressed PCM |
| Sample rate | 12,000 Hz |
| Channels | Mono |
| Bit depth | 16-bit |
| Filename | 8.3 uppercase format |

Use FFmpeg to convert an audio file:

```bash
ffmpeg -y -i input.mp3 -ac 1 -ar 12000 -sample_fmt s16 -map_metadata -1 flash_audio/SONGNAME.WAV
```

### Storage Budget

For 12 kHz, mono, 16-bit PCM audio:

```text
12,000 samples/second × 2 bytes × 1 channel
= 24,000 bytes/second
≈ 24 KB/second
≈ 1.44 MB/minute
```

The approximately 15 MB storage partition provides roughly 10 minutes of audio, depending on file-system overhead and the actual available partition space.

Keep the complete `flash_audio/` directory within the available storage capacity.

---

## Building and Flashing

Open an ESP-IDF terminal with the ESP-IDF environment loaded.

### 1. Set the Target

```bash
idf.py set-target esp32s3
```

### 2. Build the Project

```bash
idf.py build
```

The build process compiles the firmware and generates the FAT image from the files in `flash_audio/`. The image generation is configured in `main/CMakeLists.txt` using `fatfs_create_rawflash_image()`.

### 3. Flash the ESP32-S3

Replace `COM22` with the serial port assigned to your ESP32-S3:

```bash
idf.py -p COM22 flash
```

The flashing process writes the bootloader, partition table, firmware, and audio storage image.

### 4. Open the Serial Monitor

```bash
idf.py -p COM22 monitor
```

To exit the serial monitor, press:

```text
Ctrl + ]
```

### Windows Build Troubleshooting

Some antivirus programs may interfere with compiler processes, producing an error similar to:

```text
ninja: fatal: CreateProcess: Access is denied
```

If this occurs, check your antivirus settings and consider adding the ESP-IDF installation and project directories to its exclusions, if appropriate.

You can also retry the build with one job at a time:

```bash
ninja -C build/bootloader -j 1
ninja -C build -j 1
```

---

## Expected Serial Output

A successful startup should produce messages similar to:

```text
I (...) player: OLED ready
I (...) player: Audio partition mounted at /audio
I (...) player: FLASH: ALABANG2.WAV
I (...) player: FLASH: BABY123.WAV
I (...) player: FLASH: DEPENDS.WAV
I (...) player: Found 3 WAV file(s)
I (...) player: Playing 1/3: ALABANG2.WAV (12000 Hz, mono)
```

The exact messages may vary depending on the audio files and firmware version.

---

## Wokwi Simulation

The project was developed and tested on physical hardware. Wokwi can be used to simulate supported components, including the ESP32-S3, SSD1306 OLED, and push buttons.

**Simulation limitation:** Wokwi does not provide the MAX98357A component used by this project, so actual audio output cannot be heard through the simulation.

### Basic Setup

1. Build the project using `idf.py build`.
2. Add a `wokwi.toml` file in the project root.
3. Add a `diagram.json` containing the supported components.
4. Connect the OLED to GPIO 8 (SDA) and GPIO 9 (SCL).
5. Connect the six buttons to GPIO 4, GPIO 5, GPIO 6, GPIO 7, GPIO 18, and GPIO 10, with their other terminals connected to GND.
6. Start the simulator using the Wokwi extension in VS Code.

Example `wokwi.toml`:

```toml
[wokwi]
version = 1
firmware = 'build/flasher_args.json'
elf = 'build/ESP32_Audio_Player.elf'
```

**Status:** The simulation setup has not yet been verified. Actual simulation behavior should be confirmed before treating it as a tested feature.

---

## Testing and Verification

Automated unit tests are not currently included. Testing was performed through hardware-in-the-loop functional checks.

### Functional Verification Checklist

Use this checklist when testing the physical device.

| # | Test | Procedure | Expected Result |
|---:|---|---|---|
| 1 | Build | Run `idf.py build` | Project builds successfully |
| 2 | Flash | Run `idf.py flash` | Firmware and storage image are written |
| 3 | Partition mount | Start the device | Audio partition mounts at `/audio` |
| 4 | Track scan | Start the device | WAV files are detected and sorted alphabetically |
| 5 | Playback | Listen to the first track | Audio plays at the correct speed and pitch |
| 6 | Auto-advance | Let a track finish | Next track starts automatically |
| 7 | Playlist loop | Finish the last track | Playback returns to the first track |
| 8 | Pause/Resume | Press Play/Pause twice | Playback pauses and resumes |
| Volume Up | Press Volume Up | Volume increases by one level and mute is disabled |
| Volume Down | Press Volume Down | Volume decreases by one level and mute is disabled |
| Mute/Unmute | Press Mute twice | Audio becomes silent, then returns to the selected volume |
| 9 | Next | Press Next | Player skips to the next track |
| 10 | Back under 3 seconds | Press Back shortly after a track starts | Previous track plays |
| 11 | Back after 3 seconds | Press Back during playback | Current track restarts |
| 12 | OLED display | Observe the screen during playback | Track, time, and progress update |
| 13 | OLED unavailable | Disconnect the OLED and restart | Playback continues without the display |
| 14 | Empty storage | Build and flash with no WAV files | OLED displays `NO WAV FILES` |

---

## Unit Testing

No automated unit tests are included yet.

A recommended next step is to move hardware-independent functions into a separate component and test them using the ESP-IDF Unity framework.

| Function / Behavior | Suggested Test Cases |
|---|---|
| `wav_open()` | Valid mono/stereo headers; extra LIST chunk before data; unsupported bit depth; unsupported sample rate; truncated data size |
| `make_title()` | Removes `.WAV` extension; handles filenames longer than the OLED display width |
| Track index | Next on the last track wraps to the first; Back on the first track wraps to the last |
| Back-button behavior | Position under 3 seconds selects the previous track; position at or above 3 seconds restarts the current track |

These are proposed test cases, not a claim that automated tests have already been implemented.

---

## Static Code Analysis

The project uses compiler warnings and can be checked with additional static-analysis tools.

| Tool | Application |
|---|---|
| GCC warnings | ESP-IDF build uses warning options including `-Wall`, `-Wextra`, and `-Werror` |
| clang-tidy / ESP-IDF clang-check | Additional code analysis through ESP-IDF |
| cppcheck | Optional source-code analysis |

### Example Commands

Run the ESP-IDF clang check:

```bash
idf.py clang-check
```

Generate an HTML report, where supported by the installed ESP-IDF tools:

```bash
idf.py clang-html-report
```

Run cppcheck:

```bash
cppcheck --enable=warning,style,performance --std=c11 main/main.c
```

### Coding Practices

- Check ESP-IDF function calls that may fail.
- Use `ESP_ERROR_CHECK` for operations that should stop execution when they fail.
- Handle recoverable errors, such as OLED initialization or file-opening failures, gracefully.
- Validate WAV header fields before using them.
- Check audio data length against the actual file size.
- Use fixed-size buffers with explicit bounds.
- Close file handles on all relevant exit paths.

---

## Engineering Decisions

| Decision | Alternatives Considered | Reason |
|---|---|---|
| WAV / PCM format | MP3, AAC | PCM samples can be sent directly to I2S without requiring an audio decoder. The format is also straightforward to parse and debug. |
| 12 kHz, mono, 16-bit audio | 44.1 kHz stereo | Lower storage requirements allow more audio to fit in the available flash partition. |
| Internal flash FAT partition | Embedded binary, SD card | Provides dedicated audio storage without additional hardware and avoids using the application partition for every song. |
| Read-only storage | Read/write FAT with wear levelling | Songs do not need to be modified during playback, so read-only access is sufficient. |
| 8.3 filenames | Long filename support | Keeps the FATFS configuration simple and reduces additional memory requirements. |
| MAX98357A I2S amplifier | PWM or sigma-delta output | Provides a digital I2S audio path and amplification. The ESP32-S3 does not have an internal DAC. |
| Single application task | Separate reader, playback, and UI tasks | Simplifies shared-state management and avoids application-level synchronization. |
| Larger DMA buffer | Smaller default buffers | Provides buffering time for file-system reads and OLED updates. |
| Per-track I2S clock configuration | Fixed sample rate | Allows supported WAV files with different sample rates to play at the appropriate rate. |
| Non-fatal OLED initialization | Aborting when OLED initialization fails | A display problem should not prevent audio playback. |
| Internal GPIO pull-ups | External pull-up resistors | Reduces the number of additional components required for the buttons. |

### Why the SD-Card Approach Was Dropped

An SD-card module was evaluated during development but encountered an initialization timeout (`send_op_cond`). The module's onboard AMS1117 regulator and its power-input requirements were identified as a possible contributor to the issue.

The internal flash approach was selected for the final implementation because it requires no additional storage module and uses the available flash capacity.

---

## Limitations

- **Storage capacity:** Approximately 10 minutes of audio at the recommended 12 kHz, mono, 16-bit format, depending on available partition space.
- **Audio bandwidth:** A 12 kHz sample rate has a Nyquist frequency of 6 kHz, resulting in limited audio bandwidth compared with CD-quality audio.
- **Updating songs:** Replacing audio files requires rebuilding and reflashing the storage image from a computer.
- **Supported format:** The recommended and intended format is uncompressed 16-bit PCM WAV. Other encodings and bit depths are not supported unless explicitly handled by the firmware.
- **Filename restrictions:** Filenames use the 8.3 uppercase format because long-filename support is not enabled.
- **Volume control:** No software volume control is currently implemented.
- **Volume range:** Software volume uses 11 levels (0–10). Level 10 applies the original sample amplitude; lower levels scale the PCM samples before I2S output.
- **Amplifier output:** The MAX98357A is a mono amplifier, so the speaker output is mono.
- **Button handling:** Buttons are polled during the playback loop rather than handled through application-level GPIO interrupts.
- **PSRAM:** The board's 8 MB PSRAM is currently unused.

---

## Future Improvements

Possible improvements for future versions include:

1. **MP3 decoding** – Integrate an audio decoder, such as an ESP audio codec or Helix-based component, to reduce storage requirements for longer playlists.
2. **Improved volume controls** – Consider adding a volume indicator or a more flexible control method, such as long-press adjustment.
3. **Multi-task architecture** – Separate file reading, audio playback, and OLED/button handling into FreeRTOS tasks.
4. **PSRAM ring buffer** – Use PSRAM to buffer audio data between the file-reader and playback tasks.
5. **GPIO interrupt handling** – Replace button polling with GPIO interrupts where appropriate.
6. **SD-card support** – Revisit external storage with a correctly powered and compatible SD-card module.
7. **Long filename support** – Enable FATFS long-filename support to display complete song titles.
8. **Shuffle and repeat modes** – Add more playlist controls.
9. **Resume playback** – Save the last playback position or track using NVS.
10. **Wireless audio management** – Explore Wi-Fi song uploads or Bluetooth audio output.
11. **Battery operation** – Add a suitable LiPo battery and charging system, with low-power features such as deep sleep.
12. **Automated testing and CI** – Add Unity tests and a GitHub Actions workflow for building and running code checks.

These are proposed improvements and are not part of the current implementation.

---

## References

- Espressif Systems. [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/) — I2S, I2C master, FAT file system, and partition tables.
- Espressif Systems. ESP32-S3 Technical Reference Manual and ESP32-S3 Datasheet.
- Analog Devices (Maxim Integrated). MAX98357A/MAX98357B Datasheet.
- Solomon Systech. SSD1306 Datasheet.
- Microsoft / IBM. Multimedia Programming Interface and Data Specifications 1.0 — RIFF/WAVE format.
- Real Time Engineers Ltd. [FreeRTOS Reference Documentation](https://www.freertos.org/).
- FFmpeg Project. [FFmpeg Documentation](https://ffmpeg.org/documentation.html).
- ChaN. [FatFs – Generic FAT Filesystem Module](http://elm-chan.org/fsw/ff/).

---

## Acknowledgments

Special thanks to **Asst. Prof. Paul Rodolf P. Castor, M.Sc.**, our course instructor, for the project guidelines and guidance.

We also acknowledge Espressif Systems for the ESP-IDF framework, documentation, and development examples.

Song files are included for educational and non-commercial demonstration purposes only.

## Authors

- **Ivan Lindel A. Hayahay**
- **Marie June G. Lomo**
- **Kate Alexia R. Pansoy**
