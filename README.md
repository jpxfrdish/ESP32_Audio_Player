ESP32-S3 Flash-Based WAV Audio Player
A standalone digital music player built on the ESP32-S3 using ESP-IDF v6.1 and FreeRTOS. It plays 16-bit PCM WAV songs stored in a FAT partition of the board's internal 16 MB flash. Audio goes out over I2S to a MAX98357A class-D amplifier. A SSD1306 OLED shows the track name, elapsed and total time, and a progress bar. Three push buttons provide Play/Pause, Back and Next.

Project Overview
This project shows how a low-cost microcontroller can work as a self-contained media player, with no SD card, PC or network connection.

The songs are converted on a PC to 12 kHz, mono, 16-bit WAV with ffmpeg. At build time they are packed into a FAT file-system image, which is flashed into a dedicated storage partition next to the firmware. At runtime the firmware:

mounts that partition read-only at /audio,
scans and sorts all .WAV files,
parses each file's RIFF header,
streams the samples through I2S DMA to the amplifier,
updates the OLED and responds to the buttons.
The storage design changed during development: embedded binary, then SD card, then a flash partition. The reasons are covered in Engineering Decisions.

Features
Plays uncompressed PCM WAV files (16-bit, mono or stereo, 8 kHz – 48 kHz)
Reads the sample rate from each file and reconfigures the I2S clock automatically per track
Mono-to-stereo sample duplication for mono sources
Songs stored in an internal ~15 MB FAT flash partition, mounted read-only
Playlist built at boot: scans /audio for .wav files and sorts them alphabetically
Play/Pause, Next, and Back buttons:
Back within the first 3 s of a song goes to the previous track
Back after 3 s restarts the current track
Continuous playlist loop: after the last track it returns to the first
128×64 OLED UI:
track number and title
elapsed and total time
progress bar
sample rate
status (PLAYING / PAUSED)
Graceful degradation: if the OLED is missing or fails to start, playback continues without a display
Error screens for missing partition (NO AUDIO PARTITION) and empty playlist (NO WAV FILES)
Software-debounced buttons using the internal pull-ups (no external resistors)
Learning Objectives
Configure and use the ESP32-S3 I2S peripheral with DMA for real-time audio output
Understand digital audio fundamentals:
sample rate
bit depth
channels
the Nyquist limit
the cost of uncompressed audio in storage
Parse a binary file format (RIFF/WAVE chunk structure) in C
Design a custom flash partition table and use the FAT file system / VFS on an embedded device
Drive an I2C display at register level (SSD1306 command set, page-addressed framebuffer)
Read GPIO inputs with pull-ups and software debouncing
Structure firmware around FreeRTOS blocking I/O and ISR-driven drivers
Diagnose real hardware faults:
I2C bus held low
SD card under-voltage
Diagnose build-environment faults (antivirus blocking the compiler)
System Architecture
ESP32-S3 (N16R8)
Development PC
ffmpeg: 12 kHz, mono, s16
fatfs_create_rawflash_image
idf.py build
idf.py flash
idf.py flash
BCLK / LRC / DIN
SDA / SCL
Original songs
flash_audio/*.WAV
FAT image (storage.bin)
main.c
Firmware .bin
16 MB Flashfactory app + storage FAT
FATFS / VFS/audio (read-only)
Player logic(app_main task)
I2S0 + DMA
I2C master
GPIO inputs
MAX98357ADAC + Class-D amp
Speaker
SSD1306 OLED 128×64
3 push buttons
Data path: the flash storage partition is read through FATFS (fread, 1024 frames at a time) into a RAM buffer. Mono samples are duplicated to stereo, then i2s_channel_write() hands them to the DMA ring buffer. The I2S peripheral sends them to the MAX98357A, which drives the speaker.

FreeRTOS Architecture
The firmware runs on ESP-IDF's FreeRTOS (SMP) across the ESP32-S3's two Xtensa LX7 cores.

Layer	Component	Role
Application	app_main task	Initialization, playlist management, playback loop, UI, button polling
Driver	I2S driver (driver/i2s_std.h)	DMA descriptor management; ISR signals the task when DMA buffers free up
Driver	I2C master driver (driver/i2c_master.h)	Blocking transactions to the OLED
Middleware	FATFS + VFS + wear-levelling-free raw flash access	POSIX file API (fopen, fread, opendir) over the storage partition
Kernel	FreeRTOS scheduler, idle tasks, esp_timer	Scheduling, idle and watchdog feeding, microsecond timestamps
The design uses one application task with blocking I/O:

i2s_channel_write() blocks while the DMA buffers are full. The playback task sleeps until the hardware has consumed audio. Playback is therefore paced by the I2S clock, not by software timers, and the CPU is mostly idle (letting the idle task feed the task watchdog).
When paused, the task calls vTaskDelay() between button polls, so it yields the CPU instead of busy-waiting.
Hardware / Simulated Components
Component	Description	Qty
ESP32-S3 DevKit (N16R8)	Dual-core 240 MHz MCU, 16 MB flash, 8 MB PSRAM	1
MAX98357A breakout	I2S DAC + 3 W class-D mono amplifier	1
Speaker	4 Ω or 8 Ω, ≤ 3 W	1
SSD1306 OLED	0.96" 128×64, I2C (address 0x3C)	1
Tactile push button	Momentary, normally open	3
Breadboard + jumper wires	—	—
USB-C cable	Power, flashing, serial monitor	1
An SD-card module was evaluated and dropped (see Engineering Decisions). The SD version of the source is kept in main/main_sd.c.txt for reference.

Pin Configuration
Function	ESP32-S3 GPIO	Connects to
I2S BCLK (bit clock)	GPIO 15	MAX98357A BCLK
I2S WS (word select / LR clock)	GPIO 16	MAX98357A LRC
I2S DOUT (serial data)	GPIO 17	MAX98357A DIN
I2C SDA	GPIO 8	OLED SDA
I2C SCL	GPIO 9	OLED SCL
PLAY / PAUSE button	GPIO 4	Button → GND (internal pull-up)
BACK button	GPIO 5	Button → GND (internal pull-up)
NEXT button	GPIO 6	Button → GND (internal pull-up)
MAX98357A VIN	5V	—
OLED VCC	3V3	—
All GND	GND	Common ground
Pins avoided on purpose:

GPIO	Reason
0, 3, 45, 46	Strapping pins that set the boot mode
19, 20	Native USB D− / D+
26 – 37	Used internally by the octal flash and PSRAM (N16R8)
43, 44	UART0 console (TX / RX)
Task Design
Task	Created by	Core	Priority	Responsibility
main (app_main)	ESP-IDF startup	0	1	Hardware init, mount, scan, playback loop, buttons, OLED
ipc0 / ipc1	ESP-IDF	0 / 1	high	Inter-processor calls (system)
esp_timer	ESP-IDF	0	high	High-resolution timer service (system)
IDLE0 / IDLE1	FreeRTOS	0 / 1	0	Idle, task-watchdog feed
I2S DMA ISR	I2S driver	—	interrupt	Marks DMA buffers as sent and wakes the writer
Playback loop (inside play_file):

Poll the buttons (debounced) and act on Pause, Next or Back.
fread() up to BUFFER_FRAMES (1024) frames from the WAV data chunk.
If the file is mono, expand it to interleaved stereo.
i2s_channel_write(), which blocks until there is DMA space.
Every 500 ms (esp_timer_get_time()), redraw the OLED.
At end of file, return NEXT.
I2S DMA configuration: dma_desc_num = 8, dma_frame_num = 511. That is about 4088 frames of buffered audio, roughly 0.34 s at 12 kHz. It is enough to cover OLED redraws and file-system reads without underruns.

Inter-Task Communication
The application uses one task, so there are no user-defined queues, semaphores or event groups. Communication still happens between the task and interrupt context, inside the drivers:

Mechanism	Between	Purpose
I2S driver internal message queue	I2S DMA ISR → app_main	The ISR posts each completed DMA descriptor; i2s_channel_write() blocks on this queue. This is the producer/consumer flow control for audio.
I2C driver internal synchronization	I2C ISR → app_main	Blocks the caller until an OLED transaction finishes or times out
Shared state (task-local variables)	Within app_main	Play/pause flag, current track index, elapsed bytes
A single task was chosen on purpose. Playback, buttons and UI all depend on the same state (current track and position). Keeping them in one task avoids races and locking, and the blocking I2S write already gives real-time pacing. See Future Improvements for a multi-task version.

State Machine
OLED / buttons / I2Sready\n(OLED failure isnon-fatal)
mount fails
/audio mounted
0 WAV files
≥1 WAV file
header valid,\nI2S clock setto file rate
invalid file → skip to next
PLAY pressed\n(I2Sdisabled)
PLAY pressed\n(I2Sre-enabled)
NEXT pressed / end offile\n(index + 1, wraps to 0)
BACK pressed\n(< 3 s →previous, ≥ 3 s → restart)
NEXT / BACK pressed
Init
Mount
Halt_NoPartition
Scan
Halt_NoFiles
OpenTrack
Playing
Paused
State	OLED shows	I2S
Init / Mount / Scan	Status messages	Enabled, idle
Playing	Track #, title, mm:ss / mm:ss, progress bar, rate, PLAYING	Enabled, streaming
Paused	Same, with PAUSED	Disabled (i2s_channel_disable)
Halt_NoPartition	NO AUDIO PARTITION	—
Halt_NoFiles	NO WAV FILES	—
Repository Structure
ESP32_Audio_Player/
├── CMakeLists.txt          # Top-level ESP-IDF project file
├── partitions.csv          # Custom partition table (1 MB app + ~15 MB FAT storage)
├── sdkconfig               # Project configuration (16 MB flash, custom partitions)
├── .gitignore              # Excludes build/, sdkconfig.old, etc.
├── README.md               # This file
├── flash_audio/            # Songs packed into the FAT image (8.3 UPPERCASE names)
│   ├── ALABANG2.WAV
│   ├── BABY123.WAV
│   └── DEPENDS.WAV
└── main/
    ├── CMakeLists.txt      # Component registration + FAT image generation
    ├── main.c              # Player firmware (flash-partition version)
    └── main_sd.c.txt       # Archived SD-card version (reference only, not compiled)
Partition table (partitions.csv):

Name	Type	SubType	Offset	Size	Purpose
nvs	data	nvs	0x9000	24 KB	Non-volatile key/value storage
phy_init	data	phy	0xF000	4 KB	RF calibration data
factory	app	factory	0x10000	1 MB	Firmware
storage	data	fat	0x110000	15,296 KB	Song file system
Getting Started
Prerequisites
ESP-IDF v6.1 (installation guide)
Git
ffmpeg, to convert songs
ESP32-S3 board with 16 MB flash, wired as in Pin Configuration
Clone
git clone https://github.com/<your-username>/ESP32_Audio_Player.git
cd ESP32_Audio_Player
Prepare songs
Convert each song to 12 kHz, mono, 16-bit PCM, without metadata. Use 8.3 uppercase file names, because long file names are not enabled.

ffmpeg -y -i input.mp3 -ac 1 -ar 12000 -sample_fmt s16 -map_metadata -1 flash_audio/SONGNAME.WAV
Storage budget:

12 kHz × 2 bytes × 1 channel = 24 KB/s ≈ 1.44 MB per minute
Keep the whole flash_audio/ folder under about 14.8 MB, roughly 10 minutes of audio.
Building the Project
Open an ESP-IDF terminal (or load the IDF environment in PowerShell), then:

idf.py set-target esp32s3
idf.py build
idf.py -p COM22 flash monitor
idf.py build compiles the firmware and generates the FAT image from flash_audio/ (fatfs_create_rawflash_image(... FLASH_IN_PROJECT) in main/CMakeLists.txt).
idf.py flash writes the bootloader, the partition table, the app and the ~15 MB storage image. The first flash takes 1–3 minutes.
Press Ctrl + ] to leave the monitor.
Expected serial output:

I (...) player: OLED ready
I (...) player: Audio partition mounted at /audio
I (...) player: FLASH: ALABANG2.WAV
I (...) player: FLASH: BABY123.WAV
I (...) player: FLASH: DEPENDS.WAV
I (...) player: Found 3 WAV file(s)
I (...) player: Playing 1/3: ALABANG2.WAV (12000 Hz, mono)
Windows note: some antivirus products block the compiler when many processes start at once (ninja: fatal: CreateProcess: Access is denied). Either add C:\Espressif, C:\esp and the project folder as antivirus exclusions, or build serially and retry:

ninja -C build\bootloader -j 1
ninja -C build -j 1
Running the Wokwi Simulation
This project was developed and verified on physical hardware. Wokwi supports the ESP32-S3, the SSD1306 and push buttons, so the UI, button logic and boot/state flow can be simulated. Wokwi has no MAX98357A part, so the audio itself cannot be heard in simulation.

To set up a simulation in VS Code with the Wokwi extension:

Build the project (idf.py build).
Add a wokwi.toml in the project root:
[wokwi]
version = 1
firmware = 'build/flasher_args.json'
elf = 'build/ESP32_Audio_Player.elf'
Add a diagram.json with an board-esp32-s3-devkitc-1, a board-ssd1306 (SDA → GPIO 8, SCL → GPIO 9) and three wokwi-pushbutton parts (GPIO 4 / 5 / 6 → GND).
Run Wokwi: Start Simulator.
Status: simulation not yet verified; fill in after testing.

Unit Testing
No automated unit tests are included yet. Testing was done as hardware-in-the-loop functional tests (see Functional Verification).

Recommended next step: move the hardware-independent logic into its own component and test it with ESP-IDF's Unity framework.

Function	Suggested test cases
wav_open()	Valid mono/stereo header; extra LIST chunk before data; 8-bit file (reject); 96 kHz (reject); truncated data size (clamp to file size)
make_title()	Strips the .WAV extension; truncates long names to the OLED width
Track index wrap	Next on the last track → 0; Back on track 0 → last
Back-button rule	Position < 3 s → previous; ≥ 3 s → restart
Unity tests would be run with ESP-IDF's unit-test app or on the host (linux target):

idf.py --preview set-target linux
idf.py build
./build/ESP32_Audio_Player.elf
Static Code Analysis
Tool	How it is applied
GCC warnings	ESP-IDF compiles with -Wall -Wextra -Werror and -std=gnu23. main.c builds with zero warnings.
clang-tidy (via ESP-IDF)	idf.py clang-check (requires idf_tools.py install esp-clang). Report: idf.py clang-html-report.
cppcheck (optional)	cppcheck --enable=warning,style,performance --std=c11 main/main.c
Coding practices applied:

Every ESP-IDF call that can fail is checked. Fatal ones use ESP_ERROR_CHECK; recoverable ones (OLED, file open) are handled gracefully.
WAV header fields are bounds-checked before use, and the data length is clamped to the real file size.
Fixed-size buffers with explicit bounds (MAX_TRACKS, BUFFER_FRAMES).
File handles are always closed (fclose) on every exit path of play_track.
Functional Verification
Tick each result after testing on the hardware.

#	Test	Procedure	Expected result	Result
1	Build	idf.py build	Builds with 0 errors / 0 warnings; partition table printed	☐
2	Flash	idf.py flash	Bootloader, app and storage image written	☐
3	Partition mount	Boot and watch the monitor	Audio partition mounted at /audio	☐
4	Track scan	Boot	Found 3 WAV file(s), sorted alphabetically	☐
5	Playback	Listen	Track 1 plays clearly at the correct speed and pitch	☐
6	Auto-advance	Let a track finish	Next track starts automatically	☐
7	Playlist wrap	Finish the last track	Returns to track 1	☐
8	Pause / Resume	Press PLAY twice	Audio stops / resumes at the same point; OLED shows PAUSED	☐
9	Next	Press NEXT	Skips to the next track	☐
10	Back (< 3 s)	Press BACK right after a track starts	Previous track	☐
11	Back (≥ 3 s)	Press BACK mid-track	Current track restarts	☐
12	OLED UI	Observe	Title, time, progress bar update about every 0.5 s	☐
13	No OLED	Disconnect OLED, reset	Warning logged; audio still plays	☐
14	Empty storage	Flash with empty flash_audio/	OLED shows NO WAV FILES	☐
Engineering Decisions
Decision	Alternatives considered	Rationale
WAV (PCM) format	MP3, AAC	No decoder library or CPU cost; samples go straight to I2S; easy to parse and debug
12 kHz mono 16-bit	44.1 kHz stereo (CD)	CD quality ≈ 10.6 MB/min, so only about 1.4 min would fit in 15 MB. 12 kHz mono ≈ 1.44 MB/min gives about 10 min. The 6 kHz Nyquist bandwidth suits a small speaker.
Internal flash FAT partition	Embedded binary (EMBED_FILES), SD card	Embedding is limited by app size and needs a rebuild per song. The SD module failed at init (send_op_cond timeout) because its on-board AMS1117 3.3 V regulator needs ~5 V input and was fed 3.3 V. The flash partition needs no extra hardware and uses the otherwise unused 15 MB.
Read-only mount, raw image	Wear-levelled read/write FAT	Songs never change at runtime; read-only avoids wear-levelling overhead and flash wear
8.3 file names	Long File Name (LFN) support	Keeps the FATFS configuration default and RAM use low
MAX98357A I2S amp	ESP32 PWM / sigma-delta output	The ESP32-S3 has no internal DAC; I2S gives exact digital samples and much better audio quality
Single task + blocking I2S write	Separate reader / player / UI tasks with queues	Simpler, no shared-state races; DMA flow control already paces playback
Larger DMA buffer (8 × 511)	Default small buffers	Covers OLED redraw and flash read time without audio gaps
Per-track I2S clock reconfiguration	Fixed sample rate	Any 8–48 kHz WAV plays at the correct pitch
Non-fatal OLED init	ESP_ERROR_CHECK (abort)	A display fault (seen during development: I2C bus held low) should not stop audio
Internal pull-ups, active-low buttons	External resistors	Fewer parts and simpler wiring
Limitations
Capacity: about 10 minutes of audio at 12 kHz mono, limited by the ~15 MB partition.
Audio quality: 12 kHz sampling limits bandwidth to 6 kHz (radio-like quality).
Updating songs requires reflashing the storage partition from a PC.
Only 16-bit PCM WAV is supported (no MP3, 8-bit, 24-bit or compressed WAV).
File names must be 8.3 uppercase (no LFN).
No volume control. Loudness is fixed by the MAX98357A gain pin.
Mono output only, because the MAX98357A is a single-channel amplifier.
Buttons are polled inside the playback loop rather than interrupt-driven.
The 8 MB PSRAM is unused.
Future Improvements
MP3 decoding (e.g. via the esp-audio-codec / Helix component) for roughly 10× more music in the same flash
Software volume control (sample scaling) with long-press or extra buttons
Multi-task architecture:
a file-reader task feeds a PSRAM ring buffer
a playback task drains it to I2S
a UI task handles OLED and buttons
the tasks talk through FreeRTOS queues and event groups
GPIO interrupts for the buttons instead of polling
SD card support with proper 5 V module power, for an unlimited library
Long file names (enable CONFIG_FATFS_LFN_HEAP) to show full song titles
Shuffle / repeat modes and resume last position saved in NVS
Wi-Fi upload of new songs, or Bluetooth A2DP output
Battery power with a LiPo charger and deep-sleep when idle
Automated Unity unit tests and a CI pipeline (GitHub Actions build + clang-check)
References and Acknowledgments
References

Espressif Systems, ESP-IDF Programming Guide (v6.1): I2S, I2C master, FAT file system, partition tables. https://docs.espressif.com/projects/esp-idf/
Espressif Systems, ESP32-S3 Technical Reference Manual and ESP32-S3 Datasheet
Analog Devices (Maxim Integrated), MAX98357A/MAX98357B Datasheet: I2S PCM class-D amplifier
Solomon Systech, SSD1306 Datasheet: 128×64 OLED controller
Microsoft / IBM, Multimedia Programming Interface and Data Specifications 1.0: RIFF/WAVE format
Real Time Engineers Ltd., FreeRTOS Reference Manual. https://www.freertos.org/
FFmpeg Project, FFmpeg Documentation. https://ffmpeg.org/documentation.html
ChaN, FatFs – Generic FAT Filesystem Module. http://elm-chan.org/fsw/ff/
Acknowledgments

Asst. Prof. Paul Rodolf P. Castor, M.Sc., course instructor, for the project guidelines
Espressif Systems for ESP-IDF and its examples
Song files are used for educational, non-commercial demonstration only
Author(s): Ivan Lindel A. Hayahay, Marie June G. Lomo, Kate Alexia R. Pansoy


