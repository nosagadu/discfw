## [1.0.4] - nightly 

### Added

### Fixed

### Misc

## [1.0.3] - 2026-12-30

### Added

- Lyrics keep the screen on: while the lyrics of the song that plays show on the screen, the screen does not dim and does not turn off. Off by default; a setting in Display turns this on. (@nosagadu)
- S/PDIF volume control; at 100% it remains bit-perfect.
- Audiobooks and podcasts: the player continues each file from its last position. Put the files in the `Audiobooks` or `Podcasts` folder, or hold a different folder and select "Mark as…". (@nosagadu)
- Favorites: tap ♡ on Now playing or hold a track in Folders, Library, Queue or playlists to add or remove it from the `Favorites` MPD playlist. Browse it from Library → Favorites or Playlists. If you already have a playlist named `Favorites`, the heart button modifies that playlist. (@gkaffka)
- Home screen layout: choose between Grid (default), Ring, Dial, Pills and Wheel in Settings → Display → Home layout. (@gkaffka)

### Fixed

- DAC filter: the player set an incorrect filter for each option except the default (Fast, low latency). Three of the options also cut the treble of 44.1 kHz music. Each option now sets the correct filter.
- DRE: the setting had no effect, and DRE was always on. The setting now operates correctly. The default is off. (@invis-z)
- Korean text: the player showed boxes in place of almost all Korean characters. (@jeonsi)
- Bluetooth headphones that connect to the player by themselves: with some of them (Sennheiser MOMENTUM True Wireless 4) there was no audio until you connected them again from the player. (@zmd22)

## [1.0.2] - 2026-12-21 

### Added

- AVRCP track metadata: with the player connected to a car head unit, the display of the car shows the title, artist and album of the current song, and it follows each track change. Headphones and speakers ignore these data. (@annaru1991-hash, @nosagadu)
- USB keyboard and mouse. The mouse shows a pointer: the left button operates as a finger, the right button and the side back button go back, the wheel scrolls. The keyboard types in text fields, the arrow keys scroll lists, Esc goes back. Media keys control playback, also without a USB DAC.
- Playlists from `.m3u` and `.m3u8` files. The player imports the files in the `Playlists` folder of the card automatically. Tap a file in Folders to import it from other folders. Paths from a computer or a phone are adjusted to the songs on the card.
- Folders, songs and playlists have icons in different colors.

### Fixed

- Bluetooth headphones that send only 10 battery levels: the player shows 10 %, 20 % … 100 %, the same as a phone (was 0, 11, 22 … 88, 100 %).

### Misc

- Flasher supports 2.73 stock firmware
- The same tree builds an image with Linux 7.4 (`make MAINLINE=1`, not released). The programs pick the kernel's interfaces at run time and hide what that kernel lacks.

## [1.0.1] - 2026-12-12 

### Added

- Option to lock the buttons (off by default). When the screen is locked, the Play button and the volume buttons do not operate.
- Lock screen: option to hide the time. When the time, the date, the battery or the song is hidden, the cover is larger.
- Crossfade: Settings → Playback → Crossfade (off by default). An option to skip crossfade on the next track of the same album (off by default). The options on the Crossfade page become available when Crossfade is on.
- MixRamp (off by default, on the Crossfade page): the player measures the end and the start of the two songs and starts the next song where the songs are quiet. MixRamp level sets the loudness where the songs meet.
- Firmware update over Wi-Fi: Settings → About → Version. Select the Stable or Nightly channel, then check for updates. The player downloads the new version, restarts, writes it and restarts again. If the new version does not start, the player goes back to the old one.
- Changelog on the player: Settings → About → Version → Changelog.
- USB hubs in Player mode: connect an external USB DAC through a hub. A USB-C hub with Power Delivery and a charger also charges the player. The player keeps a hub, a keyboard, a mouse or USB storage connected, but it does not use a mouse or USB storage at this time.

### Misc

- The MPD audio buffer is 6 MB (was 2 MB), so long crossfades and MixRamp overlaps fit.
- Build option `BR2_DISCFW_REPO` sets the GitHub repository for the About page, the update check and the flasher app. Updates over Wi-Fi can be turned off at build time (`BR2_PACKAGE_DISCFW_OTA`).
- `discreset`, `reboot` and `poweroff` wait while a firmware write is in progress.
- A USB keyboard cannot restart the player: SysRq is off, and Ctrl+Alt+Del does nothing.
- `discctl usbdac` shows `state=host` (was `starting`) and `port=source|sink`.
- The PC scripts `disc-flash`, `disc-update`, `disc-stock-image`, `disc-wifi` and `disc-bt` are removed. Use the flasher app, and the UI or `discfw wifi` and `discfw bt` on the player.

## [1.0.0] - 2026-12-8

First stable release.

### Added

- Music playback with MPD: gapless, ReplayGain, 5 play orders, resume after power-on
- Folders, library (search, artists, albums, songs, genres, composers, years, recently added, hi-res), playlists and a queue
- Touch UI: lock screen, quick controls, 4 cover styles, 9 accent colors, button settings
- Equalizer: AutoEQ presets, 10-band graphic and parametric, a preset for each output, jack and set of headphones
- Outputs: 3.5 mm and 4.4 mm jacks, S/PDIF, external USB DAC with its own volume, EQ preset and buttons
- Bluetooth headphones: SBC up to XQ+, AAC, aptX, aptX HD, LDAC, absolute volume
- Modes: USB storage, USB DAC, Bluetooth receiver, AirPlay 2 receiver, RTP receiver
- CUE sheets, lyrics from the microSD card
- Wi-Fi with SSH, SFTP, MPD over the network and mDNS
- Battery: power profiles, charge limit, low-battery and idle power-off, sleep timer
- `discfw-flasher` for Linux, macOS and Windows: install, update, back to stock
